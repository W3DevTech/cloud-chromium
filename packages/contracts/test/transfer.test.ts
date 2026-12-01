import { describe, expect, test } from "bun:test";
import {
  TransferRegistry,
  createTransfer,
  isRetryableTransfer,
  isTerminalTransferPhase,
  isValidTransferTransition,
  markTransferUncertain,
  retryTransfer,
  transitionTransfer
} from "../src/transfer";

const input = {
  transferId: "transfer-1",
  idempotencyKey: "request-1",
  sourceSpaceId: "space-local",
  destinationSpaceId: "space-cloud",
  sourcePageId: "page-1",
  sourceTabGeneration: 4,
  url: "https://example.com",
  sourceRuntimeGeneration: 3,
  nowMs: 1_000
};

function readyTransfer() {
  let record = createTransfer(input);
  record = transitionTransfer(record, "destination_allocating", { nowMs: 1_001 });
  record = transitionTransfer(record, "opening", {
    nowMs: 1_002,
    destinationRuntimeGeneration: 8
  });
  return transitionTransfer(record, "ready", {
    nowMs: 1_003,
    destinationTabId: "tab-1"
  });
}

describe("transfer contract", () => {
  test("enforces the ordered happy path and terminal phases", () => {
    let record = readyTransfer();
    expect(isValidTransferTransition(record.phase, "source_close_requested")).toBe(true);

    record = transitionTransfer(record, "source_close_requested", {
      nowMs: 1_004,
      sourceTabGeneration: 4
    });
    record = transitionTransfer(record, "completed", {
      nowMs: 1_005,
      sourceClosed: true
    });

    expect(record.phase).toBe("completed");
    expect(isTerminalTransferPhase(record.phase)).toBe(true);
    expect(record.result).toMatchObject({
      outcome: "completed",
      destinationTabId: "tab-1",
      destinationReady: true,
      sourceClosed: true,
      sourceRetained: false,
      partial: false,
      retryable: false
    });
    expect(() => transitionTransfer(record, "failed")).toThrow(
      "invalid_transfer_transition"
    );
  });

  test("guards destination identity and source-close confirmation", () => {
    let record = createTransfer(input);
    record = transitionTransfer(record, "destination_allocating");
    record = transitionTransfer(record, "opening", {
      destinationRuntimeGeneration: 8
    });

    expect(() => transitionTransfer(record, "ready")).toThrow(
      "transfer_destination_tab_required"
    );

    const ready = readyTransfer();
    const withoutDestination = {
      ...ready,
      destinationTabId: undefined,
      result: { ...ready.result, destinationTabId: undefined }
    };
    expect(() => transitionTransfer(withoutDestination, "source_close_requested")).toThrow(
      "transfer_destination_tab_required_before_source_close"
    );
    const closeRequested = transitionTransfer(ready, "source_close_requested", {
      sourceTabGeneration: 4
    });
    expect(() => transitionTransfer(closeRequested, "completed")).toThrow(
      "transfer_source_close_not_confirmed"
    );

    expect(() => transitionTransfer(ready, "source_close_requested", {
      sourceTabGeneration: 5
    })).toThrow("transfer_source_generation_mismatch");
  });

  test("marks disconnected work uncertain and retries the same phase", () => {
    const allocating = transitionTransfer(createTransfer(input), "destination_allocating");
    const uncertain = markTransferUncertain(
      allocating,
      "destination_worker_disconnected",
      1_001
    );

    expect(isRetryableTransfer(uncertain)).toBe(true);
    expect(uncertain.phase).toBe("destination_allocating");
    expect(uncertain.result).toMatchObject({
      outcome: "uncertain",
      retryable: true,
      destinationState: "unknown",
      sourceRetained: true
    });
    expect(() => transitionTransfer(uncertain, "opening")).toThrow("transfer_retry_required");

    const resumed = retryTransfer(uncertain, 1_002);
    expect(resumed.transferId).toBe(uncertain.transferId);
    expect(resumed.phase).toBe("destination_allocating");
    expect(resumed.destinationTabId).toBeUndefined();
    expect(resumed.result).toMatchObject({ outcome: "pending", retryable: false });
  });

  test("uses one idempotency key for a retry submitted with a new client ID", () => {
    const registry = new TransferRegistry();
    const first = registry.create(input);
    registry.transition(first.transferId, "destination_allocating");

    const duplicate = registry.create({ ...input, transferId: "client-retry-id" });
    expect(duplicate.transferId).toBe(first.transferId);
    expect(duplicate.phase).toBe("destination_allocating");
    expect(() => registry.create({ ...input, url: "https://other.example" })).toThrow(
      "transfer_idempotency_conflict"
    );
  });
});
