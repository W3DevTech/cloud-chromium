/**
 * The script behind element refs. The MCP tools run it through page.evaluate on the operator endpoint, and the
 * control plane runs it in an isolated world for page.element_* (`direct: true`, which returns data instead of
 * writing it into the page). It is serialized with
 * Function.prototype.toString(), so `pageAgent` must stay self-contained: no
 * imports, no references to module scope.
 *
 * Why a script at all: the control plane's page commands accept CSS, text and
 * role selectors, but not snapshot references, and `page.evaluate` does not
 * return a value. The agent therefore keeps a registry of elements inside the
 * page (reference id -> element, by identity), marks the one element an action
 * targets with a short-lived attribute so the SDK's real mouse and keyboard
 * commands can reach it, and hands data back by writing it into transient
 * accessibility nodes that the next `page.snapshot` returns (see bridge.ts).
 */

export const BRIDGE_PREFIX = "ccb:";

/**
 * Everything the script keeps in a page (element registry, logs, bridge box, mark
 * attribute) is namespaced by `ns`, which is unique per task. Two MCP sessions that
 * use one page therefore never see, clear or overwrite each other's data.
 */
export function markAttribute(ns: string): string {
  return "data-cc-" + ns;
}

export type AgentFailureReason =
  | "not_found" | "gone" | "changed" | "ambiguous" | "not_visible" | "disabled"
  | "obscured" | "focus_moved" | "not_editable" | "not_select" | "option_not_found" | "timeout"
  | "invalid_selector" | "unknown";

export interface AgentTarget {
  ref?: string;
  selector?: string;
}

export type AgentCommandBody =
  | { op: "install" }
  | { op: "enumerate"; token: string; max: number }
  | { op: "mark"; mark: string; purpose: "click" | "type" | "select" | "read"; target: AgentTarget }
  | { op: "select"; mark: string; target: AgentTarget; value?: string; label?: string; index?: number }
  | { op: "commit"; mark: string }
  | { op: "wait"; text?: string; textGone?: string; networkIdle?: boolean; ready?: boolean; notBlank?: boolean; idleMs: number; timeoutMs: number }
  | { op: "errors"; token: string; clear: boolean }
  | { op: "verify"; token: string; mark: string; text: string }
  | { op: "failure"; token: string }
  | { op: "keyArm"; key: string }
  | { op: "keyApply"; key: string }
  | { op: "point"; purpose: "click" | "type" | "select"; target: AgentTarget }
  | { op: "focus"; target: AgentTarget }
  | { op: "cleanup" };

export type AgentCommand = AgentCommandBody & {
  ns: string;
  /**
   * Set by the control plane, which runs the script in an isolated world: results are returned (`{ value }` or
   * `{ failure }`), the target field is held by reference instead of a mark attribute, and element ids carry the
   * registry's nonce, so an id from an earlier registry never names another element.
   */
  direct?: boolean;
};

export interface EnumeratedElement {
  id: string;
  role: string;
  name: string;
  tag: string;
  type?: string;
  value?: string;
  checked?: boolean | "mixed";
  disabled?: boolean;
  required?: boolean;
  readonly?: boolean;
  placeholder?: string;
  href?: string;
  expanded?: boolean;
  options?: Array<{ value: string; label: string; selected: boolean }>;
}

export interface AgentLogEntry {
  kind: "console.error" | "console.warn" | "exception" | "rejection" | "network" | "resource";
  message: string;
  url?: string;
  status?: number;
  at: number;
}

