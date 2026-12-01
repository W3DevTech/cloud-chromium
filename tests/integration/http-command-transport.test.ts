import { describe, expect, test } from "bun:test";
import { main } from "../../apps/cli/src/main";
import {
  CloudChromeClient,
  HttpCommandTransport,
  TaskHandle
} from "../../packages/sdk/src";
import {
  BunCommandServer,
  HttpCommandEndpoint,
  InMemoryStore,
  LeaseService,
  LocalCommandTransport,
  SpaceAuthorizationService,
  SpaceRegistry,
  TaskRegistry
} from "../../services/control-plane/src";

describe("SDK and CLI over a local HTTP command transport", () => {
  test("executes a resumable CLI script through a real Bun listener", async () => {
    const store = new InMemoryStore();
    const spaces = new SpaceRegistry();
    const space = spaces.create({
      id: "space-http-integration",
      teamId: "team-http",
      ownerId: "owner-http",
      profileRef: "profile-http",
      location: "local"
    });
    const authorization = new SpaceAuthorizationService(spaces);
    const nowMs = Date.now();
    authorization.grantOwner(space, nowMs);
    const leases = new LeaseService(store, authorization);
    const lease = leases.grant({
      spaceId: space.id,
      principalId: space.ownerId,
      holder: "human",
      runtimeGeneration: space.runtimeGeneration,
      nowMs,
      ttlMs: 60_000
    }, { subjectId: space.ownerId, teamId: space.teamId });
    const tasks = new TaskRegistry(store);
    const task = tasks.create({ spaceId: space.id, createdBy: space.ownerId });
    tasks.bindPage(space.id, task.id, "home", "page-1", true);
    const localTransport = new LocalCommandTransport(
      leases,
      { subjectId: space.ownerId, teamId: space.teamId },
      { tasks }
    );
    const server = new BunCommandServer(
      new HttpCommandEndpoint(localTransport),
      { port: 0 }
    ).start();

    try {
      const client = new CloudChromeClient(
        new HttpCommandTransport(server.url.toString())
      );
      const handle = new TaskHandle(
        client,
        space.id,
        lease.epoch,
        lease.runtimeGeneration,
        task.id
      );
      expect((await handle.page("page-1").snapshot()).status).toBe("applied");

      const stdout: string[] = [];
      const stderr: string[] = [];
      const exitCode = await main([
        "run",
        "--space", space.id,
        "--task", task.id,
        "--epoch", String(lease.epoch),
        "--runtime-generation", String(lease.runtimeGeneration),
        "script.ts"
      ], {
        createTask: () => handle,
        loadScript: async () => async (currentTask) => {
          return (await currentTask.page("page-1").snapshot()).status;
        },
        writeStdout: (line) => stdout.push(line),
        writeStderr: (line) => stderr.push(line)
      });

      expect(exitCode).toBe(0);
      expect(JSON.parse(stdout[0] ?? "{}")).toMatchObject({
        status: "completed",
        value: "applied"
      });
      expect(stderr).toEqual([]);
      expect((await handle.finish(["page-1"])).status).toBe("applied");
      expect(tasks.get(space.id, task.id)).toMatchObject({
        state: "finished",
        pages: { home: { keepOnFinish: true } }
      });
    } finally {
      await server.stop();
    }
  });
});
