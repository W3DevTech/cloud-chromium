// A whole cloud on loopback: the real launcher handler, a stand-in boat.dev
// that runs the worker as a local process, and switches for the ways a cloud
// misbehaves. Nothing here reaches boat.dev.
//
//   CLOUD_CHROME_TEST_CHROME_BINARY=... bun tests/fixtures/local-cloud.ts
//
// prints the launcher origin (give it to the browser as
// --cloudchromium-launcher-origin-for-testing) and a control URL. Switches:
//
//   curl -X POST <control>/switches -d '{"asleepMs":40000}'
//     asleepMs     how long a sandbox takes to boot or resume
//     slowMs       delay before every launcher answer to the browser
//     fail         {"status":502,"count":3}: plain errors from the launcher
//     busy         answer /api/sandbox with 503 {"state":"busy"} this many times
//     drop         close this many connections without an answer
//     unreachable  true stops listening, false listens again
//   curl -X POST <control>/sleep          stop the sandboxes (as after idling)
//   curl -X POST <control>/kill-worker    kill the worker process, sandbox still "running"
//
// The worker entry refuses to run as root, so as root (CI containers) this runs
// the same server through serve-entry.ts without the Chromium sandbox.
import { mkdir, mkdtemp, rm, writeFile, chmod } from "node:fs/promises";
import { createServer, type IncomingMessage, type Server, type ServerResponse } from "node:http";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { memoryAdapter } from "../../packages/launcher/node_modules/better-auth/dist/adapters/memory-adapter/index.mjs";
import {
  BetterAuthLoginProvider, createProductAuthRoutes, createProductBetterAuth, MemoryProductSessionStore
} from "../../packages/auth/src";
import {
  createLauncherHandler, installKey, Launcher, MemoryInstallRegistry, MemorySandboxRegistry,
  type BoatApi, type BoatCommand, type BoatSandbox
} from "../../packages/launcher/src";

const REPOSITORY = new URL("../..", import.meta.url).pathname;

export interface CloudSwitches {
  asleepMs: number;
  slowMs: number;
  fail?: { status: number; count: number };
  busy: number;
  drop: number;
  unreachable: boolean;
}

interface Sandbox {
  id: string;
  directory: string;
  port: number;
  state: "provisioning" | "running" | "archived";
  readyAtMs: number;
  worker?: ReturnType<typeof Bun.spawn>;
  principal?: string;
}

/** A killed process has a signal and no exit code. */
function alive(worker: Sandbox["worker"]): boolean {
  return worker !== undefined && worker.exitCode === null && worker.signalCode === null;
}

class LocalBoat implements BoatApi {
  readonly sandboxes = new Map<string, Sandbox>();
  private count = 0;

  constructor(
    private readonly root: string, private readonly chromeBinary: string,
    private readonly switches: CloudSwitches
  ) {}

  async create(): Promise<BoatSandbox> {
    const id = "bx_local" + String(++this.count).padStart(4, "0");
    const directory = join(this.root, id);
    await mkdir(join(directory, "profiles"), { recursive: true, mode: 0o700 });
    this.sandboxes.set(id, {
      id, directory, port: await freePort(), state: "provisioning",
      readyAtMs: Date.now() + this.switches.asleepMs
    });
    return { id, state: "provisioning" };
  }

  async get(id: string): Promise<BoatSandbox | undefined> {
    const sandbox = this.sandboxes.get(id);
    if (sandbox === undefined) return undefined;
    if (sandbox.state === "provisioning" && Date.now() >= sandbox.readyAtMs) sandbox.state = "running";
    return { id, state: sandbox.state };
  }

  async resume(id: string): Promise<void> {
    const sandbox = this.require(id);
    sandbox.state = "provisioning";
    sandbox.readyAtMs = Date.now() + this.switches.asleepMs;
  }

  async stop(id: string): Promise<void> {
    const sandbox = this.require(id);
    await this.stopWorker(sandbox, "SIGTERM");
    sandbox.state = "archived";
  }

  async delete(id: string): Promise<void> {
    const sandbox = this.sandboxes.get(id);
    if (sandbox !== undefined) await this.stopWorker(sandbox, "SIGTERM");
    this.sandboxes.delete(id);
  }

  async host(id: string): Promise<string> {
    return "http://127.0.0.1:" + this.require(id).port;
  }

