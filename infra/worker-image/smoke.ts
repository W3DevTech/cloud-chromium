import assert from "node:assert/strict";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import process from "node:process";
import { fileURLToPath } from "node:url";
import type { CommandEnvelope, PageSummary, Receipt } from "../../packages/contracts/src";
import { decodeInlineDownload } from "../../packages/sdk/src";
import type { StandaloneSpaceSummary } from "../../services/control-plane/src/standalone-space-control";

const [image, seccompProfile, gatewayImage] = process.argv.slice(2);
if (!image) {
  throw new Error("Usage: bun infra/worker-image/smoke.ts IMAGE [SECCOMP_PROFILE] [CADDY_IMAGE]");
}
const prefix = "cloud-chromium-smoke-" + crypto.randomUUID().slice(0, 8);
const directory = await mkdtemp(join(tmpdir(), prefix));
const token = crypto.randomUUID();
const tokenPath = join(directory, "token");
const worker = prefix + "-worker";
const replacement = prefix + "-replacement";
const competingWorker = prefix + "-competing";
const fixture = prefix + "-fixture";
const network = prefix + "-network";
const clientNetwork = prefix + "-client-network";
const gateway = prefix + "-gateway";
const client = prefix + "-client";
const volume = prefix + "-state";
const browserPort = "8080/tcp";
const clientScript = fileURLToPath(new URL("./https-smoke-client.ts", import.meta.url));
const fixtureServer = `
  Bun.serve({
    hostname: "0.0.0.0",
    port: 8081,
    fetch(request) {
      const path = new URL(request.url).pathname;
      const account = path === "/a" ? "A" : path === "/b" ? "B" : undefined;
      const cookie = (request.headers.get("cookie") ?? "").match(/(?:^|; *)account=([AB])(?:;|$)/)?.[1];
      if (path === "/file") {
        if (!cookie) return new Response("no account", {status: 403});
        return new Response(new Uint8Array([0, cookie.charCodeAt(0), 255]), {
          headers: {"content-type": "application/octet-stream"}
        });
      }
      const headers = { "content-type": "text/html" };
      if (account) {
        headers["set-cookie"] = "account=" + account + "; Path=/; Max-Age=3600; HttpOnly; SameSite=Lax";
      }
      return new Response(
        "<script>" +
        (account ? "localStorage.setItem('account','" + account + "');" : "") +
        "document.title='" + (cookie ?? "none") + ":'+(localStorage.getItem('account')??'none');" +
        '</script><a id="file" href="/file" download="account.bin">Download</a>',
        { headers }
      );
    }
  });
`;

