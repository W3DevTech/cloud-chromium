import { afterAll, afterEach, beforeAll, beforeEach, describe, expect, spyOn, test } from "bun:test";
import { memoryAdapter } from "better-auth/adapters/memory";
import {
  BetterAuthLoginProvider, createProductAuthRoutes, createProductBetterAuth, MemoryProductSessionStore
} from "@cloud-chrome/auth";
import {
  ANALYTICS_CONTEXT_HEADER, ANALYTICS_EVENTS, ANALYTICS_ID_PATTERN, ANALYTICS_LIMITS, ANALYTICS_PATH, ANALYTICS_PROPERTIES,
  analyticsManifest, createAnalyticsIngest, createLauncherHandler, launcherFromEnvironment, Launcher, MemoryInstallRegistry,
  MemorySandboxRegistry, parsePostHogHost, posthogFromEnvironment, validateAnalyticsEvent,
  type AnalyticsEventName, type AnalyticsIngestOptions, type AnalyticsRejection, type BoatApi
} from "../src";

const ORIGIN = "https://launcher.example.test";
const PROJECT_KEY = "phc_fake_project_key_for_tests_only";
const ID = "3f9c1d2e-5a6b-4c7d-8e9f-0a1b2c3d4e5f";
const CLIENT_IPS = ["203.0.113.77", "198.51.100.23", "2001:db8::77"];

interface Captured { method: string; url: string; headers: Record<string, string>; body: string }

/** A PostHog stand-in on a real local port: it records every request in full. */
class FakePostHog {
  readonly requests: Captured[] = [];
  status = 200;
  private server!: ReturnType<typeof Bun.serve>;
  get host(): string { return "http://127.0.0.1:" + this.server.port; }
  start(): void {
    this.server = Bun.serve({
      port: 0,
      fetch: async (request) => {
        const headers: Record<string, string> = {};
        request.headers.forEach((value, name) => { headers[name] = value; });
        this.requests.push({ method: request.method, url: request.url, headers, body: await request.text() });
        return new Response(JSON.stringify({ status: 1 }), { status: this.status });
      }
    });
  }
  stop(): void { void this.server.stop(true); }
  reset(): void { this.requests.length = 0; this.status = 200; }
  get everything(): string { return JSON.stringify(this.requests); }
}

const posthog = new FakePostHog();
beforeAll(() => posthog.start());
afterAll(() => posthog.stop());

let errors: ReturnType<typeof spyOn>;
let logs: ReturnType<typeof spyOn>;
beforeEach(() => {
  posthog.reset();
  errors = spyOn(console, "error").mockImplementation(() => {});
  logs = spyOn(console, "log").mockImplementation(() => {});
});
afterEach(() => {
  errors.mockRestore();
  logs.mockRestore();
});

/** Everything the server printed. Must never hold an id, an address or a key. */
function printed(): string {
  return JSON.stringify([...errors.mock.calls, ...logs.mock.calls]);
}

function ingest(options: AnalyticsIngestOptions = {}) {
  return createAnalyticsIngest({ posthog: { host: posthog.host, projectKey: PROJECT_KEY }, ...options });
}

function post(body: unknown, init: { headers?: Record<string, string>; raw?: boolean; path?: string } = {}): Request {
  return new Request(ORIGIN + (init.path ?? ANALYTICS_PATH), {
    method: "POST",
    headers: { "content-type": "application/json", ...init.headers },
    body: init.raw === true ? (body as string) : JSON.stringify(body)
  });
}

function sample(name: AnalyticsEventName): { event: string; properties: Record<string, string> } {
  const properties: Record<string, string> = {};
  for (const key of ANALYTICS_EVENTS[name].properties) {
    const spec = ANALYTICS_PROPERTIES[key];
    properties[key] = spec.kind === "enum" ? spec.values[0]! : "160.0.8195.45";
  }
  return { event: name, properties };
}

const batch = (events: unknown[], extra: Record<string, unknown> = {}) => ({ id: ID, events, ...extra });

async function answer(response: Response): Promise<{ status: number; body: Record<string, any> }> {
  return { status: response.status, body: await response.json() as Record<string, any> };
}

/** Run a request through the ingest the way the launcher handler does: errors become responses. */
async function run(service: ReturnType<typeof ingest>, request: Request): Promise<{ status: number; body: Record<string, any>; headers?: Record<string, string> }> {
  try {
    return await answer(await service.handle(request));
  } catch (error) {
    const failure = error as { status: number; code: string; message: string; headers: Record<string, string> };
    return { status: failure.status, body: { errorCode: failure.code, message: failure.message }, headers: failure.headers };
  }
}

