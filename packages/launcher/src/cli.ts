// CloudChromium launcher CLI: sign in, start your cloud sandbox, reach the worker.
//
//   bun packages/launcher/src/cli.ts login   [--launcher URL] [--email E --password-file F]
//   bun packages/launcher/src/cli.ts sandbox [--no-wait]
//   bun packages/launcher/src/cli.ts spaces
//   bun packages/launcher/src/cli.ts logout
//
// Without --email, login opens the loopback sign-in the desktop app uses:
// it prints a URL to open in a browser and waits on 127.0.0.1:49152.
// The session is saved to $CLOUDCHROMIUM_SESSION_FILE or
// ~/.config/cloudchromium/session.json with mode 600.
import { chmod, mkdir, readFile, rm, writeFile } from "node:fs/promises";
import { dirname, join } from "node:path";
import { homedir } from "node:os";

const DEFAULT_LAUNCHER = "https://cloudchromium.w3dev.app";
const REDIRECT = "http://127.0.0.1:49152/callback";

interface Saved {
  launcher: string;
  sessionId: string;
  subjectId: string;
  expiresAtMs: number;
  workerOrigin?: string;
}

const sessionFile = process.env.CLOUDCHROMIUM_SESSION_FILE ?? join(homedir(), ".config", "cloudchromium", "session.json");
const [command, ...rest] = process.argv.slice(2);
const flags = new Map<string, string>();
for (let index = 0; index < rest.length; index += 1) {
  const name = rest[index]!;
  if (name === "--no-wait") flags.set(name, "1");
  else flags.set(name, rest[++index] ?? "");
}

async function post(url: string, body: unknown, headers: Record<string, string> = {}): Promise<Response> {
  return fetch(url, {
    method: "POST",
    headers: { "content-type": "application/json", ...headers },
    body: JSON.stringify(body),
    signal: AbortSignal.timeout(30_000)
  });
}

async function expectJson(response: Response, what: string): Promise<any> {
  const text = await response.text();
  if (!response.ok) {
    throw new Error(what + " failed: " + response.status + " " + text.slice(0, 300));
  }
  return JSON.parse(text);
}

async function load(): Promise<Saved> {
  const saved = JSON.parse(await readFile(sessionFile, "utf8").catch(() => {
    throw new Error("Not signed in. Run: cli.ts login");
  })) as Saved;
  if (saved.expiresAtMs <= Date.now()) {
    throw new Error("Session expired. Run: cli.ts login");
  }
  return saved;
}

async function save(saved: Saved): Promise<void> {
  await mkdir(dirname(sessionFile), { recursive: true, mode: 0o700 });
  await writeFile(sessionFile, JSON.stringify(saved, null, 2), { mode: 0o600 });
  await chmod(sessionFile, 0o600);
}

/** Approve the flow the way the browser page does, for headless tests. */
async function approveWithPassword(launcher: string, authorizationUrl: string, email: string, password: string): Promise<URL> {
  const origin = { origin: launcher };
  const signIn = await post(launcher + "/auth/api/sign-in/email", { email, password }, origin);
  await expectJson(signIn, "sign-in");
  const cookie = signIn.headers.getSetCookie().map((value) => value.split(";")[0]).join("; ");
  const flow = new URL(authorizationUrl).searchParams.get("flow");
  const decision = await expectJson(await post(launcher + "/auth/authorize", { flow, decision: "allow" }, { ...origin, cookie }), "approve");
  return new URL(decision.redirectTo);
}

/** Wait for the browser to hit the loopback callback. */
async function loopbackCallback(): Promise<URL> {
  const { promise, resolve } = Promise.withResolvers<URL>();
  const server = Bun.serve({
    hostname: "127.0.0.1",
    port: 49152,
    fetch(request) {
      const url = new URL(request.url);
      if (url.pathname !== "/callback") return new Response("Not found", { status: 404 });
      resolve(url);
      return new Response("Signed in to CloudChromium. You can close this tab.", { headers: { "content-type": "text/plain" } });
    }
  });
  try {
    return await promise;
  } finally {
    setTimeout(() => void server.stop(), 500);
  }
}

