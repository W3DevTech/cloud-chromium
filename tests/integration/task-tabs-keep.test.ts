import { expect, test } from "bun:test";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import type { PageSummary, Receipt, Task } from "@cloud-chrome/contracts";
import { CloudChromeClient, HttpCommandTransport, SpaceHandle } from "../../packages/sdk/src";
import {
  createStandaloneControlPlaneAsync,
  InMemoryStore,
  LeaseService,
  LocalCommandTransport,
  LocalNativeFixture,
  SpaceAuthorizationService,
  SpaceRegistry,
  TaskRegistry
} from "../../services/control-plane/src";

import { startLoopbackChromiumWorker } from "./fixtures/loopback-worker";

const browserPath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
const cliEntry = fileURLToPath(new URL("../../apps/cli/src/entry.ts", import.meta.url));

interface Connection {
  commandUrl: URL | string;
  authToken: string;
  spaceId: string;
  epoch: number;
  runtimeGeneration: number;
}

interface Result {
  closedPageIds: string[];
  retainedTaskPageIds: string[];
  task: Task;
}

test("Task finish closes only task-created pages and honors stored keep and release rules", async () => {
  const server = await createStandaloneControlPlaneAsync({
    authToken: crypto.randomUUID(), hostname: "127.0.0.1", port: 0
  });
  try {
    const space = connect(server);
    const human = pageId(await space.createPage());
    const task = space.task(taskId(await space.createTask()));
    const prune = pageId(await task.createPage());
    const keep = pageId(await task.createPage());
    const released = pageId(await task.createPage());
    applied(await task.bindPage("preexisting", human));
    applied(await task.adopt(human));
    applied(await task.bindPage("saved", keep, true));
    applied(await task.bindPage("released", released));
    applied(await task.release(released));
    const result = applied<Result>(await task.finish());
    expect(result.closedPageIds).toEqual([prune]);
    expect(result.retainedTaskPageIds).toEqual([keep]);
    expect(result.task.state).toBe("finished");
    expect(await pages(space)).toEqual(expect.arrayContaining([
      expect.objectContaining({ pageId: "page-1" }),
      expect.objectContaining({ pageId: human }),
      expect.objectContaining({ pageId: keep }),
      expect.objectContaining({ pageId: released })
    ]));
    expect((await pages(space)).some(({ pageId }) => pageId === prune)).toBe(false);
    expect(await task.createPage()).toMatchObject({ status: "failed", errorCode: "INVALID_ARGUMENT" });
  } finally {
    await server.stop();
  }
});

test("Task finish rechecks the Space lease before closing any page", async () => {
  const spaces = new SpaceRegistry();
  const store = new InMemoryStore();
  const actor = { subjectId: "fixture-owner", teamId: "fixture-team" };
  const space = spaces.create({
    id: "fixture-space", teamId: actor.teamId, ownerId: actor.subjectId,
    profileRef: "fixture-profile", location: "local"
  });
  const authorization = new SpaceAuthorizationService(spaces);
  authorization.grantOwner(space, Date.now());
  const leases = new LeaseService(store, authorization);
  const grantLease = () => leases.grant({
    spaceId: space.id, principalId: actor.subjectId, holder: "human",
    runtimeGeneration: space.runtimeGeneration, nowMs: Date.now(), ttlMs: 60_000
  }, actor);
  const lease = grantLease();
  const tasks = new TaskRegistry(store);
  const fixture = new LocalNativeFixture();
  fixture.seedPage({ spaceId: space.id, pageId: "page-1" });
  const client = new CloudChromeClient(new LocalCommandTransport(leases, actor, {
    tasks,
    nativeRuntime: {
      async apply(command, fence) {
        if (command.method === "page.close") {
          grantLease();
        }
        fence?.();
        return fixture.apply(command);
      }
    }
  }));
  const handle = new SpaceHandle(client, space.id, lease.epoch, space.runtimeGeneration);
  const id = taskId(await handle.createTask());
  const task = handle.task(id);
  const created = pageId(await task.createPage());
  expect(await task.finish()).toMatchObject({ status: "failed", errorCode: "LEASE_STALE" });
  expect(fixture.page(space.id, created)?.lifecycleState).toBe("open");
  expect(tasks.get(space.id, id)?.state).toBe("active");
});

