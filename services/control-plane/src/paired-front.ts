/**
 * Everything that happens to a request on a paired machine's listener before
 * anything is routed (design section 3.1): who calls, what may be asked for, and
 * the pairing routes themselves.
 */
import {
  MACHINE_ERROR_STATUS, MACHINE_PAIR_BODY_LIMIT, MACHINE_VIEWER_ORIGIN,
  type MachineErrorCode, type MachineInfo
} from "@cloud-chrome/contracts";
import type { PairedSessionProvider } from "./auth/paired-session-provider";
import { MachineError, MinuteLimiter, type PairedDevice, type PairingStore } from "./auth/pairing-store";
import type { TailscaleCaller } from "./tailscale";

/** The only routes of the listener. All else is 404, the operator API included. */
export const PAIRED_ROUTES: ReadonlyMap<string, "GET" | "POST"> = new Map([
  ["/machine", "GET"],
  ["/pair/redeem", "POST"],
  ["/pair/challenge", "POST"],
  ["/pair/session", "POST"],
  ["/pair/leave", "POST"],
  ["/viewer/session", "POST"],
  ["/viewer/command", "POST"],
  ["/viewer/ws", "GET"],
  ["/product/profiles", "POST"],
  ["/product/spaces", "GET"],
  ["/product/runtime", "POST"],
  ["/product/control", "POST"],
  ["/product/control/view", "POST"],
  ["/product/commands", "POST"]
]);

/**
 * `/machine` and `/pair/challenge`, each, per login and minute. `/machine`
 * from this computer's own address is not counted: every account here would
 * share one allowance with the program's own health check, and could use it up
 * so that setup stops and an update is undone.
 */
export const REQUESTS_PER_LOGIN_PER_MINUTE = 60;

const KNOWN_CALLER_MS = 60_000;
const UNKNOWN_CALLER_MS = 5_000;
const MAX_REMEMBERED_CALLERS = 512;

export interface PairedFrontOptions {
  info: () => Omit<MachineInfo, "timeMs">;
  /** `host:port` of the listener; a request for any other name is refused. */
  servedHost: () => string;
  store: PairingStore;
  provider: PairedSessionProvider;
  /** Never given out; a request that carries it is refused. */
  operatorToken: string;
  lookupCaller: (address: string) => Promise<TailscaleCaller | undefined>;
  isOwnAddress: (address: string) => boolean;
  nowMs: () => number;
  /** `codeId` is the one `createCode` gave for the code that was used. */
  onPaired?: (device: PairedDevice, codeId: number) => void;
  onRemoved?: (deviceId: string) => void;
}

