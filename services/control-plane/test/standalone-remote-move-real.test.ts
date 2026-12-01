import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { execFileSync } from "node:child_process";
import { fileURLToPath } from "node:url";
import { expect, test } from "bun:test";
import { createStandaloneControlPlaneAsync } from "../src/standalone-server";
import type { StandaloneControlPlane } from "../src/standalone-server";

const chrome = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
const cli = fileURLToPath(new URL("../../../apps/cli/src/entry.ts", import.meta.url));

test.skipIf(chrome === undefined)("CLI moves the existing local tab to a separate browser over pinned HTTPS", async () => {
  const root = await mkdtemp(join(tmpdir(), "cloud-chrome-remote-move-"));
  const cert = join(root, "gateway.crt");
  const key = join(root, "gateway.key");
  execFileSync("openssl", ["req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
    "-subj", "/CN=127.0.0.1", "-addext", "subjectAltName=IP:127.0.0.1",
    "-keyout", key, "-out", cert], { stdio: "ignore" });
  const site = Bun.serve({ hostname: "127.0.0.1", port: 0, fetch: () =>
    new Response("<title>existing-local-tab</title><body>URL-only transfer</body>", {
      headers: { "content-type": "text/html" }
    })
  });
  let remote: StandaloneControlPlane | undefined;
  let local: StandaloneControlPlane | undefined;
  let gateway: ReturnType<typeof Bun.serve> | undefined;
  try {
    remote = await createStandaloneControlPlaneAsync({
      authToken: "remote-" + crypto.randomUUID(), runtime: "chromium", hostname: "127.0.0.1", port: 0,
      chromeBinary: chrome!, userDataRoot: join(root, "remote-profile"), noSandbox: true,
      spaceId: "remote-space", teamId: "move-team", principalId: "move-owner"
    });
    gateway = Bun.serve({
      hostname: "127.0.0.1", port: 0, tls: { cert: Bun.file(cert), key: Bun.file(key) },
      fetch(request) {
        const upstream = new URL(new URL(request.url).pathname, remote!.commandUrl);
        return fetch(upstream, {
          method: request.method, headers: request.headers, body: request.body, redirect: "error"
        });
      }
    });
    const pinnedFetch = (input: RequestInfo | URL, init?: RequestInit) => fetch(input, {
      ...init,
      tls: { ca: Bun.file(cert), rejectUnauthorized: true }
    } as RequestInit);
    local = await createStandaloneControlPlaneAsync({
      authToken: "local-" + crypto.randomUUID(), runtime: "chromium", hostname: "127.0.0.1", port: 0,
      chromeBinary: chrome!, userDataRoot: join(root, "local-profile"), noSandbox: true,
      spaceId: "local-space", teamId: "move-team", principalId: "move-owner",
      remoteDestination: {
        endpoint: new URL("/commands", gateway.url).href,
        bearerToken: remote.authToken,
        spaceId: remote.spaceId,
        leaseEpoch: remote.epoch,
        runtimeGeneration: remote.runtimeGeneration,
        fetch: pinnedFetch
      }
    });
    const localPage = async () => {
      const response = await fetch(local!.commandUrl, {
        method: "POST", headers: { authorization: "Bearer " + local!.authToken, "content-type": "application/json" },
        body: JSON.stringify({ protocolVersion: "v1", requestId: crypto.randomUUID(), spaceId: local!.spaceId,
          method: "page.goto", pageId: local!.pageId, params: { url: new URL("/tab", site.url).href },
          expectedEpoch: local!.epoch, expectedRuntimeGeneration: local!.runtimeGeneration,
          deadlineMs: Date.now() + 15_000 })
      });
      expect((await response.json()).status).toBe("applied");
    };
    await localPage();
    const transferId = "cli-move-" + crypto.randomUUID();
    const child = Bun.spawn([
      process.execPath, "--no-env-file", cli, "move",
      "--source-space", local.spaceId, "--source-epoch", String(local.epoch),
      "--source-runtime-generation", String(local.runtimeGeneration),
      "--destination-space", remote.spaceId, "--destination-epoch", String(remote.epoch),
      "--destination-runtime-generation", String(remote.runtimeGeneration), "--transfer-id", transferId
    ], {
      env: { ...process.env, CLOUD_CHROME_COMMAND_URL: local.commandUrl.href,
        CLOUD_CHROME_AUTH_TOKEN: local.authToken }, stdout: "pipe", stderr: "pipe"
    });
    const [exitCode, stdout, stderr] = await Promise.all([
      child.exited, new Response(child.stdout).text(), new Response(child.stderr).text()
    ]);
    const cliResult = JSON.parse(stdout) as {
      status: string;
      transferId: string;
      result: { transferId: string; phase: string; sourceDocumentIdentity?: string;
        result?: { outcome?: string; reason?: string; sourceRetained?: boolean } };
    };
    expect({ exitCode, stderr }).toEqual({
      exitCode: cliResult.result.phase === "completed" ? 0 : 1, stderr: ""
    });
    expect(cliResult).toMatchObject({
      status: cliResult.result.phase === "completed" ? "completed" : "failed", transferId,
      result: { transferId } });
    expect(typeof cliResult.result.phase).toBe("string");
    const sourcePages = await (await fetch(local.commandUrl, {
      method: "POST", headers: { authorization: "Bearer " + local.authToken, "content-type": "application/json" },
      body: JSON.stringify({ protocolVersion: "v1", requestId: crypto.randomUUID(), spaceId: local.spaceId,
        method: "pages.list", params: {}, expectedEpoch: local.epoch,
        expectedRuntimeGeneration: local.runtimeGeneration, deadlineMs: Date.now() + 10_000 })
    })).json() as { result: { pages: Array<{ pageId: string; url: string }> } };
    const remotePages = await (await fetch(remote.commandUrl, {
      method: "POST", headers: { authorization: "Bearer " + remote.authToken, "content-type": "application/json" },
      body: JSON.stringify({ protocolVersion: "v1", requestId: crypto.randomUUID(), spaceId: remote.spaceId,
        method: "pages.list", params: {}, expectedEpoch: remote.epoch,
        expectedRuntimeGeneration: remote.runtimeGeneration, deadlineMs: Date.now() + 10_000 })
    })).json() as { result: { pages: Array<{ pageId: string; url: string; title: string }> } };
    if (process.env.CLOUD_CHROME_TEST_REQUIRE_ATOMIC_MOVE === "1") {
      const receipt = cliResult.result;
      expect(receipt.phase, JSON.stringify({
        phase: receipt.phase, outcome: receipt.result?.outcome, reason: receipt.result?.reason,
        hasSourceIdentity: receipt.sourceDocumentIdentity !== undefined
      })).toBe("completed");
    }
    if (cliResult.result.phase === "completed") {
      expect(sourcePages.result.pages).toHaveLength(1);
      expect(sourcePages.result.pages[0]?.url).toBe("about:blank");
      expect(sourcePages.result.pages[0]?.pageId).not.toBe(local.pageId);
    } else {
      expect(sourcePages.result.pages).toContainEqual(expect.objectContaining({ pageId: local.pageId }));
      expect(cliResult.result.result).toMatchObject({ outcome: "partial", sourceRetained: true });
    }
    expect(remotePages.result.pages).toHaveLength(2);
    expect(remotePages.result.pages.some((page) => page.url === new URL("/tab", site.url).href)).toBe(true);
    // Upstream compatibility builds report partial and preserve the source;
    // patched builds can close it with the browser-side document comparison.
  } finally {
    gateway?.stop(true);
    await Promise.allSettled([local?.stop(), remote?.stop()]);
    site.stop(true);
    await rm(root, { recursive: true, force: true });
  }
}, 120_000);
