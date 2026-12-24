// Usage statistics, browser side, in a real headed CloudChromium on an X display, with everything that leaves the
// browser recorded.
//
// The browser is started the way a person starts it: no automation flag, no test flag, nothing set for this test
// except where the launcher is and that the usage statistics question (off by default) is enabled. The real default launcher origin (https://cloudchromium.w3dev.app) is pointed at a
// local HTTPS server with --host-resolver-rules, and every other name resolves to nothing, so the browser cannot
// reach any outside host from here (and the product code carries no test exception for any of this). The local
// server is the real launcher handler (createLauncherHandler) with a fake PostHog behind it.
//
// What is recorded, and what the tests say about it:
//   * the browser's own net log (--log-net-log): every URL request the browser made, whatever it was for;
//   * strace on connect(): every socket the browser process tree opened (when strace may attach);
//   * every request the launcher received and every request the fake PostHog received, in full;
//   * the browser's Local State file, where the answer and the random id live.
//
// Run under a display, with a window manager, scrot, a C compiler (the XTest driver) and openssl:
//
//   ANALYTICS_EVIDENCE=.agents/tasks/2026-12-19/06-analytics/evidence \
//   CLOUD_CHROME_TEST_CHROME_BINARY=/data/chromium-160/src/out/Release/CloudChromium \
//     xvfb-run -a -s '-screen 0 1400x900x24' bun test tests/integration/analytics-browser-capture.test.ts
//
// The window is fixed (1200x800 at 0,0), so the prompt's buttons and the Settings switch are at fixed places; the
// numbers below come from the screenshots in the evidence folder. They hold with this build's fonts and sizes: if a
// screenshot shows the prompt somewhere else, update them.
import { spawn, spawnSync, type ChildProcess } from "node:child_process";
import { existsSync, readFileSync } from "node:fs";
import { mkdir, mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { afterAll, beforeAll, expect, test } from "bun:test";
import type { BetterAuthLoginProvider, ProductAuthRoutes } from "../../packages/auth/src";
import {
  ANALYTICS_CONTEXT_HEADER, ANALYTICS_ID_PATTERN, ANALYTICS_PATH, createAnalyticsIngest, createLauncherHandler, Launcher,
  MemoryInstallRegistry, MemorySandboxRegistry, type BoatApi
} from "../../packages/launcher/src";
import { decodePng, pixelAt } from "../fixtures/png-pixels";
import { compileX11InputDriver, x11Click, x11Hotkey, x11Press, x11Type } from "../fixtures/x11-input";

const chromePath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
const evidenceDirectory = process.env.ANALYTICS_EVIDENCE;
const runnable = process.platform === "linux" && chromePath !== undefined && (process.env.DISPLAY ?? "") !== "" &&
  ["scrot", "cc", "openssl", "openbox"].every((tool) => Bun.which(tool) !== null);

/** The origin the product really uses; the host-resolver rule sends it to the local server. */
const LAUNCHER_HOST = "cloudchromium.w3dev.app";
const LAUNCHER_ORIGIN = "https://" + LAUNCHER_HOST;
const PROJECT_KEY = "phc_fake_project_key_for_tests_only";

/** Where things are in the 1200x800 window at 0,0 (see the screenshots). */
const SHARE_BUTTON = { x: 885, y: 409 };
const NO_THANKS_BUTTON = { x: 760, y: 409 };
/** A point on the page, outside the prompt: the prompt dims the page behind it, a plain page is white. */
const PAGE_BEHIND_PROMPT = { x: 300, y: 600 };
const SETTINGS_SWITCH = { x: 1015, y: 728 };
/** The question is off by default; these runs turn it on to check that asking sends nothing and that blocked runs never ask. */
const PROMPT_FLAGS = ["--enable-features=CloudChromeAnalyticsPrompt"];
const SETTINGS_PAGE = "chrome://settings/cloudAccount";

/** The prompt is up when the page behind it is dimmed. */
function isPromptShown(png: Uint8Array): boolean {
  const [r, g, b] = pixelAt(decodePng(png), PAGE_BEHIND_PROMPT.x, PAGE_BEHIND_PROMPT.y);
  return r < 200 && g < 200 && b < 200;
}

async function waitFor<T>(label: string, read: () => Promise<T | undefined> | T | undefined, timeoutMs = 30_000): Promise<T> {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    const value = await read();
    if (value !== undefined) return value;
    await Bun.sleep(200);
  }
  throw new Error("timed out waiting for " + label);
}

