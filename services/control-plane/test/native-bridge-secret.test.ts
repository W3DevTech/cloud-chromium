import { afterEach, describe, expect, test } from "bun:test";
import { chmodSync, mkdtempSync, rmSync, symlinkSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import {
  createNativeBridgeSecretFile,
  readNativeBridgeSecretFile,
} from "../src/native-bridge-secret";
import { standaloneConfigFromEnvironment } from "../src/standalone-server";

const created: Array<{ dispose(): void }> = [];
afterEach(() => {
  for (const secret of created.splice(0)) secret.dispose();
});

describe("native bridge secret files", () => {
  test("creates an opaque token in an owner-only run directory and reads it", () => {
    const secret = createNativeBridgeSecretFile();
    created.push(secret);
    const token = readNativeBridgeSecretFile(secret.path);
    expect(token).toMatch(/^[A-Za-z0-9_-]{32,128}$/);
    expect(standaloneConfigFromEnvironment({
      CLOUD_CHROME_AUTH_TOKEN: "local-control-token",
      CLOUD_CHROME_NATIVE_BRIDGE_TOKEN_FILE: secret.path
    }).nativeBridgeToken).toBe(token);
  });

  test("rejects unsafe directory modes, file modes, and symlinks", () => {
    const unsafeDirectory = mkdtempSync(join(tmpdir(), "cloud-chrome-bridge-test-"));
    try {
      chmodSync(unsafeDirectory, 0o755);
      const unsafePath = join(unsafeDirectory, "token");
      writeFileSync(unsafePath, "a".repeat(43), { mode: 0o600 });
      expect(() => readNativeBridgeSecretFile(unsafePath))
        .toThrow("native_bridge_secret_directory_unsafe");
      chmodSync(unsafeDirectory, 0o700);
      chmodSync(unsafePath, 0o644);
      expect(() => readNativeBridgeSecretFile(unsafePath))
        .toThrow("native_bridge_secret_file_unsafe");
      chmodSync(unsafePath, 0o600);
      const linkPath = join(unsafeDirectory, "linked-token");
      symlinkSync(unsafePath, linkPath);
      expect(() => readNativeBridgeSecretFile(linkPath))
        .toThrow("native_bridge_secret_file_unsafe");
    } finally {
      chmodSync(unsafeDirectory, 0o700);
      rmSync(unsafeDirectory, { recursive: true, force: true });
    }
  });

  test("rejects a raw bridge token in environment configuration", () => {
    expect(() => standaloneConfigFromEnvironment({
      CLOUD_CHROME_AUTH_TOKEN: "local-control-token",
      CLOUD_CHROME_NATIVE_BRIDGE_TOKEN: "raw-secret"
    })).toThrow("use a private token file");
  });
});
