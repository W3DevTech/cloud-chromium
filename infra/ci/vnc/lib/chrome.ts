import { spawn, spawnSync, type ChildProcess } from "node:child_process";
import { closeSync, openSync, existsSync, readFileSync } from "node:fs";
import { join } from "node:path";
import { connectCdp, waitFor, type CdpConnection } from "../../../../tests/fixtures/native-cdp";

export const COMMAND_BAR_FEATURE = process.env.VNC_COMMAND_BAR_FEATURE ?? "CloudChromeCommandBar";

export interface ChromeLaunchOptions {
  binary: string;
  profileDir: string;
  crashDir: string;
  /** Pass the command-bar feature flag. Only set by the `command_bar` workflow input. */
  commandBar: boolean;
  /** Keep Chromium's sandbox. The hosted runner restricts unprivileged user namespaces, so the default is off. */
  sandbox?: boolean;
  startUrl: string;
  /** Verbosity for --v; vmodule raises our own sources only. */
  verbosity?: number;
  /** Extra switches, such as the native-pairing and product-origin flags from the fixture's client.env. */
  extraArgs?: string[];
}

/** Pure: the exact argv, so unit tests and the run record can show what was launched. */
export function buildChromeArgs(options: ChromeLaunchOptions): string[] {
  const features = ["CloudChromeRemoteViewer", ...(options.commandBar ? [COMMAND_BAR_FEATURE] : [])];
  return [
    ...(options.sandbox ? [] : ["--no-sandbox"]),
    "--no-first-run",
    "--no-default-browser-check",
    "--remote-allow-origins=*",
    // Software GL only: hosted runners have no GPU. Rendering is slower than on real hardware.
    "--ozone-platform=x11",
    "--disable-gpu",
    "--force-renderer-accessibility",
    `--enable-features=${features.join(",")}`,
    "--allow-chrome-scheme-url",
    `--user-data-dir=${options.profileDir}`,
    "--remote-debugging-port=0",
    "--enable-logging=stderr",
    `--v=${options.verbosity ?? 1}`,
    // vmodule patterns containing a slash match the source path. Our sources are the only ones raised above --v.
    "--vmodule=*/cloud_chrome/*=2,*command_bar*=2,*space_sidebar*=2",
    "--enable-crash-reporter-for-testing",
    `--crash-dumps-dir=${options.crashDir}`,
    ...(options.extraArgs ?? []),
    options.startUrl,
  ];
}

export interface PageTarget {
  id: string;
  type: string;
  title: string;
  url: string;
  webSocketDebuggerUrl: string;
}

export class BrowserProcess {
  exitCode: number | null = null;
  exitSignal: NodeJS.Signals | null = null;
  private debugPort: number | undefined;
  private exited = false;

  private constructor(readonly child: ChildProcess, readonly profileDir: string) {
    child.on("exit", (code, signal) => {
      this.exitCode = code ?? -1;
      this.exitSignal = signal;
      this.exited = true;
    });
    child.on("error", () => {
      this.exitCode = -1;
      this.exited = true;
    });
  }

  get pid(): number {
    return this.child.pid ?? -1;
  }

  get alive(): boolean {
    return !this.exited;
  }

  /** Start the browser with stderr appended to logPath (raw, unredacted; never printed to the job log). */
  static launch(options: ChromeLaunchOptions, logPath: string, env: NodeJS.ProcessEnv): BrowserProcess {
    const fd = openSync(logPath, "a", 0o600);
    try {
      const child = spawn(options.binary, buildChromeArgs(options), {
        stdio: ["ignore", fd, fd],
        env: { ...env, ACCESSIBILITY_ENABLED: "1" },
        detached: false,
      });
      return new BrowserProcess(child, options.profileDir);
    } finally {
      closeSync(fd);
    }
  }

  async port(): Promise<number> {
    if (this.debugPort !== undefined) return this.debugPort;
    const file = join(this.profileDir, "DevToolsActivePort");
    const text = await waitFor(async () => {
      if (!this.alive) throw new Error("browser exited before publishing its DevTools port");
      return existsSync(file) ? readFileSync(file, "utf8").split("\n")[0] : undefined;
    }, "DevToolsActivePort", 60_000);
    if (!text || !/^\d+$/.test(text)) throw new Error("invalid DevToolsActivePort");
    this.debugPort = Number(text);
    return this.debugPort;
  }

  async pages(): Promise<PageTarget[]> {
    const port = await this.port();
    const response = await fetch(`http://127.0.0.1:${port}/json/list`, { signal: AbortSignal.timeout(5_000) });
    const list = (await response.json()) as PageTarget[];
    return list.filter((target) => target.type === "page");
  }

  async version(timeoutMs = 5_000): Promise<{ Browser: string } | undefined> {
    try {
      const port = await this.port();
      const response = await fetch(`http://127.0.0.1:${port}/json/version`, { signal: AbortSignal.timeout(timeoutMs) });
      return response.ok ? ((await response.json()) as { Browser: string }) : undefined;
    } catch {
      return undefined;
    }
  }

  async connect(target: PageTarget): Promise<CdpConnection> {
    const connection = await connectCdp(target.webSocketDebuggerUrl);
    await connection.call("Runtime.enable");
    return connection;
  }

  async stop(graceMs = 8_000): Promise<void> {
    if (!this.alive) return;
    this.child.kill("SIGTERM");
    const deadline = Date.now() + graceMs;
    while (this.alive && Date.now() < deadline) await Bun.sleep(100);
    if (this.alive) this.child.kill("SIGKILL");
  }
}

export async function evaluate<T>(cdp: CdpConnection, expression: string): Promise<T> {
  const result = await cdp.call("Runtime.evaluate", { expression, returnByValue: true, awaitPromise: true });
  if (result.exceptionDetails) throw new Error("page evaluation failed");
  return result.result?.value as T;
}

/** True when the binary embeds the named base::Feature string. Cheap, offline feature detection. */
export function binaryHasFeature(binary: string, feature: string): boolean {
  const result = spawnSync("grep", ["-aqF", "--", feature, binary], { timeout: 120_000 });
  return result.status === 0;
}

/** The Space catalog Chromium persists in Local State: independent of the driver's own bookkeeping. */
export function readLocalSpaces(profileDir: string): Map<string, string> {
  const file = join(profileDir, "Local State");
  if (!existsSync(file)) return new Map();
  const state = JSON.parse(readFileSync(file, "utf8")) as {
    cloud_chrome?: { local_spaces?: Array<{ id?: unknown; name?: unknown }> };
  };
  return new Map(
    (state.cloud_chrome?.local_spaces ?? []).flatMap((space) =>
      typeof space.id === "string" && typeof space.name === "string" && space.name.trim() ? [[space.id, space.name] as const] : [],
    ),
  );
}
