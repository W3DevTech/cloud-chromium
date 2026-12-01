import { describe, expect, test } from "bun:test";
import { EventLog } from "../src/events";

describe("event log contract", () => {
  test("keeps monotonic cursors and requests resync after retention expires", () => {
    const log = new EventLog<{ value: number }>({ maxRecords: 2, nowMs: () => 1_000 });

    expect(log.append("first", { value: 1 }).cursor).toBe(1);
    expect(log.append("second", { value: 2 }).cursor).toBe(2);
    expect(log.append("third", { value: 3 }).cursor).toBe(3);

    const replay = log.replay(1);
    expect(replay.status).toBe("ok");
    if (replay.status === "ok") {
      expect(replay.events.map((event) => event.cursor)).toEqual([2, 3]);
      expect(replay.latestCursor).toBe(3);
      expect(replay.oldestCursor).toBe(2);
    }

    const expired = log.replay(0);
    expect(expired).toEqual({
      status: "resync_required",
      reason: "cursor_expired",
      requestedCursor: 0,
      oldestCursor: 2,
      latestCursor: 3
    });
  });

  test("replaying from the latest cursor returns an empty success", () => {
    const log = new EventLog({ maxRecords: 2 });
    log.append("ready", {});

    expect(log.replay(log.latestCursor)).toMatchObject({
      status: "ok",
      events: [],
      latestCursor: 1
    });
  });

  test("binds records to one Space and runtime scope", () => {
    const log = new EventLog({
      spaceId: "space-1",
      runtimeGeneration: 3,
      maxRecords: 2,
      nowMs: () => 1_000
    });

    const event = log.append("ready", {});

    expect(event.spaceId).toBe("space-1");
    expect(event.runtimeGeneration).toBe(3);
    expect(() => log.append({ spaceId: "space-2", type: "wrong", payload: {} })).toThrow(
      "event_space_mismatch"
    );
    expect(() =>
      log.append({ runtimeGeneration: 4, type: "wrong", payload: {} })
    ).toThrow("event_runtime_generation_mismatch");
  });
});
