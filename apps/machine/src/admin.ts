/**
 * The control socket between the running service and the commands. One request
 * per connection, one JSON object per line. `pair` and `stop` keep the
 * connection open for a second line.
 *
 * No web address can make a code or list the paired browsers: only this can.
 */
import { chmodSync, lstatSync, unlinkSync } from "node:fs";
import { createConnection, createServer, type Socket } from "node:net";
import type { PairedDevice } from "@cloud-chrome/control-plane";
import type { UpdateNotice } from "./update-check";

export const ADMIN_PROTOCOL = 1;
const LONGEST_REQUEST = 4_096;
const REQUEST_TIMEOUT_MS = 5_000;

export interface ServiceStatus {
  pid: number;
  machineId: string;
  name: string;
  version: string;
  browser: string;
  startedAtMs: number;
  /** Absent while there is no address to listen on, or the port is taken. */
  address?: { host: string; port: number };
  keptPort?: number;
  browsers: number;
  /** Set when the release in use is not the newest, or no longer safe. */
  update?: UpdateNotice;
}

export type AdminRequest =
  | { op: "status" }
  | { op: "devices" }
  | { op: "remove"; deviceId: string }
  | { op: "remove"; all: true }
  | { op: "pair" }
  | { op: "stop" };

/** Every reply has `ok`, or is a later `event` on a connection kept open. */
export interface AdminReply {
  ok?: boolean;
  error?: string;
  event?: "paired" | "expired" | "stopped";
  status?: ServiceStatus;
  devices?: PairedDevice[];
  removed?: PairedDevice[];
  persisted?: boolean;
  device?: PairedDevice;
  code?: string;
  link?: string;
  address?: { host: string; port: number };
  machineId?: string;
  name?: string;
  expiresInMs?: number;
  pid?: number;
}

/** What the running service can be asked for. */
export interface AdminService {
  status(): ServiceStatus;
  devices(): PairedDevice[];
  remove(deviceId: string): { removed: boolean; persisted: boolean };
  createPairingCode(): { id: number; code: string; link: string; expiresAtMs: number };
  cancelPairingCode(code: string): boolean;
  /** Starts stopping the service; `close` of the socket then says when it is done. */
  stop(): void;
}

export interface AdminServer {
  /** Tells the `pair` command whose code was used. */
  paired(device: PairedDevice, codeId: number): void;
  /** Answers every command that still waits, then removes the socket. */
  close(): Promise<void>;
}

export async function startAdminServer(path: string, service: AdminService): Promise<AdminServer> {
  await removeLeftOverSocket(path);
  const connections = new Set<Socket>();
  const pairing = new Map<number, { connection: Socket; end: (reply: AdminReply) => void }>();
  const stopping = new Set<Socket>();

  const send = (connection: Socket, reply: AdminReply) => {
    if (!connection.destroyed) connection.write(JSON.stringify(reply) + "\n");
  };
  const finish = (connection: Socket, reply: AdminReply) => {
    send(connection, reply);
    connection.end();
  };

  const answer = (connection: Socket, line: string): void => {
    let request: Partial<{ v: unknown; op: unknown; deviceId: unknown; all: unknown }>;
    try {
      request = JSON.parse(line) as typeof request;
      if (request === null || typeof request !== "object") throw new Error();
    } catch {
      return finish(connection, { ok: false, error: "invalid_request" });
    }
    // An update can leave the old service running under a newer command.
    if (request.v !== ADMIN_PROTOCOL) return finish(connection, { ok: false, error: "other_version" });
    try {
      switch (request.op) {
        case "status":
          return finish(connection, { ok: true, status: service.status() });
        case "devices":
          return finish(connection, { ok: true, devices: service.devices() });
        case "remove": {
          const chosen = service.devices().filter((device) =>
            request.all === true || device.id === request.deviceId);
          let persisted = true;
          const removed = chosen.filter((device) => {
            const result = service.remove(device.id);
            persisted &&= result.persisted;
            return result.removed;
          });
          return finish(connection, { ok: true, removed, persisted });
        }
        case "pair": {
          const { id, code, link, expiresAtMs } = service.createPairingCode();
          const status = service.status();
          const expiresInMs = Math.max(0, expiresAtMs - Date.now());
          const timer = setTimeout(() => end({ event: "expired" }), expiresInMs);
          const forget = () => {
            clearTimeout(timer);
            pairing.delete(id);
            // Does nothing once the code was used.
            service.cancelPairingCode(code);
          };
          const end = (reply: AdminReply) => {
            forget();
            finish(connection, reply);
          };
          pairing.set(id, { connection, end });
          // Ctrl+C, or a closed terminal, withdraws the code.
          connection.once("close", forget);
          return send(connection, {
            ok: true, code, link, address: status.address, machineId: status.machineId,
            name: status.name, expiresInMs
          });
        }
        case "stop":
          stopping.add(connection);
          send(connection, { ok: true, pid: process.pid });
          return service.stop();
        default:
          return finish(connection, { ok: false, error: "invalid_request" });
      }
    } catch (error) {
      const message = error instanceof Error ? error.message : "";
      finish(connection, {
        ok: false,
        error: message === "machine_not_listening" ? "not_listening"
          : message.startsWith("pairing_codes_limit") ? "too_many_codes" : "failed"
      });
    }
  };

  const server = createServer((connection) => {
    connections.add(connection);
    connection.on("error", () => connection.destroy());
    connection.once("close", () => {
      connections.delete(connection);
      stopping.delete(connection);
    });
    connection.setTimeout(REQUEST_TIMEOUT_MS, () => connection.destroy());
    let received = "";
    const read = (chunk: Buffer) => {
      received += chunk.toString("utf8");
      const end = received.indexOf("\n");
      if (end === -1 && received.length <= LONGEST_REQUEST) return;
      connection.off("data", read);
      // Keeps reading, so that the other side's going away is noticed.
      connection.resume();
      connection.setTimeout(0);
      if (end === -1 || end > LONGEST_REQUEST) return finish(connection, { ok: false, error: "invalid_request" });
      answer(connection, received.slice(0, end));
    };
    connection.on("data", read);
  });
  await new Promise<void>((resolve, reject) => {
    server.once("error", reject);
    server.listen(path, () => {
      server.off("error", reject);
      resolve();
    });
  });
  // The folder is closed to others already; this is the second lock.
  chmodSync(path, 0o600);

  return {
    paired: (device, codeId) => pairing.get(codeId)?.end({ event: "paired", device }),
    close: async () => {
      for (const waiting of [...pairing.values()]) waiting.end({ event: "stopped" });
      for (const connection of stopping) finish(connection, { event: "stopped" });
      const closed = new Promise<void>((resolve) => server.close(() => resolve()));
      // Gives the replies a moment to leave before anything else is cut.
      const timer = setTimeout(() => connections.forEach((connection) => connection.destroy()), 1_000);
      await closed;
      clearTimeout(timer);
    }
  };
}

