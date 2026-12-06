import { activeA11yWindow, center, dumpNativeUi, findByName, type A11yNode, type A11yWindow } from "./atspi";
import { click } from "./x11";

export const sleep = (ms: number): Promise<void> => new Promise((resolve) => setTimeout(resolve, ms));

export function escapeRegex(text: string): string {
  return text.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
}

export interface Snapshot {
  window: A11yWindow | undefined;
  error?: string;
}

export function snapshot(pid: number): Snapshot {
  const dump = dumpNativeUi(pid);
  return { window: activeA11yWindow(dump), ...(dump.ok ? {} : { error: dump.error ?? "atspi-error" }) };
}

/** Poll the active window's accessibility tree until `done` holds. Returns the last snapshot either way. */
export async function waitSnapshot(
  pid: number,
  done: (window: A11yWindow | undefined) => boolean,
  timeoutMs = 20_000,
  intervalMs = 400,
): Promise<Snapshot & { satisfied: boolean }> {
  const deadline = Date.now() + timeoutMs;
  let last: Snapshot = { window: undefined };
  do {
    last = snapshot(pid);
    if (done(last.window)) return { ...last, satisfied: true };
    await sleep(intervalMs);
  } while (Date.now() < deadline);
  return { ...last, satisfied: false };
}

export async function pollUntil<T>(probe: () => T | undefined | false | Promise<T | undefined | false>, timeoutMs: number, intervalMs = 250): Promise<T | undefined> {
  const deadline = Date.now() + timeoutMs;
  do {
    const value = await probe();
    if (value) return value as T;
    await sleep(intervalMs);
  } while (Date.now() < deadline);
  return undefined;
}

/** Click the named control in the active window using real OS input at its on-screen center. */
export function clickNode(node: A11yNode): void {
  const point = center(node);
  if (!point) throw new Error(`control ${JSON.stringify(node.name)} has no on-screen bounds`);
  click(point.x, point.y);
}

export async function clickNamed(pid: number, role: string, name: RegExp | string, timeoutMs = 15_000): Promise<A11yNode> {
  const found = await waitSnapshot(pid, (window) => findByName(window, role, name).length > 0, timeoutMs);
  const node = findByName(found.window, role, name)[0];
  if (!node) throw new Error(`no showing ${role} named ${String(name)} in the active window`);
  clickNode(node);
  return node;
}
