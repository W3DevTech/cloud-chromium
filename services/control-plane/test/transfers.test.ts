import { describe, expect, test } from "bun:test";
import type { TransferRecord } from "@cloud-chrome/contracts";
import {
  InMemoryStore,
  SpaceAuthorizationService,
  SpaceRegistry,
  TransferOutcomeUnknownError,
  TransferService,
  type TransferDestinationAllocation,
  type TransferDestinationOpen,
  type TransferExecutionAdapter,
  type TransferSourceTab
} from "../src";

const actor = { subjectId: "operator-a", teamId: "team-a" };

interface TransferFixture {
  transfers: TransferService;
  spaces: SpaceRegistry;
  sourceSpaceId: string;
  destinationSpaceId: string;
  otherTeamSpaceId: string;
}

class FakeTransferAdapter implements TransferExecutionAdapter {
  readonly allocationCalls: string[] = [];
  reconcileCalls = 0;
  readonly openCalls: Array<string | undefined> = [];
  closeCalls = 0;
  sourceReads = 0;
  source: TransferSourceTab = {
    spaceId: "space-source",
    pageId: "page-source",
    runtimeGeneration: 1,
    tabGeneration: 7,
    lifecycleState: "open"
  };
  failAllocation?: "known" | "unknown";
  failOpening?: "known" | "unknown";
  failClose?: "known" | "unknown";
  reconciledAllocation?: TransferDestinationAllocation;
  navigateAfterFirstSourceRead = false;
  replaceRuntimeAfterFirstSourceRead = false;

  allocateDestination(input: { transfer: TransferRecord }): TransferDestinationAllocation {
    this.allocationCalls.push(input.transfer.transferId);
    if (this.failAllocation === "unknown") {
      this.failAllocation = undefined;
      throw new TransferOutcomeUnknownError("destination_allocation_disconnected");
    }
    if (this.failAllocation === "known") {
      this.failAllocation = undefined;
      throw new Error("destination_allocation_failed");
    }
    return {
      destinationRuntimeGeneration: 4,
      destinationTabId: "destination-tab-1"
    };
  }

  reconcileDestination(): TransferDestinationAllocation | undefined {
    this.reconcileCalls += 1;
    return this.reconciledAllocation;
  }

  openDestination(input: {
    transfer: TransferRecord;
    existingDestinationTabId?: string;
  }): TransferDestinationOpen {
    this.openCalls.push(input.existingDestinationTabId);
    if (this.failOpening === "unknown") {
      this.failOpening = undefined;
      throw new TransferOutcomeUnknownError("destination_open_disconnected");
    }
    if (this.failOpening === "known") {
      this.failOpening = undefined;
      throw new Error("destination_open_failed");
    }
    return {
      destinationTabId: input.existingDestinationTabId ?? "destination-tab-1",
      destinationRuntimeGeneration: 4
    };
  }

  sourceTab(): TransferSourceTab {
    this.sourceReads += 1;
    if (this.navigateAfterFirstSourceRead && this.sourceReads === 2) {
      this.source = { ...this.source, tabGeneration: this.source.tabGeneration + 1 };
    }
    if (this.replaceRuntimeAfterFirstSourceRead && this.sourceReads === 2) {
      this.source = { ...this.source, runtimeGeneration: this.source.runtimeGeneration + 1 };
    }
    return { ...this.source };
  }

  closeSource(): void {
    this.closeCalls += 1;
    if (this.failClose === "unknown") {
      this.failClose = undefined;
      throw new TransferOutcomeUnknownError("source_close_disconnected");
    }
    if (this.failClose === "known") {
      this.failClose = undefined;
      throw new Error("source_close_failed");
    }
    this.source = { ...this.source, lifecycleState: "closed" };
  }
}