  /** What start-worker.sh does with the variables the launcher passes. */
  async run(id: string, command: BoatCommand): Promise<void> {
    const sandbox = this.require(id);
    const env = command.env!;
    const principal = env.CLOUD_CHROME_PRINCIPAL_ID!;
    if (alive(sandbox.worker)) {
      if (sandbox.principal === principal) return;
      await this.stopWorker(sandbox, "SIGTERM");
    }
    const secret = async (name: string, value: string) => {
      const path = join(sandbox.directory, name);
      await writeFile(path, value, { mode: 0o600 });
      await chmod(path, 0o600);
      return path;
    };
    await mkdir(join(sandbox.directory, "bridge"), { recursive: true, mode: 0o700 });
    const root = process.getuid?.() === 0;
    const token = Buffer.from(crypto.getRandomValues(new Uint8Array(32))).toString("base64url");
    sandbox.principal = principal;
    sandbox.worker = Bun.spawn([process.execPath,
      root ? "services/control-plane/src/serve-entry.ts" : "infra/boat/worker-entry.ts"], {
      cwd: REPOSITORY,
      env: {
        PATH: process.env.PATH ?? "",
        HOME: sandbox.directory,
        ...(root ? {
          CLOUD_CHROME_AUTH_TOKEN: token, CLOUD_CHROME_RUNTIME: "chromium", CLOUD_CHROME_HEADLESS: "true",
          CLOUD_CHROME_NO_SANDBOX: "true", CLOUD_CHROME_CONTROL_HOST: "127.0.0.1",
          CLOUD_CHROME_WORKER_LOCATION: "cloud"
        } : { CLOUD_CHROME_AUTH_TOKEN_FILE: await secret("operator-token", token) }),
        CLOUD_CHROME_LAUNCHER_ORIGIN: env.CLOUD_CHROME_LAUNCHER_ORIGIN!,
        CLOUD_CHROME_SANDBOX_ID: id,
        CLOUD_CHROME_SANDBOX_SECRET_FILE: await secret("sandbox-secret", env.CLOUD_CHROME_SANDBOX_SECRET!),
        CLOUD_CHROME_PRINCIPAL_ID: principal,
        ...(env.CLOUD_CHROME_PREVIOUS_PRINCIPAL_ID === undefined ? {}
          : { CLOUD_CHROME_PREVIOUS_PRINCIPAL_ID: env.CLOUD_CHROME_PREVIOUS_PRINCIPAL_ID }),
        CLOUD_CHROME_NATIVE_BRIDGE_TOKEN_FILE:
          await secret("bridge/native-bridge.token", env.CLOUD_CHROME_BRIDGE_VALUE!),
        CLOUD_CHROME_CONTROL_PORT: String(sandbox.port),
        CLOUD_CHROME_CHROME_BINARY: this.chromeBinary,
        CLOUD_CHROME_STATE_PATH: join(sandbox.directory, "state.json"),
        CLOUD_CHROME_USER_DATA_ROOT: join(sandbox.directory, "profiles")
      },
      stdout: Bun.file(join(sandbox.directory, "worker.log")),
      stderr: Bun.file(join(sandbox.directory, "worker-errors.log"))
    });
  }

  async stopWorker(sandbox: Sandbox, signal: "SIGTERM" | "SIGKILL"): Promise<void> {
    const worker = sandbox.worker;
    if (worker === undefined || !alive(worker)) return;
    worker.kill(signal);
    const forced = setTimeout(() => worker.kill("SIGKILL"), 15_000);
    await worker.exited;
    clearTimeout(forced);
  }

  private require(id: string): Sandbox {
    const sandbox = this.sandboxes.get(id);
    if (sandbox === undefined) throw new Error("unknown sandbox " + id);
    return sandbox;
  }
}

