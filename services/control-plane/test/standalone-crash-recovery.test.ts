import { expect, test } from "bun:test";
import { spawn } from "node:child_process";
import { once } from "node:events";
import { mkdtemp, readFile, rm, stat } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import process from "node:process";
import { createInterface } from "node:readline";
import { fileURLToPath } from "node:url";
import type { CommandEnvelope, PageSummary } from "@cloud-chrome/contracts";
import type { StandaloneSpaceSummary } from "../src/standalone-space-control";

const executablePath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
const entryPath = fileURLToPath(new URL("../src/serve-entry.ts", import.meta.url));
const token = "local-crash-recovery-fixture-token";

interface StandaloneStartup {
  commandUrl: string;
  spacesUrl: string;
  spaceId: string;
  pageId: string;
}

test.skipIf(process.platform !== "linux" || executablePath === undefined)(
  "standalone SIGKILL recovery reopens isolated Chromium profiles and fences old authority",
  async () => {
    const directory = await mkdtemp(join(tmpdir(), "cloud-chromium-state-crash-"));
    const statePath = join(directory, "state.json");
    const fixture = Bun.serve({
      hostname: "127.0.0.1",
      port: 0,
      fetch(request) {
        const path = new URL(request.url).pathname;
        const account = path === "/a" ? "A" : path === "/b" ? "B" : undefined;
        const cookie = /(?:^|; *)account=([AB])(?:;|$)/.exec(request.headers.get("cookie") ?? "")?.[1];
        const headers: Record<string, string> = { "content-type": "text/html" };
        if (account !== undefined) {
          headers["set-cookie"] = "account=" + account + "; Path=/; Max-Age=3600; HttpOnly; SameSite=Lax";
        }
        return new Response(
          "<script>" +
          (account === undefined ? "" : "localStorage.setItem('account','" + account + "');") +
          "document.title='" + (cookie ?? "none") + ":'+(localStorage.getItem('account')??'none');" +
          "</script>",
          { headers }
        );
      }
    });
    const start = () => startStandalone(directory, statePath);
    const initial = start();
    let restarted: ReturnType<typeof start> | undefined;
    try {
      const first = await initial.ready;
      const spaces = await json<StandaloneSpaceSummary[]>(first.spacesUrl);
      let source = spaces[0]!;
      const destination = await json<StandaloneSpaceSummary>(first.spacesUrl, {});
      let opened = await setRuntime(first, destination.spaceId, "open");
      expect(opened.runtimeState).toBe("running");
      expect(opened.profileRef).not.toBe(source.profileRef);

      await navigate(first, source, new URL("/a", fixture.url));
      await navigate(first, opened, new URL("/b", fixture.url));
      // Establish that the browser data is durable before killing the
      // control-plane process. This test does not depend on a live renderer
      // flushing freshly changed site state during forced shutdown.
      await Promise.all([
        setRuntime(first, source.spaceId, "stop"),
        setRuntime(first, opened.spaceId, "stop")
      ]);
      [source, opened] = await Promise.all([
        setRuntime(first, source.spaceId, "open"),
        setRuntime(first, opened.spaceId, "open")
      ]);
      await navigate(first, source, new URL("/read", fixture.url));
      await navigate(first, opened, new URL("/read", fixture.url));
      expect(await pageTitle(first, source)).toBe("A:A");
      expect(await pageTitle(first, opened)).toBe("B:B");

      const extraPage = await json<{ status: string; result: { page: PageSummary } }>(
        first.commandUrl,
        command(first, source, "pages.create", { url: new URL("/extra", fixture.url).href })
      );
      expect(extraPage.status).toBe("applied");
      const extraPageId = extraPage.result.page.pageId;
      await json(first.commandUrl, commandForPage(first, source, extraPageId, "page.goto", {
        url: new URL("/extra", fixture.url).href
      }));
      await json(first.commandUrl, commandForPage(first, source, extraPageId, "page.activate"));
      const savedTabs = JSON.parse(await readFile(statePath + ".tabs.json", "utf8")) as {
        spaces: Record<string, { pages: PageSummary[]; activePageId: string; nextPageNumber: number }>;
      };
      expect(savedTabs.spaces[source.spaceId]).toMatchObject({
        activePageId: extraPageId,
        nextPageNumber: Number(extraPageId.slice("page-".length)) + 1
      });
      expect(savedTabs.spaces[source.spaceId].pages.map(({ pageId }) => pageId))
        .toContain(extraPageId);

      const taskCreated = await json<{
        status: string;
        result: { task: { id: string; state: string } };
      }>(first.commandUrl, command(first, source, "task.create"));
      expect(taskCreated).toMatchObject({ status: "applied", result: { task: { state: "active" } } });
      const taskId = taskCreated.result.task.id;
      const old = command(first, source, "page.goto", { url: new URL("/b", fixture.url).href });
      expect(JSON.parse(await readFile(statePath, "utf8")).tasks)
        .toContainEqual(expect.objectContaining({ id: taskId, state: "active" }));
      const lockInode = (await stat(statePath + ".flock")).ino;
      const aliveMarker = await readFile(statePath + ".lock", "utf8");

      initial.child.kill("SIGKILL");
      expect(await initial.exited).toEqual([null, "SIGKILL"]);
      expect(await readFile(statePath + ".lock", "utf8")).toBe(aliveMarker);
      restarted = start();
      const second = await restarted.ready;
      expect((await stat(statePath + ".flock")).ino).toBe(lockInode);
      expect(await readFile(statePath + ".lock", "utf8")).not.toBe(aliveMarker);

      const after = await json<StandaloneSpaceSummary[]>(second.spacesUrl);
      expect(after).toHaveLength(2);
      expect(after.every((space) => space.runtimeState === "stopped")).toBe(true);
      const recoveredSource = after.find((space) => space.spaceId === source.spaceId)!;
      const recoveredDestination = after.find((space) => space.spaceId === destination.spaceId)!;
      expect(recoveredSource.profileRef).toBe(source.profileRef);
      expect(recoveredDestination.profileRef).toBe(destination.profileRef);
      expect(recoveredSource.runtimeGeneration).toBeGreaterThan(source.runtimeGeneration);
      expect(recoveredSource.lease.epoch).toBeGreaterThan(source.lease.epoch);
      expect(await json(second.commandUrl, old)).toMatchObject({
        status: "failed", errorCode: "RUNTIME_REPLACED"
      });
      expect(JSON.parse(await readFile(statePath, "utf8")).tasks)
        .toContainEqual(expect.objectContaining({ id: taskId, state: "interrupted" }));

      const viewerEndpoint = new URL("/viewer/session", second.commandUrl);
      const oldViewer = await json<Record<string, unknown>>(viewerEndpoint, {
        ...command(second, recoveredSource, "page.stream", { frameProtocol: "document-jpeg-v1" }),
        expectedRuntimeGeneration: source.runtimeGeneration
      }, 409);
      expect(oldViewer).toMatchObject({
        status: "failed", errorCode: "RUNTIME_REPLACED", runtimeGeneration: recoveredSource.runtimeGeneration
      });
      expect(oldViewer).not.toHaveProperty("ticket");
      const [activeSource, activeDestination] = await Promise.all([
        openAfterProcessExit(second, source.spaceId),
        openAfterProcessExit(second, destination.spaceId)
      ]);
      const freshViewer = await json<{ ticket: string; grant: { runtimeGeneration: number } }>(
        viewerEndpoint, command(second, activeSource, "page.stream", { frameProtocol: "document-jpeg-v1" }));
      expect(freshViewer.grant.runtimeGeneration).toBe(activeSource.runtimeGeneration);
      expect(freshViewer.ticket.length).toBeGreaterThan(0);
      const restoredPages = await json<{ result: { pages: PageSummary[]; activePageId: string } }>(
        second.commandUrl, command(second, activeSource, "pages.list")
      );
      expect(restoredPages.result.pages.map(({ pageId }) => pageId).sort())
        .toEqual([first.pageId, extraPageId].sort());
      expect(restoredPages.result.pages.find(({ pageId }) => pageId === extraPageId)?.url)
        .toBe(new URL("/extra", fixture.url).href);
      expect(restoredPages.result.activePageId).toBe(extraPageId);
      const newPage = await json<{ result: { page: PageSummary } }>(
        second.commandUrl,
        command(second, activeSource, "pages.create", { url: "about:blank" })
      );
      expect(newPage.result.page.pageId).toBe("page-" + (Number(extraPageId.slice(5)) + 1));
      await navigate(second, activeSource, new URL("/read", fixture.url));
      await navigate(second, activeDestination, new URL("/read", fixture.url));
      expect(await pageTitle(second, activeSource)).toBe("A:A");
      expect(await pageTitle(second, activeDestination)).toBe("B:B");
    } finally {
      initial.child.kill("SIGTERM");
      restarted?.child.kill("SIGTERM");
      await Promise.all([initial.exited, restarted?.exited]);
      fixture.stop(true);
      await rm(directory, { recursive: true, force: true });
    }
  },
  // This journey boots two full fork profiles both before and after the crash.
  120_000
);