function createFixture(): TransferFixture {
  const spaces = new SpaceRegistry();
  const source = spaces.create({
    id: "space-source",
    teamId: "team-a",
    ownerId: "owner-source",
    profileRef: "profile-source",
    location: "local",
    runtimeGeneration: 1
  });
  const destination = spaces.create({
    id: "space-destination",
    teamId: "team-a",
    ownerId: "owner-destination",
    profileRef: "profile-destination",
    location: "cloud",
    runtimeGeneration: 1
  });
  const otherTeam = spaces.create({
    id: "space-other-team",
    teamId: "team-b",
    ownerId: "owner-other",
    profileRef: "profile-other",
    location: "cloud",
    runtimeGeneration: 1
  });
  const authorization = new SpaceAuthorizationService(spaces);
  authorization.grantOwner(source, 1_000);
  authorization.grantOwner(destination, 1_000);
  authorization.grantOwner(otherTeam, 1_000);
  authorization.grant({
    spaceId: source.id,
    subjectId: actor.subjectId,
    teamId: actor.teamId,
    role: "agent",
    nowMs: 1_001
  }, { subjectId: source.ownerId, teamId: source.teamId });
  authorization.grant({
    spaceId: destination.id,
    subjectId: actor.subjectId,
    teamId: actor.teamId,
    role: "agent",
    nowMs: 1_001
  }, { subjectId: destination.ownerId, teamId: destination.teamId });

  return {
    transfers: new TransferService(new InMemoryStore(), { spaces, authorization }),
    spaces,
    sourceSpaceId: source.id,
    destinationSpaceId: destination.id,
    otherTeamSpaceId: otherTeam.id
  };
}

function requestTransfer(fixture: TransferFixture, transferId = "transfer-1") {
  return fixture.transfers.request({
    transferId,
    idempotencyKey: "move-request-1",
    sourceSpaceId: fixture.sourceSpaceId,
    destinationSpaceId: fixture.destinationSpaceId,
    sourcePageId: "page-source",
    sourceTabGeneration: 7,
    sourceRuntimeGeneration: 1,
    url: "https://example.test",
    nowMs: 1_000,
    actor
  });
}

