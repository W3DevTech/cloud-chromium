import { describe, expect, test } from "bun:test";
import { readFileSync } from "node:fs";
import { join } from "node:path";

const workflowPath = join(import.meta.dir, "..", "..", "..", "..", ".github", "workflows", "linux-vnc-demo.yml");
const workflow = readFileSync(workflowPath, "utf8");

/** Text of one top-level job (from `  name:` to the next two-space-indented key or the end). */
function jobBlock(name: string): string {
  const lines = workflow.split("\n");
  const start = lines.findIndex((line) => line === `  ${name}:`);
  expect(start).toBeGreaterThan(-1);
  let end = lines.length;
  for (let index = start + 1; index < lines.length; index += 1) {
    if (/^ {2}[A-Za-z0-9_-]+:\s*$/.test(lines[index]!)) {
      end = index;
      break;
    }
  }
  return lines.slice(start, end).join("\n");
}

const code = (text: string) => text.split("\n").filter((line) => !line.trim().startsWith("#")).join("\n");

describe("linux-vnc-demo workflow structure", () => {
  const live = code(jobBlock("live"));
  const tour = code(jobBlock("tour"));

  test("the live job never records: no record.sh, no ffmpeg, no tour driver", () => {
    expect(live).not.toMatch(/record\.sh/);
    expect(live).not.toMatch(/ffmpeg/);
    expect(live).not.toMatch(/infra\/ci\/vnc\/tour\.ts/);
    expect(live).not.toMatch(/\bscreens?\b|session\.mp4/);
  });

  test("every redact.sh call in the live job is --text-only, and its artifact is not the tour's", () => {
    const calls = live.split("\n").filter((line) => line.includes("redact.sh"));
    expect(calls.length).toBeGreaterThan(0);
    for (const call of calls) expect(call).toContain("--text-only");
    expect(live).not.toContain("name: vnc-demo");
    expect(live).toMatch(/Refuse to upload any video or screenshot/);
    expect(live).toMatch(/-iname '\*\.png'/);
    expect(live).toMatch(/-iname '\*\.mp4'/);
  });

  test("sanity: the tour job still records and uploads media (the scripted, synthetic-account path)", () => {
    expect(tour).toMatch(/record\.sh start/);
    expect(tour).toMatch(/redact\.sh "\$VNC_RUN_DIR" "\$VNC_REDACTED_DIR"\s*$/m);
  });

  test("third-party actions other than actions/* and oven-sh/setup-bun are pinned by full commit SHA", () => {
    const uses = [...workflow.matchAll(/^\s*(?:-\s+)?uses:\s*(\S+)/gm)].map((match) => match[1]!);
    expect(uses.length).toBeGreaterThan(0);
    for (const reference of uses) {
      if (reference.startsWith("actions/") || reference.startsWith("oven-sh/setup-bun@")) continue;
      expect(reference).toMatch(/^[\w.-]+\/[\w.-]+@[0-9a-f]{40}$/);
    }
    expect(uses.some((reference) => reference.startsWith("tailscale/github-action@"))).toBe(true);
  });

  test("a run with both tour and live_session off fails instead of showing green", () => {
    const guard = jobBlock("no-jobs-guard");
    expect(guard).toContain("!inputs.tour && !inputs.live_session");
    expect(guard).toContain("exit 1");
  });
});
