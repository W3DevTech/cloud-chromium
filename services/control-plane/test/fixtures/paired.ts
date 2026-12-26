// A paired machine on 127.0.0.1 with a stand-in for the browser, and a paired browser that talks to it.
import { createHash, generateKeyPairSync, sign } from "node:crypto";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import {
  parsePairingLink, redeemSigningMessage, sessionSigningMessage, type CommandEnvelope
} from "@cloud-chrome/contracts";
import {
  createPairedControlPlane, type PairedControlPlane, type PairedControlPlaneConfig
} from "../../src/paired-server";
import type { ChromiumRuntimeFactory } from "../../src/space-runtime-manager";

export const PAGE_TEXT = "text only a paired browser may read";

/** Takes the browser's place: records what reaches it, holds what a test tells it to, and sends pictures. */
export function fakeBrowser() {
  const applied: CommandEnvelope[] = [];
  const held: Array<{ command: CommandEnvelope; release: () => void }> = [];
  const state = { launches: 0, stops: 0, openPictures: 0 };
  const frames = () => {
    let timer: ReturnType<typeof setInterval> | undefined;
    return new ReadableStream<Uint8Array>({
      start(controller) {
        state.openPictures += 1;
        timer = setInterval(() => controller.enqueue(new Uint8Array([0xff, 0xd8, 0xff, 0xd9])), 20);
      },
      cancel() {
        state.openPictures -= 1;
        clearInterval(timer);
      }
    });
  };
  const factory: ChromiumRuntimeFactory = async (config) => {
    state.launches += 1;
    return {
      userDataDir: config.userDataDir,
      async apply(command) {
        applied.push(command);
        if (JSON.stringify(command.params).includes("hold")) {
          await new Promise<void>((release) => held.push({ command, release }));
        }
        return { result: { text: PAGE_TEXT, pageId: command.pageId } };
      },
      openJpegFrameStream: async () => frames(),
      openTaggedJpegFrameStream: async () => frames(),
      stop: async () => { state.stops += 1; }
    };
  };
  return { factory, applied, held, state };
}

export async function until(condition: () => boolean, timeoutMs = 5_000): Promise<void> {
  const end = Date.now() + timeoutMs;
  while (!condition()) {
    if (Date.now() > end) throw new Error("condition never became true");
    await Bun.sleep(10);
  }
}

export async function stateDirectory() {
  const root = await mkdtemp(join(tmpdir(), "cloud-chrome-paired-"));
  return { root, directory: join(root, "machine"), remove: () => rm(root, { recursive: true, force: true }) };
}

export interface Clock { offsetMs: number; now(): number; }
export const clock = (): Clock => ({ offsetMs: 0, now() { return Date.now() + this.offsetMs; } });

export async function pairedMachine(
  directory: string, time: Clock = clock(), overrides: Partial<PairedControlPlaneConfig> = {}
) {
  const browser = fakeBrowser();
  const logs: Array<Record<string, unknown>> = [];
  const paired: string[] = [];
  const removed: string[] = [];
  const caller = { login: "owner@example.test" as string | undefined, fails: false, asked: 0 };
  const instance = await createPairedControlPlane({
    stateDirectory: directory,
    chromeBinary: "/no/browser/in/this/test",
    machineName: "Test machine",
    port: 0,
    listenAddress: () => "127.0.0.1",
    // Tests ask for the check themselves.
    addressCheckMs: 3_600_000,
    lookupCaller: async () => {
      caller.asked += 1;
      if (caller.fails) throw new Error("tailscale did not answer");
      return caller.login === undefined ? undefined : { login: caller.login };
    },
    // Every test request comes from this computer, which normally may only ask for /machine.
    isOwnAddress: () => false,
    nowMs: () => time.now(),
    runtimeFactory: browser.factory,
    log: (entry) => logs.push(entry),
    onPaired: (device) => paired.push(device.id),
    onRemoved: (id) => removed.push(id),
    ...overrides
  });
  return { instance, browser, logs, paired, removed, caller, time, directory };
}

export type PairedMachine = Awaited<ReturnType<typeof pairedMachine>>;

export interface CallOptions {
  method?: string;
  body?: unknown;
  bearer?: string;
  headers?: Record<string, string>;
}

export async function call(instance: PairedControlPlane, path: string, options: CallOptions = {}) {
  const address = instance.address();
  if (address === undefined) throw new Error("not listening");
  const method = options.method ?? (options.body === undefined ? "GET" : "POST");
  const response = await fetch(`https://${address.host}:${address.port}${path}`, {
    method,
    headers: {
      ...(options.body === undefined ? {} : { "content-type": "application/json" }),
      ...(options.bearer === undefined ? {} : { authorization: "Bearer " + options.bearer }),
      ...options.headers
    },
    ...(options.body === undefined ? {} : {
      body: typeof options.body === "string" ? options.body : JSON.stringify(options.body)
    }),
    tls: { rejectUnauthorized: false }
  });
  const text = await response.text();
  let json: any;
  try {
    json = JSON.parse(text);
  } catch {
    json = undefined;
  }
  return { status: response.status, json, text, headers: response.headers };
}

