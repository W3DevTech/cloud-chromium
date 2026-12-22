import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { expect, test } from "bun:test";
import type { CommandEnvelope, PageSummary, TransferRecord } from "@cloud-chrome/contracts";
import {
  ChromiumRuntime,
  ChromiumSpaceRuntimeManager,
  ChromiumTransferCoordinator,
  InMemoryStore,
  LeaseService,
  SpaceAuthorizationService,
  SpaceRegistry,
  TransferOutcomeUnknownError,
  TransferService
} from "../src";

const executablePath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;

test.skipIf(executablePath === undefined)("real Linux Chromium URL transfer: readiness, isolated accounts, retry, navigation and partial close", async () => {
  const root = await mkdtemp(join(tmpdir(), "cloud-chrome-wp08-"));
  let releaseDestination!: () => void;
  let destinationRequested!: () => void;
  const requested = new Promise<void>((resolve) => { destinationRequested = resolve; });
  const release = new Promise<void>((resolve) => { releaseDestination = resolve; });
  const server = Bun.serve({
    hostname: "127.0.0.1", port: 0,
    async fetch(request: Request) {
      const path = new URL(request.url).pathname;
      const account = request.headers.get("cookie")?.includes("fixture-account=B") ? "B" : "A";
      if (path === "/delayed") {
        destinationRequested();
        await release;
      }
      return new Response(`<title>fixture-account-${account}</title><body>URL-only fixture</body>`, {
        headers: { "content-type": "text/html", ...(path === "/login-b"
          ? { "set-cookie": "fixture-account=B; Path=/; HttpOnly; SameSite=Lax" }
          : path === "/login-a" ? { "set-cookie": "fixture-account=A; Path=/; HttpOnly; SameSite=Lax" } : {}) }
      });
    }
  });
  const store = new InMemoryStore();
  const spaces = new SpaceRegistry();
  const authorization = new SpaceAuthorizationService(spaces);
  const leases = new LeaseService(store, authorization);
  const actor = { subjectId: "fixture-operator", teamId: "fixture-team" };
  const transfers = new TransferService(store, { spaces, authorization });
  const manager = new ChromiumSpaceRuntimeManager({
    runtime: { executablePath: executablePath!, headless: true, noSandbox: true,
      viewportWidth: 640, viewportHeight: 480, startupTimeoutMs: 20_000 },
    userDataRoot: root, defaultProfileRef: "source"
  });
  const command = (spaceId: string, method: string, pageId?: string, params: unknown = {}): CommandEnvelope => ({
    protocolVersion: "v1", requestId: crypto.randomUUID(), spaceId, method, pageId, params,
    expectedEpoch: 1, expectedRuntimeGeneration: 1, deadlineMs: Date.now() + 20_000
  });
  const pages = async (id: string): Promise<PageSummary[]> =>
    ((await manager.apply(command(id, "pages.list"))).result as { pages: PageSummary[] }).pages;
  const goto = async (id: string, pageId: string, path: string) => {
    await manager.apply(command(id, "page.goto", pageId, { url: new URL(path, server.url).href }));
  };
  const coordinator = new ChromiumTransferCoordinator(transfers, spaces, authorization, leases, manager);
  const execute = (id: string) => coordinator.execute(id, { actor, sourceEpoch: 1, destinationEpoch: 1,
    destinationRuntimeGeneration: 1, deadlineMs: Date.now() + 25_000 });
  const request = async (id: string, pageId: string): Promise<TransferRecord> => {
    const page = (await pages("source")).find((value) => value.pageId === pageId)!;
    const draft = { transferId: id, sourceSpaceId: "source", destinationSpaceId: "destination",
      sourcePageId: pageId, sourceRuntimeGeneration: 1, url: page.url, sourceTabGeneration: 0, actor };
    const snapshot = await source.transferSourceTab({ ...draft } as unknown as TransferRecord);
    atomicCloseAvailable ||= snapshot?.documentIdentity !== undefined;
    return transfers.request({ ...draft, sourceTabGeneration: snapshot!.tabGeneration,
      ...(snapshot?.documentIdentity === undefined ? {} : { sourceDocumentIdentity: snapshot.documentIdentity }) });
  };
  let source!: ChromiumRuntime;
  let atomicCloseAvailable = false;
  try {
    for (const id of ["source", "destination"]) {
      const space = spaces.create({ id, profileRef: id, location: "local", teamId: actor.teamId, ownerId: actor.subjectId });
      authorization.grantOwner(space, Date.now());
      leases.grant({ spaceId: id, principalId: actor.subjectId, holder: "human", runtimeGeneration: 1,
        nowMs: Date.now(), ttlMs: 120_000 }, actor);
      await manager.open(space);
    }
    source = manager.get("source") as ChromiumRuntime;
    const destination = manager.get("destination") as ChromiumRuntime;
    await goto("source", "page-1", "/login-a");
    await goto("source", "page-1", "/page");
    await goto("destination", "page-1", "/login-b");
    await goto("destination", "page-1", "/page");
    expect((await pages("source"))[0]?.title).toBe("fixture-account-A");
    expect((await pages("destination"))[0]?.title).toBe("fixture-account-B");
    await manager.apply(command("source", "pages.create", undefined, { url: "about:blank" }));

    // Destination request is deliberately held while the original tab remains open.
    // Source already loaded this URL before enabling the delayed response.
    await manager.apply(command("source", "page.evaluate", "page-1", {
      expression: "history.replaceState({}, '', '/delayed')"
    }));
    const delayedTransfer = await request("delayed-move", "page-1");
    if (atomicCloseAvailable) {
      const stream = await source.openTaggedJpegFrameStream("source", "page-1", 1);
      if (!stream) throw new Error("Missing source viewer");
      const reader = stream.getReader();
      try {
        expect((await reader.read()).done).toBe(false);
        // Same document identity, stale captured URL. The source and its live
        // viewer must survive rejection of the close.
        await expect(source.closeTransferSource(
          { ...delayedTransfer, url: new URL("/page", server.url).href }, () => {}
        )).rejects.toMatchObject({ code: "REF_STALE" });
        // Unchanged frames are not sent again, so change the page: a new frame
        // proves the original subscriber still receives captures.
        await source.apply(command("source", "page.evaluate", "page-1", {
          expression: "document.body.style.background = 'black'"
        }));
        expect((await reader.read()).done).toBe(false);
      } finally {
        await reader.cancel();
      }
    }
    const moving = execute("delayed-move");
    await Promise.race([requested, new Promise<never>((_resolve, reject) =>
      setTimeout(() => reject(new Error("destination_request_timeout")), 15_000))]);
    expect((await pages("source")).some((page) => page.pageId === "page-1")).toBe(true);
    expect(transfers.get("delayed-move")?.phase).toBe("opening");
    releaseDestination();
    const moved = await moving;
    expect(moved.phase).toBe(atomicCloseAvailable ? "completed" : "failed");
    if (process.env.CLOUD_CHROME_TEST_REQUIRE_ATOMIC_MOVE === "1") {
      expect(atomicCloseAvailable).toBe(true);
    }
    expect((await pages("source")).some((page) => page.pageId === "page-1")).toBe(!atomicCloseAvailable);
    if (!atomicCloseAvailable) {
      expect(moved.result).toMatchObject({ outcome: "partial", destinationReady: true,
        sourceRetained: true, sourceClosed: false });
    }
    const destinationAfterMove = await pages("destination");
    expect(destinationAfterMove.find((page) => page.pageId === moved.destinationTabId)).toMatchObject({
      url: new URL("/delayed", server.url).href, title: "fixture-account-B"
    });
    expect((await execute("delayed-move")).destinationTabId).toBe(moved.destinationTabId);
    expect(await pages("destination")).toHaveLength(2);

    // A patched browser keeps the Space alive when the final source tab moves.
    await goto("source", "page-2", "/page");
    await request("remaining-move", "page-2");
    const remaining = await execute("remaining-move");
    expect(remaining.result).toMatchObject(atomicCloseAvailable
      ? { outcome: "completed", destinationReady: true, sourceClosed: true, sourceRetained: false }
      : { outcome: "partial", destinationReady: true, sourceClosed: false, sourceRetained: true });
    const afterRemaining = await pages("source");
    expect(afterRemaining).toHaveLength(atomicCloseAvailable ? 1 : 2);
    if (atomicCloseAvailable) {
      expect(afterRemaining[0]?.url).toBe("about:blank");
      expect(afterRemaining[0]?.pageId).not.toBe("page-2");
    }
    expect((await pages("destination")).find((page) => page.pageId === remaining.destinationTabId)?.title)
      .toBe("fixture-account-B");

    // Lose the successful destination-open response. Retry must use its exact target.
    const retryTab = atomicCloseAvailable ? afterRemaining[0]!.pageId : "page-2";
    await goto("source", retryTab, "/page");
    const createSpare = async () => {
      const created = await manager.apply(command("source", "pages.create", undefined, { url: "about:blank" }));
      return (created.result as { page: PageSummary }).page.pageId;
    };
    const navigationTab = await createSpare();
    const originalOpen = destination.openTransferTab.bind(destination);
    let loseResponse = true;
    destination.openTransferTab = async (transfer, fence) => {
      await originalOpen(transfer, fence);
      if (loseResponse) {
        loseResponse = false;
        throw new TransferOutcomeUnknownError("fixture_lost_open_reply");
      }
    };
    await request("retry-move", retryTab);
    const uncertain = await execute("retry-move");
    expect(uncertain.result.retryable).toBe(true);
    const countBeforeRetry = (await pages("destination")).length;
    const retried = await execute("retry-move");
    expect(retried.phase).toBe(atomicCloseAvailable ? "completed" : "failed");
    expect(retried.destinationTabId).toBe(uncertain.destinationTabId);
    expect(await pages("destination")).toHaveLength(countBeforeRetry);
    if (!atomicCloseAvailable) {
      expect(retried.result).toMatchObject({ outcome: "partial", destinationReady: true,
        sourceRetained: true, sourceClosed: false });
    }
    destination.openTransferTab = originalOpen;

    // Navigate the source after service-level reads, immediately before runtime close validation.
    await goto("source", navigationTab, "/page");
    const takeoverTab = await createSpare();
    const originalClose = source.closeTransferSource.bind(source);
    source.closeTransferSource = async (transfer, fence) => {
      await source.apply(command("source", "page.goto", transfer.sourcePageId, { url: transfer.url }));
      return originalClose(transfer, fence);
    };
    await request("navigated-move", navigationTab);
    const navigated = await execute("navigated-move");
    expect(navigated.failureReason).toBe("REF_STALE");
    expect(navigated.result.destinationReady).toBe(true);
    expect((await pages("source")).some((page) => page.pageId === navigationTab)).toBe(true);
    source.closeTransferSource = originalClose;

    // A source lease takeover during final close preparation must stop the
    // browser effect, even though the destination tab is already ready.
    await goto("source", takeoverTab, "/page");
    await createSpare();
    const originalCloseAfterTakeover = source.closeTransferSource.bind(source);
    source.closeTransferSource = async (transfer, fence) => {
      leases.grant({ spaceId: "source", principalId: actor.subjectId, holder: "human",
        runtimeGeneration: 1, nowMs: Date.now(), ttlMs: 120_000 }, actor);
      return originalCloseAfterTakeover(transfer, fence);
    };
    await request("taken-over-move", takeoverTab);
    const takenOver = await execute("taken-over-move");
    expect(takenOver.phase).toBe("failed");
    expect(takenOver.failureReason).toBe("LEASE_STALE");
    expect(takenOver.result.destinationReady).toBe(true);
    expect(takenOver.result.sourceClosed).toBe(false);
    expect((await pages("source")).some((page) => page.pageId === takeoverTab)).toBe(true);
    source.closeTransferSource = originalCloseAfterTakeover;
    console.log(`WP08 real Chromium: atomic source close ${atomicCloseAvailable ? "available" : "unavailable; source retained"}; delayed readiness, Account A/B isolation, retry, navigation and takeover fences passed`);
  } finally {
    releaseDestination();
    await manager.stop();
    await server.stop(true);
    await rm(root, { recursive: true, force: true });
  }
}, 90_000);

