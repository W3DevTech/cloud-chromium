import { afterEach, beforeEach, describe, expect, spyOn, test } from "bun:test";
import { memoryAdapter } from "better-auth/adapters/memory";
import {
  BetterAuthLoginProvider, createProductAuthRoutes, createProductBetterAuth, MemoryProductSessionStore
} from "@cloud-chrome/auth";
import {
  ANALYTICS_CONTEXT_HEADER, ANALYTICS_LIMITS, ANALYTICS_PATH, createAnalyticsIngest, createLauncherHandler, Launcher,
  MemoryInstallRegistry, MemorySandboxRegistry, type BoatApi
} from "../src";
import { serveLauncherRequest, withoutTrailingSlash } from "../../../apps/site/src/server/launcher";

/**
 * The statistics route as it is really served: every `/api` request first goes
 * through the site's wrapper (`apps/site/src/server/launcher.ts`). The canonical
 * path ends in a slash, which the wrapper rewrites for other routes by reading
 * the whole body. These tests go through the wrapper, with bodies that count how
 * much of them was read.
 */

const ORIGIN = "https://cloudchromium.example.test";
const ID = "3f9c1d2e-5a6b-4c7d-8e9f-0a1b2c3d4e5f";
const GOOD = JSON.stringify({ id: ID, events: [{ event: "app_started", properties: { app_version: "160.0.8195.45", os: "linux" } }] });
const CHUNK = 1024;
/** A runtime may read one chunk or two ahead of the consumer. */
const READ_AHEAD_SLACK = 64 * 1024;

/** A body of `total` bytes that records how many bytes anyone pulled from it. */
function countingBody(total: number): { stream: ReadableStream<Uint8Array>; pulled: () => number } {
  let sent = 0;
  const chunk = new Uint8Array(CHUNK).fill(32);
  const stream = new ReadableStream<Uint8Array>({
    pull(controller) {
      if (sent >= total) {
        controller.close();
        return;
      }
      sent += CHUNK;
      controller.enqueue(chunk);
    }
  });
  return { stream, pulled: () => sent };
}

function streamed(body: ReadableStream<Uint8Array>, headers: Record<string, string> = {}, path = ANALYTICS_PATH): Request {
  return new Request(ORIGIN + path, {
    method: "POST",
    headers: { "content-type": "application/json", ...headers },
    body,
    duplex: "half"
  } as RequestInit);
}

let posted: Array<{ url: string }>;
let fetchStub: typeof fetch;
let errors: ReturnType<typeof spyOn>;
beforeEach(() => {
  posted = [];
  fetchStub = (async (url: unknown) => {
    posted.push({ url: String(url) });
    return new Response("{}", { status: 200 });
  }) as unknown as typeof fetch;
  errors = spyOn(console, "error").mockImplementation(() => {});
});
afterEach(() => errors.mockRestore());

function service() {
  const auth = createProductBetterAuth({
    publicOrigin: ORIGIN, secret: "auth-secret-that-is-at-least-32-characters", signUpAllowlist: ["*"],
    database: memoryAdapter({ user: [], session: [], account: [], verification: [] })
  });
  const provider = new BetterAuthLoginProvider({ publicOrigin: ORIGIN, sessions: new MemoryProductSessionStore() });
  const launcher = new Launcher({
    registry: new MemorySandboxRegistry(), boat: {} as BoatApi, launcherSecret: "launcher-secret-that-is-at-least-32-chars",
    launcherOrigin: ORIGIN, goldenSnapshot: "golden"
  });
  return {
    handle: createLauncherHandler({
      provider, launcher, installs: new MemoryInstallRegistry(), cronSecret: "cron-secret-0123456789",
      analytics: createAnalyticsIngest({ posthog: { host: "http://127.0.0.1:9", projectKey: "phc_fake" }, fetch: fetchStub }),
      authRoutes: createProductAuthRoutes({ auth, provider, publicOrigin: ORIGIN, signUpOpen: true })
    })
  };
}