/** One browser with its own key. */
export function device(machine: PairedMachine, name = "Laptop") {
  const { privateKey, publicKey } = generateKeyPairSync("ed25519");
  const raw = publicKey.export({ type: "spki", format: "der" }).subarray(-32);
  const signature = (message: Uint8Array) => sign(null, message, privateKey).toString("base64url");
  let deviceId = "";
  let token: string | undefined;

  const redeemBody = (code: string, machineId: string) => ({
    code, deviceName: name, devicePublicKey: raw.toString("base64url"),
    signature: signature(redeemSigningMessage({
      machineId, deviceName: name, devicePublicKey: raw,
      codeHash: createHash("sha256").update(code.replaceAll("-", "").toUpperCase()).digest()
    }))
  });
  const redeem = async (code: string) => {
    const response = await call(machine.instance, "/pair/redeem", {
      body: redeemBody(code, machine.instance.machineId)
    });
    if (response.status === 200) deviceId = response.json.deviceId;
    return response;
  };
  const sessionBody = async () => {
    const challenge = await call(machine.instance, "/pair/challenge", { body: { deviceId } });
    if (challenge.status !== 200) throw new Error("challenge " + challenge.json?.errorCode);
    return {
      deviceId, challenge: challenge.json.challenge as string,
      signature: signature(sessionSigningMessage({
        machineId: machine.instance.machineId, challenge: challenge.json.challenge
      }))
    };
  };
  /** A new session, or with the current bearer a longer one. */
  const session = async (bearer = token) => {
    const response = await call(machine.instance, "/pair/session", {
      body: await sessionBody(), ...(bearer === undefined ? {} : { bearer })
    });
    if (response.status === 200) token = response.json.token;
    return response;
  };
  const pair = async () => {
    // The listener is on loopback here; a link is only good with a Tailscale address.
    const link = parsePairingLink(machine.instance.createPairingCode().link.replace("127.0.0.1", "100.64.0.1"))!;
    const response = await redeem(link.code);
    if (response.status !== 200) throw new Error("redeem " + response.json?.errorCode);
    const signedIn = await session();
    if (signedIn.status !== 200) throw new Error("session " + signedIn.json?.errorCode);
    return api;
  };

  const post = (path: string, body: unknown) => call(machine.instance, path, { body, bearer: token });
  const get = (path: string) => call(machine.instance, path, { bearer: token });

  /** The Space of a browser profile, opened, with what commands need. */
  const open = async (profileId: string = crypto.randomUUID()) => {
    const made = await post("/product/profiles", { profileId, name: "Work", color: "#336699" });
    if (made.status !== 200) throw new Error("profiles " + made.json?.errorCode);
    const spaceId = made.json.spaceId as string;
    const opened = await post("/product/runtime", { spaceId, action: "open" });
    if (opened.status !== 200) throw new Error("runtime " + opened.json?.errorCode);
    const listed = (await get("/product/spaces")).json.find((space: { id: string }) => space.id === spaceId);
    const command = (
      method: string, params: unknown = {}, extra: Partial<CommandEnvelope> = {}
    ): CommandEnvelope => ({
      protocolVersion: "v1", requestId: crypto.randomUUID(), method: method as CommandEnvelope["method"], params,
      spaceId, pageId: "page-1", expectedEpoch: listed.lease.epoch,
      expectedRuntimeGeneration: listed.lease.runtimeGeneration,
      deadlineMs: machine.time.now() + 30_000, ...extra
    });
    return { spaceId, lease: listed.lease as { epoch: number; runtimeGeneration: number }, command };
  };

  const api = {
    redeem, redeemBody, sessionBody, session, pair, post, get, open,
    get id() { return deviceId; },
    get token() { return token!; }
  };
  return api;
}

export function picture(
  instance: PairedControlPlane, ticket: string, headers: Record<string, string> = {
    origin: "chrome-untrusted://cloud-tab"
  }
) {
  const address = instance.address()!;
  const socket = new WebSocket(`wss://${address.host}:${address.port}/viewer/ws`, {
    protocols: ["cloud-chrome.viewer." + ticket], headers, tls: { rejectUnauthorized: false }
  } as unknown as string[]);
  const seen = { frames: 0, events: [] as string[], closed: undefined as number | undefined, closedAtMs: 0 };
  socket.binaryType = "arraybuffer";
  socket.onmessage = (event) => {
    if (typeof event.data === "string") seen.events.push(JSON.parse(event.data).type);
    else seen.frames += 1;
  };
  socket.onclose = (event) => {
    seen.closed = event.code;
    seen.closedAtMs = performance.now();
  };
  return { socket, seen };
}