test.skipIf(browserPath === undefined)(
  "the same CLI script controls isolated local and loopback worker Chromium and keeps human tabs",
  async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chromium-task-keep-"));
    const scriptPath = join(root, "task-script.ts");
    const website = Bun.serve({
      hostname: "127.0.0.1",
      port: 0,
      fetch(request) {
        const route = new URL(request.url).pathname;
        if (route === "/local" || route === "/worker") {
          return new Response("<title>Existing session</title>", {
            headers: {
              "content-type": "text/html",
              "set-cookie": "fixtureSession=" + route.slice(1) + "; Path=/; SameSite=Lax"
            }
          });
        }
        return new Response(`<title>Fixture</title>
<input id="message"><button id="apply" onclick="document.title =
  document.cookie + ':' + document.querySelector('#message').value">Apply</button>`, {
          headers: { "content-type": "text/html" }
        });
      }
    });
    let local: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>> | undefined;
    let worker: Awaited<ReturnType<typeof startLoopbackChromiumWorker>> | undefined;
    try {
      await writeFile(scriptPath, await readFile(new URL("../fixtures/a4-task.ts", import.meta.url)));
      local = await createStandaloneControlPlaneAsync({
        authToken: crypto.randomUUID(),
        hostname: "127.0.0.1",
        port: 0,
        runtime: "chromium",
        chromeBinary: browserPath!,
        spaceId: "local-space",
        userDataRoot: join(root, "local-profiles"),
        noSandbox: true
      });
      worker = await startLoopbackChromiumWorker(join(root, "worker-profiles"), browserPath!);
      for (const [name, connection] of [
        ["local", local], ["worker", worker.connection]
      ] as const) {
        const space = connect(connection);
        applied(await space.goto(new URL("/" + name, website.url).href));
        const human = pageId(await space.createPage());
        const task = taskId(await space.createTask());
        const result = await runCli(connection, task, scriptPath, new URL("/app", website.url).href);
        expect(result.finished.closedPageIds).toEqual([result.pruned]);
        expect(result.finished.retainedTaskPageIds).toEqual([result.kept]);
        expect(result.finished.task).toMatchObject({ id: task, state: "finished" });
        const pageList = await pages(space);
        expect(pageList).toHaveLength(3);
        expect(pageList.some(({ pageId }) => pageId === result.pruned)).toBe(false);
        expect(pageList).toEqual(expect.arrayContaining([
          expect.objectContaining({ pageId: "page-1", title: "Existing session" }),
          expect.objectContaining({ pageId: human }),
          expect.objectContaining({ pageId: result.kept, title: "fixtureSession=" + name + ":shared-action" })
        ]));
      }
      expect(worker.pid).not.toBe(process.pid);
    } finally {
      await Promise.allSettled([worker?.stop(), local?.stop()]);
      await website.stop(true);
      await rm(root, { recursive: true, force: true });
    }
  },
  90_000
);

