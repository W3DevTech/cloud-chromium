/**
 * Which browsers may use this computer, and how a new one gets in (design
 * sections 3.3 to 3.5). Paired browsers are kept in `devices.json`. Codes and
 * challenges live in memory only, so a restart drops them.
 *
 * Every check and change here is synchronous: a code or a challenge cannot be
 * used by two requests at once.
 *
 * Nothing here logs, and no error carries a code, a challenge or a key.
 */
import {
  createHash, createPublicKey, randomBytes, randomInt, randomUUID, timingSafeEqual, verify
} from "node:crypto";
import {
  MACHINE_CHALLENGE_TTL_MS, MACHINE_DEVICE_IDLE_MS, normalizePairingCode, PAIRING_CODE_ALPHABET,
  PAIRING_CODE_LENGTH, PAIRING_CODE_TTL_MS, redeemSigningMessage, sanitizeMachineName,
  sessionSigningMessage, type MachineErrorCode
} from "@cloud-chrome/contracts";
import { readPrivateFile, writePrivateFile } from "../private-files";

export const MAX_OPEN_CODES = 3;
export const WRONG_CODES_PER_LOGIN_PER_MINUTE = 10;
export const WRONG_CODES_PER_MINUTE = 100;
export const CHALLENGES_PER_LOGIN = 10;
/** A clock earlier than this is plainly wrong, as with a dead battery, and corrects nothing. */
const EARLIEST_PLAUSIBLE_MS = Date.UTC(2026, 0, 1);

export class MachineError extends Error {
  constructor(readonly code: MachineErrorCode) {
    super(code);
    this.name = "MachineError";
  }
}

export interface PairedDevice {
  id: string;
  /** Raw Ed25519 public key, base64url. */
  publicKey: string;
  name: string;
  /** Tailscale login or tag it paired from. For the list; it grants nothing. */
  login: string;
  pairedAtMs: number;
  lastUsedAtMs: number;
}

/**
 * Counts per key inside whole minutes of the clock: after `limit`, everything is
 * refused until the minute ends.
 */
export class MinuteLimiter {
  private minute = 0;
  private readonly counts = new Map<string, number>();

  constructor(private readonly limit: number, private readonly nowMs: () => number) {}

  reached(key: string): boolean {
    this.roll();
    return (this.counts.get(key) ?? 0) >= this.limit;
  }

  count(key: string): void {
    this.roll();
    this.counts.set(key, (this.counts.get(key) ?? 0) + 1);
  }

  /** Counts this use unless the minute is already full. */
  take(key: string): boolean {
    if (this.reached(key)) return false;
    this.count(key);
    return true;
  }

  private roll(): void {
    const minute = Math.floor(this.nowMs() / 60_000);
    if (minute !== this.minute) {
      this.minute = minute;
      this.counts.clear();
    }
  }
}

interface Code {
  /** Says which code was used, without repeating it. */
  id: number;
  hash: Buffer;
  expiresAtMs: number;
  /** Set once redeemed: who did, so that a lost reply can be asked for again. */
  usedBy?: { publicKey: string; deviceId: string };
}

interface Challenge {
  deviceId: string;
  login: string;
  expiresAtMs: number;
}

export interface PairingStoreOptions {
  /** `devices.json` */
  path: string;
  machineId: string;
  nowMs?: () => number;
}

export class PairingStore {
  private paired: Map<string, PairedDevice>;
  private codes: Code[] = [];
  private codesMade = 0;
  private readonly challenges = new Map<string, Challenge>();
  private readonly wrongByLogin: MinuteLimiter;
  private readonly wrongInTotal: MinuteLimiter;
  private readonly nowMs: () => number;

  private constructor(private readonly options: PairingStoreOptions, devices: PairedDevice[]) {
    this.nowMs = options.nowMs ?? Date.now;
    this.paired = new Map(devices.map((device) => [device.id, device]));
    this.wrongByLogin = new MinuteLimiter(WRONG_CODES_PER_LOGIN_PER_MINUTE, this.nowMs);
    this.wrongInTotal = new MinuteLimiter(WRONG_CODES_PER_MINUTE, this.nowMs);
  }