describe("every allowed event", () => {
  for (const name of Object.keys(ANALYTICS_EVENTS) as AnalyticsEventName[]) {
    test(name + " is accepted and forwarded anonymously", async () => {
      const result = await run(ingest(), post(batch([sample(name)])));
      expect(result).toMatchObject({ status: 202, body: { status: "accepted", events: 1 } });
      expect(posthog.requests).toHaveLength(1);
      const sent = posthog.requests[0]!;
      expect(sent.method).toBe("POST");
      expect(new URL(sent.url).pathname).toBe("/batch/");
      expect(new URL(sent.url).searchParams.get("ip")).toBe("0");
      const forwarded = JSON.parse(sent.body);
      expect(forwarded.api_key).toBe(PROJECT_KEY);
      expect(forwarded.batch).toHaveLength(1);
      expect(forwarded.batch[0]).toMatchObject({ event: name, distinct_id: ID });
      expect(forwarded.batch[0].properties).toEqual({
        ...sample(name).properties,
        $process_person_profile: false, $ip: null, $geoip_disable: true, $lib: "cloudchromium-launcher"
      });
      expect(Object.keys(forwarded.batch[0]).sort()).toEqual(["distinct_id", "event", "properties", "timestamp"]);
    });
  }

  test("a full batch of every event is forwarded in one request", async () => {
    const names = Object.keys(ANALYTICS_EVENTS) as AnalyticsEventName[];
    expect(names.length).toBeLessThanOrEqual(ANALYTICS_LIMITS.maxEventsPerBatch);
    const result = await run(ingest(), post(batch(names.map(sample))));
    expect(result.body).toEqual({ status: "accepted", events: names.length });
    expect(posthog.requests).toHaveLength(1);
    expect(JSON.parse(posthog.requests[0]!.body).batch.map((e: { event: string }) => e.event)).toEqual(names);
  });

  test("every enum value of every property is accepted", () => {
    for (const [name, spec] of Object.entries(ANALYTICS_PROPERTIES)) {
      if (spec.kind !== "enum") continue;
      for (const value of spec.values) {
        const owner = (Object.keys(ANALYTICS_EVENTS) as AnalyticsEventName[]).find((e) => (ANALYTICS_EVENTS[e].properties as readonly string[]).includes(name))!;
        const event = sample(owner);
        event.properties[name] = value;
        expect(validateAnalyticsEvent(event).ok).toBe(true);
      }
    }
  });
});

describe("versions are real version numbers and nothing else", () => {
  const accepted = ["160.0.8195.45", "160.0.8195.145", "0.0.0.0", "99.0.1.1", "999.999.99999.999", "161.0.8200.2"];
  for (const version of accepted) {
    test(version + " is accepted", () => {
      for (const name of ["app_started", "app_updated"] as const) {
        const event = sample(name);
        event.properties.app_version = version;
        if (name === "app_updated") event.properties.previous_version = version;
        expect(validateAnalyticsEvent(event).ok).toBe(true);
      }
    });
  }

  test("the reviewer's three payloads get 400 and never reach PostHog", async () => {
    for (const version of ["1.0-johnsmithgmail", "1.0+my.bank.com", "123456789012.345678901234.567890123456"]) {
      const event = sample("app_started");
      event.properties.app_version = version;
      const result = await run(ingest(), post(batch([event])));
      expect(result.status).toBe(400);
      expect(JSON.stringify(result.body)).not.toContain(version);
    }
    expect(posthog.requests).toHaveLength(0);
  });

  test("whatever the pattern accepts holds only digits and three dots, at most 14 digits", () => {
    const spec = ANALYTICS_PROPERTIES.app_version;
    for (const version of accepted) {
      expect(spec.pattern.test(version)).toBe(true);
      expect(version).toMatch(/^[0-9.]+$/);
      expect(version.replace(/\./g, "").length).toBeLessThanOrEqual(14);
      expect(version.length).toBeLessThanOrEqual(spec.maxLength);
    }
    expect(ANALYTICS_PROPERTIES.previous_version.pattern.source).toBe(spec.pattern.source);
  });
});

