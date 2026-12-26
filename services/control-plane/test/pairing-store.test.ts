import { afterEach, describe, expect, test } from "bun:test";
import {
  createHash, createPrivateKey, createPublicKey, generateKeyPairSync, sign, X509Certificate, type KeyObject
} from "node:crypto";
import { mkdir, mkdtemp, readFile, rm, stat, symlink, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { connect, createServer } from "node:tls";
import {
  encodeSignedFields, PAIRING_CODE_ALPHABET, redeemSigningMessage, sessionSigningMessage
} from "@cloud-chrome/contracts";
import {
  generateMachineIdentity, machineIdOf, readMachineIdentity, writeMachineIdentity
} from "../src/auth/machine-identity";
import { MachineError, PairingStore } from "../src/auth/pairing-store";
import vectors from "../../../packages/contracts/vectors/machine-v1.json";

const MACHINE = "machine-id-for-tests";
const MINUTE = 60_000;
const DAY = 24 * 60 * MINUTE;

const directories: string[] = [];
afterEach(async () => {
  await Promise.all(directories.splice(0).map((directory) => rm(directory, { recursive: true, force: true })));
});

async function fixture(start = 1_000 * MINUTE) {
  const directory = await mkdtemp(join(tmpdir(), "cloud-chrome-pairing-"));
  directories.push(directory);
  const path = join(directory, "devices.json");
  let now = start;
  const open = () => PairingStore.open({ path, machineId: MACHINE, nowMs: () => now });
  return {
    directory, path, open, store: open(),
    now: () => now,
    advance: (ms: number) => { now += ms; }
  };
}

function browser() {
  const { privateKey, publicKey } = generateKeyPairSync("ed25519");
  const raw = publicKey.export({ type: "spki", format: "der" }).subarray(-32);
  const signature = (message: Uint8Array) => sign(null, message, privateKey).toString("base64url");
  return {
    publicKey: raw.toString("base64url"),
    /** A redeem request; `signed` changes what is signed without changing what is sent. */
    redeem(code: string, deviceName = "Laptop", signed: {
      machineId?: string; code?: string; publicKey?: Buffer; deviceName?: string;
    } = {}) {
      return {
        code, deviceName, devicePublicKey: raw.toString("base64url"),
        signature: signature(redeemSigningMessage({
          machineId: signed.machineId ?? MACHINE,
          codeHash: createHash("sha256").update((signed.code ?? code).replaceAll("-", "").toUpperCase()).digest(),
          devicePublicKey: signed.publicKey ?? raw,
          deviceName: signed.deviceName ?? deviceName
        }))
      };
    },
    session(deviceId: string, challenge: string, message = sessionSigningMessage({ machineId: MACHINE, challenge })) {
      return { deviceId, challenge, signature: signature(message) };
    }
  };
}

function refused(run: () => unknown): string {
  try {
    run();
  } catch (error) {
    if (error instanceof MachineError) return error.code;
    throw error;
  }
  return "accepted";
}

/** A code that is not the open one, and well formed. */
function otherCode(code: string, index = 0): string {
  const first = PAIRING_CODE_ALPHABET.indexOf(code[0]!);
  return PAIRING_CODE_ALPHABET[(first + 1 + (index % (PAIRING_CODE_ALPHABET.length - 1))) %
    PAIRING_CODE_ALPHABET.length]! + code.slice(1);
}

describe("pairing codes", () => {
  test("are eight characters of the alphabet, at most three open, and can be withdrawn", async () => {
    const { store, advance } = await fixture();
    const codes = [store.createCode(), store.createCode(), store.createCode()];
    for (const { code } of codes) {
      expect(code).toMatch(/^[ABCDEFGHJKMNPQRSTVWXYZ23456789]{8}$/);
    }
    expect(new Set(codes.map((entry) => entry.code)).size).toBe(3);
    expect(() => store.createCode()).toThrow("pairing_codes_limit");
    expect(store.cancelCode(codes[0]!.code.toLowerCase())).toBe(true);
    expect(refused(() => store.redeem(browser().redeem(codes[0]!.code), "a"))).toBe("PAIRING_CODE_INVALID");
    store.createCode();
    // A used code and an expired one no longer take a place.
    store.redeem(browser().redeem(codes[1]!.code), "a");
    store.createCode();
    advance(5 * MINUTE);
    store.createCode();
  });

  test("work for five minutes", async () => {
    const { store, advance, now } = await fixture();
    const early = store.createCode();
    expect(early.expiresAtMs).toBe(now() + 5 * MINUTE);
    const late = store.createCode();
    advance(5 * MINUTE - 1);
    expect(refused(() => store.redeem(browser().redeem(early.code), "a"))).toBe("accepted");
    advance(1);
    expect(refused(() => store.redeem(browser().redeem(late.code), "a"))).toBe("PAIRING_CODE_INVALID");
  });

  test("work once; a lost reply can be asked for again with the same key only", async () => {
    const { store, advance } = await fixture();
    const { code } = store.createCode();
    const laptop = browser();
    const first = store.redeem(laptop.redeem(code.slice(0, 4).toLowerCase() + "-" + code.slice(4)), "a");
    expect(first.replay).toBe(false);
    const again = store.redeem(laptop.redeem(code), "a");
    expect(again).toMatchObject({ replay: true, device: { id: first.device.id } });
    expect(refused(() => store.redeem(browser().redeem(code), "a"))).toBe("PAIRING_CODE_INVALID");
    expect(store.devices()).toHaveLength(1);
    advance(5 * MINUTE);
    expect(refused(() => store.redeem(laptop.redeem(code), "a"))).toBe("PAIRING_CODE_INVALID");
  });

  test("cannot bring a removed browser back", async () => {
    const { store } = await fixture();
    const { code } = store.createCode();
    const laptop = browser();
    const { device } = store.redeem(laptop.redeem(code), "a");
    expect(store.remove(device.id)).toEqual({ removed: true, persisted: true });
    expect(refused(() => store.redeem(laptop.redeem(code), "a"))).toBe("PAIRING_CODE_INVALID");
    expect(store.devices()).toEqual([]);
  });

  test("keep a paired key's device when it pairs again", async () => {
    const { store, advance } = await fixture();
    const laptop = browser();
    const first = store.redeem(laptop.redeem(store.createCode().code, "Laptop"), "a").device;
    advance(MINUTE);
    const second = store.redeem(laptop.redeem(store.createCode().code, "Renamed"), "b").device;
    expect(second).toMatchObject({ id: first.id, name: "Renamed", login: "b", pairedAtMs: first.pairedAtMs });
    expect(second.lastUsedAtMs).toBe(first.lastUsedAtMs + MINUTE);
    expect(store.devices()).toHaveLength(1);
  });

  test("store a name without control and direction characters", async () => {
    const { store } = await fixture();
    const sent = "Evil\u001b]0;title\u0007\u202eName" + "x".repeat(100);
    const { device } = store.redeem(browser().redeem(store.createCode().code, sent), "login\u202e@x\n");
    expect(device.name).toBe(("Evil]0;titleName" + "x".repeat(100)).slice(0, 64));
    expect(device.login).toBe("login@x");
    const nameless = store.redeem(browser().redeem(store.createCode().code, "\u0001"), "a").device;
    expect(nameless.name).toBe("Unnamed browser");
  });

  test("need a signature over every field, and a wrong one does not use up the code", async () => {
    const { store } = await fixture();
    const { code } = store.createCode();
    const laptop = browser();
    const other = browser();
    const changed = [
      laptop.redeem(code, "Laptop", { machineId: MACHINE + "x" }),
      laptop.redeem(code, "Laptop", { code: otherCode(code) }),
      laptop.redeem(code, "Laptop", { publicKey: Buffer.from(other.publicKey, "base64url") }),
      laptop.redeem(code, "Laptop", { deviceName: "Laptop " }),
      { ...laptop.redeem(code), deviceName: "Other" },
      { ...laptop.redeem(code), devicePublicKey: other.publicKey }
    ];
    for (const request of changed) {
      expect(refused(() => store.redeem(request, "a"))).toBe("SIGNATURE_INVALID");
    }
    expect(store.devices()).toEqual([]);
    expect(refused(() => store.redeem(laptop.redeem(code), "a"))).toBe("accepted");
  });

  test("refuse malformed requests", async () => {
    const { store } = await fixture();
    const good = browser().redeem(store.createCode().code);
    for (const request of [
      null, [], "x", {}, { ...good, code: 1 }, { ...good, deviceName: "" },
      { ...good, deviceName: "x".repeat(1_025) }, { ...good, devicePublicKey: good.devicePublicKey + "=" },
      { ...good, devicePublicKey: "AAAA" }, { ...good, signature: "AAAA" }, { ...good, signature: undefined }
    ]) {
      expect(refused(() => store.redeem(request, "a"))).toBe("INVALID_ARGUMENT");
    }
  });
});

describe("guessing limits", () => {
  test("stop a login after ten wrong codes until the minute ends", async () => {
    const { store, advance } = await fixture();
    const { code } = store.createCode();
    const laptop = browser();
    for (let index = 0; index < 9; index++) {
      expect(refused(() => store.redeem(laptop.redeem(otherCode(code, index)), "guesser")))
        .toBe("PAIRING_CODE_INVALID");
    }
    // A text that cannot be a code counts as a wrong one.
    expect(refused(() => store.redeem(laptop.redeem("nope"), "guesser"))).toBe("PAIRING_CODE_INVALID");
    // Now also the right code is refused, and only for that login.
    expect(refused(() => store.redeem(laptop.redeem(code), "guesser"))).toBe("RATE_LIMITED");
    advance(MINUTE);
    // Wrong tries did not burn the code.
    expect(refused(() => store.redeem(laptop.redeem(code), "guesser"))).toBe("accepted");
  });

  test("stop everyone's new pairings after a hundred wrong codes in a minute", async () => {
    const { store, advance } = await fixture();
    const { code } = store.createCode();
    const laptop = browser();
    let tried = 0;
    for (let login = 0; login < 20; login++) {
      for (let index = 0; index < 10; index++) {
        if (refused(() => store.redeem(laptop.redeem(otherCode(code, index)), "l" + login)) ===
            "PAIRING_CODE_INVALID") {
          tried += 1;
        }
      }
    }
    expect(tried).toBe(100);
    expect(refused(() => store.redeem(laptop.redeem(code), "newcomer"))).toBe("RATE_LIMITED");
    advance(MINUTE);
    expect(refused(() => store.redeem(laptop.redeem(code), "newcomer"))).toBe("accepted");
  });

  test("allow at most 600 guesses while a code lives", async () => {
    // A code made just before a minute ends touches six counting minutes.
    const { store, advance } = await fixture(1_000 * MINUTE + MINUTE - 1);
    const { code } = store.createCode();
    const laptop = browser();
    let tried = 0;
    for (let step = 0; step < 6; step++) {
      for (let index = 0; index < 120; index++) {
        if (refused(() => store.redeem(laptop.redeem(otherCode(code, index)), "l" + (index % 12))) ===
            "PAIRING_CODE_INVALID" && step * MINUTE < 5 * MINUTE + 1) {
          tried += 1;
        }
      }
      advance(step === 0 ? 1 : MINUTE);
    }
    expect(tried).toBeLessThanOrEqual(600);
  });
});

async function paired() {
  const context = await fixture();
  const laptop = browser();
  const { device } = context.store.redeem(laptop.redeem(context.store.createCode().code), "a");
  const challenge = (login = "a", deviceId = device.id) =>
    context.store.createChallenge({ deviceId }, login).challenge;
  return { ...context, laptop, device, challenge };
}

describe("challenges", () => {
  test("work once, for thirty seconds", async () => {
    const { store, laptop, device, challenge, advance } = await paired();
    const first = challenge();
    expect(store.useChallenge(laptop.session(device.id, first)).id).toBe(device.id);
    expect(refused(() => store.useChallenge(laptop.session(device.id, first)))).toBe("CHALLENGE_INVALID");
    const late = challenge();
    advance(30_000);
    expect(refused(() => store.useChallenge(laptop.session(device.id, late)))).toBe("CHALLENGE_INVALID");
    const inTime = challenge();
    advance(29_999);
    expect(refused(() => store.useChallenge(laptop.session(device.id, inTime)))).toBe("accepted");
  });

  test("belong to one device", async () => {
    const { store, laptop, device, challenge } = await paired();
    const other = browser();
    const second = store.redeem(other.redeem(store.createCode().code), "b").device;
    const forFirst = challenge();
    expect(refused(() => store.useChallenge(other.session(second.id, forFirst)))).toBe("CHALLENGE_INVALID");
    // Another device naming the challenge did not spend it.
    expect(refused(() => store.useChallenge(laptop.session(device.id, forFirst)))).toBe("accepted");
    expect(refused(() => store.createChallenge({ deviceId: "unknown" }, "a"))).toBe("DEVICE_REMOVED");
    expect(refused(() => store.useChallenge(laptop.session("unknown", challenge())))).toBe("DEVICE_REMOVED");
  });

  test("need the device's signature over every field", async () => {
    const { store, laptop, device, challenge } = await paired();
    const wrong = (message: (value: string) => Uint8Array, signer = laptop) => {
      const value = challenge();
      const request = signer.session(device.id, value, message(value));
      expect(refused(() => store.useChallenge(request))).toBe("SIGNATURE_INVALID");
      // A wrong signature spends the challenge.
      expect(refused(() => store.useChallenge(laptop.session(device.id, value)))).toBe("CHALLENGE_INVALID");
    };
    wrong((value) => sessionSigningMessage({ machineId: "other", challenge: value }));
    wrong((value) => sessionSigningMessage({ machineId: MACHINE, challenge: value + "x" }));
    wrong((value) => encodeSignedFields(["redeem-v1", MACHINE, value]));
    wrong((value) => sessionSigningMessage({ machineId: MACHINE, challenge: value }), browser());
  });

  test("are ten per login, the oldest dropped first, without a limit across logins", async () => {
    const { store, laptop, device, challenge } = await paired();
    const others = challenge("b");
    const first = challenge("a");
    const rest = Array.from({ length: 10 }, () => challenge("a"));
    expect(refused(() => store.useChallenge(laptop.session(device.id, first)))).toBe("CHALLENGE_INVALID");
    for (let login = 0; login < 30; login++) challenge("many" + login);
    for (const value of [others, ...rest]) {
      expect(refused(() => store.useChallenge(laptop.session(device.id, value)))).toBe("accepted");
    }
  });
});

describe("paired browsers over time and restarts", () => {
  test("survive a restart; codes and challenges do not", async () => {
    const { store, open, laptop, device, challenge, path, directory } = await paired();
    const unused = store.createCode().code;
    const pending = challenge();
    const contents = await readFile(path, "utf8");
    expect((await stat(path)).mode & 0o777).toBe(0o600);
    expect(contents).not.toContain(unused);
    expect(contents).not.toContain(pending);
    const restarted = open();
    expect(restarted.devices()).toEqual([device]);
    expect(refused(() => restarted.redeem(browser().redeem(unused), "a"))).toBe("PAIRING_CODE_INVALID");
    expect(refused(() => restarted.useChallenge(laptop.session(device.id, pending)))).toBe("CHALLENGE_INVALID");
    expect((await stat(directory)).isDirectory()).toBe(true);
  });

  test("expire after thirty days without use, and every session counts as use", async () => {
    const { store, laptop, device, challenge, advance, open } = await paired();
    advance(30 * DAY - 1);
    store.useChallenge(laptop.session(device.id, challenge()));
    advance(30 * DAY - 1);
    expect(store.devices()).toHaveLength(1);
    // The use was written: a restart counts from it.
    expect(open().device(device.id)).toBeDefined();
    advance(1);
    expect(refused(() => challenge())).toBe("DEVICE_REMOVED");
    expect(store.devices()).toEqual([]);
    expect(open().devices()).toEqual([]);
  });

  test("lapse 30 days after a clock that ran ahead was corrected", async () => {
    const real = Date.UTC(2026, 11, 26);
    const { store, open, advance, now } = await fixture(real + 3_650 * DAY);
    const laptop = browser();
    const { device } = store.redeem(laptop.redeem(store.createCode().code), "a");
    // The clock is put right. The saved last use lies ten years ahead.
    advance(-3_650 * DAY);
    expect(open().devices()[0]!.lastUsedAtMs).toBe(real);
    // Also without a restart, and it is written: a later one counts from the same time.
    expect(store.device(device.id)!.lastUsedAtMs).toBe(real);
    advance(30 * DAY - 1);
    expect(open().devices()).toHaveLength(1);
    advance(1);
    expect(now()).toBe(real + 30 * DAY);
    expect(open().devices()).toEqual([]);
    expect(store.devices()).toEqual([]);
  });

  test("do not lapse because a computer woke with a clock from long ago", async () => {
    const real = Date.UTC(2026, 11, 26);
    const { store, open, advance } = await fixture(real);
    store.redeem(browser().redeem(store.createCode().code), "a");
    advance(Date.UTC(2000, 0, 1) - real);
    expect(open().devices()[0]!.lastUsedAtMs).toBe(real);
    advance(real - Date.UTC(2000, 0, 1) + DAY);
    expect(open().devices()).toHaveLength(1);
  });

  test("refuse to start on a damaged file instead of starting empty", async () => {
    const { open, path } = await paired();
    const good = JSON.parse(await readFile(path, "utf8")) as { devices: Record<string, unknown>[] };
    const entry = good.devices[0]!;
    for (const contents of [
      "", "{", "[]", "null", '{"version":2,"devices":[]}', '{"version":1}',
      JSON.stringify({ version: 1, devices: [{ ...entry, publicKey: "short" }] }),
      JSON.stringify({ version: 1, devices: [{ ...entry, lastUsedAtMs: "soon" }] }),
      JSON.stringify({ version: 1, devices: [entry, entry] }),
      JSON.stringify({ version: 1, devices: [null] })
    ]) {
      await writeFile(path, contents);
      expect(open).toThrow("paired_devices_damaged");
      expect(await readFile(path, "utf8")).toBe(contents);
    }
    await rm(path);
    await writeFile(path + ".real", JSON.stringify(good));
    await symlink(path + ".real", path);
    expect(open).toThrow();
  });

  test("keep a code good when the pairing cannot be written, and end access even then", async () => {
    const { store, laptop, device, challenge, path } = await paired();
    const pending = challenge();
    const { code } = store.createCode();
    await rm(path);
    await mkdir(join(path, "in-the-way"), { recursive: true });
    const second = browser();
    expect(() => store.redeem(second.redeem(code), "a")).toThrow();
    expect(store.devices()).toHaveLength(1);
    expect(store.remove(device.id)).toEqual({ removed: true, persisted: false });
    expect(store.devices()).toEqual([]);
    expect(refused(() => store.useChallenge(laptop.session(device.id, pending)))).toBe("DEVICE_REMOVED");
    await rm(path, { recursive: true });
    expect(store.redeem(second.redeem(code), "a").replay).toBe(false);
    expect(store.remove("unknown")).toEqual({ removed: false, persisted: true });
  });
});

describe("machine identity", () => {
  test("is a P-256 key with its own certificate, kept in a private file", async () => {
    const { directory } = await fixture();
    const path = join(directory, "machine.json");
    expect(readMachineIdentity(path)).toBeUndefined();
    const identity = generateMachineIdentity("Studio\u202e Linux");
    expect(identity.name).toBe("Studio Linux");
    writeMachineIdentity(path, { ...identity, port: 7843 });
    expect((await stat(path)).mode & 0o777).toBe(0o600);
    expect(readMachineIdentity(path)).toEqual({ ...identity, port: 7843 });

    const certificate = new X509Certificate(identity.certificate);
    expect(machineIdOf(certificate.publicKey)).toBe(identity.machineId);
    expect(certificate.verify(certificate.publicKey)).toBe(true);
    expect(certificate.checkPrivateKey(createPrivateKey(identity.privateKey))).toBe(true);
    expect(certificate.ca).toBe(false);
    expect(new Date(certificate.validFrom).getUTCFullYear()).toBe(2000);
    expect(new Date(certificate.validTo).getUTCFullYear()).toBe(9999);
  });

  test("serves TLS 1.3, and a client reads back the same key", async () => {
    const identity = generateMachineIdentity("x");
    const server = createServer({ key: identity.privateKey, cert: identity.certificate }, (socket) => socket.end());
    await new Promise<void>((resolve) => server.listen(0, "127.0.0.1", resolve));
    try {
      const { port } = server.address() as { port: number };
      const [protocol, key] = await new Promise<[string | null, KeyObject]>((resolve, reject) => {
        const socket = connect({ host: "127.0.0.1", port, rejectUnauthorized: false }, () => {
          resolve([socket.getProtocol(), new X509Certificate(socket.getPeerCertificate().raw).publicKey]);
          socket.end();
        });
        socket.once("error", reject);
      });
      expect(protocol).toBe("TLSv1.3");
      expect(machineIdOf(key)).toBe(identity.machineId);
    } finally {
      server.close();
    }
  });

  test("refuses a damaged or mismatched file without quoting it", async () => {
    const { directory } = await fixture();
    const path = join(directory, "machine.json");
    const identity = generateMachineIdentity("x");
    const other = generateMachineIdentity("y");
    for (const contents of [
      "", "{", identity.privateKey,
      JSON.stringify({ version: 1, ...identity, machineId: other.machineId }),
      JSON.stringify({ version: 1, ...identity, certificate: other.certificate }),
      JSON.stringify({ version: 1, ...identity, port: 0 })
    ]) {
      await writeFile(path, contents, { mode: 0o600 });
      let message = "";
      try {
        readMachineIdentity(path);
      } catch (error) {
        message = (error as Error).message;
      }
      expect(message).toStartWith("machine_identity_damaged");
      expect(message).not.toContain("PRIVATE KEY");
    }
  });
});

describe("the pinned vectors", () => {
  test("are accepted by the store exactly as written", async () => {
    const { path } = await fixture();
    const store = PairingStore.open({ path, machineId: vectors.machine.machineId });
    // The store compares hashes, so the vector's code is put in place of a random one.
    const { code } = store.createCode();
    const internal = store as unknown as { codes: Array<{ hash: Buffer }> };
    expect(code).toHaveLength(8);
    internal.codes[0]!.hash = Buffer.from(vectors.redeem.codeHashHex, "hex");
    const request = vectors.exchanges.find((entry) => entry.path === "/pair/redeem")!.request;
    const { device } = store.redeem(request, "a");
    expect(device).toMatchObject({ publicKey: vectors.device.publicKey, name: vectors.redeem.deviceName });
    expect(createPublicKey(createPrivateKey({
      key: Buffer.concat([
        Buffer.from("302e020100300506032b657004220420", "hex"), Buffer.from(vectors.device.privateSeedHex, "hex")
      ]),
      format: "der", type: "pkcs8"
    })).export({ type: "spki", format: "der" }).subarray(-32).toString("base64url")).toBe(device.publicKey);
  });
});
