import { describe, expect, test } from "bun:test";
import {
  ContractErrorException,
  type CommandEnvelope,
  type Receipt,
  type Task
} from "@cloud-chrome/contracts";
import {
  CloudChromeClient,
  JsonTaskSession,
  JsonTaskStore,
  ResumedTaskHandle,
  type CommandDispatchOptions,
  type TaskFileAdapter
} from "../src";

class MemoryFileAdapter implements TaskFileAdapter {
  contents?: string;

  async read(_path: string): Promise<string | undefined> {
    return this.contents;
  }

  async write(_path: string, contents: string): Promise<void> {
    this.contents = contents;
  }
}

class NoopTransport {
  async send<TParams>(
    command: CommandEnvelope<TParams>,
    _options?: CommandDispatchOptions
  ): Promise<Receipt> {
    return {
      requestId: command.requestId,
      status: "applied",
      runtimeGeneration: command.expectedRuntimeGeneration
    };
  }
}

function createTask(state: Task["state"] = "active"): Task {
  return {
    id: "task-a",
    spaceId: "space-a",
    createdBy: "agent-a",
    state,
    pages: {
      checkout: {
        label: "checkout",
        pageId: "page-1",
        adopted: true,
        keepOnFinish: true
      }
    }
  };
}

function expectInvalidArgument(error: unknown): void {
  expect(error).toBeInstanceOf(ContractErrorException);
  expect((error as ContractErrorException).code).toBe("INVALID_ARGUMENT");
}

describe("SDK JSON task session", () => {
  test("interrupts explicitly and restores stable page labels with a fresh scope", async () => {
    const adapter = new MemoryFileAdapter();
    const store = new JsonTaskStore("tasks.json", adapter);
    await store.save(createTask());
    const session = new JsonTaskSession(
      new CloudChromeClient(new NoopTransport()),
      store
    );

    expect((await session.interruptForRestart("space-a")).map((task) => task.state)).toEqual([
      "interrupted"
    ]);

    const resumed = await session.resume(
      { spaceId: "space-a", epoch: 8, runtimeGeneration: 13 },
      "task-a"
    );

    expect(resumed).toBeInstanceOf(ResumedTaskHandle);
    expect(resumed.persistedTask).toEqual(createTask("active"));
    const page = resumed.pageByLabel("checkout", 4);
    expect(page.pageId).toBe("page-1");
    expect(page.taskId).toBe("task-a");
    expect(page.spaceId).toBe("space-a");
    expect(page.epoch).toBe(8);
    expect(page.runtimeGeneration).toBe(13);
    expect(page.documentGeneration).toBe(4);
    expect((await store.get("space-a", "task-a"))?.state).toBe("active");
    expect((await store.get("space-a", "task-a"))?.pages.checkout.label).toBe("checkout");
  });

  test("refuses an active task until interruption is explicit", async () => {
    const adapter = new MemoryFileAdapter();
    const store = new JsonTaskStore("tasks.json", adapter);
    await store.save(createTask());
    const session = new JsonTaskSession(
      new CloudChromeClient(new NoopTransport()),
      store
    );

    try {
      await session.resume(
        { spaceId: "space-a", epoch: 2, runtimeGeneration: 3 },
        "task-a"
      );
      throw new Error("expected active task refusal");
    } catch (error) {
      expectInvalidArgument(error);
    }
    expect((await store.get("space-a", "task-a"))?.state).toBe("active");
  });

  test("rejects missing and terminal tasks with stable contract errors", async () => {
    const adapter = new MemoryFileAdapter();
    const store = new JsonTaskStore("tasks.json", adapter);
    await store.save(createTask("finished"));
    await store.save({ ...createTask("cancelled"), id: "task-cancelled" });
    const session = new JsonTaskSession(
      new CloudChromeClient(new NoopTransport()),
      store
    );
    const scope = { spaceId: "space-a", epoch: 2, runtimeGeneration: 3 };

    for (const taskId of ["missing", "task-a", "task-cancelled"]) {
      try {
        await session.resume(scope, taskId);
        throw new Error("expected task refusal");
      } catch (error) {
        expectInvalidArgument(error);
      }
    }
  });

  test("rejects invalid scopes and page labels", async () => {
    const adapter = new MemoryFileAdapter();
    const store = new JsonTaskStore("tasks.json", adapter);
    await store.save(createTask());
    const session = new JsonTaskSession(
      new CloudChromeClient(new NoopTransport()),
      store
    );

    await session.interruptForRestart("space-a");
    const resumed = await session.resume(
      { spaceId: "space-a", epoch: 2, runtimeGeneration: 3 },
      "task-a"
    );

    for (const operation of [
      () => resumed.pageByLabel(""),
      () => resumed.pageByLabel("missing"),
      () => resumed.pageByLabel("checkout", -1)
    ]) {
      try {
        operation();
        throw new Error("expected page label refusal");
      } catch (error) {
        expectInvalidArgument(error);
      }
    }

    for (const scope of [
      { spaceId: "", epoch: 2, runtimeGeneration: 3 },
      { spaceId: "space-a", epoch: -1, runtimeGeneration: 3 },
      { spaceId: "space-a", epoch: 2, runtimeGeneration: -1 }
    ]) {
      try {
        await session.resume(scope, "task-a");
        throw new Error("expected scope refusal");
      } catch (error) {
        expectInvalidArgument(error);
      }
    }
  });
});
