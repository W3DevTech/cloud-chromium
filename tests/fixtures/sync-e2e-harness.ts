// Building blocks for tests/integration/sync-e2e.ts: a throwaway database, the
// real launcher served on loopback, accounts, and built browsers driven over CDP.
import { spawnSync } from "node:child_process";
import { createServer } from "node:net";
import { createHash } from "node:crypto";
import { readdirSync, readFileSync, rmSync } from "node:fs";
import { mkdir, mkdtemp, realpath, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { createThrowawayDatabase } from "../../packages/auth/src/test-database";
import { launcherFromEnvironment, type LauncherService } from "../../packages/launcher/src/config";
import { connectCdp, waitFor, type CdpConnection } from "./native-cdp";

export async function freePort(): Promise<number> {
  return await new Promise((resolve, reject) => {
    const server = createServer();
    server.once("error", reject);
    server.listen(0, "127.0.0.1", () => {
      const address = server.address();
      server.close(() => typeof address === "object" && address ? resolve(address.port) : reject(new Error("no port")));
    });
  });
}


// --- Cleanup: nothing the harness starts may outlive it ---
//
// Every browser, launcher and scratch directory registers here when it is created. `shutdown`
// stops them in order (browsers, then launchers, then directories) and runs on success,
// on a failed assertion, on a timeout and on SIGINT/SIGTERM/SIGHUP. As a last resort a
// synchronous `exit` hook SIGKILLs the process groups of browsers that are still alive.
// Only processes this harness spawned are touched: a browser's own process group (it is
// started with `detached`, so it leads one) plus anything under its unique user-data dir.

interface Cleanup { rank: number; run: () => Promise<void>; sync?: () => void }
const cleanups = new Set<Cleanup>();
let shutdownPromise: Promise<void> | undefined;
let signalsInstalled = false;

function register(entry: Cleanup): () => void {
  installSignalHandlers();
  cleanups.add(entry);
  return () => { cleanups.delete(entry); };
}

/** Stops everything the harness started; safe to call more than once. */
export function shutdown(): Promise<void> {
  shutdownPromise ??= (async () => {
    for (const rank of [0, 1, 2]) {
      const group = [...cleanups].filter((entry) => entry.rank === rank);
      await Promise.all(group.map((entry) => entry.run().catch((error) => {
        console.error("cleanup failed:", error instanceof Error ? error.message : error);
      })));
    }
  })();
  return shutdownPromise;
}

function installSignalHandlers(): void {
  if (signalsInstalled) return;
  signalsInstalled = true;
  for (const [signal, code] of [["SIGINT", 130], ["SIGTERM", 143], ["SIGHUP", 129]] as const) {
    process.on(signal, () => {
      console.error(`\n${signal}: stopping the browsers and the launcher`);
      // A second signal must not leave things behind either: it sweeps synchronously.
      if (shutdownPromise !== undefined) { runSyncCleanups(); process.exit(code); }
      void shutdown().finally(() => process.exit(code));
    });
  }
  process.on("exit", runSyncCleanups);
}

function runSyncCleanups(): void {
  for (const entry of cleanups) {
    try { entry.sync?.(); } catch { /* best effort */ }
  }
}

/** Runs `main`, then always cleans up; a throw, a timeout or a signal all end in the same cleanup. */
export async function runWithCleanup(main: () => Promise<void>, options: { timeoutMs: number }): Promise<number> {
  let code = 0;
  let timer: ReturnType<typeof setTimeout> | undefined;
  try {
    await Promise.race([
      main(),
      new Promise<never>((_, reject) => {
        timer = setTimeout(() => reject(new Error(`timed out after ${Math.round(options.timeoutMs / 1000)}s`)), options.timeoutMs);
      }),
    ]);
  } catch (error) {
    code = 1;
    console.error("\nFAILED:", error instanceof Error ? error.stack ?? error.message : error);
  } finally {
    if (timer !== undefined) clearTimeout(timer);
    await shutdown();
  }
  return code;
}

/** One /proc entry: pid, parent, group, session, state, and the command line. */
interface ProcessInfo { pid: number; ppid: number; pgrp: number; session: number; state: string }

function listProcesses(): ProcessInfo[] {
  const found: ProcessInfo[] = [];
  let names: string[];
  try { names = readdirSync("/proc"); } catch { return found; }
  for (const name of names) {
    if (!/^\d+$/.test(name)) continue;
    try {
      const stat = readFileSync(`/proc/${name}/stat`, "utf8");
      // "pid (comm) state ppid pgrp session ..." and comm may contain spaces and parentheses.
      const fields = stat.slice(stat.lastIndexOf(")") + 2).split(" ");
      found.push({ pid: Number(name), ppid: Number(fields[1]), pgrp: Number(fields[2]), session: Number(fields[3]), state: fields[0]! });
    } catch { /* gone */ }
  }
  return found;
}

function commandLine(pid: number): string {
  try { return readFileSync(`/proc/${pid}/cmdline`, "utf8"); } catch { return ""; }
}

/**
 * The live processes of one browser: its process group and session, the processes whose command
 * line names its (unique) user-data dir, and everything below any of those.
 */
export function browserProcesses(groupId: number, profileDir: string): number[] {
  const all = listProcesses().filter((info) => info.state !== "Z" && info.pid !== process.pid);
  const owned = new Set<number>();
  const needle = `--user-data-dir=${profileDir}`;
  for (const info of all) {
    if (info.pgrp === groupId || info.session === groupId || commandLine(info.pid).includes(needle)) owned.add(info.pid);
  }
  for (let grew = true; grew;) {
    grew = false;
    for (const info of all) {
      if (!owned.has(info.pid) && owned.has(info.ppid)) { owned.add(info.pid); grew = true; }
    }
  }
  owned.delete(process.pid);
  return [...owned];
}

function signalAll(pids: number[], signal: NodeJS.Signals): void {
  for (const pid of pids) {
    try { process.kill(pid, signal); } catch { /* already gone */ }
  }
}

export interface TestLauncher {
  origin: string;
  databaseUrl: string;
  service: LauncherService;
  stop(): Promise<void>;
}

/** A new database on the throwaway Postgres, migrated, with the launcher served over it. */
export async function startLauncher(adminUrl: string, signUpAllowlist: string[]): Promise<TestLauncher> {
  const database = await createThrowawayDatabase(adminUrl);
  try {
    return await serveLauncher(database, signUpAllowlist);
  } catch (error) {
    await database.drop().catch(() => undefined);
    throw error;
  }
}

async function serveLauncher(database: Awaited<ReturnType<typeof createThrowawayDatabase>>, signUpAllowlist: string[]): Promise<TestLauncher> {
  const databaseUrl = database.url;
  const port = await freePort();
  const origin = `http://127.0.0.1:${port}`;
  const service = launcherFromEnvironment({
    CLOUD_CHROME_AUTH_DATABASE_URL: databaseUrl,
    CLOUD_CHROME_PUBLIC_ORIGIN: origin,
    CLOUD_CHROME_AUTH_SECRET: "sync-e2e-auth-secret-0123456789abcdef",
    CLOUD_CHROME_AUTH_SIGNUP_ALLOWLIST: signUpAllowlist.join(","),
    // Sandboxes are never started here; these only satisfy the launcher's configuration.
    BOAT_API_KEY: "unused-in-sync-e2e",
    CLOUD_CHROME_GOLDEN_SNAPSHOT: "unused-in-sync-e2e",
    CLOUD_CHROME_LAUNCHER_SECRET: "sync-e2e-launcher-secret-0123456789ab",
    CRON_SECRET: "sync-e2e-cron-secret-0123",
    CLOUD_CHROME_SYNC_KEYSTORE_SECRET: "sync-e2e-keystore-secret-0123456789abcdef",
  }, { maxConnections: 5 });
  const server = Bun.serve({
    hostname: "127.0.0.1", port,
    async fetch(request) {
      return await service.handle(await withoutTrailingSlash(request)) ?? new Response("Not found", { status: 404 });
    },
  });
  let stopped: Promise<void> | undefined;
  const stop = () => stopped ??= (async () => {
    unregister();
    await server.stop(true);
    await service.close();
    await database.drop();
  })();
  const unregister = register({ rank: 1, run: stop });
  return { origin, databaseUrl, service, stop };
}

/**
 * What apps/site/src/server/launcher.ts does: the site answers with trailing
 * slashes (the browser uses them) and the launcher routes have none.
 */
async function withoutTrailingSlash(request: Request): Promise<Request> {
  const url = new URL(request.url);
  if (!url.pathname.startsWith("/api/") || !url.pathname.endsWith("/")) return request;
  url.pathname = url.pathname.replace(/\/+$/, "");
  const hasBody = request.method !== "GET" && request.method !== "HEAD";
  return new Request(url, {
    method: request.method, headers: request.headers, ...(hasBody ? { body: await request.arrayBuffer() } : {}),
  });
}

/** Better Auth rate-limits per client address; give each request of the harness its own. */
function clientAddress(): Record<string, string> {
  return { "x-forwarded-for": `10.${Math.floor(Math.random() * 250)}.${Math.floor(Math.random() * 250)}.${1 + Math.floor(Math.random() * 250)}` };
}

/** Creates an account through Better Auth, as the sign-in page does. */
export async function createAccount(origin: string, email: string, password: string): Promise<void> {
  const response = await fetch(origin + "/auth/api/sign-up/email", {
    method: "POST", headers: { "content-type": "application/json", origin, ...clientAddress() },
    body: JSON.stringify({ email, password, name: email.split("@")[0] }),
  });
  if (!response.ok) throw new Error(`sign-up failed with ${response.status}`);
}

/**
 * Approves a pending browser sign-in the way the sign-in page does: signs in
 * with the password, then allows the flow, then opens the loopback redirect
 * so the browser receives its code.
 */
export async function approveSignIn(origin: string, authorizationUrl: string, email: string, password: string): Promise<void> {
  const flow = new URL(authorizationUrl).searchParams.get("flow");
  if (!flow || new URL(authorizationUrl).origin !== origin) throw new Error("unexpected authorization URL");
  const signIn = await fetch(origin + "/auth/api/sign-in/email", {
    method: "POST", headers: { "content-type": "application/json", origin, ...clientAddress() },
    body: JSON.stringify({ email, password }),
  });
  if (!signIn.ok) throw new Error(`sign-in failed with ${signIn.status}`);
  const cookie = signIn.headers.getSetCookie().map((entry) => entry.split(";")[0]).join("; ");
  const decision = await fetch(origin + "/auth/authorize", {
    method: "POST", headers: { "content-type": "application/json", origin, cookie, ...clientAddress() },
    body: JSON.stringify({ flow, decision: "allow" }),
  });
  if (!decision.ok) throw new Error(`authorize failed with ${decision.status}`);
  const { redirectTo } = await decision.json() as { redirectTo: string };
  const callback = await fetch(redirectTo);
  if (!callback.ok) throw new Error(`loopback callback failed with ${callback.status}`);
}

export interface BrowserTarget { id: string; title: string; url: string; type: string; webSocketDebuggerUrl: string }

export class TestBrowser {
  private constructor(
    readonly name: string, readonly proc: ReturnType<typeof Bun.spawn>, readonly profileDir: string,
    public debugPort: number,
  ) {}

  /** The browser's own process group (it leads one: `detached` starts it as a session leader). */
  get groupId(): number { return this.proc.pid; }

  static async launch(options: {
    name: string; binary: string; profileDir: string; flags: string[]; env?: Record<string, string>;
    headless: boolean;
  }): Promise<TestBrowser> {
    await rm(join(options.profileDir, "DevToolsActivePort"), { force: true });
    const proc = Bun.spawn([
      options.binary, "--no-sandbox", "--no-first-run", "--no-default-browser-check", "--remote-allow-origins=*",
      "--password-store=basic", "--use-mock-keychain", "--disable-gpu", "--disable-dev-shm-usage",
      ...(options.headless ? ["--headless=new"] : []),
      `--user-data-dir=${options.profileDir}`, "--remote-debugging-port=0", ...options.flags, "about:blank",
    ], { stdin: "ignore", stdout: "ignore", stderr: Bun.file(join(options.profileDir, "..", options.name + ".stderr.log")),
      env: { ...process.env, ...options.env }, detached: true });
    // Registered before anything can fail, so a browser that never gets its DevTools port is still stopped.
    // One instance from the start, so every stop() (cleanup, failure path, caller) shares one promise.
    const browser = new TestBrowser(options.name, proc, options.profileDir, 0);
    const kill = (signal: NodeJS.Signals) => signalAll(browserProcesses(proc.pid, options.profileDir), signal);
    const unregister = register({
      rank: 0,
      run: async () => { await browser.stop(); },
      sync: () => { kill("SIGKILL"); },
    });
    try {
      const portText = await waitFor(async () => {
        if (proc.exitCode !== null) throw new Error(`${options.name} exited early (${proc.exitCode})`);
        const file = Bun.file(join(options.profileDir, "DevToolsActivePort"));
        return await file.exists() ? (await file.text()).split("\n")[0] : undefined;
      }, `${options.name} DevTools port`, 60_000);
      browser.debugPort = Number(portText);
      browser.unregister = unregister;
      return browser;
    } catch (error) {
      await browser.stop();
      unregister();
      throw error;
    }
  }

  unregister?: () => void;

  async targets(): Promise<BrowserTarget[]> {
    return await (await fetch(`http://127.0.0.1:${this.debugPort}/json/list`)).json() as BrowserTarget[];
  }

  async open(url: string): Promise<BrowserTarget> {
    const response = await fetch(`http://127.0.0.1:${this.debugPort}/json/new?${encodeURI(url)}`, { method: "PUT" });
    if (!response.ok) throw new Error(`could not open ${url}: ${response.status}`);
    return await response.json() as BrowserTarget;
  }

  async close(target: BrowserTarget): Promise<void> {
    await fetch(`http://127.0.0.1:${this.debugPort}/json/close/${target.id}`);
  }

  /** Evaluates `expression` (a promise is awaited) in a target and returns its value. */
  async evaluate<T>(target: BrowserTarget, expression: string): Promise<T> {
    const cdp = await connectCdp(target.webSocketDebuggerUrl);
    try {
      const response = await cdp.call("Runtime.evaluate", { expression, returnByValue: true, awaitPromise: true });
      if (response.exceptionDetails) {
        throw new Error("evaluation failed: " + JSON.stringify(response.exceptionDetails.exception?.description ?? response.exceptionDetails.text));
      }
      return response.result?.value as T;
    } finally {
      cdp.socket.close();
    }
  }

  /**
   * Runs a function body in a target: `deepQuery(selector)` is defined, `return`
   * gives the result, and `await` works. Nothing leaks into the page's globals.
   */
  async run<T>(target: BrowserTarget, body: string): Promise<T> {
    return await this.evaluate<T>(target, `(async () => { ${DEEP_QUERY}\n${body}\n})()`);
  }

  /** Stops the browser and every process of its tree: SIGTERM, then SIGKILL for what is left after 10s. */
  stop(): Promise<void> {
    this.stopping ??= this.stopNow();
    return this.stopping;
  }

  private stopping: Promise<void> | undefined;

  private async stopNow(): Promise<void> {
    const alive = () => browserProcesses(this.groupId, this.profileDir);
    signalAll(alive(), "SIGTERM");
    const deadline = Date.now() + 10_000;
    while (alive().length > 0 && Date.now() < deadline) await Bun.sleep(100);
    // Repeat: a child that was starting up during the first sweep must go too.
    for (let round = 0; round < 5 && alive().length > 0; round += 1) {
      signalAll(alive(), "SIGKILL");
      await Bun.sleep(200);
    }
    await Promise.race([this.proc.exited, Bun.sleep(2_000)]);
    const left = alive();
    if (left.length > 0) throw new Error(`${this.name}: processes survived SIGKILL: ${left.join(", ")}`);
    // Only now is the browser dead; until then the synchronous exit sweep and shutdown() still know it.
    this.unregister?.();
  }
}

/** A new temp directory, removed on shutdown (unless CLOUD_CHROME_TEST_KEEP_SCRATCH=1). */
export async function scratchDirectory(): Promise<string> {
  const directory = await mkdtemp(join(tmpdir(), "cloud-chrome-sync-e2e-"));
  const keep = process.env.CLOUD_CHROME_TEST_KEEP_SCRATCH === "1";
  register({
    rank: 2,
    run: async () => { if (keep) console.log("scratch kept at " + directory); else await rm(directory, { recursive: true, force: true }); },
    sync: () => { if (!keep) rmSync(directory, { recursive: true, force: true }); },
  });
  return directory;
}

/** Seeds a profile's Preferences before the first start, so two installs name one synced profile. */
export async function seedProfilePreferences(profileDir: string, preferences: Record<string, unknown>): Promise<void> {
  await mkdir(join(profileDir, "Default"), { recursive: true });
  await writeFile(join(profileDir, "Default", "Preferences"), JSON.stringify(preferences));
}

/** The extension id Chromium gives an unpacked extension: the first 16 bytes of sha256(path), as a-p. */
export async function unpackedExtensionId(directory: string): Promise<string> {
  const digest = createHash("sha256").update(await realpath(directory)).digest().subarray(0, 16);
  return Array.from(digest, (byte) => String.fromCharCode(97 + (byte >> 4)) + String.fromCharCode(97 + (byte & 15))).join("");
}

/** Script text that finds an element through shadow roots, for evaluating inside WebUI pages. */
export const DEEP_QUERY = `function deepQuery(selector, root = document) {
  const found = root.querySelector(selector);
  if (found) return found;
  for (const element of root.querySelectorAll('*')) {
    if (element.shadowRoot) { const inner = deepQuery(selector, element.shadowRoot); if (inner) return inner; }
  }
  return null;
}`;

// --- One install: a built browser with its own user-data dir ---

export const EXTENSION_DIRECTORY = new URL("./sync-e2e-extension", import.meta.url).pathname;

/** Every user-selectable type the harness turns on (the settings keys, without "Synced"). */
export const SYNC_TYPES = ["bookmarks", "preferences", "passwords", "autofill", "themes", "typedUrls", "extensions",
  "readingList", "tabs", "savedTabGroups"] as const;

export interface InstallOptions {
  name: string;
  binary: string;
  directory: string;
  launcherOrigin: string;
  /** Names the profile's sync ID before the first start, so another install can share it. */
  profileSyncId?: string;
  /** Extra environment of the browser, for example the fake clock of {@link fakeClockEnvironment}. */
  env?: Record<string, string>;
  headless: boolean;
}

/**
 * Compiles the test-only clock shim (fake-time.c) into `directory` and returns the environment that
 * makes a browser's wall clock run `offsetSeconds` ahead (negative: behind). That is how a test gets
 * history that is days old through the browser's own history and sync code.
 */
export function fakeClockEnvironment(directory: string, offsetSeconds: number): Record<string, string> {
  const library = join(directory, "fake-time.so");
  const result = spawnSync("cc", ["-shared", "-fPIC", "-O2", "-o", library, new URL("./fake-time.c", import.meta.url).pathname, "-ldl"], { encoding: "utf8" });
  if (result.status !== 0) throw new Error("could not compile the fake clock: " + result.stderr);
  return { LD_PRELOAD: library, CC_FAKE_TIME_OFFSET_SECONDS: String(offsetSeconds) };
}

// Browser sign-in redirects to one fixed loopback port, so only one sign-in may run at a time.
let signInQueue: Promise<unknown> = Promise.resolve();

export class Install {
  private constructor(
    readonly name: string, readonly browser: TestBrowser, readonly settings: BrowserTarget,
    readonly probe: BrowserTarget, readonly internals: BrowserTarget, readonly origin: string,
  ) {}

  static async start(options: InstallOptions): Promise<Install> {
    const profileDir = join(options.directory, options.name);
    if (options.profileSyncId) {
      await seedProfilePreferences(profileDir, { cloud_chrome: { profile_sync_id: options.profileSyncId } });
    }
    const browser = await TestBrowser.launch({
      name: options.name, binary: options.binary, profileDir, headless: options.headless,
      ...(options.env === undefined ? {} : { env: options.env }),
      flags: [
        "--enable-cloud-browsing", `--cloudchromium-launcher-origin-for-testing=${options.launcherOrigin}`,
        "--host-resolver-rules=MAP *.sync.test 127.0.0.1",
        "--disable-features=DisableLoadExtensionCommandLineSwitch", `--load-extension=${EXTENSION_DIRECTORY}`,
      ],
    });
    const extensionId = await unpackedExtensionId(EXTENSION_DIRECTORY);
    const settings = await browser.open("chrome://settings/cloudAccount");
    const probe = await browser.open(`chrome-extension://${extensionId}/probe.html`);
    const internals = await browser.open("chrome://sync-internals/");
    const install = new Install(options.name, browser, settings, probe, internals, options.launcherOrigin);
    await waitFor(async () => await install.pageReady(), `${options.name} pages`, 30_000);
    return install;
  }

  private async pageReady(): Promise<boolean> {
    return await this.browser.run<boolean>(this.settings, "return !!deepQuery('settings-cloud-account-page')")
      && await this.browser.run<boolean>(this.probe, "return typeof chrome.bookmarks === 'object' && typeof chrome.readingList === 'object'")
      && await this.browser.run<boolean>(this.internals, "return !!(await import('./chrome_sync.js'))");
  }

  /** Signs the browser in to the account the way a person does: Settings, then the sign-in page. */
  async signIn(email: string, password: string, options: { expectSync?: boolean } = {}): Promise<void> {
    const run = signInQueue.then(async () => {
      await this.browser.run(this.settings, "chrome.send('cloudAccountSignIn'); return 1");
      const page = await waitFor<BrowserTarget | undefined>(async () =>
        (await this.browser.targets()).find((target) => target.url.startsWith(this.origin + "/auth/authorize")),
      `${this.name} sign-in page`, 30_000) as BrowserTarget;
      await approveSignIn(this.origin, page.url, email, password);
      await this.browser.close(page);
      await waitFor(async () => (await this.accountState()).linked, `${this.name} link`, 60_000);
    });
    signInQueue = run.catch(() => undefined);
    await run;
    if (options.expectSync === false) return;
    await waitFor(async () => await this.browser.run<boolean>(
      this.settings, "const c = deepQuery('settings-sync-controls'); return !!(c && c.syncPrefs)"), `${this.name} sync controls`, 30_000);
  }

  async accountState(): Promise<{
    signedIn: boolean; linked: boolean; email: string; message: string; linkError: string;
    accountProfiles: Array<{ profileSyncId: string; name: string }>;
    /** The profile's synced data was deleted from the account; it does not sync until sync is turned on again. */
    syncEnded: boolean;
  }> {
    return JSON.parse(await this.browser.run<string>(this.settings,
      "return JSON.stringify(deepQuery('settings-cloud-account-page').state_)"));
  }

  async syncPrefs(): Promise<Record<string, boolean>> {
    return JSON.parse(await this.browser.run<string>(this.settings,
      "return JSON.stringify(deepQuery('settings-sync-controls').syncPrefs)"));
  }

  /** "Manage what you sync": exactly these types on. */
  async selectTypes(types: readonly string[]): Promise<void> {
    await this.browser.run(this.settings, `
      const prefs = deepQuery('settings-sync-controls').syncPrefs;
      const config = {};
      for (const key of Object.keys(prefs)) if (key.endsWith('Synced')) config[key] = ${JSON.stringify(types)}.includes(key.slice(0, -6));
      config.syncAllDataTypes = false;
      chrome.send('SyncSetupSetDatatypes', ['types' + Math.random(), JSON.stringify(config)]);
      return 1;`);
    await waitFor(async () => {
      const prefs = await this.syncPrefs();
      return types.every((type) => prefs[type + "Synced"] === true);
    }, `${this.name} types selected`, 20_000);
  }

  /** "Encrypt synced data with your own passphrase". */
  async setPassphrase(passphrase: string): Promise<void> {
    await this.browser.run(this.settings,
      `chrome.send('SyncSetupSetEncryptionPassphrase', ['enc' + Math.random(), ${JSON.stringify(passphrase)}]); return 1`);
    await waitFor(async () => (await this.syncPrefs()).encryptAllData === true, `${this.name} passphrase set`, 30_000);
  }

  /** The prompt shown on a second device that must enter the passphrase. */
  async enterPassphrase(passphrase: string): Promise<void> {
    await this.browser.run(this.settings, `
      const input = deepQuery('#existingPassphraseInput');
      if (!input) throw new Error('the existing passphrase prompt is not shown');
      const inner = input.shadowRoot.querySelector('input');
      inner.value = ${JSON.stringify(passphrase)};
      inner.dispatchEvent(new Event('input', { bubbles: true, composed: true }));
      await new Promise((resolve) => setTimeout(resolve, 300));
      deepQuery('#submitExistingPassphrase').click();
      return 1`);
  }

  /** Asks the sync engine for updates now; there is no push without Google's messaging service. */
  async refresh(): Promise<void> {
    await this.browser.run(this.internals, "chrome.send('triggerRefresh'); return 1");
  }

  /** Polls `check`, refreshing from the server before each try, until it holds or the time is up. */
  async eventually<T>(description: string, check: () => Promise<T | false | undefined>, timeoutMs = 60_000): Promise<T> {
    return await waitFor(async () => {
      await this.refresh();
      await Bun.sleep(700);
      return await check();
    }, `${this.name}: ${description}`, timeoutMs) as T;
  }

  async transportState(): Promise<string> {
    const text = await this.browser.run<string>(this.internals, "return document.body.innerText");
    return /Transport State\t(.+)/.exec(text)?.[1] ?? "unknown";
  }

  async syncedEntityCounts(): Promise<Record<string, number>> {
    return JSON.parse(await this.browser.run<string>(this.internals, `
      const m = await import('./chrome_sync.js');
      const nodes = await new Promise((resolve) => m.getAllNodes(resolve));
      return JSON.stringify(Object.fromEntries(nodes.map((entry) => [entry.type, entry.nodes.length])));`));
  }

  // Bookmarks, in the bookmark bar (the synced tree).
  /** `parentId` '5' is the account's bookmark bar (the synced tree), '1' the device's own. */
  async addBookmark(title: string, url: string, parentId = "5"): Promise<string> {
    return await this.browser.run<string>(this.probe,
      `return (await chrome.bookmarks.create({ parentId: ${JSON.stringify(parentId)}, title: ${JSON.stringify(title)}, url: ${JSON.stringify(url)} })).id`);
  }
  /** The id of the account's bookmark bar (the node that syncs), or undefined while the account has none. */
  async accountBookmarkBar(): Promise<string | undefined> {
    return await this.browser.run<string | undefined>(this.probe, `
      const nodes = [];
      const walk = (node) => { nodes.push(node); for (const child of node.children ?? []) walk(child); };
      for (const root of await chrome.bookmarks.getTree()) walk(root);
      const bar = nodes.find((node) => node.folderType === 'bookmarks-bar' && node.syncing === true);
      return bar ? bar.id : undefined;`);
  }
  async removeBookmark(id: string): Promise<void> {
    await this.browser.run(this.probe, `await chrome.bookmarks.remove(${JSON.stringify(id)}); return 1`);
  }
  async bookmarks(): Promise<string[]> {
    return JSON.parse(await this.browser.run<string>(this.probe,
      "return JSON.stringify((await chrome.bookmarks.search({})).filter((b) => b.url).map((b) => b.title + ' | ' + b.url))"));
  }

  // Reading list.
  async addReadingListEntry(title: string, url: string): Promise<void> {
    await this.browser.run(this.probe,
      `await chrome.readingList.addEntry({ title: ${JSON.stringify(title)}, url: ${JSON.stringify(url)}, hasBeenRead: false }); return 1`);
  }
  async readingList(): Promise<string[]> {
    return JSON.parse(await this.browser.run<string>(this.probe,
      "return JSON.stringify((await chrome.readingList.query({})).map((e) => e.title + ' | ' + e.url))"));
  }

  // Open tabs, and history (every page visited is history).
  async openTab(url: string): Promise<BrowserTarget> {
    return await this.browser.open(url);
  }
  /** "Tabs from other devices": the tabs of the account's other devices. */
  async foreignTabs(): Promise<string[]> {
    return JSON.parse(await this.browser.run<string>(this.probe, `
      const devices = await chrome.sessions.getDevices();
      return JSON.stringify(devices.flatMap((d) => d.sessions.flatMap((s) => s.window.tabs ?? [])).map((t) => t.title + ' | ' + t.url));`));
  }
  /** chrome.history.getVisits for one URL, as JSON text ("[]" when there are none). */
  async visitsOf(url: string): Promise<string> {
    return await this.browser.run<string>(this.probe, `return JSON.stringify(await chrome.history.getVisits({ url: ${JSON.stringify(url)} }))`);
  }
  async history(): Promise<string[]> {
    return JSON.parse(await this.browser.run<string>(this.probe,
      "return JSON.stringify((await chrome.history.search({ text: '', maxResults: 200, startTime: 0 })).map((h) => h.title + ' | ' + h.url))"));
  }

  /**
   * Removes one page through chrome://history ("Remove from history" in the entry's menu). That is
   * BrowsingHistoryService::RemoveVisits, which sends a global_id directive; chrome.history.deleteUrl
   * is a different path (a url directive) and is not what a person's click does.
   */
  async removeFromHistoryPage(url: string, search: string): Promise<void> {
    const page = await this.browser.open("chrome://history/?q=" + encodeURIComponent(search));
    // No timers inside the page: a background tab throttles them. Each step is polled from here.
    const click = (body: string) => this.browser.run<boolean>(page, body);
    try {
      await waitFor(() => click(`
        const hits = [];
        const walk = (root) => { for (const e of root.querySelectorAll('*')) { if (e.localName === 'history-item') hits.push(e); if (e.shadowRoot) walk(e.shadowRoot); } };
        walk(document);
        const item = hits.find((entry) => entry.item && entry.item.url === ${JSON.stringify(url)});
        const button = item && item.shadowRoot.querySelector('#menuButton');
        if (!button) return false;
        button.click();
        return true`), `${this.name} history entry for ${url}`, 30_000);
      await waitFor(() => click(`
        const button = deepQuery('#menuRemoveButton');
        if (!button || !button.checkVisibility()) return false;
        button.click();
        return true`), `${this.name} "Remove from history" menu item`, 15_000);
      await Bun.sleep(1000);
    } finally {
      await this.browser.close(page);
    }
  }

  /**
   * Opens the account section of Settings in a new tab with the page's console watched from before it
   * loads (uncaught exceptions, console.error and assert, errors the browser reports for the page) and
   * runs `steps` on it. Returns what the page reported while `steps` ran.
   */
  async withAccountPage(steps: (run: (body: string) => Promise<any>, shot: (name: string) => Promise<void>) => Promise<void>): Promise<string[]> {
    const target = await this.browser.open("about:blank");
    const cdp = await connectCdp(target.webSocketDebuggerUrl);
    const errors: string[] = [];
    cdp.onEvent((method, params) => {
      if (method === "Runtime.exceptionThrown") {
        const details = params.exceptionDetails ?? {};
        errors.push("exception: " + (details.exception?.description ?? details.text) + " at " + (details.url ?? "") + ":" + details.lineNumber);
      } else if (method === "Runtime.consoleAPICalled" && (params.type === "error" || params.type === "assert")) {
        errors.push("console." + params.type + ": " + (params.args ?? []).map((arg: any) => arg.value ?? arg.description ?? "").join(" "));
      } else if (method === "Log.entryAdded" && params.entry?.level === "error") {
        errors.push("log: " + params.entry.text + " " + (params.entry.url ?? ""));
      }
    });
    try {
      for (const domain of ["Runtime", "Log", "Page"]) await cdp.call(domain + ".enable");
      await cdp.call("Page.navigate", { url: "chrome://settings/cloudAccount" });
      const run = async (body: string) => {
        const response = await cdp.call("Runtime.evaluate", {
          expression: `(async () => { ${DEEP_QUERY}\n${body}\n})()`, returnByValue: true, awaitPromise: true,
        });
        if (response.exceptionDetails) throw new Error("evaluation failed: " + JSON.stringify(response.exceptionDetails.exception?.description ?? response.exceptionDetails.text));
        return response.result?.value;
      };
      await waitFor(async () => await run("return !!deepQuery('settings-cloud-account-page')?.state_"), `${this.name} account page`, 30_000);
      // CLOUD_CHROME_TEST_EVIDENCE: a directory that gets a screenshot of the steps that ask for one.
      const shot = async (name: string) => {
        const directory = process.env.CLOUD_CHROME_TEST_EVIDENCE;
        if (!directory) return;
        await mkdir(directory, { recursive: true });
        const image = await cdp.call("Page.captureScreenshot", { format: "png" });
        await writeFile(join(directory, `${this.name}-${name}.png`), Buffer.from(image.data, "base64"));
      };
      await steps(run, shot);
      return errors;
    } finally {
      cdp.socket.close();
      await this.browser.close(target);
    }
  }

  /** "Turn on sync" in the account section, shown for a profile whose synced data was deleted. */
  async turnOnProfileSync(): Promise<void> {
    await this.browser.run(this.settings, "deepQuery('#turnOnProfileSync').click(); return 1");
    await waitFor(async () => !(await this.accountState()).syncEnded, `${this.name} sync turned on again`, 30_000);
    await waitFor(async () => await this.browser.run<boolean>(
      this.settings, "const c = deepQuery('settings-sync-controls'); return !!(c && c.syncPrefs)"), `${this.name} sync controls`, 60_000);
  }

  /** The text the account section shows for the "Show this profile on my other devices" switch. */
  async profileSyncSwitchText(): Promise<{ label: string; subLabel: string }> {
    return JSON.parse(await this.browser.run<string>(this.settings, `
      const toggle = deepQuery('#profileSync');
      return JSON.stringify({ label: toggle.label, subLabel: toggle.subLabel });`));
  }

  /**
   * "Delete this profile's synced data" the way a person does it: the button in the account section,
   * the confirmation dialog, "Delete from account". With `confirm` false the dialog is cancelled
   * instead. Returns the page's console errors.
   */
  async deleteProfileData(options: { confirm: boolean }): Promise<string[]> {
    return await this.withAccountPage(async (run, shot) => {
      await waitFor(() => run("const b = deepQuery('#deleteProfileData'); return !!b && b.checkVisibility()"), `${this.name} delete button`, 30_000);
      await shot("1-account-section");
      await run("deepQuery('#deleteProfileData').click(); return 1");
      await waitFor(() => run("const d = deepQuery('#deleteProfileDataDialog'); return !!d && d.open && !!deepQuery('#deleteProfileDataBody')"), `${this.name} confirmation`, 15_000);
      await shot(options.confirm ? "2-confirmation" : "2-confirmation-to-cancel");
      if (!options.confirm) {
        await run("deepQuery('#cancelDeleteProfileData').click(); return 1");
        await waitFor(() => run("return !deepQuery('#deleteProfileDataDialog')"), `${this.name} dialog closed`, 15_000);
        return;
      }
      await run("deepQuery('#confirmDeleteProfileData').click(); return 1");
      await waitFor(() => run("return !!deepQuery('#deleteProfileDataDone')"), `${this.name} deletion confirmed on the page`, 60_000);
      await waitFor(() => run("return !deepQuery('#deleteProfileDataDialog')"), `${this.name} dialog closed`, 15_000);
      await shot("3-after-deletion");
    });
  }

  /**
   * "Clear browsing data" the way a person does it: chrome://settings/clearBrowserData, pick the time
   * range chip, tick exactly the data types asked for, press "Delete data". That is
   * BrowsingDataRemover with the chosen range, not chrome.browsingData.
   * `timePeriod` is the TimePeriod enum: 0 last hour, 1 last day, 2 last week, 3 last four weeks,
   * 4 all time, 6 last fifteen minutes.
   */
  async clearBrowsingData(options: { timePeriod: number; history: boolean }): Promise<void> {
    const page = await this.browser.open("chrome://settings/clearBrowserData");
    const step = (body: string) => this.browser.run<boolean>(page, body);
    try {
      await waitFor(() => step(`
        const dialog = deepQuery('settings-clear-browsing-data-dialog');
        const button = dialog?.shadowRoot?.querySelector('#deleteButton');
        return !!button && button.checkVisibility() && !!dialog.shadowRoot.querySelector('settings-clear-browsing-data-time-picker');`),
      `${this.name} clear browsing data dialog`, 30_000);
      // The time range: a chip, or an entry of the "More" menu.
      await waitFor(() => step(`
        const dialog = deepQuery('settings-clear-browsing-data-dialog');
        const picker = dialog.shadowRoot.querySelector('settings-clear-browsing-data-time-picker');
        const value = ${JSON.stringify(String(options.timePeriod))};
        const chip = picker.shadowRoot.querySelector('cr-chip[data-time-period="' + value + '"]');
        if (chip) { if (!chip.hasAttribute('selected')) chip.click(); return chip.hasAttribute('selected') || true; }
        const entry = picker.shadowRoot.querySelector('button.dropdown-item[data-time-period="' + value + '"]');
        if (!entry) {
          // Open the "More" menu once; it renders lazily, so the entry shows up on a later try.
          if (!picker.shadowRoot.querySelector('cr-action-menu')) picker.shadowRoot.querySelector('#moreButton').click();
          return false;
        }
        entry.click();
        return true`), `${this.name} time range ${options.timePeriod}`, 15_000);
      await waitFor(() => step(`
        const dialog = deepQuery('settings-clear-browsing-data-dialog');
        const picker = dialog.shadowRoot.querySelector('settings-clear-browsing-data-time-picker');
        return picker.getSelectedTimePeriod() === ${options.timePeriod}`), `${this.name} time range selected`, 10_000);
      // Only the wanted data types: the checkboxes live in the dialog and in its "more options" list.
      await step(`
        const dialog = deepQuery('settings-clear-browsing-data-dialog');
        const more = dialog?.shadowRoot?.querySelector('#showMoreButton');
        if (more && more.checkVisibility() && !dialog?.shadowRoot?.querySelector('#moreOptionsList')?.checkVisibility()) more.click();
        return true`);
      await waitFor(() => step(`
        const dialog = deepQuery('settings-clear-browsing-data-dialog');
        const boxes = [...dialog.shadowRoot.querySelectorAll('settings-checkbox[no-set-pref]')];
        if (boxes.length === 0) return false;
        for (const box of boxes) {
          const want = box.prefKey === 'browser.clear_data.browsing_history' ? ${options.history} : false;
          if (box.checked !== want) box.shadowRoot.querySelector('cr-checkbox').click();
        }
        return boxes.every((box) => box.checked === (box.prefKey === 'browser.clear_data.browsing_history' ? ${options.history} : false))`),
      `${this.name} data types`, 15_000);
      await step(`
        const dialog = deepQuery('settings-clear-browsing-data-dialog');
        dialog.shadowRoot.querySelector('#deleteButton').click();
        return true`);
      await waitFor(() => step(`
        const dialog = deepQuery('settings-clear-browsing-data-dialog');
        return !dialog || !dialog?.shadowRoot?.querySelector('#deleteBrowsingDataDialog')?.open`), `${this.name} deletion done`, 30_000);
      await Bun.sleep(500);
    } finally {
      await this.browser.close(page);
    }
  }

  // Autofill addresses, through the Settings page's own autofill API.
  async addAddress(fields: Record<string, string>): Promise<void> {
    await this.browser.run(this.settings, `
      chrome.autofillPrivate.saveAddress({ fields: ${JSON.stringify(Object.entries(fields).map(([type, value]) => ({ type, value })))} });
      return 1`);
  }
  /** Saved addresses as their street line plus city. */
  async addresses(): Promise<string[]> {
    return JSON.parse(await this.browser.run<string>(this.settings, `
      const list = await new Promise((resolve) => chrome.autofillPrivate.getAddressList(resolve));
      return JSON.stringify(list.map((entry) => ['ADDRESS_HOME_STREET_ADDRESS', 'ADDRESS_HOME_CITY'].map((type) => entry.fields.find((f) => f.type === type)?.value ?? '').join(', ')));`));
  }

  // A synced preference: the Home button.
  async homeButton(): Promise<boolean> {
    return await this.browser.run<boolean>(this.settings,
      "return (await new Promise((r) => chrome.settingsPrivate.getPref('browser.show_home_button', r))).value");
  }
  async setHomeButton(show: boolean): Promise<void> {
    await this.browser.run(this.settings,
      `await new Promise((r) => chrome.settingsPrivate.setPref('browser.show_home_button', ${show}, '', r)); return 1`);
  }

  // Passwords, through the password manager page.
  private passwordPage?: BrowserTarget;
  private async passwords_(): Promise<BrowserTarget> {
    if (!this.passwordPage) {
      this.passwordPage = await this.browser.open("chrome://password-manager/passwords");
      await waitFor(async () => await this.browser.run<boolean>(this.passwordPage!, "return typeof chrome.passwordsPrivate === 'object'"),
        `${this.name} password manager`, 20_000);
    }
    return this.passwordPage;
  }
  async addPassword(url: string, username: string, password: string): Promise<void> {
    const page = await this.passwords_();
    await this.browser.run(page, `await chrome.passwordsPrivate.addPassword({ url: ${JSON.stringify(url)}, username: ${JSON.stringify(username)},
      password: ${JSON.stringify(password)}, note: '', useAccountStore: true }); return 1`);
  }
  /** Saved passwords as `username @ site`, with the plaintext when it can be read. */
  async passwords(): Promise<Array<{ label: string; password: string }>> {
    const page = await this.passwords_();
    return JSON.parse(await this.browser.run<string>(page, `
      const list = await chrome.passwordsPrivate.getSavedPasswordList();
      const out = [];
      for (const entry of list) {
        let password = '';
        try { password = await chrome.passwordsPrivate.requestPlaintextPassword(entry.id, 'VIEW'); } catch (e) { password = '(unreadable)'; }
        out.push({ label: entry.username + ' @ ' + entry.affiliatedDomains[0].name, password });
      }
      return JSON.stringify(out);`));
  }

  async stop(): Promise<void> {
    await this.browser.stop();
  }
}
