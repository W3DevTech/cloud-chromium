import { describe, expect, test } from "bun:test";
import {
  createReceipt,
  isSuccessfulReceipt,
  isTerminalReceipt,
  protocolSchemaV1,
  serializeProtocolSchema
} from "../src";

describe("WP-01 receipt and schema contracts", () => {
  test("distinguishes accepted, applied, and unknown outcomes", () => {
    const accepted = createReceipt({
      requestId: "request-1",
      status: "accepted",
      runtimeGeneration: 1
    });
    const applied = createReceipt({
      requestId: "request-1",
      status: "applied",
      eventCursor: 4,
      result: { pages: [{ pageId: "page-1" }] },
      runtimeGeneration: 1
    });
    const unknown = createReceipt({
      requestId: "request-2",
      status: "unknown",
      errorCode: "OUTCOME_UNKNOWN",
      runtimeGeneration: 1
    });

    expect(isTerminalReceipt(accepted)).toBe(false);
    expect(isSuccessfulReceipt(applied)).toBe(true);
    expect(isTerminalReceipt(unknown)).toBe(true);
    expect(applied.eventCursor).toBe(4);
    expect(applied.result).toEqual({ pages: [{ pageId: "page-1" }] });
  });

  test("serializes the versioned schema deterministically", () => {
    const serialized = serializeProtocolSchema();

    expect(protocolSchemaV1.protocolVersion).toBe("v1");
    expect(protocolSchemaV1.entities.CommandEnvelope).toContain("expectedRuntimeGeneration");
    expect(serialized.endsWith("\n")).toBe(true);
    expect(serialized).toContain("\"ViewerGrant\"");
    expect(serialized).toContain("\"FileGrantRef\"");
    expect(serialized).toContain("file_chooser.opened");
    expect(serialized).toContain("\"RESYNC_REQUIRED\"");
  });
});