/** A service that crashed leaves its socket behind; one that answers is still running. */
async function removeLeftOverSocket(path: string): Promise<void> {
  let found: ReturnType<typeof lstatSync>;
  try {
    found = lstatSync(path);
  } catch (error) {
    if ((error as NodeJS.ErrnoException).code === "ENOENT") return;
    throw error;
  }
  if (!found.isSocket()) throw new Error("Not using " + path + ": it is not a socket.");
  const other = await openConnection(path);
  if (other !== undefined) {
    other.destroy();
    throw new Error("Another CloudChromium service of yours is already running.");
  }
  unlinkSync(path);
}

/** Undefined when nothing listens there. */
function openConnection(path: string): Promise<Socket | undefined> {
  return new Promise((resolve, reject) => {
    const connection = createConnection(path);
    connection.once("connect", () => resolve(connection));
    connection.once("error", (error: NodeJS.ErrnoException) => {
      if (error.code === "ECONNREFUSED" || error.code === "ENOENT") resolve(undefined);
      else reject(error);
    });
  });
}

export interface AdminClient {
  /** The next line from the service; undefined once it hung up. */
  next(): Promise<AdminReply | undefined>;
  close(): void;
}

/** Sends one request. Undefined when no service listens on the socket. */
export async function askService(path: string, request: AdminRequest): Promise<AdminClient | undefined> {
  const connection = await openConnection(path);
  if (connection === undefined) return undefined;
  const lines: AdminReply[] = [];
  const waiting: Array<() => void> = [];
  let received = "";
  let ended = false;
  const wake = () => waiting.splice(0).forEach((resolve) => resolve());
  connection.setEncoding("utf8");
  connection.on("data", (chunk: string) => {
    received += chunk;
    for (let end = received.indexOf("\n"); end !== -1; end = received.indexOf("\n")) {
      try {
        lines.push(JSON.parse(received.slice(0, end)) as AdminReply);
      } catch {
        connection.destroy();
      }
      received = received.slice(end + 1);
    }
    wake();
  });
  const over = () => {
    ended = true;
    wake();
  };
  connection.on("error", over);
  connection.on("end", over);
  connection.on("close", over);
  connection.write(JSON.stringify({ v: ADMIN_PROTOCOL, ...request }) + "\n");
  return {
    next: async () => {
      while (lines.length === 0 && !ended) await new Promise<void>((resolve) => waiting.push(resolve));
      return lines.shift();
    },
    close: () => connection.destroy()
  };
}
