/** The commands that talk to the running service: `pair`, `devices`, `remove` and `stop`. */
import process from "node:process";
import { join } from "node:path";
import { stateFileHolder, withStoppedMachine, type PairedDevice } from "@cloud-chrome/control-plane";
import { askService, type AdminClient, type AdminReply, type AdminRequest } from "./admin";
import { usualUnitPath } from "./host";
import { privateSocket, socketDirectories } from "./locations";
import { unreachable, type ProgramContext } from "./program";
import { textOf } from "./release";
import { startCommand } from "./status";

/** `setup` installs a systemd service; without one, `serve` is how it runs. */
async function notRunning(context: ProgramContext): Promise<string> {
  const installed = await textOf(usualUnitPath(context.environment)) !== undefined;
  return "The service is not running. Start it with " + startCommand(installed) + ".";
}

/**
 * The running service, found where this or another login would have put its
 * socket. Undefined when none runs; an error when one runs but does not answer.
 */
export async function connect(context: ProgramContext, request: AdminRequest): Promise<AdminClient | undefined> {
  const { environment, uid, stateDirectory, runUserRoot } = context;
  for (const directory of socketDirectories({ environment, uid, stateDirectory, runUserRoot })) {
    const path = privateSocket(directory, uid);
    if (path === undefined) continue;
    const client = await askService(path, request);
    if (client !== undefined) return client;
  }
  const holder = await stateFileHolder(join(stateDirectory, "state.json"));
  if (holder !== undefined) throw new Error(unreachable(holder));
  return undefined;
}

/** One request and its answer. Undefined when no service runs. */
export async function ask(context: ProgramContext, request: AdminRequest): Promise<AdminReply | undefined> {
  const client = await connect(context, request);
  if (client === undefined) return undefined;
  try {
    return accepted(await client.next());
  } finally {
    client.close();
  }
}

function accepted(reply: AdminReply | undefined): AdminReply {
  if (reply?.ok === true) return reply;
  switch (reply?.error) {
    case "not_listening":
      throw new Error("The service has no address to pair through yet. Run `cloudchromium status`.");
    case "too_many_codes":
      throw new Error("Three codes are open already. Use one, or stop a waiting `cloudchromium pair` with Ctrl+C.");
    case "other_version":
      throw new Error("The running service is another version. Run `cloudchromium stop`, then start it again.");
    default:
      throw new Error("The service could not do that. Its log may say why.");
  }
}

export async function pair(context: ProgramContext): Promise<number> {
  const { write, writeError } = context;
  const client = await connect(context, { op: "pair" });
  if (client === undefined) {
    writeError(await notRunning(context));
    return 1;
  }
  let cancel!: () => void;
  const cancelled = new Promise<"cancelled">((resolve) => { cancel = () => resolve("cancelled"); });
  process.once("SIGINT", cancel);
  try {
    const offer = accepted(await client.next());
    const minutes = Math.max(1, Math.round(offer.expiresInMs! / 60_000));
    write("Pairing with " + offer.name);
    write("Link   " + offer.link);
    write("Code   " + offer.code);
    write("Works once. Expires in " + minutes + (minutes === 1 ? " minute." : " minutes."));
    write("");
    write("Paste the link in the other browser. If you type the address " + offer.address!.host + ":" +
      offer.address!.port + " and the code instead, the browser shows an id: it starts " +
      offer.machineId!.slice(0, 8) + ".");
    const update = (await ask(context, { op: "status" }))?.status?.update;
    if (update !== undefined) write(update.text);
    write("Waiting for the browser. Press Ctrl+C to cancel.");
    const outcome = await Promise.race([client.next(), cancelled]);
    if (outcome === "cancelled") {
      // Closing the connection withdraws the code.
      write("Cancelled. The code no longer works.");
      return 130;
    }
    if (outcome?.event === "paired") {
      write("Paired: " + outcome.device!.name + " (" + outcome.device!.login + ")");
      write("Not yours? Run `cloudchromium devices`, then `cloudchromium remove <number>`.");
      return 0;
    }
    writeError(outcome?.event === "expired"
      ? "The code expired. Run `cloudchromium pair` for a new one."
      : "The service stopped, so the code no longer works.");
    return 1;
  } finally {
    process.off("SIGINT", cancel);
    client.close();
  }
}

/** The order of the numbers: the longest paired first. */
function numbered(devices: readonly PairedDevice[]): PairedDevice[] {
  return [...devices].sort((a, b) => a.pairedAtMs - b.pairedAtMs || a.id.localeCompare(b.id));
}

