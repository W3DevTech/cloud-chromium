import { expect, test } from "bun:test";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import type { Task } from "@cloud-chrome/contracts";
import { CloudChromeClient, HttpCommandTransport, SpaceHandle } from "../../packages/sdk/src";
import {
  createStandaloneControlPlaneAsync,
  LocalNativeFixture,
  type ChromiumRuntimeFactory,
  type StandaloneControlPlane
} from "../../services/control-plane/src";

const browserPath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
const cliEntry = fileURLToPath(new URL("../../apps/cli/src/entry.ts", import.meta.url));

const fixtureRuntime: ChromiumRuntimeFactory = async (config) => {
  const fixture = new LocalNativeFixture();
  return {
    cdpPort: 21_000,
    userDataDir: config.userDataDir,
    async apply(command) {
      if (fixture.page(command.spaceId, "page-1") === undefined) {
        fixture.seedPage({ spaceId: command.spaceId, pageId: "page-1" });
      }
      return fixture.apply(command);
    },
    async stop() {}
  };
};

test("standalone service provisions Tasks and resumes CLI subprocesses after restart", async () => {
  const root = await mkdtemp(join(tmpdir(), "cloud-chromium-standalone-task-"));
  const script = join(root, "snapshot.ts");
  const config = {
    authToken: crypto.randomUUID(),
    runtime: "chromium" as const,
    hostname: "127.0.0.1",
    port: 0,
    userDataRoot: join(root, "profiles"),
    statePath: join(root, "control-plane.json"),
    noSandbox: true,
    ...(browserPath === undefined
      ? { runtimeFactory: fixtureRuntime }
      : { chromeBinary: browserPath, startupTimeoutMs: 20_000 })
  };
  let server: StandaloneControlPlane | undefined;
  try {
    await writeFile(script, `
export default async function(task) {
  const page = task.pageByLabel("home");
  const receipt = await page.snapshot();
  if (receipt.status !== "applied") throw new Error(receipt.errorCode);
  return { taskId: task.taskId, pageId: page.pageId };
}
`);
    server = await createStandaloneControlPlaneAsync(config);
    const original = server;
    const originalSpace = forServer(original);
    const provisioned = await originalSpace.createTask();
    expect(provisioned.status).toBe("applied");
    const originalTask = (provisioned.result as { task: Task }).task;
    expect(originalTask).toMatchObject({ state: "active", createdBy: original.principalId });
    const task = originalSpace.task(originalTask.id);
    const invalidBind = await task.bindPage("wrong", "missing-page");
    expect(invalidBind).toMatchObject({ status: "failed", errorCode: "INVALID_ARGUMENT" });
    expect((await task.bindPage("home", "page-1", true)).status).toBe("applied");

    const first = await runCli(original, originalTask.id, script);
    const second = await runCli(original, originalTask.id, script);
    expect(first.pid).not.toBe(second.pid);
    for (const child of [first, second]) {
      expect(child).toMatchObject({
        code: 0,
        result: { status: "completed", value: { taskId: originalTask.id, pageId: "page-1" } }
      });
    }
    expect((await originalSpace.listTasks()).result).toMatchObject({ tasks: [{ id: originalTask.id }] });
    expect((await task.interrupt()).status).toBe("applied");
    expect(await task.page("page-1").snapshot())
      .toMatchObject({ status: "failed", errorCode: "INVALID_ARGUMENT" });
    expect((await task.resume()).status).toBe("applied");

    await original.stop();
    server = await createStandaloneControlPlaneAsync(config);
    const space = forServer(server);
    expect((await space.listTasks()).result).toMatchObject({
      tasks: [{ id: originalTask.id, state: "interrupted", pages: { home: { pageId: "page-1" } } }]
    });
    expect(await runCli(server, originalTask.id, script)).toMatchObject({
      code: 2, result: { status: "failed", error: { code: "INVALID_ARGUMENT" } }
    });
    expect(await space.task(originalTask.id).resume()).toMatchObject({
      status: "failed", errorCode: "RUNTIME_REPLACED"
    });
    const reopened = await setRuntime(server, "open");
    expect(reopened.ok).toBe(true);
    expect(await runCli(server, originalTask.id, script, original)).toMatchObject({
      code: 2, result: { status: "failed", error: { code: "RUNTIME_REPLACED" } }
    });
    expect((await space.task(originalTask.id).resume()).status).toBe("applied");
    expect(await runCli(server, originalTask.id, script)).toMatchObject({
      code: 0,
      result: { status: "completed", value: { taskId: originalTask.id, pageId: "page-1" } }
    });

    const next = await space.createTask();
    expect(next.status).toBe("applied");
    expect((next.result as { task: Task }).task.id).not.toBe(originalTask.id);

    const stopped = await setRuntime(server, "stop");
    expect(stopped.ok).toBe(true);
    const stoppedState = await stopped.json() as {
      lease: { epoch: number }; runtimeGeneration: number
    };
    const stoppedSpace = forServer({
      ...server, epoch: stoppedState.lease.epoch, runtimeGeneration: stoppedState.runtimeGeneration
    });
    const interruptedTasks = (await stoppedSpace.listTasks()).result as { tasks: Task[] };
    expect(interruptedTasks.tasks.map(({ state }) => state)).toEqual(["interrupted", "interrupted"]);
  } finally {
    await server?.stop();
    await rm(root, { recursive: true, force: true });
  }
}, 75_000);

function forServer(server: StandaloneControlPlane): SpaceHandle {
  const transport = new HttpCommandTransport({
    endpoint: server.commandUrl.href,
    fetch: (url, init) => fetch(url, {
      ...init, headers: { ...init.headers, authorization: "Bearer " + server.authToken }
    })
  });
  return new SpaceHandle(
    new CloudChromeClient(transport), server.spaceId, server.epoch, server.runtimeGeneration
  );
}

function setRuntime(server: StandaloneControlPlane, action: "open" | "stop"): Promise<Response> {
  return fetch(new URL("/spaces/" + server.spaceId + "/runtime", server.commandUrl), {
    method: "POST",
    headers: { "content-type": "application/json", authorization: "Bearer " + server.authToken },
    body: JSON.stringify({ action })
  });
}

async function runCli(
  server: StandaloneControlPlane,
  taskId: string,
  scriptFile: string,
  scope = server
) {
  const processHandle = Bun.spawn([
    process.execPath, cliEntry, "run", "--space", server.spaceId, "--task", taskId,
    "--epoch", String(scope.epoch), "--runtime-generation", String(scope.runtimeGeneration), scriptFile
  ], {
    stdout: "pipe",
    stderr: "pipe",
    env: {
      PATH: process.env.PATH,
      CLOUD_CHROME_COMMAND_URL: server.commandUrl.href,
      CLOUD_CHROME_AUTH_TOKEN: server.authToken
    }
  });
  const timeout = setTimeout(() => processHandle.kill(), 10_000);
  try {
    const [code, stdout, stderr] = await Promise.all([
      processHandle.exited,
      new Response(processHandle.stdout).text(),
      new Response(processHandle.stderr).text()
    ]);
    return { code, pid: processHandle.pid, result: JSON.parse(stdout || stderr) };
  } finally {
    clearTimeout(timeout);
  }
}