interface Seen { method: string; path: string; search: string; headers: Record<string, string>; body: string; at: number }

/** The fake PostHog: a real local HTTP server that records every request in full. */
class FakePostHog {
  readonly requests: Seen[] = [];
  private server!: ReturnType<typeof Bun.serve>;
  get host(): string { return "http://127.0.0.1:" + this.server.port; }
  start(): void {
    this.server = Bun.serve({
      port: 0, hostname: "127.0.0.1",
      fetch: async (request) => {
        const url = new URL(request.url);
        const headers: Record<string, string> = {};
        request.headers.forEach((value, name) => { headers[name] = value; });
        this.requests.push({ method: request.method, path: url.pathname, search: url.search, headers, body: await request.text(), at: Date.now() });
        return new Response(JSON.stringify({ status: 1 }), { status: 200 });
      }
    });
  }
  stop(): void { void this.server.stop(true); }
  /** Every event that reached it, as `{ event, distinct_id, properties }`. */
  get events(): { event: string; distinct_id: string; properties: Record<string, unknown> }[] {
    return this.requests.flatMap((request) => (JSON.parse(request.body).batch ?? []) as { event: string; distinct_id: string; properties: Record<string, unknown> }[]);
  }
}

/** The launcher as it runs in production (the real handler), over local HTTPS, recording what reaches it. */
class LocalLauncher {
  readonly seen: Seen[] = [];
  private server!: ReturnType<typeof Bun.serve>;
  spki = "";
  get port(): number { return this.server.port!; }
  async start(directory: string, posthog: FakePostHog): Promise<void> {
    const key = join(directory, "launcher-key.pem");
    const cert = join(directory, "launcher-cert.pem");
    const made = spawnSync("openssl", ["req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", key, "-out", cert, "-days", "2",
      "-subj", "/CN=" + LAUNCHER_HOST, "-addext", "subjectAltName=DNS:" + LAUNCHER_HOST], { encoding: "utf8" });
    expect(made.status).toBe(0);
    const publicKey = spawnSync("openssl", ["x509", "-in", cert, "-pubkey", "-noout"], { encoding: "utf8" });
    const der = spawnSync("openssl", ["pkey", "-pubin", "-outform", "der"], { input: publicKey.stdout });
    this.spki = Buffer.from(new Bun.CryptoHasher("sha256").update(der.stdout).digest()).toString("base64");

    // The account routes are not what this test is about: stand-ins that answer 404 (the statistics route reads no
    // account, bearer or cookie, and nothing else is called).
    const provider = {} as BetterAuthLoginProvider;
    const authRoutes = { prefix: "/api/auth", handle: async () => new Response("{}", { status: 404 }) } as unknown as ProductAuthRoutes;
    const launcher = new Launcher({
      registry: new MemorySandboxRegistry(), boat: {} as BoatApi, launcherSecret: "launcher-secret-that-is-at-least-32-chars",
      launcherOrigin: LAUNCHER_ORIGIN, goldenSnapshot: "golden"
    });
    const handle = createLauncherHandler({
      provider, launcher, installs: new MemoryInstallRegistry(), cronSecret: "cron-secret-0123456789",
      analytics: createAnalyticsIngest({ posthog: { host: posthog.host, projectKey: PROJECT_KEY } }),
      authRoutes
    });
    this.server = Bun.serve({
      port: 0, hostname: "127.0.0.1", tls: { cert: Bun.file(cert), key: Bun.file(key) },
      fetch: async (request) => {
        const url = new URL(request.url);
        const headers: Record<string, string> = {};
        request.headers.forEach((value, name) => { headers[name] = value; });
        const body = request.method === "POST" ? await request.clone().text() : "";
        this.seen.push({ method: request.method, path: url.pathname, search: url.search, headers, body, at: Date.now() });
        return (await handle(request)) ?? new Response("<!doctype html><title>page</title>", { status: 200, headers: { "content-type": "text/html" } });
      }
    });
  }
  stop(): void { void this.server.stop(true); }
  get ingest(): Seen[] { return this.seen.filter((entry) => entry.path.replace(/\/+$/, "") === ANALYTICS_PATH.replace(/\/+$/, "")); }
}