describe("control-plane transfer state and recovery", () => {
  test("runs the guarded URL-only lifecycle and records both generations", () => {
    const fixture = createFixture();
    const adapter = new FakeTransferAdapter();
    const initial = requestTransfer(fixture);

    const completed = fixture.transfers.execute(initial.transferId, adapter, actor, 2_000);

    expect(completed.phase).toBe("completed");
    expect(completed.destinationTabId).toBe("destination-tab-1");
    expect(completed.destinationRuntimeGeneration).toBe(4);
    expect(completed.sourceTabGeneration).toBe(7);
    expect(completed.result).toMatchObject({
      outcome: "completed",
      destinationReady: true,
      sourceClosed: true,
      sourceRetained: false,
      partial: false,
      retryable: false
    });
    expect(adapter.closeCalls).toBe(1);
  });

  test("deduplicates a disconnected opening retry and reuses its destination tab", () => {
    const fixture = createFixture();
    const adapter = new FakeTransferAdapter();
    adapter.failOpening = "unknown";
    const first = requestTransfer(fixture);

    const uncertain = fixture.transfers.execute(first.transferId, adapter, actor, 2_000);
    expect(uncertain.phase).toBe("opening");
    expect(uncertain.result).toMatchObject({ outcome: "uncertain", retryable: true });
    expect(uncertain.destinationTabId).toBe("destination-tab-1");

    const duplicate = requestTransfer(fixture, "client-retry-id");
    expect(duplicate.transferId).toBe(first.transferId);
    expect(duplicate.destinationTabId).toBe(uncertain.destinationTabId);

    fixture.transfers.retry(duplicate.transferId, actor, 2_001);
    const completed = fixture.transfers.execute(duplicate.transferId, adapter, actor, 2_002);
    expect(completed.phase).toBe("completed");
    expect(completed.transferId).toBe(first.transferId);
    expect(adapter.allocationCalls).toEqual([first.transferId]);
    expect(adapter.openCalls).toEqual(["destination-tab-1", "destination-tab-1"]);
  });

  test("reconciles an uncertain allocation before retrying allocation", () => {
    const fixture = createFixture();
    const adapter = new FakeTransferAdapter();
    adapter.failAllocation = "unknown";
    adapter.reconciledAllocation = {
      destinationRuntimeGeneration: 4,
      destinationTabId: "destination-tab-1"
    };
    const first = requestTransfer(fixture);

    const uncertain = fixture.transfers.execute(first.transferId, adapter, actor, 2_000);
    expect(uncertain.phase).toBe("destination_allocating");
    fixture.transfers.retry(first.transferId, actor, 2_001);
    const completed = fixture.transfers.execute(first.transferId, adapter, actor, 2_002);

    expect(completed.phase).toBe("completed");
    expect(adapter.allocationCalls).toEqual([first.transferId]);
    expect(adapter.reconcileCalls).toBe(1);
    expect(adapter.openCalls).toEqual(["destination-tab-1"]);
  });

  test("denies cross-team, missing-Space, and non-member moves", () => {
    const fixture = createFixture();

    expect(() => fixture.transfers.request({
      transferId: "wrong-team",
      idempotencyKey: "wrong-team-request",
      sourceSpaceId: fixture.sourceSpaceId,
      destinationSpaceId: fixture.otherTeamSpaceId,
      url: "https://example.test",
      sourceRuntimeGeneration: 1,
      actor
    })).toThrow();

    expect(() => fixture.transfers.request({
      transferId: "missing-space",
      idempotencyKey: "missing-space-request",
      sourceSpaceId: fixture.sourceSpaceId,
      destinationSpaceId: "space-does-not-exist",
      url: "https://example.test",
      sourceRuntimeGeneration: 1,
      actor
    })).toThrow();

    expect(() => fixture.transfers.request({
      transferId: "not-a-member",
      idempotencyKey: "not-a-member-request",
      sourceSpaceId: fixture.sourceSpaceId,
      destinationSpaceId: fixture.destinationSpaceId,
      url: "https://example.test",
      sourceRuntimeGeneration: 1,
      actor: { subjectId: "outsider", teamId: "team-a" }
    })).toThrow();
  });

  test("fails safely when the source navigates before the close fence", () => {
    const fixture = createFixture();
    const adapter = new FakeTransferAdapter();
    adapter.navigateAfterFirstSourceRead = true;
    const initial = requestTransfer(fixture);

    const failed = fixture.transfers.execute(initial.transferId, adapter, actor, 2_000);

    expect(failed.phase).toBe("failed");
    expect(failed.failureReason).toBe("REF_STALE");
    expect(failed.result).toMatchObject({
      outcome: "partial",
      destinationTabId: "destination-tab-1",
      destinationReady: true,
      sourceClosed: false,
      sourceRetained: true,
      partial: true
    });
    expect(adapter.closeCalls).toBe(0);
  });

  test("fails safely when the source runtime is replaced", () => {
    const fixture = createFixture();
    const adapter = new FakeTransferAdapter();
    adapter.replaceRuntimeAfterFirstSourceRead = true;

    const failed = fixture.transfers.execute(
      requestTransfer(fixture).transferId,
      adapter,
      actor,
      2_000
    );

    expect(failed.phase).toBe("failed");
    expect(failed.failureReason).toBe("RUNTIME_REPLACED");
    expect(failed.result.sourceRetained).toBe(true);
    expect(adapter.closeCalls).toBe(0);
  });

  test("reports partial completion and preserves both tabs on known source-close failure", () => {
    const fixture = createFixture();
    const adapter = new FakeTransferAdapter();
    adapter.failClose = "known";

    const failed = fixture.transfers.execute(
      requestTransfer(fixture).transferId,
      adapter,
      actor,
      2_000
    );

    expect(failed.phase).toBe("failed");
    expect(failed.result).toMatchObject({
      outcome: "partial",
      destinationReady: true,
      destinationTabId: "destination-tab-1",
      sourceClosed: false,
      sourceRetained: true,
      sourceState: "open",
      partial: true,
      retryable: false
    });
    expect(adapter.source.lifecycleState).toBe("open");
  });

  test("keeps disconnects retryable at allocation, opening, and source close", () => {
    const cases: Array<{
      name: string;
      configure: (adapter: FakeTransferAdapter) => void;
      phase: TransferRecord["phase"];
    }> = [
      {
        name: "allocation",
        configure: (adapter) => { adapter.failAllocation = "unknown"; },
        phase: "destination_allocating"
      },
      {
        name: "opening",
        configure: (adapter) => { adapter.failOpening = "unknown"; },
        phase: "opening"
      },
      {
        name: "source close",
        configure: (adapter) => { adapter.failClose = "unknown"; },
        phase: "source_close_requested"
      }
    ];

    for (const currentCase of cases) {
      const fixture = createFixture();
      const adapter = new FakeTransferAdapter();
      currentCase.configure(adapter);

      const uncertain = fixture.transfers.execute(
        requestTransfer(fixture).transferId,
        adapter,
        actor,
        2_000
      );

      expect(uncertain.phase, currentCase.name).toBe(currentCase.phase);
      expect(uncertain.result, currentCase.name).toMatchObject({
        outcome: "uncertain",
        retryable: true
      });
      expect(uncertain.result.sourceRetained, currentCase.name).toBe(true);
    }
  });

  test("records a guarded source-close request before invoking the close callback", () => {
    const fixture = createFixture();
    const initial = requestTransfer(fixture);
    fixture.transfers.advance(initial.transferId, "destination_allocating", undefined, 1_001, actor);
    fixture.transfers.advance(initial.transferId, "opening", {
      destinationRuntimeGeneration: 4,
      actor,
      nowMs: 1_002
    });
    fixture.transfers.advance(initial.transferId, "ready", "destination-tab-1", 1_003, actor);

    const source = {
      spaceId: fixture.sourceSpaceId,
      pageId: "page-source",
      runtimeGeneration: 1,
      tabGeneration: 7,
      lifecycleState: "open" as const
    };
    const requested = fixture.transfers.requestSourceClose(
      initial.transferId,
      source,
      actor,
      1_004
    );
    expect(requested.phase).toBe("source_close_requested");
    expect(requested.destinationTabId).toBe("destination-tab-1");

    let closed = false;
    const completed = fixture.transfers.completeSourceClose(
      initial.transferId,
      source,
      () => { closed = true; },
      actor,
      1_005
    );
    expect(closed).toBe(true);
    expect(completed.phase).toBe("completed");
  });

  test("does not close a replacement after a source-close request", () => {
    const fixture = createFixture();
    const initial = requestTransfer(fixture);
    fixture.transfers.advance(initial.transferId, "destination_allocating", undefined, 1_001, actor);
    fixture.transfers.advance(initial.transferId, "opening", {
      destinationRuntimeGeneration: 4,
      actor,
      nowMs: 1_002
    });
    fixture.transfers.advance(initial.transferId, "ready", "destination-tab-1", 1_003, actor);
    const source = {
      spaceId: fixture.sourceSpaceId,
      pageId: "page-source",
      runtimeGeneration: 1,
      tabGeneration: 7,
      lifecycleState: "open" as const
    };
    fixture.transfers.requestSourceClose(initial.transferId, source, actor, 1_004);

    let closeCalled = false;
    expect(() => fixture.transfers.completeSourceClose(
      initial.transferId,
      { ...source, tabGeneration: 8 },
      () => { closeCalled = true; },
      actor,
      1_005
    )).toThrow("Source tab generation is stale");
    expect(closeCalled).toBe(false);
    expect(fixture.transfers.get(initial.transferId)).toMatchObject({
      phase: "failed",
      result: {
        outcome: "partial",
        destinationReady: true,
        sourceRetained: true,
        sourceClosed: false
      }
    });
  });
});
