import {
  ANALYTICS_CONTEXT_HEADER, ANALYTICS_ID_PATTERN, ANALYTICS_LIMITS, validateAnalyticsEvent,
  type AnalyticsEvent, type AnalyticsLimits, type AnalyticsRejection
} from "./analytics-allowlist";
import { LauncherError } from "./launcher";

/**
 * Usage statistics ingest: `POST /api/analytics/events/`.
 *
 * The browser sends events here and nowhere else. This route keeps only what
 * the allowlist names (`analytics-allowlist.ts`), rejects everything else, and
 * forwards what is left to PostHog without the sender's address and without a
 * person profile. It never reads cookies or credentials and never logs the
 * request, its headers or its addresses.
 *
 * Request: `{ "id": "<random uuid v4>", "context"?: "user"|"sandbox"|"automation", "events": [{ "event", "properties" }] }`
 * with at most `ANALYTICS_LIMITS.maxEventsPerBatch` events and
 * `ANALYTICS_LIMITS.maxBodyBytes` bytes. Cloud sandboxes and automation runs
 * mark themselves with the `x-cloudchromium-analytics-context` header or the
 * `context` field; such requests are dropped before anything is read.
 *
 * Answers: 202 `{status:"accepted"}`, 202 `{status:"dropped", reason}` (marked
 * traffic, or no PostHog configured), 400 `INVALID_EVENT` / `INVALID_ARGUMENT`,
 * 413, 415, 429 with `retry-after`, 502 when PostHog did not take the batch.
 */

export interface PostHogTarget {
  /** Origin of the PostHog ingest host, for example `https://us.i.posthog.com`. */
  host: string;
  projectKey: string;
}

export interface AnalyticsIngestOptions {
  /** Where to forward. Without it the route validates, then accepts and drops. */
  posthog?: PostHogTarget;
  fetch?: typeof fetch;
  now?: () => number;
  forwardTimeoutMs?: number;
  /** Lower limits for tests. */
  limits?: Partial<AnalyticsLimits>;
}

export interface AnalyticsIngest {
  handle(request: Request): Promise<Response>;
  /** True when accepted events are forwarded to PostHog. */
  readonly forwarding: boolean;
}

const WINDOW_MS = 60_000;
const DEFAULT_FORWARD_TIMEOUT_MS = 3000;
const TOP_LEVEL_KEYS = new Set(["id", "context", "events"]);

/** A fixed window per key, counted in this server instance. */
export class FixedWindowLimiter {
  private readonly windows = new Map<string, { startedMs: number; count: number }>();
  constructor(private readonly limit: number, private readonly now: () => number) {}

  /** Count one request; returns seconds to wait when over the limit, otherwise undefined. */
  hit(key: string): number | undefined {
    const now = this.now();
    if (this.windows.size > 10_000) {
      for (const [name, window] of this.windows) if (now - window.startedMs >= WINDOW_MS) this.windows.delete(name);
      if (this.windows.size > 10_000) this.windows.clear();
    }
    let window = this.windows.get(key);
    if (window === undefined || now - window.startedMs >= WINDOW_MS) {
      window = { startedMs: now, count: 0 };
      this.windows.set(key, window);
    }
    window.count += 1;
    return window.count > this.limit ? Math.max(1, Math.ceil((window.startedMs + WINDOW_MS - now) / 1000)) : undefined;
  }
}

/** The PostHog origin from `POSTHOG_HOST`, or undefined when it is not a usable origin. */
export function parsePostHogHost(value: string): string | undefined {
  let url: URL;
  try {
    url = new URL(value.trim());
  } catch {
    return undefined;
  }
  const local = url.hostname === "localhost" || url.hostname === "127.0.0.1" || url.hostname === "[::1]";
  if (url.protocol !== "https:" && !(url.protocol === "http:" && local)) {
    return undefined;
  }
  if (url.username !== "" || url.password !== "") {
    return undefined;
  }
  return url.origin;
}