describe("what is not on the list is refused", () => {
  const good = () => sample("app_error");
  const withProps = (extra: Record<string, unknown>) => ({ ...good(), properties: { ...good().properties, ...extra } });
  const without = (key: string) => {
    const event = good();
    delete event.properties[key];
    return event;
  };
  const FREE_TEXT = "TypeError: cannot read https://secret.example/inbox for alice@example.com";

  const bad: Array<[string, unknown, AnalyticsRejection]> = [
    ["unknown event", { event: "page_viewed", properties: {} }, "unknown_event"],
    ["autocapture event name", { event: "$autocapture", properties: {} }, "unknown_event"],
    ["pageview event name", { event: "$pageview", properties: {} }, "unknown_event"],
    ["prototype event name", { event: "__proto__", properties: {} }, "unknown_event"],
    ["constructor event name", { event: "constructor", properties: {} }, "unknown_event"],
    ["event name with different case", { event: "APP_STARTED", properties: sample("app_started").properties }, "unknown_event"],
    ["event name with a space", { event: "app_started ", properties: sample("app_started").properties }, "unknown_event"],
    ["event name that is a number", { event: 7, properties: {} }, "wrong_type"],
    ["event name that is null", { event: null, properties: {} }, "wrong_type"],
    ["event missing", { properties: {} }, "wrong_type"],
    ["event is a string", "app_started", "not_an_object"],
    ["event is null", null, "not_an_object"],
    ["event is an array", [], "not_an_object"],
    ["properties missing", { event: "app_started" }, "not_an_object"],
    ["properties is an array", { event: "app_started", properties: [] }, "not_an_object"],
    ["properties is a string", { event: "app_started", properties: "os=linux" }, "not_an_object"],
    ["event with a timestamp", { ...sample("app_started"), timestamp: "2026-01-01T00:00:00Z" }, "unknown_property"],
    ["event with its own distinct_id", { ...sample("app_started"), distinct_id: "someone" }, "unknown_property"],
    ["event with $set", { ...sample("app_started"), $set: { email: "a@b.c" } }, "unknown_property"],
    ["event with an extra property", withProps({ url: "https://example.com/" }), "unknown_property"],
    ["property from another event", { ...sample("app_started"), properties: { ...sample("app_started").properties, error_code: "UNKNOWN" } }, "unknown_property"],
    ["property that should be absent (previous_version)", { ...sample("app_started"), properties: { ...sample("app_started").properties, previous_version: "160.0.8195.44" } }, "unknown_property"],
    ["$ip property", withProps({ $ip: "203.0.113.9" }), "unknown_property"],
    ["$current_url property", withProps({ $current_url: "https://example.com/" }), "unknown_property"],
    ["$process_person_profile override", withProps({ $process_person_profile: true }), "unknown_property"],
    ["email property", withProps({ email: "a@b.c" }), "unknown_property"],
    ["page title property", withProps({ title: "Inbox" }), "unknown_property"],
    ["prompt property", withProps({ prompt: "book a flight" }), "unknown_property"],
    ["message property", withProps({ message: FREE_TEXT }), "unknown_property"],
    ["case-different property", withProps({ OS: "linux" }), "unknown_property"],
    ["missing app_version", without("app_version"), "missing_property"],
    ["missing os", without("os"), "missing_property"],
    ["missing error_code", without("error_code"), "missing_property"],
    ["error_code as free text", withProps({ error_code: FREE_TEXT }), "bad_value"],
    ["error_code in lower case", withProps({ error_code: "unknown" }), "bad_value"],
    ["error_code with a trailing space", withProps({ error_code: "UNKNOWN " }), "bad_value"],
    ["error_code empty", withProps({ error_code: "" }), "bad_value"],
    ["error_code as a number", withProps({ error_code: 500 }), "wrong_type"],
    ["error_code as null", withProps({ error_code: null }), "wrong_type"],
    ["error_code as an array", withProps({ error_code: ["UNKNOWN"] }), "wrong_type"],
    ["error_code as an object", withProps({ error_code: { code: "UNKNOWN" } }), "wrong_type"],
    ["error_code as a boolean", withProps({ error_code: true }), "wrong_type"],
    ["os not on the list", withProps({ os: "templeos" }), "bad_value"],
    ["os as free text", withProps({ os: "Linux 6.8.0-136-generic #1 SMP" }), "bad_value"],
    ["os as a number", withProps({ os: 1 }), "wrong_type"],
    ["app_version as a number", withProps({ app_version: 160 }), "wrong_type"],
    ["app_version as null", withProps({ app_version: null }), "wrong_type"],
    ["app_version over the length limit", withProps({ app_version: "1." + "0".repeat(60) }), "too_long"],
    ["app_version as text", withProps({ app_version: "alice's laptop" }), "bad_value"],
    ["app_version with a path", withProps({ app_version: "1.0/../../etc" }), "bad_value"],
    ["app_version with a url", withProps({ app_version: "https://example.com" }), "bad_value"],
    ["app_version with a newline", withProps({ app_version: "1.0\n2.0" }), "bad_value"],
    ["app_version without a dot", withProps({ app_version: "160" }), "bad_value"],
    ["app_version empty", withProps({ app_version: "" }), "bad_value"],
    ["app_version with a long suffix", withProps({ app_version: "1.2-" + "a".repeat(17) }), "too_long"],
    // Free text and identifiers that an earlier, looser pattern let through word for word.
    ["app_version with a name in a suffix", withProps({ app_version: "1.0-johnsmithgmail" }), "bad_value"],
    ["app_version with a host in a build suffix", withProps({ app_version: "1.0+my.bank.com" }), "bad_value"],
    ["app_version holding a 36 digit identifier", withProps({ app_version: "123456789012.345678901234.567890123456" }), "too_long"],
    ["app_version with a short suffix on four parts", withProps({ app_version: "160.0.8195.45-rc1" }), "bad_value"],
    ["app_version with a build suffix on four parts", withProps({ app_version: "160.0.8195.45+x" }), "bad_value"],
    ["app_version with two parts", withProps({ app_version: "160.0" }), "bad_value"],
    ["app_version with three parts", withProps({ app_version: "160.0.8195" }), "bad_value"],
    ["app_version with five parts", withProps({ app_version: "160.0.8195.45.1" }), "bad_value"],
    ["app_version with a part of a uuid", withProps({ app_version: "3f9c1d2e.5a6b.4c7d.8e9f" }), "too_long"],
    ["app_version with digits that could hold an id", withProps({ app_version: "1234567.0.8195.45" }), "bad_value"],
    ["app_version with a leading zero", withProps({ app_version: "0160.0.8195.45" }), "bad_value"],
    ["app_version with unicode digits", withProps({ app_version: "１６０.0.8195.45" }), "bad_value"],
    ["app_version with a trailing space", withProps({ app_version: "160.0.8195.45 " }), "bad_value"],
    ["app_version with a trailing newline", withProps({ app_version: "160.0.8195.45\n" }), "bad_value"],
    ["previous_version with a suffix", { ...sample("app_updated"), properties: { ...sample("app_updated").properties, previous_version: "1.0-johnsmithgmail" } }, "bad_value"],
    ["previous_version with a host", { ...sample("app_updated"), properties: { ...sample("app_updated").properties, previous_version: "1.0+my.bank.com" } }, "bad_value"],
    ["previous_version holding a 36 digit identifier", { ...sample("app_updated"), properties: { ...sample("app_updated").properties, previous_version: "123456789012.345678901234.567890123456" } }, "too_long"],
    ["previous_version as text", { ...sample("app_updated"), properties: { ...sample("app_updated").properties, previous_version: "an older build" } }, "bad_value"],
    ["previous_version as a number", { ...sample("app_updated"), properties: { ...sample("app_updated").properties, previous_version: 1 } }, "wrong_type"]
  ];

  for (const [label, event, reason] of bad) {
    test("validator refuses " + label, () => {
      expect(validateAnalyticsEvent(event)).toEqual({ ok: false, reason });
    });
  }

  for (const [label, event] of bad) {
    test("route refuses " + label + " and sends nothing on", async () => {
      const result = await run(ingest(), post(batch([sample("app_started"), event])));
      expect(result.status).toBe(400);
      expect(result.body.errorCode).toBe("INVALID_EVENT");
      expect(result.body.message).toContain("events[1]");
      // The refusal names a position and a fixed reason, never what was sent.
      expect(JSON.stringify(result.body)).not.toContain("secret.example");
      expect(JSON.stringify(result.body)).not.toContain("alice");
      expect(posthog.requests).toHaveLength(0);
    });
  }

  test("one bad event rejects the whole batch (no part of it is forwarded)", async () => {
    const result = await run(ingest(), post(batch([sample("app_started"), sample("space_created"), { event: "nope", properties: {} }])));
    expect(result.status).toBe(400);
    expect(posthog.requests).toHaveLength(0);
  });

  test("prototype pollution keys in properties are refused", async () => {
    const raw = '{"id":"' + ID + '","events":[{"event":"app_started","properties":{"app_version":"160.0.8195.45","os":"mac","__proto__":{"x":"y"}}}]}';
    const result = await run(ingest(), post(raw, { raw: true }));
    expect(result.status).toBe(400);
    expect(posthog.requests).toHaveLength(0);
  });

  const badBodies: Array<[string, unknown, { raw?: boolean; headers?: Record<string, string> }, number]> = [
    ["not JSON", "{nope", { raw: true }, 400],
    ["a JSON array", [], {}, 400],
    ["a JSON string", "hello", {}, 400],
    ["null", null, {}, 400],
    ["empty events", batch([]), {}, 400],
    ["events not a list", { id: ID, events: sample("app_started") }, {}, 400],
    ["missing events", { id: ID }, {}, 400],
    ["missing id", { events: [sample("app_started")] }, {}, 400],
    ["id not a uuid", batch([sample("app_started")], { id: "alice@example.com" }), {}, 400],
    ["id that is the empty string", batch([sample("app_started")], { id: "" }), {}, 400],
    ["id as a number", batch([sample("app_started")], { id: 12345 }), {}, 400],
    ["id as a version 1 uuid", batch([sample("app_started")], { id: "3f9c1d2e-5a6b-1c7d-8e9f-0a1b2c3d4e5f" }), {}, 400],
    ["id in upper case", batch([sample("app_started")], { id: ID.toUpperCase() }), {}, 400],
    ["id with trailing text", batch([sample("app_started")], { id: ID + " x" }), {}, 400],
    ["extra top-level field", batch([sample("app_started")], { email: "a@b.c" }), {}, 400],
    ["top-level distinct_id", batch([sample("app_started")], { distinct_id: "x" }), {}, 400],
    ["top-level api_key", batch([sample("app_started")], { api_key: "phc_other" }), {}, 400],
    ["too many events", batch(Array.from({ length: ANALYTICS_LIMITS.maxEventsPerBatch + 1 }, () => sample("app_started"))), {}, 413],
    ["a wrong content type", "{}", { raw: true, headers: { "content-type": "text/plain" } }, 415],
    ["form content type", "a=b", { raw: true, headers: { "content-type": "application/x-www-form-urlencoded" } }, 415],
    ["application/jsonx is not application/json", "{}", { raw: true, headers: { "content-type": "application/jsonx" } }, 415],
    ["a type that only starts with application/json", "{}", { raw: true, headers: { "content-type": "application/json-seq" } }, 415],
    ["invalid utf-8", "{}", { raw: true }, 400]
  ];
  for (const [label, body, init, status] of badBodies) {
    test("route answers " + status + " for " + label, async () => {
      const request = label === "invalid utf-8"
        ? new Request(ORIGIN + ANALYTICS_PATH, { method: "POST", headers: { "content-type": "application/json" }, body: new Uint8Array([0x7b, 0xff, 0xfe, 0x7d]) })
        : post(body, init);
      const result = await run(ingest(), request);
      expect(result.status).toBe(status);
      expect(posthog.requests).toHaveLength(0);
    });
  }

  test("a body over the size limit is refused by its declared length", async () => {
    const request = new Request(ORIGIN + ANALYTICS_PATH, {
      method: "POST", headers: { "content-type": "application/json", "content-length": String(ANALYTICS_LIMITS.maxBodyBytes + 1) }, body: "{}"
    });
    expect((await run(ingest(), request)).status).toBe(413);
    expect(posthog.requests).toHaveLength(0);
  });

  test("a streamed body over the size limit is refused without being read to the end", async () => {
    let pulled = 0;
    const chunk = new TextEncoder().encode("x".repeat(1024));
    const stream = new ReadableStream<Uint8Array>({
      pull(controller) {
        pulled += 1;
        if (pulled > 200) controller.close(); else controller.enqueue(chunk);
      }
    });
    const request = new Request(ORIGIN + ANALYTICS_PATH, {
      method: "POST", headers: { "content-type": "application/json" }, body: stream, duplex: "half"
    } as RequestInit);
    expect((await run(ingest(), request)).status).toBe(413);
    expect(pulled).toBeLessThan(40);
    expect(posthog.requests).toHaveLength(0);
  });

  test("a long free-text value inside an allowed property is refused, not truncated", async () => {
    const result = await run(ingest(), post(batch([{ event: "app_started", properties: { app_version: "160.0.8195.45" + ".1".repeat(500), os: "mac" } }])));
    expect(result.status).toBe(400);
    expect(posthog.requests).toHaveLength(0);
  });

  test("only POST is accepted", async () => {
    for (const method of ["GET", "PUT", "DELETE", "OPTIONS", "PATCH"]) {
      const result = await run(ingest(), new Request(ORIGIN + ANALYTICS_PATH, { method }));
      expect(result.status).toBe(405);
    }
    expect(posthog.requests).toHaveLength(0);
  });
});

