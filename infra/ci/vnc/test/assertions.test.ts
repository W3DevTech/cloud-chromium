import { describe, expect, test } from "bun:test";
import {
  checkActiveTabSane, checkCentered, checkControlState, checkFieldFocused, checkFocusFollows, checkNewWindow, checkSidebarVisible,
  checkSpaceListed, checkTabCount, checkTabOrder, checkTitle, checkWindowUsable, measureBlankness,
} from "../assertions";
import type { A11yNode, A11yWindow } from "../lib/atspi";
import { parseSpaceLabel, spaceButtons } from "../lib/atspi";
import type { XWindowInfo } from "../lib/x11";
import { parseXWinInfo } from "../lib/x11";

const node = (role: string, name: string, extra: Partial<A11yNode> = {}): A11yNode => ({ role, name, depth: 2, showing: true, focused: false, selected: false, active: false, x: 10, y: 10, w: 100, h: 30, ...extra });
const windowWith = (nodes: A11yNode[]): A11yWindow => ({ ...node("frame", "Chromium", { depth: 0, active: true, x: 0, y: 0, w: 1440, h: 900 }), nodes });
const sidebar = (labels: string[]) => [
  node("panel", "Spaces", { depth: 1 }),
  node("push button", "Create local Space"),
  ...labels.map((label) => node("push button", label)),
  node("push button", "New Tab", { depth: 1 }),
];
const x = (id: string, w: number, h: number): XWindowInfo => ({ id, x: 0, y: 0, w, h, mapState: "IsViewable", name: "c" });

describe("blank window detection", () => {
  test("a uniform frame is blank and a varied frame is not", () => {
    expect(measureBlankness(new Uint8Array(10_000).fill(255)).blank).toBe(true);
    const varied = new Uint8Array(10_000).map((_, i) => (i % 7 === 0 ? 20 : i % 5 === 0 ? 200 : 240));
    expect(measureBlankness(varied).blank).toBe(false);
    expect(measureBlankness(new Uint8Array(0)).blank).toBe(true);
  });

  test("window usability covers missing, small, blank and healthy windows", () => {
    const healthy = measureBlankness(new Uint8Array(1000).map((_, i) => i % 9 * 25));
    expect(checkWindowUsable([], healthy)).toMatchObject({ pass: false, reason: "no_visible_window" });
    expect(checkWindowUsable([x("1", 400, 300)], healthy)).toMatchObject({ pass: false, reason: "window_too_small" });
    expect(checkWindowUsable([x("1", 1440, 900)], measureBlankness(new Uint8Array(1000).fill(255)))).toMatchObject({ pass: false, reason: "window_blank" });
    expect(checkWindowUsable([x("1", 1440, 900)], undefined)).toMatchObject({ pass: false, reason: "pixels_unreadable" });
    expect(checkWindowUsable([x("1", 1440, 900)], healthy).pass).toBe(true);
  });
});

describe("sidebar and Spaces", () => {
  test("sidebar visible requires the Spaces group or create button, on the leading edge", () => {
    expect(checkSidebarVisible(windowWith(sidebar([]))).pass).toBe(true);
    expect(checkSidebarVisible(windowWith([node("push button", "New Tab")]))).toMatchObject({ pass: false, reason: "sidebar_missing" });
    expect(checkSidebarVisible(undefined)).toMatchObject({ pass: false, reason: "no_active_window_in_a11y" });
    const trailing = windowWith([node("push button", "Create local Space", { x: 1300 })]);
    expect(checkSidebarVisible(trailing)).toMatchObject({ pass: false, reason: "sidebar_not_on_leading_edge" });
  });

  test("space labels parse and exclude the create button and controls outside the group", () => {
    expect(parseSpaceLabel("Local Space 1 (agent control)")).toEqual({ name: "Local Space 1", state: "agent" });
    expect(parseSpaceLabel("Local Space 2")).toEqual({ name: "Local Space 2", state: "none" });
    expect(parseSpaceLabel("X (expired)").state).toBe("expired");
    const buttons = spaceButtons(windowWith(sidebar(["Local Space 1 (human control)", "Local Space 2"])));
    expect(buttons.map((button) => button.label)).toEqual(["Local Space 1 (human control)", "Local Space 2"]);
  });

  test("selector must list the created Space", () => {
    const window = windowWith(sidebar(["Local Space 1"]));
    expect(checkSpaceListed(window, "Local Space 1").pass).toBe(true);
    expect(checkSpaceListed(window, "Local Space 2")).toMatchObject({ pass: false, reason: "space_not_listed" });
  });

  test("a new window is exactly one added window", () => {
    expect(checkNewWindow(["1"], [x("1", 900, 700), x("2", 900, 700)]).pass).toBe(true);
    expect(checkNewWindow(["1"], [x("1", 900, 700)])).toMatchObject({ pass: false, reason: "no_new_window" });
    expect(checkNewWindow(["1"], [x("1", 900, 700), x("2", 900, 700), x("3", 900, 700)])).toMatchObject({ pass: false, reason: "multiple_new_windows" });
  });
});