/**
 * Read `POSTHOG_PROJECT_KEY` and `POSTHOG_HOST`. Returns undefined unless both
 * are set and usable; the ingest route then accepts and drops events. Never
 * prints the values.
 */
export function posthogFromEnvironment(environment: Record<string, string | undefined>): PostHogTarget | undefined {
  const key = environment.POSTHOG_PROJECT_KEY?.trim();
  const host = environment.POSTHOG_HOST?.trim();
  if (key === undefined || key === "" || host === undefined || host === "") {
    return undefined;
  }
  const origin = parsePostHogHost(host);
  if (origin === undefined || /[\s"\\]/.test(key)) {
    console.error(JSON.stringify({ service: "cloudchromium-launcher", analytics: "posthog_settings_unusable" }));
    return undefined;
  }
  return { host: origin, projectKey: key };
}

export function createAnalyticsIngest(options: AnalyticsIngestOptions = {}): AnalyticsIngest {
  const limits = { ...ANALYTICS_LIMITS, ...options.limits };
  const now = options.now ?? Date.now;
  const doFetch = options.fetch ?? fetch;
  const forwardTimeoutMs = options.forwardTimeoutMs ?? DEFAULT_FORWARD_TIMEOUT_MS;
  const perId = new FixedWindowLimiter(limits.perIdRequestsPerMinute, now);
  const global = new FixedWindowLimiter(limits.globalRequestsPerMinute, now);
  const target = options.posthog;

  async function forward(id: string, events: readonly AnalyticsEvent[]): Promise<void> {
    if (target === undefined) return;
    const timestamp = new Date(now()).toISOString();
    const body = JSON.stringify({
      api_key: target.projectKey,
      batch: events.map((entry) => ({
        event: entry.event,
        distinct_id: id,
        timestamp,
        properties: {
          ...entry.properties,
          // Anonymous events: no person profile, no address, no location.
          $process_person_profile: false,
          $ip: null,
          $geoip_disable: true,
          $lib: "cloudchromium-launcher"
        }
      }))
    });
    let response: Response;
    try {
      // No client headers are copied: only these. `ip=0` asks PostHog not to record an address.
      response = await doFetch(target.host + "/batch/?ip=0", {
        method: "POST",
        headers: { "content-type": "application/json", "user-agent": "cloudchromium-launcher" },
        body,
        redirect: "error",
        signal: AbortSignal.timeout(forwardTimeoutMs)
      });
    } catch {
      console.error(JSON.stringify({ service: "cloudchromium-launcher", analytics: "forward_failed", status: null }));
      throw new LauncherError(502, "ANALYTICS_UPSTREAM_FAILED", "The statistics were not stored; nothing was kept");
    }
    await response.body?.cancel();
    if (!response.ok) {
      console.error(JSON.stringify({ service: "cloudchromium-launcher", analytics: "forward_failed", status: response.status }));
      throw new LauncherError(502, "ANALYTICS_UPSTREAM_FAILED", "The statistics were not stored; nothing was kept");
    }
  }

  async function handle(request: Request): Promise<Response> {
    if (request.method !== "POST") {
      throw new LauncherError(405, "METHOD_NOT_ALLOWED", "Use POST");
    }
    const overall = global.hit("all");
    if (overall !== undefined) {
      throw new LauncherError(429, "RATE_LIMITED", "Too many requests; retry in " + overall + " seconds", { "retry-after": String(overall) });
    }
    // Marked traffic is dropped before its body is read.
    const header = request.headers.get(ANALYTICS_CONTEXT_HEADER);
    if (header !== null && header !== "user") {
      return dropped(header === "sandbox" || header === "automation" ? header : "context");
    }
    // Exactly application/json, optionally with parameters such as charset (not application/jsonx).
    const type = (request.headers.get("content-type") ?? "").split(";")[0]!.trim().toLowerCase();
    if (type !== "application/json") {
      throw new LauncherError(415, "INVALID_ARGUMENT", "Send application/json");
    }
    const text = await readCapped(request, limits.maxBodyBytes);
    let value: unknown;
    try {
      value = JSON.parse(text);
    } catch {
      throw new LauncherError(400, "INVALID_ARGUMENT", "Body is not JSON");
    }
    if (typeof value !== "object" || value === null || Array.isArray(value)) {
      throw new LauncherError(400, "INVALID_ARGUMENT", "Body must be an object");
    }
    const body = value as Record<string, unknown>;
    if (Object.keys(body).some((key) => !TOP_LEVEL_KEYS.has(key))) {
      throw new LauncherError(400, "INVALID_ARGUMENT", "Body has a field that is not allowed");
    }
    if (body.context !== undefined && body.context !== "user") {
      return dropped(body.context === "sandbox" || body.context === "automation" ? body.context : "context");
    }
    const id = body.id;
    if (typeof id !== "string" || !ANALYTICS_ID_PATTERN.test(id)) {
      throw new LauncherError(400, "INVALID_ARGUMENT", "id must be a random version 4 UUID");
    }
    const wait = perId.hit(id);
    if (wait !== undefined) {
      throw new LauncherError(429, "RATE_LIMITED", "Too many requests; retry in " + wait + " seconds", { "retry-after": String(wait) });
    }
    const list = body.events;
    if (!Array.isArray(list) || list.length === 0) {
      throw new LauncherError(400, "INVALID_ARGUMENT", "events must be a non-empty list");
    }
    if (list.length > limits.maxEventsPerBatch) {
      throw new LauncherError(413, "INVALID_ARGUMENT", "At most " + limits.maxEventsPerBatch + " events per request");
    }
    const events: AnalyticsEvent[] = [];
    for (let index = 0; index < list.length; index += 1) {
      const checked = validateAnalyticsEvent(list[index]);
      if (!checked.ok) {
        throw invalid(index, checked.reason);
      }
      events.push(checked.event);
    }
    if (target === undefined) {
      return json({ status: "dropped", reason: "not_configured", events: events.length }, 202);
    }
    await forward(id, events);
    return json({ status: "accepted", events: events.length }, 202);
  }

  return { handle, forwarding: target !== undefined };
}

/** The message names the event's position and a fixed reason; it never repeats what was sent. */
function invalid(index: number, reason: AnalyticsRejection): LauncherError {
  return new LauncherError(400, "INVALID_EVENT", "events[" + index + "] was refused: " + reason);
}

function dropped(reason: "sandbox" | "automation" | "context"): Response {
  return json({ status: "dropped", reason }, 202);
}

function json(value: unknown, status: number): Response {
  return new Response(JSON.stringify(value), {
    status,
    headers: { "content-type": "application/json", "cache-control": "no-store" }
  });
}

/** The body as text, stopping as soon as it passes the cap (a declared length is checked first). */
async function readCapped(request: Request, maxBytes: number): Promise<string> {
  const declared = Number(request.headers.get("content-length") ?? "0");
  if (declared > maxBytes) {
    throw new LauncherError(413, "INVALID_ARGUMENT", "Body too large");
  }
  if (request.body === null) {
    return "";
  }
  const reader = request.body.getReader();
  const chunks: Uint8Array[] = [];
  let total = 0;
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    total += value.byteLength;
    if (total > maxBytes) {
      await reader.cancel();
      throw new LauncherError(413, "INVALID_ARGUMENT", "Body too large");
    }
    chunks.push(value);
  }
  const bytes = new Uint8Array(total);
  let offset = 0;
  for (const chunk of chunks) {
    bytes.set(chunk, offset);
    offset += chunk.byteLength;
  }
  try {
    return new TextDecoder("utf-8", { fatal: true }).decode(bytes);
  } catch {
    throw new LauncherError(400, "INVALID_ARGUMENT", "Body is not JSON");
  }
}
