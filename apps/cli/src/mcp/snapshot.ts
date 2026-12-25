import type { AccessibilitySnapshotNode } from "../../../../packages/contracts/src";
import type { EnumeratedElement } from "./page-agent";

/** The accessibility roles that can carry a reference. */
const REF_ROLES = new Set([
  "button", "link", "textbox", "searchbox", "checkbox", "radio", "switch", "combobox", "listbox",
  "option", "menuitem", "tab", "slider", "spinbutton"
]);
/** Roles that only repeat what their parent already says or add nothing for an agent. */
const SKIPPED_ROLES = new Set(["inlinetextbox", "labeltext", "none", "presentation", "linebreak", "listmarker"]);

/** Roles that say nothing when they have no name: wrappers, and the shapes of an icon. Left out of a local outline. */
const WRAPPER_ROLES = new Set(["genericcontainer", "row", "cell", "layouttable", "layouttablerow", "layouttablecell", "graphicsobject"]);

export interface SnapshotElement extends EnumeratedElement {
  ref: string;
}

export interface FormattedSnapshot {
  text: string;
  elements: SnapshotElement[];
  /** Interactive nodes that could not be tied to exactly one element. */
  withoutRef: number;
}

function roleKey(role: string, name: string | undefined): string {
  return role.toLowerCase() + "\u0000" + (name ?? "");
}

/**
 * Tie the browser's accessibility nodes to the elements the page agent
 * registered. A group is matched only when both lists agree on how many
 * nodes it has, because a wrong guess would aim an action at another element.
 */
export function assignReferences(
  nodes: readonly AccessibilitySnapshotNode[],
  elements: readonly EnumeratedElement[]
): { refs: Map<number, EnumeratedElement>; withoutRef: number } {
  const byKey = new Map<string, EnumeratedElement[]>();
  for (const element of elements) {
    const key = roleKey(element.role, element.name);
    byKey.set(key, [...(byKey.get(key) ?? []), element]);
  }
  const nodesByKey = new Map<string, number[]>();
  nodes.forEach((node, index) => {
    if (!REF_ROLES.has(node.role.toLowerCase())) return;
    const key = roleKey(node.role, node.name);
    nodesByKey.set(key, [...(nodesByKey.get(key) ?? []), index]);
  });
  const refs = new Map<number, EnumeratedElement>();
  let withoutRef = 0;
  for (const [key, indexes] of nodesByKey) {
    const candidates = byKey.get(key);
    if (candidates === undefined || candidates.length !== indexes.length) {
      withoutRef += indexes.length;
      continue;
    }
    indexes.forEach((nodeIndex, position) => refs.set(nodeIndex, candidates[position]!));
  }
  return { refs, withoutRef };
}

/** The longest name a line shows, and the longest text of a local outline: a paragraph is there to be read. */
const NAME_LIMIT = 160;
const LOCAL_TEXT_LIMIT = 2000;
/** A local outline ends here even when it has few lines, so that an answer stays one an agent can take in. */
const LOCAL_SIZE_LIMIT = 80_000;

function quote(value: string, max = NAME_LIMIT): string {
  const text = value.length > max ? value.slice(0, max) + "..." : value;
  return JSON.stringify(text);
}

function attributes(element: EnumeratedElement): string {
  const out: string[] = [];
  if (element.type !== undefined && !["text", "submit"].includes(element.type) && element.tag === "input") {
    out.push("type=" + element.type);
  }
  if (element.checked !== undefined) out.push(element.checked === "mixed" ? "checked=mixed" : element.checked ? "checked" : "unchecked");
  if (element.value !== undefined && element.value !== "") out.push("value=" + quote(element.value, 120));
  if (element.placeholder !== undefined && element.placeholder !== element.name) out.push("placeholder=" + quote(element.placeholder, 60));
  if (element.disabled) out.push("disabled");
  if (element.required) out.push("required");
  if (element.readonly) out.push("readonly");
  if (element.expanded !== undefined) out.push(element.expanded ? "expanded" : "collapsed");
  // The local browser's address is what page_open takes, so it is not cut short.
  if (element.href !== undefined) out.push("href=" + quote(element.href, element.tag === "" ? 2000 : 100));
  const state = element as { selected?: boolean; invalid?: boolean };
  if (state.selected === true) out.push("selected");
  if (state.invalid === true) out.push("invalid");
  if (element.options !== undefined) {
    const items = element.options.map((option) => {
      const label = option.label.length > 0 ? option.label : option.value;
      const shown = option.value !== label && option.value.length > 0 ? label + "=" + option.value : label;
      return (option.selected ? "*" : "") + quote(shown, 60);
    });
    out.push("options=[" + items.join(", ") + "]");
  }
  return out.length === 0 ? "" : " " + out.join(" ");
}