describe("the sender's address and credentials never reach PostHog", () => {
  test("forwarded headers, cookies and bearer tokens are not passed on", async () => {
    const headers = {
      "x-forwarded-for": CLIENT_IPS[0]! + ", " + CLIENT_IPS[1]!,
      "x-real-ip": CLIENT_IPS[0]!,
      forwarded: "for=" + CLIENT_IPS[1]! + ";proto=https",
      "cf-connecting-ip": CLIENT_IPS[2]!,
      "true-client-ip": CLIENT_IPS[0]!,
      "x-vercel-forwarded-for": CLIENT_IPS[0]!,
      cookie: "session=cookie-secret-value",
      authorization: "Bearer bearer-secret-value-0123456789",
      "user-agent": "Mozilla/5.0 (X11; Linux x86_64) very-identifying-agent",
      referer: "https://private.example/inbox",
      origin: "https://private.example"
    };
    const result = await run(ingest(), post(batch([sample("app_started"), sample("tab_moved_to_cloud")]), { headers }));
    expect(result.status).toBe(202);
    expect(posthog.requests).toHaveLength(1);
    const everything = posthog.everything;
    for (const secret of [...CLIENT_IPS, "cookie-secret-value", "bearer-secret-value", "very-identifying-agent", "private.example"]) {
      expect(everything).not.toContain(secret);
    }
    const sent = posthog.requests[0]!;
    for (const name of ["x-forwarded-for", "x-real-ip", "forwarded", "cf-connecting-ip", "true-client-ip", "cookie", "authorization", "referer", "origin"]) {
      expect(sent.headers[name]).toBeUndefined();
    }
    expect(sent.headers["user-agent"]).toBe("cloudchromium-launcher");
    const forwarded = JSON.parse(sent.body);
    for (const entry of forwarded.batch) {
      expect(entry.properties.$ip).toBeNull();
      expect(entry.properties.$geoip_disable).toBe(true);
      expect(entry.properties.$process_person_profile).toBe(false);
    }
    expect(new URL(sent.url).searchParams.get("ip")).toBe("0");
  });

  test("nothing the server prints holds an id, an address or the project key", async () => {
    posthog.status = 500;
    const service = ingest();
    await run(service, post(batch([sample("app_started")]), { headers: { "x-forwarded-for": CLIENT_IPS[0]! } }));
    await run(service, post(batch([{ event: "bad" }]), { headers: { "x-forwarded-for": CLIENT_IPS[1]! } }));
    const text = printed();
    for (const secret of [...CLIENT_IPS, ID, PROJECT_KEY]) {
      expect(text).not.toContain(secret);
    }
  });
});

