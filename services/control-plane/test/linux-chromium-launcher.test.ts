import { expect, test } from "bun:test";
import { once } from "node:events";
import { spawn } from "node:child_process";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import process from "node:process";
import { fileURLToPath } from "node:url";
import { ChromiumRuntime } from "../src/chromium-runtime";
import { launchGuardedChromium } from "../src/posix-chromium-launcher";

const parentFixture = fileURLToPath(new URL("./fixtures/linux-worker-parent.ts", import.meta.url));
const workerFixture = fileURLToPath(new URL("./fixtures/linux-worker-fixture.ts", import.meta.url));
const guardedPlatform = process.platform === "linux" || process.platform === "darwin";
const executablePath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;

test.skipIf(!guardedPlatform)(
  "profile writer refuses concurrent launch and recovers after control-plane SIGKILL",
  async () => {
    const directory = await mkdtemp(join(tmpdir(), "cloud-chromium-guard-test-"));
    const otherDirectory = await mkdtemp(join(tmpdir(), "cloud-chromium-guard-other-"));
    const manifest = join(directory, "fixture-processes.json");
    const portFile = join(directory, "DevToolsActivePort");
    const launchFixture = (profile: string, fixtureManifest: string) =>
      launchGuardedChromium(profile, true, [process.execPath, workerFixture, fixtureManifest], 20_000);

    const parent = spawn(process.execPath, [parentFixture, directory], {
      stdio: ["ignore", "pipe", "pipe"]
    });
    const parentClosed = once(parent, "close");
    const children = new Set<Awaited<ReturnType<typeof launchGuardedChromium>>>();
    try {
      expect(await readStartup(parent.stdout, parentClosed)).toBe("launch returned\n");
      const original = await poll(async () => readProcessManifest(manifest));
      expect(await running(original.main)).toBe(true);
      expect(await running(original.descendant)).toBe(true);

      await writeFile(portFile, "existing-runtime");
      await expect(launchFixture(directory, manifest))
        .rejects.toThrow("chromium_profile_writer_already_running");
      expect(await readFile(portFile, "utf8")).toBe("existing-runtime");

      const unrelatedManifest = join(otherDirectory, "fixture-processes.json");
      const unrelated = await launchFixture(otherDirectory, unrelatedManifest);
      children.add(unrelated);
      const other = await poll(async () => readProcessManifest(unrelatedManifest));

      parent.kill("SIGKILL");
      expect(await parentClosed).toEqual([null, "SIGKILL"]);
      const successor = await poll(async () => {
        try {
          return await launchFixture(directory, manifest);
        } catch (error) {
          if (error instanceof Error && error.message === "chromium_profile_writer_already_running") {
            return undefined;
          }
          throw error;
        }
      });
      children.add(successor);
      expect(await running(original.main)).toBe(false);
      expect(await running(original.descendant)).toBe(false);
      expect(await running(other.main)).toBe(true);
      expect(await running(other.descendant)).toBe(true);
      await expect(readFile(portFile)).rejects.toMatchObject({ code: "ENOENT" });
      const replacement = await poll(async () => {
        const record = await readProcessManifest(manifest);
        return record?.main === original.main ? undefined : record;
      });
      expect(await running(replacement.main)).toBe(true);
    } finally {
      parent.kill("SIGKILL");
      await parentClosed;
      for (const child of children) {
        child.kill();
      }
      await Promise.all([...children].map((child) => child.exited));
      await Promise.all([
        rm(directory, { recursive: true, force: true }),
        rm(otherDirectory, { recursive: true, force: true })
      ]);
    }
  },
  60_000
);

test.skipIf(!guardedPlatform)("worker exit ends DevTools discovery on fixed and ephemeral ports", async () => {
  const directory = await mkdtemp(join(tmpdir(), "cloud-chromium-startup-exit-"));
  const executablePath = join(directory, "exit-after-spawn");
  const server = Bun.serve({
    hostname: "127.0.0.1", port: 0,
    fetch: () => new Promise<Response>(() => {})
  });
  try {
    await writeFile(executablePath, "#!/bin/sh\nsleep 0.3\nexit 17\n", { mode: 0o700 });
    for (const cdpPort of [0, server.port!]) {
      await expect(ChromiumRuntime.launch({
        executablePath, userDataDir: directory, cdpPort, headless: true, noSandbox: true,
        viewportWidth: 800, viewportHeight: 600, startupTimeoutMs: 30_000
      })).rejects.toThrow("chromium_exited_before_devtools_ready");
    }
  } finally {
    server.stop(true);
    await rm(directory, { recursive: true, force: true });
  }
}, 10_000);

