/**
 * Wire format between a browser and one of the person's own computers
 * (.agents/tasks/2026-12-25/02-own-machines/DESIGN.md, sections 3 and 5).
 *
 * The test vectors in `../vectors/machine-v1.json` pin every byte here. The
 * TypeScript tests and the browser's C++ tests read the same file.
 */

/** Version of the routes and signed messages below. */
export const MACHINE_PROTOCOL = 1;
/** Version of the picture stream behind `/viewer/ws`; 1 is `document-jpeg-v1`. */
export const MACHINE_VIEWER_PROTOCOL = 1;

export const MACHINE_DEFAULT_PORT = 7843;
export const PAIRING_LINK_SCHEME = "cloudchromium-pair:";

/** 30 characters, about 39 bits for a whole code. */
export const PAIRING_CODE_ALPHABET = "ABCDEFGHJKMNPQRSTVWXYZ23456789";
export const PAIRING_CODE_LENGTH = 8;
export const PAIRING_CODE_TTL_MS = 5 * 60_000;
export const MACHINE_CHALLENGE_TTL_MS = 30_000;
export const MACHINE_SESSION_TTL_MS = 60 * 60_000;
/** A browser that was not used for this long must pair again. */
export const MACHINE_DEVICE_IDLE_MS = 30 * 24 * 60 * 60_000;
export const MACHINE_NAME_MAX_LENGTH = 64;
/** Largest body of a `/pair/*` request. */
export const MACHINE_PAIR_BODY_LIMIT = 4_096;
/** The origin the browser sends on `/viewer/ws`; no other request may carry one. */
export const MACHINE_VIEWER_ORIGIN = "chrome-untrusted://cloud-tab";

export const REDEEM_LABEL = "redeem-v1";
export const SESSION_LABEL = "session-v1";

/** `errorCode` of a refused `/machine`, `/pair/*` or caller check. */
export const MACHINE_ERROR_STATUS = {
  INVALID_ARGUMENT: 400,
  CALLER_REFUSED: 403,
  NOT_AUTHORIZED: 403,
  PAIRING_CODE_INVALID: 403,
  SIGNATURE_INVALID: 403,
  CHALLENGE_INVALID: 403,
  DEVICE_REMOVED: 403,
  RATE_LIMITED: 429,
  RUNTIME_UNAVAILABLE: 503
} as const;

export type MachineErrorCode = keyof typeof MACHINE_ERROR_STATUS;

/** `GET /machine` */
export interface MachineInfo {
  machineId: string;
  name: string;
  /** Program version of the machine. */
  version: string;
  protocol: number;
  viewerProtocol: number;
  /** The machine's clock. Command deadlines and lease times are compared with it. */
  timeMs: number;
  /** Set when the release it runs is no longer safe to use. */
  updateRequired?: boolean;
}

/** `POST /pair/redeem` */
export interface PairRedeemRequest {
  /** The code, with or without its dash, in either case. */
  code: string;
  /** Raw Ed25519 public key, base64url without padding. */
  devicePublicKey: string;
  deviceName: string;
  /** Ed25519 signature over `redeemSigningMessage`, base64url without padding. */
  signature: string;
}

export interface PairRedeemResponse {
  deviceId: string;
}

/** `POST /pair/challenge` */
export interface PairChallengeRequest {
  deviceId: string;
}

export interface PairChallengeResponse {
  challenge: string;
  expiresInMs: number;
}

/** `POST /pair/session`. Send the current bearer to renew it instead of getting a new one. */
export interface PairSessionRequest {
  deviceId: string;
  challenge: string;
  /** Ed25519 signature over `sessionSigningMessage`, base64url without padding. */
  signature: string;
}

export interface PairSessionResponse {
  token: string;
  /** A duration, so that the two clocks need not agree. */
  expiresInMs: number;
  timeMs: number;
  /** True when the bearer that was sent now lasts longer; false for a new session. */
  renewed: boolean;
}

/** `POST /pair/leave`, with the session's bearer and an empty object. */
export interface PairLeaveResponse {
  removed: true;
  /** False when the removal could not be written and will not survive a restart. */
  persisted: boolean;
}

/** `POST /product/profiles`, with the session's bearer. */
export interface MachineProfileRequest {
  /** A random UUID in lower case, kept by the browser per local profile. */
  profileId: string;
  name: string;
  /** `#RRGGBB` */
  color: string;
}

export interface MachineProfileResponse {
  spaceId: string;
}

export interface PairingLink {
  host: string;
  port: number;
  /** Normalized code, without a dash. */
  code: string;
  machineId: string;
}

/** Case and dashes are ignored. Undefined for anything that cannot be a code. */
export function normalizePairingCode(input: string): string | undefined {
  // Only ASCII letters change case here, so that C++ gives the same answer.
  const code = input.replaceAll("-", "").replace(/[a-z]/g, (letter) => letter.toUpperCase());
  if (code.length !== PAIRING_CODE_LENGTH) return undefined;
  for (const character of code) {
    if (!PAIRING_CODE_ALPHABET.includes(character)) return undefined;
  }
  return code;
}

