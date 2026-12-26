/**
 * The installed CloudChromium. The program ships inside its package, so the
 * browser is the file beside it; `CLOUD_CHROME_CHROME_BINARY` names another one
 * for development.
 */
import { spawn } from "node:child_process";
import { constants } from "node:fs";
import { access, mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import process from "node:process";
import { browserVersion } from "@cloud-chrome/control-plane";

/** A compiled program has its sources in Bun's own file system. */
export const compiled = Bun.main.startsWith("/$bunfs/");

export function browserPath(environment: Record<string, string | undefined>, program?: string): string {
  const named = environment.CLOUD_CHROME_CHROME_BINARY;
  if (named) return resolve(named);
  if (program !== undefined) return join(dirname(program), "CloudChromium");
  throw new Error("Set CLOUD_CHROME_CHROME_BINARY to the CloudChromium to use.");
}

export function canRun(path: string): Promise<boolean> {
  return access(path, constants.X_OK).then(() => true, () => false);
}

export async function flockPath(): Promise<string | undefined> {
  for (const path of ["/usr/bin/flock", "/bin/flock"]) {
    if (await canRun(path)) return path;
  }
  return undefined;
}

/** The release the package beside the browser says it is, else the browser's own version. */
export async function programVersion(browser: string): Promise<string> {
  try {
    const release = JSON.parse(await readFile(join(dirname(browser), "cloudchromium-release.json"), "utf8")) as
      { tag?: unknown };
    if (typeof release.tag === "string" && /^[\w.+-]{1,64}$/.test(release.tag)) return release.tag;
  } catch {
    // A build that was never released.
  }
  return await browserVersion(browser) ?? "0.0.0";
}

/**
 * Starts the browser without a window, with its sandbox on, and renders one
 * page. Returns undefined when that works, else the browser's own reason.
 */
export async function browserStartProblem(
  browser: string, noSandbox = false, signal?: AbortSignal
): Promise<string | undefined> {
  const profile = await mkdtemp(join(tmpdir(), "cloudchromium-check-"));
  try {
    const child = spawn(browser, [
      "--headless=new", "--password-store=basic", "--disable-background-networking", "--no-first-run",
      "--user-data-dir=" + profile, ...(noSandbox ? ["--no-sandbox"] : []),
      "--dump-dom", "data:text/html,<title>started</title>"
    ], { stdio: ["ignore", "pipe", "pipe"], detached: true });
    let output = "";
    let errors = "";
    child.stdout.on("data", (chunk) => { if (output.length < 65_536) output += String(chunk); });
    child.stderr.on("data", (chunk) => { if (errors.length < 65_536) errors += String(chunk); });
    const kill = () => {
      try {
        if (child.pid !== undefined) process.kill(-child.pid, "SIGKILL");
      } catch {
        // Gone already.
      }
    };
    const timer = setTimeout(kill, 30_000);
    signal?.addEventListener("abort", kill);
    if (signal?.aborted) kill();
    const code = await new Promise<number | null>((done) => {
      child.once("error", () => done(null));
      child.once("close", done);
    });
    clearTimeout(timer);
    kill();
    if (code === 0 && output.includes("<title>started</title>")) return undefined;
    return errors.split("\n").find((line) => /shared libraries|GLIBC|sandbox|FATAL/i.test(line))?.slice(0, 300) ??
      "it did not finish (exit code " + code + ")";
  } finally {
    await rm(profile, { recursive: true, force: true, maxRetries: 5, retryDelay: 100 });
  }
}
