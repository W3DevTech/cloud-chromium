import { expect, test } from "bun:test";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { OpenIdLoginProvider, type ProductSession } from "../../packages/identity/src";
import {
  createStandaloneControlPlaneAsync, InMemoryStore, JsonControlPlanePersistence,
  LeaseService, SpaceAuthorizationService, SpaceRegistry
} from "../../services/control-plane/src";
import { authorizeDex, dexCallback, redirectUri, type FixtureLogin } from "../fixtures/dex-login";

const issuerText = process.env.CLOUD_CHROME_TEST_DEX_ISSUER;
const credentialsPath = process.env.CLOUD_CHROME_TEST_DEX_CREDENTIALS;
const chromePath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;

test.skipIf(!issuerText || !credentialsPath || !chromePath)(
  "Go Dex users cannot reach a guessed foreign-team Space in a shared backend",
  async () => {
    const issuer = new URL(issuerText!);
    const credentials = await Bun.file(credentialsPath!).json() as FixtureLogin[];
    const provider = await OpenIdLoginProvider.discover({
      issuer, clientId: "cloud-chromium", redirectUri
    });
    const login = async (user: FixtureLogin): Promise<ProductSession> => {
      const start = await provider.beginLogin({ redirectUri: redirectUri.href });
      const callbackUrl = await authorizeDex(start, user, issuer);
      return provider.completeLogin(dexCallback(start, callbackUrl));
    };
    const ownerA = await login(credentials[0]!);
    const ownerB = await login(credentials[1]!);
    const root = await mkdtemp(join(tmpdir(), "cloud-chromium-i2-shared-store-"));
    const statePath = join(root, "control-plane.json");
    const spaces = new SpaceRegistry();
    const spaceA = spaces.create({
      id: "i2-team-a-private-space", teamId: "i2-team-a", ownerId: ownerA.subjectId,
      profileRef: "profile-i2-team-a", location: "local"
    });
    const spaceB = spaces.create({
      id: "i2-team-b-private-space", teamId: "i2-team-b", ownerId: ownerB.subjectId,
      profileRef: "profile-i2-team-b", location: "local"
    });
    const authorization = new SpaceAuthorizationService(spaces);
    const seededAt = Date.now();
    authorization.grantOwner(spaceA, seededAt);
    authorization.grantOwner(spaceB, seededAt);
    const store = new InMemoryStore();
    const nativeBridgeToken = crypto.randomUUID();
    const leases = new LeaseService(store, authorization);
    for (const [space, owner] of [[spaceA, ownerA], [spaceB, ownerB]] as const) {
      leases.grant({
        spaceId: space.id, principalId: owner.subjectId, holder: "human",
        runtimeGeneration: space.runtimeGeneration, nowMs: seededAt, ttlMs: 120_000
      }, { subjectId: owner.subjectId, teamId: space.teamId });
    }
    await new JsonControlPlanePersistence(statePath).saveFrom(spaces, authorization, store);
    const startServer = () => createStandaloneControlPlaneAsync({
      runtime: "chromium", hostname: "127.0.0.1", port: 0,
      authToken: crypto.randomUUID(), teamId: "i2-team-a", spaceId: "i2-team-a-private-space",
      principalId: ownerA.subjectId, chromeBinary: chromePath!, userDataRoot: root,
      noSandbox: true, productIdentityProvider: provider, workerLocation: "cloud", statePath,
      nativeBridgeToken
    });
    let server: Awaited<ReturnType<typeof startServer>> | undefined;
    try {
      server = await startServer();
      expect((await request(server, "/product/runtime", {
        spaceId: "i2-team-a-private-space", action: "open"
      }, ownerA.sessionId)).status).toBe(200);
      expect((await request(server, "/product/runtime", {
        spaceId: "i2-team-b-private-space", action: "open"
      }, ownerB.sessionId)).status).toBe(200);

      const aPages = await command(server, ownerA.sessionId, {
        spaceId: "i2-team-a-private-space", expectedEpoch: server.epoch,
        expectedRuntimeGeneration: server.runtimeGeneration, method: "pages.list", params: {}
      });
      const bLease = { epoch: 2, runtimeGeneration: 2 };
      const bPages = await command(server, ownerB.sessionId, {
        spaceId: "i2-team-b-private-space", expectedEpoch: bLease.epoch,
        expectedRuntimeGeneration: bLease.runtimeGeneration, method: "pages.list", params: {}
      });
      expect(aPages.status).toBe("applied");
      expect(bPages.status).toBe("applied");

      const localBinding = {
        spaceId: "i2-team-a-private-space", localSpaceId: "native-local-a",
        profileRef: "native-profile-a", nativeInstanceId: crypto.randomUUID(), runtimeGeneration: server.runtimeGeneration
      };
      expect((await request(server, "/product/native-spaces/bind", localBinding,
        ownerA.sessionId)).status).toBe(403);
      expect((await request(server, "/product/native-spaces/bind", localBinding,
        ownerB.sessionId, nativeBridgeToken)).status).toBe(403);
      const firstBindResponse = await request(server, "/product/native-spaces/bind", localBinding,
        ownerA.sessionId, nativeBridgeToken);
      expect(firstBindResponse.status).toBe(201);
      const firstBinding = await firstBindResponse.json() as { channelToken: string };
      expect(firstBinding.channelToken).toBeString();
      expect((await request(server, "/product/native-spaces/bind", {
        ...localBinding, spaceId: "i2-team-b-private-space"
      }, ownerA.sessionId, nativeBridgeToken)).status).toBe(403);
      expect((await request(server, "/product/native-spaces/bind", {
        ...localBinding, spaceId: "i2-team-b-private-space"
      }, ownerB.sessionId, nativeBridgeToken)).status).toBe(400);
      const pairing = { channelToken: firstBinding.channelToken, localSpaceId: localBinding.localSpaceId,
        profileRef: localBinding.profileRef, nativeInstanceId: localBinding.nativeInstanceId };
      const nextPath = "/product/native-spaces/commands/next";
      const resultPath = "/product/native-spaces/commands/result";
      const sdkId = crypto.randomUUID();
      const awaitingBrowser = command(server, ownerA.sessionId, {
        requestId: sdkId, spaceId: localBinding.spaceId, expectedEpoch: server.epoch,
        expectedRuntimeGeneration: server.runtimeGeneration, method: "pages.list", params: {}
      });
      // Exercise the HTTP handoff as a protocol peer. The packaged browser
      // journey independently checks which actual WebContents supplied a result.
      let delivered: { requestId: string; principalId: string; command: { requestId: string } } | undefined;
      const deadline = Date.now() + 10_000;
      while (!delivered && Date.now() < deadline) {
        const poll = await request(server, nextPath, pairing, ownerA.sessionId, nativeBridgeToken);
        expect(poll.status).toBe(200);
        delivered = (await poll.json() as { command?: typeof delivered }).command;
        if (!delivered) await Bun.sleep(20);
      }
      expect(delivered?.command.requestId).toBe(sdkId);
      expect(delivered?.principalId).toBe(ownerA.subjectId);
      const completion = { ...pairing, requestId: delivered!.requestId, result: { result: { pages: [] } } };
      expect((await request(server, resultPath, completion, ownerB.sessionId, nativeBridgeToken)).status).toBe(403);
      expect((await request(server, resultPath, { ...completion, result: { eventCursor: -1 } },
        ownerA.sessionId, nativeBridgeToken)).status).toBe(400);
      expect((await request(server, resultPath, { ...pairing, requestId: delivered!.requestId,
        error: { code: "OUTCOME_UNKNOWN", message: {} } }, ownerA.sessionId, nativeBridgeToken)).status).toBe(400);
      expect((await request(server, resultPath, completion, ownerA.sessionId, nativeBridgeToken)).status).toBe(200);
      expect(await awaitingBrowser).toMatchObject({ status: "applied", requestId: sdkId, result: { pages: [] } });
      expect((await request(server, resultPath, completion, ownerA.sessionId, nativeBridgeToken)).status).toBe(200);
      expect((await request(server, resultPath, completion, ownerB.sessionId, nativeBridgeToken)).status).toBe(403);
      const stalePoll = await request(server, "/product/native-spaces/pending", {
        channelToken: "not-the-channel", localSpaceId: localBinding.localSpaceId,
        profileRef: localBinding.profileRef, nativeInstanceId: localBinding.nativeInstanceId
      }, ownerA.sessionId, nativeBridgeToken);
      expect([403, 409]).toContain(stalePoll.status);
      const spacesA = await json(await request(server, "/product/spaces", undefined, ownerA.sessionId));
      const spacesB = await json(await request(server, "/product/spaces", undefined, ownerB.sessionId));
      expect(spacesA).toMatchObject([{ id: "i2-team-a-private-space", teamId: "i2-team-a" }]);
      expect(spacesB).toMatchObject([{ id: "i2-team-b-private-space", teamId: "i2-team-b" }]);

      const guessedA = {
        protocolVersion: "v1", requestId: crypto.randomUUID(), spaceId: "i2-team-a-private-space",
        expectedEpoch: server.epoch, expectedRuntimeGeneration: server.runtimeGeneration,
        pageId: server.pageId
      };
      const guessedB = {
        protocolVersion: "v1", requestId: crypto.randomUUID(), spaceId: "i2-team-b-private-space",
        expectedEpoch: bLease.epoch, expectedRuntimeGeneration: bLease.runtimeGeneration,
        pageId: "page-1"
      };
      for (const [body, method, params] of [
        [guessedA, "pages.list", {}], [guessedA, "page.snapshot", {}],
        [guessedA, "page.goto", { url: "http://127.0.0.1/denied" }],
        [guessedA, "page.file_download", {}], [guessedA, "page.stream", {}],
        [guessedB, "pages.list", {}], [guessedB, "page.snapshot", {}],
        [guessedB, "page.goto", { url: "http://127.0.0.1/denied" }],
        [guessedB, "page.file_download", {}]
      ] as const) {
        const foreignSession = body === guessedA ? ownerB.sessionId : ownerA.sessionId;
        const path = method === "page.stream" ? "/viewer/session" : "/product/commands";
        expect((await request(server, path, { ...body, method, params }, foreignSession)).status).toBe(403);
      }
      expect((await request(server, "/product/worker-tokens", {
        spaceId: "i2-team-a-private-space", runtimeGeneration: server.runtimeGeneration, operation: "pages.list"
      }, ownerB.sessionId)).status).toBe(403);
      expect((await request(server, "/product/worker-tokens", {
        spaceId: "i2-team-b-private-space", runtimeGeneration: bLease.runtimeGeneration, operation: "pages.list"
      }, ownerB.sessionId)).status).toBe(201);
      const bToken = await (await request(server, "/product/worker-tokens", {
        spaceId: "i2-team-b-private-space", runtimeGeneration: bLease.runtimeGeneration, operation: "pages.list"
      }, ownerB.sessionId)).json() as { token: string };
      expect((await request(server, "/product/worker-command", {
        ...guessedA, method: "pages.list", params: {}
      }, bToken.token)).status).toBe(403);
      expect((await request(server, "/product/runtime", {
        spaceId: "i2-team-a-private-space", action: "open"
      }, ownerB.sessionId)).status).toBe(403);

      const stateAfterPair = await new JsonControlPlanePersistence(statePath).load();
      expect(stateAfterPair.nativeControl?.bindings).toHaveLength(1);
      expect(stateAfterPair.nativeControl?.bindings[0]).toMatchObject({
        spaceId: localBinding.spaceId, localSpaceId: localBinding.localSpaceId,
        profileRef: localBinding.profileRef, runtimeGeneration: localBinding.runtimeGeneration
      });
      const stopResponse = await request(server, "/product/runtime", {
        spaceId: localBinding.spaceId, action: "stop"
      }, ownerA.sessionId);
      expect(stopResponse.status).toBe(200);
      const reopenResponse = await request(server, "/product/runtime", {
        spaceId: localBinding.spaceId, action: "open"
      }, ownerA.sessionId);
      expect(reopenResponse.status).toBe(200);
      const reopenedSpaces = await json(await request(server, "/product/spaces", undefined, ownerA.sessionId)) as
        Array<{ id: string; runtimeGeneration: number }>;
      const reopened = reopenedSpaces.find((space) => space.id === localBinding.spaceId)!;
      expect(reopened.runtimeGeneration).toBeGreaterThan(localBinding.runtimeGeneration);
      const reboundResponse = await request(server, "/product/native-spaces/bind", {
        ...localBinding, runtimeGeneration: reopened.runtimeGeneration
      }, ownerA.sessionId, nativeBridgeToken);
      expect(reboundResponse.status).toBe(201);
      const rebound = await reboundResponse.json() as { channelToken: string };
      expect(rebound.channelToken).not.toBe(firstBinding.channelToken);
      expect((await request(server, "/product/native-spaces/pending", {
        channelToken: firstBinding.channelToken, localSpaceId: localBinding.localSpaceId,
        profileRef: localBinding.profileRef, nativeInstanceId: localBinding.nativeInstanceId
      }, ownerA.sessionId, nativeBridgeToken)).status).toBe(403);
      const stateAfterRebind = await new JsonControlPlanePersistence(statePath).load();
      expect(stateAfterRebind.nativeControl?.bindings[0]).toMatchObject({
        spaceId: localBinding.spaceId, runtimeGeneration: reopened.runtimeGeneration
      });

      const logoutResponse = await request(server, "/product/logout", {}, ownerA.sessionId);
      expect(logoutResponse.status).toBe(200);
      expect((await request(server, "/product/spaces", undefined, ownerA.sessionId)).status).toBe(403);
      const ownerARelogin = await login(credentials[0]!);
      const afterRelogin = await request(server, "/product/native-spaces/bind", {
        ...localBinding, runtimeGeneration: reopened.runtimeGeneration
      }, ownerARelogin.sessionId, nativeBridgeToken);
      expect(afterRelogin.status).toBe(200);
      expect((await afterRelogin.json() as { channelToken: string }).channelToken)
        .toBe(rebound.channelToken);
      expect((await request(server, "/product/spaces", undefined, ownerB.sessionId)).status).toBe(200);

      const createLocal = "/product/native-spaces/create";
      expect((await request(server, createLocal, {}, ownerARelogin.sessionId)).status).toBe(403);
      expect((await request(server, createLocal, {}, ownerB.sessionId, nativeBridgeToken)).status).toBe(403);
      const localResponse = await request(server, createLocal, {}, ownerARelogin.sessionId, nativeBridgeToken);
      expect(localResponse.status).toBe(201);
      const local = await localResponse.json() as { spaceId: string; location: string; lifecycleState: string; runtimeGeneration: number };
      expect(local.lifecycleState).toBe("active");
      expect(local.location).toBe("local");
      const stateAfterCreation = await new JsonControlPlanePersistence(statePath).load();
      expect(stateAfterCreation.spaces.find(space => space.id === local.spaceId)?.runtimeHost).toBe("native-client");
      expect((await request(server, "/product/runtime", { spaceId: local.spaceId, action: "open" },
        ownerARelogin.sessionId)).status).toBe(403);
      expect(server.runtimeManager?.get(local.spaceId)).toBeUndefined();
      const localProfile = {
        spaceId: local.spaceId, localSpaceId: "native-client-local", profileRef: "native-client-profile",
        runtimeGeneration: local.runtimeGeneration, nativeInstanceId: crypto.randomUUID()
      };
      const bindPath = "/product/native-spaces/bind";
      const initial = await request(server, bindPath, localProfile, ownerARelogin.sessionId, nativeBridgeToken);
      expect(initial.status).toBe(201);
      const oldChannel = (await initial.json() as { channelToken: string }).channelToken;
      const replacement = {
        ...localProfile, nativeInstanceId: crypto.randomUUID(), expectedChannelToken: oldChannel
      };
      const rotated = await request(server, bindPath, replacement, ownerARelogin.sessionId, nativeBridgeToken);
      expect(rotated.status).toBe(201);
      const newBinding = await rotated.json() as { channelToken: string; runtimeGeneration: number };
      expect(newBinding.runtimeGeneration).toBe(local.runtimeGeneration + 1);
      expect(newBinding.channelToken === oldChannel).toBe(false);
      const retry = await request(server, bindPath, replacement, ownerARelogin.sessionId, nativeBridgeToken);
      expect(retry.status).toBe(200);
      expect((await retry.json() as { channelToken: string }).channelToken === newBinding.channelToken).toBe(true);
      const staleConsumer = await request(server, nextPath, {
        ...localProfile, channelToken: oldChannel
      }, ownerARelogin.sessionId, nativeBridgeToken);
      expect(staleConsumer.status).toBe(403);
      expect((await request(server, "/product/worker-tokens", {
        spaceId: local.spaceId, runtimeGeneration: local.runtimeGeneration, operation: "pages.list"
      }, ownerARelogin.sessionId)).status).toBe(403);
      const cloudResponse = await request(server, "/product/spaces/create", {}, ownerARelogin.sessionId);
      expect(cloudResponse.status).toBe(201);
      expect(await cloudResponse.json()).toMatchObject({ location: "cloud" });

      const screenshotRequestId = "synthetic-i2-space-export";
      const screenshot = await request(server, "/screenshot", {
        ...guessedA, requestId: screenshotRequestId, method: "page.screenshot", params: {}
      }, server.authToken);
      expect(screenshot.status).toBe(200);
      expect((await request(server, "/screenshot", guessedA, ownerB.sessionId)).status).toBe(401);
      expect((await request(server, "/artifacts/" + screenshotRequestId, undefined, ownerB.sessionId)).status)
        .toBe(401);
      expect((await request(server, "/stream", guessedA, ownerB.sessionId)).status).toBe(401);
      expect((await request(server, "/commands", guessedA, ownerB.sessionId)).status).toBe(401);
      await server.stop();
      server = await startServer();
      const restored = await new JsonControlPlanePersistence(statePath).load();
      const restoredLocal = restored.spaces.find(space => space.id === local.spaceId);
      expect(restoredLocal?.runtimeHost).toBe("native-client");
      expect(restoredLocal?.lifecycleState).toBe("active");
      expect(restoredLocal?.runtimeGeneration).toBeGreaterThan(local.runtimeGeneration);
      expect((await request(server, "/product/runtime", { spaceId: local.spaceId, action: "open" },
        ownerARelogin.sessionId)).status).toBe(403);
      expect(server.runtimeManager?.get(local.spaceId)).toBeUndefined();
    } finally {
      await server?.stop();
      await rm(root, { recursive: true, force: true });
    }
  },
  90_000
);

async function request(
  control: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>>,
  path: string,
  body?: unknown,
  bearer?: string,
  nativeBridgeToken?: string
): Promise<Response> {
  return fetch(new URL(path, control.commandUrl), {
    method: body === undefined ? "GET" : "POST",
    headers: {
      ...(body === undefined ? {} : { "content-type": "application/json" }),
      ...(bearer === undefined ? {} : { authorization: "Bearer " + bearer }),
      ...(nativeBridgeToken === undefined ? {} : { "x-cloud-chrome-native-bridge": nativeBridgeToken })
    },
    body: body === undefined ? undefined : JSON.stringify(
      body !== null && typeof body === "object" && "protocolVersion" in body
        ? { ...body, deadlineMs: Date.now() + 15_000 } : body
    )
  });
}

async function command(
  control: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>>,
  session: string,
  input: Record<string, unknown>
): Promise<Record<string, unknown>> {
  return await (await request(control, "/product/commands", {
    protocolVersion: "v1", requestId: crypto.randomUUID(), ...input
  }, session)).json() as Record<string, unknown>;
}

async function json(response: Response): Promise<unknown> {
  return response.json();
}
