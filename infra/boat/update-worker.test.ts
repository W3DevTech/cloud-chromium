import { afterEach, describe, expect, test } from "bun:test";
import { chmodSync, copyFileSync, existsSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { BoatHttpClient } from "../../packages/launcher/src/boat";
import { releaseArchive, updateWorker, type UpdateBoat, type UpdateOptions } from "./update-worker";

// The fake boat runs the sandbox commands for real, in a temporary HOME, with
// the real start-worker.sh, a tiny fake worker and a sudo that does nothing.
const ID = "bx_abc123def";
const STATE = JSON.stringify({ spaces: [{ id: "manual-space", ownerId: "someone" }] });
const COMMIT = "a".repeat(40);
const worker = (version: string) => `
if (process.env.BROKEN_WITH_LAUNCHER && process.env.CLOUD_CHROME_LAUNCHER_ORIGIN) process.exit(1);
Bun.serve({ hostname: "127.0.0.1", port: Number(process.env.CLOUD_CHROME_CONTROL_PORT),
  fetch: () => new Response("${version}", { headers: { "x-cloud-chrome-principal": "proof" } }) });
process.on("SIGTERM", () => process.exit(0));
`;
const cleanups: (() => void)[] = [];
afterEach(() => { for (const cleanup of cleanups.splice(0).reverse()) cleanup(); });

const freePort = () => {
  const server = Bun.serve({ port: 0, fetch: () => new Response() });
  const port = server.port!;
  server.stop(true);
  return port;
};

function writeRelease(dir: string, entry: string): void {
  mkdirSync(join(dir, "infra/boat"), { recursive: true });
  mkdirSync(join(dir, "services/control-plane"), { recursive: true });
  writeFileSync(join(dir, "package.json"), JSON.stringify({ private: true, workspaces: ["services/*"] }));
  writeFileSync(join(dir, "services/control-plane/package.json"), JSON.stringify({ name: "@cloud-chrome/control-plane", version: "0.0.0" }));
  copyFileSync(new URL("start-worker.sh", import.meta.url), join(dir, "infra/boat/start-worker.sh"));
  writeFileSync(join(dir, "infra/boat/worker-entry.ts"), entry);
}

function archiveOf(entry: string): Uint8Array {
  const dir = mkdtempSync(join(tmpdir(), "release-"));
  writeRelease(dir, entry);
  const tar = Bun.spawnSync(["tar", "czf", "-", "."], { cwd: dir });
  rmSync(dir, { recursive: true, force: true });
  return tar.stdout;
}

async function sandbox(state = "running") {
  const home = mkdtempSync(join(tmpdir(), "sandbox-"));
  const port = freePort();
  const env = { HOME: home, PATH: join(home, "bin") + ":" + process.env.PATH, CLOUD_CHROME_PROBE_PORT: String(freePort()) };
  mkdirSync(join(home, "bin"));
  writeFileSync(join(home, "bin/sudo"), "#!/bin/sh\nexit 0\n");
  chmodSync(join(home, "bin/sudo"), 0o755);
  writeRelease(join(home, "cc"), worker("old"));
  mkdirSync(join(home, "state/profiles"), { recursive: true });
  writeFileSync(join(home, "state/profiles/Cookies"), "signed in");
  mkdirSync(join(home, "state/profiles/Cache"));
  writeFileSync(join(home, "state/profiles/Cache/big"), "cache");
  writeFileSync(join(home, "state/state.json"), STATE);
  const workers = () => Bun.spawnSync(["pgrep", "-f", "infra/boat/worker-entry[.]ts"]).stdout.toString().split("\n")
    .filter((pid) => {
      try { return pid !== "" && readFileSync("/proc/" + pid + "/environ", "utf8").includes("HOME=" + home + "\0"); }
      catch { return false; }
    });
  cleanups.push(() => {
    for (const pid of workers()) process.kill(Number(pid), "SIGKILL");
    rmSync(home, { recursive: true, force: true });
  });

  const calls: string[] = [];
  let current = state;
  const boat: UpdateBoat = {
    get: async () => { calls.push("get"); return { id: ID, state: current }; },
    resume: async () => { calls.push("resume"); current = "ready"; },
    stop: async () => { calls.push("stop"); current = "archived"; },
    run: async (_id, command) => {
      calls.push("run " + command.command.match(/ (swap) /)?.[1] + (command.detached ? " detached" : ""));
      Bun.spawn(["bash", "-c", command.command], { cwd: home, env, stdin: "ignore", stdout: "ignore", stderr: "ignore" });
    },
    exec: async (_id, command) => {
      calls.push("exec " + (command.command.match(/^bash -s -- (\w+)/)?.[1] ?? "send"));
      const child = Bun.spawn(["bash", "-c", command.command], {
        cwd: home, env, stdin: new TextEncoder().encode(command.stdin ?? ""), stdout: "pipe", stderr: "pipe"
      });
      const [stdout, stderr, exitCode] = await Promise.all([
        new Response(child.stdout).text(), new Response(child.stderr).text(), child.exited
      ]);
      return { exitCode, stdout, stderr };
    }
  };
  const version = () => fetch("http://127.0.0.1:" + port + "/healthz").then((r) => r.text()).catch(() => "down");
  /** Start the old worker the way the launcher does. */
  const startOld = async (extra: Record<string, string> = {}) => {
    Bun.spawn(["bash", join(home, "cc/infra/boat/start-worker.sh")], {
      env: {
        ...env, ...extra, CLOUD_CHROME_CONTROL_PORT: String(port), CLOUD_CHROME_CHROME_BINARY: "/bin/true",
        CLOUD_CHROME_LAUNCHER_ORIGIN: "http://127.0.0.1:1", CLOUD_CHROME_SANDBOX_ID: ID,
        CLOUD_CHROME_SANDBOX_SECRET: "s".repeat(40), CLOUD_CHROME_PRINCIPAL_ID: "someone"
      },
      stdin: "ignore", stdout: "ignore", stderr: "ignore"
    });
    for (let i = 0; i < 100 && await version() !== "old"; i += 1) await Bun.sleep(100);
    expect(await version()).toBe("old");
  };
  const lines: string[] = [];
  const run = (options: Partial<UpdateOptions> = {}) => updateWorker({
    boat, sandboxId: ID, revision: COMMIT, log: (line) => lines.push(line), healthSeconds: 10,
    sleep: () => Bun.sleep(200), archive: () => archiveOf(worker("new")), ...options
  });
  const folders = () => readdirSync(home).filter((name) => name.startsWith("cc") && !name.endsWith(".log")).sort();
  const cookies = () => readFileSync(join(home, "state/profiles/Cookies"), "utf8");
  return { home, boat, calls, lines, run, startOld, version, folders, cookies };
}

describe("update-worker", () => {
  test("dry run only reads", async () => {
    const box = await sandbox();
    await box.startOld();
    expect(await box.run()).toBe(0);
    expect(box.calls).toEqual(["get", "exec inspect"]);
    expect(box.lines.join("\n")).toContain("running yes, healthy yes");
    expect(box.folders()).toEqual(["cc"]);
    expect(await box.version()).toBe("old");
  }, 30_000);

  test("a stopped sandbox is not started without --apply --start", async () => {
    for (const [options, code] of [[{}, 0], [{ apply: true }, 3], [{ start: true }, 0]] as const) {
      const box = await sandbox("archived");
      expect(await box.run(options)).toBe(code);
      expect(box.calls).toEqual(["get"]);
      expect(box.lines.join("\n")).toContain("may cost money");
    }
  });

  test("updates a running worker, keeping the profile and a backup", async () => {
    const box = await sandbox();
    await box.startOld();
    expect(await box.run({ apply: true })).toBe(0);
    expect(await box.version()).toBe("new");
    expect(box.cookies()).toBe("signed in");
    expect(box.folders()).toEqual(["cc", expect.stringMatching(/^cc-previous-/)]);
    expect(readFileSync(join(box.home, "cc/REVISION"), "utf8").trim()).toBe(COMMIT);
    expect(box.calls).not.toContain("stop");
    expect(box.lines.join("\n")).not.toContain("s".repeat(40));
    const copy = join(box.home, readdirSync(box.home).find((name) => name.startsWith("state-backup-"))!);
    expect(readFileSync(join(copy, "profiles/Cookies"), "utf8")).toBe("signed in");
    expect(existsSync(join(copy, "profiles/Cache"))).toBe(false);
    expect(existsSync(join(copy, "sandbox-secret"))).toBe(false);
    const log = readdirSync(box.home).find((name) => name.endsWith(".log"))!;
    expect(readFileSync(join(box.home, log), "utf8")).not.toContain("s".repeat(40));
    expect(readdirSync(box.home).filter((name) => name.endsWith(".sh"))).toEqual([]);
  }, 60_000);

  test("rolls back when the new worker fails with the real environment", async () => {
    const box = await sandbox();
    await box.startOld();
    const bad = "if (process.env.CLOUD_CHROME_LAUNCHER_ORIGIN) await Bun.write(process.env.CLOUD_CHROME_STATE_PATH, 'v2');\n" +
      "process.env.BROKEN_WITH_LAUNCHER = '1';\n" + worker("new");
    expect(await box.run({ apply: true, archive: () => archiveOf(bad) })).toBe(1);
    expect(box.lines.join("\n")).toContain("The old worker is back and healthy");
    expect(await box.version()).toBe("old");
    expect(box.cookies()).toBe("signed in");
    expect(box.folders()).toEqual(["cc", expect.stringMatching(/^cc-failed-/)]);
    // The old worker gets back the records the failed one rewrote.
    expect(readFileSync(join(box.home, "state/state.json"), "utf8")).toBe(STATE);
  }, 90_000);

  test("a release that cannot read the saved records changes nothing", async () => {
    const box = await sandbox("archived");
    const bad = "if (await Bun.file(process.env.CLOUD_CHROME_STATE_PATH).exists()) process.exit(1);\n" + worker("new");
    await expect(box.run({ apply: true, start: true, archive: () => archiveOf(bad) })).rejects.toThrow("saved state");
    expect(box.folders()).toEqual(["cc"]);
    expect(box.calls.at(-1)).toBe("stop");
  }, 60_000);

  test("finishes although the connection drops while the worker is replaced", async () => {
    const box = await sandbox();
    await box.startOld();
    const { exec, run } = box.boat;
    let drops = 3;
    box.boat.run = async (...args) => { await run(...args); throw new Error("timeout"); };
    box.boat.exec = async (id, command) => {
      if (command.command.includes("result") && drops-- > 0) throw new Error("connection lost");
      return exec(id, command);
    };
    expect(await box.run({ apply: true })).toBe(0);
    expect(await box.version()).toBe("new");
  }, 60_000);

  test("reports a replacement that never starts, and leaves the old worker alone", async () => {
    const box = await sandbox();
    await box.startOld();
    box.boat.run = async () => {};
    await expect(box.run({ apply: true })).rejects.toThrow("did not start");
    expect(await box.version()).toBe("old");
    expect(box.folders()).toEqual(["cc"]);
  }, 60_000);

  test("a wrong commit fails before a sandbox is started", async () => {
    const box = await sandbox("archived");
    await expect(box.run({ apply: true, start: true, archive: () => releaseArchive(COMMIT) })).rejects.toThrow("could not pack");
    expect(box.calls).toEqual(["get"]);
  });

  test("leaves the sandbox running when the launcher started the worker meanwhile", async () => {
    const box = await sandbox("archived");
    const { exec } = box.boat;
    box.boat.exec = async (id, command) => {
      const result = await exec(id, command);
      if (command.command.includes("prepare")) await box.startOld();
      return result;
    };
    expect(await box.run({ apply: true, start: true })).toBe(0);
    expect(await box.version()).toBe("new");
    expect(box.calls).not.toContain("stop");
  }, 60_000);

  test("a release that fails its trial run changes nothing", async () => {
    const box = await sandbox();
    await box.startOld();
    await expect(box.run({ apply: true, archive: () => archiveOf("process.exit(1)") })).rejects.toThrow("trial run");
    expect(box.calls).not.toContain("run swap detached");
    expect(await box.version()).toBe("old");
    expect(box.folders()).toEqual(["cc"]);
  }, 60_000);

  test("starts a stopped sandbox with --start, swaps the files and stops it again", async () => {
    const box = await sandbox("archived");
    expect(await box.run({ apply: true, start: true })).toBe(0);
    expect(box.calls.filter((call) => !call.startsWith("exec"))).toEqual(["get", "resume", "get", "run swap detached", "stop"]);
    expect(box.lines.join("\n")).toContain("No worker was running");
    expect(existsSync(join(box.home, "cc/REVISION"))).toBe(true);
    expect(box.cookies()).toBe("signed in");
  }, 60_000);

  test("stops a sandbox it started even when the update fails", async () => {
    const box = await sandbox("archived");
    await expect(box.run({ apply: true, start: true, archive: () => archiveOf("process.exit(1)") })).rejects.toThrow();
    expect(box.calls.at(-1)).toBe("stop");
  }, 60_000);

  test("the release holds what bun needs and no local secrets", () => {
    const list = Bun.spawnSync(["tar", "tzf", "-"], { stdin: releaseArchive("--working-tree") }).stdout.toString();
    expect(list).toContain("apps/cli/package.json");
    expect(list).toContain("services/control-plane/src/viewer-state.ts");
    expect(list).not.toMatch(/node_modules|\.env|\.local\.md/);
  }, 30_000);

  test("the real client posts the command and returns its result", async () => {
    let sent: { url: string; body: unknown } | undefined;
    const boat = new BoatHttpClient({
      apiKey: "k", baseUrl: "https://boat.test/api/v1",
      fetch: (async (url: string, init: RequestInit) => {
        sent = { url, body: JSON.parse(String(init.body)) };
        return Response.json({ exitCode: 2, stdout: "out" });
      }) as unknown as typeof fetch
    });
    expect(await boat.exec(ID, { command: "true", stdin: "x" })).toEqual({ exitCode: 2, stdout: "out", stderr: "" });
    expect(sent).toEqual({ url: "https://boat.test/api/v1/sandboxes/" + ID + "/commands", body: { command: "true", stdin: "x" } });
  });
});
