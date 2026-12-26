/** `cloudchromium status`: the service, its address, the version and what to fix. */
import { userInfo } from "node:os";
import { connect as connectTls } from "node:tls";
import { tailscaleAddress, type MachineAddressState, type TailscaleRunner } from "@cloud-chrome/control-plane";
import type { ServiceStatus } from "./admin";
import { browserPath, canRun, flockPath, programVersion } from "./browser";
import { ask } from "./commands";
import { browserProblem } from "./computer";
import { lingering, run, shellWord, usualUnitPath, withRuntimeDirectory } from "./host";
import type { ProgramContext } from "./program";
import { textOf } from "./release";

interface Check {
  ok: boolean;
  text: string;
}

export async function status(context: ProgramContext): Promise<number> {
  const { write } = context;
  const running = (await ask(context, { op: "status" }))?.status;
  let browser = running?.browser ?? context.machine?.chromeBinary;
  if (browser === undefined) browser = browserPath(context.environment, context.programPath);
  const version = running?.version ?? (await canRun(browser) ? await programVersion(browser) : "unknown");

  write("Service   " + (running === undefined ? "not running" : "running (process " + running.pid + ")"));
  if (running !== undefined) {
    write("Name      " + running.name);
    write("Id        " + running.machineId.slice(0, 8));
    write("Address   " + (running.address === undefined
      ? "none yet" : running.address.host + ":" + running.address.port));
    write("Paired    " + running.browsers + (running.browsers === 1 ? " browser" : " browsers"));
  }
  write("Version   " + version);
  // What is unsafe is among the things to fix, below.
  if (running?.update !== undefined && !running.update.unsafe) write("Update    " + running.update.text);
  write("Browser   " + browser);
  write("");

  const checks = await checksOf(context, running, browser);
  for (const check of checks) write((check.ok ? "  ok    " : "  FIX   ") + check.text);
  return checks.every((check) => check.ok) ? 0 : 1;
}

async function checksOf(
  context: ProgramContext, running: ServiceStatus | undefined, browser: string
): Promise<Check[]> {
  const tailscale = await tailscaleChecks(context.runTailscale, context.machine?.listenAddress);
  const checks: Check[] = [
    ...(running?.update?.unsafe ? [{ ok: false, text: running.update.text }] : []),
    await flockPath() !== undefined
      ? { ok: true, text: "`flock` is installed" }
      : { ok: false, text: "`flock` is missing. Install the util-linux package." },
    await browserCheck(context, browser),
    ...tailscale.checks
  ];
  const installed = await textOf(usualUnitPath(context.environment)) !== undefined;
  if (installed) checks.push(await restartCheck(context));
  if (running === undefined) {
    checks.push({ ok: false, text: "Start the service: " + startCommand(installed) });
  } else {
    checks.push(await listeningCheck(running, tailscale.address));
  }
  return checks;
}

/**
 * `status --json`, for Settings > Machines of the browser this program ships
 * with: one line. The checks take a while, so they run only while the service
 * does; `setup` says what keeps a computer from being set up.
 */
export async function statusJson(context: ProgramContext): Promise<number> {
  const running = (await ask(context, { op: "status" }))?.status;
  context.write(JSON.stringify(running === undefined ? { running: false } : {
    running: true,
    name: running.name,
    ...(running.address === undefined ? {} : { address: running.address.host + ":" + running.address.port }),
    checks: await checksOf(context, running, running.browser)
  }));
  return 0;
}

async function browserCheck(context: ProgramContext, browser: string): Promise<Check> {
  const problem = await browserProblem(context, browser);
  return problem === undefined
    ? { ok: true, text: "CloudChromium starts without a window, with its sandbox on" }
    : { ok: false, text: problem };
}

/** For the service `setup` installed: whether systemd brings it back after a restart. */
async function restartCheck(context: ProgramContext): Promise<Check> {
  const environment = withRuntimeDirectory(context.environment, context.uid);
  const enabled = await run(["systemctl", "--user", "is-enabled", "cloudchromium.service"], environment);
  if (enabled?.out.trim() === "disabled") {
    return { ok: false, text: "The service does not start by itself. Run: systemctl --user enable cloudchromium" };
  }
  return await lingering(environment, context.uid) === false
    ? {
      ok: false,
      text: "Lingering is off, so the service stops when you sign out. Run: sudo loginctl enable-linger " +
        shellWord(context.environment.USER || userInfo().username)
    }
    : { ok: true, text: "The service starts after a restart" };
}