test.skipIf(!guardedPlatform || executablePath === undefined)(
  "real Chromium startup replaces the profile writer after the launcher is killed",
  async () => {
    const directory = await mkdtemp(join(tmpdir(), "cloud-chromium-guard-real-"));
    const config = {
      executablePath: executablePath!,
      userDataDir: directory,
      cdpPort: 0,
      headless: true,
      noSandbox: true,
      viewportWidth: 800,
      viewportHeight: 600,
      startupTimeoutMs: 30_000
    };
    const parent = spawn(process.execPath, [parentFixture, directory, config.executablePath], {
      stdio: ["ignore", "pipe", "pipe"]
    });
    const parentClosed = once(parent, "close");
    let successor: ChromiumRuntime | undefined;
    try {
      const port = Number(await readStartup(parent.stdout, parentClosed));
      const before = await browserEndpoint(port);
      expect(before).toMatch(/^ws:\/\/127\.0\.0\.1:/);
      await expect(ChromiumRuntime.launch(config))
        .rejects.toThrow("chromium_profile_writer_already_running");
      expect(await browserEndpoint(port)).toBe(before);

      parent.kill("SIGKILL");
      expect(await parentClosed).toEqual([null, "SIGKILL"]);
      successor = await poll(async () => {
        try {
          return await ChromiumRuntime.launch(config);
        } catch (error) {
          if (error instanceof Error && error.message === "chromium_profile_writer_already_running") {
            return undefined;
          }
          throw error;
        }
      });
      const after = await browserEndpoint(successor.cdpPort!);
      expect(after).toMatch(/^ws:\/\/127\.0\.0\.1:/);
      expect(after).not.toBe(before);
      if (successor.cdpPort !== port) {
        expect(await browserEndpoint(port)).toBeUndefined();
      }
    } finally {
      parent.kill("SIGKILL");
      await parentClosed;
      await successor?.stop();
      await rm(directory, { recursive: true, force: true });
    }
  },
  90_000
);

async function readStartup(
  output: NodeJS.ReadableStream,
  closed: Promise<unknown>
): Promise<string> {
  const [ready] = await Promise.race([
    once(output, "data"),
    closed.then(() => { throw new Error("worker_parent_exited_before_ready"); })
  ]);
  return String(ready);
}

async function browserEndpoint(port: number): Promise<string | undefined> {
  try {
    const response = await fetch(`http://127.0.0.1:${port}/json/version`, {
      signal: AbortSignal.timeout(1_000)
    });
    return response.ok ? (await response.json()).webSocketDebuggerUrl : undefined;
  } catch {
    return undefined;
  }
}

async function readProcessManifest(path: string): Promise<{
  main: number;
  descendant: number;
} | undefined> {
  const raw = await readFile(path, "utf8").catch(() => undefined);
  return raw ? JSON.parse(raw) : undefined;
}

async function running(pid: number): Promise<boolean> {
  if (process.platform === "darwin") {
    const probe = Bun.spawnSync(["/bin/ps", "-p", String(pid), "-o", "stat="]);
    return probe.success && !probe.stdout.toString().trim().startsWith("Z");
  }
  const stat = await readFile(`/proc/${pid}/stat`, "utf8").catch(() => undefined);
  return stat !== undefined && stat.slice(stat.lastIndexOf(")") + 2, stat.lastIndexOf(")") + 3) !== "Z";
}

async function poll<T>(check: () => Promise<T | undefined>): Promise<T> {
  const deadline = Date.now() + 5_000;
  do {
    const value = await check();
    if (value !== undefined) {
      return value;
    }
    await Bun.sleep(35);
  } while (Date.now() < deadline);
  throw new Error("linux_worker_fixture_timeout");
}
