import { describe, expect, test } from "bun:test";
import { chmod, chown, mkdir, mkdtemp, rename, rm, stat, symlink } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import type { CommandEnvelope } from "@cloud-chrome/contracts";
import type { ChromiumRuntimeConfig } from "../src/chromium-runtime";
import {
  ChromiumSpaceRuntimeManager,
  type ManagedChromiumRuntime
} from "../src/space-runtime-manager";
import { SpaceRegistry } from "../src/spaces";
import { InMemoryStore } from "../src/store";
import { SpaceAuthorizationService } from "../src/authorization";
import { LeaseService } from "../src/leases";
import { LocalCommandTransport } from "../src/local-command-transport";
import type { ViewerCaptureScheduler } from "../src/viewer-frame-scope";

function createSpace(id: string, profileRef = "profile-" + id) {
  return new SpaceRegistry().create({
    id,
    teamId: "team-runtime-manager",
    ownerId: "owner-runtime-manager",
    profileRef,
    location: "local"
  });
}

function fakeRuntime(config: ChromiumRuntimeConfig): ManagedChromiumRuntime {
  return {
    userDataDir: config.userDataDir,
    cdpPort: config.cdpPort,
    apply: async () => ({}),
    stop: async () => {}
  };
}

function managerConfig(userDataRoot: string) {
  return {
    runtime: {
      executablePath: "/unused/chrome",
      headless: true,
      noSandbox: true,
      viewportWidth: 1280,
      viewportHeight: 800,
      startupTimeoutMs: 1000
    },
    userDataRoot,
    defaultProfileRef: "profile-default"
  };
}

function deferred() {
  let resolve!: () => void;
  const promise = new Promise<void>((done) => { resolve = done; });
  return { promise, resolve };
}

async function within<T>(ms: number, work: Promise<T>): Promise<T> {
  let timer: ReturnType<typeof setTimeout> | undefined;
  try {
    return await Promise.race([work, new Promise<never>((_, reject) => {
      timer = setTimeout(() => reject(new Error("took_too_long")), ms);
    })]);
  } finally {
    clearTimeout(timer);
  }
}

function envelope(spaceId: string, requestId: string, method: string, pageId?: string): CommandEnvelope {
  return {
    protocolVersion: "v1", requestId, spaceId, ...(pageId === undefined ? {} : { pageId }),
    method: method as CommandEnvelope["method"], params: {},
    expectedEpoch: 1, expectedRuntimeGeneration: 1, deadlineMs: Date.now() + 5_000
  };
}