function startStandalone(directory: string, statePath: string) {
  const child = spawn(process.execPath, [entryPath], {
    env: {
      PATH: process.env.PATH,
      CLOUD_CHROME_CHROME_BINARY: executablePath,
      CLOUD_CHROME_AUTH_TOKEN: token,
      CLOUD_CHROME_RUNTIME: "chromium",
      CLOUD_CHROME_CONTROL_HOST: "127.0.0.1",
      CLOUD_CHROME_CONTROL_PORT: "0",
      CLOUD_CHROME_HEADLESS: "true",
      CLOUD_CHROME_NO_SANDBOX: "true",
      CLOUD_CHROME_STATE_PATH: statePath,
      CLOUD_CHROME_USER_DATA_ROOT: join(directory, "profiles")
    },
    stdio: ["ignore", "pipe", "pipe"]
  });
  const exited = once(child, "close");
  let errors = "";
  child.stderr.on("data", (part) => { errors = (errors + part).slice(-4000); });
  const lines = createInterface({ input: child.stdout });
  const ready = Promise.race([
    once(lines, "line").then(([line]) => JSON.parse(line) as StandaloneStartup),
    exited.then(() => { throw new Error("standalone_start_failed: " + errors); })
  ]);
  return { child, exited, ready };
}

async function json<T>(url: string | URL, body?: unknown, expectedStatus?: number): Promise<T> {
  const response = await fetch(url, {
    method: body === undefined ? "GET" : "POST",
    headers: {
      authorization: "Bearer " + token,
      ...(body === undefined ? {} : { "content-type": "application/json" })
    },
    body: body === undefined ? undefined : JSON.stringify(body),
    signal: AbortSignal.timeout(25_000)
  });
  const data = await response.json();
  if (expectedStatus === undefined ? !response.ok : response.status !== expectedStatus) {
    throw new Error("standalone_http_" + response.status + ": " + JSON.stringify(data));
  }
  return data as T;
}