test.skipIf(!executablePath || process.env.CLOUD_CHROME_TEST_REQUIRE_ATOMIC_MOVE !== "1")(
  "a closed target does not disable atomic transfer for another live page",
  async () => {
    const directory = await mkdtemp(join(tmpdir(), "cloud-transfer-target-"));
    let runtime: ChromiumRuntime | undefined;
    try {
      runtime = await ChromiumRuntime.launch({
        executablePath: executablePath!, userDataDir: directory, cdpPort: 0,
        headless: true, noSandbox: true, viewportWidth: 640, viewportHeight: 480,
        startupTimeoutMs: 20_000
      });
      const source = { sourceSpaceId: "source", sourcePageId: "page-1", sourceRuntimeGeneration: 1 };
      const initial = await runtime.transferSourceTab(source);
      expect(initial?.documentIdentity).toBeString();
      const connection = runtime["connection"];
      const tab = await connection.send("Target.createTarget", { url: "about:blank" });
      const targetId = tab.result?.targetId;
      if (typeof targetId !== "string") throw new Error("Missing test tab target");
      const destroyed = new Promise<void>(resolve => {
        const unsubscribe = connection.observe(event => {
          if (event.method === "Target.targetDestroyed" && event.params?.targetId === targetId) {
            unsubscribe();
            resolve();
          }
        });
      });
      await connection.send("Target.closeTarget", { targetId });
      await destroyed;
      // A user can close a listed tab before its identity request reaches Chromium.
      expect(await runtime["browserDocumentIdentity"](targetId)).toBeUndefined();
      expect((await runtime.transferSourceTab(source))?.documentIdentity).toBe(initial!.documentIdentity);
    } finally {
      await runtime?.stop();
      await rm(directory, { recursive: true, force: true });
    }
  }, 45_000
);

