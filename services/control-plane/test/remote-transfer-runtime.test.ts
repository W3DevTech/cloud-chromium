import { expect, test } from "bun:test";
import { ContractErrorException, type CommandEnvelope } from "@cloud-chrome/contracts";
import {
  BunCommandServer,
  ChromiumTransferCoordinator,
  HttpCommandEndpoint,
  HttpRemoteTransferTabs,
  InMemoryStore,
  LeaseService,
  LocalCommandTransport,
  LocalSourceRemoteDestinationCoordinator,
  SpaceAuthorizationService,
  SpaceRegistry,
  TransferService,
  type ChromiumTransferTabs,
  type TransferRuntimeCoordinator
} from "../src";

const actor = { subjectId: "remote-move-owner", teamId: "remote-move-team" };
const url = "https://move.example.test/page";

function fixture(options: {
  loseAllocationReply?: boolean;
  takeoverAtFinalVerification?: boolean;
  navigateAtFinalVerification?: boolean;
  revokeSessionAtFinalVerification?: boolean;
} = {}) {
  const store = new InMemoryStore();
  const spaces = new SpaceRegistry();
  const authorization = new SpaceAuthorizationService(spaces);
  const leases = new LeaseService(store, authorization);
  for (const id of ["local-source", "hosted-destination"]) {
    const space = spaces.create({
      id, profileRef: id, location: id === "local-source" ? "local" : "cloud",
      teamId: actor.teamId, ownerId: actor.subjectId
    });
    authorization.grantOwner(space, Date.now());
    leases.grant({ spaceId: id, principalId: actor.subjectId, holder: "human",
      runtimeGeneration: 1, nowMs: Date.now(), ttlMs: 120_000 }, actor);
  }

  let sourceClosed = false;
  const sourceTabs: ChromiumTransferTabs = {
    allocateTransferTab: async () => { throw new Error("local_space_is_source_only"); },
    openTransferTab: async () => { throw new Error("local_space_is_source_only"); },
    transferSourceTab: async (transfer) => ({
      spaceId: "local-source", pageId: transfer.sourcePageId!, url,
      runtimeGeneration: 1, tabGeneration: 7, documentIdentity: "mac-document-7",
      lifecycleState: "open"
    }),
    closeTransferSource: async (_transfer, fence) => { fence(); sourceClosed = true; }
  };
  const remoteState: {
    epoch: number;
    pages: Array<{ pageId: string; spaceId: string; runtimeGeneration: number;
      transferGeneration: number; url: string; lifecycleState: string }>;
    created: number;
    listCalls: number;
  } = { epoch: 1, pages: [], created: 0, listCalls: 0 };
  let loseAllocationReply = options.loseAllocationReply === true;
  const commandReceipts = new Map<string, Record<string, unknown>>();
  const fetcher = async (_input: RequestInfo | URL, init?: RequestInit): Promise<Response> => {
    const command = JSON.parse(String(init?.body)) as CommandEnvelope;
    if (command.expectedEpoch !== remoteState.epoch) {
      return Response.json({ requestId: command.requestId, status: "failed", errorCode: "LEASE_STALE" });
    }
    if (command.expectedRuntimeGeneration !== 1) {
      return Response.json({ requestId: command.requestId, status: "failed", errorCode: "RUNTIME_REPLACED" });
    }
    const cached = commandReceipts.get(command.requestId);
    if (cached !== undefined) {
      return Response.json(cached);
    }
    let result: unknown;
    if (command.method === "pages.create") {
      remoteState.created += 1;
      const page = { pageId: "remote-page-1", spaceId: "hosted-destination",
        runtimeGeneration: 1, transferGeneration: 0, url: "about:blank", lifecycleState: "open" };
      remoteState.pages.push(page);
      result = { page };
    } else if (command.method === "page.goto") {
      const page = remoteState.pages.find((entry) => entry.pageId === command.pageId)!;
      page.url = (command.params as { url: string }).url;
      page.transferGeneration += 1;
      result = page;
    } else if (command.method === "pages.list") {
      remoteState.listCalls += 1;
      if (remoteState.listCalls >= 2 && options.takeoverAtFinalVerification) {
        remoteState.epoch = 2;
        return Response.json({ requestId: command.requestId, status: "failed", errorCode: "LEASE_STALE" });
      }
      if (remoteState.listCalls >= 2 && options.revokeSessionAtFinalVerification) {
        return Response.json({ requestId: command.requestId, status: "failed", errorCode: "NOT_AUTHORIZED" });
      }
      if (remoteState.listCalls >= 2 && options.navigateAtFinalVerification) {
        const page = remoteState.pages[0]!;
        page.url = "https://move.example.test/replaced";
        page.transferGeneration += 1;
      }
      result = { pages: remoteState.pages };
    } else {
      return Response.json({ requestId: command.requestId, status: "failed", errorCode: "INVALID_ARGUMENT" });
    }
    const receipt = { requestId: command.requestId, status: "applied", runtimeGeneration: 1, result };
    commandReceipts.set(command.requestId, receipt);
    if (command.method === "pages.create" && loseAllocationReply) {
      loseAllocationReply = false;
      throw new Error("simulated_lost_remote_reply");
    }
    return Response.json(receipt);
  };
  const remoteTabs = new HttpRemoteTransferTabs({
    endpoint: "https://worker.example.test/product/commands", bearerToken: "scoped-worker-session",
    spaceId: "hosted-destination", leaseEpoch: 1, runtimeGeneration: 1, fetch: fetcher
  });
  const local: TransferRuntimeCoordinator = {
    runtimeGenerationFor: (spaceId) => spaceId === "local-source" ? 1 : undefined,
    withTransferRuntime: async (spaceId, generation, operation) => {
      if (spaceId !== "local-source" || generation !== 1) {
        throw new ContractErrorException("RUNTIME_REPLACED", "Local source runtime changed");
      }
      return operation(sourceTabs);
    },
    withTransferRuntimes: async (_source, _destination, operation) =>
      operation(sourceTabs, sourceTabs)
  };
  const runtimes = new LocalSourceRemoteDestinationCoordinator(local, {
    spaceId: "hosted-destination", runtimeGeneration: 1, tabs: remoteTabs
  });
  const transfers = new TransferService(store, { spaces, authorization });
  const coordinator = new ChromiumTransferCoordinator(
    transfers, spaces, authorization, leases, runtimes
  );
  return {
    coordinator, transfers, sourceClosed: () => sourceClosed, remoteState,
    request: (transferId: string) => coordinator.requestAndExecute({
      transferId, sourceSpaceId: "local-source", destinationSpaceId: "hosted-destination",
      sourcePageId: "local-page-1", sourceRuntimeGeneration: 1, sourceTabGeneration: 7,
      sourceDocumentIdentity: "mac-document-7", url
    }, {
      actor, sourceEpoch: 1, destinationEpoch: 1, destinationRuntimeGeneration: 1,
      deadlineMs: Date.now() + 30_000
    })
  };
}