/** `XXXX-XXXX`, the form a person reads. */
export function formatPairingCode(code: string): string {
  return code.slice(0, 4) + "-" + code.slice(4);
}

/**
 * Names from the other side go into terminals and pages. Control, direction
 * and format characters, characters that draw nothing, spaces other than the
 * ASCII one and lone surrogates are dropped, spaces at both ends are removed
 * and at most 64 code points stay. Empty means that nothing of the name can be
 * seen. Both sides apply this.
 */
export function sanitizeMachineName(input: string): string {
  let kept = "";
  let length = 0;
  for (const character of input) {
    const point = character.codePointAt(0)!;
    if (isForbiddenNamePoint(point)) continue;
    if (length === 0 && point === 0x20) continue;
    if (length === MACHINE_NAME_MAX_LENGTH) break;
    kept += character;
    length += 1;
  }
  return kept.replace(/ +$/, "");
}

// The same table as in the browser: control, direction and other format
// characters, characters that draw nothing, every space but the ASCII one, and
// surrogates.
const FORBIDDEN_NAME_RANGES: ReadonlyArray<readonly [number, number]> = [
  [0x0000, 0x001f], [0x007f, 0x00a0], [0x00ad, 0x00ad], [0x034f, 0x034f],
  [0x0600, 0x0605], [0x061c, 0x061c], [0x06dd, 0x06dd], [0x070f, 0x070f],
  [0x0890, 0x0891], [0x08e2, 0x08e2], [0x115f, 0x1160], [0x1680, 0x1680],
  [0x17b4, 0x17b5], [0x180b, 0x180f], [0x2000, 0x200f], [0x2028, 0x202f],
  [0x205f, 0x206f], [0x2800, 0x2800], [0x3000, 0x3000], [0x3164, 0x3164],
  [0xd800, 0xdfff], [0xfe00, 0xfe0f], [0xfeff, 0xfeff], [0xffa0, 0xffa0],
  [0xfff0, 0xfffb], [0x110bd, 0x110bd], [0x110cd, 0x110cd], [0x13430, 0x1343f],
  [0x1bca0, 0x1bca3], [0x1d173, 0x1d17a], [0xe0000, 0xe0fff]
];

function isForbiddenNamePoint(point: number): boolean {
  return FORBIDDEN_NAME_RANGES.some(([first, last]) => point >= first && point <= last);
}

export function formatPairingLink(link: PairingLink): string {
  return `${PAIRING_LINK_SCHEME}${link.host}:${link.port}#${link.code}.${link.machineId}`;
}

/**
 * The strict reading a browser uses: only a Tailscale IPv4 address with a port.
 * Undefined means "This is not a pairing link".
 */
export function parsePairingLink(input: string): PairingLink | undefined {
  const match = /^cloudchromium-pair:([0-9.]+):([1-9][0-9]{0,4})#([A-Za-z0-9-]+)\.([A-Za-z0-9_-]{43})$/
    .exec(input.replace(/^[ \t\r\n]+|[ \t\r\n]+$/g, ""));
  if (match === null) return undefined;
  const [, host, portText, codeText, machineId] = match as unknown as [string, string, string, string, string];
  const port = Number(portText);
  const code = normalizePairingCode(codeText);
  if (!isTailscaleIpv4(host) || port > 65_535 || code === undefined) return undefined;
  return { host, port, code, machineId };
}

/** Four plain decimal numbers in 100.64.0.0/10. */
export function isTailscaleIpv4(address: string): boolean {
  const parts = address.split(".");
  if (parts.length !== 4 || parts.some((part) => !/^(0|[1-9][0-9]{0,2})$/.test(part) || Number(part) > 255)) {
    return false;
  }
  return Number(parts[0]) === 100 && Number(parts[1]) >= 64 && Number(parts[1]) <= 127;
}

/**
 * The bytes a device signs: each field, the label first, as its length in 4
 * bytes (big endian) followed by the bytes. No two field lists give the same
 * message.
 */
export function encodeSignedFields(fields: readonly (string | Uint8Array)[]): Uint8Array {
  const encoded = fields.map((field) => typeof field === "string" ? new TextEncoder().encode(field) : field);
  const message = new Uint8Array(encoded.reduce((total, field) => total + 4 + field.byteLength, 0));
  const view = new DataView(message.buffer);
  let offset = 0;
  for (const field of encoded) {
    view.setUint32(offset, field.byteLength);
    message.set(field, offset + 4);
    offset += 4 + field.byteLength;
  }
  return message;
}

export function redeemSigningMessage(input: {
  machineId: string;
  /** SHA-256 of the normalized code (capitals, no dash). */
  codeHash: Uint8Array;
  /** Raw 32 bytes. */
  devicePublicKey: Uint8Array;
  /** Exactly as sent, before any cleaning. */
  deviceName: string;
}): Uint8Array {
  return encodeSignedFields([
    REDEEM_LABEL, input.machineId, input.codeHash, input.devicePublicKey, input.deviceName
  ]);
}

export function sessionSigningMessage(input: { machineId: string; challenge: string }): Uint8Array {
  return encodeSignedFields([SESSION_LABEL, input.machineId, input.challenge]);
}