test.skipIf(executablePath === undefined)(
  "closing a target during real Chromium navigation rejects it without affecting a surviving tab",
  async () => {
    const directory = await mkdtemp(join(tmpdir(), "cloud-close-in-flight-"));
    let runtime: ChromiumRuntime | undefined;
    let releaseNavigation!: () => void;
    let navigationRequested!: () => void;
    const requested = new Promise<void>(resolve => { navigationRequested = resolve; });
    const release = new Promise<void>(resolve => { releaseNavigation = resolve; });
    const site = Bun.serve({
      hostname: "127.0.0.1", port: 0,
      async fetch(request: Request) {
        const path = new URL(request.url).pathname;
        if (path === "/held-navigation") {
          navigationRequested();
          await release;
          return new Response("<title>late response</title>", {
            headers: { "content-type": "text/html" },
          });
        }
        const title = path === "/survivor-after-close" ? "survivor still works" : "survivor";
        return new Response(`<title>${title}</title>`, {
          headers: { "content-type": "text/html" },
        });
      },
    });

    const command = (method: string, pageId?: string, params: unknown = {}): CommandEnvelope => ({
      protocolVersion: "v1", requestId: crypto.randomUUID(), spaceId: "close-race",
      method, pageId, params, expectedEpoch: 1, expectedRuntimeGeneration: 1,
      deadlineMs: Date.now() + 20_000,
    });
    try {
      runtime = await ChromiumRuntime.launch({
        executablePath: executablePath!, userDataDir: directory, cdpPort: 0,
        headless: true, noSandbox: true, viewportWidth: 640, viewportHeight: 480,
        startupTimeoutMs: 20_000,
      });
      const sourceCreated = await runtime.apply(command("pages.create", undefined, {
        url: new URL("/source", site.url).href,
      }));
      const sourcePageId = (sourceCreated.result as { page: PageSummary }).page.pageId;
      const survivorCreated = await runtime.apply(command("pages.create", undefined, {
        url: new URL("/survivor", site.url).href,
      }));
      const survivorPageId = (survivorCreated.result as { page: PageSummary }).page.pageId;
      const connection = runtime["connection"];
      const sourceTargetId = runtime["pages"].get(sourcePageId)?.targetId;
      if (!sourceTargetId) throw new Error("Missing source target for close-race fixture");

      const destroyed = new Promise<void>(resolve => {
        const unsubscribe = connection.observe(event => {
          if (event.method === "Target.targetDestroyed" && event.params?.targetId === sourceTargetId) {
            unsubscribe();
            resolve();
          }
        });
      });
      const navigation = runtime.apply(command("page.goto", sourcePageId, {
        url: new URL("/held-navigation", site.url).href,
      }));
      await Promise.race([requested, new Promise<never>((_resolve, reject) =>
        setTimeout(() => reject(new Error("held_navigation_request_timeout")), 10_000))]);
      await connection.send("Target.closeTarget", { targetId: sourceTargetId });
      await destroyed;
      await expect(navigation).rejects.toMatchObject({ code: "REF_STALE" });

      const survivorNavigation = await runtime.apply(command("page.goto", survivorPageId, {
        url: new URL("/survivor-after-close", site.url).href,
      }));
      expect(survivorNavigation.result).toMatchObject({ title: "survivor still works" });
      const listed = await runtime.apply(command("pages.list"));
      const survivingPages = (listed.result as { pages: PageSummary[] }).pages;
      expect(survivingPages.some(page => page.pageId === sourcePageId)).toBe(false);
      expect(survivingPages.find(page => page.pageId === survivorPageId)?.title)
        .toBe("survivor still works");
      console.log("PASS real Chromium: held navigation rejected with REF_STALE after target close; surviving tab navigated and remained listed");
    } finally {
      releaseNavigation();
      await runtime?.stop();
      await site.stop(true);
      await rm(directory, { recursive: true, force: true });
    }
  }, 45_000
);
