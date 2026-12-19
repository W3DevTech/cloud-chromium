/**
 * The one list of what CloudChromium may report when a person opts in to usage
 * statistics. Three things read it and nothing else defines an event:
 *
 * - the ingest route (`analytics.ts`) accepts exactly these events and
 *   properties and rejects everything else;
 * - the privacy page (`apps/site/src/pages/privacy.astro`) prints this table;
 * - the browser's own copy of the list is checked against `analyticsManifest()`.
 *
 * This file must stay free of imports so the site and tests can load it alone.
 * Adding an event or property here changes what we collect: update the privacy
 * page copy that explains it, and the browser, in the same change.
 */

/** Why an event is refused. Fixed words only, never anything the sender wrote. */
export type AnalyticsRejection =
  | "not_an_object"
  | "unknown_event"
  | "unknown_property"
  | "missing_property"
  | "wrong_type"
  | "too_long"
  | "bad_value";

export type AnalyticsGroup = "App" | "Features" | "Agents" | "Failures";

/** A string drawn from a fixed list. */
export interface EnumProperty {
  readonly kind: "enum";
  readonly description: string;
  readonly values: readonly string[];
}

/**
 * A four-part version number such as `160.0.8195.45`: digits and three dots,
 * no suffix, no leading zeros, each part short. There is no room in it for
 * words, names, addresses or an identifier.
 */
export interface VersionProperty {
  readonly kind: "version";
  readonly description: string;
  readonly maxLength: number;
  readonly pattern: RegExp;
  readonly example: string;
}

/** Chromium's own shape: major (1-3 digits) . minor (1-3) . build (1-5) . patch (1-3). At most 14 digits. */
const VERSION_PATTERN = /^(0|[1-9][0-9]{0,2})\.(0|[1-9][0-9]{0,2})\.(0|[1-9][0-9]{0,4})\.(0|[1-9][0-9]{0,2})$/;

export type PropertySpec = EnumProperty | VersionProperty;

/** Every property that may appear on any event. */
export const ANALYTICS_PROPERTIES = {
  app_version: {
    kind: "version",
    description: "The CloudChromium version that sent the event.",
    maxLength: 20,
    pattern: VERSION_PATTERN,
    example: "160.0.8195.45"
  },
  previous_version: {
    kind: "version",
    description: "The version that was installed before an update.",
    maxLength: 20,
    pattern: VERSION_PATTERN,
    example: "160.0.8195.44"
  },
  os: {
    kind: "enum",
    description: "The operating system family.",
    values: ["linux", "mac", "windows", "other"]
  },
  error_code: {
    kind: "enum",
    description: "A fixed code for what went wrong. Never an error message.",
    values: [
      "SYNC_FAILED",
      "CLOUD_SANDBOX_UNAVAILABLE",
      "CLOUD_TAB_MOVE_FAILED",
      "AGENT_CONTROL_FAILED",
      "UPDATE_FAILED",
      "GPU_PROCESS_CRASHED",
      "RENDERER_CRASHED",
      "UNKNOWN"
    ]
  }
} as const satisfies Record<string, PropertySpec>;

export type AnalyticsPropertyName = keyof typeof ANALYTICS_PROPERTIES;

export interface EventSpec {
  readonly group: AnalyticsGroup;
  readonly description: string;
  /** Every listed property is required, and no other property is allowed. */
  readonly properties: readonly AnalyticsPropertyName[];
}

/** Every event that may be sent. */
export const ANALYTICS_EVENTS = {
  app_started: {
    group: "App",
    description: "CloudChromium started.",
    properties: ["app_version", "os"]
  },
  app_updated: {
    group: "App",
    description: "CloudChromium started on a newer version than last time.",
    properties: ["app_version", "previous_version", "os"]
  },
  space_created: {
    group: "Features",
    description: "A Space was created.",
    properties: ["app_version", "os"]
  },
  command_bar_used: {
    group: "Features",
    description: "The command bar was opened and an action was chosen. What was typed is never sent.",
    properties: ["app_version", "os"]
  },
  tab_moved_to_cloud: {
    group: "Features",
    description: "A tab was moved to a cloud Space.",
    properties: ["app_version", "os"]
  },
  agent_task_finished: {
    group: "Agents",
    description: "An agent task ran to its end. Task names and prompts are never sent.",
    properties: ["app_version", "os"]
  },
  agent_task_stopped: {
    group: "Agents",
    description: "An agent task was stopped before it finished.",
    properties: ["app_version", "os"]
  },
  takeover_used: {
    group: "Agents",
    description: "You took over from an agent.",
    properties: ["app_version", "os"]
  },
  app_error: {
    group: "Failures",
    description: "Something failed, reported as one fixed error code.",
    properties: ["app_version", "os", "error_code"]
  }
} as const satisfies Record<string, EventSpec>;

export type AnalyticsEventName = keyof typeof ANALYTICS_EVENTS;

/** What is never collected, in the words the privacy page uses. */
export const ANALYTICS_NEVER_COLLECTED: readonly string[] = [
  "Your email address or any account detail",
  "Your System ID or the name of your device",
  "Web addresses, page titles or what you search for",
  "The names of your Spaces or tabs",
  "Prompts, task names, page content or screenshots",
  "Free-text error messages",
  "Your IP address"
];

