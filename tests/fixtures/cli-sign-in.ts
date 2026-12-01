import assert from "node:assert/strict";
import { join } from "node:path";
import { authorizeDex, redirectUri, type FixtureLogin } from "./dex-login";

/** Drive the real sign-in process through its printed URL and loopback callback. */
export async function signInThroughFixture(
  commandUrl: URL, destination: string, user: FixtureLogin, issuer: URL, caPath: string,
): Promise<void> {
  const child = Bun.spawn([process.execPath, "--no-env-file",
    join(import.meta.dir, "../../services/auth-server/sign-in.ts"),
    commandUrl.href, destination, redirectUri.href,
  ], { stdout: "pipe", stderr: "ignore", env: { ...process.env, NODE_EXTRA_CA_CERTS: caPath } });
  const reader = child.stdout.getReader();
  const timer = setTimeout(() => child.kill(), 60_000);
  try {
    let line = "";
    const decoder = new TextDecoder();
    while (!line.includes("\n")) {
      const chunk = await reader.read();
      if (chunk.done || line.length > 16_384) throw new Error("Missing CLI authorization URL");
      line += decoder.decode(chunk.value, { stream: true });
    }
    const callback = await authorizeDex({ authorizationUrl: line.split("\n", 1)[0]! }, user, issuer);
    const wrongState = new URL(callback);
    wrongState.searchParams.set("state", "invalid-state");
    const invoke = async (url: URL) => {
      const response = await fetch(url, { redirect: "error", signal: AbortSignal.timeout(10_000) });
      await response.body?.cancel();
      return response.status;
    };
    assert.equal(await invoke(wrongState), 400, "CLI accepted a mismatched OAuth state");
    assert.equal(await invoke(callback), 200, "CLI did not accept the Dex callback");
    assert.equal(await child.exited, 0, "CLI could not save the product session");
  } finally {
    clearTimeout(timer);
    reader.releaseLock();
    if (child.exitCode === null) child.kill();
    await child.exited;
  }
}