test("HTTP destination transfer checks current lease and tab before local atomic close", async () => {
  const testCase = fixture();
  const result = await testCase.request("cross-host-ready");
  expect(result.phase).toBe("completed");
  expect(testCase.sourceClosed()).toBe(true);
  expect(testCase.remoteState.created).toBe(1);
  expect(testCase.remoteState.listCalls).toBeGreaterThanOrEqual(2);
});

test("remote destination adapter uses the authenticated HTTP command endpoint", async () => {
  const store = new InMemoryStore();
  const spaces = new SpaceRegistry();
  const authorization = new SpaceAuthorizationService(spaces);
  const leases = new LeaseService(store, authorization);
  const space = spaces.create({ id: "http-destination", profileRef: "http-destination",
    location: "cloud", teamId: actor.teamId, ownerId: actor.subjectId });
  authorization.grantOwner(space, Date.now());
  leases.grant({ spaceId: space.id, principalId: actor.subjectId, holder: "human",
    runtimeGeneration: 1, nowMs: Date.now(), ttlMs: 120_000 }, actor);
  let page = {
    pageId: "http-page-1", spaceId: space.id, runtimeGeneration: 1,
    transferGeneration: 0, url: "about:blank", lifecycleState: "open"
  };
  const nativeRuntime = {
    async apply(command: CommandEnvelope) {
      if (command.method === "pages.create") {
        return { result: { page } };
      }
      if (command.method === "page.goto") {
        page = { ...page, url: (command.params as { url: string }).url,
          transferGeneration: page.transferGeneration + 1 };
        return { result: page };
      }
      if (command.method === "pages.list") {
        return { result: { pages: [page], activePageId: page.pageId } };
      }
      throw new ContractErrorException("INVALID_ARGUMENT", "unexpected command");
    }
  };
  const transport = new LocalCommandTransport(leases, actor, { nativeRuntime });
  const listener = new BunCommandServer(new HttpCommandEndpoint(transport), {
    authentication: { token: "remote-command-secret" }, hostname: "127.0.0.1", port: 0
  }).start();
  try {
    const transferId = "http-wire-move";
    const transferCreatedAtMs = Date.now();
    const allocationContext = {
      transferId, sourceSpaceId: "local-source", destinationSpaceId: space.id,
      sourceRuntimeGeneration: 1, sourceTabGeneration: 1, sourcePageId: "local-page",
      url, phase: "opening", idempotencyKey: transferId, createdAtMs: transferCreatedAtMs,
      updatedAtMs: transferCreatedAtMs,
      result: { outcome: "pending", retryable: false, destinationReady: false,
        destinationState: "opening", sourceCloseRequested: false, sourceClosed: false,
        sourceRetained: true, sourceState: "open", partial: false }
    } as const;
    let dropAllocationReply = true;
    const dropOneReply = async (
      input: RequestInfo | URL, init?: RequestInit
    ): Promise<Response> => {
      const command = JSON.parse(String(init?.body)) as CommandEnvelope;
      const response = await fetch(input, init);
      if (command.method === "pages.create" && dropAllocationReply) {
        dropAllocationReply = false;
        await response.arrayBuffer();
        throw new Error("simulated_lost_http_response");
      }
      return response;
    };
    const tabs = new HttpRemoteTransferTabs({
      endpoint: new URL("/commands", listener.url), bearerToken: "remote-command-secret",
      spaceId: space.id, leaseEpoch: 1, runtimeGeneration: 1, fetch: dropOneReply
    });
    await expect(tabs.allocateTransferTab(transferId, () => undefined, allocationContext))
      .rejects.toMatchObject({ code: "OUTCOME_UNKNOWN" });
    const restartedTabs = new HttpRemoteTransferTabs({
      endpoint: new URL("/commands", listener.url), bearerToken: "remote-command-secret",
      spaceId: space.id, leaseEpoch: 1, runtimeGeneration: 1
    });
    const destinationTabId = await restartedTabs.allocateTransferTab(
      transferId, () => undefined, allocationContext
    );
    const transfer = {
      transferId, sourceSpaceId: "local-source", destinationSpaceId: space.id,
      sourceRuntimeGeneration: 1, sourceTabGeneration: 1, sourcePageId: "local-page",
      url, destinationTabId, destinationRuntimeGeneration: 1, destinationTabGeneration: 1,
      destinationUrl: url, phase: "opening",
      idempotencyKey: transferId, result: { outcome: "pending", retryable: false,
        destinationReady: false, destinationState: "opening", sourceCloseRequested: false,
        sourceClosed: false, sourceRetained: true, sourceState: "open", partial: false },
      createdAtMs: Date.now(), updatedAtMs: Date.now()
    } as const;
    await restartedTabs.openTransferTab(transfer, () => undefined);
    await restartedTabs.verifyTransferReady(transfer, () => undefined);
    // A replacement adapter must issue a new read ID; its local sequence has
    // no relationship to cached receipts on the remote host.
    const reconnectedTabs = new HttpRemoteTransferTabs({
      endpoint: new URL("/commands", listener.url), bearerToken: "remote-command-secret",
      spaceId: space.id, leaseEpoch: 1, runtimeGeneration: 1
    });
    await reconnectedTabs.verifyTransferReady(transfer, () => undefined);
    page = { ...page, url: "https://move.example.test/replaced", transferGeneration: 2 };
    const changedTabs = new HttpRemoteTransferTabs({
      endpoint: new URL("/commands", listener.url), bearerToken: "remote-command-secret",
      spaceId: space.id, leaseEpoch: 1, runtimeGeneration: 1
    });
    await expect(changedTabs.verifyTransferReady(transfer, () => undefined)).rejects.toMatchObject({
      code: "REF_STALE"
    });
    expect(page).toMatchObject({ pageId: destinationTabId,
      url: "https://move.example.test/replaced", lifecycleState: "open" });
    expect(transport.appliedCommands.map((command) => command.method)).toEqual([
      "pages.create", "page.goto", "pages.list", "pages.list", "pages.list", "pages.list"
    ]);
  } finally {
    await listener.stop();
  }
});

