/**
 * The machine's one P-256 key and the certificate made from it. Browsers
 * remember the key, not the certificate, so no authority takes part and no
 * `openssl` is needed: the certificate is written here with `node:crypto`.
 */
import {
  createHash, createPrivateKey, createPublicKey, generateKeyPairSync, randomBytes, sign, X509Certificate,
  type KeyObject
} from "node:crypto";
import { sanitizeMachineName } from "@cloud-chrome/contracts";
import { readPrivateFile, writePrivateFile } from "../private-files";

export interface MachineIdentity {
  /** base64url SHA-256 of the public key's SubjectPublicKeyInfo. */
  readonly machineId: string;
  readonly name: string;
  /** PKCS#8 PEM. */
  readonly privateKey: string;
  /** PEM. */
  readonly certificate: string;
  /** The port the service listens on, kept once it was first used. */
  readonly port?: number;
}

export function machineIdOf(publicKey: KeyObject): string {
  return createHash("sha256").update(publicKey.export({ type: "spki", format: "der" })).digest("base64url");
}

export function generateMachineIdentity(name: string): MachineIdentity {
  const { privateKey, publicKey } = generateKeyPairSync("ec", { namedCurve: "prime256v1" });
  return {
    machineId: machineIdOf(publicKey),
    name: sanitizeMachineName(name) || "Linux computer",
    privateKey: privateKey.export({ type: "pkcs8", format: "pem" }).toString(),
    certificate: selfSignedCertificate(privateKey, publicKey)
  };
}

/** Undefined when the machine has no identity yet. A damaged file is an error, never a new key. */
export function readMachineIdentity(path: string): MachineIdentity | undefined {
  const contents = readPrivateFile(path);
  if (contents === undefined) return undefined;
  try {
    const value = JSON.parse(contents) as Record<string, unknown>;
    const { version, machineId, name, privateKey, certificate, port } = value;
    if (version !== 1 || typeof machineId !== "string" || typeof name !== "string" ||
        typeof privateKey !== "string" || typeof certificate !== "string" ||
        (port !== undefined && (!Number.isInteger(port) || (port as number) < 1 || (port as number) > 65_535))) {
      throw new Error("fields");
    }
    const key = createPrivateKey(privateKey);
    const publicKey = createPublicKey(key);
    if (key.asymmetricKeyType !== "ec" || key.asymmetricKeyDetails?.namedCurve !== "prime256v1" ||
        machineIdOf(publicKey) !== machineId ||
        machineIdOf(new X509Certificate(certificate).publicKey) !== machineId) {
      throw new Error("key");
    }
    return {
      machineId, name: sanitizeMachineName(name) || "Linux computer", privateKey, certificate,
      ...(port === undefined ? {} : { port: port as number })
    };
  } catch {
    // The reason is left out: parse errors can quote the file, and the file holds the key.
    throw new Error("machine_identity_damaged: restore " + path + " from a copy, or reset this machine");
  }
}

export function writeMachineIdentity(path: string, identity: MachineIdentity): void {
  writePrivateFile(path, JSON.stringify({ version: 1, ...identity }, null, 2) + "\n");
}

/**
 * A minimal X.509 v3 server certificate. It is valid from 2000 until 9999, so
 * that a wrong clock on either computer does no harm.
 */
export function selfSignedCertificate(privateKey: KeyObject, publicKey: KeyObject): string {
  const algorithm = sequence(objectIdentifier("1.2.840.10045.4.3.2"));
  const name = sequence(tagged(0x31, sequence(
    objectIdentifier("2.5.4.3"), tagged(0x0c, Buffer.from("CloudChromium machine"))
  )));
  const serial = randomBytes(16);
  // Positive, and without a leading zero byte.
  serial[0] = (serial[0]! & 0x3f) | 0x40;
  const extension = (identifier: string, value: Buffer) => sequence(
    objectIdentifier(identifier), tagged(0x01, Buffer.from([0xff])), tagged(0x04, value)
  );
  const body = sequence(
    tagged(0xa0, tagged(0x02, Buffer.from([2]))),
    tagged(0x02, serial),
    algorithm,
    name,
    sequence(tagged(0x17, Buffer.from("000101000000Z")), tagged(0x18, Buffer.from("99991231235959Z"))),
    name,
    publicKey.export({ type: "spki", format: "der" }),
    tagged(0xa3, sequence(
      // Not an authority; signs connections; only as a server.
      extension("2.5.29.19", sequence()),
      extension("2.5.29.15", tagged(0x03, Buffer.from([0x07, 0x80]))),
      extension("2.5.29.37", sequence(objectIdentifier("1.3.6.1.5.5.7.3.1")))
    ))
  );
  const signature = sign("sha256", body, privateKey);
  const certificate = sequence(body, algorithm, tagged(0x03, Buffer.concat([Buffer.from([0]), signature])));
  const lines = certificate.toString("base64").match(/.{1,64}/g)!;
  return "-----BEGIN CERTIFICATE-----\n" + lines.join("\n") + "\n-----END CERTIFICATE-----\n";
}

function tagged(tag: number, content: Buffer): Buffer {
  const length: number[] = [];
  if (content.length < 0x80) {
    length.push(content.length);
  } else {
    for (let rest = content.length; rest > 0; rest = Math.floor(rest / 256)) length.unshift(rest % 256);
    length.unshift(0x80 | length.length);
  }
  return Buffer.concat([Buffer.from([tag, ...length]), content]);
}

function sequence(...items: Buffer[]): Buffer {
  return tagged(0x30, Buffer.concat(items));
}

function objectIdentifier(dotted: string): Buffer {
  const [first, second, ...rest] = dotted.split(".").map(Number) as [number, number, ...number[]];
  const bytes = [first * 40 + second];
  for (const part of rest) {
    const digits = [part % 128];
    for (let value = Math.floor(part / 128); value > 0; value = Math.floor(value / 128)) {
      digits.unshift(0x80 | (value % 128));
    }
    bytes.push(...digits);
  }
  return tagged(0x06, Buffer.from(bytes));
}
