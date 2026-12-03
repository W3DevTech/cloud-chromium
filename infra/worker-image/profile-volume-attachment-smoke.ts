import assert from "node:assert/strict";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import process from "node:process";
import type { StandaloneSpaceSummary } from "../../services/control-plane/src/standalone-space-control";

const [image, seccompProfile] = process.argv.slice(2);
if (!image) {
  throw new Error("Usage: bun infra/worker-image/profile-volume-attachment-smoke.ts IMAGE [SECCOMP_PROFILE]");
}

const prefix = "cloud-chromium-profile-volume-" + crypto.randomUUID();
const directory = await mkdtemp(join(tmpdir(), prefix));
const token = crypto.randomUUID();
const tokenPath = join(directory, "token");
const stateVolume = prefix + "-state";
const volumeA = prefix + "-profile-a";
const volumeB = prefix + "-profile-b";
const network = prefix + "-network";
const worker = prefix + "-worker";
const fixture = prefix + "-fixture";
const browserPort = "8080/tcp";
const fixtureServer = `
  Bun.serve({
    hostname: "0.0.0.0",
    port: 8081,
    fetch(request) {
      const path = new URL(request.url).pathname;
      const account = path === "/a" ? "A" : path === "/b" ? "B" : undefined;
      const cookie = (request.headers.get("cookie") ?? "").match(/(?:^|; *)account=([AB])(?:;|$)/)?.[1];
      const headers = { "content-type": "text/html" };
      if (account) headers["set-cookie"] = "account=" + account + "; Path=/; Max-Age=3600; HttpOnly; SameSite=Lax";
      return new Response("<script>" + (account ? "localStorage.setItem('account','" + account + "');" : "") +
        "document.title='" + (cookie ?? "none") + ":'+(localStorage.getItem('account')??'none');</script>", { headers });
    }
  });
`;

