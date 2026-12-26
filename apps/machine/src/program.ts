/**
 * The `cloudchromium` program of a computer the person owns (design section 3.2).
 * One file: the service, the commands that talk to it, and the guardian that
 * holds a browser profile's lock.
 */
import process from "node:process";
import { dirname } from "node:path";
import { createInterface } from "node:readline/promises";
import {
  pairedStateDirectory, runChromiumGuardian, runTailscale, type PairedControlPlaneConfig, type TailscaleRunner
} from "@cloud-chrome/control-plane";
import { browserPath, compiled } from "./browser";
import { devices, devicesJson, pair, remove, removeById, stop } from "./commands";
import { browserProblem } from "./computer";
import { installationOf, PLACES, type Places } from "./host";
import { readReleaseFile, RELEASES, type ReleaseSource } from "./release";
import { serve } from "./service";
import { setup } from "./setup";
import { status, statusJson } from "./status";
import { systemInstall, systemUninstall } from "./system";
import { disable, uninstall } from "./uninstall";
import { restartService, serviceState, update } from "./update";

export const USAGE = `Usage: cloudchromium <command>

  setup             Check this computer, keep the service running, then \`pair\`
  pair              Show a link that pairs one more browser with this computer
  devices           List the paired browsers
  remove <number>   End one browser's access (the number from "devices")
  remove --all      End every browser's access
  status            Show the service, its address and what to fix
  serve             Run the service here, in the foreground
  stop              Stop the service
  disable           Stop the service and no longer start it; nothing is deleted
  update            Install the newest release; \`--tag v2027-01-31\` names one
  uninstall         Remove it; profiles stay unless \`--delete-data\` is given
  version           Show the release this program is from`;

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
  /** The program's own file, when the tests run it from source. */
  programPath?: string;
  releases?: ReleaseSource;
  places?: Partial<Places>;
  confirm?: (question: string) => Promise<string | undefined>;
  /** How long a started or restarted service gets to answer. */
  healthTimeoutMs?: number;
}

export interface ProgramContext extends ProgramOptions {
  environment: Record<string, string | undefined>;
  uid: number;
  stateDirectory: string;
  write: (line: string) => void;
  writeError: (line: string) => void;
  runTailscale: TailscaleRunner;
  releases: ReleaseSource;
  places: Places;
  /** The typed answer, or undefined when there is nobody to ask. */
  confirm: (question: string) => Promise<string | undefined>;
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
  const programPath = options.programPath ?? (compiled ? process.execPath : undefined);
  if (command === "version" && rest.length === 0) {
    const release = programPath === undefined ? undefined : readReleaseFile(dirname(programPath));
    write(release?.tag ?? "development build");
    return 0;
  }
  const run = commandFor(command, rest);
  if (run === undefined) {
    writeError(USAGE);
    return 2;
  }
  const environment = options.environment ?? process.env;
  const places = { ...PLACES, ...options.places };
  const uid = process.getuid?.();
  // These change only files in /opt, which belong to root; the service never runs as root.
  const forTheSystem = command === "system-install" || command === "system-uninstall" ||
    (command === "update" && programPath !== undefined &&
      installationOf(programPath, environment, places)?.system === true);
  if (uid === undefined || (uid === 0 && !options.allowRoot && !forTheSystem)) {
    writeError("Do not run cloudchromium as root or with sudo. Run it as the user whose computer this is.");
    return 1;
  }
  // Everything written from here on, the browser's profiles included, is this user's only.
  // What goes to /opt is for every user to run.
  process.umask(forTheSystem ? 0o022 : 0o077);
  try {
    return await run.command({
      ...options, environment, uid, write, writeError, places, programPath,
      releases: options.releases ?? RELEASES,
      confirm: options.confirm ?? askInTerminal,
      stateDirectory: options.machine?.stateDirectory ??
        (forTheSystem ? "" : pairedStateDirectory(environment)),
      runTailscale: options.runTailscale ?? runTailscale
    }, run.argument);
  } catch (error) {
    writeError(explain(error));
    return 1;
  }
}

type Command = (context: ProgramContext, argument?: string) => Promise<number>;

/** The command and its argument, or undefined when the words are not one. */
function commandFor(
  command: string | undefined, rest: readonly string[]
): { command: Command; argument?: string } | undefined {
  const plain = new Map<string, Command>([
    ["pair", pair], ["devices", devices], ["list", devices], ["status", status], ["serve", serve],
    ["stop", stop], ["disable", disable], ["setup", setup], ["update", update], ["uninstall", uninstall],
    ["system-install", systemInstall], ["system-uninstall", systemUninstall],
    ["__browser-check", checkBrowser], ["__service-state", printServiceState]
  ]);
  const found = plain.get(command ?? "");
  if (rest.length === 0) return found === undefined ? undefined : { command: found };
  const [first, second] = rest;
  if (command === "remove" && rest.length === 1) return { command: remove, argument: first };
  // What the browser's Settings page uses.
  if (command === "remove" && rest.length === 2 && first === "--id") return { command: removeById, argument: second };
  if (command === "status" && rest.length === 1 && first === "--json") return { command: statusJson };
  if (command === "devices" && rest.length === 1 && first === "--json") return { command: devicesJson };
  if (command === "uninstall" && rest.length === 1 && first === "--delete-data") {
    return { command: uninstall, argument: first };
  }
  if (command === "update" && rest.length === 2 && first === "--tag") return { command: update, argument: second };
  if (command === "__restart" && rest.length === 1) return { command: restartNamed, argument: first };
  return undefined;
}

// What `sudo cloudchromium update` runs as the person, who owns the service.

async function checkBrowser(context: ProgramContext): Promise<number> {
  const problem = await browserProblem(context, browserPath(context.environment, context.programPath));
  if (problem !== undefined) context.write(problem);
  return problem === undefined ? 0 : 1;
}

async function printServiceState(context: ProgramContext): Promise<number> {
  context.write(await serviceState(context));
  return 0;
}

async function restartNamed(context: ProgramContext, tag?: string): Promise<number> {
  return await restartService(context, tag!) ? 0 : 1;
}

async function askInTerminal(question: string): Promise<string | undefined> {
  if (!process.stdin.isTTY) return undefined;
  const terminal = createInterface({ input: process.stdin, output: process.stdout });
  try {
    return await terminal.question(question);
  } catch {
    return undefined;
  } finally {
    terminal.close();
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