  /** A damaged file stops the service: starting empty would silently unpair every browser. */
  static open(options: PairingStoreOptions): PairingStore {
    const contents = readPrivateFile(options.path);
    const store = new PairingStore(options, contents === undefined ? [] : parseDevices(contents, options.path));
    store.settleDevices();
    return store;
  }

  /** The only copy of the code outside the caller is its hash. */
  createCode(): { id: number; code: string; expiresAtMs: number } {
    this.pruneCodes();
    if (this.codes.filter((entry) => entry.usedBy === undefined).length >= MAX_OPEN_CODES) {
      throw new Error("pairing_codes_limit: three codes are already open");
    }
    let code = "";
    for (let index = 0; index < PAIRING_CODE_LENGTH; index += 1) {
      code += PAIRING_CODE_ALPHABET[randomInt(PAIRING_CODE_ALPHABET.length)];
    }
    const expiresAtMs = this.nowMs() + PAIRING_CODE_TTL_MS;
    const id = ++this.codesMade;
    this.codes.push({ id, hash: hashCode(code), expiresAtMs });
    return { id, code, expiresAtMs };
  }

  /** Withdraws an unused code. */
  cancelCode(input: string): boolean {
    const code = normalizePairingCode(input);
    if (code === undefined) return false;
    const hash = hashCode(code);
    const before = this.codes.length;
    this.codes = this.codes.filter((entry) => entry.usedBy !== undefined || !timingSafeEqual(entry.hash, hash));
    return this.codes.length !== before;
  }

  /** `replay` says that nothing changed: the same request was answered again. */
  redeem(input: unknown, login: string): { device: PairedDevice; replay: boolean; codeId: number } {
    if (this.wrongInTotal.reached("") || this.wrongByLogin.reached(login)) {
      throw new MachineError("RATE_LIMITED");
    }
    const body = fields(input);
    const deviceName = text(body, "deviceName", 1_024);
    const publicKeyText = text(body, "devicePublicKey", 64);
    const publicKey = base64url(publicKeyText, 32);
    const signature = base64url(text(body, "signature", 128), 64);
    const code = normalizePairingCode(text(body, "code", 64));
    if (code === undefined) throw this.wrongCode(login);
    const hash = hashCode(code);
    // Checked before the code is looked up, so a bad signature says nothing about the code.
    if (!validSignature(publicKey, redeemSigningMessage({
      machineId: this.options.machineId, codeHash: hash, devicePublicKey: publicKey, deviceName
    }), signature)) {
      throw new MachineError("SIGNATURE_INVALID");
    }

    this.pruneCodes();
    let match: Code | undefined;
    for (const entry of this.codes) {
      if (timingSafeEqual(entry.hash, hash)) match = entry;
    }
    if (match === undefined) throw this.wrongCode(login);
    if (match.usedBy !== undefined) {
      // The same key asking again: the reply to its first request was lost.
      const device = match.usedBy.publicKey === publicKeyText ? this.device(match.usedBy.deviceId) : undefined;
      if (device === undefined) throw this.wrongCode(login);
      return { device, replay: true, codeId: match.id };
    }

    this.settleDevices();
    const known = [...this.paired.values()].find((device) => device.publicKey === publicKeyText);
    const nowMs = this.nowMs();
    const device: PairedDevice = {
      id: known?.id ?? randomUUID(),
      publicKey: publicKeyText,
      name: sanitizeMachineName(deviceName) || "Unnamed browser",
      login: sanitizeMachineName(login),
      pairedAtMs: known?.pairedAtMs ?? nowMs,
      lastUsedAtMs: nowMs
    };
    const next = new Map(this.paired).set(device.id, device);
    // Written before the code counts as used: a failed write leaves the code good.
    this.write(next);
    this.paired = next;
    match.usedBy = { publicKey: publicKeyText, deviceId: device.id };
    return { device: { ...device }, replay: false, codeId: match.id };
  }