export function startCommand(installed: boolean): string {
  return installed ? "`systemctl --user start cloudchromium`" : "`cloudchromium serve`";
}

/** What `serve` says about its address: what keeps browsers out, or that pairing can start. */
export async function addressSentence(context: ProgramContext, state: MachineAddressState): Promise<string> {
  if (state.status === "port_in_use") {
    return "Port " + state.port + " is used by another program. Stop that program.";
  }
  const { checks } = await tailscaleChecks(context.runTailscale, context.machine?.listenAddress);
  return checks.find((check) => !check.ok)?.text ??
    (state.status === "listening" ? "Ready. Run `cloudchromium pair`." : "Waiting for a Tailscale address.");
}

/** Includes the two settings of Tailscale's firewall that would keep browsers out. */
export async function tailscaleChecks(
  run: TailscaleRunner, listenAddress?: () => string | undefined | Promise<string | undefined>
): Promise<{ address?: string; checks: Check[] }> {
  let state: { BackendState?: unknown; TUN?: unknown };
  let address: string | undefined;
  let preferences: { ShieldsUp?: unknown; NetfilterMode?: unknown } = {};
  try {
    state = JSON.parse(await run(["status", "--json"]) ?? "{}") as typeof state;
    address = await (listenAddress ?? (() => tailscaleAddress(run)))();
    // Only these two are read from the settings, and nothing of them is kept.
    preferences = JSON.parse(await run(["debug", "prefs"]) ?? "{}") as typeof preferences;
  } catch {
    return {
      checks: [{ ok: false, text: "Tailscale is not installed or not answering. Install it, then: sudo tailscale up" }]
    };
  }
  if (address === undefined) {
    return {
      checks: [{
        ok: false,
        text: state.BackendState !== "Running" ? "Tailscale is off or signed out. Run: sudo tailscale up"
          : state.TUN === false
            ? "Tailscale runs in userspace mode, which has no address to listen on. Start it with its network interface."
            : "Tailscale has no IPv4 address for this computer yet."
      }]
    };
  }
  const checks: Check[] = [{ ok: true, text: "Tailscale is on at " + address }];
  if (preferences.ShieldsUp === true) {
    checks.push({ ok: false, text: "Tailscale blocks incoming connections. Run: sudo tailscale set --shields-up=false" });
  }
  // 2 is "on": Tailscale then accepts its own traffic ahead of the computer's firewall.
  if (typeof preferences.NetfilterMode === "number" && preferences.NetfilterMode !== 2) {
    checks.push({
      ok: false,
      text: "Tailscale does not manage the firewall, so this computer's own may block browsers. " +
        "Run: sudo tailscale set --netfilter-mode=on"
    });
  }
  return { address, checks };
}

/** Asks `GET /machine` at the served address. Nothing secret is sent. */
export async function listeningCheck(running: ServiceStatus, tailscale: string | undefined): Promise<Check> {
  const { address } = running;
  if (address === undefined) {
    return {
      ok: false,
      text: tailscale !== undefined && running.keptPort !== undefined
        ? "Not listening. Port " + running.keptPort + " may be used by another program; stop that program."
        : "Not listening yet. The service waits for a Tailscale address."
    };
  }
  const where = address.host + ":" + address.port;
  return await answersAs(address.host, address.port, running.machineId)
    ? {
      ok: true,
      text: "Answers on " + where + " (asked from this computer; a firewall between the computers would not show)"
    }
    : { ok: false, text: "Does not answer on " + where + ". Run `cloudchromium stop`, then start it again." };
}

/** Over TLS by hand, so that no proxy setting of the shell takes part. */
export function answersAs(host: string, port: number, machineId: string): Promise<boolean> {
  return new Promise((resolve) => {
    let received = "";
    const socket = connectTls({ host, port, rejectUnauthorized: false }, () => {
      socket.write("GET /machine HTTP/1.1\r\nHost: " + host + ":" + port + "\r\nConnection: close\r\n\r\n");
    });
    const done = () => {
      clearTimeout(timer);
      socket.destroy();
      resolve(received.startsWith("HTTP/1.1 200") && received.includes('"machineId":"' + machineId + '"'));
    };
    const timer = setTimeout(done, 5_000);
    socket.setEncoding("utf8");
    socket.on("data", (chunk: string) => {
      received += chunk;
      if (received.length > 8_192 || received.includes('"timeMs"')) done();
    });
    socket.on("end", done);
    socket.on("error", done);
  });
}