describe("the statistics route through the site wrapper, on its canonical path", () => {
  const HUGE = 50 * 1024 * 1024;

  for (const marker of ["sandbox", "automation"] as const) {
    test(`a ${marker} request is dropped without its body being read`, async () => {
      const body = countingBody(HUGE);
      const response = await serveLauncherRequest(service(), streamed(body.stream, { [ANALYTICS_CONTEXT_HEADER]: marker }));
      expect(response.status).toBe(202);
      expect(await response.json()).toEqual({ status: "dropped", reason: marker });
      expect(body.pulled()).toBeLessThanOrEqual(READ_AHEAD_SLACK);
      expect(posted).toHaveLength(0);
    });
  }

  test("an unmarked body is cut at the cap, not read to the end", async () => {
    const body = countingBody(HUGE);
    const response = await serveLauncherRequest(service(), streamed(body.stream));
    expect(response.status).toBe(413);
    expect(body.pulled()).toBeLessThanOrEqual(ANALYTICS_LIMITS.maxBodyBytes + READ_AHEAD_SLACK);
    expect(body.pulled()).toBeLessThan(HUGE / 100);
    expect(posted).toHaveLength(0);
  });

  test("a declared length over the cap is refused before anything is read", async () => {
    const body = countingBody(HUGE);
    const response = await serveLauncherRequest(
      service(), streamed(body.stream, { "content-length": String(HUGE) })
    );
    expect(response.status).toBe(413);
    expect(body.pulled()).toBeLessThanOrEqual(READ_AHEAD_SLACK);
  });

  test("a marked request with a wrong content type is still dropped, not read", async () => {
    const body = countingBody(HUGE);
    const response = await serveLauncherRequest(
      service(), streamed(body.stream, { "content-type": "text/plain", [ANALYTICS_CONTEXT_HEADER]: "sandbox" })
    );
    expect(response.status).toBe(202);
    expect(body.pulled()).toBeLessThanOrEqual(READ_AHEAD_SLACK);
  });

  test("every spelling of the path reaches the route unrewritten and still works", async () => {
    for (const path of ["/api/analytics/events/", "/api/analytics/events", "/api/analytics/events//"]) {
      const request = new Request(ORIGIN + path, { method: "POST", headers: { "content-type": "application/json" }, body: GOOD });
      expect(await withoutTrailingSlash(request)).toBe(request);
      const response = await serveLauncherRequest(service(), new Request(ORIGIN + path, {
        method: "POST", headers: { "content-type": "application/json" }, body: GOOD
      }));
      expect(response.status).toBe(202);
      expect(await response.json()).toEqual({ status: "accepted", events: 1 });
    }
    expect(posted).toHaveLength(3);
  });

  test("a body that is a real HTTP upload is refused at the cap through a real server", async () => {
    const server = Bun.serve({ port: 0, fetch: (request) => serveLauncherRequest(service(), request) });
    try {
      const base = "http://127.0.0.1:" + server.port;
      const big = "x".repeat(2 * 1024 * 1024);
      const unmarked = await fetch(base + ANALYTICS_PATH, { method: "POST", headers: { "content-type": "application/json" }, body: big });
      expect(unmarked.status).toBe(413);
      const marked = await fetch(base + ANALYTICS_PATH, {
        method: "POST", headers: { "content-type": "application/json", [ANALYTICS_CONTEXT_HEADER]: "sandbox" }, body: big
      });
      expect(marked.status).toBe(202);
      expect(await marked.json()).toEqual({ status: "dropped", reason: "sandbox" });
      const ok = await fetch(base + ANALYTICS_PATH, { method: "POST", headers: { "content-type": "application/json" }, body: GOOD });
      expect(ok.status).toBe(202);
    } finally {
      await server.stop(true);
    }
  });
});

describe("other routes keep their trailing-slash rewrite", () => {
  test("a path with a slash is rewritten without it and its body is kept", async () => {
    const request = new Request(ORIGIN + "/api/sandbox/", { method: "POST", body: "{\"a\":1}", headers: { "content-type": "application/json" } });
    const rewritten = await withoutTrailingSlash(request);
    expect(new URL(rewritten.url).pathname).toBe("/api/sandbox");
    expect(await rewritten.text()).toBe("{\"a\":1}");
    expect(rewritten.method).toBe("POST");
  });

  test("a path without a slash, and the root, are left alone", async () => {
    for (const path of ["/api/sandbox", "/"]) {
      const request = new Request(ORIGIN + path);
      expect(await withoutTrailingSlash(request)).toBe(request);
    }
  });

  test("an unconfigured launcher answers 503 and does not read the body", async () => {
    const body = countingBody(10 * 1024 * 1024);
    const response = await serveLauncherRequest(undefined, streamed(body.stream));
    expect(response.status).toBe(503);
    expect(body.pulled()).toBeLessThanOrEqual(READ_AHEAD_SLACK);
  });
});