export async function startLocalCloud(options: {
  chromeBinary: string; port?: number; switches?: Partial<CloudSwitches>;
}) {
  const directory = await mkdtemp(join(tmpdir(), "cloudchromium-local-cloud-"));
  const switches: CloudSwitches = { asleepMs: 0, slowMs: 0, busy: 0, drop: 0, unreachable: false, ...options.switches };
  const port = options.port ?? await freePort();
  const origin = "http://127.0.0.1:" + port;
  const boat = new LocalBoat(directory, options.chromeBinary, switches);
  const auth = createProductBetterAuth({
    publicOrigin: origin, secret: "local-cloud-auth-secret-of-32-characters", signUpAllowlist: ["*"],
    database: memoryAdapter({ user: [], session: [], account: [], verification: [] })
  });
  const provider = new BetterAuthLoginProvider({ publicOrigin: origin, sessions: new MemoryProductSessionStore() });
  const registry = new MemorySandboxRegistry();
  const installs = new MemoryInstallRegistry();
  const launcher = new Launcher({
    registry, boat, launcherSecret: "local-cloud-launcher-secret-of-32-chars", launcherOrigin: origin,
    goldenSnapshot: "local"
  });
  const handle = createLauncherHandler({
    provider, launcher, installs, cronSecret: "local-cloud-cron-secret",
    authRoutes: createProductAuthRoutes({ auth, provider, publicOrigin: origin, signUpOpen: true })
  });
  // Installs start approved here; the real launcher has an operator approve them.
  const approving = async (request: Request): Promise<Response> => {
    const response = await handle(request) ?? new Response("Not found", { status: 404 });
    if (new URL(request.url).pathname === "/api/installs" && response.status === 201) {
      const body = await response.clone().json() as { installId: string };
      await registry.approve(installKey(body.installId), Date.now());
    }
    return response;
  };

  async function answer(incoming: IncomingMessage, outgoing: ServerResponse): Promise<void> {
    const url = new URL(incoming.url ?? "/", origin);
    // The deployed site serves each route with a trailing slash, as the browser asks.
    url.pathname = url.pathname.replace(/(?<=.)\/$/, "");
    // Workers' own calls are never disturbed; the switches are about the browser's.
    const worker = url.pathname === "/api/sessions/introspect" || url.pathname === "/api/sandboxes/heartbeat";
    const chunks: Buffer[] = [];
    for await (const chunk of incoming) chunks.push(chunk as Buffer);
    if (!worker) {
      if (switches.slowMs > 0) await Bun.sleep(switches.slowMs);
      if (switches.drop > 0) {
        switches.drop -= 1;
        incoming.socket.destroy();
        return;
      }
      if (switches.fail !== undefined && switches.fail.count > 0) {
        switches.fail.count -= 1;
        outgoing.writeHead(switches.fail.status, { "content-type": "text/plain" }).end("Bad gateway");
        return;
      }
      if (switches.busy > 0 && url.pathname === "/api/sandbox") {
        switches.busy -= 1;
        outgoing.writeHead(503, { "content-type": "application/json", "retry-after": "1" })
          .end(JSON.stringify({ state: "busy", retryAfterSeconds: 1 }));
        return;
      }
    }
    const headers = new Headers();
    for (const [name, value] of Object.entries(incoming.headers)) {
      if (value !== undefined) headers.set(name, Array.isArray(value) ? value.join(", ") : value);
    }
    const response = await approving(new Request(url, {
      method: incoming.method, headers,
      ...(chunks.length === 0 ? {} : { body: Buffer.concat(chunks) })
    }));
    const replyHeaders: Record<string, string | string[]> = Object.fromEntries(response.headers);
    const cookies = response.headers.getSetCookie();
    if (cookies.length > 0) replyHeaders["set-cookie"] = cookies;
    outgoing.writeHead(response.status, replyHeaders).end(Buffer.from(await response.arrayBuffer()));
  }

  let server: Server | undefined;
  const listen = async () => {
    if (server !== undefined) return;
    server = createServer((incoming, outgoing) => {
      answer(incoming, outgoing).catch((error: unknown) => {
        console.error("local cloud request failed", error);
        outgoing.writeHead(500).end();
      });
    });
    await new Promise<void>((resolve, reject) => {
      server!.once("error", reject);
      server!.listen(port, "127.0.0.1", resolve);
    });
  };
  const unlisten = async () => {
    const closing = server;
    if (closing === undefined) return;
    server = undefined;
    closing.closeAllConnections();
    await new Promise<void>((resolve) => closing.close(() => resolve()));
  };
  const set = async (changes: Partial<CloudSwitches>) => {
    Object.assign(switches, changes);
    await (switches.unreachable ? unlisten() : listen());
  };
  /** Stop every sandbox, as the launcher does after an idle window. */
  const sleep = async () => {
    for (const record of await registry.listActive()) await launcher.stop(record, "idle");
  };
  const killWorker = async () => {
    for (const sandbox of boat.sandboxes.values()) await boat.stopWorker(sandbox, "SIGKILL");
  };
  await set({});

  const control = Bun.serve({
    hostname: "127.0.0.1",
    port: 0,
    async fetch(request) {
      const path = new URL(request.url).pathname;
      if (request.method !== "POST") return Response.json({ switches, sandboxes: [...boat.sandboxes.keys()] });
      if (path === "/switches") await set(await request.json() as Partial<CloudSwitches>);
      else if (path === "/sleep") await sleep();
      else if (path === "/kill-worker") await killWorker();
      else return new Response("Not found", { status: 404 });
      return Response.json({ switches });
    }
  });

  return {
    origin,
    controlUrl: control.url.href.replace(/\/$/, ""),
    directory,
    boat,
    set,
    sleep,
    killWorker,
    async stop() {
      await unlisten();
      await control.stop(true);
      for (const sandbox of boat.sandboxes.values()) await boat.stopWorker(sandbox, "SIGTERM");
      await rm(directory, { recursive: true, force: true });
    }
  };
}

async function freePort(): Promise<number> {
  const server = createServer();
  await new Promise<void>((resolve) => server.listen(0, "127.0.0.1", resolve));
  const address = server.address() as { port: number };
  await new Promise<void>((resolve) => server.close(() => resolve()));
  return address.port;
}

if (import.meta.main) {
  const chromeBinary = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
  if (!chromeBinary) throw new Error("Set CLOUD_CHROME_TEST_CHROME_BINARY to the worker's Chromium.");
  const cloud = await startLocalCloud({ chromeBinary, port: Number(process.env.PORT) || undefined });
  console.log(JSON.stringify({ origin: cloud.origin, control: cloud.controlUrl, directory: cloud.directory }));
  for (const signal of ["SIGINT", "SIGTERM"] as const) {
    process.once(signal, () => void cloud.stop().then(() => process.exit(0)));
  }
}