export function createPairedFront(
  options: PairedFrontOptions
): (request: Request, peerAddress: string | undefined) => Promise<Response | undefined> {
  const callers = new Map<string, { caller: TailscaleCaller | undefined; untilMs: number }>();
  const asking = new Map<string, Promise<TailscaleCaller | undefined>>();
  const machineRequests = new MinuteLimiter(REQUESTS_PER_LOGIN_PER_MINUTE, options.nowMs);
  const challengeRequests = new MinuteLimiter(REQUESTS_PER_LOGIN_PER_MINUTE, options.nowMs);

  /** An answer is remembered for a minute; no answer at all refuses the caller. */
  async function callerAt(address: string): Promise<TailscaleCaller | undefined> {
    const known = callers.get(address);
    if (known !== undefined && known.untilMs > options.nowMs()) return known.caller;
    let question = asking.get(address);
    if (question === undefined) {
      question = options.lookupCaller(address).then((caller) => {
        callers.delete(address);
        if (callers.size >= MAX_REMEMBERED_CALLERS) callers.delete(callers.keys().next().value!);
        callers.set(address, {
          caller, untilMs: options.nowMs() + (caller === undefined ? UNKNOWN_CALLER_MS : KNOWN_CALLER_MS)
        });
        return caller;
      }, () => undefined).finally(() => asking.delete(address));
      asking.set(address, question);
    }
    return question;
  }

  async function answer(request: Request, peerAddress: string | undefined): Promise<Response | undefined> {
    const address = peerAddress?.replace(/^::ffff:/i, "");
    if (!address) throw new MachineError("CALLER_REFUSED");
    const path = new URL(request.url).pathname;
    let login: string;
    const own = options.isOwnAddress(address);
    if (own) {
      // Another account on this computer. Only the self-test may call from here.
      if (path !== "/machine" || request.method !== "GET") throw new MachineError("CALLER_REFUSED");
      login = "this computer";
    } else {
      const caller = await callerAt(address);
      if (caller === undefined) throw new MachineError("CALLER_REFUSED");
      login = caller.login;
    }
    if (request.headers.get("host") !== options.servedHost()) throw new MachineError("NOT_AUTHORIZED");
    const origin = request.headers.get("origin");
    if (origin !== null && !(path === "/viewer/ws" && origin === MACHINE_VIEWER_ORIGIN)) {
      throw new MachineError("NOT_AUTHORIZED");
    }
    if (PAIRED_ROUTES.get(path) !== request.method) return reply({ errorCode: "INVALID_ARGUMENT" }, 404);
    const bearer = request.headers.get("authorization")?.match(/^Bearer\s+(\S+)\s*$/i)?.[1];
    if (bearer === options.operatorToken) throw new MachineError("NOT_AUTHORIZED");

    switch (path) {
      case "/machine":
        if (!own && !machineRequests.take(login)) throw new MachineError("RATE_LIMITED");
        return reply({ ...options.info(), timeMs: options.nowMs() } satisfies MachineInfo);
      case "/pair/redeem": {
        const { device, replay, codeId } = options.store.redeem(await pairBody(request), login);
        if (!replay) notify(() => options.onPaired?.(device, codeId));
        return reply({ deviceId: device.id });
      }
      case "/pair/challenge": {
        if (!challengeRequests.take(login)) throw new MachineError("RATE_LIMITED");
        return reply(options.store.createChallenge(await pairBody(request), login));
      }
      case "/pair/session": {
        const session = options.provider.createSession(await pairBody(request), bearer);
        return reply({ ...session, timeMs: options.nowMs() });
      }
      case "/pair/leave": {
        const deviceId = bearer === undefined ? undefined : options.provider.deviceOf(bearer);
        if (deviceId === undefined) throw new MachineError("NOT_AUTHORIZED");
        const { persisted } = options.provider.removeDevice(deviceId);
        notify(() => options.onRemoved?.(deviceId));
        return reply({ removed: true, persisted });
      }
      case "/viewer/ws":
        // Its one-use ticket is checked against the session that asked for it.
        return undefined;
      default:
        // `/product/*` and `/viewer/*`: only with a paired browser's current session.
        if (bearer === undefined || options.provider.getSession(bearer) === undefined) {
          throw new MachineError("NOT_AUTHORIZED");
        }
        return undefined;
    }
  }

  return async (request, peerAddress) => {
    try {
      return await answer(request, peerAddress);
    } catch (error) {
      const code: MachineErrorCode = error instanceof MachineError ? error.code : "RUNTIME_UNAVAILABLE";
      return reply({ errorCode: code }, MACHINE_ERROR_STATUS[code]);
    }
  };
}

/** A listener for the terminal or the settings page must not fail the request it hears about. */
function notify(listener: () => void): void {
  try {
    listener();
  } catch {
    console.error("paired_listener_failed");
  }
}

async function pairBody(request: Request): Promise<unknown> {
  if (request.headers.get("content-type")?.split(";")[0]?.trim().toLowerCase() !== "application/json") {
    throw new MachineError("INVALID_ARGUMENT");
  }
  const reader = request.body?.getReader();
  if (reader === undefined) throw new MachineError("INVALID_ARGUMENT");
  const chunks: Uint8Array[] = [];
  let size = 0;
  for (;;) {
    const chunk = await reader.read();
    if (chunk.done) break;
    size += chunk.value.byteLength;
    if (size > MACHINE_PAIR_BODY_LIMIT) {
      void reader.cancel().catch(() => undefined);
      throw new MachineError("INVALID_ARGUMENT");
    }
    chunks.push(chunk.value);
  }
  try {
    return JSON.parse(new TextDecoder("utf-8", { fatal: true }).decode(Buffer.concat(chunks))) as unknown;
  } catch {
    throw new MachineError("INVALID_ARGUMENT");
  }
}

function reply(value: unknown, status = 200): Response {
  return Response.json(value, { status, headers: { "cache-control": "no-store" } });
}
