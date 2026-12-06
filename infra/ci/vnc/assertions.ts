import type { A11yNode, A11yWindow, SpaceControlState } from "./lib/atspi";
import { center, parseSpaceLabel, spaceButtons } from "./lib/atspi";
import type { X11Rect, XWindowInfo } from "./lib/x11";

/**
 * Pure usability checks. Each takes observed state (X queries, accessibility
 * tree, DevTools target lists) and returns a verdict with an `actual` string
 * fit for events.jsonl. None of them touch the display, so they are unit
 * tested with fixture inputs including the failing cases.
 */
export interface Verdict {
  pass: boolean;
  actual: string;
  /** Stable machine-readable failure code when pass is false. */
  reason?: string;
}

const ok = (actual: string): Verdict => ({ pass: true, actual });
const bad = (reason: string, actual: string): Verdict => ({ pass: false, reason, actual });

export const MIN_WINDOW = { w: 800, h: 600 } as const;

export interface Blankness {
  stddev: number;
  dominantFraction: number;
  blank: boolean;
}

/** A frame is blank when nearly all pixels share one value or the spread is negligible. */
export function measureBlankness(gray: Uint8Array): Blankness {
  if (gray.length === 0) return { stddev: 0, dominantFraction: 1, blank: true };
  const histogram = new Uint32Array(256);
  let sum = 0;
  for (const value of gray) {
    histogram[value]! += 1;
    sum += value;
  }
  const mean = sum / gray.length;
  let variance = 0;
  let dominant = 0;
  for (let value = 0; value < 256; value += 1) {
    const count = histogram[value]!;
    if (count > dominant) dominant = count;
    variance += count * (value - mean) ** 2;
  }
  const stddev = Math.sqrt(variance / gray.length);
  const dominantFraction = dominant / gray.length;
  return { stddev, dominantFraction, blank: stddev < 2 || dominantFraction > 0.995 };
}

export function checkWindowUsable(windows: XWindowInfo[], blankness: Blankness | undefined): Verdict {
  if (windows.length === 0) return bad("no_visible_window", "no viewable browser window found on the display");
  const largest = [...windows].sort((a, b) => b.w * b.h - a.w * a.h)[0]!;
  if (largest.w < MIN_WINDOW.w || largest.h < MIN_WINDOW.h) {
    return bad("window_too_small", `largest window is ${largest.w}x${largest.h}, below ${MIN_WINDOW.w}x${MIN_WINDOW.h}`);
  }
  if (blankness === undefined) return bad("pixels_unreadable", "could not read the window pixels");
  if (blankness.blank) {
    return bad("window_blank", `window ${largest.w}x${largest.h} looks blank (stddev ${blankness.stddev.toFixed(1)}, dominant ${(blankness.dominantFraction * 100).toFixed(1)}%)`);
  }
  return ok(`window ${largest.w}x${largest.h}, stddev ${blankness.stddev.toFixed(1)}, dominant ${(blankness.dominantFraction * 100).toFixed(1)}%`);
}

export function checkSidebarVisible(window: A11yWindow | undefined): Verdict {
  if (!window) return bad("no_active_window_in_a11y", "no active browser window in the accessibility tree");
  const create = window.nodes.filter((node) => node.role === "push button" && node.name === "Create local Space" && node.showing);
  const group = window.nodes.filter((node) => /^Spaces( \(collapsed\))?$/.test(node.name) && node.showing);
  if (create.length === 0 && group.length === 0) {
    return bad("sidebar_missing", "neither the Spaces group nor the Create local Space button is showing");
  }
  const box = center(create[0] ?? group[0]!);
  const left = box !== undefined && window.x !== undefined && window.w ? box.x < window.x + window.w / 2 : true;
  if (!left) return bad("sidebar_not_on_leading_edge", "Spaces controls are not on the leading half of the window");
  return ok(`Spaces group ${group.length > 0 ? "present" : "absent"}, Create local Space ${create.length > 0 ? "present" : "absent"}`);
}

export function checkNewWindow(beforeIds: string[], after: XWindowInfo[]): Verdict {
  const added = after.filter((window) => !beforeIds.includes(window.id));
  if (added.length === 0) return bad("no_new_window", `window count stayed at ${after.length}`);
  if (added.length > 1) return bad("multiple_new_windows", `${added.length} new windows appeared`);
  return ok(`one new window ${added[0]!.w}x${added[0]!.h}`);
}

export function checkSpaceListed(window: A11yWindow | undefined, spaceName: string): Verdict {
  const names = spaceButtons(window).map((button) => button.name);
  if (names.includes(spaceName)) return ok(`selector lists ${spaceName} among ${names.length} Space buttons`);
  return bad("space_not_listed", `selector lists [${names.join(", ")}], not ${spaceName}`);
}

