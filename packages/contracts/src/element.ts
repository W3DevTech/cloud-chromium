/**
 * The typed element commands (page.element_*). A caller names an element by a ref from
 * page.element_snapshot or by a CSS selector; the script that finds and checks it lives in the runtime
 * and runs in an isolated world, so neither the caller nor the page supplies or changes any of it.
 */

export const ELEMENT_METHODS = [
  "page.element_snapshot",
  "page.element_click",
  "page.element_fill",
  "page.element_select",
  "page.element_press"
] as const;

export type ElementMethod = typeof ELEMENT_METHODS[number];

export type ElementTarget = { ref: string } | { selector: string };

export const ELEMENT_LIMITS = {
  snapshotElements: 200,
  selector: 1024,
  ref: 64,
  value: 100_000,
  option: 1024
} as const;

export type ElementFailureReason =
  | "not_found" | "gone" | "changed" | "ambiguous" | "not_visible" | "disabled" | "obscured"
  /** The page moved focus to another element, so nothing was typed. */
  | "focus_moved"
  | "not_editable" | "not_select" | "option_not_found" | "invalid_selector"
  /** The Space's runtime (a paired native browser) has no element commands. */
  | "unsupported_runtime";

/** Why an element command did nothing. Carried by a failed receipt. */
export interface ElementFailure {
  reason: ElementFailureReason;
  [detail: string]: unknown;
}

/** The result of an applied page.element_fill: what the field held afterwards. */
export interface ElementFillResult {
  verified: boolean;
  /** False when the field was gone after typing. */
  found: boolean;
  length?: number;
  /** What the field holds when it is not what was typed. Never set for a password field. */
  actual?: string;
}
