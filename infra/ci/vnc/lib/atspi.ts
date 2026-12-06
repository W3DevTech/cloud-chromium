import { spawnSync } from "node:child_process";
import { join } from "node:path";

export interface A11yNode {
  role: string;
  name: string;
  depth: number;
  showing: boolean;
  focused: boolean;
  selected: boolean;
  active: boolean;
  /** Checked or pressed, for toggles. */
  checked?: boolean;
  x?: number;
  y?: number;
  w?: number;
  h?: number;
}

export interface A11yWindow extends A11yNode {
  nodes: A11yNode[];
}

export interface A11yDump {
  ok: boolean;
  error?: string;
  windows: A11yWindow[];
  truncated?: boolean;
}

/** Run the AT-SPI helper once. A missing bus aborts the helper, which is reported as an error dump. */
export function dumpNativeUi(pid: number, scriptDir = import.meta.dir): A11yDump {
  const result = spawnSync("python3", ["-I", join(scriptDir, "atspi-dump.py"), String(pid)], {
    encoding: "utf8",
    timeout: 30_000,
    env: process.env,
    maxBuffer: 32 * 1024 * 1024,
  });
  if (result.status !== 0) return { ok: false, error: "atspi-helper-exit-" + String(result.status ?? result.signal), windows: [] };
  try {
    const parsed = JSON.parse(result.stdout) as A11yDump;
    return { ...parsed, windows: parsed.windows ?? [] };
  } catch {
    return { ok: false, error: "atspi-helper-bad-json", windows: [] };
  }
}

export function activeA11yWindow(dump: A11yDump): A11yWindow | undefined {
  return dump.windows.find((window) => window.active && window.showing);
}

export function buttons(window: A11yWindow | undefined): A11yNode[] {
  return (window?.nodes ?? []).filter((node) => node.role === "push button" && node.showing);
}

export function findByName(window: A11yWindow | undefined, role: string, pattern: RegExp | string): A11yNode[] {
  const matches = (name: string) => (typeof pattern === "string" ? name === pattern : pattern.test(name));
  return (window?.nodes ?? []).filter((node) => node.role === role && node.showing && matches(node.name));
}

export function center(node: A11yNode): { x: number; y: number } | undefined {
  if (node.x === undefined || node.y === undefined || !node.w || !node.h || node.w <= 0 || node.h <= 0) return undefined;
  return { x: node.x + Math.floor(node.w / 2), y: node.y + Math.floor(node.h / 2) };
}

export function focusedNode(window: A11yWindow | undefined): A11yNode | undefined {
  return window?.nodes.find((node) => node.focused);
}

/** Space buttons in the sidebar: "<name> (human control|agent control|expired|unowned)" or a bare name. */
export type SpaceControlState = "human" | "agent" | "expired" | "unowned" | "none";

export interface SpaceButton {
  label: string;
  name: string;
  state: SpaceControlState;
  node: A11yNode;
}

export function parseSpaceLabel(label: string): { name: string; state: SpaceControlState } {
  const match = /^(.*?) \((human control|agent control|expired|unowned)\)$/.exec(label);
  if (!match) return { name: label, state: "none" };
  const state = match[2] === "human control" ? "human" : match[2] === "agent control" ? "agent" : (match[2] as "expired" | "unowned");
  return { name: match[1]!, state };
}

/**
 * Buttons that are Space entries: showing push buttons inside the "Spaces" group
 * region, excluding the Create button. The group node precedes its children in
 * traversal order, so everything until the next node at or above its depth belongs to it.
 */
export function spaceButtons(window: A11yWindow | undefined): SpaceButton[] {
  if (!window) return [];
  const result: SpaceButton[] = [];
  let groupDepth: number | undefined;
  for (const node of window.nodes) {
    if (groupDepth !== undefined && node.depth <= groupDepth) groupDepth = undefined;
    if (/^Spaces( \(collapsed\))?$/.test(node.name) && node.role !== "push button") {
      groupDepth = node.depth;
      continue;
    }
    if (groupDepth !== undefined && node.role === "push button" && node.showing && node.name !== "Create local Space") {
      result.push({ label: node.name, ...parseSpaceLabel(node.name), node });
    }
  }
  return result;
}