/** Where the browser sends events. The site's API paths end in a slash. */
export const ANALYTICS_PATH = "/api/analytics/events/";
/** Marks traffic that must never be counted: `sandbox` or `automation`. A person's browser sends `user` or nothing. */
export const ANALYTICS_CONTEXT_HEADER = "x-cloudchromium-analytics-context";
export type AnalyticsContext = "user" | "sandbox" | "automation";

export interface AnalyticsLimits {
  readonly maxEventsPerBatch: number;
  readonly maxBodyBytes: number;
  readonly perIdRequestsPerMinute: number;
  readonly globalRequestsPerMinute: number;
}

/** Limits the ingest route enforces. */
export const ANALYTICS_LIMITS: AnalyticsLimits = {
  /** Events in one request. */
  maxEventsPerBatch: 10,
  /** Request body size. A full batch of the longest events is about 2 KiB. */
  maxBodyBytes: 8 * 1024,
  /** Requests one analytics id may make per minute. */
  perIdRequestsPerMinute: 30,
  /** Requests one server instance accepts per minute, from everyone. */
  globalRequestsPerMinute: 600
};

/** The random analytics id: a version 4 UUID in lowercase. It is made on consent and is not the System ID. */
export const ANALYTICS_ID_PATTERN = /^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/;

export interface AnalyticsEvent {
  readonly event: AnalyticsEventName;
  readonly properties: Readonly<Record<string, string>>;
}

export type EventValidation =
  | { ok: true; event: AnalyticsEvent }
  | { ok: false; reason: AnalyticsRejection };

function isPlainObject(value: unknown): value is Record<string, unknown> {
  return typeof value === "object" && value !== null && !Array.isArray(value);
}

function checkProperty(spec: PropertySpec, value: unknown): AnalyticsRejection | undefined {
  if (typeof value !== "string") {
    return "wrong_type";
  }
  if (spec.kind === "enum") {
    return spec.values.includes(value) ? undefined : "bad_value";
  }
  if (value.length > spec.maxLength) {
    return "too_long";
  }
  return spec.pattern.test(value) ? undefined : "bad_value";
}

/**
 * Check one `{ event, properties }` against the list. The event must have
 * exactly the listed keys; properties must be exactly the event's listed
 * properties, each a string of the right shape.
 */
export function validateAnalyticsEvent(value: unknown): EventValidation {
  if (!isPlainObject(value)) {
    return { ok: false, reason: "not_an_object" };
  }
  for (const key of Object.keys(value)) {
    if (key !== "event" && key !== "properties") {
      return { ok: false, reason: "unknown_property" };
    }
  }
  const name = value.event;
  if (typeof name !== "string") {
    return { ok: false, reason: "wrong_type" };
  }
  if (!Object.hasOwn(ANALYTICS_EVENTS, name)) {
    return { ok: false, reason: "unknown_event" };
  }
  const spec: EventSpec = ANALYTICS_EVENTS[name as AnalyticsEventName];
  const properties = value.properties;
  if (!isPlainObject(properties)) {
    return { ok: false, reason: "not_an_object" };
  }
  for (const key of Object.keys(properties)) {
    if (!(spec.properties as readonly string[]).includes(key)) {
      return { ok: false, reason: "unknown_property" };
    }
  }
  const clean: Record<string, string> = {};
  for (const key of spec.properties) {
    if (!Object.hasOwn(properties, key)) {
      return { ok: false, reason: "missing_property" };
    }
    const problem = checkProperty(ANALYTICS_PROPERTIES[key], properties[key]);
    if (problem !== undefined) {
      return { ok: false, reason: problem };
    }
    clean[key] = properties[key] as string;
  }
  return { ok: true, event: { event: name as AnalyticsEventName, properties: clean } };
}

/** What a property accepts, as the privacy page words it. */
export function describePropertyValues(name: AnalyticsPropertyName): string {
  const spec: PropertySpec = ANALYTICS_PROPERTIES[name];
  return spec.kind === "enum" ? spec.values.join(", ") : "a four-part version number such as " + spec.example + " (digits and dots only)";
}

/** The list as plain data, for the browser's copy to be checked against. */
export function analyticsManifest(): {
  events: Record<string, { group: AnalyticsGroup; properties: string[] }>;
  properties: Record<string, { kind: string; values?: string[]; maxLength?: number; pattern?: string }>;
  limits: AnalyticsLimits;
  path: string;
  contextHeader: string;
} {
  const events: Record<string, { group: AnalyticsGroup; properties: string[] }> = {};
  for (const [name, spec] of Object.entries(ANALYTICS_EVENTS) as Array<[string, EventSpec]>) {
    events[name] = { group: spec.group, properties: [...spec.properties] };
  }
  const properties: Record<string, { kind: string; values?: string[]; maxLength?: number; pattern?: string }> = {};
  for (const [name, spec] of Object.entries(ANALYTICS_PROPERTIES) as Array<[string, PropertySpec]>) {
    properties[name] = spec.kind === "enum"
      ? { kind: "enum", values: [...spec.values] }
      : { kind: "version", maxLength: spec.maxLength, pattern: spec.pattern.source };
  }
  return { events, properties, limits: ANALYTICS_LIMITS, path: ANALYTICS_PATH, contextHeader: ANALYTICS_CONTEXT_HEADER };
}
