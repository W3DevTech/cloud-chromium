import { randomBytes } from "node:crypto";
import {
  chmodSync,
  closeSync,
  fstatSync,
  fsyncSync,
  lstatSync,
  mkdtempSync,
  openSync,
  readFileSync,
  readSync,
  rmSync,
  writeSync,
} from "node:fs";
import { constants as fsConstants } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, isAbsolute, join } from "node:path";

const TOKEN_FILE_NAME = "native-bridge.token";
const TOKEN_BYTES = 32;
const MAX_TOKEN_BYTES = 128;

export interface NativeBridgeSecretFile {
  directory: string;
  path: string;
  dispose(): void;
}

/** Creates a per-run bridge credential in a private directory for local pairing. */
export function createNativeBridgeSecretFile(parentDirectory = tmpdir()): NativeBridgeSecretFile {
  const directory = mkdtempSync(join(parentDirectory, "cloud-chrome-bridge-"));
  chmodSync(directory, 0o700);
  const path = join(directory, TOKEN_FILE_NAME);
  const token = randomBytes(TOKEN_BYTES).toString("base64url");
  const flags = fsConstants.O_WRONLY | fsConstants.O_CREAT | fsConstants.O_EXCL |
    (fsConstants.O_NOFOLLOW ?? 0);
  const fd = openSync(path, flags, 0o600);
  try {
    writeSync(fd, token, undefined, "ascii");
    fsyncSync(fd);
  } finally {
    closeSync(fd);
  }
  return {
    directory,
    path,
    dispose() {
      rmSync(directory, { recursive: true, force: true });
    },
  };
}

/** Reads only an owner-controlled regular file under a private per-run directory. */
export function readNativeBridgeSecretFile(path: string): string {
  if (!isAbsolute(path)) {
    throw new Error("native_bridge_secret_path_must_be_absolute");
  }
  const owner = process.getuid?.();
  if (owner === undefined) {
    throw new Error("native_bridge_secret_owner_unavailable");
  }
  const directory = lstatSync(dirname(path));
  if (directory.isSymbolicLink() || !directory.isDirectory() || directory.uid !== owner ||
      (directory.mode & 0o777) !== 0o700) {
    throw new Error("native_bridge_secret_directory_unsafe");
  }
  const before = lstatSync(path);
  if (before.isSymbolicLink() || !before.isFile() || before.uid !== owner ||
      (before.mode & 0o777) !== 0o600 || before.size < 32 || before.size > MAX_TOKEN_BYTES) {
    throw new Error("native_bridge_secret_file_unsafe");
  }
  const flags = fsConstants.O_RDONLY | (fsConstants.O_NOFOLLOW ?? 0);
  const fd = openSync(path, flags);
  try {
    const opened = fstatSync(fd);
    if (!opened.isFile() || opened.uid !== owner || opened.dev !== before.dev ||
        opened.ino !== before.ino || (opened.mode & 0o777) !== 0o600 ||
        opened.size !== before.size) {
      throw new Error("native_bridge_secret_file_changed");
    }
    const bytes = Buffer.alloc(MAX_TOKEN_BYTES + 1);
    const length = readSync(fd, bytes, 0, bytes.length, 0);
    if (length !== opened.size) {
      throw new Error("native_bridge_secret_file_changed");
    }
    const token = bytes.subarray(0, length).toString("ascii");
    if (!/^[A-Za-z0-9_-]{32,128}$/.test(token)) {
      throw new Error("native_bridge_secret_invalid");
    }
    return token;
  } finally {
    closeSync(fd);
  }
}