  createChallenge(input: unknown, login: string): { challenge: string; expiresInMs: number } {
    const deviceId = text(fields(input), "deviceId", 64);
    if (this.device(deviceId) === undefined) throw new MachineError("DEVICE_REMOVED");
    const nowMs = this.nowMs();
    const own: string[] = [];
    for (const [challenge, entry] of this.challenges) {
      if (entry.expiresAtMs <= nowMs) this.challenges.delete(challenge);
      else if (entry.login === login) own.push(challenge);
    }
    // Insertion order: the oldest go first.
    for (const challenge of own.slice(0, Math.max(0, own.length - CHALLENGES_PER_LOGIN + 1))) {
      this.challenges.delete(challenge);
    }
    const challenge = randomBytes(32).toString("base64url");
    this.challenges.set(challenge, { deviceId, login, expiresAtMs: nowMs + MACHINE_CHALLENGE_TTL_MS });
    return { challenge, expiresInMs: MACHINE_CHALLENGE_TTL_MS };
  }

  /** Proves that the caller holds the device's key, and counts as use of the device. */
  useChallenge(input: unknown): PairedDevice {
    const body = fields(input);
    const deviceId = text(body, "deviceId", 64);
    const challenge = text(body, "challenge", 64);
    const signature = base64url(text(body, "signature", 128), 64);
    const device = this.device(deviceId);
    if (device === undefined) throw new MachineError("DEVICE_REMOVED");
    const entry = this.challenges.get(challenge);
    if (entry === undefined || entry.deviceId !== deviceId || entry.expiresAtMs <= this.nowMs()) {
      throw new MachineError("CHALLENGE_INVALID");
    }
    this.challenges.delete(challenge);
    const publicKey = base64url(device.publicKey, 32);
    if (!validSignature(publicKey, sessionSigningMessage({ machineId: this.options.machineId, challenge }), signature)) {
      throw new MachineError("SIGNATURE_INVALID");
    }
    const used = { ...device, lastUsedAtMs: this.nowMs() };
    this.paired.set(deviceId, used);
    try {
      this.write(this.paired);
    } catch {
      // The session still works; after a restart the 30 days count from the last written use.
      console.error("paired_devices_save_failed");
    }
    return { ...used };
  }

  /** Undefined for a device that was never paired, was removed, or lay unused for 30 days. */
  device(deviceId: string): PairedDevice | undefined {
    this.settleDevices();
    const device = this.paired.get(deviceId);
    return device === undefined ? undefined : { ...device };
  }

  devices(): PairedDevice[] {
    this.settleDevices();
    return [...this.paired.values()].map((device) => ({ ...device }));
  }

  /**
   * The file is written first. If that fails the device is removed all the same,
   * and `persisted: false` says that the removal may not survive a restart.
   */
  remove(deviceId: string): { removed: boolean; persisted: boolean } {
    if (!this.paired.has(deviceId)) return { removed: false, persisted: true };
    const next = new Map(this.paired);
    next.delete(deviceId);
    let persisted = true;
    try {
      this.write(next);
    } catch {
      persisted = false;
    }
    this.paired = next;
    this.codes = this.codes.filter((entry) => entry.usedBy?.deviceId !== deviceId);
    for (const [challenge, entry] of this.challenges) {
      if (entry.deviceId === deviceId) this.challenges.delete(challenge);
    }
    return { removed: true, persisted };
  }

  private wrongCode(login: string): MachineError {
    this.wrongByLogin.count(login);
    this.wrongInTotal.count("");
    return new MachineError("PAIRING_CODE_INVALID");
  }

  private expired(device: PairedDevice): boolean {
    return this.nowMs() - device.lastUsedAtMs >= MACHINE_DEVICE_IDLE_MS;
  }