test("remote destination takeover after readiness retains the source", async () => {
  const testCase = fixture({ takeoverAtFinalVerification: true });
  const result = await testCase.request("cross-host-takeover");
  expect(result.result).toMatchObject({ destinationReady: true, sourceRetained: true, sourceClosed: false });
  expect(result.failureReason).toBe("LEASE_STALE");
  expect(testCase.sourceClosed()).toBe(false);
});

test("remote destination navigation after readiness retains the source", async () => {
  const testCase = fixture({ navigateAtFinalVerification: true });
  const result = await testCase.request("cross-host-navigation");
  expect(result.result).toMatchObject({ destinationReady: true, sourceRetained: true, sourceClosed: false });
  expect(result.failureReason).toBe("REF_STALE");
  expect(testCase.sourceClosed()).toBe(false);
});

test("remote adapter rejects credentialed, redirected-by-configuration, and non-HTTPS endpoints", () => {
  for (const endpoint of [
    "ftp://localhost/commands",
    "http://worker.example.test/commands",
    "https://user:password@worker.example.test/commands",
    "https://worker.example.test/commands?token=leak",
    "https://worker.example.test/commands#fragment"
  ]) {
    expect(() => new HttpRemoteTransferTabs({
      endpoint, bearerToken: "secret", spaceId: "cloud", leaseEpoch: 1, runtimeGeneration: 1
    })).toThrow();
  }
});

test("remote session revocation after readiness retains the source", async () => {
  const testCase = fixture({ revokeSessionAtFinalVerification: true });
  const result = await testCase.request("cross-host-session-revoked");
  expect(result.result).toMatchObject({ destinationReady: true, sourceRetained: true, sourceClosed: false });
  expect(result.failureReason).toBe("NOT_AUTHORIZED");
  expect(testCase.sourceClosed()).toBe(false);
});

test("lost remote allocation reply retries the same idempotent command and retains source while uncertain", async () => {
  const testCase = fixture({ loseAllocationReply: true });
  const first = await testCase.request("cross-host-lost-reply");
  expect(first.result).toMatchObject({ outcome: "uncertain", retryable: true, sourceRetained: true });
  expect(testCase.sourceClosed()).toBe(false);
  const second = await testCase.coordinator.execute("cross-host-lost-reply", {
    actor, sourceEpoch: 1, destinationEpoch: 1, destinationRuntimeGeneration: 1,
    deadlineMs: Date.now() + 30_000
  });
  expect(second.phase).toBe("completed");
  expect(testCase.remoteState.created).toBe(1);
  expect(testCase.sourceClosed()).toBe(true);
});
