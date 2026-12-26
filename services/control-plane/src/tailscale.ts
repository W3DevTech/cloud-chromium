/**
 * Questions for the local Tailscale service: which address is ours, and who has
 * the address a connection came from. Both use the `tailscale` command, which
 * answers a user without rights.
 */
import { spawn } from "node:child_process";
import { networkInterfaces } from "node:os";
import { isTailscaleIpv4 } from "@cloud-chrome/contracts";

/** Who Tailscale says is calling. Not proof of who may enter: that takes a code or a session. */
export interface TailscaleCaller {
  /** The login, or the tags of a tagged computer. */
  login: string;
}

/** Runs `tailscale` and gives what it wrote, or undefined when it ran and refused. Throws when it did not answer. */
export type TailscaleRunner = (args: readonly string[]) => Promise<string | undefined>;

export const runTailscale: TailscaleRunner = (args) => new Promise((resolve, reject) => {
  const child = spawn("tailscale", args, { stdio: ["ignore", "pipe", "ignore"] });
  const chunks: Buffer[] = [];
  const timer = setTimeout(() => child.kill("SIGKILL"), 3_000);
  child.stdout.on("data", (chunk: Buffer) => chunks.push(chunk));
  child.once("error", () => {
    clearTimeout(timer);
    reject(new Error("tailscale_unavailable"));
  });
  child.once("close", (code) => {
    clearTimeout(timer);
    if (code === null) reject(new Error("tailscale_did_not_answer"));
    else resolve(code === 0 ? Buffer.concat(chunks).toString("utf8") : undefined);
  });
});

/**
 * This computer's Tailscale IPv4 address, or undefined while there is none to
 * listen on: Tailscale off, signed out, or in its userspace mode, which has no
 * network interface.
 */
export async function tailscaleAddress(
  run: TailscaleRunner = runTailscale,
  localAddresses: () => ReadonlySet<string> = interfaceAddresses
): Promise<string | undefined> {
  const output = await run(["status", "--json"]);
  if (output === undefined) throw new Error("tailscale_status_failed");
  const status = JSON.parse(output) as {
    BackendState?: unknown; TUN?: unknown; Self?: { TailscaleIPs?: unknown };
  };
  if (status.BackendState !== "Running" || status.TUN === false || !Array.isArray(status.Self?.TailscaleIPs)) {
    return undefined;
  }
  const local = localAddresses();
  return status.Self.TailscaleIPs.find((address): address is string =>
    typeof address === "string" && isTailscaleIpv4(address) && local.has(address));
}

/** As `tailscale whois --json`. Undefined for an address Tailscale does not know. */
export async function tailscaleWhois(
  address: string, run: TailscaleRunner = runTailscale
): Promise<TailscaleCaller | undefined> {
  if (!isTailscaleIpv4(address)) return undefined;
  const output = await run(["whois", "--json", address]);
  if (output === undefined) return undefined;
  const answer = JSON.parse(output) as {
    Node?: { Tags?: unknown }; UserProfile?: { LoginName?: unknown };
  };
  const tags = Array.isArray(answer.Node?.Tags)
    ? answer.Node.Tags.filter((tag): tag is string => typeof tag === "string") : [];
  if (tags.length > 0) return { login: [...tags].sort().join(",") };
  const login = answer.UserProfile?.LoginName;
  return typeof login === "string" && login !== "" ? { login } : undefined;
}

export function interfaceAddresses(): ReadonlySet<string> {
  return new Set(Object.values(networkInterfaces()).flatMap((entries) =>
    (entries ?? []).map((entry) => entry.address)));
}

/** Whether a connection comes from this computer itself, which `whois` would know too. */
export function isOwnAddress(address: string): boolean {
  return address.startsWith("127.") || address === "::1" || interfaceAddresses().has(address);
}