// eslint-disable-next-line @typescript-eslint/no-explicit-any
export async function pageAgent(cmd: any): Promise<any> {
  const win = window as any;
  const NS = String(cmd.ns);
  const KEY = Symbol.for("cloudchromium.mcp.v2:" + NS);
  const HUB_KEY = Symbol.for("cloudchromium.mcp.hub.v2");
  const MARK = "data-cc-" + NS;
  const BRIDGE_ID = "cc-bridge-" + NS;
  const LOG_LIMIT = 100;
  const sleep = (ms: number) => new Promise<void>((resolve) => setTimeout(resolve, ms));
  const norm = (value: unknown) => String(value ?? "").replace(/\s+/g, " ").trim();
  const clip = (value: string, max: number) => (value.length > max ? value.slice(0, max) + "..." : value);

  // Per task: the element registry, the log, the key probe. Nothing here touches another task's data.
  const state = (() => {
    if (win[KEY]) return win[KEY];
    const created: any = {
      next: 1,
      nonce: Math.random().toString(36).slice(2),
      ids: new WeakMap<object, string>(),
      els: new Map<string, WeakRef<Element>>(),
      info: new Map<string, { role: string; name: string }>(),
      logs: [] as any[],
      lastFailure: null as any,
      key: null as any,
      logging: false
    };
    win[KEY] = created;
    return created;
  })();

  // Shared by every task on the page, because the wrapped globals are the page's own: the wrappers
  // are installed once, on demand (see installErrorHooks and installNetworkHooks), and fan out to
  // the tasks that asked for the log.
  const hub: any = win[HUB_KEY] ?? (win[HUB_KEY] = { subs: new Map<string, any>(), inflight: 0, errorHooks: false, networkHooks: false });

  function record(entry: any) {
    for (const sub of hub.subs.values()) {
      sub.logs.push({ ...entry, message: clip(String(entry.message ?? ""), 500), at: Date.now() });
      if (sub.logs.length > LOG_LIMIT) sub.logs.shift();
    }
  }

  /** Console, uncaught errors and rejections. Installed when page_errors is first asked for, never before. */
  function installErrorHooks() {
    if (hub.errorHooks) return;
    hub.errorHooks = true;
    const format = (args: unknown[]) => args.map((arg) => {
      if (arg instanceof Error) return arg.stack ? arg.message : String(arg);
      if (typeof arg === "string") return arg;
      try { return JSON.stringify(arg); } catch { return String(arg); }
    }).join(" ");
    for (const level of ["error", "warn"] as const) {
      const original = console[level];
      console[level] = function (...args: unknown[]) {
        try { record({ kind: "console." + level, message: format(args) }); } catch { /* never break the page */ }
        return original.apply(this, args as any);
      };
    }
    window.addEventListener("error", (event: ErrorEvent) => {
      if (event.target && event.target !== window && (event.target as any).tagName) {
        const target = event.target as any;
        record({ kind: "resource", message: "Failed to load <" + target.tagName.toLowerCase() + ">", url: target.src || target.href });
        return;
      }
      record({ kind: "exception", message: event.message || "Script error", url: event.filename });
    }, true);
    window.addEventListener("unhandledrejection", (event: PromiseRejectionEvent) => {
      const reason: any = event.reason;
      record({ kind: "rejection", message: reason instanceof Error ? reason.message : String(reason) });
    });
  }

  /** fetch and XMLHttpRequest, for failed requests and for "network idle". Installed on first need. */
  function installNetworkHooks() {
    if (hub.networkHooks) return;
    hub.networkHooks = true;
    const originalFetch = window.fetch;
    if (typeof originalFetch === "function") {
      window.fetch = function (this: unknown, input: any, init?: any) {
        const url = typeof input === "string" ? input : input?.url ?? String(input);
        hub.inflight += 1;
        return originalFetch.call(this, input, init).then((response: Response) => {
          hub.inflight -= 1;
          if (response.status >= 400) record({ kind: "network", message: "HTTP " + response.status + " " + response.statusText, url, status: response.status });
          return response;
        }, (error: unknown) => {
          hub.inflight -= 1;
          record({ kind: "network", message: "Request failed: " + (error instanceof Error ? error.message : String(error)), url });
          throw error;
        });
      } as typeof window.fetch;
    }
    const proto = XMLHttpRequest.prototype;
    const originalOpen = proto.open;
    const originalSend = proto.send;
    proto.open = function (this: any, method: string, url: string | URL, ...rest: any[]) {
      this.__ccUrl = String(url);
      return (originalOpen as any).call(this, method, url, ...rest);
    } as any;
    proto.send = function (this: any, ...args: any[]) {
      hub.inflight += 1;
      this.addEventListener("loadend", () => {
        hub.inflight -= 1;
        if (this.status >= 400 || this.status === 0) {
          record({ kind: "network", message: this.status === 0 ? "Request failed" : "HTTP " + this.status, url: this.__ccUrl, status: this.status });
        }
      }, { once: true });
      return (originalSend as any).apply(this, args);
    } as any;
  }

  // ----- roles and names (an approximation of the browser's accessibility tree) -----

  const CANDIDATES = [
    "a[href]", "button", "input:not([type=hidden])", "select", "textarea", "summary", "[contenteditable=''],[contenteditable=true]",
    "[role=button]", "[role=link]", "[role=textbox]", "[role=searchbox]", "[role=checkbox]", "[role=radio]", "[role=switch]",
    "[role=combobox]", "[role=listbox]", "[role=option]", "[role=menuitem]", "[role=tab]", "[role=slider]", "[role=spinbutton]"
  ].join(",");
  const EXPLICIT_ROLES = new Set(["button", "link", "textbox", "searchbox", "checkbox", "radio", "switch", "combobox", "listbox", "option", "menuitem", "tab", "slider", "spinbutton"]);

  function roleOf(el: any): string {
    const explicit = norm(el.getAttribute("role")).split(" ")[0].toLowerCase();
    if (EXPLICIT_ROLES.has(explicit)) return explicit;
    const tag = el.tagName.toLowerCase();
    if (tag === "a") return "link";
    if (tag === "button" || tag === "summary") return "button";
    if (tag === "select") return el.multiple || el.size > 1 ? "listbox" : "combobox";
    if (tag === "textarea") return "textbox";
    if (tag === "input") {
      const type = (el.getAttribute("type") || "text").toLowerCase();
      if (type === "checkbox") return "checkbox";
      if (type === "radio") return "radio";
      if (["button", "submit", "reset", "image"].includes(type)) return "button";
      if (type === "search") return "searchbox";
      if (type === "number") return "spinbutton";
      if (type === "range") return "slider";
      if (["text", "email", "url", "tel", "password", ""].includes(type)) return "textbox";
      return "";
    }
    if (el.isContentEditable) return "textbox";
    return "";
  }

  function textContentOf(el: any): string {
    return norm(el.textContent);
  }

  function nameOf(el: any): string {
    const labelledBy = el.getAttribute("aria-labelledby");
    if (labelledBy) {
      const text = labelledBy.split(/\s+/).map((id: string) => document.getElementById(id)).filter(Boolean)
        .map((node: any) => textContentOf(node)).filter(Boolean).join(" ");
      if (text) return text;
    }
    const aria = norm(el.getAttribute("aria-label"));
    if (aria) return aria;
    if (el.labels && el.labels.length > 0) {
      const text = Array.from(el.labels as ArrayLike<any>).map((label: any) => {
        // A wrapping label must not contribute the control's own text.
        const copy = label.cloneNode(true) as Element;
        copy.querySelectorAll("input,select,textarea,button").forEach((node) => node.remove());
        return textContentOf(copy);
      }).filter(Boolean).join(" ");
      if (text) return text;
    }
    const tag = el.tagName.toLowerCase();
    const type = (el.getAttribute("type") || "").toLowerCase();
    if (tag === "input" && ["button", "submit", "reset"].includes(type)) {
      return norm(el.value) || (type === "submit" ? "Submit" : type === "reset" ? "Reset" : "");
    }
    if (tag === "input" && type === "image") return norm(el.alt) || norm(el.getAttribute("title"));
    const role = roleOf(el);
    if (["button", "link", "menuitem", "tab", "option", "checkbox", "radio", "switch"].includes(role) && tag !== "input" && tag !== "select" && tag !== "textarea") {
      const content = textContentOf(el);
      if (content) return content;
    }
    const title = norm(el.getAttribute("title"));
    if (title) return title;
    const placeholder = norm(el.getAttribute("placeholder"));
    if (placeholder) return placeholder;
    return "";
  }

  function isRendered(el: any): boolean {
    if (typeof el.checkVisibility === "function" && !el.checkVisibility({ checkVisibilityCSS: true })) return false;
    return !el.closest("[aria-hidden=true],[hidden],[inert]");
  }

  function collect(root: any, out: any[], max: number) {
    // A walker, not `children`: a form's named controls (name="children") replace the form's own properties.
    const walker = document.createTreeWalker(root, NodeFilter.SHOW_ELEMENT);
    for (let child: any = walker.nextNode(); child && out.length < max; child = walker.nextNode()) {
      if (child instanceof HTMLFormElement) continue;
      if (child.matches(CANDIDATES)) {
        const role = roleOf(child);
        if (role && isRendered(child)) out.push(child);
      }
      if (child.shadowRoot) collect(child.shadowRoot, out, max);
    }
  }

  function idFor(el: any): string {
    let id = state.ids.get(el);
    if (!id) {
      id = (cmd.direct ? state.nonce + "." : "") + "e" + state.next++;
      state.ids.set(el, id);
      state.els.set(id, new WeakRef(el));
    }
    return id;
  }

  function describe(el: any): any {
    const role = roleOf(el);
    const tag = el.tagName.toLowerCase();
    const type = (el.getAttribute("type") || "").toLowerCase();
    const info: any = { id: idFor(el), role, name: nameOf(el).slice(0, 256), tag: tag.slice(0, 64) };
    if (tag === "input" || tag === "button") info.type = clip(type || (tag === "input" ? "text" : "submit"), 32);
    if (tag === "input" || tag === "textarea") {
      if (role === "checkbox" || role === "radio") info.checked = !!el.checked;
      else if (type === "password") info.value = el.value ? "(hidden)" : "";
      else info.value = clip(String(el.value ?? ""), 200);
      if (el.getAttribute("placeholder")) info.placeholder = clip(el.getAttribute("placeholder"), 100);
      if (el.readOnly) info.readonly = true;
    } else if (tag === "select") {
      info.options = Array.from(el.options as ArrayLike<any>).slice(0, 40).map((option: any) => ({
        value: clip(String(option.value), 80), label: clip(norm(option.label || option.textContent), 80), selected: !!option.selected
      }));
    } else if (el.isContentEditable) {
      info.value = clip(norm(el.textContent), 200);
    } else if (role === "checkbox" || role === "radio" || role === "switch") {
      info.checked = el.getAttribute("aria-checked") === "true" ? true : el.getAttribute("aria-checked") === "mixed" ? "mixed" : false;
    }
    if (el.disabled || el.getAttribute("aria-disabled") === "true") info.disabled = true;
    if (el.required || el.getAttribute("aria-required") === "true") info.required = true;
    if (tag === "a" && el.getAttribute("href")) info.href = clip(el.href, 200);
    if (el.getAttribute("aria-expanded")) info.expanded = el.getAttribute("aria-expanded") === "true";
    return info;
  }

  // ----- transient nodes that carry data back through page.snapshot -----

  async function bridgeWrite(token: string, payload: unknown) {
    document.getElementById(BRIDGE_ID)?.remove();
    const bytes = new TextEncoder().encode(JSON.stringify(payload));
    const stream = new Blob([bytes]).stream().pipeThrough(new CompressionStream("deflate-raw"));
    const packed = new Uint8Array(await new Response(stream).arrayBuffer());
    let binary = "";
    for (let offset = 0; offset < packed.length; offset += 8192) {
      binary += String.fromCharCode(...packed.subarray(offset, offset + 8192));
    }
    const encoded = btoa(binary);
    const size = 224;
    const count = Math.max(1, Math.ceil(encoded.length / size));
    const box = document.createElement("div");
    box.id = BRIDGE_ID;
    box.setAttribute("role", "group");
    box.style.cssText = "position:fixed;left:-9999px;top:0;width:1px;height:1px;overflow:hidden;pointer-events:none";
    for (let index = 0; index < count; index += 1) {
      const part = document.createElement("span");
      part.setAttribute("role", "note");
      part.setAttribute("aria-label", "ccb:" + token + ":" + index + ":" + count + ":" + encoded.slice(index * size, (index + 1) * size));
      box.append(part);
    }
    (document.body ?? document.documentElement).prepend(box);
    setTimeout(() => box.remove(), 20000);
  }

  function clearMarks() {
    document.querySelectorAll("[" + MARK + "]").forEach((node) => node.removeAttribute(MARK));
  }

  // ----- target resolution -----

  function fail(reason: string, detail?: Record<string, unknown>): never {
    state.lastFailure = { reason, ...(detail ?? {}) };
    throw new Error(reason);
  }

  function resolve(target: any): any {
    if (target.ref) {
      const el: any = state.els.get(target.ref)?.deref();
      const previous = state.info.get(target.ref);
      if (!el || !previous) fail("not_found", { ref: target.ref });
      if (!el.isConnected) fail("gone", { ref: target.ref, was: previous });
      const now = { role: roleOf(el), name: nameOf(el).slice(0, 256) };
      if (now.role !== previous.role || now.name !== previous.name) fail("changed", { ref: target.ref, was: previous, now });
      return el;
    }
    let matches: any[];
    try {
      matches = Array.from(document.querySelectorAll(String(target.selector)));
    } catch {
      return fail("invalid_selector", { selector: target.selector });
    }
    if (matches.length === 0) fail("not_found", { selector: target.selector });
    if (matches.length > 1) fail("ambiguous", { selector: target.selector, count: matches.length });
    return matches[0];
  }

  const TEXT_INPUT_TYPES = ["text", "search", "url", "tel", "email", "password", "number", ""];

  /** Checks the element, brings it into view and returns where to point at it. */
  function prepare(el: any, purpose: string): { x: number; y: number } {
    if (purpose === "read") return { x: 0, y: 0 };
    if (!isRendered(el)) fail("not_visible");
    if (el.disabled || el.getAttribute("aria-disabled") === "true") fail("disabled");
    if (purpose === "type") {
      const tag = el.tagName.toLowerCase();
      const type = (el.getAttribute("type") || "").toLowerCase();
      const editable = (tag === "input" && TEXT_INPUT_TYPES.includes(type)) || tag === "textarea" || el.isContentEditable;
      if (!editable || el.readOnly) fail("not_editable", { tag, type });
    }
    // Instant: on a page with smooth scrolling the element would still be moving when it is measured and clicked.
    el.scrollIntoView({ block: "center", inline: "center", behavior: "instant" });
    const rect = el.getBoundingClientRect();
    if (rect.width <= 0 || rect.height <= 0) fail("not_visible");
    const middle = (box: any) => ({ x: box.left + box.width / 2, y: box.top + box.height / 2 });
    const center = middle(rect);
    if (purpose !== "click") return center;
    const contains = (outer: any, inner: any) => Node.prototype.contains.call(outer, inner);
    const hitAt = (point: { x: number; y: number }): any =>
      (cmd.direct ? el.getRootNode() : document).elementFromPoint(point.x, point.y);
    const reaches = (hit: any) => hit && (contains(el, hit) ||
      (el.labels && Array.from(el.labels as ArrayLike<any>).some((label: any) => contains(label, hit))));
    const hit = hitAt(center);
    if (reaches(hit)) return center;
    if (cmd.direct) {
      // The middle of a link that wraps over two lines can lie outside the link: point at one of its lines.
      for (const box of Array.from(el.getClientRects() as ArrayLike<any>).slice(0, 20)) {
        if (box.width > 0 && box.height > 0 && reaches(hitAt(middle(box)))) return middle(box);
      }
    }
    if (hit && contains(hit, el)) return center;
    return fail("obscured", { by: hit ? clip(hit.tagName.toLowerCase() + (hit.id ? "#" + hit.id : ""), 100) : "nothing" });
  }

  function mark(el: any, token: string) {
    clearMarks();
    el.setAttribute(MARK, token);
    setTimeout(() => { if (el.getAttribute(MARK) === token) el.removeAttribute(MARK); }, 10000);
  }

  function focusables(): any[] {
    const selector = "a[href],button,input:not([type=hidden]),select,textarea,summary,[tabindex],[contenteditable=true]";
    return Array.from(document.querySelectorAll(selector) as ArrayLike<any>).filter((node) =>
      !node.disabled && node.tabIndex >= 0 && isRendered(node));
  }

  /** Hand data back: returned to the control plane, or written into the page for the next snapshot to carry. */
  async function reply(payload: unknown): Promise<unknown> {
    if (cmd.direct) return payload;
    await bridgeWrite(cmd.token, payload);
    return undefined;
  }

  // ----- operations -----

  async function run(): Promise<any> {
  switch (cmd.op) {
    case "install":
      return;

    case "enumerate": {
      const found: any[] = [];
      collect(document.documentElement, found, cmd.max);
      const elements = found.map((el) => {
        const info = describe(el);
        state.info.set(info.id, { role: info.role, name: info.name });
        return info;
      });
      return reply({ elements, truncated: found.length >= cmd.max, nonce: state.nonce });
    }

    case "point": {
      const el = resolve(cmd.target);
      return { ...prepare(el, cmd.purpose), viewportWidth: window.innerWidth, viewportHeight: window.innerHeight };
    }

    case "focus": {
      const el = resolve(cmd.target);
      prepare(el, "type");
      el.focus();
      if (typeof el.select === "function") el.select();
      else window.getSelection()?.selectAllChildren(el);
      // The page's own focus handler can move focus on: the text would then go into another field.
      const focused = el.getRootNode().activeElement;
      if (!focused || !Node.prototype.contains.call(focused, el)) fail("focus_moved");
      state.held = el;
      return;
    }

    case "mark": {
      const el = resolve(cmd.target);
      prepare(el, cmd.purpose);
      mark(el, cmd.mark);
      return;
    }

    case "select": {
      const el = resolve(cmd.target);
      prepare(el, "select");
      if (el.tagName.toLowerCase() !== "select") fail("not_select", { tag: el.tagName.toLowerCase() });
      const options = Array.from(el.options as ArrayLike<any>);
      let match: any;
      if (cmd.value !== undefined) match = options.find((option) => option.value === cmd.value);
      if (!match && cmd.label !== undefined) {
        const wanted = norm(cmd.label).toLowerCase();
        match = options.find((option) => norm(option.label || option.textContent) === norm(cmd.label))
          ?? options.find((option) => norm(option.label || option.textContent).toLowerCase() === wanted);
      }
      if (!match && cmd.index !== undefined) match = options[cmd.index];
      if (!match) fail("option_not_found", { options: options.slice(0, 30).map((option) => clip(norm(option.label || option.textContent), 80)) });
      if (match.disabled) fail("disabled", { option: clip(norm(match.label || match.textContent), 80) });
      el.focus();
      if (el.multiple) {
        for (const option of options) option.selected = option === match;
      } else {
        el.selectedIndex = match.index;
      }
      el.dispatchEvent(new Event("input", { bubbles: true }));
      el.dispatchEvent(new Event("change", { bubbles: true }));
      return;
    }

    case "commit": {
      const el: any = cmd.direct ? state.held : document.querySelector("[" + MARK + "=\"" + cmd.mark + "\"]") ?? document.activeElement;
      state.held = null;
      // Leaving the field is what makes the browser fire its change event.
      if (el && typeof el.blur === "function") el.blur();
      if (!cmd.direct) clearMarks();
      return;
    }

    case "wait": {
      if (cmd.networkIdle) installNetworkHooks();
      const deadline = Date.now() + cmd.timeoutMs;
      const bodyText = () => norm(document.body?.innerText ?? document.documentElement.textContent);
      const wantedText = cmd.text === undefined ? undefined : norm(cmd.text);
      const goneText = cmd.textGone === undefined ? undefined : norm(cmd.textGone);
      let quietSince = Date.now();
      let lastResources = performance.getEntriesByType("resource").length;
      for (;;) {
        let satisfied = true;
        if (wantedText !== undefined && !bodyText().includes(wantedText)) satisfied = false;
        if (goneText !== undefined && bodyText().includes(goneText)) satisfied = false;
        if (cmd.ready && document.readyState !== "complete") satisfied = false;
        // A page that was just created still shows the initial about:blank until its first navigation commits.
        if (cmd.notBlank && location.href === "about:blank") satisfied = false;
        if (cmd.networkIdle) {
          const resources = performance.getEntriesByType("resource").length;
          if (resources !== lastResources || hub.inflight > 0 || document.readyState !== "complete") {
            lastResources = resources;
            quietSince = Date.now();
            satisfied = false;
          } else if (Date.now() - quietSince < cmd.idleMs) {
            satisfied = false;
          }
        }
        if (satisfied) return;
        if (Date.now() >= deadline) fail("timeout");
        await sleep(50);
      }
    }

    case "errors": {
      // Collection starts with the first call on a document: nothing was wrapped before.
      const startedNow = !state.logging;
      state.logging = true;
      hub.subs.set(NS, state);
      installErrorHooks();
      installNetworkHooks();
      const logs = state.logs.slice();
      // Failed and error-status loads the browser recorded before the first call.
      const seen = new Set(logs.filter((entry: any) => entry.kind === "network").map((entry: any) => entry.url));
      for (const entry of performance.getEntriesByType("resource") as any[]) {
        const status = entry.responseStatus;
        if (typeof status === "number" && status >= 400 && !seen.has(entry.name)) {
          logs.push({ kind: "network", message: "HTTP " + status, url: entry.name, status, at: Math.round(performance.timeOrigin + entry.startTime) });
        }
      }
      if (cmd.clear) state.logs.length = 0;
      return reply({ logs, startedNow });
    }

    case "verify": {
      // Let input handlers, debounces and re-renders run before looking at what the field holds.
      await sleep(80);
      const el: any = cmd.direct ? (state.held?.isConnected ? state.held : null) : document.querySelector("[" + MARK + "=\"" + cmd.mark + "\"]");
      if (!el) return reply({ found: false, ok: false });
      const tag = el.tagName.toLowerCase();
      const type = (el.getAttribute("type") || "").toLowerCase();
      const isField = tag === "input" || tag === "textarea";
      const actual = String(isField ? el.value ?? "" : el.textContent ?? "");
      const unify = (value: string) => value.replace(/\r\n/g, "\n");
      let ok = unify(actual) === unify(String(cmd.text));
      if (!ok && type === "email") ok = actual === String(cmd.text).trim();
      if (!ok && !isField) ok = norm(actual) === norm(cmd.text);
      return reply({ found: true, ok, length: actual.length, ...(type === "password" ? {} : { actual: clip(actual, 200) }) });
    }

    case "failure":
      return reply({ failure: state.lastFailure });

    case "keyArm": {
      state.key = { key: cmd.key, seen: false, prevented: false, effects: 0 };
      if (!state.keyListener) {
        state.keyListener = true;
        window.addEventListener("keydown", (event: KeyboardEvent) => {
          if (state.key && event.key === state.key.key) {
            state.key.seen = true;
            if (event.defaultPrevented) state.key.prevented = true;
          }
        }, false);
        // Anything the browser itself did with the key (moved focus, typed, clicked, submitted) counts as handled.
        for (const type of ["submit", "click", "input", "beforeinput", "focusin"]) {
          window.addEventListener(type, () => { if (state.key) state.key.effects += 1; }, true);
        }
      }
      return;
    }

    case "keyApply": {
      const armed = state.key;
      state.key = null;
      // Chromium ignores a bare DevTools key event for default actions. Perform the
      // common ones here unless the page handled the key itself.
      if (!armed || armed.key !== cmd.key.replace(/^Shift\+/, "") || !armed.seen || armed.prevented || armed.effects > 0) return;
      let active: any = document.activeElement;
      while (active?.shadowRoot?.activeElement) active = active.shadowRoot.activeElement;
      const tag = active?.tagName?.toLowerCase();
      const type = (active?.getAttribute?.("type") || "").toLowerCase();
      const editable = active && ((tag === "input" && TEXT_INPUT_TYPES.includes(type)) || tag === "textarea" || active.isContentEditable);
      const key = cmd.key;
      if (key === "Enter") {
        if (!active || active === document.body) return;
        if (tag === "a" || tag === "button" || tag === "summary" || (tag === "input" && ["button", "submit", "reset", "image"].includes(type))) active.click();
        else if (tag === "input" && editable && active.form) active.form.requestSubmit();
        else if (tag === "textarea") document.execCommand("insertText", false, "\n");
      } else if (key === "Tab" || key === "Shift+Tab") {
        const list = focusables();
        if (list.length === 0) return;
        const index = list.indexOf(active);
        const step = key === "Tab" ? 1 : -1;
        const next = index === -1 ? (step === 1 ? list[0] : list[list.length - 1]) : list[(index + step + list.length) % list.length];
        next.focus();
      } else if (key === " " || key === "Space") {
        if (tag === "button" || tag === "summary" || (tag === "input" && ["checkbox", "radio", "button", "submit", "reset"].includes(type))) active.click();
      } else if (editable && key.length === 1) {
        document.execCommand("insertText", false, key);
      } else if (editable && key === "Backspace") {
        document.execCommand("delete");
      } else if (editable && key === "Delete") {
        document.execCommand("forwardDelete");
      } else if (tag === "select" && (key === "ArrowDown" || key === "ArrowUp")) {
        const next = active.selectedIndex + (key === "ArrowDown" ? 1 : -1);
        if (next >= 0 && next < active.options.length) {
          active.selectedIndex = next;
          active.dispatchEvent(new Event("input", { bubbles: true }));
          active.dispatchEvent(new Event("change", { bubbles: true }));
        }
      }
      return;
    }

    case "cleanup":
      document.getElementById(BRIDGE_ID)?.remove();
      clearMarks();
      return;

    default:
      return fail("unknown", { op: String(cmd.op) });
  }
  }

  if (!cmd.direct) return run();
  state.lastFailure = null;
  try {
    return { value: await run() };
  } catch (error) {
    if (state.lastFailure) return { failure: state.lastFailure };
    throw error;
  }
}

/** The JavaScript expression that runs one agent command in the page. */
export function agentExpression(command: AgentCommand): string {
  return "(" + pageAgent.toString() + ")(" + JSON.stringify(command) + ")";
}