interface Session {
  directory: string;
  profile: string;
  netLog: string;
  straceLog: string | undefined;
  child: ChildProcess;
  exited: Promise<number | null>;
}

const children: ChildProcess[] = [];
let scratch = "";
let driver = "";
let launcher: LocalLauncher;
let posthog: FakePostHog;
let windowManager: ChildProcess | undefined;

beforeAll(async () => {
  if (!runnable) return;
  scratch = await mkdtemp(join(tmpdir(), "analytics-capture-"));
  if (evidenceDirectory !== undefined) await mkdir(evidenceDirectory, { recursive: true });
  driver = join(scratch, "x11-input-driver");
  compileX11InputDriver(join(import.meta.dir, "../fixtures/x11-input-driver.c"), driver);
  windowManager = spawn("openbox", [], { stdio: "ignore", env: process.env });
  children.push(windowManager);
  posthog = new FakePostHog();
  posthog.start();
  launcher = new LocalLauncher();
  await launcher.start(scratch, posthog);
});

afterAll(async () => {
  for (const child of children) child.kill("SIGKILL");
  if (runnable) {
    launcher.stop();
    posthog.stop();
    await rm(scratch, { recursive: true, force: true });
  }
});

/** The environment of a person's shell: no variable that this browser reads as "this is a test". */
function personEnvironment(extra: Record<string, string> = {}): NodeJS.ProcessEnv {
  const environment = { ...process.env, ...extra };
  for (const name of ["CI", "GITHUB_ACTIONS", "CHROME_HEADLESS", "CLOUDCHROMIUM_NO_ANALYTICS"]) {
    if (!(name in extra)) delete environment[name];
  }
  return environment;
}

/** Start a browser with a new profile. `extraFlags` and `extraEnvironment` are what a run adds to a person's launch. */
async function startBrowser(name: string, extraFlags: string[] = [], extraEnvironment: Record<string, string> = {}): Promise<Session> {
  const directory = join(scratch, name);
  const profile = join(directory, "profile");
  await mkdir(profile, { recursive: true });
  const netLog = join(directory, "net.json");
  const flags = [
    "--user-data-dir=" + profile, "--no-first-run", "--no-default-browser-check", "--no-sandbox",
    "--window-position=0,0", "--window-size=1200,800",
    "--ignore-certificate-errors-spki-list=" + launcher.spki,
    "--host-resolver-rules=MAP " + LAUNCHER_HOST + " 127.0.0.1:" + launcher.port + ",MAP * ~NOTFOUND,EXCLUDE 127.0.0.1",
    "--log-net-log=" + netLog, ...PROMPT_FLAGS, ...extraFlags, "about:blank"
  ];
  const useStrace = Bun.which("strace") !== null && process.env.ANALYTICS_NO_STRACE === undefined;
  const straceLog = useStrace ? join(directory, "connect.strace") : undefined;
  const [command, args] = useStrace
    ? ["strace", ["-f", "-qq", "-e", "trace=socket,connect", "-o", straceLog!, "--", chromePath!, ...flags]] as const
    : [chromePath!, flags] as const;
  const child = spawn(command, args as string[], { stdio: "ignore", env: personEnvironment(extraEnvironment) });
  children.push(child);
  const exited = new Promise<number | null>((resolve) => child.on("exit", (code) => resolve(code)));
  // The profile's Local State appears once the browser is up.
  await waitFor("the browser's Local State", () => existsSync(join(profile, "Local State")) ? true : undefined, 60_000);
  return { directory, profile, netLog, straceLog, child, exited };
}

/** Stop the browser the way a person quits it, so the net log and Local State are complete. */
async function stopBrowser(session: Session): Promise<void> {
  const pids = spawnSync("pgrep", ["-f", "--", "--user-data-dir=" + session.profile], { encoding: "utf8" }).stdout
    .split("\n").filter(Boolean).map(Number).filter((pid) => {
      try {
        const cmdline = readFileSync("/proc/" + pid + "/cmdline", "utf8");
        return !cmdline.includes("--type=") && !cmdline.startsWith("strace");
      } catch { return false; }
    });
  for (const pid of pids) { try { process.kill(pid, "SIGTERM"); } catch { /* already gone */ } }
  const code = await Promise.race([session.exited, Bun.sleep(30_000).then(() => "timeout" as const)]);
  if (code === "timeout") session.child.kill("SIGKILL");
}

