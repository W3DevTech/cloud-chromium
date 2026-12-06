import { spawnSync } from "node:child_process";

/**
 * Thin wrappers over xdotool, xwininfo, xprop and ffmpeg. Every call passes an
 * argument vector (never a shell string), so page titles and URLs cannot inject
 * commands. Input goes through xdotool (XTest) so the browser sees trusted OS
 * events; state is read back through X queries rather than from the driver.
 */

export interface X11Rect {
  x: number;
  y: number;
  w: number;
  h: number;
}

export interface XWindowInfo extends X11Rect {
  id: string;
  mapState: "IsViewable" | "IsUnMapped" | "IsUnviewable" | "unknown";
  name: string;
}

export function run(command: string, args: string[], timeoutMs = 10_000): { ok: boolean; stdout: string; stderr: string; status: number | null } {
  const result = spawnSync(command, args, { encoding: "utf8", timeout: timeoutMs, env: process.env });
  return {
    ok: result.status === 0,
    stdout: result.stdout ?? "",
    stderr: result.stderr ?? "",
    status: result.status,
  };
}

/** Parse `xwininfo -id` output into geometry and map state. Pure for unit tests. */
export function parseXWinInfo(text: string): Omit<XWindowInfo, "id"> | undefined {
  const num = (label: string): number | undefined => {
    const match = new RegExp(`^\\s*${label}:\\s+(-?\\d+)`, "m").exec(text);
    return match ? Number(match[1]) : undefined;
  };
  const x = num("Absolute upper-left X");
  const y = num("Absolute upper-left Y");
  const w = num("Width");
  const h = num("Height");
  if (x === undefined || y === undefined || w === undefined || h === undefined) return undefined;
  const state = /Map State:\s+(\w+)/.exec(text)?.[1];
  const mapState = state === "IsViewable" || state === "IsUnMapped" || state === "IsUnviewable" ? state : "unknown";
  const name = /xwininfo: Window id: 0x[0-9a-f]+ (?:"(.*)"|\(has no name\))/.exec(text)?.[1] ?? "";
  return { x, y, w, h, mapState, name };
}

export function windowInfo(id: string): XWindowInfo | undefined {
  const result = run("xwininfo", ["-id", id]);
  if (!result.ok) return undefined;
  const parsed = parseXWinInfo(result.stdout);
  return parsed === undefined ? undefined : { id, ...parsed };
}

/** Top-level windows owned by the browser process that are large enough to be a browser window. */
export function browserWindows(pid: number, minWidth = 300, minHeight = 200): XWindowInfo[] {
  const search = run("xdotool", ["search", "--onlyvisible", "--pid", String(pid)]);
  if (!search.ok) return [];
  const windows: XWindowInfo[] = [];
  for (const id of search.stdout.split("\n").map((line) => line.trim()).filter(Boolean)) {
    const info = windowInfo(id);
    if (info && info.mapState === "IsViewable" && info.w >= minWidth && info.h >= minHeight) windows.push(info);
  }
  return windows;
}

export function activeWindowId(): string | undefined {
  const result = run("xdotool", ["getactivewindow"]);
  const id = result.stdout.trim();
  return result.ok && /^\d+$/.test(id) ? id : undefined;
}

export function focusedWindowId(): string | undefined {
  const result = run("xdotool", ["getwindowfocus"]);
  const id = result.stdout.trim();
  return result.ok && /^\d+$/.test(id) ? id : undefined;
}

export function windowName(id: string): string {
  return run("xdotool", ["getwindowname", id]).stdout.trim();
}

/** Root-window property naming the window manager's idea of the active window (EWMH). */
export function ewmhActiveWindow(): string | undefined {
  const result = run("xprop", ["-root", "_NET_ACTIVE_WINDOW"]);
  const match = /window id # (0x[0-9a-f]+)/.exec(result.stdout);
  return match ? String(Number.parseInt(match[1]!, 16)) : undefined;
}

export function key(combo: string): void {
  assertSafeToken(combo, "key combination");
  const result = run("xdotool", ["key", "--clearmodifiers", combo]);
  if (!result.ok) throw new Error(`xdotool key ${combo} failed`);
}

export function typeText(text: string, delayMs = 35): void {
  const result = run("xdotool", ["type", "--clearmodifiers", "--delay", String(delayMs), "--", text], 30_000);
  if (!result.ok) throw new Error("xdotool type failed");
}

export function click(x: number, y: number): void {
  if (![x, y].every((value) => Number.isFinite(value) && value >= 0)) throw new RangeError("invalid click point");
  const result = run("xdotool", ["mousemove", String(Math.round(x)), String(Math.round(y)), "click", "1"]);
  if (!result.ok) throw new Error("xdotool click failed");
}

function assertSafeToken(value: string, label: string): void {
  if (!/^[A-Za-z0-9_+]+$/.test(value)) throw new RangeError(`invalid ${label}`);
}

export interface ScreenGeometry {
  display: string;
  width: number;
  height: number;
}

export function screenGeometry(): ScreenGeometry {
  const display = process.env.DISPLAY;
  if (!display) throw new Error("DISPLAY is not set");
  const info = run("xdpyinfo", []);
  const match = /dimensions:\s+(\d+)x(\d+) pixels/.exec(info.stdout);
  if (!info.ok || !match) throw new Error("could not read the X screen size");
  return { display, width: Number(match[1]), height: Number(match[2]) };
}

/** One full-screen PNG through ffmpeg's x11grab, which is already required for recording. */
export function screenshot(path: string): void {
  const screen = screenGeometry();
  const result = run("ffmpeg", [
    "-y", "-loglevel", "error", "-f", "x11grab", "-video_size", `${screen.width}x${screen.height}`,
    "-i", screen.display, "-frames:v", "1", path,
  ], 30_000);
  if (!result.ok) throw new Error(`screenshot failed: ${result.stderr.slice(0, 200)}`);
}

/** Raw 8-bit grayscale pixels of a screen region, for blank-window detection. */
export function grabGray(rect: X11Rect): Uint8Array {
  const screen = screenGeometry();
  const x = Math.max(0, Math.min(rect.x, screen.width - 2));
  const y = Math.max(0, Math.min(rect.y, screen.height - 2));
  const w = Math.max(2, Math.min(rect.w, screen.width - x));
  const h = Math.max(2, Math.min(rect.h, screen.height - y));
  const even = (value: number) => value - (value % 2);
  const result = spawnSync("ffmpeg", [
    "-loglevel", "error", "-f", "x11grab", "-video_size", `${even(w)}x${even(h)}`,
    "-i", `${screen.display}+${x},${y}`, "-frames:v", "1", "-pix_fmt", "gray", "-f", "rawvideo", "-",
  ], { timeout: 30_000, maxBuffer: 64 * 1024 * 1024 });
  if (result.status !== 0 || !result.stdout) throw new Error("grayscale grab failed");
  return new Uint8Array(result.stdout);
}
