import { checkCentered, checkFieldFocused, type Verdict } from "./assertions";
import { dumpNativeUi, focusedNode, type A11yDump, type A11yNode, type A11yWindow } from "./lib/atspi";
import { pollUntil, sleep, snapshot } from "./lib/ui";
import { skip, verdict, type StepResult } from "./lib/tour-runner";
import type { TourContext } from "./lib/context";
import { pageTitle } from "./lib/fixture-pages";
import { activeWindowId, browserWindows, key, typeText } from "./lib/x11";

/**
 * Command-bar steps (feature kCloudChromeCommandBar, default off; Ctrl+T on Linux).
 *
 * The bar is not on origin/main yet. These steps therefore only run when the
 * `command_bar` workflow input is true AND the binary embeds the feature
 * name; otherwise each step is recorded as skipped (never as passed). The
 * accessibility names below are best-effort guesses to be calibrated against
 * the landed UI; until then a detected-but-unrecognised bar fails loudly
 * instead of passing.
 */
export const COMMAND_BAR_UI = {
  container: /command bar/i,
  resultRoles: ["list item", "table cell", "menu item", "option"],
  allSpacesToggle: /all spaces/i,
  blockedReason: /(agent|lease|control|blocked|unavailable)/i,
} as const;

const STEP_IDS = [
  "command_bar_open",
  "command_bar_filter",
  "command_bar_enter_switches",
  "command_bar_escape_restores_focus",
  "command_bar_incognito_stock_ntp",
  "command_bar_other_spaces_hidden",
  "command_bar_all_spaces_default_off",
  "command_bar_agent_space_blocked",
] as const;

interface BarView {
  window: A11yWindow;
  bar: A11yNode;
  items: A11yNode[];
}

function allWindows(dump: A11yDump): A11yWindow[] {
  return dump.windows.filter((window) => window.showing);
}

export function findBar(dump: A11yDump): BarView | undefined {
  for (const window of allWindows(dump)) {
    const bar = window.nodes.find((node) => node.showing && COMMAND_BAR_UI.container.test(node.name));
    if (bar) {
      const items = window.nodes.filter((node) => node.showing && (COMMAND_BAR_UI.resultRoles as readonly string[]).includes(node.role));
      return { window, bar, items };
    }
  }
  return undefined;
}

async function openBar(ctx: TourContext): Promise<BarView | undefined> {
  key("ctrl+t");
  return pollUntil(() => findBar(dumpNativeUi(ctx.browser.pid)), 8_000, 400);
}

async function closeBar(ctx: TourContext): Promise<void> {
  key("Escape");
  await pollUntil(() => findBar(dumpNativeUi(ctx.browser.pid)) === undefined, 5_000, 400);
}

function activeRect(ctx: TourContext) {
  const id = activeWindowId();
  return browserWindows(ctx.browser.pid).find((window) => window.id === id);
}

function barVerdict(view: BarView | undefined, whenMissing: string): Verdict | undefined {
  return view ? undefined : { pass: false, reason: "bar_not_found", actual: whenMissing };
}

