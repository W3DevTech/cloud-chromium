import {
  ContractErrorException,
  ELEMENT_LIMITS,
  type CommandEnvelope,
  type ElementFailure,
  type ElementFillResult
} from "@cloud-chrome/contracts";
import { pageAgent, type AgentCommandBody, type AgentTarget, type EnumeratedElement } from "../../../packages/contracts/src/page-agent";
import { ElementFailureError, type ActionObserver, type NativeCommandResult } from "./local-command-transport";

interface ElementConnection {
  send(
    method: string, params: Record<string, unknown>, sessionId?: string, timeoutMs?: number
  ): Promise<{ result?: Record<string, unknown> }>;
}

interface ElementPage {
  pageId: string;
  sessionId: string;
  loaderId?: string;
  mainFrameId?: string;
}

interface Effects {
  observer?: ActionObserver;
  click(x: number, y: number): Promise<void>;
}

/** Page worlds remembered per page document; older ones are forgotten and their refs end. */
const MAX_WORLDS = 32;
const MAX_PAGES = 256;
const REF = /^[a-z0-9]{1,16}\.e[0-9]{1,9}$/;
const KEYS: ReadonlySet<string> = new Set([
  "Enter", "Tab", "Shift+Tab", "Escape", "Backspace", "Delete", "ArrowUp", "ArrowDown", "ArrowLeft",
  "ArrowRight", "Home", "End", "PageUp", "PageDown", "Space", " "
]);

/**
 * The typed element commands. The only script that runs is `pageAgent`, passed to Chromium as a function with
 * the validated command as a data argument, in an isolated world: the page's main world cannot replace what it
 * calls, read its registry or plant refs in it. A registry belongs to one Task, lease epoch and document.
 */
export class ChromiumElementCommands {
  private readonly pages = new Map<string, { loaderId: string; worlds: Map<string, number> }>();

  async enumerate(
    connection: ElementConnection, page: ElementPage, command: CommandEnvelope, fence: () => void
  ): Promise<{ elements: EnumeratedElement[]; elementsTruncated: boolean; nonce: string }> {
    const max = params(command).max ?? ELEMENT_LIMITS.snapshotElements;
    if (typeof max !== "number" || !Number.isSafeInteger(max) || max < 1 || max > ELEMENT_LIMITS.snapshotElements) {
      throw invalid("Element snapshot max is out of range");
    }
    const found = await this.run(connection, page, command, fence, { op: "enumerate", token: "", max }) as
      { elements: EnumeratedElement[]; truncated: boolean; nonce: string };
    return { elements: found.elements, elementsTruncated: found.truncated, nonce: found.nonce };
  }

  async act(
    connection: ElementConnection, page: ElementPage, command: CommandEnvelope, fence: () => void, effects: Effects
  ): Promise<NativeCommandResult> {
    const input = params(command);
    const run = (body: AgentCommandBody) => this.run(connection, page, command, fence, body);
    if (command.method === "page.element_press") {
      await this.press(connection, page, run, fence, input.key);
      return {};
    }
    const target = parseTarget(input.target);
    // Where the action lands, for the person watching. Gliding there takes time and may end in a takeover.
    const show = async (purpose: "click" | "type" | "select") => {
      const point = await run({ op: "point", purpose, target }) as
        { x: number; y: number; viewportWidth: number; viewportHeight: number };
      await effects.observer?.targetResolved(point);
    };
    if (command.method === "page.element_click") {
      await show("click");
      // Looked up again after the glide: it may have moved, been covered or been replaced meanwhile.
      const point = await run({ op: "point", purpose: "click", target }) as { x: number; y: number };
      fence();
      await effects.click(point.x, point.y);
      return {};
    }
    if (command.method === "page.element_select") {
      const { value, label, index } = input;
      for (const option of [value, label]) {
        if (option !== undefined && (typeof option !== "string" || option.length > ELEMENT_LIMITS.option)) {
          throw invalid("Option value and label must be bounded text");
        }
      }
      if (index !== undefined && (typeof index !== "number" || !Number.isSafeInteger(index) || index < 0)) {
        throw invalid("Option index must be a non-negative integer");
      }
      if (value === undefined && label === undefined && index === undefined) {
        throw invalid("Select needs a value, label or index");
      }
      await show("select");
      await run({
        op: "select", mark: "", target,
        ...(value === undefined ? {} : { value: value as string }),
        ...(label === undefined ? {} : { label: label as string }),
        ...(index === undefined ? {} : { index: index as number })
      });
      return {};
    }
    const value = input.value;
    if (typeof value !== "string" || value.length > ELEMENT_LIMITS.value) {
      throw invalid("Fill requires bounded text");
    }
    if (input.leaveField !== undefined && typeof input.leaveField !== "boolean") {
      throw invalid("leaveField must be boolean");
    }
    await show("type");
    await run({ op: "focus", target });
    fence();
    await connection.send("Input.insertText", { text: value }, page.sessionId, command.deadlineMs - Date.now());
    const read = await run({ op: "verify", token: "", mark: "", text: value }) as
      { found: boolean; ok: boolean; length?: number; actual?: string };
    // A field that did not take the text is left focused, so the agent and the person see it as it is.
    if (read.ok && input.leaveField !== false) await run({ op: "commit", mark: "" });
    const result: ElementFillResult = {
      verified: read.ok, found: read.found,
      ...(read.length === undefined ? {} : { length: read.length }),
      ...(read.ok || read.actual === undefined ? {} : { actual: read.actual })
    };
    return { result };
  }