export function checkTitle(actual: string | undefined, expected: string): Verdict {
  if (actual === expected) return ok(`title is "${actual}"`);
  return bad("wrong_title", `title is ${JSON.stringify(actual ?? null)}, expected ${JSON.stringify(expected)}`);
}

export function checkTabCount(before: number, after: number, delta: number): Verdict {
  if (after - before === delta) return ok(`tab count ${before} -> ${after}`);
  return bad("unexpected_tab_count", `tab count ${before} -> ${after}, expected change ${delta}`);
}

/** After closing a tab exactly one remaining tab must be selected and it must be one of the remaining targets. */
export function checkActiveTabSane(selectedTabNames: string[], remainingTitles: string[]): Verdict {
  if (remainingTitles.length === 0) return bad("no_tabs_left", "no tabs remain after closing");
  if (selectedTabNames.length !== 1) return bad("active_tab_ambiguous", `${selectedTabNames.length} tabs report selected`);
  const name = selectedTabNames[0]!;
  const matches = remainingTitles.some((title) => title !== "" && name.includes(title));
  if (!matches) return bad("active_tab_unknown", `selected tab ${JSON.stringify(name)} matches no remaining page`);
  return ok(`active tab ${JSON.stringify(name)} among ${remainingTitles.length} remaining`);
}

export function checkFocusFollows(activeId: string | undefined, focusedId: string | undefined, expectedId: string): Verdict {
  if (activeId !== expectedId) return bad("wrong_active_window", `active window ${activeId ?? "none"}, expected ${expectedId}`);
  if (focusedId !== undefined && focusedId !== expectedId) {
    return bad("focus_not_in_active_window", `keyboard focus is in window ${focusedId}, expected ${expectedId}`);
  }
  return ok(`window ${expectedId} is active and focused`);
}

/** Keyboard traversal must land on every expected sidebar control within the sampled trail. */
export function checkTabOrder(trail: string[], expectedNames: RegExp[]): Verdict {
  const missing = expectedNames.filter((pattern) => !trail.some((name) => pattern.test(name)));
  if (missing.length === 0) return ok(`Tab reached ${expectedNames.length} expected controls in ${trail.length} presses`);
  return bad("tab_order_missing_control", `Tab never reached ${missing.map(String).join(", ")}; trail was [${trail.join(" | ")}]`);
}

export function checkControlState(
  window: A11yWindow | undefined,
  spaceName: string,
  expected: SpaceControlState,
  unaffected: Array<{ name: string; state: SpaceControlState }>,
): Verdict {
  const buttons = spaceButtons(window);
  const target = buttons.find((button) => button.name === spaceName);
  if (!target) return bad("space_button_missing", `no sidebar button for ${spaceName}; saw [${buttons.map((b) => b.label).join(", ")}]`);
  if (target.state !== expected) return bad("wrong_control_state", `${spaceName} shows ${target.state} control, expected ${expected}`);
  for (const other of unaffected) {
    const found = buttons.find((button) => button.name === other.name);
    if (!found) return bad("other_space_missing", `sidebar lost the button for ${other.name}`);
    if (found.state !== other.state) {
      return bad("other_space_changed", `${other.name} changed from ${other.state} to ${found.state} control`);
    }
  }
  return ok(`${spaceName} shows ${expected} control; ${unaffected.length} other Spaces unchanged`);
}

export function checkCentered(bar: X11Rect | undefined, window: X11Rect, tolerance = 0.12): Verdict {
  if (!bar || bar.w <= 0 || bar.h <= 0) return bad("bar_geometry_unknown", "the command bar has no readable bounds");
  const dx = Math.abs(bar.x + bar.w / 2 - (window.x + window.w / 2)) / window.w;
  if (dx > tolerance) return bad("bar_not_centered", `bar center is ${(dx * 100).toFixed(1)}% of the window width from center`);
  return ok(`bar centered within ${(dx * 100).toFixed(1)}% of window width`);
}

export function checkFieldFocused(focused: A11yNode | undefined, entryRoles: readonly string[] = ["entry", "text", "password text", "combo box"]): Verdict {
  if (!focused) return bad("nothing_focused", "no accessible element has keyboard focus");
  if (!entryRoles.includes(focused.role)) return bad("focus_not_on_field", `focus is on ${focused.role} ${JSON.stringify(focused.name)}`);
  return ok(`focus is on ${focused.role} ${JSON.stringify(focused.name)}`);
}

export { parseSpaceLabel };
