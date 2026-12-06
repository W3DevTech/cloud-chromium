/**
 * The ordered list of steps a complete tour run must record. The tour driver
 * emits exactly these ids and the analyzer fails a run that lacks one, so a
 * silently truncated tour cannot look green.
 */
export type StepPhase = "base" | "fixture" | "command_bar";

export interface StepSpec {
  id: string;
  title: string;
  phase: StepPhase;
}

export const TOUR_STEPS: readonly StepSpec[] = [
  { id: "desktop_ready", title: "X display and window manager are up", phase: "base" },
  { id: "browser_launch", title: "Fork launches headful and answers DevTools", phase: "base" },
  { id: "window_visible_nonblank", title: "Browser window is mapped, sized and not blank", phase: "base" },
  { id: "sidebar_visible_default", title: "Space sidebar and vertical tabs are visible by default", phase: "base" },
  { id: "signin_dex", title: "Sign-in through the Dex fixture reaches the signed-in state", phase: "fixture" },
  { id: "space_create_local", title: "Create local Space opens its own window", phase: "base" },
  { id: "space_selector_lists_created", title: "Space selector lists the created Space", phase: "base" },
  { id: "control_indicator_human", title: "Paired Space shows human control", phase: "fixture" },
  { id: "control_delegate_agent_scoped", title: "Delegating to the agent updates only that Space", phase: "fixture" },
  { id: "control_takeover_scoped", title: "Takeover restores human control and advances the epoch", phase: "fixture" },
  { id: "navigate_fixture_url", title: "Typing a URL loads the fixture page with the right title", phase: "base" },
  { id: "new_tab", title: "New tab opens inside the active Space window", phase: "base" },
  { id: "tab_close_active_sane", title: "Closing a tab leaves a sane active tab", phase: "base" },
  { id: "space_create_second", title: "A second local Space gets a separate window", phase: "base" },
  { id: "space_switch_focus_follows", title: "Switching Spaces activates the right window and focus follows", phase: "base" },
  { id: "keyboard_tab_order_sidebar", title: "Keyboard Tab order reaches the sidebar controls", phase: "base" },
  { id: "command_bar_open", title: "Ctrl+T opens a centered command bar with a focused field", phase: "command_bar" },
  { id: "command_bar_filter", title: "Typing filters the bar results", phase: "command_bar" },
  { id: "command_bar_enter_switches", title: "Enter switches to an open tab", phase: "command_bar" },
  { id: "command_bar_escape_restores_focus", title: "Esc restores the prior focus", phase: "command_bar" },
  { id: "command_bar_incognito_stock_ntp", title: "Incognito keeps the stock new tab", phase: "command_bar" },
  { id: "command_bar_other_spaces_hidden", title: "Other Spaces' tabs are hidden by default", phase: "command_bar" },
  { id: "command_bar_all_spaces_default_off", title: "The All Spaces toggle defaults to off", phase: "command_bar" },
  { id: "command_bar_agent_space_blocked", title: "An agent-owned or stale-lease Space blocks actions with a visible reason", phase: "command_bar" },
  { id: "no_crash_or_hang", title: "No crash, blank window or hang during the whole tour", phase: "base" },
];

export const REQUIRED_STEP_IDS: readonly string[] = TOUR_STEPS.map((step) => step.id);

export function stepSpec(id: string): StepSpec | undefined {
  return TOUR_STEPS.find((step) => step.id === id);
}
