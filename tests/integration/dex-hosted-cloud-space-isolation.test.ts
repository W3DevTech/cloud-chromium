import assert from "node:assert/strict";
import { createServer } from "node:http";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { expect, test } from "bun:test";
import { OpenIdLoginProvider, type ProductSession } from "../../packages/identity/src";
import {
  createStandaloneControlPlaneAsync, InMemoryStore, JsonControlPlanePersistence,
  LeaseService, SpaceAuthorizationService, SpaceRegistry
} from "../../services/control-plane/src";
import { authorizeDex, dexCallback, redirectUri, type FixtureLogin } from "../fixtures/dex-login";

const issuerText = process.env.CLOUD_CHROME_TEST_DEX_ISSUER;
const credentialsPath = process.env.CLOUD_CHROME_TEST_DEX_CREDENTIALS;
const chromePath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
const hostedAcceptance = process.env.CLOUD_CHROME_TEST_HOSTED_CLOUD_ISOLATION === "1";

test.skipIf(!hostedAcceptance)(
  "hosted Cloud Spaces isolate real Dex teams, profiles, and runtime authority",
  async () => {
    assert(issuerText && credentialsPath && chromePath,
      "Hosted Cloud isolation requires the real Dex issuer, credentials, and packaged Chromium binary");
    const issuer = new URL(issuerText!);
    const credentials = await Bun.file(credentialsPath!).json() as FixtureLogin[];
    assert(credentials[0] && credentials[1], "Two independent Go Dex accounts are required");
    const provider = await OpenIdLoginProvider.discover({ issuer, clientId: "cloud-chromium", redirectUri });
    const login = async (user: FixtureLogin): Promise<ProductSession> => {
      const start = await provider.beginLogin({ redirectUri: redirectUri.href });
      const callbackUrl = await authorizeDex(start, user, issuer);
      return provider.completeLogin(dexCallback(start, callbackUrl));
    };
    const [ownerA, ownerB] = await Promise.all([login(credentials[0]), login(credentials[1])]);
    expect(ownerA.subjectId).not.toBe(ownerB.subjectId);

    const root = await mkdtemp(join(tmpdir(), "cloud-chromium-hosted-cloud-isolation-"));
    const statePath = join(root, "control-plane.json");
    const fixture = createServer((request, response) => {
      const url = new URL(request.url ?? "/", `http://${request.headers.host ?? "127.0.0.1"}`);
      if (url.pathname === "/login/c" || url.pathname === "/login/d") {
        const account = url.pathname.endsWith("/c") ? "c" : "d";
        response.setHeader("set-cookie", `account=${account}; Path=/; SameSite=Lax; Max-Age=86400`);
        response.writeHead(200, { "content-type": "text/html; charset=utf-8" });
        response.end(`<title>Fixture account ${account}</title><main>Fixture account ${account}</main>`);
        return;
      }
      if (url.pathname === "/account") {
        const account = request.headers.cookie?.match(/(?:^|; )account=([cd])(?:;|$)/)?.[1] ?? "none";
        response.writeHead(200, { "content-type": "text/html; charset=utf-8" });
        response.end(`<title>Fixture account ${account}</title><main>Fixture account ${account}</main>`);
        return;
      }
      response.writeHead(404);
      response.end();
    });
    await new Promise<void>((resolve, reject) => {
      fixture.once("error", reject);
      fixture.listen(0, "127.0.0.1", resolve);
    });
    const address = fixture.address();
    assert(address && typeof address !== "string", "Fixture server did not bind an ephemeral port");
    const fixtureOrigin = `http://127.0.0.1:${address.port}`;

    const spaces = new SpaceRegistry();
    const cloudC = spaces.create({
      id: "v1-cloud-team-a", teamId: "v1-team-a", ownerId: ownerA.subjectId,
      profileRef: "v1-profile-team-a", location: "cloud"
    });
    const cloudD = spaces.create({
      id: "v1-cloud-team-b", teamId: "v1-team-b", ownerId: ownerB.subjectId,
      profileRef: "v1-profile-team-b", location: "cloud"
    });
    const authorization = new SpaceAuthorizationService(spaces);
    const now = Date.now();
    authorization.grantOwner(cloudC, now);
    authorization.grantOwner(cloudD, now);
    const store = new InMemoryStore();
    const leases = new LeaseService(store, authorization);
    leases.grant({
      spaceId: cloudC.id, principalId: ownerA.subjectId, holder: "human",
      runtimeGeneration: cloudC.runtimeGeneration, nowMs: now, ttlMs: 120_000
    }, { subjectId: ownerA.subjectId, teamId: cloudC.teamId });
    leases.grant({
      spaceId: cloudD.id, principalId: ownerB.subjectId, holder: "human",
      runtimeGeneration: cloudD.runtimeGeneration, nowMs: now, ttlMs: 120_000
    }, { subjectId: ownerB.subjectId, teamId: cloudD.teamId });
    await new JsonControlPlanePersistence(statePath).saveFrom(spaces, authorization, store);

    const startServer = () => createStandaloneControlPlaneAsync({
      runtime: "chromium", hostname: "127.0.0.1", port: 0,
      authToken: crypto.randomUUID(), teamId: cloudC.teamId, spaceId: cloudC.id,
      principalId: ownerA.subjectId, chromeBinary: chromePath!, userDataRoot: join(root, "profiles"),
      noSandbox: false, headless: true, productIdentityProvider: provider,
      workerLocation: "cloud", statePath
    });
    let server: Awaited<ReturnType<typeof startServer>> | undefined;
    try {
      server = await startServer();
      const open = async (spaceId: string, sessionId: string) => {
        const response = await request(server!, "/product/runtime", { spaceId, action: "open" }, sessionId);
        const body = await response.text();
        expect(response.status, body).toBe(200);
        return JSON.parse(body) as { location: string; lease: { epoch: number; runtimeGeneration: number } };
      };
      const openedC = await open(cloudC.id, ownerA.sessionId);
      const openedD = await open(cloudD.id, ownerB.sessionId);
      expect(openedC.location).toBe("cloud");
      expect(openedD.location).toBe("cloud");

      const listSpaces = async (sessionId: string) => await (await request(
        server!, "/product/spaces", undefined, sessionId)).json() as Array<{
          id: string; teamId: string; location: string;
          lease: { epoch: number; runtimeGeneration: number };
        }>;
      expect(await listSpaces(ownerA.sessionId)).toEqual([
        expect.objectContaining({ id: cloudC.id, teamId: cloudC.teamId, location: "cloud" })
      ]);
      expect(await listSpaces(ownerB.sessionId)).toEqual([
        expect.objectContaining({ id: cloudD.id, teamId: cloudD.teamId, location: "cloud" })
      ]);

      const scopeC = { spaceId: cloudC.id, expectedEpoch: openedC.lease.epoch,
        expectedRuntimeGeneration: openedC.lease.runtimeGeneration };
      const scopeD = { spaceId: cloudD.id, expectedEpoch: openedD.lease.epoch,
        expectedRuntimeGeneration: openedD.lease.runtimeGeneration };
      const call = async (scope: typeof scopeC, sessionId: string, method: string,
        params: Record<string, unknown> = {}, pageId?: string) => {
        const response = await request(server!, "/product/commands", {
          protocolVersion: "v1", requestId: crypto.randomUUID(), ...scope, method, params,
          deadlineMs: Date.now() + 30_000, ...(pageId ? { pageId } : {})
        }, sessionId);
        expect(response.status).toBe(200);
        const receipt = await response.json() as { status: string; result?: any; errorCode?: string };
        expect(receipt.status).toBe("applied");
        return receipt.result;
      };
      const pagesC = await call(scopeC, ownerA.sessionId, "pages.list") as { pages: Array<{ pageId: string }> };
      const pagesD = await call(scopeD, ownerB.sessionId, "pages.list") as { pages: Array<{ pageId: string }> };
      expect(pagesC.pages.length).toBeGreaterThan(0);
      expect(pagesD.pages.length).toBeGreaterThan(0);
      const pageC = pagesC.pages[0]!.pageId;
      const pageD = pagesD.pages[0]!.pageId;

      const visit = async (scope: typeof scopeC, sessionId: string, pageId: string, path: string, title: string) => {
        await call(scope, sessionId, "page.goto", { url: new URL(path, fixtureOrigin).href }, pageId);
        const pages = await call(scope, sessionId, "pages.list") as { pages: Array<{ pageId: string; title: string }> };
        expect(pages.pages.find(page => page.pageId === pageId)?.title).toBe(title);
      };
      await visit(scopeC, ownerA.sessionId, pageC, "/login/c", "Fixture account c");
      await visit(scopeD, ownerB.sessionId, pageD, "/account", "Fixture account none");
      await visit(scopeD, ownerB.sessionId, pageD, "/login/d", "Fixture account d");
      await visit(scopeC, ownerA.sessionId, pageC, "/account", "Fixture account c");
      await visit(scopeD, ownerB.sessionId, pageD, "/account", "Fixture account d");

      for (const [scope, foreignSession, pageId] of [
        [scopeC, ownerB.sessionId, pageC], [scopeD, ownerA.sessionId, pageD]
      ] as const) {
        for (const method of ["pages.list", "page.snapshot", "page.goto", "page.file_download"]) {
          const response = await request(server!, "/product/commands", {
            protocolVersion: "v1", requestId: crypto.randomUUID(), ...scope, method,
            params: method === "page.goto" ? { url: new URL("/denied", fixtureOrigin).href } : {},
            pageId, deadlineMs: Date.now() + 15_000
          }, foreignSession);
          expect(response.status).toBe(403);
        }
        expect((await request(server!, "/viewer/session", {
          protocolVersion: "v1", requestId: crypto.randomUUID(), ...scope,
          method: "page.stream", params: {}, pageId, deadlineMs: Date.now() + 15_000
        }, foreignSession)).status).toBe(403);
        expect((await request(server!, "/product/runtime", {
          spaceId: scope.spaceId, action: "open"
        }, foreignSession)).status).toBe(403);
        expect((await request(server!, "/product/worker-tokens", {
          spaceId: scope.spaceId, runtimeGeneration: scope.expectedRuntimeGeneration, operation: "pages.list"
        }, foreignSession)).status).toBe(403);
      }
      const tokenDResponse = await request(server!, "/product/worker-tokens", {
        spaceId: cloudD.id, runtimeGeneration: scopeD.expectedRuntimeGeneration, operation: "pages.list"
      }, ownerB.sessionId);
      expect(tokenDResponse.status).toBe(201);
      const tokenD = await tokenDResponse.json() as { token: string };
      expect((await request(server!, "/product/worker-command", {
        protocolVersion: "v1", requestId: crypto.randomUUID(), ...scopeC,
        method: "pages.list", params: {}, deadlineMs: Date.now() + 15_000
      }, tokenD.token)).status).toBe(403);
      const tokenCResponse = await request(server!, "/product/worker-tokens", {
        spaceId: cloudC.id, runtimeGeneration: scopeC.expectedRuntimeGeneration, operation: "pages.list"
      }, ownerA.sessionId);
      expect(tokenCResponse.status).toBe(201);
      const tokenC = await tokenCResponse.json() as { token: string };
      expect((await request(server!, "/product/worker-command", {
        protocolVersion: "v1", requestId: crypto.randomUUID(), ...scopeD,
        method: "pages.list", params: {}, deadlineMs: Date.now() + 15_000
      }, tokenC.token)).status).toBe(403);

      const stoppedD = await request(server!, "/product/runtime", { spaceId: cloudD.id, action: "stop" }, ownerB.sessionId);
      expect(stoppedD.status).toBe(200);
      const reopenedD = await open(cloudD.id, ownerB.sessionId);
      expect(reopenedD.lease.runtimeGeneration).toBeGreaterThan(openedD.lease.runtimeGeneration);
      expect(reopenedD.lease.epoch).toBeGreaterThan(openedD.lease.epoch);
      const reopenedScopeD = { spaceId: cloudD.id, expectedEpoch: reopenedD.lease.epoch,
        expectedRuntimeGeneration: reopenedD.lease.runtimeGeneration };
      const reopenedPages = await call(reopenedScopeD, ownerB.sessionId, "pages.list") as {
        pages: Array<{ pageId: string }>
      };
      expect(reopenedPages.pages.some(page => page.pageId === pageD)).toBe(true);
      await visit(scopeC, ownerA.sessionId, pageC, "/account", "Fixture account c");
      await visit(reopenedScopeD, ownerB.sessionId, pageD, "/account", "Fixture account d");
      const [spacesAfterRestartA, spacesAfterRestartB] = await Promise.all([
        listSpaces(ownerA.sessionId), listSpaces(ownerB.sessionId)
      ]);
      expect(spacesAfterRestartA[0]?.lease).toMatchObject(openedC.lease);
      expect(spacesAfterRestartB[0]?.lease).toMatchObject(reopenedD.lease);
    } finally {
      await server?.stop();
      await new Promise<void>(resolve => fixture.close(() => resolve()));
      await rm(root, { recursive: true, force: true });
    }
  },
  120_000
);

async function request(
  control: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>>,
  path: string,
  body?: unknown,
  bearer?: string
): Promise<Response> {
  return fetch(new URL(path, control.commandUrl), {
    method: body === undefined ? "GET" : "POST",
    headers: {
      ...(body === undefined ? {} : { "content-type": "application/json" }),
      ...(bearer === undefined ? {} : { authorization: "Bearer " + bearer })
    },
    body: body === undefined ? undefined : JSON.stringify(body)
  });
}