async function shot(session: Session, name: string): Promise<Uint8Array> {
  const target = join(evidenceDirectory ?? session.directory, name + ".png");
  const result = spawnSync("scrot", ["--overwrite", target], { encoding: "utf8", env: process.env });
  expect(result.status).toBe(0);
  return new Uint8Array(await readFile(target));
}

interface Analytics { answered?: boolean; enabled?: boolean; id?: string; last_version?: string }
async function analyticsPrefs(session: Session): Promise<Analytics | undefined> {
  const text = await readFile(join(session.profile, "Local State"), "utf8").catch(() => undefined);
  if (text === undefined) return undefined;
  try {
    return (JSON.parse(text) as { cloud_chrome?: { analytics?: Analytics } }).cloud_chrome?.analytics ?? {};
  } catch { return undefined; }
}

/** Every URL the browser asked for, from its net log (also if the log was cut short). */
function netLogUrls(session: Session): string[] {
  const raw = readFileSync(session.netLog, "utf8").trimEnd();
  let log: { constants: { logEventTypes: Record<string, number> }; events: { type: number; params?: { url?: string } }[] };
  // Chrome closes the file when it shuts down; a log that was cut short is closed here (an events array, then the object).
  const attempts = [raw, raw + "}", raw.replace(/,\s*$/, "") + "]}"];
  let parsed: typeof log | undefined;
  for (const text of attempts) {
    try { parsed = JSON.parse(text); break; } catch { /* try the next repair */ }
  }
  if (parsed === undefined) throw new Error("the net log could not be read: " + session.netLog);
  log = parsed;
  const start = log.constants.logEventTypes["URL_REQUEST_START_JOB"];
  return log.events.filter((event) => event.type === start && event.params?.url !== undefined).map((event) => event.params!.url!);
}

/**
 * Chromium's network stack checks whether IPv6 works by "connecting" a UDP socket to a public DNS address. A UDP
 * connect() only sets the default destination: no packet is sent and nothing is resolved or contacted. It happens in
 * every Chromium launch, whatever the features, and is the one non-local connect() allowed here.
 */
const UDP_IPV6_PROBE = "2001:4860:4860::8888";

/** The addresses the browser tree called connect() on, other than local ones and the UDP probe above. */
function outsideConnects(session: Session): string[] {
  if (session.straceLog === undefined || !existsSync(session.straceLog)) return [];
  const socketTypes = new Map<string, string>();
  const outside = new Set<string>();
  for (const line of readFileSync(session.straceLog, "utf8").split("\n")) {
    const made = /^(\d+)\s+socket\(AF_\w+, (SOCK_\w+)[^)]*\)\s+=\s+(\d+)/.exec(line);
    if (made !== null) { socketTypes.set(made[1] + ":" + made[3], made[2]!); continue; }
    const call = /^(\d+)\s+connect\((\d+), (.*)/.exec(line);
    if (call === null) continue;
    const v4 = /sa_family=AF_INET,.*sin_addr=inet_addr\("([^"]+)"\)/.exec(call[3]!);
    const v6 = /sa_family=AF_INET6,.*inet_pton\(AF_INET6, "([^"]+)"/.exec(call[3]!);
    const address = v4?.[1] ?? v6?.[1];
    if (address === undefined || address.startsWith("127.") || address === "::1" || address === "0.0.0.0" || address === "::") continue;
    if (address === UDP_IPV6_PROBE && socketTypes.get(call[1] + ":" + call[2]) === "SOCK_DGRAM") continue;
    outside.add(address);
  }
  return [...outside];
}

function ingestUrls(urls: string[]): string[] {
  return urls.filter((url) => new URL(url).pathname.replace(/\/+$/, "") === ANALYTICS_PATH.replace(/\/+$/, ""));
}

function openSettings(): void {
  x11Hotkey(driver, "ctrl+l");
  x11Type(driver, SETTINGS_PAGE);
  x11Press(driver, "enter");
}

const hasTestSkip = !runnable;

