import {
  ContractErrorException,
  type FrameNodeRef,
  type FrameSnapshot
} from "@cloud-chrome/contracts";

interface FrameConnection {
  send(
    method: string, params: Record<string, unknown>, sessionId?: string, timeoutMs?: number
  ): Promise<{ result?: Record<string, unknown> }>;
}

interface FrameRoot {
  pageId: string;
  sessionId: string;
  documentGeneration: number;
}

interface FrameContext {
  frameId: string;
  ownerId: number;
  loaderId: string;
  url: string;
  path: FrameStep[];
  evaluate(expression: string, beforeSend: () => void, mutation?: boolean): Promise<unknown>;
}

interface RefBinding {
  pageId: string;
  documentGeneration: number;
  ownerId: number;
  frameId: string;
  loaderId: string;
  url: string;
  selector: string;
  path: FrameStep[];
  snapshotId: string;
  index: number;
}

interface FrameStep {
  selector: string;
  parentSessionId: string;
  parentFrameId: string;
  ownerId: number;
  frameId: string;
  frameSessionId: string;
  loaderId: string;
  url: string;
}

const MAX_NODES = 32;
const MAX_REFS = 256;

/** Resolves bounded iframe paths, including out-of-process nested frames. */
export class ChromiumFrameRefs {
  private readonly refs = new Map<string, RefBinding>();

  async snapshot(
    connection: FrameConnection, page: FrameRoot, params: unknown, deadline: number, fence: () => void
  ): Promise<FrameSnapshot> {
    const selector = record(params)?.selector;
    if (typeof selector !== "string" || !selector.trim() || selector.length > 512) {
      throw invalid("Expected a bounded CSS iframe path");
    }
    return this.withFrame(connection, page, selector, deadline, fence, async (frame) => {
      const snapshotId = crypto.randomUUID();
      const result = record(await frame.evaluate(
        "(" + observeFrame.toString() + ")(" + JSON.stringify({ snapshotId, limit: MAX_NODES }) + ")", fence
      ));
      fence();
      if (!Array.isArray(result?.nodes) || result.nodes.length > MAX_NODES) {
        throw invalid("Chromium could not observe the selected iframe");
      }
      const verified = result.nodes.map((candidate): {
        role: FrameNodeRef["role"]; label: string; index: number;
      } => {
        const node = record(candidate);
        if (node === undefined ||
          (node.role !== "button" && node.role !== "link" && node.role !== "textbox") ||
          typeof node.label !== "string" || typeof node.index !== "number" ||
          !Number.isSafeInteger(node.index) || node.index < 0 || node.index >= MAX_NODES) {
          throw invalid("Chromium returned an invalid iframe snapshot");
        }
        return { role: node.role, label: node.label, index: node.index };
      });
      const nodes: FrameNodeRef[] = [];
      for (const node of verified) {
        const ref = crypto.randomUUID();
        this.refs.set(ref, {
          pageId: page.pageId, documentGeneration: page.documentGeneration,
          ownerId: frame.ownerId, frameId: frame.frameId, loaderId: frame.loaderId,
          url: frame.url, selector, path: frame.path, snapshotId, index: node.index
        });
        nodes.push({ ref, role: node.role, label: node.label.slice(0, 120) });
      }
      while (this.refs.size > MAX_REFS) {
        this.refs.delete(this.refs.keys().next().value!);
      }
      return { nodes, truncated: result.truncated === true };
    });
  }

  async act(
    connection: FrameConnection, page: FrameRoot, params: unknown, deadline: number,
    fence: () => void, action: "click" | "fill"
  ): Promise<void> {
    const input = record(params);
    const ref = input?.ref;
    const binding = typeof ref === "string" ? this.refs.get(ref) : undefined;
    if (binding === undefined || binding.pageId !== page.pageId ||
      binding.documentGeneration !== page.documentGeneration) {
      throw stale();
    }
    const value = input?.value;
    if (action === "fill" && (typeof value !== "string" || value.length > 4_096)) {
      throw invalid("Frame fill requires bounded text");
    }
    await this.withFrame(connection, page, binding.selector, deadline, fence, async (frame) => {
      if (frame.ownerId !== binding.ownerId || frame.frameId !== binding.frameId ||
        frame.loaderId !== binding.loaderId || frame.url !== binding.url) {
        throw stale();
      }
      const result = await frame.evaluate("(" + applyFrameRef.toString() + ")(" + JSON.stringify({
        snapshotId: binding.snapshotId, index: binding.index, action, value
      }) + ")", fence, true);
      if (result === "stale") {
        throw stale();
      }
      if (result !== "applied") {
        throw invalid("The iframe element cannot perform this action");
      }
    }, true, binding.path);
  }