await writeFile(tokenPath, token + "\n", { mode: 0o444 });
try {
  console.log("profile volume smoke resources:", JSON.stringify({ prefix, stateVolume, volumeA, volumeB, network }));
  for (const volume of [stateVolume, volumeA, volumeB]) docker("volume", "create", volume);
  initializeProfileVolume(volumeA);
  initializeProfileVolume(volumeB);
  docker("network", "create", network);
  docker("create", "--name", fixture, "--network", network, "--network-alias", "fixture",
    "--entrypoint", "bun", image!, "-e", fixtureServer);
  docker("start", fixture);

  // Create and persist the real Space records before their profile volumes are mounted.
  let origin = await startWorker("seed", []);
  const firstSpaces = await request<StandaloneSpaceSummary[]>(origin, "/spaces");
  assert.equal(firstSpaces.length, 1);
  const first = firstSpaces[0]!;
  const second = await request<StandaloneSpaceSummary>(origin, "/spaces", {});
  assert.notEqual(first.profileRef, second.profileRef);
  const stateSpaces = [first, second];
  await stopWorker("seed");

  const correctMounts = [
    { profileRef: first.profileRef, volume: volumeA },
    { profileRef: second.profileRef, volume: volumeB }
  ];
  origin = await startWorker("baseline", correctMounts);
  const baseline = await Promise.all(stateSpaces.map((space) => openSpace(origin, space.spaceId)));
  assert.ok(baseline.every((space) => space.runtimeState === "running"));
  assert.equal(browserCount(), 2);
  await Promise.all(baseline.map((space, index) => navigate(origin, space, index === 0 ? "/a" : "/b")));
  await verifyIndependentAccounts(origin, baseline);
  console.log("PASS both distinct named profile volumes opened with their matching Space bindings");
  await Promise.all(stateSpaces.map((space) => request(origin, "/spaces/" + space.spaceId + "/runtime", { action: "stop" })));
  await stopWorker("baseline");

  // Cold-start the worker with its saved control state and the two profile volumes exchanged.
  const swappedMounts = [
    { profileRef: first.profileRef, volume: volumeB },
    { profileRef: second.profileRef, volume: volumeA }
  ];
  origin = await startWorker("swapped", swappedMounts);
  const afterSwap = await request<StandaloneSpaceSummary[]>(origin, "/spaces");
  assert.deepEqual(afterSwap.map((space) => [space.spaceId, space.profileRef]),
    stateSpaces.map((space) => [space.spaceId, space.profileRef]));
  for (const space of stateSpaces) {
    const response = await responseFor(origin, "/spaces/" + space.spaceId + "/runtime", { action: "open" });
    assert.equal(response.status, 400);
    assert.equal((response.value as { errorCode: string }).errorCode, "INVALID_ARGUMENT");
  }
  assert.equal(browserCount(), 0, "Wrong-volume mounts must fail before Chromium launch");
  console.log("PASS both exchanged named volumes were rejected before browser launch");
  await stopWorker("swapped");

  // Restore the original mounts against the same registry volume and verify both Spaces recover.
  origin = await startWorker("restored", correctMounts);
  const restored = await request<StandaloneSpaceSummary[]>(origin, "/spaces");
  assert.deepEqual(restored.map((space) => [space.spaceId, space.profileRef]),
    stateSpaces.map((space) => [space.spaceId, space.profileRef]));
  const reopened = await Promise.all(stateSpaces.map((space) => openSpace(origin, space.spaceId)));
  assert.ok(reopened.every((space) => space.runtimeState === "running"));
  assert.equal(browserCount(), 2);
  await verifyIndependentAccounts(origin, reopened);
  await Promise.all(reopened.map((space) => request(origin, "/spaces/" + space.spaceId + "/runtime", { action: "stop" })));
  console.log("PASS restoring the original named volumes reopened both saved Spaces");
} catch (error) {
  for (const name of [worker, fixture]) {
    const result = Bun.spawnSync(["docker", "logs", name], { stdout: "pipe", stderr: "pipe", timeout: 5_000 });
    if (result.success) console.error(name + " server log:\n" + result.stderr.toString().trim());
  }
  throw error;
} finally {
  for (const name of [worker, fixture]) {
    if (Bun.spawnSync(["docker", "inspect", name], { stdout: "ignore", stderr: "ignore" }).success) {
      Bun.spawnSync(["docker", "rm", "--force", name], { stdout: "ignore", stderr: "ignore", timeout: 30_000 });
    }
  }
  dockerQuiet("network", "rm", network);
  for (const volume of [stateVolume, volumeA, volumeB]) dockerQuiet("volume", "rm", volume);
  await rm(directory, { force: true, recursive: true });
}

async function startWorker(phase: string, profileMounts: Array<{ profileRef: string; volume: string }>): Promise<URL> {
  const args = ["create", "--name", worker, "--hostname", "worker", "--init", "--network", network,
    "--publish", "127.0.0.1::" + browserPort, "--shm-size", "512m",
    "--security-opt", "no-new-privileges=true"];
  if (seccompProfile) args.push("--security-opt", "seccomp=" + seccompProfile);
  args.push("--mount", "type=volume,src=" + stateVolume + ",dst=/var/lib/cloud-chromium");
  for (const mount of profileMounts) {
    args.push("--mount", "type=volume,src=" + mount.volume + ",dst=/var/lib/cloud-chromium/profiles/" + mount.profileRef);
  }
  args.push("--mount", "type=bind,src=" + tokenPath + ",dst=/run/secrets/cloud_chrome_auth_token,readonly", image!);
  docker(...args);
  docker("start", worker);
  const binding = docker("port", worker, browserPort);
  assert.match(binding, /^127\.0\.0\.1:[0-9]+$/);
  const origin = new URL("http://" + binding);
  const deadline = Date.now() + 30_000;
  while (Date.now() < deadline && docker("inspect", "--format", "{{.State.Running}}", worker) === "true") {
    if (await responseFor(origin, "/healthz", undefined, "missing").then((response) => response.status === 200, () => false)) {
      console.log("worker phase ready:", phase);
      return origin;
    }
    await Bun.sleep(200);
  }
  throw new Error("Worker failed to become ready in phase " + phase + ":\n" + docker("logs", worker));
}