  private pruneCodes(): void {
    const nowMs = this.nowMs();
    this.codes = this.codes.filter((entry) => entry.expiresAtMs > nowMs);
  }

  /**
   * Drops what lay unused for 30 days. A last use later than now was written by a
   * clock that ran ahead; the 30 days count from now, or they would not end.
   */
  private settleDevices(): void {
    const nowMs = this.nowMs();
    let changed = false;
    for (const device of this.paired.values()) {
      if (this.expired(device)) {
        this.paired.delete(device.id);
      } else if (device.lastUsedAtMs > nowMs && nowMs >= EARLIEST_PLAUSIBLE_MS) {
        this.paired.set(device.id, { ...device, lastUsedAtMs: nowMs });
      } else {
        continue;
      }
      changed = true;
    }
    if (!changed) return;
    try {
      this.write(this.paired);
    } catch {
      // Settled again after a restart, since the file holds the old last use.
      console.error("paired_devices_save_failed");
    }
  }

  private write(devices: ReadonlyMap<string, PairedDevice>): void {
    writePrivateFile(this.options.path,
      JSON.stringify({ version: 1, devices: [...devices.values()] }, null, 2) + "\n");
  }
}

function parseDevices(contents: string, path: string): PairedDevice[] {
  const damaged = () => new Error("paired_devices_damaged: restore or delete " + path);
  let value: unknown;
  try {
    value = JSON.parse(contents);
  } catch {
    throw damaged();
  }
  const file = value as { version?: unknown; devices?: unknown } | null;
  if (file?.version !== 1 || !Array.isArray(file.devices)) throw damaged();
  const ids = new Set<string>();
  const keys = new Set<string>();
  return file.devices.map((entry: unknown) => {
    const device = entry as Partial<PairedDevice> | null;
    if (typeof device?.id !== "string" || !device.id || typeof device.publicKey !== "string" ||
        typeof device.name !== "string" || typeof device.login !== "string" ||
        !Number.isFinite(device.pairedAtMs) || !Number.isFinite(device.lastUsedAtMs) ||
        Buffer.from(device.publicKey, "base64url").length !== 32 ||
        ids.has(device.id) || keys.has(device.publicKey)) {
      throw damaged();
    }
    ids.add(device.id);
    keys.add(device.publicKey);
    return {
      id: device.id, publicKey: device.publicKey, name: sanitizeMachineName(device.name),
      login: sanitizeMachineName(device.login),
      pairedAtMs: device.pairedAtMs!, lastUsedAtMs: device.lastUsedAtMs!
    };
  });
}

function hashCode(code: string): Buffer {
  return createHash("sha256").update(code).digest();
}

/** DER in front of a raw Ed25519 public key, as SubjectPublicKeyInfo. */
const ED25519_SPKI_PREFIX = Buffer.from("302a300506032b6570032100", "hex");

function validSignature(publicKey: Buffer, message: Uint8Array, signature: Buffer): boolean {
  try {
    const key = createPublicKey({ key: Buffer.concat([ED25519_SPKI_PREFIX, publicKey]), format: "der", type: "spki" });
    return verify(null, message, key, signature);
  } catch {
    return false;
  }
}

function fields(input: unknown): Record<string, unknown> {
  if (input === null || typeof input !== "object" || Array.isArray(input)) {
    throw new MachineError("INVALID_ARGUMENT");
  }
  return input as Record<string, unknown>;
}

function text(body: Record<string, unknown>, key: string, maxLength: number): string {
  const value = body[key];
  if (typeof value !== "string" || value.length === 0 || value.length > maxLength) {
    throw new MachineError("INVALID_ARGUMENT");
  }
  return value;
}

/** Exactly `length` bytes, written the one canonical way. */
function base64url(value: string, length: number): Buffer {
  const bytes = Buffer.from(value, "base64url");
  if (bytes.length !== length || bytes.toString("base64url") !== value) {
    throw new MachineError("INVALID_ARGUMENT");
  }
  return bytes;
}