  private async press(
    connection: ElementConnection, page: ElementPage, run: (body: AgentCommandBody) => Promise<unknown>,
    fence: () => void, key: unknown
  ): Promise<void> {
    if (typeof key !== "string" || (!KEYS.has(key) && (key.length > 2 || Array.from(key).length !== 1))) {
      throw invalid("Unsupported key");
    }
    const sent = key === "Shift+Tab" ? "Tab" : key === "Space" ? " " : key;
    await run({ op: "keyArm", key: sent });
    fence();
    await connection.send("Input.dispatchKeyEvent", { type: "keyDown", key: sent }, page.sessionId);
    await connection.send("Input.dispatchKeyEvent", { type: "keyUp", key: sent }, page.sessionId);
    try {
      await run({ op: "keyApply", key: key === "Space" ? " " : key });
    } catch (error) {
      // The key itself moved the page to another document: it was handled, and there is nothing left to apply.
      if (!(error instanceof ContractErrorException && error.code === "REF_STALE")) throw error;
    }
  }

  /** Runs one step of the page script in the registry's isolated world. */
  private async run(
    connection: ElementConnection, page: ElementPage, command: CommandEnvelope, fence: () => void,
    body: AgentCommandBody
  ): Promise<unknown> {
    fence();
    const ns = JSON.stringify([command.taskId ?? "", command.expectedEpoch]);
    const contextId = await this.world(connection, page, ns, command.deadlineMs);
    fence();
    let response: { result?: Record<string, unknown> };
    try {
      response = await connection.send("Runtime.callFunctionOn", {
        functionDeclaration: pageAgent.toString(),
        executionContextId: contextId,
        arguments: [{ value: { ...body, ns, direct: true } }],
        awaitPromise: true,
        returnByValue: true,
        // Only a key's default action is a person's gesture; reading a page must not grant it one.
        userGesture: body.op === "keyApply"
      }, page.sessionId, command.deadlineMs - Date.now());
    } catch (error) {
      if (error instanceof Error && /context|navigated or closed/i.test(error.message)) {
        this.pages.delete(page.pageId);
        throw new ContractErrorException("REF_STALE", "The element's document changed");
      }
      throw error;
    }
    const answer = response.result?.result as { value?: { value?: unknown; failure?: ElementFailure } } | undefined;
    if (response.result?.exceptionDetails !== undefined || answer?.value === undefined) {
      throw invalid("Chromium could not run the element command on this page");
    }
    if (answer.value.failure !== undefined) throw new ElementFailureError(answer.value.failure);
    return answer.value.value;
  }

  private async world(
    connection: ElementConnection, page: ElementPage, ns: string, deadlineMs: number
  ): Promise<number> {
    const { loaderId, mainFrameId } = page;
    if (loaderId === undefined || mainFrameId === undefined) {
      throw new ContractErrorException("RUNTIME_REPLACED", "Page document identity is unavailable");
    }
    let entry = this.pages.get(page.pageId);
    if (entry?.loaderId !== loaderId) {
      entry = { loaderId, worlds: new Map() };
      this.pages.set(page.pageId, entry);
      while (this.pages.size > MAX_PAGES) this.pages.delete(this.pages.keys().next().value!);
    }
    const known = entry.worlds.get(ns);
    if (known !== undefined) return known;
    const created = await connection.send("Page.createIsolatedWorld", {
      frameId: mainFrameId, worldName: "cloud-chromium-elements:" + ns, grantUniveralAccess: false
    }, page.sessionId, deadlineMs - Date.now());
    const contextId = created.result?.executionContextId;
    if (typeof contextId !== "number") {
      throw new ContractErrorException("RUNTIME_REPLACED", "Chromium could not observe the page");
    }
    entry.worlds.set(ns, contextId);
    while (entry.worlds.size > MAX_WORLDS) entry.worlds.delete(entry.worlds.keys().next().value!);
    return contextId;
  }
}

function params(command: CommandEnvelope): Record<string, unknown> {
  const value = command.params;
  return typeof value === "object" && value !== null && !Array.isArray(value) ? value as Record<string, unknown> : {};
}

function parseTarget(value: unknown): AgentTarget {
  const target = typeof value === "object" && value !== null ? value as Record<string, unknown> : {};
  const { ref, selector } = target;
  if (typeof ref === "string" && selector === undefined && ref.length <= ELEMENT_LIMITS.ref && REF.test(ref)) {
    return { ref };
  }
  if (typeof selector === "string" && ref === undefined && selector.trim().length > 0 &&
    selector.length <= ELEMENT_LIMITS.selector) {
    return { selector };
  }
  throw invalid("Name the element by exactly one ref or CSS selector");
}

function invalid(message: string): ContractErrorException {
  return new ContractErrorException("INVALID_ARGUMENT", message);
}
