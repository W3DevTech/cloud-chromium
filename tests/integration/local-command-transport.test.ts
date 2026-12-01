import { describe, expect, test } from "bun:test";
import type { Receipt } from "@cloud-chrome/contracts";
import { main } from "../../apps/cli/src/main";
import { CloudChromeClient, SpaceHandle, createCommand } from "../../packages/sdk/src";
import {
  InMemoryStore,
  LeaseService,
  LocalCommandTransport,
  SpaceAuthorizationService,
  SpaceRegistry,
  TaskRegistry
} from "../../services/control-plane/src";

interface Fixture {
  space: SpaceHandle;
  taskId: string;
  tasks: TaskRegistry;
  spaces: SpaceRegistry;
  authorization: SpaceAuthorizationService;
  leases: LeaseService;
  transport: LocalCommandTransport;
  leaseEpoch: number;
  runtimeGeneration: number;
}

function createFixture(): Fixture {
  const store = new InMemoryStore();
  const spaces = new SpaceRegistry();
  const record = spaces.create({
    id: "space-local-transport",
    teamId: "team-a",
    ownerId: "owner-a",
    profileRef: "profile-a",
    location: "local"
  });
  const authorization = new SpaceAuthorizationService(spaces);
  const nowMs = Date.now();
  authorization.grantOwner(record, nowMs);
  const leases = new LeaseService(store, authorization);
  const lease = leases.grant({
    spaceId: record.id,
    principalId: record.ownerId,
    holder: "human",
    runtimeGeneration: record.runtimeGeneration,
    nowMs,
    ttlMs: 60_000
  }, { subjectId: record.ownerId, teamId: record.teamId });
  const tasks = new TaskRegistry(store);
  const task = tasks.create({ spaceId: record.id, createdBy: record.ownerId });
  tasks.bindPage(record.id, task.id, "home", "page-1");
  const transport = new LocalCommandTransport(
    leases,
    { subjectId: record.ownerId, teamId: record.teamId },
    { tasks }
  );

  return {
    space: new SpaceHandle(
      new CloudChromeClient(transport),
      record.id,
      lease.epoch,
      lease.runtimeGeneration
    ),
    taskId: task.id,
    tasks,
    spaces,
    authorization,
    leases,
    transport,
    leaseEpoch: lease.epoch,
    runtimeGeneration: lease.runtimeGeneration
  };
}

describe("local command transport integration", () => {
  test("routes SDK and CLI page/Task commands through ACL and lease checks", async () => {
    const fixture = createFixture();
    const task = fixture.space.task(fixture.taskId);

    expect((await fixture.space.goto("https://example.test")).status).toBe("applied");
    expect((await task.adopt("page-1", true)).status).toBe("applied");
    expect((await task.page("page-1").snapshot()).status).toBe("applied");

    const stdout: string[] = [];
    const stderr: string[] = [];
    const exitCode = await main([
      "run",
      "--space", fixture.space.spaceId,
      "--task", fixture.taskId,
      "--epoch", String(fixture.leaseEpoch),
      "--runtime-generation", String(fixture.runtimeGeneration),
      "script.ts"
    ], {
      createTask: () => fixture.space.task(fixture.taskId),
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

    expect((await task.finish(["page-1"])).status).toBe("applied");
    expect(fixture.tasks.get(fixture.space.spaceId, fixture.taskId)).toMatchObject({
      state: "finished",
      pages: { home: { adopted: true, keepOnFinish: true } }
    });
    expect(fixture.transport.appliedCommands.map((command) => command.method)).toEqual([
      "page.goto",
      "task.page.adopt",
      "page.snapshot",
      "page.snapshot",
      "task.finish"
    ]);
  });

  test("is idempotent by request ID and rejects stale or unauthorized callers", async () => {
    const fixture = createFixture();
    const command = createCommand({
      spaceId: fixture.space.spaceId,
      pageId: "page-1",
      expectedEpoch: fixture.leaseEpoch,
      expectedRuntimeGeneration: fixture.runtimeGeneration
    }, "page.goto", { url: "https://example.test" }, {
      requestId: "duplicate-request"
    });

    const first = await fixture.transport.send(command);
    const second = await fixture.transport.send(command);
    expect(first).toEqual(second);
    expect(fixture.transport.appliedCommands).toHaveLength(1);

    const stale = await fixture.transport.send({
      ...command,
      requestId: "stale-request",
      expectedEpoch: fixture.leaseEpoch - 1
    });
    expect(stale).toMatchObject({ status: "failed", errorCode: "LEASE_STALE" });

    const unauthorized = new LocalCommandTransport(
      fixture.leases,
      { subjectId: "other", teamId: "team-b" }
    );
    const denied = await unauthorized.send({
      ...command,
      requestId: "unauthorized-request"
    });
    expect(denied).toMatchObject({ status: "failed", errorCode: "NOT_AUTHORIZED" });
  });

  test("returns cancellation before dispatch without recording a command", async () => {
    const fixture = createFixture();
    const controller = new AbortController();
    controller.abort();
    const command = createCommand({
      spaceId: fixture.space.spaceId,
      pageId: "page-1",
      expectedEpoch: fixture.leaseEpoch,
      expectedRuntimeGeneration: fixture.runtimeGeneration
    }, "page.goto", { url: "https://example.test" });

    const receipt: Receipt = await fixture.transport.send(command, {
      signal: controller.signal
    });
    expect(receipt.status).toBe("cancelled");
    expect(fixture.transport.appliedCommands).toHaveLength(0);
  });

  test("scopes idempotency keys to their Space", async () => {
    const fixture = createFixture();
    const secondSpace = fixture.spaces.create({
      id: "space-local-transport-second",
      teamId: "team-a",
      ownerId: "owner-a",
      profileRef: "profile-second",
      location: "local"
    });
    fixture.authorization.grantOwner(secondSpace, Date.now());
    const secondLease = fixture.leases.grant({
      spaceId: secondSpace.id,
      principalId: "owner-a",
      holder: "human",
      runtimeGeneration: secondSpace.runtimeGeneration,
      nowMs: Date.now(),
      ttlMs: 60_000
    }, { subjectId: "owner-a", teamId: "team-a" });
    const requestId = "same-id-in-two-spaces";
    const firstCommand = createCommand({
      spaceId: fixture.space.spaceId,
      pageId: "page-1",
      expectedEpoch: fixture.leaseEpoch,
      expectedRuntimeGeneration: fixture.runtimeGeneration
    }, "page.goto", { url: "https://first.example.test" }, { requestId });
    const secondCommand = {
      ...firstCommand,
      spaceId: secondSpace.id,
      expectedEpoch: secondLease.epoch,
      expectedRuntimeGeneration: secondLease.runtimeGeneration,
      params: { url: "https://second.example.test" }
    };

    const first = await fixture.transport.send(firstCommand);
    const second = await fixture.transport.send(secondCommand);

    expect(first.status).toBe("applied");
    expect(second.status).toBe("applied");
    expect(fixture.transport.appliedCommands.map(({ spaceId }) => spaceId)).toEqual([
      fixture.space.spaceId,
      secondSpace.id
    ]);
  });
});
