import { describe, expect, test } from "bun:test";
import type { Task } from "@cloud-chrome/contracts";
import { JsonTaskStore, type TaskFileAdapter } from "../src";

class MemoryFileAdapter implements TaskFileAdapter {
  contents?: string;

  async read(): Promise<string | undefined> {
    return this.contents;
  }

  async write(_path: string, contents: string): Promise<void> {
    this.contents = contents;
  }
}

describe("SDK JSON Task store", () => {
  test("reloads the same Task across store instances and preserves page labels", async () => {
    const adapter = new MemoryFileAdapter();
    const first = new JsonTaskStore("tasks.json", adapter);
    const task: Task = {
      id: "task-a",
      spaceId: "space-a",
      createdBy: "agent-a",
      state: "active",
      pages: {
        checkout: {
          label: "checkout",
          pageId: "page-1",
          adopted: true,
          keepOnFinish: true
        }
      }
    };

    await first.save(task);
    const second = new JsonTaskStore("tasks.json", adapter);
    expect(await second.get("space-a", "task-a")).toEqual(task);
    expect(await second.get("space-b", "task-a")).toBeUndefined();
    expect(await second.list("space-a")).toEqual([task]);
  });

  test("marks active Tasks interrupted exactly once on restart", async () => {
    const adapter = new MemoryFileAdapter();
    const store = new JsonTaskStore("tasks.json", adapter);
    await store.save({
      id: "task-a",
      spaceId: "space-a",
      createdBy: "agent-a",
      state: "active",
      pages: {}
    });
    await store.save({
      id: "task-b",
      spaceId: "space-a",
      createdBy: "agent-a",
      state: "finished",
      pages: {}
    });

    expect((await store.interruptForRestart("space-a")).map((task) => task.id)).toEqual(["task-a"]);
    expect((await store.get("space-a", "task-a"))?.state).toBe("interrupted");
    expect(await store.interruptForRestart("space-a")).toEqual([]);
    expect((await store.get("space-a", "task-b"))?.state).toBe("finished");
  });

  test("rejects corrupt persisted state", async () => {
    const adapter = new MemoryFileAdapter();
    adapter.contents = "{not-json";
    const store = new JsonTaskStore("tasks.json", adapter);
    await expect(store.list("space-a")).rejects.toThrow("Task store JSON is invalid");
  });
});