describe("control indicator scoping", () => {
  const unaffected = [{ name: "Local Space 2", state: "none" as const }];
  test("passes when the target changed and the other Space did not", () => {
    const window = windowWith(sidebar(["Local Space 1 (agent control)", "Local Space 2"]));
    expect(checkControlState(window, "Local Space 1", "agent", unaffected).pass).toBe(true);
  });
  test("fails when the target shows the wrong state, is missing, or another Space changed", () => {
    const window = windowWith(sidebar(["Local Space 1 (human control)", "Local Space 2"]));
    expect(checkControlState(window, "Local Space 1", "agent", unaffected)).toMatchObject({ pass: false, reason: "wrong_control_state" });
    expect(checkControlState(window, "Nope", "agent", unaffected)).toMatchObject({ pass: false, reason: "space_button_missing" });
    const leaked = windowWith(sidebar(["Local Space 1 (agent control)", "Local Space 2 (agent control)"]));
    expect(checkControlState(leaked, "Local Space 1", "agent", unaffected)).toMatchObject({ pass: false, reason: "other_space_changed" });
    const lost = windowWith(sidebar(["Local Space 1 (agent control)"]));
    expect(checkControlState(lost, "Local Space 1", "agent", unaffected)).toMatchObject({ pass: false, reason: "other_space_missing" });
  });
});

describe("tabs, focus and keyboard order", () => {
  test("title and tab count", () => {
    expect(checkTitle("Tour page A", "Tour page A").pass).toBe(true);
    expect(checkTitle(undefined, "Tour page A")).toMatchObject({ pass: false, reason: "wrong_title" });
    expect(checkTabCount(1, 2, 1).pass).toBe(true);
    expect(checkTabCount(1, 1, 1)).toMatchObject({ pass: false, reason: "unexpected_tab_count" });
  });
  test("active tab after close must be unique and one of the remaining pages", () => {
    expect(checkActiveTabSane(["Tour page A - Chromium"], ["Tour page A"]).pass).toBe(true);
    expect(checkActiveTabSane([], ["Tour page A"])).toMatchObject({ pass: false, reason: "active_tab_ambiguous" });
    expect(checkActiveTabSane(["a", "b"], ["Tour page A"])).toMatchObject({ pass: false, reason: "active_tab_ambiguous" });
    expect(checkActiveTabSane(["Closed tab"], ["Tour page A"])).toMatchObject({ pass: false, reason: "active_tab_unknown" });
    expect(checkActiveTabSane([], [])).toMatchObject({ pass: false, reason: "no_tabs_left" });
  });
  test("focus follows the activated window", () => {
    expect(checkFocusFollows("5", "5", "5").pass).toBe(true);
    expect(checkFocusFollows("4", "4", "5")).toMatchObject({ pass: false, reason: "wrong_active_window" });
    expect(checkFocusFollows("5", "4", "5")).toMatchObject({ pass: false, reason: "focus_not_in_active_window" });
  });
  test("Tab order must reach every expected control", () => {
    const expected = [/^Create local Space$/, /^Local Space 1/];
    expect(checkTabOrder(["", "Create local Space", "Local Space 1 (human control)"], expected).pass).toBe(true);
    expect(checkTabOrder(["Create local Space", "Address and search bar"], expected)).toMatchObject({ pass: false, reason: "tab_order_missing_control" });
  });
  test("command bar geometry and focus checks", () => {
    const win = { x: 0, y: 0, w: 1000, h: 800 };
    expect(checkCentered({ x: 300, y: 100, w: 400, h: 300 }, win).pass).toBe(true);
    expect(checkCentered({ x: 0, y: 100, w: 400, h: 300 }, win)).toMatchObject({ pass: false, reason: "bar_not_centered" });
    expect(checkCentered(undefined, win)).toMatchObject({ pass: false, reason: "bar_geometry_unknown" });
    expect(checkFieldFocused(node("entry", "Search", { focused: true })).pass).toBe(true);
    expect(checkFieldFocused(node("push button", "x", { focused: true }))).toMatchObject({ pass: false, reason: "focus_not_on_field" });
    expect(checkFieldFocused(undefined)).toMatchObject({ pass: false, reason: "nothing_focused" });
  });
});

describe("xwininfo parsing", () => {
  test("reads geometry, map state and name", () => {
    const text = `\nxwininfo: Window id: 0x200020 "usability smoke"\n\n  Absolute upper-left X:  101\n  Absolute upper-left Y:  120\n  Width: 900\n  Height: 700\n  Map State: IsViewable\n`;
    expect(parseXWinInfo(text)).toEqual({ x: 101, y: 120, w: 900, h: 700, mapState: "IsViewable", name: "usability smoke" });
    expect(parseXWinInfo("garbage")).toBeUndefined();
  });
});
