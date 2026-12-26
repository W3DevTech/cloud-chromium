/**
 * Where the program keeps its control socket (design section 3.2):
 * `$XDG_RUNTIME_DIR/cloudchromium-machine/admin.sock`. Without that variable,
 * as after `su`, both sides use `/run/user/<uid>`, else the state folder.
 *
 * Whoever answers on this socket hands out pairing links, so both sides check
 * that the folder and the socket belong to this user and that no one else can
 * write there.
 */
import { lstatSync, type Stats } from "node:fs";
import { join } from "node:path";

export const SOCKET_NAME = "admin.sock";
const FOLDER_NAME = "cloudchromium-machine";
/** A Unix socket address holds 108 bytes with its ending zero. */
const LONGEST_SOCKET_PATH = 107;

export interface SocketPlaces {
  environment: Record<string, string | undefined>;
  uid: number;
  stateDirectory: string;
  /** `/run/user`; a test argument. */
  runUserRoot?: string;
}

/** The folder of the service's socket. */
export function socketDirectory(places: SocketPlaces): string {
  return socketDirectories(places)[0]!;
}

/** The service's folder first, then where another kind of login would have put it. */
export function socketDirectories(places: SocketPlaces): string[] {
  const { environment, uid, stateDirectory } = places;
  const runtime = [environment.XDG_RUNTIME_DIR, join(places.runUserRoot ?? "/run/user", String(uid))]
    // `su` can keep the other user's variable.
    .filter((path): path is string => path?.startsWith("/") === true && ownFolder(path, uid))
    .map((path) => join(path, FOLDER_NAME));
  return [...new Set([...runtime, stateDirectory])];
}

export function socketPath(directory: string): string {
  const path = join(directory, SOCKET_NAME);
  if (Buffer.byteLength(path) > LONGEST_SOCKET_PATH) {
    throw new Error("The control socket's path is too long for Linux: " + path);
  }
  return path;
}

/** Undefined when there is no socket. A socket or folder that others could have put there is an error. */
export function privateSocket(directory: string, uid: number): string | undefined {
  const folder = look(directory);
  if (folder === undefined) return undefined;
  if (!folder.isDirectory() || folder.uid !== uid || (folder.mode & 0o077) !== 0) {
    throw new Error("Not using " + directory + ": it must be a folder of your own that nobody else can open.");
  }
  const path = socketPath(directory);
  const socket = look(path);
  if (socket === undefined) return undefined;
  if (!socket.isSocket() || socket.uid !== uid) {
    throw new Error("Not using " + path + ": it is not a socket of your own.");
  }
  return path;
}

export function ownFolder(path: string, uid: number): boolean {
  try {
    const info = lstatSync(path);
    return info.isDirectory() && info.uid === uid;
  } catch {
    return false;
  }
}

function look(path: string): Stats | undefined {
  try {
    return lstatSync(path);
  } catch (error) {
    const code = (error as NodeJS.ErrnoException).code;
    if (code === "ENOENT" || code === "ENOTDIR") return undefined;
    throw error;
  }
}