/**
 * The roles, as the local browser names them, that are listed as elements beside the outline. Every line of a
 * local outline carries a ref, so listing all of them would say the page twice.
 */
const LOCAL_ELEMENT_ROLES = new Set([
  "button", "togglebutton", "popupbutton", "link", "textfield", "searchbox", "textfieldwithcombobox", "checkbox",
  "radiobutton", "switch", "comboboxselect", "comboboxmenubutton", "comboboxgrouping", "listbox", "listboxoption",
  "menulistoption", "menuitem", "menuitemcheckbox", "menuitemradio", "tab", "slider", "spinbutton", "date", "datetime",
  "inputtime", "colorwell", "disclosuretriangle"
]);

export function isLocalControl(element: SnapshotElement): boolean {
  return LOCAL_ELEMENT_ROLES.has(element.role.toLowerCase());
}

/**
 * A node of the local browser's snapshot. `ref` names its element for the element commands; nodes the page
 * generates have none.
 */
export type LocalSnapshotNode = AccessibilitySnapshotNode & {
  ref?: unknown; value?: unknown; checked?: unknown; selected?: unknown; disabled?: unknown; readonly?: unknown;
  required?: unknown; invalid?: unknown; expanded?: unknown; href?: unknown;
};

/** The state of a control and where a link goes, as far as the browser sent them. */
function localState(node: LocalSnapshotNode): Record<string, unknown> {
  const out: Record<string, unknown> = {};
  if (node.checked === "true" || node.checked === "false") out.checked = node.checked === "true";
  else if (node.checked === "mixed") out.checked = "mixed";
  for (const key of ["selected", "disabled", "readonly", "required", "invalid"] as const) {
    if (node[key] === true) out[key] = true;
  }
  if (typeof node.expanded === "boolean") out.expanded = node.expanded;
  if (typeof node.href === "string" && node.href !== "") out.href = node.href;
  return out;
}

/**
 * The elements of a local snapshot by node index: the browser names them itself. `refFor` gives the agent's
 * ref (e3) for the browser's.
 */
export function localReferences(
  nodes: readonly LocalSnapshotNode[], refFor: (browserRef: string) => string
): Map<number, EnumeratedElement> {
  const refs = new Map<number, EnumeratedElement>();
  nodes.forEach((node, index) => {
    const role = node.role.toLowerCase();
    if (typeof node.ref !== "string" || node.ref === "" || role === "rootwebarea" || SKIPPED_ROLES.has(role)) return;
    if ((node.name ?? "") === "" && (WRAPPER_ROLES.has(role) || role === "group" || role === "generic")) return;
    refs.set(index, {
      id: refFor(node.ref), role: node.role, name: node.name ?? "", tag: "",
      ...(typeof node.value === "string" && node.value !== "" ? { value: node.value } : {}),
      ...localState(node)
    });
  });
  return refs;
}

