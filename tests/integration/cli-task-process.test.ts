import { expect, test } from "bun:test";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import type { Lease, PageSummary } from "@cloud-chrome/contracts";
import { createCommand, JsonTaskStore } from "../../packages/sdk/src";
import {
  BunCommandServer,
  ChromiumRuntime,
  HttpCommandEndpoint,
  InMemoryStore,
  LeaseService,
  LocalCommandTransport,
  LocalNativeFixture,
  SpaceAuthorizationService,
  SpaceRegistry,
  TaskRegistry,
  type NativeCommandRuntime
} from "../../services/control-plane/src";

const chromiumPath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
const cliEntry = fileURLToPath(new URL("../../apps/cli/src/entry.ts", import.meta.url));

test("authenticated CLI subprocesses attach to the same Task and saved page label", async () => {
  await runProcessJourney();
}, 20_000);

test.skipIf(chromiumPath === undefined)(
  "CLI process exit preserves real Chromium and runtime restart rejects old page authority",
  async () => { await runProcessJourney(chromiumPath); },
  90_000
);

async function runProcessJourney(browserBinary?: string): Promise<void> {
  const root = await mkdtemp(join(tmpdir(), "cloud-chromium-cli-task-"));
  const taskFile = join(root, "tasks.json");
  const scriptFile = join(root, "fixture script.ts");
  const token = crypto.randomUUID();
  const store = new InMemoryStore();
  const spaces = new SpaceRegistry();
  const space = spaces.create({
    id: "fixture-space",
    ownerId: "fixture-owner",
    teamId: "fixture-team",
    profileRef: "fixture-profile",
    location: "local"
  });
  const actor = { subjectId: space.ownerId, teamId: space.teamId };
  const authorization = new SpaceAuthorizationService(spaces);
  authorization.grantOwner(space, Date.now());
  const leases = new LeaseService(store, authorization);
  const grant = (runtimeGeneration: number): Lease => leases.grant({
    spaceId: space.id,
    principalId: space.ownerId,
    holder: "human",
    runtimeGeneration,
    nowMs: Date.now(),
    ttlMs: 120_000
  }, actor);
  const firstLease = grant(space.runtimeGeneration);
  const tasks = new TaskRegistry(store);
  const task = tasks.create({ spaceId: space.id, createdBy: space.ownerId });
  const boundTask = tasks.bindPage(space.id, task.id, "home", "page-1", true);
  const taskStore = new JsonTaskStore(taskFile);
  const fixtureUrl = "data:text/html,<title>CLI process fixture</title><body>Fixture</body>";
  const fixture = new LocalNativeFixture();
  fixture.seedPage({ spaceId: space.id, pageId: "page-1" });
  let chromium: ChromiumRuntime | undefined;
  let commandServer: ReturnType<BunCommandServer["start"]> | undefined;

  const launch = (executablePath: string) => ChromiumRuntime.launch({
    executablePath,
    userDataDir: join(root, "profile"),
    cdpPort: 0,
    headless: true,
    noSandbox: true,
    viewportWidth: 640,
    viewportHeight: 480,
    startupTimeoutMs: 20_000
  });

  try {
    await taskStore.save(boundTask);
    await writeFile(scriptFile, `
export default async function (task) {
  const page = task.pageByLabel("home", Number(process.env.WP04_FIXTURE_DOCUMENT_GENERATION));
  const receipt = process.env.WP04_FIXTURE_URL
    ? await page.goto(process.env.WP04_FIXTURE_URL)
    : await page.snapshot();
  return { pid: process.pid, taskId: task.taskId, pageId: page.pageId,
    status: receipt.status, errorCode: receipt.errorCode };
}
`);
    if (browserBinary !== undefined) {
      chromium = await launch(browserBinary);
    }
    const nativeRuntime: NativeCommandRuntime = {
      apply: async (command, assertAuthority) => chromium === undefined
        ? fixture.apply(command)
        : chromium.apply(command, assertAuthority)
    };
    const transport = new LocalCommandTransport(leases, actor, { tasks, nativeRuntime });
    commandServer = new BunCommandServer(new HttpCommandEndpoint(transport), {
      hostname: "127.0.0.1",
      port: 0,
      authentication: { token }
    }).start();
    const commandUrl = commandServer.url.href;

    const invoke = async (
      lease: Lease,
      documentGeneration: number,
      url?: string,
      bearer: string = token
    ) => {
      const child = Bun.spawn([
        process.execPath, cliEntry, "run",
        "--space", space.id, "--task", task.id, "--epoch", String(lease.epoch),
        "--runtime-generation", String(lease.runtimeGeneration), scriptFile
      ], {
        stdout: "pipe",
        stderr: "pipe",
        env: {
          PATH: process.env.PATH,
          CLOUD_CHROME_COMMAND_URL: commandUrl,
          CLOUD_CHROME_AUTH_TOKEN: bearer,
          CLOUD_CHROME_TASK_STATE: taskFile,
          WP04_FIXTURE_DOCUMENT_GENERATION: String(documentGeneration),
          ...(url === undefined ? {} : { WP04_FIXTURE_URL: url })
        }
      });
      const timeout = setTimeout(() => child.kill(), 10_000);
      try {
        const [code, stdout, stderr] = await Promise.all([
          child.exited, new Response(child.stdout).text(), new Response(child.stderr).text()
        ]);
        const result = stdout || stderr;
        if (result.length === 0) {
          throw new Error(`CLI process exited ${code} without a result: ${stderr}`);
        }
        return { pid: child.pid, code, output: JSON.parse(result), stderr };
      } finally {
        clearTimeout(timeout);
      }
    };

    const listPages = async (lease: Lease) => {
      const receipt = await transport.send(createCommand({
        spaceId: space.id,
        expectedEpoch: lease.epoch,
        expectedRuntimeGeneration: lease.runtimeGeneration
      }, "pages.list", {}));
      expect(receipt.status).toBe("applied");
      return (receipt.result as { pages: PageSummary[] }).pages;
    };

    const targetBefore = chromium?.target;
    const first = await invoke(firstLease, 0, fixtureUrl);
    expect(first).toMatchObject({
      code: 0, stderr: "",
      output: { status: "completed", value: {
        pid: first.pid, taskId: task.id, pageId: "page-1", status: "applied"
      } }
    });
    const [pageAfterExit] = await listPages(firstLease);
    expect(pageAfterExit).toMatchObject({ pageId: "page-1", url: fixtureUrl });
    expect(pageAfterExit.documentGeneration).toBeGreaterThan(0);

    const second = await invoke(firstLease, pageAfterExit.documentGeneration);
    expect(second.pid).not.toBe(first.pid);
    expect(second).toMatchObject({
      code: 0, stderr: "",
      output: { status: "completed", value: {
        pid: second.pid, taskId: task.id, pageId: "page-1", status: "applied"
      } }
    });
    expect(await listPages(firstLease)).toEqual([pageAfterExit]);
    expect(chromium?.target).toBe(targetBefore);
    expect(tasks.list(space.id)).toEqual([boundTask]);
    expect(await taskStore.list(space.id)).toEqual([boundTask]);
    expect(spaces.snapshot()).toHaveLength(1);
    const unauthorized = await invoke(firstLease, pageAfterExit.documentGeneration, undefined, "invalid");
    expect(unauthorized).toMatchObject({
      code: 1,
      output: { status: "failed", error: { name: "HttpCommandTransportError", message: expect.stringContaining("401") } }
    });

    if (browserBinary !== undefined) {
      const staleDocument = await invoke(firstLease, 0);
      expect(staleDocument.output.value).toMatchObject({ status: "failed", errorCode: "REF_STALE" });
      await chromium?.stop();
    }
    expect(tasks.interruptForRestart(space.id)).toHaveLength(1);
    expect(await taskStore.interruptForRestart(space.id)).toHaveLength(1);
    if (browserBinary !== undefined) {
      chromium = await launch(browserBinary);
      expect(chromium.target).not.toBe(targetBefore);
    }
    const nextGeneration = firstLease.runtimeGeneration + 1;
    spaces.advanceRuntimeGeneration(space.id, nextGeneration);
    const nextLease = grant(nextGeneration);
    const interrupted = await invoke(nextLease, 0);
    expect(interrupted).toMatchObject({
      code: 2,
      output: { status: "failed", error: { message: "Resumed Task must be active" } }
    });
    await taskStore.save(tasks.resume(space.id, task.id));
    const staleRuntime = await invoke(firstLease, pageAfterExit.documentGeneration);
    expect(staleRuntime.output.value)
      .toMatchObject({ status: "failed", errorCode: "RUNTIME_REPLACED" });
    const [currentPage] = await listPages(nextLease);
    const restarted = await invoke(nextLease, currentPage.documentGeneration);
    expect(restarted.output.value).toMatchObject({
      taskId: task.id, pageId: "page-1", status: "applied"
    });
  } finally {
    await commandServer?.stop();
    await chromium?.stop();
    await rm(root, { recursive: true, force: true });
  }
}