await writeFile(tokenPath, token + "\n", { mode: 0o444 });
try {
  docker("volume", "create", volume);
  docker("network", "create", ...(gatewayImage ? ["--internal"] : []), network);
  if (gatewayImage) {
    await startHttpsGateway(gatewayImage);
  }
  docker("create", "--name", fixture, "--network", network,
    "--network-alias", "fixture", "--entrypoint", "bun", image, "-e", fixtureServer);
  docker("start", fixture);
  const launchStart = performance.now();
  const first = await startWorker(worker);
  const launchMs = performance.now() - launchStart;
  if (gatewayImage) {
    assert.equal(remoteRequest({ kind: "isolation" }).value, true);
    assert.equal(remoteRequest({ kind: "untrusted-tls" }).value, true);
  }
  assert.equal((await clientRequest(first, "/spaces", undefined, "missing")).status, 401);
  assert.equal((await clientRequest(first, "/spaces", undefined, "wrong")).status, 401);
  const [source] = await request<StandaloneSpaceSummary[]>(first, "/spaces");
  assert.ok(source);
  runWorker(competingWorker, false);
  assert.equal(docker("wait", competingWorker), "1");
  assert.match(docker("logs", competingWorker), /control_plane_state_already_in_use/);
  const [afterRejectedWriter] = await request<StandaloneSpaceSummary[]>(first, "/spaces");
  assert.equal(afterRejectedWriter?.runtimeId, source.runtimeId);

  const target = await request<StandaloneSpaceSummary>(first, "/spaces", {});
  const opened = await runtime(first, target.spaceId, "open");
  assert.notEqual(source.profileRef, opened.profileRef);

  await navigate(first, source, "/a");
  await navigate(first, opened, "/b");
  verifySandboxedLaunch(worker);

  // Persist site state before deliberately killing the worker container.
  await Promise.all([runtime(first, source.spaceId, "stop"), runtime(first, opened.spaceId, "stop")]);
  const current = await Promise.all([runtime(first, source.spaceId, "open"), runtime(first, opened.spaceId, "open")]);
  await verifyProfiles(first, current);
  let viewerSamples: unknown;
  let commandRttMs: number[] = [];
  if (gatewayImage) {
    const stream = () => envelope(current[0]!, "page.stream", {});
    const result = remoteRequest({ kind: "viewer-reconnect", first: stream(), second: stream() });
    const viewerRuntime = (await request<StandaloneSpaceSummary[]>(first, "/spaces"))
      .find((space) => space.spaceId === source.spaceId);
    assert.equal(viewerRuntime?.runtimeId, current[0]!.runtimeId);
    assert.equal(viewerRuntime?.runtimeGeneration, current[0]!.runtimeGeneration);
    viewerSamples = result.value;
    commandRttMs = Array.from({ length: 12 }, () => {
      const sample = remoteRequest({
        kind: "request", path: "/commands", body: envelope(current[0]!, "pages.list", {})
      });
      assert.equal((sample.value as { status: string }).status, "applied");
      return sample.ms!;
    });
  }
  const stale = envelope(current[0]!, "page.goto", { url: "http://fixture:8081/b" });
  console.log("worker resource sample:", docker("stats", "--no-stream", "--format",
    "{{.CPUPerc}} CPU, {{.MemUsage}} memory, {{.PIDs}} processes", worker));

  docker("kill", "--signal", "KILL", worker);
  const recoveryStart = performance.now();
  assert.equal(docker("inspect", "--format", "{{.State.ExitCode}}", worker), "137");
  if (gatewayImage) {
    docker("rm", worker);
  }
  const second = await startWorker(replacement);
  const registryReadyMs = performance.now() - recoveryStart;
  const restored = await request<StandaloneSpaceSummary[]>(second, "/spaces");
  assert.equal(restored.length, 2);
  assert.ok(restored.every((space) => space.runtimeState === "stopped"));
  const restoredSource = restored.find((space) => space.spaceId === source.spaceId);
  const restoredTarget = restored.find((space) => space.spaceId === target.spaceId);
  assert.ok(restoredSource && restoredTarget);
  assert.equal(restoredSource.profileRef, source.profileRef);
  assert.equal(restoredTarget.profileRef, target.profileRef);
  assert.ok(restoredSource.runtimeGeneration > current[0]!.runtimeGeneration);
  assert.ok(restoredSource.lease.epoch > current[0]!.lease.epoch);
  const staleReceipt = await request<{ status: string; errorCode: string }>(second, "/commands", stale);
  assert.equal(staleReceipt.status, "failed");
  assert.equal(staleReceipt.errorCode, "RUNTIME_REPLACED");
  const reopened = await Promise.all([
    runtime(second, source.spaceId, "open"),
    runtime(second, target.spaceId, "open")
  ]);
  const staleLease = await request<{ errorCode: string }>(second, "/commands", {
    ...envelope(reopened[0]!, "page.goto", { url: "http://fixture:8081/b" }),
    expectedEpoch: current[0]!.lease.epoch
  });
  assert.equal(staleLease.errorCode, "LEASE_STALE");
  await verifyProfiles(second, reopened);
  if (gatewayImage) {
    console.log("HTTPS metrics:", JSON.stringify({
      launchMs: Math.round(launchMs),
      registryReadyMs: Math.round(registryReadyMs),
      profilesReadyMs: Math.round(performance.now() - recoveryStart),
      commandRttMs,
      viewerSamples
    }));
  }
  // Exchange only this smoke's two stopped profiles in its disposable volume.
  await Promise.all(reopened.map((space) => runtime(second, space.spaceId, "stop")));
  const profileRoot = "/var/lib/cloud-chromium/profiles";
  docker("exec", replacement, "bun", "-e", `
    import { rename } from "node:fs/promises";
    import { join } from "node:path";
    const [root, first, second] = process.argv.slice(1);
    const a = join(root, first), b = join(root, second), temporary = join(root, ".swap");
    await rename(a, temporary);
    await rename(b, a);
    await rename(temporary, b);
  `, profileRoot, source.profileRef, target.profileRef);
  for (const space of reopened) {
    const response = await clientRequest(second, "/spaces/" + space.spaceId + "/runtime", { action: "open" });
    assert.equal(response.status, 400);
    assert.equal((response.value as { errorCode: string }).errorCode, "INVALID_ARGUMENT");
  }
  console.log("PASS both swapped profile volumes were rejected before browser launch");
  console.log("PASS worker authentication, sandbox-enabled launch, two profiles, exclusive volume, SIGKILL replacement, stale authority");
} catch (error) {
  for (const name of [worker, replacement]) {
    const result = Bun.spawnSync(["docker", "logs", name], { stdout: "pipe", stderr: "pipe", timeout: 5_000 });
    if (result.success) {
      console.error(name + " server log:\n" + result.stderr.toString().trim());
    }
  }
  throw error;
} finally {
  for (const name of [worker, competingWorker, replacement, fixture, client, gateway]) {
    // Names are generated for this run. Remove only this smoke's containers.
    if (Bun.spawnSync(["docker", "inspect", name], { stdout: "ignore", stderr: "ignore", timeout: 10_000 }).success) {
      Bun.spawnSync(["docker", "rm", "--force", name], { stdout: "ignore", stderr: "ignore", timeout: 30_000 });
    }
  }
  Bun.spawnSync(["docker", "network", "rm", network], { stdout: "ignore", stderr: "ignore", timeout: 30_000 });
  Bun.spawnSync(["docker", "network", "rm", clientNetwork], { stdout: "ignore", stderr: "ignore", timeout: 30_000 });
  Bun.spawnSync(["docker", "volume", "rm", volume], { stdout: "ignore", stderr: "ignore", timeout: 30_000 });
  await rm(directory, { force: true, recursive: true });
}

