/**
 * The `cloudchromium` program of a computer the person owns (design section 3.2).
 * One file: the service, the commands that talk to it, and the guardian that
 * holds a browser profile's lock.
 */
import process from "node:process";
import {
  pairedStateDirectory, runChromiumGuardian, runTailscale, type PairedControlPlaneConfig, type TailscaleRunner
} from "@cloud-chrome/control-plane";
import { devices, pair, remove, stop } from "./commands";
import { serve } from "./service";
import { status } from "./status";

export const USAGE = `Usage: cloudchromium <command>

  pair              Show a link that pairs one more browser with this computer
  devices           List the paired browsers
  remove <number>   End one browser's access (the number from "devices")
  remove --all      End every browser's access
  status            Show the service, its address and what to fix
  serve             Run the service here, in the foreground
  stop              Stop the service`;

export const ALREADY_RUNNING = "The service is already running. See `cloudchromium status`.";

/** The service holds the computer's state, but nothing answers on a control socket. */
export function unreachable(pid?: number): string {
  return "The service is running" + (pid === undefined ? "" : " (process " + pid + ")") +
    ", but its control socket does not answer. If it was just started, try again in a moment. " +
    (pid === undefined ? "Otherwise stop its process." : "Otherwise stop it with `kill " + pid + "`.");
}

export interface ProgramOptions {
  environment?: Record<string, string | undefined>;
  write?: (line: string) => void;
  writeError?: (line: string) => void;

  // For tests only. These are arguments and never environment variables, so
  // that no setting can turn a check of the service off.
  machine?: Partial<PairedControlPlaneConfig>;
  runTailscale?: TailscaleRunner;
  runUserRoot?: string;
  /** The test suite runs as root on some machines. */
  allowRoot?: boolean;
}

export interface ProgramContext extends ProgramOptions {
  environment: Record<string, string | undefined>;
  uid: number;
  stateDirectory: string;
  write: (line: string) => void;
  writeError: (line: string) => void;
  runTailscale: TailscaleRunner;
}

/** The exit code: 0 done, 1 failed, 2 not understood, 130 cancelled. */
export async function main(argv: readonly string[], options: ProgramOptions = {}): Promise<number> {
  const [command, ...rest] = argv;
  if (command === "__guardian") return runChromiumGuardian(rest).catch(() => 1);
  const write = options.write ?? ((line: string) => console.log(line));
  const writeError = options.writeError ?? ((line: string) => console.error(line));
  if (command === "help" || command === "--help" || command === "-h") {
    write(USAGE);
    return 0;
  }
  const commands = new Map<string, (context: ProgramContext, argument?: string) => Promise<number>>([
    ["pair", pair], ["devices", devices], ["list", devices], ["remove", remove],
    ["status", status], ["serve", serve], ["stop", stop]
  ]);
  const run = commands.get(command ?? "");
  if (run === undefined || rest.length !== (command === "remove" ? 1 : 0)) {
    writeError(USAGE);
    return 2;
  }
  const uid = process.getuid?.();
  if (uid === undefined || (uid === 0 && !options.allowRoot)) {
    writeError("Do not run cloudchromium as root or with sudo. Run it as the user whose computer this is.");
    return 1;
  }
  // Everything written from here on, the browser's profiles included, is this user's only.
  process.umask(0o077);
  try {
    const environment = options.environment ?? process.env;
    return await run({
      ...options, environment, uid, write, writeError,
      stateDirectory: options.machine?.stateDirectory ?? pairedStateDirectory(environment),
      runTailscale: options.runTailscale ?? runTailscale
    }, rest[0]);
  } catch (error) {
    writeError(explain(error));
    return 1;
  }
}

function explain(error: unknown): string {
  const message = error instanceof Error ? error.message : String(error);
  // Two commands at the same moment: `serve` asks the control socket before anything else.
  if (message === "control_plane_state_already_in_use") return ALREADY_RUNNING;
  if (message.startsWith("paired_mode_refuses_settings:")) {
    return "Unset these settings, which belong to another kind of worker:" + message.slice(message.indexOf(":") + 1);
  }
  return message;
}