  private async withFrame<T>(
    connection: FrameConnection, page: FrameRoot, selector: string, deadline: number,
    fence: () => void, operation: (frame: FrameContext) => Promise<T>, resolvingRef = false,
    expectedPath?: FrameStep[]
  ): Promise<T> {
    const send = (method: string, params: Record<string, unknown>, sessionId?: string) =>
      connection.send(method, params, sessionId, deadline - Date.now());
    const missing = () => resolvingRef ? stale() : invalid("Expected a live iframe path with supported depth");
    const selectors = selector.split(" >>> ");
    if (selectors.length === 0 || selectors.length > 3 || selectors.some((value) => !value)) {
      throw invalid("Frame paths support at most three iframe selectors");
    }
    const attachedSessions: string[] = [];
    const resolveOwner = async (sessionId: string, frameSelector: string): Promise<FrameStep> => {
      fence();
      const tree = record((await send("Page.getFrameTree", {}, sessionId)).result?.frameTree);
      const parentFrame = record(tree?.frame);
      const parentFrameId = parentFrame?.id;
      if (typeof parentFrameId !== "string" || !isWebDocument(parentFrame?.url)) {
        throw missing();
      }
      const root = record((await send("DOM.getDocument", { depth: 0 }, sessionId)).result?.root);
      const matches = (await send("DOM.querySelectorAll", {
        nodeId: root?.nodeId, selector: frameSelector
      }, sessionId)).result?.nodeIds;
      if (!Array.isArray(matches) || matches.length !== 1) {
        throw missing();
      }
      const owner = record((await send("DOM.describeNode", { nodeId: matches[0] }, sessionId)).result?.node);
      if (owner?.nodeName !== "IFRAME" || typeof owner.frameId !== "string" ||
        typeof owner.backendNodeId !== "number") {
        throw missing();
      }
      const targets = (await send("Target.getTargets", {
        filter: [{ type: "iframe" }, { exclude: true }]
      })).result?.targetInfos;
      const child = Array.isArray(targets) ? targets.map(record).find((info) =>
        info?.type === "iframe" && info.targetId === owner.frameId
      ) : undefined;
      let frameSessionId = sessionId;
      let frame: Record<string, unknown> | undefined;
      if (child !== undefined) {
        if (child.parentFrameId !== undefined && child.parentFrameId !== parentFrameId) {
          throw missing();
        }
        fence();
        const reply = await send("Target.attachToTarget", { targetId: owner.frameId, flatten: true });
        if (typeof reply.result?.sessionId !== "string") {
          throw missing();
        }
        frameSessionId = reply.result.sessionId;
        attachedSessions.push(frameSessionId);
        await send("Page.enable", {}, frameSessionId);
        const childTree = record((await send("Page.getFrameTree", {}, frameSessionId)).result?.frameTree);
        frame = record(childTree?.frame);
      } else {
        const children = Array.isArray(tree?.childFrames)
          ? tree.childFrames.map(record).map((item) => record(item?.frame)) : [];
        frame = children.find((candidate) => candidate?.id === owner.frameId);
      }
      if (frame?.id !== owner.frameId ||
        (frame.parentId !== undefined && frame.parentId !== parentFrameId) ||
        typeof frame.loaderId !== "string" || !frame.loaderId || !isWebDocument(frame.url)) {
        throw missing();
      }
      return {
        selector: frameSelector, parentSessionId: sessionId, parentFrameId,
        ownerId: owner.backendNodeId, frameId: owner.frameId, frameSessionId,
        loaderId: frame.loaderId,
        url: frame.url + (typeof frame.urlFragment === "string" ? frame.urlFragment : "")
      };
    };
    try {
      const path: FrameStep[] = [];
      let parentSessionId = page.sessionId;
      for (let index = 0; index < selectors.length; index += 1) {
        const step = await resolveOwner(parentSessionId, selectors[index]);
        if (expectedPath !== undefined && !sameStep(expectedPath[index], step)) {
          throw stale();
        }
        path.push(step);
        if (index < selectors.length - 1) {
          if (step.frameSessionId === parentSessionId) {
            throw invalid("Nested frame paths require each intermediate iframe to have its own Chromium target");
          }
          parentSessionId = step.frameSessionId;
        }
      }
      const final = path[path.length - 1];
      const frameId = final.frameId;
      const ownerId = final.ownerId;
      const sessionId = final.frameSessionId;
      const isolated = await send("Page.createIsolatedWorld", {
        frameId, worldName: "cloud-chromium-frame-refs", grantUniveralAccess: false
      }, sessionId);
      const contextId = isolated.result?.executionContextId;
      if (typeof contextId !== "number") {
        throw missing();
      }
      return await operation({
        frameId, ownerId, loaderId: final.loaderId, url: final.url, path,
        evaluate: async (expression, beforeSend, mutation = false) => {
          for (let index = 0; index < path.length; index += 1) {
            const current = await resolveOwner(path[index].parentSessionId, path[index].selector);
            if (!sameStep(path[index], current)) {
              throw missing();
            }
          }
          beforeSend();
          try {
            const result = (await send("Runtime.evaluate", {
              expression, contextId, awaitPromise: true, returnByValue: true, userGesture: mutation
            }, sessionId)).result;
            return record(result?.result)?.value;
          } catch (error) {
            if (mutation) {
              throw new ContractErrorException("OUTCOME_UNKNOWN", "Chromium may have acted on the frame reference");
            }
            throw error;
          }
        }
      });
    } catch (error) {
      if (resolvingRef && !(error instanceof ContractErrorException)) {
        throw stale();
      }
      throw error;
    } finally {
      for (const attached of attachedSessions.reverse()) {
        await connection.send("Target.detachFromTarget", { sessionId: attached }, undefined, 500)
          .catch(() => undefined);
      }
    }
  }
}