async function login(): Promise<void> {
  const launcher = new URL(flags.get("--launcher") ?? process.env.CLOUDCHROMIUM_LAUNCHER ?? DEFAULT_LAUNCHER).origin;
  const start = await expectJson(await post(launcher + "/api/product/login/start", { redirectUri: REDIRECT }), "login/start");
  let callback: URL;
  const email = flags.get("--email");
  if (email !== undefined) {
    const passwordFile = flags.get("--password-file");
    if (!passwordFile) throw new Error("--email needs --password-file");
    callback = await approveWithPassword(launcher, start.authorizationUrl, email, (await readFile(passwordFile, "utf8")).trim());
  } else {
    console.log("Open this URL to sign in:\n  " + start.authorizationUrl);
    callback = await loopbackCallback();
  }
  if (callback.searchParams.get("state") !== start.state) throw new Error("state mismatch");
  if (callback.searchParams.get("error")) throw new Error("sign-in " + callback.searchParams.get("error"));
  const session = await expectJson(await post(launcher + "/api/product/login/complete", {
    flowId: start.flowId, state: start.state, redirectUri: REDIRECT, code: callback.searchParams.get("code")
  }), "login/complete");
  await save({ launcher, sessionId: session.sessionId, subjectId: session.subjectId, expiresAtMs: session.expiresAtMs });
  console.log(JSON.stringify({ signedIn: true, subjectId: session.subjectId, expiresAt: new Date(session.expiresAtMs).toISOString() }));
}

async function sandbox(): Promise<void> {
  const saved = await load();
  const started = Date.now();
  let lastPhase = "";
  for (;;) {
    const response = await fetch(saved.launcher + "/api/sandbox", {
      method: "POST", headers: { authorization: "Bearer " + saved.sessionId }, signal: AbortSignal.timeout(30_000)
    });
    const status = await response.json() as any;
    const seconds = ((Date.now() - started) / 1000).toFixed(1);
    if (status.state === "running") {
      await save({ ...saved, workerOrigin: status.workerOrigin });
      console.log(JSON.stringify({ state: "running", workerOrigin: status.workerOrigin, seconds: Number(seconds) }));
      return;
    }
    if (status.state !== "starting" || flags.has("--no-wait")) {
      console.log(JSON.stringify({ ...status, httpStatus: response.status, seconds: Number(seconds) }));
      if (status.state !== "starting") process.exitCode = 1;
      return;
    }
    if (status.phase !== lastPhase) {
      console.log(JSON.stringify({ state: "starting", phase: status.phase, seconds: Number(seconds) }));
      lastPhase = status.phase;
    }
    await Bun.sleep(Math.min(5, Math.max(1, status.retryAfterSeconds ?? 2)) * 1000);
  }
}

async function spaces(): Promise<void> {
  const saved = await load();
  if (!saved.workerOrigin) throw new Error("No worker yet. Run: cli.ts sandbox");
  const response = await fetch(saved.workerOrigin + "/product/spaces", {
    headers: { authorization: "Bearer " + saved.sessionId }, signal: AbortSignal.timeout(20_000)
  });
  console.log(JSON.stringify({ httpStatus: response.status, body: await response.json().catch(() => null) }));
}

async function logout(): Promise<void> {
  const saved = await load().catch(() => undefined);
  if (saved !== undefined) {
    const response = await fetch(saved.launcher + "/api/product/logout", {
      method: "POST", headers: { authorization: "Bearer " + saved.sessionId }
    });
    console.log(JSON.stringify({ loggedOut: response.ok }));
  }
  await rm(sessionFile, { force: true });
}

const commands: Record<string, () => Promise<void>> = { login, sandbox, spaces, logout };
const run = command === undefined ? undefined : commands[command];
if (run === undefined) {
  console.error("usage: cli.ts login|sandbox|spaces|logout");
  process.exit(2);
}
await run().catch((error) => {
  console.error(error instanceof Error ? error.message : String(error));
  process.exit(1);
});
