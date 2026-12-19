import { describe, expect, test } from "bun:test";
import { InMemoryStore, TaskRegistry } from "../src";

describe("control-plane Task registry", () => {
  test("resumes durable Task labels across handles and preserves explicit keep rules", () => {
    const tasks = new TaskRegistry(new InMemoryStore());
    const created = tasks.create({ spaceId: "space-a", createdBy: "agent-a" });
    tasks.bindPage(created.spaceId, created.id, "checkout", "page-1", true);
    tasks.adoptPage(created.spaceId, created.id, "checkout");

    const resumed = tasks.resume("space-a", created.id);
    expect(resumed.id).toBe(created.id);
    expect(resumed.pages.checkout).toMatchObject({
      pageId: "page-1",
      adopted: true,
      keepOnFinish: true
    });
    expect(tasks.list("space-a").map((task) => task.id)).toEqual([created.id]);
    expect(tasks.get("space-b", created.id)).toBeUndefined();
  });

  test("a Task name is optional, survives interrupt and resume, and old Tasks have none", () => {
    const tasks = new TaskRegistry(new InMemoryStore());
    const plain = tasks.create({ spaceId: "space-a", createdBy: "agent-a" });
    const named = tasks.create({ spaceId: "space-a", createdBy: "agent-a", name: "Book a train" });
    expect(plain).not.toHaveProperty("name");
    expect(tasks.interrupt("space-a", named.id).name).toBe("Book a train");
    expect(tasks.resume("space-a", named.id).name).toBe("Book a train");
    expect(() => tasks.create({ spaceId: "space-a", createdBy: "agent-a", name: "x".repeat(201) })).toThrow();
  });

  test("marks active Tasks interrupted on restart and resumes them explicitly", () => {
    const tasks = new TaskRegistry(new InMemoryStore());
    const first = tasks.create({ spaceId: "space-a", createdBy: "agent-a" });
    const second = tasks.create({ spaceId: "space-a", createdBy: "agent-a" });
    tasks.finish("space-a", second.id, []);

    expect(tasks.interruptForRestart("space-a").map((task) => task.id)).toEqual([first.id]);
    expect(tasks.get("space-a", first.id)?.state).toBe("interrupted");
    expect(tasks.resume("space-a", first.id).state).toBe("active");
    expect(tasks.get("space-a", second.id)?.state).toBe("finished");
  });

  test("does not mutate terminal Tasks or cross Space scopes", () => {
    const tasks = new TaskRegistry(new InMemoryStore());
    const task = tasks.create({ spaceId: "space-a", createdBy: "agent-a" });
    tasks.cancel("space-a", task.id);

    expect(() => tasks.bindPage("space-a", task.id, "page", "page-1")).toThrow();
    expect(() => tasks.require("space-b", task.id)).toThrow();
  });
});
