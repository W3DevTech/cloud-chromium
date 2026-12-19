import { spawnSync } from "node:child_process";
import { createHash } from "node:crypto";
import { existsSync, readFileSync } from "node:fs";
import { join } from "node:path";

/**
 * Identity of what was tested, following the evidence protocol in
 * .agents/tasks/2026-09-11/01-prototype/status.md: date, revision or dirty-diff
 * identity, platform, and the artifact run the binary came from.
 */
export interface RunMeta {
  schema: 1;
  startedAt: string;
  outerSha: string | null;
  /** "clean" or "dirty:<sha256 of git diff HEAD>" for the outer checkout. */
  outerState: string;
  forkSha: string | null;
  /** Outer commit that built the Linux package, from its build-provenance.json. */
  packageOuterSha: string | null;
  /** Fingerprint of the chromium/ source folder the Linux package was built from. */
  sourceFingerprint: string | null;
  linuxBuildRunId: string | null;
  workflowRunId: string | null;
  workflowRunAttempt: string | null;
  platform: { os: string; kernel: string; arch: string; runnerImage: string | null };
  chromeVersion: string | null;
  chromeBinarySha256: string | null;
  display: string | null;
  screen: string | null;
  commandBar: { requested: boolean; featureDetected: boolean };
  fixture: { available: boolean };
  hardware: string;
}

export interface MetaInputs {
  env: Record<string, string | undefined>;
  startedAt: Date;
  chromeBinary: string;
  commandBarRequested: boolean;
  commandBarDetected: boolean;
  fixtureAvailable: boolean;
  screen: string | null;
}

function capture(command: string, args: string[], cwd?: string): string | null {
  const result = spawnSync(command, args, { encoding: "utf8", timeout: 20_000, ...(cwd ? { cwd } : {}) });
  return result.status === 0 ? result.stdout.trim() : null;
}

export function sha256File(path: string): string | null {
  if (!existsSync(path)) return null;
  return createHash("sha256").update(readFileSync(path)).digest("hex");
}

export function readProvenance(browserDir: string): { forkSha: string | null; outerSha: string | null } {
  const file = join(browserDir, "build-provenance.json");
  if (!existsSync(file)) return { forkSha: null, outerSha: null };
  try {
    const parsed = JSON.parse(readFileSync(file, "utf8")) as { fork?: { head?: string }; outer?: { head?: string } };
    return { forkSha: parsed.fork?.head ?? null, outerSha: parsed.outer?.head ?? null };
  } catch {
    return { forkSha: null, outerSha: null };
  }
}

export function outerState(repo: string): string {
  const status = capture("git", ["status", "--porcelain", "--untracked-files=no"], repo);
  if (status === null) return "unknown";
  if (status === "") return "clean";
  const diff = capture("git", ["diff", "HEAD", "--binary"], repo) ?? "";
  return `dirty:${createHash("sha256").update(diff).digest("hex")}`;
}

export function buildMeta(inputs: MetaInputs): RunMeta {
  const env = inputs.env;
  const provenance = readProvenance(join(inputs.chromeBinary, ".."));
  return {
    schema: 1,
    startedAt: inputs.startedAt.toISOString(),
    outerSha: env.GITHUB_SHA ?? capture("git", ["rev-parse", "HEAD"]),
    outerState: outerState(env.GITHUB_WORKSPACE ?? process.cwd()),
    forkSha: env.VNC_FORK_SHA || provenance.forkSha,
    packageOuterSha: provenance.outerSha,
    sourceFingerprint: env.VNC_SOURCE_FINGERPRINT || null,
    linuxBuildRunId: env.VNC_LINUX_BUILD_RUN_ID || null,
    workflowRunId: env.GITHUB_RUN_ID ?? null,
    workflowRunAttempt: env.GITHUB_RUN_ATTEMPT ?? null,
    platform: {
      os: capture("bash", ["-c", ". /etc/os-release && echo \"$PRETTY_NAME\""]) ?? process.platform,
      kernel: capture("uname", ["-sr"]) ?? "unknown",
      arch: process.arch,
      runnerImage: env.ImageVersion ?? null,
    },
    chromeVersion: capture(inputs.chromeBinary, ["--version"]),
    chromeBinarySha256: capture("sha256sum", [inputs.chromeBinary])?.split(" ")[0] ?? null,
    display: env.DISPLAY ?? null,
    screen: inputs.screen,
    commandBar: { requested: inputs.commandBarRequested, featureDetected: inputs.commandBarDetected },
    fixture: { available: inputs.fixtureAvailable },
    hardware: "software GL (--disable-gpu); hosted runner without GPU",
  };
}
