import { expect, test } from "bun:test";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import type { PageSummary, Receipt, TransferRecord } from "@cloud-chrome/contracts";
import {
  ChromiumRuntime, createStandaloneControlPlaneAsync,
  type ChromiumRuntimeConfig, type ChromiumRuntimeFactory
} from "../src";

const executablePath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
const cliEntry = fileURLToPath(new URL("../../../apps/cli/src/entry.ts", import.meta.url));

test.skipIf(executablePath === undefined)(
  "default CLI move uses the Chromium-selected tab after an external browser tab switch",
  async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chromium-r3-active-tab-"));
    const site = Bun.serve({
      hostname: "127.0.0.1", port: 0,
      fetch(request) {
        const path = new URL(request.url).pathname;
        return new Response("<title>synthetic " + path + "</title>", {
          headers: { "content-type": "text/html" }
        });
      }
    });
    const authToken = crypto.randomUUID();
    let profileDir: string | undefined;
    const runtimeFactory: ChromiumRuntimeFactory = (config: ChromiumRuntimeConfig) => {
      profileDir ??= config.userDataDir;
      return ChromiumRuntime.launch(config);
    };
    const config = {
      runtime: "chromium" as const, hostname: "127.0.0.1", port: 0, authToken,
      chromeBinary: executablePath!, userDataRoot: join(root, "profiles"), noSandbox: true,
      startupTimeoutMs: 20_000, runtimeFactory
    };
    let plane: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>> | undefined;
    try {
      plane = await createStandaloneControlPlaneAsync(config);
      const headers = { authorization: "Bearer " + authToken, "content-type": "application/json" };
      const [source] = await (await fetch(plane.spacesUrl!, { headers })).json() as Array<{
        spaceId: string; lease: { epoch: number }; runtimeGeneration: number;
      }>;
      const target = await (await fetch(plane.spacesUrl!, { headers, method: "POST" })).json() as {
        spaceId: string; lease: { epoch: number }; runtimeGeneration: number;
      };
      const destination = await (await fetch(new URL("/spaces/" + target.spaceId + "/runtime", plane.spacesUrl!), {
        headers, method: "POST", body: JSON.stringify({ action: "open" })
      })).json() as typeof target;
      const command = async (
        space: typeof source,
        method: string,
        params: unknown = {},
        pageId?: string
      ) => {
        const response = await fetch(plane!.commandUrl, {
          method: "POST", headers,
          body: JSON.stringify({
            protocolVersion: "v1", requestId: crypto.randomUUID(), method, params, pageId,
            spaceId: space.spaceId, expectedEpoch: space.lease.epoch,
            expectedRuntimeGeneration: space.runtimeGeneration, deadlineMs: Date.now() + 15_000
          })
        });
        const receipt = await response.json() as Receipt;
        if (receipt.status !== "applied") throw new Error("runtime_command_failed:" + JSON.stringify(receipt));
        return receipt.result;
      };
      const firstUrl = new URL("/first", site.url).href;
      const selectedUrl = new URL("/selected-by-browser", site.url).href;
      await command(source!, "page.goto", { url: firstUrl }, "page-1");
      const createdResult = await command(source!, "pages.create", { url: selectedUrl }) as {
        page: { pageId: string };
      };
      const created = createdResult.page;
      await command(source!, "page.goto", { url: selectedUrl }, created.pageId);

      if (profileDir === undefined) throw new Error("runtime_profile_unavailable");
      const activePort = await readFile(join(profileDir, "DevToolsActivePort"), "utf8");
      const cdpPort = Number(activePort.split("\n", 1)[0]);
      if (!Number.isSafeInteger(cdpPort) || cdpPort <= 0) throw new Error("runtime_cdp_port_unavailable");
      const pageTargets = await fetch("http://127.0.0.1:" + cdpPort + "/json/list").then((response) =>
        response.json() as Promise<Array<{ id: string; url: string; type: string }>>);
      const selectedTarget = pageTargets.find((page) => page.type === "page" && page.url.includes("/selected-by-browser"));
      if (selectedTarget === undefined) throw new Error("selected_browser_target_unavailable:" + JSON.stringify(pageTargets.map(({ id, url, type }) => ({ id, url, type }))));
      const version = await fetch("http://127.0.0.1:" + cdpPort + "/json/version").then((response) =>
        response.json() as Promise<{ webSocketDebuggerUrl: string }>);
      const socket = new WebSocket(version.webSocketDebuggerUrl);
      await waitFor(() => socket.readyState === WebSocket.OPEN, 3_000);
      try {
        await sendCdp(socket, "Target.activateTarget", { targetId: selectedTarget.id });
      } finally {
        socket.close();
      }

      const activeReadStarted = performance.now();
      const selectedPages = await command(source!, "pages.list") as { pages: PageSummary[] };
      const activeReadMs = performance.now() - activeReadStarted;
      expect(activeReadMs).toBeLessThan(1_500);
      console.log("AUTHORITATIVE_ACTIVE_READ_MS", Math.round(activeReadMs));
      expect(selectedPages.pages.filter((page) => page.active && page.lifecycleState === "open"))
        .toMatchObject([{ pageId: created.pageId, url: selectedUrl }]);

      const transferId = "r3-browser-selected-tab";
      const child = Bun.spawn([
        process.execPath, "--no-env-file", cliEntry, "move",
        "--source-space", source!.spaceId, "--source-epoch", String(source!.lease.epoch),
        "--source-runtime-generation", String(source!.runtimeGeneration),
        "--destination-space", destination.spaceId, "--destination-epoch", String(destination.lease.epoch),
        "--destination-runtime-generation", String(destination.runtimeGeneration), "--transfer-id", transferId
      ], {
        env: {
          ...process.env,
          CLOUD_CHROME_COMMAND_URL: plane.commandUrl.href,
          CLOUD_CHROME_AUTH_TOKEN: authToken,
          CLOUD_CHROME_PRODUCT_SESSION_PATH: undefined,
          CLOUD_CHROME_PRODUCT_SESSION_STORE: undefined
        }, stdout: "pipe", stderr: "pipe"
      });
      const [exitCode, stdout, stderr] = await Promise.all([
        child.exited, new Response(child.stdout).text(), new Response(child.stderr).text()
      ]);
      expect([0, 1]).toContain(exitCode);
      expect(stderr).toBe("");
      const output = JSON.parse(stdout) as { result: TransferRecord };
      const result = output.result;
      expect(result).toMatchObject({
        transferId, sourcePageId: created.pageId, url: selectedUrl
      });
      if (result.phase === "failed") {
        expect(result.result).toMatchObject({ outcome: "partial", sourceRetained: true });
      } else {
        expect(result.phase).toBe("completed");
      }
      const moved = await fetch(new URL("/transfers/" + transferId, plane.transfersUrl!), { headers });
      expect(moved.status).toBe(200);
      const transfer = await moved.json() as TransferRecord;
      expect(transfer.sourcePageId).toBe(created.pageId);
      const destinationPages = await command(destination, "pages.list") as { pages: PageSummary[] };
      expect(destinationPages.pages.some((page) => page.url === selectedUrl)).toBe(true);
    } finally {
      await plane?.stop();
      site.stop(true);
      await rm(root, { recursive: true, force: true });
    }
  },
  90_000
);

async function sendCdp(
  socket: WebSocket,
  method: string,
  params: Record<string, unknown>
): Promise<void> {
  const id = Math.floor(Math.random() * 1_000_000_000) + 1;
  const response = new Promise<void>((resolve, reject) => {
    const timeout = setTimeout(() => reject(new Error("cdp_command_timeout")), 3_000);
    const onMessage = (event: MessageEvent) => {
      const message = JSON.parse(String(event.data)) as { id?: number; error?: { message?: string } };
      if (message.id !== id) return;
      clearTimeout(timeout);
      socket.removeEventListener("message", onMessage);
      if (message.error !== undefined) reject(new Error("cdp_command_failed:" + (message.error.message ?? "unknown")));
      else resolve();
    };
    socket.addEventListener("message", onMessage);
  });
  socket.send(JSON.stringify({ id, method, params }));
  await response;
}

async function waitFor(predicate: () => boolean, timeoutMs: number): Promise<void> {
  const deadline = Date.now() + timeoutMs;
  while (!predicate()) {
    if (Date.now() >= deadline) throw new Error("cdp_socket_open_timeout");
    await new Promise((resolve) => setTimeout(resolve, 10));
  }
}
