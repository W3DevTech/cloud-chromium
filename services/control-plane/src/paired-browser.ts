/**
 * The browser of a paired machine: the installed CloudChromium, without a window
 * (design section 3.6).
 */
import { spawn } from "node:child_process";

/** The version the browser reports, as in `CloudChromium 160.0.8195.45`; undefined if it cannot say. */
export function browserVersion(executable: string): Promise<string | undefined> {
  return new Promise((resolve) => {
    const child = spawn(executable, ["--version"], { stdio: ["ignore", "pipe", "ignore"] });
    let output = "";
    const timer = setTimeout(() => child.kill("SIGKILL"), 10_000);
    child.stdout.on("data", (chunk) => {
      if (output.length < 4_096) output += String(chunk);
    });
    const done = (version: string | undefined) => {
      clearTimeout(timer);
      resolve(version);
    };
    child.once("error", () => done(undefined));
    child.once("close", (code) => done(code === 0 ? output.match(/\b\d+\.\d+\.\d+\.\d+\b/)?.[0] : undefined));
  });
}

/**
 * Without a window the browser calls itself `HeadlessChrome` to sites, and some
 * refuse sign-ins for that. This is the name the same browser uses with a window.
 */
export function windowedUserAgent(version: string): string {
  return "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/" +
    version.split(".")[0] + ".0.0.0 Safari/537.36";
}

export async function pairedBrowserArguments(executable: string): Promise<string[]> {
  const version = await browserVersion(executable);
  return [
    // One fixed store: with the desktop's keyring, cookies written before and
    // after a login to the computer could not be read by each other.
    "--password-store=basic",
    ...(version === undefined ? [] : ["--user-agent=" + windowedUserAgent(version)])
  ];
}