test.skipIf(hasTestSkip)("a real browser: nothing before the answer, only the launcher after yes, nothing after no, a new id after yes again", async () => {
  const session = await startBrowser("consent");
  const before = { launcher: launcher.seen.length, posthog: posthog.requests.length };

  // 1. The question is shown, once, with nothing answered. Nothing leaves the browser for the launcher while it is open
  //    (the flush delay after a yes is 20 s; wait longer than that).
  await Bun.sleep(8000);
  const prompt = await shot(session, "01-prompt-shown");
  expect(isPromptShown(prompt)).toBe(true);
  await Bun.sleep(25_000);
  expect(launcher.ingest.length).toBe(0);
  expect(posthog.requests.length).toBe(before.posthog);
  expect((await analyticsPrefs(session))?.id ?? "").toBe("");
  expect((await analyticsPrefs(session))?.answered ?? false).toBe(false);

  // 2. Yes. Then, five seconds later (the first events are still waiting), no, from Settings: the id is deleted and
  //    what was waiting is dropped. Nothing is sent afterwards, however long we wait.
  x11Click(driver, SHARE_BUTTON.x, SHARE_BUTTON.y);
  const answeredYes = await waitFor("the stored yes", async () => {
    const prefs = await analyticsPrefs(session);
    return prefs?.enabled === true && ANALYTICS_ID_PATTERN.test(prefs.id ?? "") ? prefs : undefined;
  }, 30_000);
  const firstId = answeredYes.id!;
  await Bun.sleep(2000);
  expect(isPromptShown(await shot(session, "02-after-yes"))).toBe(false);
  openSettings();
  await Bun.sleep(5000);
  await shot(session, "03-settings-on");
  expect(launcher.ingest.length).toBe(0);
  x11Click(driver, SETTINGS_SWITCH.x, SETTINGS_SWITCH.y);
  const optedOut = await waitFor("the stored no", async () => {
    const prefs = await analyticsPrefs(session);
    return prefs?.enabled !== true && prefs?.answered === true ? prefs : undefined;
  }, 15_000);
  expect(optedOut.id ?? "").toBe("");
  expect(optedOut.last_version ?? "").toBe("");
  await shot(session, "04-settings-off");
  await Bun.sleep(45_000);
  expect(launcher.ingest.length).toBe(0);
  expect(posthog.requests.length).toBe(before.posthog);

  // 3. Yes again, from Settings: a different id, and the start event arrives, with that id only.
  x11Click(driver, SETTINGS_SWITCH.x, SETTINGS_SWITCH.y);
  const secondId = await waitFor("a new id", async () => {
    const prefs = await analyticsPrefs(session);
    return prefs?.enabled === true && ANALYTICS_ID_PATTERN.test(prefs.id ?? "") ? prefs.id : undefined;
  }, 15_000);
  expect(secondId).not.toBe(firstId);
  await waitFor("the start event at the fake PostHog", () => posthog.events.some((event) => event.event === "app_started") ? true : undefined, 60_000);
  await shot(session, "05-settings-on-again");

  // 4. Off again: the id is gone from Local State.
  x11Click(driver, SETTINGS_SWITCH.x, SETTINGS_SWITCH.y);
  const final = await waitFor("the second no", async () => {
    const prefs = await analyticsPrefs(session);
    return prefs?.enabled !== true && prefs?.answered === true ? prefs : undefined;
  }, 15_000);
  expect(final.id ?? "").toBe("");
  const sentWhenOff = launcher.ingest.length;
  await Bun.sleep(30_000);
  expect(launcher.ingest.length).toBe(sentWhenOff);

  await stopBrowser(session);

  // What reached the launcher: only the ingest path, only POST, only marked as a person's, no cookie, no bearer.
  expect(launcher.ingest.length).toBeGreaterThan(0);
  for (const request of launcher.ingest) {
    expect(request.method).toBe("POST");
    expect(request.headers[ANALYTICS_CONTEXT_HEADER]).toBe("user");
    expect(request.headers["cookie"]).toBeUndefined();
    expect(request.headers["authorization"]).toBeUndefined();
    expect(request.search).toBe("");
    const body = JSON.parse(request.body) as { id: string; context: string; events: { event: string; properties: Record<string, string> }[] };
    expect(Object.keys(body).sort()).toEqual(["context", "events", "id"]);
    expect(body.id).toBe(secondId);
    expect(body.context).toBe("user");
    for (const entry of body.events) {
      expect(Object.keys(entry).sort()).toEqual(["event", "properties"]);
      expect(Object.keys(entry.properties).every((key) => ["app_version", "os", "previous_version", "error_code"].includes(key))).toBe(true);
    }
  }

  // What reached PostHog (the fake): the second id only; never the first; no address anywhere; no person profile.
  const events = posthog.events;
  expect(events.length).toBeGreaterThan(0);
  for (const event of events) {
    expect(event.distinct_id).toBe(secondId);
    expect(event.properties["$process_person_profile"]).toBe(false);
    expect(event.properties["$ip"]).toBeNull();
    expect(event.properties["$geoip_disable"]).toBe(true);
    expect(event.properties["os"]).toBe("linux");
    expect(String(event.properties["app_version"])).toMatch(/^\d+\.\d+\.\d+\.\d+$/);
  }
  const everythingPostHogSaw = JSON.stringify(posthog.requests);
  expect(everythingPostHogSaw).not.toContain(firstId);
  for (const request of posthog.requests) {
    expect(request.search).toContain("ip=0");
    for (const header of ["x-forwarded-for", "forwarded", "x-real-ip", "cookie", "authorization", "origin", "referer"]) {
      expect(request.headers[header]).toBeUndefined();
    }
  }

  // What the browser asked for, from its own net log. The browser has background traffic of its own (updates, the
  // dictionary, the search provider); all of that is blocked by the host rules and none of it is ours. What matters:
  // every statistics request went to the launcher, and no request names PostHog or carries an id.
  const urls = netLogUrls(session);
  const statistics = ingestUrls(urls);
  expect(statistics.length).toBe(launcher.ingest.length);
  for (const url of statistics) {
    const parsed = new URL(url);
    expect(parsed.origin).toBe(LAUNCHER_ORIGIN);
    expect(parsed.search).toBe("");
  }
  for (const url of urls) {
    expect(url.toLowerCase()).not.toContain("posthog");
    expect(url).not.toContain(firstId);
    expect(url).not.toContain(secondId);
  }
  // And at the socket level: nothing but local sockets (the launcher is local here; everything else could not resolve).
  expect(outsideConnects(session)).toEqual([]);
}, 600_000);