describe("collecting nothing without PostHog settings", () => {
  test("valid events are accepted and dropped, and the answer says so", async () => {
    const service = createAnalyticsIngest();
    expect(service.forwarding).toBe(false);
    const result = await run(service, post(batch([sample("app_started"), sample("takeover_used")])));
    expect(result).toMatchObject({ status: 202, body: { status: "dropped", reason: "not_configured", events: 2 } });
    expect(posthog.requests).toHaveLength(0);
  });

  test("invalid events are still refused", async () => {
    const result = await run(createAnalyticsIngest(), post(batch([{ event: "x", properties: {} }])));
    expect(result.status).toBe(400);
  });

  test("posthogFromEnvironment needs both settings", () => {
    expect(posthogFromEnvironment({})).toBeUndefined();
    expect(posthogFromEnvironment({ POSTHOG_PROJECT_KEY: PROJECT_KEY })).toBeUndefined();
    expect(posthogFromEnvironment({ POSTHOG_HOST: "https://eu.i.posthog.com" })).toBeUndefined();
    expect(posthogFromEnvironment({ POSTHOG_PROJECT_KEY: "", POSTHOG_HOST: "https://eu.i.posthog.com" })).toBeUndefined();
    expect(posthogFromEnvironment({ POSTHOG_PROJECT_KEY: PROJECT_KEY, POSTHOG_HOST: "" })).toBeUndefined();
    expect(posthogFromEnvironment({ POSTHOG_PROJECT_KEY: PROJECT_KEY, POSTHOG_HOST: " https://eu.i.posthog.com/ " }))
      .toEqual({ host: "https://eu.i.posthog.com", projectKey: PROJECT_KEY });
    expect(errors).not.toHaveBeenCalled();
  });

  test("an unusable host is ignored, said once without printing it, and the route drops", () => {
    for (const host of ["not a url", "ftp://eu.i.posthog.com", "http://eu.i.posthog.com", "https://user:pass@eu.i.posthog.com"]) {
      expect(posthogFromEnvironment({ POSTHOG_PROJECT_KEY: PROJECT_KEY, POSTHOG_HOST: host })).toBeUndefined();
    }
    const text = printed();
    expect(text).not.toContain(PROJECT_KEY);
    expect(text).not.toContain("pass");
    expect(errors).toHaveBeenCalledTimes(4);
  });

  test("parsePostHogHost keeps only the origin and allows plain http for local hosts only", () => {
    expect(parsePostHogHost("https://us.i.posthog.com/some/path?x=1")).toBe("https://us.i.posthog.com");
    expect(parsePostHogHost("http://127.0.0.1:8123")).toBe("http://127.0.0.1:8123");
    expect(parsePostHogHost("http://localhost:8123")).toBe("http://localhost:8123");
    expect(parsePostHogHost("http://posthog.example")).toBeUndefined();
  });
});

