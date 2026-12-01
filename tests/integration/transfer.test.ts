import { describe, expect, test } from "bun:test";
import type { TransferRecord } from "../../packages/contracts/src";
import {
  SpaceAuthorizationService,
  SpaceRegistry,
  InMemoryStore,
  TransferOutcomeUnknownError,
  TransferService,
  type TransferExecutionAdapter,
  type TransferSourceTab
} from "../../services/control-plane/src";

const principal = { subjectId: "agent-a", teamId: "team-a" };

class IntegrationTransferAdapter implements TransferExecutionAdapter {
  allocationCount = 0;
  openedTabIds: Array<string | undefined> = [];
  closeError = false;
  disconnectOpening = true;
  source: TransferSourceTab = {
    spaceId: "space-a",
    pageId: "page-a",
    runtimeGeneration: 1,
    tabGeneration: 2,
    lifecycleState: "open"
  };

  allocateDestination(): { destinationRuntimeGeneration: number; destinationTabId: string } {
    this.allocationCount += 1;
    return {
      destinationRuntimeGeneration: 1,
      destinationTabId: "tab-destination-1"
    };
  }

  openDestination(input: {
    transfer: TransferRecord;
    existingDestinationTabId?: string;
  }): { destinationTabId: string; destinationRuntimeGeneration: number } {
    this.openedTabIds.push(input.existingDestinationTabId);
    if (this.disconnectOpening) {
      this.disconnectOpening = false;
      throw new TransferOutcomeUnknownError("opening_disconnect");
    }
    return {
      destinationTabId: input.existingDestinationTabId ?? "tab-destination-1",
      destinationRuntimeGeneration: input.transfer.destinationRuntimeGeneration ?? 1
    };
  }

  sourceTab(): TransferSourceTab {
    return { ...this.source };
  }

  closeSource(): void {
    if (this.closeError) {
      throw new Error("source_close_failed");
    }
    this.source = { ...this.source, lifecycleState: "closed" };
  }
}

function createTransferService(): TransferService {
  const spaces = new SpaceRegistry();
  const source = spaces.create({
    id: "space-a",
    teamId: "team-a",
    ownerId: "owner-a",
    profileRef: "profile-a",
    location: "local"
  });
  const destination = spaces.create({
    id: "space-b",
    teamId: "team-a",
    ownerId: "owner-b",
    profileRef: "profile-b",
    location: "cloud"
  });
  const authorization = new SpaceAuthorizationService(spaces);
  authorization.grantOwner(source, 1);
  authorization.grantOwner(destination, 1);
  authorization.grant({
    spaceId: source.id,
    subjectId: principal.subjectId,
    teamId: principal.teamId,
    role: "agent",
    nowMs: 2
  }, { subjectId: source.ownerId, teamId: source.teamId });
  authorization.grant({
    spaceId: destination.id,
    subjectId: principal.subjectId,
    teamId: principal.teamId,
    role: "agent",
    nowMs: 2
  }, { subjectId: destination.ownerId, teamId: destination.teamId });
  return new TransferService(new InMemoryStore(), { spaces, authorization });
}

function request(transfers: TransferService, transferId: string) {
  return transfers.request({
    transferId,
    idempotencyKey: "integration-move-1",
    sourceSpaceId: "space-a",
    destinationSpaceId: "space-b",
    sourcePageId: "page-a",
    sourceTabGeneration: 2,
    sourceRuntimeGeneration: 1,
    url: "https://example.test",
    nowMs: 10,
    actor: principal
  });
}

describe("cross-package transfer integration", () => {
  test("keeps one transfer and one destination through an uncertain retry", () => {
    const transfers = createTransferService();
    const adapter = new IntegrationTransferAdapter();
    const first = request(transfers, "integration-transfer");

    const uncertain = transfers.execute(first.transferId, adapter, principal, 20);
    expect(uncertain.result).toMatchObject({ outcome: "uncertain", retryable: true });
    expect(uncertain.destinationTabId).toBe("tab-destination-1");

    const retryRequest = request(transfers, "new-client-generated-id");
    expect(retryRequest.transferId).toBe(first.transferId);
    transfers.retry(retryRequest.transferId, principal, 21);
    const completed = transfers.execute(retryRequest.transferId, adapter, principal, 22);

    expect(completed.phase).toBe("completed");
    expect(completed.result.sourceClosed).toBe(true);
    expect(adapter.allocationCount).toBe(1);
    expect(adapter.openedTabIds).toEqual(["tab-destination-1", "tab-destination-1"]);
  });

  test("returns an honest partial result when only source close fails", () => {
    const transfers = createTransferService();
    const adapter = new IntegrationTransferAdapter();
    adapter.disconnectOpening = false;
    adapter.closeError = true;

    const failed = transfers.execute(
      request(transfers, "integration-partial").transferId,
      adapter,
      principal,
      30
    );

    expect(failed.phase).toBe("failed");
    expect(failed.result).toMatchObject({
      outcome: "partial",
      destinationReady: true,
      sourceClosed: false,
      sourceRetained: true,
      partial: true
    });
    expect(adapter.source.lifecycleState).toBe("open");
  });
});