describe("per-Space Chromium runtime manager", () => {
  test.skipIf(!process.env.CLOUD_CHROME_TEST_CHROME_BINARY)(
    "swapped fork profile directories fail before either replacement runtime starts", async () => {
      const root = await mkdtemp(join(tmpdir(), "cloud-chrome-volume-swap-"));
      const config = managerConfig(root);
      config.runtime.executablePath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY!;
      config.runtime.startupTimeoutMs = 30_000;
      const spaces = [createSpace("vol-a"), createSpace("vol-b")];
      const first = new ChromiumSpaceRuntimeManager(config);
      const replacement = new ChromiumSpaceRuntimeManager(config);
      try {
        await Promise.all(spaces.map((space) => first.open(space)));
        await first.stop();
        const a = join(root, spaces[0]!.profileRef);
        const b = join(root, spaces[1]!.profileRef);
        const temp = join(root, "unmounted");
        await rename(a, temp);
        await rename(b, a);
        await rename(temp, b);
        for (const space of spaces) {
          await expect(replacement.open(space)).rejects.toThrow("volume binding");
        }
      } finally {
        await Promise.all([first.stop(), replacement.stop()]);
        await rm(root, { recursive: true, force: true });
      }
    }, 90_000
  );

  test("reused volumes retain their Space binding across worker replacement", async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chrome-profile-binding-"));
    const config = managerConfig(root);
    let launches = 0;
    const manager = () => new ChromiumSpaceRuntimeManager(config, async (runtime) => {
      launches++;
      return fakeRuntime(runtime);
    });
    const space = createSpace("original");
    const first = manager();
    const replacement = manager();
    try {
      await first.open(space);
      await first.stop();
      for (const mismatch of [{ id: "another" }, { teamId: "another" }, { ownerId: "another" }]) {
        await expect(replacement.open({ ...space, ...mismatch })).rejects.toThrow("volume binding");
      }
      expect(launches).toBe(1);
      await replacement.open({ ...space, runtimeGeneration: 2 });
      expect(launches).toBe(2);
    } finally {
      await first.stop();
      await replacement.stop();
      await rm(root, { recursive: true, force: true });
    }
  });

  test.each(["runtime replacement", "runtime stop"] as const)(
    "drops a pending read-only frame after %s", async (transition) => {
      const root = await mkdtemp(join(tmpdir(), "cloud-chrome-viewer-capture-fence-"));
      const space = createSpace("viewer-capture-fence");
      let scheduler: ViewerCaptureScheduler | undefined;
      let launches = 0;
      const manager = new ChromiumSpaceRuntimeManager(managerConfig(root), async (runtimeConfig) => {
        launches++;
        return {
          ...fakeRuntime(runtimeConfig),
          openTaggedJpegFrameStream: async (_spaceId, _pageId, _generation, scheduleCapture) => {
            scheduler = scheduleCapture;
            return new ReadableStream<Uint8Array>();
          }
        };
      });
      let beginCapture!: () => void;
      let finishCapture!: () => void;
      const captureStarted = new Promise<void>((resolve) => { beginCapture = resolve; });
      const captureGate = new Promise<void>((resolve) => { finishCapture = resolve; });
      try {
        await manager.open(space);
        const stream = await manager.openTaggedJpegFrameStream(
          space.id, "page-1", space.runtimeGeneration
        );
        expect(stream).toBeDefined();
        expect(scheduler).toBeDefined();
        const pendingFrame = scheduler!(async () => {
          beginCapture();
          await captureGate;
          return new Uint8Array([0xff, 0xd8, 0xff, 0xd9]);
        });
        await captureStarted;

        if (transition === "runtime replacement") {
          await manager.open({ ...space, runtimeGeneration: space.runtimeGeneration + 1 });
          expect(launches).toBe(2);
        } else {
          await manager.stopSpace(space.id);
        }

        finishCapture();
        expect(await pendingFrame).toBeUndefined();
        await stream!.cancel();
      } finally {
        finishCapture();
        await manager.stop();
        await rm(root, { recursive: true, force: true });
      }
    }
  );

  test("reports OUTCOME_UNKNOWN when an effect applies but its tab checkpoint cannot be saved", async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chrome-checkpoint-write-failure-"));
    const space = createSpace("checkpoint-failure");
    const config = {
      ...managerConfig(root),
      onTabCheckpointChanged: async () => { throw new Error("fixture write failure"); }
    };
    const manager = new ChromiumSpaceRuntimeManager(config, async (runtime) => ({
      ...fakeRuntime(runtime),
      captureTabCheckpoint: async (spaceId, runtimeGeneration, profileRef) => ({
        spaceId, runtimeGeneration, profileRef, pages: [], activePageId: null, nextPageNumber: 1
      })
    }));
    try {
      await manager.open(space);
      await expect(manager.apply({
        protocolVersion: "v1", requestId: "checkpoint-effect", spaceId: space.id,
        pageId: "page-1", method: "page.goto", params: { url: "https://example.test/" },
        expectedEpoch: 1, expectedRuntimeGeneration: space.runtimeGeneration,
        deadlineMs: Date.now() + 5_000
      })).rejects.toMatchObject({ code: "OUTCOME_UNKNOWN" });
    } finally {
      await manager.stop();
      await rm(root, { recursive: true, force: true });
    }
  });

  test("rejects tab checkpoints for another profile or a future runtime generation", async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chrome-checkpoint-binding-"));
    const space = createSpace("checkpoint-binding");
    let launches = 0;
    const base = managerConfig(root);
    const checkpoint = {
      spaceId: space.id,
      profileRef: space.profileRef,
      runtimeGeneration: space.runtimeGeneration,
      pages: [],
      activePageId: null,
      nextPageNumber: 1
    };
    const mismatch = new ChromiumSpaceRuntimeManager({
      ...base,
      restoredTabCheckpoints: {
        [space.id]: { ...checkpoint, profileRef: "another-profile" }
      }
    }, async (runtime) => { launches++; return fakeRuntime(runtime); });
    const future = new ChromiumSpaceRuntimeManager({
      ...base,
      restoredTabCheckpoints: {
        [space.id]: { ...checkpoint, runtimeGeneration: space.runtimeGeneration + 1 }
      }
    }, async (runtime) => { launches++; return fakeRuntime(runtime); });
    try {
      await expect(mismatch.open(space)).rejects.toThrow("another profile or future runtime");
      await expect(future.open(space)).rejects.toThrow("another profile or future runtime");
      expect(launches).toBe(0);
    } finally {
      await Promise.all([mismatch.stop(), future.stop()]);
      await rm(root, { recursive: true, force: true });
    }
  });

  test("the final transfer operation holds both Space queues from readiness through close", async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chrome-two-space-fence-"));
    let release!: () => void;
    let markReady!: () => void;
    const resume = new Promise<void>((resolve) => { release = resolve; });
    const ready = new Promise<void>((resolve) => { markReady = resolve; });
    const effects: string[] = [];
    const manager = new ChromiumSpaceRuntimeManager(managerConfig(root), async (config) => ({
      ...fakeRuntime(config),
      allocateTransferTab: async () => "destination-page",
      openTransferTab: async () => {},
      transferSourceTab: async () => undefined,
      closeTransferSource: async () => {},
      apply: async (command: CommandEnvelope) => {
        effects.push(command.method);
        return {};
      }
    }));
    try {
      const source = createSpace("fixture-b");
      const destination = createSpace("fixture-a");
      await Promise.all([manager.open(source), manager.open(destination)]);
      const transfer = manager.withTransferRuntimes(
        { spaceId: source.id, generation: source.runtimeGeneration },
        { spaceId: destination.id, generation: destination.runtimeGeneration },
        async () => {
          effects.push("ready");
          markReady();
          await resume;
          effects.push("close-source");
        }
      );
      await ready;
      const navigate = manager.apply({
        protocolVersion: "v1", requestId: "navigate-destination", spaceId: destination.id,
        pageId: "destination-page", method: "page.goto", params: {},
        expectedEpoch: 1, expectedRuntimeGeneration: destination.runtimeGeneration,
        deadlineMs: Date.now() + 5_000
      });
      await new Promise<void>((resolve) => setTimeout(resolve, 0));
      expect(effects).toEqual(["ready"]);
      release();
      await Promise.all([transfer, navigate]);
      expect(effects).toEqual(["ready", "close-source", "page.goto"]);
    } finally {
      release();
      await manager.stop();
      await rm(root, { recursive: true, force: true });
    }
  });

  test("a page that hangs holds up only itself, and can still be closed", async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chrome-page-lines-"));
    const held = deferred();
    const applied: string[] = [];
    const manager = new ChromiumSpaceRuntimeManager(managerConfig(root), async (config) => ({
      ...fakeRuntime(config),
      allocateTransferTab: async () => "page-9",
      openTransferTab: async () => {},
      transferSourceTab: async () => undefined,
      closeTransferSource: async () => {},
      apply: async (command: CommandEnvelope) => {
        applied.push(command.requestId);
        if (command.requestId === "hang") await held.promise;
        return {};
      }
    }));
    try {
      const space = createSpace("fixture-a");
      await manager.open(space);
      const run = (requestId: string, method: string, pageId?: string) =>
        manager.apply(envelope(space.id, requestId, method, pageId));
      const hang = run("hang", "page.click", "page-1");
      const behind = run("behind", "page.snapshot", "page-1");
      await within(1_000, Promise.all([
        run("other", "page.click", "page-2"),
        run("list", "pages.list"),
        run("create", "pages.create"),
        run("close", "page.close", "page-1")
      ]));
      expect(applied).toEqual(["hang", "other", "list", "create", "close"]);
      // A transfer waits for what runs on a page, and what comes later for it.
      const transfer = manager.withTransferRuntime(space.id, space.runtimeGeneration, async () => {
        applied.push("transfer");
      });
      const later = run("later", "page.click", "page-3");
      await new Promise<void>((resolve) => setTimeout(resolve, 10));
      expect(applied).toHaveLength(5);
      held.resolve();
      await within(1_000, Promise.all([hang, behind, transfer, later]));
      expect(applied.slice(5)).toEqual(["behind", "transfer", "later"]);
    } finally {
      held.resolve();
      await manager.stop();
      await rm(root, { recursive: true, force: true });
    }
  });

  test.skipIf(!process.env.CLOUD_CHROME_TEST_CHROME_BINARY)(
    "closing a page ends what waits for it to answer", async () => {
      const root = await mkdtemp(join(tmpdir(), "cloud-chrome-hung-page-"));
      const config = managerConfig(root);
      config.runtime.executablePath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY!;
      config.runtime.startupTimeoutMs = 30_000;
      const manager = new ChromiumSpaceRuntimeManager(config);
      try {
        const space = createSpace("fixture-a");
        await manager.open(space);
        const run = (method: string, pageId: string | undefined, params: object) => manager.apply({
          ...envelope(space.id, crypto.randomUUID(), method, pageId), params: params as never,
          deadlineMs: Date.now() + 40_000
        });
        const hung = ((await run("pages.create", undefined, {
          url: "data:text/html,<button id=b>b</button><script>setTimeout(()=>{for(;;){}},300)</script>"
        })).result as { page: { pageId: string } }).page.pageId;
        await new Promise<void>((resolve) => setTimeout(resolve, 1_000));
        const click = run("page.click", hung, { selector: "#b" }).then(() => "applied", (error) => String(error));
        await within(5_000, run("page.goto", "page-1", { url: "data:text/html,other" }));
        await within(10_000, run("page.close", hung, {}));
        expect(await within(2_000, click)).toContain("The page was closed");
      } finally {
        await manager.stop();
        await rm(root, { recursive: true, force: true });
      }
    }, 90_000
  );

  test.skipIf(!process.env.CLOUD_CHROME_TEST_CHROME_BINARY)(
    "a page that hangs from its first script on stops neither the other tabs nor a restart", async () => {
      const root = await mkdtemp(join(tmpdir(), "cloud-chrome-hung-start-"));
      const site = Bun.serve({
        hostname: "127.0.0.1", port: 0,
        fetch: (request) => new Response(request.url.endsWith("/hang") ? "<script>for(;;);</script>" : "fine",
          { headers: { "content-type": "text/html" } })
      });
      const config = managerConfig(root);
      config.runtime.executablePath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY!;
      config.runtime.startupTimeoutMs = 30_000;
      const manager = new ChromiumSpaceRuntimeManager({ ...config, onTabCheckpointChanged: () => {} });
      const space = createSpace("fixture-a");
      const run = async (method: string, pageId?: string, params: object = {}, deadlineMs = 40_000) =>
        (await manager.apply({
          ...envelope(space.id, crypto.randomUUID(), method, pageId), params: params as never,
          deadlineMs: Date.now() + deadlineMs
        })).result as any;
      const hangUrl = new URL("/hang", site.url).href;
      try {
        await manager.open(space);
        const created = await within(10_000, run("pages.create", undefined, { url: hangUrl }));
        await within(8_000, run("page.goto", "page-1", { url: site.url.href }));
        await within(1_000, run("page.goto", "page-1", { url: site.url.href }));
        await within(3_000, run("page.close", created.page.pageId));
        // The only tab hangs, and is what the next start restores.
        await run("page.goto", "page-1", { url: hangUrl }, 2_000).catch(() => undefined);
        await manager.stopSpace(space.id);
        await within(20_000, manager.open(space));
        const { pages } = await run("pages.list");
        expect(pages.map((page: { url: string }) => page.url)).toEqual([hangUrl]);
        await within(5_000, run("page.close", pages[0].pageId));
        await within(10_000, run("pages.create", undefined, { url: site.url.href }));
      } finally {
        await manager.stop();
        await site.stop(true);
        await rm(root, { recursive: true, force: true });
      }
    }, 120_000
  );

  test("the tabs are read by one at a time, and commands that end together share a save", async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chrome-page-saves-"));
    let reading = 0;
    let most = 0;
    let reads = 0;
    const touch = async () => {
      most = Math.max(most, ++reading);
      await new Promise<void>((resolve) => setTimeout(resolve, 20));
      reading -= 1;
    };
    const manager = new ChromiumSpaceRuntimeManager({
      ...managerConfig(root), onTabCheckpointChanged: () => {}
    }, async (config) => ({
      ...fakeRuntime(config),
      apply: async (command: CommandEnvelope) => {
        if (command.method === "pages.create") await touch();
        return {};
      },
      captureTabCheckpoint: async (spaceId, runtimeGeneration, profileRef) => {
        reads += 1;
        await touch();
        return { spaceId, profileRef, runtimeGeneration, pages: [], activePageId: null, nextPageNumber: 2 };
      }
    }));
    try {
      const space = createSpace("fixture-a");
      await manager.open(space);
      await within(2_000, Promise.all(Array.from({ length: 8 }, (_, index) =>
        manager.apply(envelope(space.id, "click-" + index, "page.click", "page-" + index)))));
      expect(reads).toBeLessThanOrEqual(2);
      await within(2_000, Promise.all([
        manager.apply(envelope(space.id, "create", "pages.create")),
        manager.apply(envelope(space.id, "after", "page.click", "page-1"))
      ]));
      expect(most).toBe(1);
    } finally {
      await manager.stop();
      await rm(root, { recursive: true, force: true });
    }
  });

  test("a queued command loses authority after takeover while another Space keeps running", async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chrome-queue-fence-"));
    const actor = { subjectId: "fixture-owner", teamId: "fixture-team" };
    const registry = new SpaceRegistry();
    const authorization = new SpaceAuthorizationService(registry);
    const leases = new LeaseService(new InMemoryStore(), authorization);
    const nowMs = Date.now();
    const applied: string[] = [];
    let release!: () => void;
    let started!: () => void;
    const blocked = new Promise<void>((resolve) => { release = resolve; });
    const entered = new Promise<void>((resolve) => { started = resolve; });
    const manager = new ChromiumSpaceRuntimeManager(managerConfig(root), async (config) => ({
      ...fakeRuntime(config),
      apply: async (command) => {
        applied.push(command.requestId);
        if (command.requestId === "holding-b") {
          started();
          await blocked;
        }
        return {};
      }
    }));
    const command = (spaceId: string, requestId: string): CommandEnvelope => ({
      protocolVersion: "v1", requestId, spaceId, pageId: "page-1",
      method: "page.goto", params: { url: "https://fixture.invalid/" },
      expectedEpoch: 1, expectedRuntimeGeneration: 1, deadlineMs: nowMs + 5_000
    });
    const grant = (spaceId: string) => leases.grant({
      spaceId, principalId: actor.subjectId, holder: "human", runtimeGeneration: 1,
      ttlMs: 10_000, nowMs
    }, actor);
    try {
      for (const id of ["fixture-a", "fixture-b"]) {
        const space = registry.create({ id, location: "local", profileRef: id,
          ownerId: actor.subjectId, teamId: actor.teamId });
        authorization.grantOwner(space, nowMs);
        grant(id);
        await manager.open(space);
      }
      const transport = new LocalCommandTransport(leases, actor, { nativeRuntime: manager });
      const first = transport.send(command("fixture-b", "holding-b"));
      await entered;
      const pending = transport.send(command("fixture-b", "queued-b"));
      grant("fixture-b");
      expect((await transport.send(command("fixture-a", "independent-a"))).status).toBe("applied");
      release();
      expect((await first).status).toBe("applied");
      expect(await pending).toMatchObject({ status: "failed", errorCode: "LEASE_STALE" });
      expect(applied).toEqual(["holding-b", "independent-a"]);
    } finally {
      release();
      await manager.stop();
      await rm(root, { recursive: true, force: true });
    }
  });

  test.skipIf(!process.env.CLOUD_CHROME_TEST_CHROME_BINARY)(
    "takeover rejects an already queued navigation before Chromium requests its URL", async () => {
      const root = await mkdtemp(join(tmpdir(), "cloud-chrome-native-queue-"));
      const enteredPage = Promise.withResolvers<void>();
      const releasePage = Promise.withResolvers<void>();
      const queued = Promise.withResolvers<void>();
      const requests: string[] = [];
      const site = Bun.serve({ hostname: "127.0.0.1", port: 0, idleTimeout: 45, async fetch(request) {
        const path = new URL(request.url).pathname;
        requests.push(path);
        if (path === "/hold") {
          enteredPage.resolve();
          await releasePage.promise;
        }
        return new Response("<title>Queue fixture</title>", { headers: { "content-type": "text/html" } });
      } });
      const config = managerConfig(root);
      config.runtime.executablePath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY!;
      config.runtime.startupTimeoutMs = 30_000;
      const manager = new ChromiumSpaceRuntimeManager(config);
      const owner = { subjectId: "owner", teamId: "team" };
      const agent = { subjectId: "agent", teamId: "team" };
      const registry = new SpaceRegistry();
      const acl = new SpaceAuthorizationService(registry);
      const leases = new LeaseService(new InMemoryStore(), acl);
      const humanTransport = new LocalCommandTransport(leases, owner, { nativeRuntime: manager });
      const agentTransport = new LocalCommandTransport(leases, agent, { nativeRuntime: {
        apply(command, assertAuthority) {
          const pending = manager.apply(command, assertAuthority);
          if (command.requestId === "queued-navigation") queued.resolve();
          return pending;
        }
      } });
      const grant = (spaceId: string, holder: "human" | "agent") => leases.grant({
        spaceId, holder, principalId: holder === "agent" ? agent.subjectId : owner.subjectId,
        runtimeGeneration: 1, nowMs: Date.now(), ttlMs: 120_000
      }, owner);
      const navigation = (spaceId: string, epoch: number, path: string, requestId: string): CommandEnvelope => ({
        protocolVersion: "v1", requestId, spaceId, pageId: "page-1", method: "page.goto",
        params: { url: new URL(path, site.url).href }, expectedEpoch: epoch, expectedRuntimeGeneration: 1,
        deadlineMs: Date.now() + 30_000
      });
      try {
        for (const id of ["space-a", "space-b"]) {
          const space = registry.create({ id, location: "local", profileRef: id, teamId: owner.teamId, ownerId: owner.subjectId });
          acl.grantOwner(space, Date.now());
          await manager.open(space);
        }
        acl.grant({ spaceId: "space-b", ...agent, role: "agent", nowMs: Date.now() }, owner);
        const human = grant("space-a", "human");
        const delegated = grant("space-b", "agent");
        const holding = agentTransport.send(navigation("space-b", delegated.epoch, "/hold", "holding-navigation"));
        await Promise.race([enteredPage.promise, holding.then(() => { throw new Error("Navigation finished before reaching fixture"); })]);
        const pending = agentTransport.send(navigation("space-b", delegated.epoch, "/must-never-load", "queued-navigation"));
        await Promise.race([queued.promise, pending.then(() => { throw new Error("Navigation failed to enter runtime queue"); })]);
        const takeover = grant("space-b", "human");
        expect(takeover.epoch).toBe(delegated.epoch + 1);
        expect((await humanTransport.send(navigation("space-a", human.epoch, "/independent", "human-navigation"))).status)
          .toBe("applied");
        releasePage.resolve();
        await holding;
        expect(await pending).toMatchObject({ status: "failed", errorCode: "NOT_AUTHORIZED" });
        expect((await humanTransport.send(navigation("space-b", takeover.epoch, "/after-takeover", "fresh-navigation"))).status)
          .toBe("applied");
        expect(requests).toContain("/independent");
        expect(requests).toContain("/after-takeover");
        expect(requests).not.toContain("/must-never-load");
      } finally {
        releasePage.resolve();
        await manager.stop();
        site.stop(true);
        await rm(root, { recursive: true, force: true });
      }
    }, 120_000
  );

  test("deduplicates opens and assigns each Space a separate persistent profile", async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chrome-runtime-manager-"));
    const launches: ChromiumRuntimeConfig[] = [];
    const manager = new ChromiumSpaceRuntimeManager(
      managerConfig(root),
      async (config) => {
        launches.push(config);
        return fakeRuntime(config);
      }
    );
    const firstSpace = createSpace("space-first");
    const secondSpace = createSpace("space-second");

    try {
      const [first, repeatedFirst] = await Promise.all([
        manager.open(firstSpace),
        manager.open(firstSpace)
      ]);
      const second = await manager.open(secondSpace);

      expect(first).toBe(repeatedFirst);
      expect(launches).toHaveLength(2);
      expect(first.userDataDir).not.toBe(second.userDataDir);
      expect(first.userDataDir).toBe(join(root, firstSpace.profileRef));
      expect(second.userDataDir).toBe(join(root, secondSpace.profileRef));
      expect(launches.map(({ cdpPort }) => cdpPort)).toEqual([0, 0]);
      expect((await stat(root)).mode & 0o777).toBe(0o700);
      expect((await stat(first.userDataDir)).mode & 0o777).toBe(0o700);
      expect(manager.status(firstSpace)).toMatchObject({
        state: "running",
        profileRef: firstSpace.profileRef
      });

      await manager.stopSpace(firstSpace.id);
      expect(manager.status(firstSpace).state).toBe("stopped");
      const reopenedFirst = await manager.open(firstSpace);
      expect(reopenedFirst.userDataDir).toBe(first.userDataDir);
      expect(launches).toHaveLength(3);
      expect(launches[2]?.cdpPort).toBe(0);
      await manager.stop();
    } finally {
      await manager.stop();
      await rm(root, { recursive: true, force: true });
    }
  });

  test("rejects unsafe profile references and symlinked profile directories", async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chrome-runtime-manager-"));
    const outside = await mkdtemp(join(tmpdir(), "cloud-chrome-outside-profile-"));
    const manager = new ChromiumSpaceRuntimeManager(
      managerConfig(root),
      async (config) => fakeRuntime(config)
    );

    try {
      await expect(manager.open(createSpace("bad-space", "../outside")))
        .rejects.toThrow("Space profile reference is invalid");
      await symlink(outside, join(root, "profile-link"));
      await expect(manager.open(createSpace("linked-space", "profile-link")))
        .rejects.toThrow("Space profile path must be a real directory");
    } finally {
      await manager.stop();
      await rm(root, { recursive: true, force: true });
      await rm(outside, { recursive: true, force: true });
    }
  });

  test("rejects a shared profile root without changing its permissions", async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chrome-shared-root-"));
    await chmod(root, 0o755);
    const manager = new ChromiumSpaceRuntimeManager(
      managerConfig(root),
      async (config) => fakeRuntime(config)
    );
    try {
      await expect(manager.open(createSpace("space-shared-root")))
        .rejects.toThrow("CLOUD_CHROME_USER_DATA_ROOT must not be accessible by other users");
      expect((await stat(root)).mode & 0o777).toBe(0o755);
    } finally {
      await manager.stop();
      await rm(root, { recursive: true, force: true });
    }
  });

  test.skipIf(typeof process.getuid !== "function" || process.getuid() !== 0)(
    "rejects a profile directory owned by a different user",
    async () => {
      const root = await mkdtemp(join(tmpdir(), "cloud-chrome-foreign-profile-"));
      const space = createSpace("space-foreign-profile");
      await mkdir(join(root, space.profileRef));
      await chown(join(root, space.profileRef), 65534, 65534);
      const manager = new ChromiumSpaceRuntimeManager(
        managerConfig(root),
        async (config) => fakeRuntime(config)
      );

      try {
        await expect(manager.open(space))
          .rejects.toThrow("Space profile directory must belong to the server user");
      } finally {
        await manager.stop();
        await rm(root, { recursive: true, force: true });
      }
    }
  );

  test("rejects ambiguous profile root and direct-directory configuration", async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chrome-runtime-manager-"));
    expect(() => new ChromiumSpaceRuntimeManager({
      ...managerConfig(root),
      singleUserDataDir: join(root, "direct")
    })).toThrow("chromium_user_data_root_and_dir_are_mutually_exclusive");
    await rm(root, { recursive: true, force: true });
  });

  test("fences queued commands before tearing down a runtime", async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chrome-runtime-manager-"));
    const space = createSpace("space-stop-fence");
    let markEntered!: () => void;
    const entered = new Promise<void>((resolve) => {
      markEntered = resolve;
    });
    let finishApply!: () => void;
    const applyGate = new Promise<void>((resolve) => {
      finishApply = resolve;
    });
    const manager = new ChromiumSpaceRuntimeManager(
      managerConfig(root),
      async (config) => ({
        ...fakeRuntime(config),
        apply: async () => {
          markEntered();
          await applyGate;
          return {};
        }
      })
    );
    const command: CommandEnvelope = {
      protocolVersion: "v1",
      requestId: "during-stop",
      spaceId: space.id,
      expectedEpoch: 1,
      expectedRuntimeGeneration: space.runtimeGeneration,
      method: "page.goto",
      params: { url: "https://example.test" },
      deadlineMs: Date.now() + 10_000
    };

    try {
      await manager.open(space);
      const activeApply = manager.apply(command);
      await entered;
      const stopping = manager.stopSpace(space.id);
      const queuedApply = manager.apply({ ...command, requestId: "after-stop-started" });
      finishApply();

      await activeApply;
      await stopping;
      await expect(queuedApply).rejects.toThrow("The Space runtime is stopping");
      expect(manager.get(space.id)).toBeUndefined();
    } finally {
      finishApply();
      await manager.stop();
      await rm(root, { recursive: true, force: true });
    }
  });

  test("shutdown waits for an in-flight launch and stops the resulting child", async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chrome-runtime-manager-"));
    const space = createSpace("space-starting-at-shutdown");
    let signalFactoryCalled!: () => void;
    const factoryCalled = new Promise<void>((resolve) => {
      signalFactoryCalled = resolve;
    });
    let resolveLaunch!: (runtime: ManagedChromiumRuntime) => void;
    const launchGate = new Promise<ManagedChromiumRuntime>((resolve) => {
      resolveLaunch = resolve;
    });
    let runtimeConfig: ChromiumRuntimeConfig | undefined;
    let stopCount = 0;
    const manager = new ChromiumSpaceRuntimeManager(
      managerConfig(root),
      async (config) => {
        runtimeConfig = config;
        signalFactoryCalled();
        return launchGate;
      }
    );

    try {
      const opening = manager.open(space);
      await factoryCalled;
      const shutdown = manager.stop();
      await expect(manager.open(createSpace("late-space")))
        .rejects.toThrow("The runtime manager is stopping");
      resolveLaunch({
        ...fakeRuntime(runtimeConfig!),
        stop: async () => {
          stopCount += 1;
        }
      });
      await shutdown;
      await opening;
      expect(stopCount).toBe(1);
      expect(manager.get(space.id)).toBeUndefined();
    } finally {
      if (runtimeConfig !== undefined && stopCount === 0) {
        resolveLaunch({
          ...fakeRuntime(runtimeConfig),
          stop: async () => {
            stopCount += 1;
          }
        });
      }
      await manager.stop();
      await rm(root, { recursive: true, force: true });
    }
  });

  test("reconciles unexpected child exit and retains the profile-to-Space assignment", async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chrome-runtime-manager-"));
    const space = createSpace("space-unexpected-exit", "profile-retained");
    let resolveExit!: (code: number) => void;
    const exited = new Promise<number>((resolve) => {
      resolveExit = resolve;
    });
    const exits: Array<{ spaceId: string; generation: number; code: number }> = [];
    let stopCount = 0;
    const manager = new ChromiumSpaceRuntimeManager(
      managerConfig(root),
      async (config) => ({
        ...fakeRuntime(config),
        stop: async () => {
          stopCount += 1;
        },
        exited
      })
    );
    manager.setUnexpectedExitHandler((spaceId, generation, code) => {
      exits.push({ spaceId, generation, code });
    });

    try {
      await manager.open(space);
      resolveExit(17);
      await new Promise((resolve) => setTimeout(resolve, 0));

      expect(manager.get(space.id)).toBeUndefined();
      expect(manager.status(space).state).toBe("stopped");
      expect(exits).toEqual([{
        spaceId: space.id,
        generation: space.runtimeGeneration,
        code: 17
      }]);
      expect(stopCount).toBe(1);
      await expect(manager.open(createSpace("different-space", space.profileRef)))
        .rejects.toThrow("A profile directory is already assigned to another Space");
    } finally {
      await manager.stop();
      await rm(root, { recursive: true, force: true });
    }
  });
});