async function pairedDevices(context: ProgramContext): Promise<PairedDevice[]> {
  const reply = await ask(context, { op: "devices" });
  if (reply !== undefined) return numbered(reply.devices!);
  return numbered(await withStoppedMachine(context.stateDirectory, ({ pairing }) => pairing.devices()) ?? []);
}

/** `devices --json`, for Settings > Machines: one line, with the ids `remove --id` takes. */
export async function devicesJson(context: ProgramContext): Promise<number> {
  context.write(JSON.stringify((await pairedDevices(context)).map(
    ({ id, name, login, pairedAtMs, lastUsedAtMs }) => ({ id, name, login, pairedAtMs, lastUsedAtMs }))));
  return 0;
}

export async function devices(context: ProgramContext): Promise<number> {
  const listed = await pairedDevices(context);
  if (listed.length === 0) {
    context.write("No browser is paired. Run `cloudchromium pair`.");
    return 0;
  }
  const rows = [["#", "Browser", "Tailscale login", "Paired", "Last used"], ...listed.map((device, index) =>
    [String(index + 1), device.name, device.login, day(device.pairedAtMs), day(device.lastUsedAtMs)])];
  const widths = rows[0]!.map((_, column) => Math.max(...rows.map((row) => row[column]!.length)));
  for (const row of rows) {
    context.write(row.map((cell, column) => cell.padEnd(widths[column]!)).join("  ").trimEnd());
  }
  return 0;
}

export async function remove(context: ProgramContext, argument?: string): Promise<number> {
  const all = argument === "--all";
  if (!all && !/^[1-9]\d{0,5}$/.test(argument ?? "")) {
    context.writeError("Give the browser's number from `cloudchromium devices`, or --all.");
    return 2;
  }
  const listed = await pairedDevices(context);
  const chosen = all ? undefined : listed[Number(argument) - 1];
  if (!all && chosen === undefined) {
    context.writeError("There is no browser number " + argument + ". Run `cloudchromium devices`.");
    return 1;
  }
  return removeChosen(context, chosen);
}

/** `remove --id`, for Settings > Machines: a number can name another browser by the time it is used. */
export async function removeById(context: ProgramContext, id?: string): Promise<number> {
  const chosen = (await pairedDevices(context)).find((device) => device.id === id);
  if (chosen === undefined) {
    context.write("No browser was removed.");
    return 0;
  }
  return removeChosen(context, chosen);
}

/** Every browser without `chosen`. */
async function removeChosen(context: ProgramContext, chosen: PairedDevice | undefined): Promise<number> {
  const request: AdminRequest = chosen === undefined
    ? { op: "remove", all: true } : { op: "remove", deviceId: chosen.id };
  let result = await ask(context, request) as { removed?: PairedDevice[]; persisted?: boolean } | undefined;
  result ??= await withStoppedMachine(context.stateDirectory, ({ pairing }) => {
    let persisted = true;
    const removed = pairing.devices()
      .filter((device) => chosen === undefined || device.id === chosen.id)
      .filter((device) => {
        const outcome = pairing.remove(device.id);
        persisted &&= outcome.persisted;
        return outcome.removed;
      });
    return { removed, persisted };
  });
  const removed = result?.removed ?? [];
  if (removed.length === 0) {
    context.write("No browser was removed.");
    return 0;
  }
  for (const device of removed) context.write("Removed " + device.name + ". It has no access any more.");
  if (result?.persisted === false) {
    context.writeError("The removal could not be saved, so it will not survive a restart of the service. " +
      "Check the disk of this computer, then run `cloudchromium devices` after the next start.");
    return 1;
  }
  return 0;
}

export async function stop(context: ProgramContext): Promise<number> {
  const client = await connect(context, { op: "stop" });
  if (client === undefined) {
    context.write("The service is not running.");
    return 0;
  }
  try {
    accepted(await client.next());
    context.write("Stopping...");
    // The service answers again, or hangs up, once its browsers are closed.
    await client.next();
    context.write("Stopped.");
    return 0;
  } finally {
    client.close();
  }
}

function day(timeMs: number): string {
  const date = new Date(timeMs);
  const two = (value: number) => String(value).padStart(2, "0");
  return date.getFullYear() + "-" + two(date.getMonth() + 1) + "-" + two(date.getDate()) + " " +
    two(date.getHours()) + ":" + two(date.getMinutes());
}