async function startWorker(name: string): Promise<URL> {
  runWorker(name, !gatewayImage);
  let origin: URL;
  if (gatewayImage) {
    origin = new URL("https://worker.test");
  } else {
    try {
      const binding = docker("port", name, browserPort);
      assert.match(binding, /^127\.0\.0\.1:[0-9]+$/);
      origin = new URL("http://" + binding);
    } catch (error) {
      throw new Error("Worker did not publish its local API:\n" + docker("logs", name), { cause: error });
    }
  }
  const deadline = Date.now() + 25_000;
  while (Date.now() < deadline && docker("inspect", "--format", "{{.State.Running}}", name) === "true") {
    const ready = await clientRequest(origin, "/healthz", undefined, "missing")
      .then((response) => response.status === 200, () => false);
    if (ready) {
      return origin;
    }
    await Bun.sleep(150);
  }
  throw new Error("Worker did not become ready:\n" + docker("logs", name));
}

function runWorker(name: string, publish: boolean): void {
  docker("create", "--name", name, "--hostname", prefix, "--init", "--network", network,
    ...(gatewayImage && name !== competingWorker ? ["--network-alias", "worker-backend"] : []),
    ...(publish ? ["--publish", "127.0.0.1::" + browserPort] : []),
    "--shm-size", "512m",
    "--security-opt", "no-new-privileges=true",
    ...(seccompProfile ? ["--security-opt", "seccomp=" + seccompProfile] : []),
    "--mount", "type=volume,src=" + volume + ",dst=/var/lib/cloud-chromium",
    "--mount", "type=bind,src=" + tokenPath + ",dst=/run/secrets/cloud_chrome_auth_token,readonly",
    image!);
  docker("start", name);
}

async function startHttpsGateway(proxyImage: string): Promise<void> {
  const configPath = join(directory, "Caddyfile");
  const keyPath = join(directory, "worker.key");
  const certPath = join(directory, "worker.pem");
  const certificate = Bun.spawnSync(["openssl", "req", "-new", "-x509", "-newkey",
    "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes", "-days", "1",
    "-subj", "/CN=worker.test", "-addext", "subjectAltName=DNS:worker.test",
    "-keyout", keyPath, "-out", certPath], { stderr: "pipe" });
  assert.ok(certificate.success, certificate.stderr.toString());
  await writeFile(configPath, `{
  admin off
  auto_https disable_redirects
}
https://worker.test {
  tls /run/worker.pem /run/worker.key
  reverse_proxy worker-backend:8080
}
`);
  docker("network", "create", "--internal", clientNetwork);
  docker("create", "--name", gateway, "--network", network,
    "--mount", readOnly(configPath, "/etc/caddy/Caddyfile"),
    "--mount", readOnly(keyPath, "/run/worker.key"),
    "--mount", readOnly(certPath, "/run/worker.pem"), proxyImage);
  docker("network", "connect", "--alias", "worker.test", clientNetwork, gateway);
  docker("start", gateway);
  docker("create", "--name", client, "--network", clientNetwork,
    "--mount", readOnly(clientScript, "/run/https-smoke-client.ts"),
    "--mount", readOnly(certPath, "/run/worker.pem"),
    "--mount", readOnly(tokenPath, "/run/worker-token"),
    "--entrypoint", "bun", image!,
    "-e", "setInterval(() => {}, 3_600_000)");
  docker("start", client);
}

function readOnly(source: string, destination: string): string {
  return `type=bind,src=${source},dst=${destination},readonly`;
}