async function stopWorker(phase: string): Promise<void> {
  const result = Bun.spawnSync(["docker", "stop", "--time", "20", worker], {
    stdout: "pipe", stderr: "pipe", timeout: 30_000
  });
  assert.ok(result.success, "Could not stop worker for " + phase + ": " + result.stderr.toString());
  docker("rm", worker);
}

async function openSpace(origin: URL, spaceId: string): Promise<StandaloneSpaceSummary> {
  return request(origin, "/spaces/" + spaceId + "/runtime", { action: "open" });
}

async function navigate(origin: URL, space: StandaloneSpaceSummary, path: string): Promise<void> {
  const result = await request<{ status: string }>(origin, "/commands", envelope(space, "page.goto", {
    url: "http://fixture:8081" + path
  }));
  assert.equal(result.status, "applied");
}

async function verifyIndependentAccounts(origin: URL, spaces: StandaloneSpaceSummary[]): Promise<void> {
  for (const [index, space] of spaces.entries()) {
    await navigate(origin, space, "/read");
    const response = await request<{ result: { pages: Array<{ pageId: string; title: string }> } }>(
      origin, "/commands", envelope(space, "pages.list", {})
    );
    const page = response.result.pages.find((candidate) => candidate.pageId === "page-1");
    assert.ok(page);
    assert.equal(page.title, index === 0 ? "A:A" : "B:B");
  }
}

function envelope(space: StandaloneSpaceSummary, method: string, params: unknown) {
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

function browserCount(): number {
  return Number(docker("exec", worker, "bun", "-e", `
    import {readdirSync, readFileSync} from "node:fs";
    let browsers = 0;
    for (const pid of readdirSync("/proc").filter(x => /^\\d+$/.test(x))) {
      try {
        const args = readFileSync("/proc/" + pid + "/cmdline", "utf8").split("\\x00");
        if (args[0] === "/opt/browser/chrome" && args.some(arg => arg.startsWith("--user-data-dir=")) &&
            !args.some(arg => arg.startsWith("--type="))) browsers++;
      } catch {}
    }
    console.log(browsers);
  `));
}

async function request<T = unknown>(origin: URL, path: string, body?: unknown): Promise<T> {
  const response = await responseFor(origin, path, body);
  assert.ok(response.status >= 200 && response.status < 300,
    path + " returned HTTP " + response.status + ": " + JSON.stringify(response.value));
  return response.value as T;
}

async function responseFor(origin: URL, path: string, body?: unknown, auth: "valid" | "missing" = "valid"):
  Promise<{ status: number; value: unknown }> {
  const response = await fetch(new URL(path, origin), {
    method: body === undefined ? "GET" : "POST",
    headers: {
      ...(auth === "valid" ? { authorization: "Bearer " + token } : {}),
      connection: "close",
      ...(body === undefined ? {} : { "content-type": "application/json" })
    },
    body: body === undefined ? undefined : JSON.stringify(body),
    signal: AbortSignal.timeout(25_000)
  });
  return { status: response.status, value: await response.json() };
}

function docker(...args: string[]): string {
  const result = Bun.spawnSync(["docker", ...args], { stdout: "pipe", stderr: "pipe", timeout: 120_000 });
  if (!result.success) throw new Error("docker " + args[0] + " failed: " + result.stderr.toString().trim());
  return result.stdout.toString().trim();
}

function dockerQuiet(...args: string[]): void {
  Bun.spawnSync(["docker", ...args], { stdout: "ignore", stderr: "ignore", timeout: 30_000 });
}

function initializeProfileVolume(volume: string): void {
  docker("run", "--rm", "--user", "0:0", "--entrypoint", "sh",
    "--mount", "type=volume,src=" + volume + ",dst=/profile", image!,
    "-c", "chown 1000:1000 /profile && chmod 0700 /profile");
}