/** An outline of the page: structure from the browser, references from the page agent. */
export function formatSnapshot(
  nodes: readonly AccessibilitySnapshotNode[],
  elements: readonly EnumeratedElement[],
  /** local: the browser named the elements itself (see localReferences); it cuts at 2048 nodes. */
  options: { truncated: boolean; maxLines?: number; local?: ReadonlyMap<number, EnumeratedElement> }
): FormattedSnapshot {
  const { refs, withoutRef } = options.local === undefined ? assignReferences(nodes, elements)
    : { refs: options.local, withoutRef: 0 };
  const local = options.local !== undefined;
  const lines: string[] = [];
  const used: SnapshotElement[] = [];
  const stack: Array<{ depth: number; name: string; printed: boolean }> = [];
  const maxLines = options.maxLines ?? 400;
  const nameOfRef = (index: number) => (refs.has(index) ? nodes[index]!.name ?? "" : undefined);
  let previousRefName: string | undefined;
  let size = 0;
  const full = () => lines.length >= maxLines || (local && size >= LOCAL_SIZE_LIMIT);
  for (let index = 0; index < nodes.length; index += 1) {
    const node = nodes[index]!;
    const role = node.role;
    const lower = role.toLowerCase();
    const depth = node.depth ?? 0;
    while (stack.length > 0 && stack[stack.length - 1]!.depth >= depth) stack.pop();
    const name = node.name ?? "";
    const parent = stack.length > 0 ? stack[stack.length - 1]! : undefined;
    let print = !SKIPPED_ROLES.has(lower);
    if (print && lower === "statictext") {
      // Text that only repeats its parent's name, or the label of the field right before or after it.
      let next: number | undefined;
      for (let ahead = index + 1; ahead < nodes.length && ahead <= index + 3; ahead += 1) {
        if (!SKIPPED_ROLES.has(nodes[ahead]!.role.toLowerCase()) && nodes[ahead]!.role.toLowerCase() !== "statictext") { next = ahead; break; }
      }
      const nextName = next === undefined ? undefined : nameOfRef(next);
      if (name.length === 0 || (parent !== undefined && parent.name.length > 0 &&
        (local ? parent.name.slice(0, NAME_LIMIT) : parent.name).includes(name)) ||
        nextName === name || previousRefName === name) print = false;
    }
    if (print && (lower === "generic" || lower === "group") && name.length === 0 && !refs.has(index)) print = false;
    if (print && local && name.length === 0 && WRAPPER_ROLES.has(lower)) print = false;
    const element = refs.get(index);
    if (print) {
      const indent = "  ".repeat(Math.min(stack.filter((entry) => entry.printed).length, 8));
      const label = lower === "statictext" ? "text" : lower === "rootwebarea" ? "page" : role;
      let line = indent + "- " + label + (name.length > 0 ? " " + quote(name, local && lower === "statictext" ? LOCAL_TEXT_LIMIT : NAME_LIMIT) : "");
      if (element !== undefined) line += " [ref=" + element.id + "]" + attributes(element);
      // Only what is shown can be named. In a local outline the refs of lines past the cut are not kept.
      if (element !== undefined && (!local || !full())) used.push({ ...element, ref: element.id });
      if (!full()) {
        lines.push(line);
        size += line.length;
      }
    }
    if (lower !== "statictext") previousRefName = element === undefined ? undefined : name;
    stack.push({ depth, name, printed: print });
  }
  const notes: string[] = [];
  if (lines.length < maxLines && full()) {
    notes.push("Outline cut at " + LOCAL_SIZE_LIMIT + " characters: this page has very long texts, and the rest is not shown.");
  } else if (lines.length >= maxLines) {
    notes.push("Outline cut at " + maxLines + " lines." + (local && maxLines < 1000
      ? " Call page_snapshot with a larger maxLines (up to 1000) for the rest." : ""));
  }
  if (options.truncated) {
    notes.push(local ? "The browser cut this snapshot (limit of 2048 nodes), so the end of the page is missing and cannot be " +
        "read or clicked. Scrolling does not change this. Use a page of the site that lists less (a search or filter), or call request_takeover."
      : "The browser cut this snapshot (limit of 200 nodes or a deep tree); scroll or use a narrower page.");
  }
  if (withoutRef > 0) {
    notes.push(withoutRef + " interactive node(s) have no ref (hidden, inside a closed widget or ambiguous). " +
      "Use a CSS selector for them.");
  }
  return { text: lines.join("\n") + (notes.length > 0 ? "\n\nNotes: " + notes.join(" ") : ""), elements: used, withoutRef };
}