// Runs that must never send, started with what a harness, a sandbox or a CI job uses. The same clicks are made at
// the same places (where the prompt's "Share statistics" and the Settings switch are in a person's launch); nothing
// is asked, nothing is stored, nothing is sent.
const blockedRuns: { name: string; flags: string[]; environment: Record<string, string> }[] = [
  { name: "blocked-ci-environment", flags: [], environment: { CI: "true" } },
  { name: "blocked-remote-debugging", flags: ["--remote-debugging-port=0"], environment: {} },
  { name: "blocked-sandbox-flags", flags: ["--remote-debugging-port=0", "--remote-debugging-address=127.0.0.1", "--remote-allow-origins=*", "--disable-background-networking"], environment: {} },
  { name: "blocked-opt-out-environment", flags: [], environment: { CLOUDCHROMIUM_NO_ANALYTICS: "1" } }
];

for (const run of blockedRuns) {
  test.skipIf(hasTestSkip)("a real browser started as " + run.name + " never asks and never sends", async () => {
    const session = await startBrowser(run.name, run.flags, run.environment);
    const before = { launcher: launcher.seen.length, ingest: launcher.ingest.length, posthog: posthog.requests.length };
    await Bun.sleep(9000);
    expect(isPromptShown(await shot(session, run.name + "-01-no-prompt"))).toBe(false);
    x11Click(driver, SHARE_BUTTON.x, SHARE_BUTTON.y);
    openSettings();
    await Bun.sleep(5000);
    await shot(session, run.name + "-02-settings");
    x11Click(driver, SETTINGS_SWITCH.x, SETTINGS_SWITCH.y);
    await Bun.sleep(25_000);
    await stopBrowser(session);

    expect(launcher.ingest.length).toBe(before.ingest);
    expect(launcher.seen.length).toBe(before.launcher);
    expect(posthog.requests.length).toBe(before.posthog);
    const prefs = await analyticsPrefs(session);
    expect(prefs?.id ?? "").toBe("");
    expect(prefs?.enabled ?? false).toBe(false);
    expect(ingestUrls(netLogUrls(session))).toEqual([]);
    expect(outsideConnects(session)).toEqual([]);
  }, 300_000);
}
