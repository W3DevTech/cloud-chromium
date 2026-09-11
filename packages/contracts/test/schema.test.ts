import { describe, expect, test } from "bun:test";
import type { CommandEnvelope } from "../src";

describe("command envelope shape", () => {
  test("requires v1 protocol and scoped fields", () => {
    const command: CommandEnvelope<{ url: string }> = {
      protocolVersion: "v1",
      requestId: "req-1",
      spaceId: "space-1",
      expectedEpoch: 1,
      expectedRuntimeGeneration: 1,
      method: "page.goto",
      params: { url: "https://example.com" },
      deadlineMs: 5_000
    };

    expect(command.protocolVersion).toBe("v1");
    expect(command.spaceId).toBe("space-1");
  });
});