describe("sandboxes and automation runs are dropped on the server", () => {
  for (const marker of ["sandbox", "automation"] as const) {
    test("the " + marker + " header drops a valid batch before it is read", async () => {
      const result = await run(ingest(), post("{ not even json", { raw: true, headers: { [ANALYTICS_CONTEXT_HEADER]: marker, "content-type": "text/plain" } }));
      expect(result).toMatchObject({ status: 202, body: { status: "dropped", reason: marker } });
      expect(posthog.requests).toHaveLength(0);
    });
    test("the " + marker + " field drops a valid batch", async () => {
      const result = await run(ingest(), post(batch([sample("app_started")], { context: marker })));
      expect(result).toMatchObject({ status: 202, body: { status: "dropped", reason: marker } });
      expect(posthog.requests).toHaveLength(0);
    });
  }

  test("an unknown marker value is dropped too (anything but user is not a person)", async () => {
    for (const request of [
      post(batch([sample("app_started")]), { headers: { [ANALYTICS_CONTEXT_HEADER]: "ci" } }),
      post(batch([sample("app_started")]), { headers: { [ANALYTICS_CONTEXT_HEADER]: "" } }),
      post(batch([sample("app_started")], { context: "test" })),
      post(batch([sample("app_started")], { context: 1 })),
      post(batch([sample("app_started")], { context: null }))
    ]) {
      expect(await run(ingest(), request)).toMatchObject({ status: 202, body: { status: "dropped", reason: "context" } });
    }
    expect(posthog.requests).toHaveLength(0);
  });

  test("the user marker, in the header or the field, is forwarded", async () => {
    await run(ingest(), post(batch([sample("app_started")]), { headers: { [ANALYTICS_CONTEXT_HEADER]: "user" } }));
    await run(ingest(), post(batch([sample("app_started")], { context: "user" })));
    expect(posthog.requests).toHaveLength(2);
  });

  test("a sandbox batch is dropped even when its events are invalid", async () => {
    const result = await run(ingest(), post(batch([{ event: "garbage" }], { context: "sandbox" })));
    expect(result.body.status).toBe("dropped");
  });
});