test.skipIf(browserPath === undefined)(
  "real fork SDK screenshot, coordinate click, and navigation wait produce browser-observed results",
  async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chromium-a2-input-"));
    const fixture = Bun.serve({
      hostname: "127.0.0.1",
      port: 0,
      async fetch(request) {
        const path = new URL(request.url).pathname;
        if (path === "/slow") {
          await Bun.sleep(100);
          return new Response("<title>Navigation committed</title><p>Ready</p>", {
            headers: { "content-type": "text/html" }
          });
        }
        if (path === "/navigate-during-wait") {
          return new Response(`<title>Will navigate</title><script>
setTimeout(() => location.replace('/coordinate'), 150);</script>`, {
            headers: { "content-type": "text/html" }
          });
        }
        return new Response(`<title>Coordinate fixture</title>
<button id="target" style="position:absolute;left:40px;top:50px;width:120px;height:40px"
  onclick="document.title='Coordinate click delivered'">Click by coordinate</button>
<script>setTimeout(() => { const node = document.createElement('p');
  node.id = 'wait-target'; node.textContent = 'Wait condition met'; document.body.append(node); }, 150);</script>`, {
          headers: { "content-type": "text/html" }
        });
      }
    });
    let server: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>> | undefined;
    try {
      server = await createStandaloneControlPlaneAsync({
        authToken: crypto.randomUUID(),
        hostname: "127.0.0.1",
        port: 0,
        runtime: "chromium",
        chromeBinary: browserPath!,
        userDataRoot: join(root, "profiles"),
        noSandbox: true
      });
      const space = connect(server);
      const navigation = applied<PageSummary>(await space.goto(new URL("/coordinate", fixture.url).href));
      expect(navigation.title).toBe("Coordinate fixture");

      const page = space.page(navigation.pageId, navigation.documentGeneration);
      const observation = await page.snapshot();
      expect(observation.status).toBe("applied");
      expect(observation.result).toMatchObject({
        page: { pageId: navigation.pageId, documentGeneration: navigation.documentGeneration },
        snapshot: { nodes: expect.arrayContaining([
          expect.objectContaining({ role: "button", name: "Click by coordinate" })
        ]) }
      });

      const screenshot = await page.screenshot({ format: "png" });
      expect(screenshot.status).toBe("applied");
      const artifact = server.runtime?.artifactFor?.(screenshot.requestId, server.spaceId);
      expect(artifact?.contentType).toBe("image/png");
      expect(artifact?.data.subarray(0, 8)).toEqual(
        new Uint8Array([137, 80, 78, 71, 13, 10, 26, 10])
      );

      expect((await page.waitFor("text=Wait condition met", { timeoutMs: 3_000 })).status)
        .toBe("applied");
      expect((await page.waitFor('role=button[name="Click by coordinate"]', { timeoutMs: 120_001 })).status)
        .toBe("applied");
      expect((await page.waitFor("role=button[name=Click by coordinate]", { timeoutMs: 3_000 })).status)
        .toBe("applied");
      const missingCondition = await page.waitFor("css:#never-present", { timeoutMs: 100 });
      expect(missingCondition).toMatchObject({ status: "failed", errorCode: "DEADLINE_EXCEEDED" });
      const invalidCondition = await page.waitFor("ref:expired-reference", { timeoutMs: 100 });
      expect(invalidCondition).toMatchObject({ status: "failed", errorCode: "INVALID_ARGUMENT" });

      expect((await page.mouseClick(60, 70)).status).toBe("applied");
      let clicked: PageSummary | undefined;
      for (let attempt = 0; attempt < 100; attempt += 1) {
        clicked = (await pages(space)).find(({ pageId }) => pageId === navigation.pageId);
        if (clicked?.title === "Coordinate click delivered") {
          break;
        }
        await Bun.sleep(25);
      }
      expect(clicked?.title).toBe("Coordinate click delivered");

      const committed = applied<PageSummary>(
        await space.goto(new URL("/slow", fixture.url).href)
      );
      expect(committed.title).toBe("Navigation committed");
      expect(committed.documentGeneration).toBeGreaterThan(navigation.documentGeneration);

      const changing = applied<PageSummary>(
        await space.goto(new URL("/navigate-during-wait", fixture.url).href)
      );
      const staleWait = await space.page(changing.pageId, changing.documentGeneration)
        .waitFor("css:#never-present", { timeoutMs: 4_000 });
      expect(staleWait).toMatchObject({ status: "failed", errorCode: "REF_STALE" });
      const currentAfterWait = (await pages(space)).find(({ pageId }) => pageId === changing.pageId)!;

      await expect(server.runtime!.apply({
        protocolVersion: "v1",
        requestId: crypto.randomUUID(),
        spaceId: server.spaceId,
        pageId: changing.pageId,
        expectedEpoch: server.epoch,
        expectedRuntimeGeneration: server.runtimeGeneration,
        expectedDocumentGeneration: currentAfterWait.documentGeneration,
        method: "page.wait_for",
        params: { condition: "css:#never-present" },
        deadlineMs: Date.now() - 1
      })).rejects.toMatchObject({ code: "DEADLINE_EXCEEDED" });
    } finally {
      await server?.stop();
      await fixture.stop(true);
      await rm(root, { recursive: true, force: true });
    }
  },
  60_000
);

function connect(connection: Connection): SpaceHandle {
  const client = new CloudChromeClient(new HttpCommandTransport({
    endpoint: String(connection.commandUrl),
    fetch: (url, init) => fetch(url, {
      ...init, headers: { ...init.headers, authorization: "Bearer " + connection.authToken }
    })
  }));
  return new SpaceHandle(client, connection.spaceId, connection.epoch, connection.runtimeGeneration);
}

function applied<T = unknown>(receipt: Receipt): T {
  expect(receipt.status).toBe("applied");
  return receipt.result as T;
}

const pageId = (receipt: Receipt) => applied<{ page: PageSummary }>(receipt).page.pageId;
const taskId = (receipt: Receipt) => applied<{ task: Task }>(receipt).task.id;
const pages = async (space: SpaceHandle) => applied<{ pages: PageSummary[] }>(await space.listPages()).pages;

async function runCli(
  connection: Connection,
  task: string,
  script: string,
  fixturePage: string
): Promise<{ kept: string; pruned: string; finished: Result }> {
  const child = Bun.spawn([
    process.execPath, cliEntry, "run", "--space", connection.spaceId, "--task", task,
    "--epoch", String(connection.epoch), "--runtime-generation", String(connection.runtimeGeneration), script
  ], {
    stdout: "pipe",
    stderr: "pipe",
    env: {
      PATH: process.env.PATH,
      CLOUD_CHROME_COMMAND_URL: String(connection.commandUrl),
      CLOUD_CHROME_AUTH_TOKEN: connection.authToken,
      FIXTURE_PAGE_URL: fixturePage
    }
  });
  const timeout = setTimeout(() => child.kill(), 20_000);
  try {
    const [code, stdout, stderr] = await Promise.all([
      child.exited, new Response(child.stdout).text(), new Response(child.stderr).text()
    ]);
    if (code !== 0) {
      throw new Error("CLI fixture failed with exit " + code + ": " + (stderr || stdout));
    }
    return JSON.parse(stdout).value;
  } finally {
    clearTimeout(timeout);
  }
}