export async function runCommandBarSteps(ctx: TourContext): Promise<void> {
  const { runner } = ctx;
  if (!ctx.commandBar.requested || !ctx.commandBar.detected) {
    const reason = ctx.commandBar.requested ? "feature_absent" : "not_requested";
    const actual = ctx.commandBar.requested
      ? "the binary does not embed the command bar feature; nothing was exercised"
      : "the command_bar input is false; nothing was exercised";
    for (const id of STEP_IDS) {
      await runner.step({ id, action: "command bar check", expected: "n/a" }, async () => skip(reason, actual));
    }
    return;
  }

  let priorFocus: { role: string; name: string } | undefined;

  await runner.step({
    id: "command_bar_open",
    action: "Press Ctrl+T in a Space window",
    expected: "a command bar appears centered over the window with a focused text field",
  }, async (): Promise<StepResult> => {
    const before = focusedNode(snapshot(ctx.browser.pid).window);
    priorFocus = before ? { role: before.role, name: before.name } : undefined;
    const view = await openBar(ctx);
    const missing = barVerdict(view, "no element matching the command bar appeared after Ctrl+T");
    if (missing) return verdict(missing);
    const field = checkFieldFocused(focusedNode(view!.window));
    if (!field.pass) return verdict(field);
    const window = activeRect(ctx);
    if (!window) return verdict({ pass: false, reason: "no_active_window", actual: "no browser window is active" });
    const centered = checkCentered(view!.bar.w ? { x: view!.bar.x ?? 0, y: view!.bar.y ?? 0, w: view!.bar.w, h: view!.bar.h ?? 0 } : undefined, window);
    return verdict(centered.pass ? { pass: true, actual: `${field.actual}; ${centered.actual}` } : centered);
  });

  await runner.step({
    id: "command_bar_filter",
    action: "Type the title of an open tab into the bar",
    expected: "results narrow to entries that match the typed text",
    requires: ["command_bar_open"],
  }, async () => {
    const before = findBar(dumpNativeUi(ctx.browser.pid))?.items.length ?? 0;
    const term = pageTitle("a").toLowerCase();
    typeText(term);
    await sleep(600);
    const view = findBar(dumpNativeUi(ctx.browser.pid));
    if (!view) return verdict({ pass: false, reason: "bar_closed", actual: "the bar closed while typing" });
    const matching = view.items.filter((item) => item.name.toLowerCase().includes(term));
    const stray = view.items.filter((item) => !item.name.toLowerCase().includes(term));
    return verdict(matching.length > 0 && stray.length === 0
      ? { pass: true, actual: `${before} results narrowed to ${matching.length} matching` }
      : { pass: false, reason: "filter_not_applied", actual: `${matching.length} matching and ${stray.length} non-matching results after typing` });
  });

  await runner.step({
    id: "command_bar_enter_switches",
    action: "Press Enter on the filtered result",
    expected: "the bar closes and the matching open tab becomes the active tab",
    requires: ["command_bar_filter"],
  }, async () => {
    key("Return");
    const closed = await pollUntil(() => findBar(dumpNativeUi(ctx.browser.pid)) === undefined, 5_000, 400);
    if (!closed) return verdict({ pass: false, reason: "bar_still_open", actual: "the bar stayed open after Enter" });
    const selected = snapshot(ctx.browser.pid).window?.nodes.filter((node) => node.role === "page tab" && node.selected) ?? [];
    const expected = pageTitle("a");
    return verdict(selected.some((node) => node.name.includes(expected))
      ? { pass: true, actual: `selected tab is ${JSON.stringify(selected[0]!.name)}` }
      : { pass: false, reason: "tab_not_switched", actual: `selected tabs are [${selected.map((node) => node.name).join(", ")}], expected one containing ${expected}` });
  });

  await runner.step({
    id: "command_bar_escape_restores_focus",
    action: "Open the bar and press Escape",
    expected: "the bar closes and keyboard focus returns to where it was",
    requires: ["command_bar_open"],
  }, async () => {
    const before = focusedNode(snapshot(ctx.browser.pid).window);
    const beforeRef = before ? { role: before.role, name: before.name } : priorFocus;
    const opened = await openBar(ctx);
    if (!opened) return verdict({ pass: false, reason: "bar_not_found", actual: "the bar did not reopen" });
    await closeBar(ctx);
    const after = focusedNode(snapshot(ctx.browser.pid).window);
    if (findBar(dumpNativeUi(ctx.browser.pid))) return verdict({ pass: false, reason: "bar_still_open", actual: "Escape did not close the bar" });
    const same = beforeRef !== undefined && after !== undefined && after.role === beforeRef.role && after.name === beforeRef.name;
    return verdict(same
      ? { pass: true, actual: `focus restored to ${after!.role} ${JSON.stringify(after!.name)}` }
      : { pass: false, reason: "focus_not_restored", actual: `focus was ${JSON.stringify(beforeRef ?? null)}, is ${JSON.stringify(after ? { role: after.role, name: after.name } : null)}` });
  });

  await runner.step({
    id: "command_bar_incognito_stock_ntp",
    action: "Open an incognito window and press Ctrl+T",
    expected: "no command bar appears; a stock new tab page opens",
  }, async () => {
    const windowsBefore = browserWindows(ctx.browser.pid).length;
    key("ctrl+shift+n");
    const opened = await pollUntil(() => browserWindows(ctx.browser.pid).length > windowsBefore, 10_000);
    if (!opened) return verdict({ pass: false, reason: "no_incognito_window", actual: "Ctrl+Shift+N did not open a window" });
    const targetsBefore = (await ctx.browser.pages()).length;
    key("ctrl+t");
    await sleep(1_500);
    const bar = findBar(dumpNativeUi(ctx.browser.pid));
    const pages = await ctx.browser.pages();
    const stock = pages.some((page) => /^chrome:\/\/newtab|^chrome-search:\/\/|^chrome:\/\/new-tab-page/.test(page.url));
    key("ctrl+shift+w");
    await sleep(800);
    return verdict(!bar && stock && pages.length > targetsBefore
      ? { pass: true, actual: "Ctrl+T in incognito opened a stock new tab and no bar" }
      : { pass: false, reason: "incognito_ntp_changed", actual: `bar present: ${Boolean(bar)}; stock NTP present: ${stock}; tabs ${targetsBefore} -> ${pages.length}` });
  });

  await runner.step({
    id: "command_bar_other_spaces_hidden",
    action: "Search for a tab that only exists in another Space",
    expected: "tabs from other Spaces are not listed by default",
    requires: ["command_bar_open"],
  }, async () => {
    const view = await openBar(ctx);
    if (!view) return verdict({ pass: false, reason: "bar_not_found", actual: "the bar did not open" });
    const foreign = pageTitle("b").toLowerCase();
    typeText(foreign);
    await sleep(600);
    const after = findBar(dumpNativeUi(ctx.browser.pid));
    const leaked = after?.items.filter((item) => item.name.toLowerCase().includes(foreign)) ?? [];
    await closeBar(ctx);
    return verdict(leaked.length === 0
      ? { pass: true, actual: "no results from the other Space" }
      : { pass: false, reason: "other_space_tabs_visible", actual: `${leaked.length} results from another Space were listed` });
  });

  await runner.step({
    id: "command_bar_all_spaces_default_off",
    action: "Read the All Spaces toggle when the bar opens",
    expected: "the toggle exists and is off",
    requires: ["command_bar_open"],
  }, async () => {
    const view = await openBar(ctx);
    if (!view) return verdict({ pass: false, reason: "bar_not_found", actual: "the bar did not open" });
    const toggle = view.window.nodes.find((node) => node.showing && COMMAND_BAR_UI.allSpacesToggle.test(node.name));
    await closeBar(ctx);
    if (!toggle) return verdict({ pass: false, reason: "toggle_missing", actual: "no control named like All Spaces is showing" });
    return verdict(toggle.checked
      ? { pass: false, reason: "toggle_on_by_default", actual: "the All Spaces toggle is on at open" }
      : { pass: true, actual: "the All Spaces toggle is off at open" });
  });

  await runner.step({
    id: "command_bar_agent_space_blocked",
    action: "Delegate the paired Space to the agent, then try to act on it from the bar",
    expected: "the action is refused with a visible reason",
    requires: ["control_takeover_scoped"],
  }, async () => {
    const { api, paired } = ctx;
    if (!api || !paired) return skip("fixture_unavailable", "no product fixture to create an agent-owned Space");
    const spaces = await api.listSpaces(paired.ownerSessionId);
    const lease = spaces.find((space) => space.id === paired.productSpaceId)?.lease;
    if (!lease) return verdict({ pass: false, reason: "lease_unreadable", actual: "the paired Space has no readable lease" });
    const delegated = await api.control(paired.ownerSessionId, {
      operation: "delegate", spaceId: paired.productSpaceId, subjectId: paired.agentSubjectId,
      expectedEpoch: lease.epoch, expectedRuntimeGeneration: lease.runtimeGeneration,
    });
    try {
      const view = await openBar(ctx);
      if (!view) return verdict({ pass: false, reason: "bar_not_found", actual: "the bar did not open" });
      typeText(paired.name);
      await sleep(600);
      key("Return");
      await sleep(800);
      const reason = dumpNativeUi(ctx.browser.pid).windows
        .flatMap((window) => window.nodes)
        .find((node) => node.showing && COMMAND_BAR_UI.blockedReason.test(node.name) && node.role !== "push button");
      await closeBar(ctx);
      return verdict(reason
        ? { pass: true, actual: `visible reason: ${JSON.stringify(reason.name.slice(0, 80))}` }
        : { pass: false, reason: "no_visible_reason", actual: `acting on an agent-owned Space (epoch ${delegated.epoch}) showed no reason text` });
    } finally {
      const current = (await api.listSpaces(paired.ownerSessionId)).find((space) => space.id === paired.productSpaceId)?.lease;
      if (current?.holder === "agent") {
        await api.control(paired.ownerSessionId, {
          operation: "takeover", spaceId: paired.productSpaceId,
          expectedEpoch: current.epoch, expectedRuntimeGeneration: current.runtimeGeneration,
        });
      }
    }
  });
}