function setRuntime(
  first: StandaloneStartup,
  spaceId: string,
  action: "open" | "stop"
): Promise<StandaloneSpaceSummary> {
  return json(new URL("/spaces/" + spaceId + "/runtime", first.commandUrl), { action });
}

async function openAfterProcessExit(
  server: StandaloneStartup,
  spaceId: string
): Promise<StandaloneSpaceSummary> {
  const deadline = Date.now() + 5_000;
  for (;;) {
    try {
      return await setRuntime(server, spaceId, "open");
    } catch (error) {
      // Opening can race the guardian cleaning up the last process group.
      if (Date.now() >= deadline || !(error instanceof Error) ||
          !error.message.startsWith("standalone_http_502:")) {
        throw error;
      }
      await Bun.sleep(50);
    }
  }
}

function command(
  server: StandaloneStartup,
  space: StandaloneSpaceSummary,
  method: string,
  params: unknown = {}
): CommandEnvelope {
  return {
    protocolVersion: "v1",
    requestId: crypto.randomUUID(),
    spaceId: space.spaceId,
    pageId: server.pageId,
    expectedEpoch: space.lease.epoch,
    expectedRuntimeGeneration: space.runtimeGeneration,
    method,
    params,
    deadlineMs: Date.now() + 25_000
  };
}

function commandForPage(
  server: StandaloneStartup,
  space: StandaloneSpaceSummary,
  pageId: string,
  method: string,
  params: unknown = {}
): CommandEnvelope {
  return { ...command(server, space, method, params), pageId };
}

async function navigate(
  server: StandaloneStartup,
  space: StandaloneSpaceSummary,
  url: URL
): Promise<void> {
  expect(await json(server.commandUrl, command(server, space, "page.goto", { url: url.href })))
    .toMatchObject({ status: "applied" });
}

async function pageTitle(server: StandaloneStartup, space: StandaloneSpaceSummary): Promise<string> {
  const receipt = await json<{ result: { pages: PageSummary[] } }>(
    server.commandUrl, command(server, space, "pages.list")
  );
  return receipt.result.pages.find((page) => page.pageId === server.pageId)!.title;
}
