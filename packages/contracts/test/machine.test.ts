import { describe, expect, test } from "bun:test";
import { createHash, createPrivateKey, createPublicKey, sign, verify, X509Certificate } from "node:crypto";
import {
  encodeSignedFields, formatPairingCode, formatPairingLink, isTailscaleIpv4, MACHINE_ERROR_STATUS,
  MACHINE_PROTOCOL, MACHINE_VIEWER_PROTOCOL, normalizePairingCode, PAIRING_CODE_ALPHABET, PAIRING_CODE_LENGTH,
  parsePairingLink, redeemSigningMessage, sanitizeMachineName, sessionSigningMessage
} from "../src";
import vectors from "../vectors/machine-v1.json";

const hex = (bytes: Uint8Array) => Buffer.from(bytes).toString("hex");

const devicePrivateKey = createPrivateKey({
  key: Buffer.concat([
    Buffer.from("302e020100300506032b657004220420", "hex"), Buffer.from(vectors.device.privateSeedHex, "hex")
  ]),
  format: "der", type: "pkcs8"
});
const devicePublicKey = createPublicKey(devicePrivateKey).export({ type: "spki", format: "der" }).subarray(-32);

describe("paired machine wire format", () => {
  test("states the protocol, alphabet and error statuses the vectors pin", () => {
    expect(MACHINE_PROTOCOL).toBe(vectors.protocol);
    expect(MACHINE_VIEWER_PROTOCOL).toBe(vectors.viewerProtocol);
    expect(PAIRING_CODE_ALPHABET).toBe(vectors.codeAlphabet);
    expect(PAIRING_CODE_LENGTH).toBe(vectors.codeLength);
    expect(vectors.errors).toEqual({ ...MACHINE_ERROR_STATUS });
  });

  test("reads a code without regard to case and dashes, and hashes it without them", () => {
    for (const entry of vectors.codes) {
      expect([entry.input, normalizePairingCode(entry.input) ?? null]).toEqual([entry.input, entry.normalized]);
      if (entry.normalized !== null) {
        expect(createHash("sha256").update(entry.normalized).digest("hex")).toBe(entry.sha256Hex!);
      }
    }
    expect(formatPairingCode("K7QM4XPD")).toBe("K7QM-4XPD");
  });

  test("removes control and direction characters from names and keeps 64 characters", () => {
    for (const entry of vectors.names) {
      expect(sanitizeMachineName(entry.input)).toBe(entry.sanitized);
    }
    for (const range of vectors.forbiddenNameCodePoints) {
      const [first, last] = range.split("-").map((part) => parseInt(part, 16)) as [number, number?];
      for (const point of [first, last ?? first]) {
        expect([range, sanitizeMachineName("a" + String.fromCharCode(point) + "b")]).toEqual([range, "ab"]);
      }
    }
    expect([...sanitizeMachineName("\u{1f5a5}".repeat(100))]).toHaveLength(64);
  });

  test("accepts only links to a Tailscale address", () => {
    for (const entry of vectors.links) {
      expect([entry.link, parsePairingLink(entry.link) ?? null]).toEqual([entry.link, entry.parsed]);
    }
    const parsed = vectors.links[0]!.parsed!;
    expect(formatPairingLink(parsed)).toBe(vectors.links[0]!.link);
    for (const [address, inside] of [
      ["100.64.0.0", true], ["100.127.255.255", true], ["100.63.255.255", false], ["100.128.0.0", false],
      ["10.0.0.1", false], ["100.100.1", false], ["100.100.1.256", false], ["100.0100.1.1", false]
    ] as const) {
      expect([address, isTailscaleIpv4(address)]).toEqual([address, inside]);
    }
  });

  test("identifies a machine by the SHA-256 of its certificate's public key", () => {
    const certificate = new X509Certificate(Buffer.from(vectors.machine.certificateDerBase64, "base64"));
    const spki = certificate.publicKey.export({ type: "spki", format: "der" });
    expect(spki.toString("base64")).toBe(vectors.machine.spkiDerBase64);
    expect(createHash("sha256").update(spki).digest("base64url")).toBe(vectors.machine.machineId);
    expect(certificate.verify(certificate.publicKey)).toBe(true);
  });

  test("signs each field with its length, after a fixed label", () => {
    expect(hex(encodeSignedFields(["ab", new Uint8Array([9])]))).toBe("0000000261620000000109");
    // The same bytes split differently are a different message.
    expect(hex(encodeSignedFields(["ab", "c"]))).not.toBe(hex(encodeSignedFields(["a", "bc"])));
    expect(devicePublicKey.toString("base64url")).toBe(vectors.device.publicKey);

    const codeHash = createHash("sha256").update(vectors.redeem.code).digest();
    expect(codeHash.toString("hex")).toBe(vectors.redeem.codeHashHex);
    const redeem = redeemSigningMessage({
      machineId: vectors.machine.machineId, codeHash, devicePublicKey, deviceName: vectors.redeem.deviceName
    });
    const session = sessionSigningMessage({
      machineId: vectors.machine.machineId, challenge: vectors.session.challenge
    });
    for (const [message, expected] of [[redeem, vectors.redeem], [session, vectors.session]] as const) {
      expect(hex(message)).toBe(expected.messageHex);
      // Ed25519 is deterministic, so another implementation must give these exact bytes.
      expect(sign(null, message, devicePrivateKey).toString("base64url")).toBe(expected.signature);
      expect(verify(null, message, createPublicKey(devicePrivateKey),
        Buffer.from(expected.signature, "base64url"))).toBe(true);
    }
  });

  test("its example requests carry the vectors' own signatures", () => {
    const exchange = (path: string) => vectors.exchanges.find((entry) => entry.path === path)!;
    expect(exchange("/pair/redeem").request).toMatchObject({
      signature: vectors.redeem.signature, deviceName: vectors.redeem.deviceName,
      devicePublicKey: vectors.device.publicKey
    });
    expect(exchange("/pair/session").request).toMatchObject({
      signature: vectors.session.signature, challenge: vectors.session.challenge
    });
  });
});