describe("rate limits", () => {
  test("one id is limited per minute and gets retry-after; the next window starts fresh", async () => {
    const clock = { now: Date.parse("2026-12-19T10:00:00Z") };
    const service = ingest({ now: () => clock.now, limits: { perIdRequestsPerMinute: 3 } });
    for (let i = 0; i < 3; i += 1) {
      expect((await run(service, post(batch([sample("app_started")])))).status).toBe(202);
    }
    clock.now += 20_000;
    const refused = await run(service, post(batch([sample("app_started")])));
    expect(refused.status).toBe(429);
    expect(refused.body.errorCode).toBe("RATE_LIMITED");
    expect(refused.headers!["retry-after"]).toBe("40");
    // A different id is not held back by it.
    const other = await run(service, post({ ...batch([sample("app_started")]), id: "11111111-2222-4333-8444-555555555555" }));
    expect(other.status).toBe(202);
    expect(posthog.requests).toHaveLength(4);
    clock.now += 41_000;
    expect((await run(service, post(batch([sample("app_started")])))).status).toBe(202);
  });

  test("the whole server is limited too, so rotating ids does not get around it", async () => {
    const service = ingest({ limits: { globalRequestsPerMinute: 5 } });
    const statuses: number[] = [];
    for (let i = 0; i < 8; i += 1) {
      const id = "aaaaaaaa-bbbb-4ccc-8ddd-" + String(i).padStart(12, "0");
      statuses.push((await run(service, post({ ...batch([sample("app_started")]), id }))).status);
    }
    expect(statuses).toEqual([202, 202, 202, 202, 202, 429, 429, 429]);
  });

  test("invalid and marked requests count against the global limit", async () => {
    const service = ingest({ limits: { globalRequestsPerMinute: 2 } });
    await run(service, post("nope", { raw: true }));
    await run(service, post(batch([sample("app_started")]), { headers: { [ANALYTICS_CONTEXT_HEADER]: "sandbox" } }));
    expect((await run(service, post(batch([sample("app_started")])))).status).toBe(429);
  });

  test("the default limits are small", () => {
    expect(ANALYTICS_LIMITS.maxEventsPerBatch).toBeLessThanOrEqual(10);
    expect(ANALYTICS_LIMITS.maxBodyBytes).toBeLessThanOrEqual(8192);
    expect(ANALYTICS_LIMITS.perIdRequestsPerMinute).toBeLessThanOrEqual(30);
  });
});

describe("when PostHog does not take the batch", () => {
  test("a refusal from PostHog is a 502 that holds neither the key nor the events, and nothing is queued", async () => {
    posthog.status = 503;
    const result = await run(ingest(), post(batch([sample("app_started")])));
    expect(result.status).toBe(502);
    expect(result.body.errorCode).toBe("ANALYTICS_UPSTREAM_FAILED");
    expect(JSON.stringify(result.body)).not.toContain(PROJECT_KEY);
    expect(posthog.requests).toHaveLength(1);
    posthog.status = 200;
    expect((await run(ingest(), post({ ...batch([sample("app_started")]), id: "11111111-2222-4333-8444-555555555555" }))).status).toBe(202);
    // The failed batch is not retried by the server.
    expect(posthog.requests).toHaveLength(2);
  });

  test("an unreachable PostHog is a 502", async () => {
    const service = createAnalyticsIngest({ posthog: { host: "http://127.0.0.1:1", projectKey: PROJECT_KEY } });
    const result = await run(service, post(batch([sample("app_started")])));
    expect(result.status).toBe(502);
  });

  test("a slow PostHog is given up on", async () => {
    const slow = (async (_url: unknown, init?: RequestInit) => new Promise<Response>((_resolve, reject) => {
      init?.signal?.addEventListener("abort", () => reject(new Error("aborted")));
    })) as unknown as typeof fetch;
    const service = ingest({ fetch: slow, forwardTimeoutMs: 50 });
    const started = Date.now();
    expect((await run(service, post(batch([sample("app_started")])))).status).toBe(502);
    expect(Date.now() - started).toBeLessThan(2000);
  });

  test("a redirect from PostHog is not followed (the key would travel with it)", async () => {
    let calls = 0;
    const redirecting = (async (_url: unknown, init?: RequestInit) => {
      calls += 1;
      expect(init?.redirect).toBe("error");
      throw new TypeError("redirect");
    }) as unknown as typeof fetch;
    expect((await run(ingest({ fetch: redirecting }), post(batch([sample("app_started")])))).status).toBe(502);
    expect(calls).toBe(1);
  });
});

