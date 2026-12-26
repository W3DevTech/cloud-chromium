// What the tests of the program share: private folders, a stand-in browser file,
// the program in a process of its own, and a paired browser talking to it.
import { chmod, mkdir, mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import process from "node:process";
import { parsePairingLink } from "@cloud-chrome/contracts";
import { device, until, type PairedMachine } from "../../../../services/control-plane/test/fixtures/paired";

export const repository = resolve(import.meta.dir, "../../../..");
export const loopbackEntry = resolve(import.meta.dir, "loopback-entry.ts");

export async function places() {
  const root = await mkdtemp(join(tmpdir(), "cc-m-"));
  const folders = { home: join(root, "h"), runtime: join(root, "r"), state: join(root, "s"), work: join(root, "w") };
  for (const folder of Object.values(folders)) await mkdir(folder, { mode: 0o700 });
  // Answers as much of CloudChromium as the commands ask of it without opening a page.
  const browser = join(root, "CloudChromium");
  await writeFile(browser, `#!/bin/sh
case "$*" in
  *--version*) echo "CloudChromium 160.0.1.2" ;;
  *--dump-dom*) echo "<html><head><title>started</title></head></html>" ;;
esac
`);
  await chmod(browser, 0o755);
  const environment: Record<string, string> = {
    PATH: process.env.PATH!, HOME: folders.home, XDG_RUNTIME_DIR: folders.runtime,
    XDG_STATE_HOME: folders.state, CLOUD_CHROME_CHROME_BINARY: browser,
    ...(process.env.TMPDIR === undefined ? {} : { TMPDIR: process.env.TMPDIR })
  };
  return {
    root, ...folders, browser, environment,
    stateDirectory: join(folders.state, "cloudchromium-machine"),
    socketDirectory: join(folders.runtime, "cloudchromium-machine"),
    remove: () => rm(root, { recursive: true, force: true, maxRetries: 5, retryDelay: 100 })
  };
}

export type Places = Awaited<ReturnType<typeof places>>;

/** The program as a process of its own: `[bun, …, entry]` or a compiled file, then the command. */
export function start(program: readonly string[], args: readonly string[], at: Places,
  environment: Record<string, string> = at.environment, cwd: string = at.work) {
  const child = Bun.spawn([...program, ...args], { cwd, env: environment, stdout: "pipe", stderr: "pipe" });
  const output = { out: "", err: "" };
  const collect = async (stream: ReadableStream<Uint8Array>, key: "out" | "err") => {
    const decoder = new TextDecoder();
    for await (const chunk of stream) output[key] += decoder.decode(chunk, { stream: true });
  };
  const drained = Promise.all([collect(child.stdout, "out"), collect(child.stderr, "err")]);
  return {
    child, output,
    /** Waits for the process and gives what it wrote. */
    done: async () => {
      const code = await child.exited;
      await drained;
      return { code, ...output };
    },
    /** Waits until the output holds `text`; says what came instead if the process ends first. */
    wrote: async (text: string, timeoutMs = 20_000) => {
      await until(() => {
        if (output.out.includes(text)) return true;
        if (child.exitCode !== null) throw new Error("ended without " + text + ": " + output.out + output.err);
        return false;
      }, timeoutMs);
    }
  };
}

export const fromSource = [process.execPath, "--no-env-file", loopbackEntry] as const;

/** The link a `pair` command printed. */
export function printedLink(output: string): string {
  return output.match(/cloudchromium-pair:\S+/)![0];
}

/**
 * A browser that was given the link. The test listens on loopback, which a real
 * link may not name, so the address is put aside while the rest is read.
 */
export function browserFor(link: string, name = "Laptop") {
  const address = link.match(/^cloudchromium-pair:([\d.]+):(\d+)#/)!;
  const parsed = parsePairingLink(link.replace(address[1]!, "100.64.0.1"))!;
  const machine = {
    instance: { machineId: parsed.machineId, address: () => ({ host: address[1]!, port: Number(address[2]) }) },
    time: { now: () => Date.now() }
  } as unknown as PairedMachine;
  return { browser: device(machine, name), code: parsed.code, machine };
}