function remoteRequest(command: unknown): { status: number; value: unknown; ms?: number } {
  const result = Bun.spawnSync(["docker", "exec", "-i", client, "bun", "/run/https-smoke-client.ts"], {
    stdin: Buffer.from(JSON.stringify(command)), stdout: "pipe", stderr: "pipe", timeout: 45_000
  });
  if (!result.success) {
    const route = typeof command === "object" && command !== null && "path" in command ? String(command.path) : "viewer";
    throw new Error("HTTPS client check failed for " + route + ": " + result.stderr.toString().trim());
  }
  return JSON.parse(result.stdout.toString());
}

function docker(...args: string[]): string {
  const result = Bun.spawnSync(["docker", ...args], {
    stdout: "pipe",
    stderr: "pipe",
    timeout: 120_000
  });
  if (!result.success) {
    throw new Error("docker " + args[0] + " failed:\n" + result.stderr.toString(), {
      cause: result.error
    });
  }
  return result.stdout.toString().trim() + (args[0] === "logs" ? result.stderr.toString().trim() : "");
}

async function request<T>(origin: URL, path: string, body?: unknown): Promise<T> {
  const response = await clientRequest(origin, path, body);
  assert.ok(response.status >= 200 && response.status < 300,
    path + " returned " + response.status + " (" + JSON.stringify(response.value) + ")");
  return response.value as T;
}

async function clientRequest(
  origin: URL,
  path: string,
  body?: unknown,
  auth: "valid" | "missing" | "wrong" = "valid"
): Promise<{ status: number; value: unknown }> {
  if (gatewayImage) {
    return remoteRequest({ kind: "request", path, body, auth });
  }
  const response = await fetch(new URL(path, origin), {
    method: body === undefined ? "GET" : "POST",
    headers: {
      ...(auth === "missing" ? {} : { authorization: "Bearer " + (auth === "wrong" ? "invalid-token" : token) }),
      connection: "close",
      ...(body === undefined ? {} : { "content-type": "application/json" })
    },
    body: body === undefined ? undefined : JSON.stringify(body),
    signal: AbortSignal.timeout(20_000)
  });
  return { status: response.status, value: await response.json() };
}

function runtime(origin: URL, spaceId: string, action: "open" | "stop"): Promise<StandaloneSpaceSummary> {
  return request(origin, "/spaces/" + spaceId + "/runtime", { action });
}

function envelope(space: StandaloneSpaceSummary, method: string, params: unknown): CommandEnvelope {
  return {
    protocolVersion: "v1",
    requestId: crypto.randomUUID(),
    spaceId: space.spaceId,
    pageId: "page-1",
    expectedEpoch: space.lease.epoch,
    expectedRuntimeGeneration: space.runtimeGeneration,
    method,
    params,
    deadlineMs: Date.now() + 30_000
  };
}

async function navigate(origin: URL, space: StandaloneSpaceSummary, path: string): Promise<void> {
  const result = await request<{ status: string }>(
    origin, "/commands", envelope(space, "page.goto", { url: "http://fixture:8081" + path })
  );
  assert.equal(result.status, "applied");
}

async function verifyProfiles(origin: URL, [source, target]: StandaloneSpaceSummary[]): Promise<void> {
  assert.ok(source && target);
  for (const [space, title] of [[source, "A:A"], [target, "B:B"]] as const) {
    await navigate(origin, space, "/read");
    const { result } = await request<{ result: { pages: PageSummary[] } }>(
      origin, "/commands", envelope(space, "pages.list", {})
    );
    const page = result.pages.find((candidate) => candidate.pageId === "page-1");
    assert.ok(page);
    assert.equal(page.title, title);
    const artifact = decodeInlineDownload(await request<Receipt>(origin, "/commands", {
      ...envelope(space, "page.file_download", { selector: "#file" }),
      expectedDocumentGeneration: page.documentGeneration
    }));
    assert.equal(artifact.fileName, "account.bin");
    assert.deepEqual(artifact.bytes, new Uint8Array([0, title.charCodeAt(0), 255]));

  }
}

function verifySandboxedLaunch(name: string): void {
  const launched = Number(docker("exec", name, "bun", "-e", `
    import {readdirSync, readFileSync} from "node:fs";
    let browsers = 0;
    for (const pid of readdirSync("/proc").filter(x => /^\\d+$/.test(x))) {
      try {
        const args = readFileSync("/proc/" + pid + "/cmdline", "utf8").split("\\x00");
        if (args[0] === "/opt/browser/chrome" &&
            args.some(arg => arg.startsWith("--user-data-dir=")) &&
            !args.some(arg => arg.startsWith("--type=")) &&
            !args.includes("--no-sandbox")) browsers++;
      } catch {}
    }
    console.log(browsers);
  `));
  assert.equal(launched, 2, "Expected two browser processes launched with the sandbox enabled");
}
