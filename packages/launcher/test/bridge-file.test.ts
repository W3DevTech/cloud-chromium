import { afterEach, expect, test } from "bun:test";
import { mkdtempSync, rmSync, statSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { readNativeBridgeSecretFile } from "../../../services/control-plane/src/native-bridge-secret";
import { BRIDGE_FILE_PREFIX, nativeBridgeToken } from "../src";

const dirs: string[] = [];
afterEach(() => { for (const dir of dirs.splice(0)) rmSync(dir, { recursive: true, force: true }); });

test("the start-command prefix leaves a bridge file the worker accepts", async () => {
  const state = mkdtempSync(join(tmpdir(), "bridge-state-"));
  dirs.push(state);
  const token = await nativeBridgeToken("launcher-secret-that-is-at-least-32-chars", "bx_abc123");
  // The real start command runs with the same shell semantics as boat's `run`.
  const script = BRIDGE_FILE_PREFIX + 'printf "%s|%s" "$CLOUD_CHROME_NATIVE_BRIDGE_TOKEN_FILE" "${CLOUD_CHROME_BRIDGE_VALUE:-unset}"';
  const run = Bun.spawnSync(["bash", "-c", script], {
    env: { PATH: process.env.PATH!, HOME: state, CLOUD_CHROME_STATE_DIR: state, CLOUD_CHROME_BRIDGE_VALUE: token }
  });
  expect(run.exitCode).toBe(0);
  const [file, leftover] = run.stdout.toString().split("|");
  expect(leftover).toBe("unset");
  expect(file).toBe(join(state, "bridge", "native-bridge.token"));
  expect(statSync(file!).mode & 0o777).toBe(0o600);
  expect(readNativeBridgeSecretFile(file!)).toBe(token);

  // A second start (a resumed sandbox) rewrites the same file cleanly.
  expect(Bun.spawnSync(["bash", "-c", script], {
    env: { PATH: process.env.PATH!, HOME: state, CLOUD_CHROME_STATE_DIR: state, CLOUD_CHROME_BRIDGE_VALUE: token }
  }).exitCode).toBe(0);
  expect(readNativeBridgeSecretFile(file!)).toBe(token);
});
