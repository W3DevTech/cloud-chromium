// The local connection itself: finding the browser, the socket checks and the session stream.
import { afterEach, beforeEach, expect, test } from "bun:test";
import { spawn } from "node:child_process";
import { chmodSync, existsSync, mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { McpToolError } from "../../src/mcp/errors";
import { LocalConnection, NOT_REACHABLE, socketDirectories, type LocalConnectionOptions } from "../../src/mcp/local-connection";
import { parseMcpArguments } from "../../src/mcp/run";
import { FakeLocalBrowser } from "./fake-local-browser";

let runtime: string;
const browsers: FakeLocalBrowser[] = [];
const connections: LocalConnection[] = [];

beforeEach(() => { runtime = mkdtempSync(join(tmpdir(), "ccl-")); });
afterEach(async () => {
  for (const connection of connections.splice(0)) connection.release();
  for (const browser of browsers.splice(0)) await browser.crash();
  rmSync(runtime, { recursive: true, force: true });
});

async function browser(name?: string, options?: { pingMs?: number }): Promise<FakeLocalBrowser> {
  const made = await new FakeLocalBrowser(runtime, name, options).start();
  browsers.push(made);
  return made;
}

function connect(options: LocalConnectionOptions = {}): LocalConnection {
  const made = new LocalConnection({ directories: () => [join(runtime, "cloudchromium")], ...options });
  connections.push(made);
  return made;
}

async function code(promise: Promise<unknown>): Promise<McpToolError> {
  const error = await promise.then(() => undefined, (thrown: unknown) => thrown);
  expect(error).toBeInstanceOf(McpToolError);
  return error as McpToolError;
}

test("local mode arguments", () => {
  expect(parseMcpArguments(["mcp", "--local"], {}).local).toEqual({});
  expect(parseMcpArguments(["mcp"], { CLOUD_CHROME_MCP_LOCAL: "1", CLOUD_CHROME_LOCAL_BROWSER: "abc" }).local).toEqual({ browser: "abc" });
  expect(parseMcpArguments(["mcp", "--local", "--browser", "def"], { CLOUD_CHROME_LOCAL_BROWSER: "abc" }).local).toEqual({ browser: "def" });
  expect(parseMcpArguments(["mcp"], {}).local).toBeUndefined();
  expect(() => parseMcpArguments(["mcp", "--browser", "abc"], {})).toThrow("--browser needs --local");
  for (const argv of [["--space", "s"], ["--epoch", "1"], ["--runtime-generation", "1"]]) {
    expect(() => parseMcpArguments(["mcp", "--local", ...argv], {})).toThrow("cannot be combined");
  }
  expect(() => parseMcpArguments(["mcp", "--local"], { CLOUD_CHROME_COMMAND_URL: "http://127.0.0.1/commands" })).toThrow("cannot be combined");
});

test("socket directories on Linux", () => {
  const uid = process.getuid!();
  expect(socketDirectories({ XDG_RUNTIME_DIR: "/x/y" }, "linux"))
    .toEqual(["/x/y/cloudchromium", "/run/user/" + uid + "/cloudchromium", "/tmp/cloudchromium-" + uid]);
  expect(socketDirectories({ XDG_RUNTIME_DIR: "relative" }, "linux")).toHaveLength(2);
  expect(socketDirectories({}, "win32")).toEqual([]);
});

test("none, one and several browsers", async () => {
  expect((await code(connect().find())).message).toBe(NOT_REACHABLE);
  const first = await browser("one");
  expect((await connect().find()).browserId).toBe(first.browserId);
  const second = await browser("two");
  const several = await code(connect().find());
  expect(several.code).toBe("BROWSER_AMBIGUOUS");
  for (const entry of [first, second]) expect(several.message).toContain(entry.browserId + "  " + entry.userDataDir);
  expect((await connect({ browser: second.browserId }).find()).browserId).toBe(second.browserId);
  expect((await code(connect({ browser: "000000000000" }).find())).code).toBe("BROWSER_UNREACHABLE");
  expect(second.sessions + first.sessions).toBe(0);
});

test("a socket left by a browser that crashed is ignored and not removed", async () => {
  const stale = new FakeLocalBrowser(runtime, "crashed");
  const child = spawn("node", ["-e",
    "require('net').createServer().listen(process.argv[1], () => console.log('up'))", stale.socketPath]);
  await new Promise((done) => child.stdout.once("data", done));
  const gone = new Promise((done) => child.once("exit", done));
  child.kill("SIGKILL");
  await gone;
  expect(existsSync(stale.socketPath)).toBe(true);
  expect((await code(connect().find())).code).toBe("BROWSER_UNREACHABLE");
  const live = await browser("live");
  expect((await connect().find()).browserId).toBe(live.browserId);
  expect(existsSync(stale.socketPath)).toBe(true);
});

test("a directory that others can open is not trusted", async () => {
  await browser();
  chmodSync(join(runtime, "cloudchromium"), 0o750);
  expect((await code(connect().find())).code).toBe("BROWSER_UNREACHABLE");
});

test("a directory or socket of another user is not trusted", async () => {
  await browser();
  const own = process.getuid!;
  process.getuid = () => own.call(process) + 1;
  try {
    expect((await code(connect().find())).code).toBe("BROWSER_UNREACHABLE");
  } finally {
    process.getuid = own;
  }
});

test("another protocol version", async () => {
  (await browser()).protocolVersions = [1];
  expect((await code(connect().find())).code).toBe("BROWSER_VERSION");
});

test("pings keep the session, silence loses it", async () => {
  await browser("pinging", { pingMs: 30 });
  const connection = connect({ idleTimeoutMs: 200 });
  const { number } = await connection.openSession("Pinging");
  await new Promise((done) => setTimeout(done, 500));
  expect(connection.live(number)).toBe(true);
  await browsers[0]!.crash();
  await browser("silent");
  const quiet = connect({ idleTimeoutMs: 100 });
  const { number: silent } = await quiet.openSession("Silent");
  await new Promise((done) => setTimeout(done, 300));
  expect(quiet.fault(silent)?.code).toBe("SESSION_ENDED");
});

test("closing the connection ends the session in the browser", async () => {
  const fake = await browser();
  const connection = connect();
  await connection.openSession("Closing");
  expect(fake.session).toBeDefined();
  connection.release();
  for (let attempt = 0; attempt < 50 && fake.session !== undefined; attempt += 1) await new Promise((done) => setTimeout(done, 20));
  expect(fake.session).toBeUndefined();
});

test("the local connection starts no program but getconf", () => {
  const source = readFileSync(resolve(import.meta.dir, "../../src/mcp/local-connection.ts"), "utf8");
  expect(source.match(/(?<![.\w])(spawn|spawnSync|exec|execSync|execFile|execFileSync|fork)\(/g)).toEqual(["execFileSync("]);
  expect(source).toContain('execFileSync("/usr/bin/getconf"');
});
