import { describe, expect, test } from "bun:test";
import type { Task } from "@cloud-chrome/contracts";
import { main } from "../../apps/cli/src/main";
import {
  CloudChromeClient,
  HttpCommandTransport,
  JsonTaskSession,
  JsonTaskStore,
  type ResumedTaskHandle,
  type TaskFileAdapter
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

class MemoryFileAdapter implements TaskFileAdapter {
  contents?: string;

  async read(): Promise<string | undefined> {
    return this.contents;
  }

  async write(_path: string, contents: string): Promise<void> {
    this.contents = contents;
  }
}

async function runInvocation(
  spaceId: string,
  taskId: string,
  epoch: number,
  runtimeGeneration: number,
  task: ResumedTaskHandle
): Promise<{ exitCode: number; stdout: string[]; stderr: string[] }> {
  const stdout: string[] = [];
  const stderr: string[] = [];
  const exitCode = await main([
    "run",
    "--space", spaceId,
    "--task", taskId,
    "--epoch", String(epoch),
    "--runtime-generation", String(runtimeGeneration),
    "script.ts"
  ], {
    createTask: () => task,
    loadScript: async () => async (currentTask) => {
      return (await currentTask.page("page-1").snapshot()).status;
    },
    writeStdout: (line) => stdout.push(line),
    writeStderr: (line) => stderr.push(line)
  });
  return { exitCode, stdout, stderr };
}

describe("persistent SDK task session over local HTTP", () => {
  test("two CLI-style invocations reuse one Task and page label after explicit restart", async () => {
    const nowMs = Date.now();
    const spaces = new SpaceRegistry();
    const space = spaces.create({
      id: "space-session-http",
      teamId: "team-session",
      ownerId: "owner-session",
      profileRef: "profile-session",
      location: "local"
    });
    const authorization = new SpaceAuthorizationService(spaces);
    authorization.grantOwner(space, nowMs);
    const store = new InMemoryStore();
    const leases = new LeaseService(store, authorization);
    const firstLease = leases.grant({
      spaceId: space.id,
      principalId: space.ownerId,
      holder: "human",
      runtimeGeneration: space.runtimeGeneration,
      nowMs,
      ttlMs: 60_000
    }, { subjectId: space.ownerId, teamId: space.teamId });
    const tasks = new TaskRegistry(store);
    const created = tasks.create({ spaceId: space.id, createdBy: space.ownerId });
    tasks.bindPage(space.id, created.id, "home", "page-1", true);

    const taskFile = new MemoryFileAdapter();
    const taskStore = new JsonTaskStore("tasks.json", taskFile);
    const persistedTask: Task = {
      ...created,
      pages: {
        home: {
          label: "home",
          pageId: "page-1",
          adopted: true,
          keepOnFinish: true
        }
      }
    };
    await taskStore.save(persistedTask);

    const localTransport = new LocalCommandTransport(
      leases,
      { subjectId: space.ownerId, teamId: space.teamId },
      { tasks, nowMs: () => nowMs }
    );
    const server = new BunCommandServer(
      new HttpCommandEndpoint(localTransport),
      { port: 0 }
    ).start();

    try {
      const client = new CloudChromeClient(new HttpCommandTransport(server.url.toString()));
      const firstSession = new JsonTaskSession(client, taskStore);
      await expect(firstSession.resume({
        spaceId: space.id,
        epoch: firstLease.epoch,
        runtimeGeneration: space.runtimeGeneration
      }, created.id)).rejects.toThrow("interrupt it before resuming");

      expect((await firstSession.interruptForRestart(space.id)).map((task) => task.id)).toEqual([created.id]);
      expect(tasks.interruptForRestart(space.id).map((task) => task.id)).toEqual([created.id]);
      const firstTask = await firstSession.resume({
        spaceId: space.id,
        epoch: firstLease.epoch,
        runtimeGeneration: space.runtimeGeneration
      }, created.id);
      expect(tasks.resume(space.id, created.id).state).toBe("active");
      const firstResult = await runInvocation(
        space.id,
        created.id,
        firstLease.epoch,
        space.runtimeGeneration,
        firstTask
      );
      expect(firstResult.exitCode).toBe(0);
      expect(JSON.parse(firstResult.stdout[0] ?? "{}")).toMatchObject({
        status: "completed",
        value: "applied"
      });
      expect(firstResult.stderr).toEqual([]);

      const secondLease = leases.grant({
        spaceId: space.id,
        principalId: space.ownerId,
        holder: "human",
        runtimeGeneration: space.runtimeGeneration,
        nowMs: nowMs + 1,
        ttlMs: 60_000
      }, { subjectId: space.ownerId, teamId: space.teamId });
      expect(secondLease.epoch).toBe(firstLease.epoch + 1);
      expect((await new JsonTaskSession(client, new JsonTaskStore("tasks.json", taskFile))
        .interruptForRestart(space.id)).map((task) => task.id)).toEqual([created.id]);
      expect(tasks.interruptForRestart(space.id).map((task) => task.id)).toEqual([created.id]);

      const secondTask = await new JsonTaskSession(
        client,
        new JsonTaskStore("tasks.json", taskFile)
      ).resume({
        spaceId: space.id,
        epoch: secondLease.epoch,
        runtimeGeneration: space.runtimeGeneration
      }, created.id);
      expect(tasks.resume(space.id, created.id).state).toBe("active");
      const secondResult = await runInvocation(
        space.id,
        created.id,
        secondLease.epoch,
        space.runtimeGeneration,
        secondTask
      );
      expect(secondResult.exitCode).toBe(0);
      expect(JSON.parse(secondResult.stdout[0] ?? "{}")).toMatchObject({
        status: "completed",
        value: "applied"
      });
      expect(tasks.list(space.id)).toHaveLength(1);
      expect(secondTask.persistedTask.pages.home?.pageId).toBe("page-1");
      expect((await new JsonTaskStore("tasks.json", taskFile).get(space.id, created.id))?.state).toBe("active");
      expect(localTransport.appliedCommands.map((command) => command.method)).toEqual([
        "page.snapshot",
        "page.snapshot"
      ]);
    } finally {
      await server.stop();
    }
  });
});