function isWebDocument(value: unknown): value is string {
  if (typeof value !== "string") {
    return false;
  }
  try {
    const url = new URL(value);
    return (url.protocol === "https:" || url.protocol === "http:") && !url.username && !url.password;
  } catch {
    return false;
  }
}

function record(value: unknown): Record<string, unknown> | undefined {
  return value !== null && typeof value === "object" && !Array.isArray(value)
    ? value as Record<string, unknown>
    : undefined;
}

function sameStep(left: FrameStep | undefined, right: FrameStep): boolean {
  return left !== undefined && left.selector === right.selector &&
    left.parentFrameId === right.parentFrameId && left.ownerId === right.ownerId &&
    left.frameId === right.frameId && left.loaderId === right.loaderId && left.url === right.url;
}

function stale(): ContractErrorException {
  return new ContractErrorException("REF_STALE", "The iframe, document, or element reference changed");
}

function invalid(message: string): ContractErrorException {
  return new ContractErrorException("INVALID_ARGUMENT", message);
}

interface FrameWorld {
  __cloudChromiumFrameRefs?: { snapshotId: string; url: string; elements: Element[] };
}

// These functions run in a Chromium isolated world and must stay self-contained.
function observeFrame(input: { snapshotId: string; limit: number }): unknown {
  const elements: Element[] = [];
  const nodes: Array<{ index: number; role: string; label: string }> = [];
  const candidates = document.querySelectorAll("button, a[href], input, textarea");
  for (let i = 0; i < Math.min(candidates.length, 128) && elements.length < input.limit; i += 1) {
    const element = candidates[i];
    if (!(element instanceof HTMLElement) || element.getClientRects().length === 0 || element.matches(":disabled")) {
      continue;
    }
    const role = element instanceof HTMLButtonElement ? "button"
      : element instanceof HTMLAnchorElement ? "link"
      : element instanceof HTMLTextAreaElement || (element instanceof HTMLInputElement &&
        ["text", "search", "email", "tel", "url"].includes(element.type)) ? "textbox" : undefined;
    if (role === undefined) {
      continue;
    }
    const label = element.getAttribute("aria-label") || element.textContent || element.getAttribute("name") || "";
    nodes.push({ index: elements.length, role, label: label.trim().slice(0, 120) });
    elements.push(element);
  }
  (globalThis as unknown as FrameWorld).__cloudChromiumFrameRefs = {
    snapshotId: input.snapshotId, url: location.href, elements
  };
  return { nodes, truncated: candidates.length > input.limit };
}

function applyFrameRef(input: { snapshotId: string; index: number; action: string; value?: string }): string {
  const stored = (globalThis as unknown as FrameWorld).__cloudChromiumFrameRefs;
  const element = stored?.elements[input.index];
  if (stored?.snapshotId !== input.snapshotId || stored.url !== location.href ||
    !(element instanceof HTMLElement) || !element.isConnected || element.ownerDocument !== document) {
    return "stale";
  }
  if (element.getClientRects().length === 0 || element.matches(":disabled")) {
    return "invalid";
  }
  if (input.action === "click" && (element instanceof HTMLButtonElement || element instanceof HTMLAnchorElement)) {
    HTMLElement.prototype.click.call(element);
    return "applied";
  }
  if (input.action === "fill" && typeof input.value === "string" &&
    (element instanceof HTMLTextAreaElement || (element instanceof HTMLInputElement &&
      ["text", "search", "email", "tel", "url"].includes(element.type))) && !element.readOnly) {
    const prototype = element instanceof HTMLInputElement ? HTMLInputElement.prototype : HTMLTextAreaElement.prototype;
    Object.getOwnPropertyDescriptor(prototype, "value")?.set?.call(element, input.value);
    element.dispatchEvent(new InputEvent("input", { bubbles: true, data: input.value, inputType: "insertText" }));
    element.dispatchEvent(new Event("change", { bubbles: true }));
    return "applied";
  }
  return "invalid";
}