describe("the launcher route", () => {
  const unusedBoat = {} as BoatApi;
  function handler(analytics = ingest()) {
    const auth = createProductBetterAuth({
      publicOrigin: ORIGIN, secret: "auth-secret-that-is-at-least-32-characters", signUpAllowlist: ["*"],
      database: memoryAdapter({ user: [], session: [], account: [], verification: [] })
    });
    const provider = new BetterAuthLoginProvider({ publicOrigin: ORIGIN, sessions: new MemoryProductSessionStore() });
    const launcher = new Launcher({
      registry: new MemorySandboxRegistry(), boat: unusedBoat, launcherSecret: "launcher-secret-that-is-at-least-32-chars",
      launcherOrigin: ORIGIN, goldenSnapshot: "golden"
    });
    return createLauncherHandler({
      provider, launcher, installs: new MemoryInstallRegistry(), cronSecret: "cron-secret-0123456789", analytics,
      authRoutes: createProductAuthRoutes({ auth, provider, publicOrigin: ORIGIN, signUpOpen: true })
    });
  }

  test("the canonical path ends in a slash, and the launcher also takes it without", async () => {
    expect(ANALYTICS_PATH).toBe("/api/analytics/events/");
    const handle = handler();
    for (const path of ["/api/analytics/events/", "/api/analytics/events"]) {
      const response = (await handle(post(batch([sample("app_started")]), { path })))!;
      expect(response.status).toBe(202);
      expect(response.headers.get("cache-control")).toBe("no-store");
      expect(response.headers.get("set-cookie")).toBeNull();
    }
    expect(posthog.requests).toHaveLength(2);
  });

  test("it needs no account or bearer, and refusals use the launcher's error shape", async () => {
    const handle = handler();
    const refused = (await handle(post(batch([{ event: "nope", properties: {} }]))))!;
    expect(refused.status).toBe(400);
    expect(await refused.json()).toEqual({ errorCode: "INVALID_EVENT", message: "events[0] was refused: unknown_event" });
    const limited = (await handler(ingest({ limits: { globalRequestsPerMinute: 1 } }))(post(batch([sample("app_started")]))))!;
    expect(limited.status).toBe(202);
    const handle2 = handler(ingest({ limits: { globalRequestsPerMinute: 1 } }));
    await handle2(post(batch([sample("app_started")])));
    const tooMany = (await handle2(post(batch([sample("app_started")]))))!;
    expect(tooMany.status).toBe(429);
    expect(tooMany.headers.get("retry-after")).not.toBeNull();
  });

  test("a launcher built without analytics still answers and drops", async () => {
    const auth = createProductBetterAuth({
      publicOrigin: ORIGIN, secret: "auth-secret-that-is-at-least-32-characters", signUpAllowlist: ["*"],
      database: memoryAdapter({ user: [], session: [], account: [], verification: [] })
    });
    const provider = new BetterAuthLoginProvider({ publicOrigin: ORIGIN, sessions: new MemoryProductSessionStore() });
    const launcher = new Launcher({
      registry: new MemorySandboxRegistry(), boat: unusedBoat, launcherSecret: "launcher-secret-that-is-at-least-32-chars",
      launcherOrigin: ORIGIN, goldenSnapshot: "golden"
    });
    const handle = createLauncherHandler({
      provider, launcher, installs: new MemoryInstallRegistry(), cronSecret: "cron-secret-0123456789",
      authRoutes: createProductAuthRoutes({ auth, provider, publicOrigin: ORIGIN, signUpOpen: true })
    });
    const response = (await handle(post(batch([sample("app_started")]))))!;
    expect(await response.json()).toMatchObject({ status: "dropped", reason: "not_configured" });
  });

  test("launcherFromEnvironment without PostHog settings requires nothing new", () => {
    expect(() => launcherFromEnvironment({})).toThrow("launcher_environment_missing");
  });
});

describe("the list itself", () => {
  test("every event's properties exist, none is duplicated, and every property is used", () => {
    const used = new Set<string>();
    for (const [name, spec] of Object.entries(ANALYTICS_EVENTS)) {
      expect(new Set(spec.properties).size).toBe(spec.properties.length);
      for (const property of spec.properties) {
        expect(ANALYTICS_PROPERTIES).toHaveProperty(property);
        used.add(property);
      }
      expect(name).toMatch(/^[a-z]+(_[a-z]+)+$/);
    }
    expect([...used].sort()).toEqual(Object.keys(ANALYTICS_PROPERTIES).sort());
  });

  test("no property name can carry what must never be collected", () => {
    const forbidden = /email|account|system_?id|device|url|address|title|search|query|space_?name|tab_?name|prompt|task_?name|content|screenshot|message|text|ip/i;
    for (const name of [...Object.keys(ANALYTICS_PROPERTIES), ...Object.keys(ANALYTICS_EVENTS)]) {
      expect(name).not.toMatch(forbidden);
    }
  });

  test("the random id pattern accepts uuid v4 and nothing else", () => {
    expect(ANALYTICS_ID_PATTERN.test(ID)).toBe(true);
    expect(ANALYTICS_ID_PATTERN.test(crypto.randomUUID())).toBe(true);
  });

  test("the manifest is plain JSON that matches the list", () => {
    const manifest = JSON.parse(JSON.stringify(analyticsManifest()));
    expect(Object.keys(manifest.events)).toEqual(Object.keys(ANALYTICS_EVENTS));
    expect(manifest.path).toBe(ANALYTICS_PATH);
    expect(manifest.contextHeader).toBe(ANALYTICS_CONTEXT_HEADER);
    expect(manifest.properties.os.values).toEqual([...ANALYTICS_PROPERTIES.os.values]);
  });
});
