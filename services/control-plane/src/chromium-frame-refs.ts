import {
  ContractErrorException,
  type CommandEnvelope,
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

type FrameAuthority = Pick<CommandEnvelope, "spaceId" | "expectedEpoch" | "expectedRuntimeGeneration">;

interface RefBinding extends FrameAuthority {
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
  parentContextId?: number;
  parentLoaderId: string;
  parentUrl: string;
  ownerId: number;
  frameId: string;
  frameSessionId: string;
  contextId?: number;
  loaderId: string;
  url: string;
}

const MAX_NODES = 32;
const MAX_REFS = 256;

/** Resolves bounded iframe paths across same-process and out-of-process frames. */
export class ChromiumFrameRefs {
  private readonly refs = new Map<string, RefBinding>();

  async snapshot(
    connection: FrameConnection, page: FrameRoot, command: CommandEnvelope, fence: () => void
  ): Promise<FrameSnapshot> {
    const selector = record(command.params)?.selector;
    if (typeof selector !== "string" || !selector.trim() || selector.length > 512) {
      throw invalid("Expected a bounded CSS iframe path");
    }
    return this.withFrame(connection, page, selector, command.deadlineMs, fence, async (frame) => {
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
          spaceId: command.spaceId, expectedEpoch: command.expectedEpoch,
          expectedRuntimeGeneration: command.expectedRuntimeGeneration,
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
    connection: FrameConnection, page: FrameRoot, command: CommandEnvelope,
    fence: () => void, action: "click" | "fill"
  ): Promise<void> {
    const input = record(command.params);
    const ref = input?.ref;
    const binding = typeof ref === "string" ? this.refs.get(ref) : undefined;
    if (binding === undefined || binding.spaceId !== command.spaceId ||
      binding.expectedEpoch !== command.expectedEpoch ||
      binding.expectedRuntimeGeneration !== command.expectedRuntimeGeneration || binding.pageId !== page.pageId ||
      binding.documentGeneration !== page.documentGeneration) {
      throw stale();
    }
    const value = input?.value;
    if (action === "fill" && (typeof value !== "string" || value.length > 4_096)) {
      throw invalid("Frame fill requires bounded text");
    }
    await this.withFrame(connection, page, binding.selector, command.deadlineMs, fence, async (frame) => {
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
    const resolveOwner = async (
      sessionId: string,
      parentFrameId: string | undefined,
      parentContextId: number | undefined,
      frameSelector: string,
      createContext = true
    ): Promise<FrameStep> => {
      fence();
      const tree = record((await send("Page.getFrameTree", {}, sessionId)).result?.frameTree);
      const rootFrame = record(tree?.frame);
      const parent = parentFrameId === undefined ? rootFrame : findFrameInTree(tree, parentFrameId);
      const actualParentFrameId = parent?.id;
      if (typeof actualParentFrameId !== "string" || !isWebDocument(parent?.url) ||
        typeof parent.loaderId !== "string" || !parent.loaderId) {
        throw missing();
      }
      if (parentFrameId !== undefined && parentFrameId !== actualParentFrameId) {
        throw missing();
      }
      let owner: Record<string, unknown> | undefined;
      if (parentContextId === undefined) {
        const root = record((await send("DOM.getDocument", { depth: 0 }, sessionId)).result?.root);
        const matches = (await send("DOM.querySelectorAll", {
          nodeId: root?.nodeId, selector: frameSelector
        }, sessionId)).result?.nodeIds;
        if (!Array.isArray(matches) || matches.length !== 1) {
          throw missing();
        }
        owner = record((await send("DOM.describeNode", { nodeId: matches[0] }, sessionId)).result?.node);
      } else {
        const evaluated = record((await send("Runtime.evaluate", {
          expression: "(() => { const matches = document.querySelectorAll(" +
            JSON.stringify(frameSelector) + "); return matches.length === 1 ? matches[0] : null; })()",
          contextId: parentContextId,
          returnByValue: false
        }, sessionId)).result?.result);
        const objectId = evaluated?.objectId;
        if (typeof objectId !== "string") {
          throw missing();
        }
        try {
          owner = record((await send("DOM.describeNode", { objectId }, sessionId)).result?.node);
        } finally {
          await send("Runtime.releaseObject", { objectId }, sessionId).catch(() => undefined);
        }
      }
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
        if (child.parentFrameId !== undefined && child.parentFrameId !== actualParentFrameId) {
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
        frame = findDirectChildFrame(tree, actualParentFrameId, owner.frameId);
      }
      if (frame?.id !== owner.frameId ||
        (frame.parentId !== undefined && frame.parentId !== actualParentFrameId) ||
        typeof frame.loaderId !== "string" || !frame.loaderId || !isWebDocument(frame.url)) {
        throw missing();
      }
      let contextId: number | undefined;
      if (createContext) {
        const isolated = await send("Page.createIsolatedWorld", {
          frameId: owner.frameId, worldName: "cloud-chromium-frame-refs", grantUniveralAccess: false
        }, frameSessionId);
        if (typeof isolated.result?.executionContextId !== "number") {
          throw missing();
        }
        contextId = isolated.result.executionContextId;
      }
      return {
        selector: frameSelector,
        parentSessionId: sessionId,
        parentFrameId: actualParentFrameId,
        ...(parentContextId === undefined ? {} : { parentContextId }),
        parentLoaderId: parent.loaderId,
        parentUrl: parent.url + (typeof parent.urlFragment === "string" ? parent.urlFragment : ""),
        ownerId: owner.backendNodeId,
        frameId: owner.frameId,
        frameSessionId,
        ...(contextId === undefined ? {} : { contextId }),
        loaderId: frame.loaderId,
        url: frame.url + (typeof frame.urlFragment === "string" ? frame.urlFragment : "")
      };
    };
    try {
      const path: FrameStep[] = [];
      let parentSessionId = page.sessionId;
      let parentFrameId: string | undefined;
      let parentContextId: number | undefined;
      for (let index = 0; index < selectors.length; index += 1) {
        const step = await resolveOwner(
          parentSessionId, parentFrameId, parentContextId, selectors[index]
        );
        if (expectedPath !== undefined && !sameStep(expectedPath[index], step)) {
          throw stale();
        }
        path.push(step);
        parentSessionId = step.frameSessionId;
        parentFrameId = step.frameId;
        parentContextId = step.contextId;
      }
      const final = path[path.length - 1];
      const frameId = final.frameId;
      const ownerId = final.ownerId;
      const sessionId = final.frameSessionId;
      const contextId = final.contextId;
      if (contextId === undefined) {
        throw missing();
      }
      return await operation({
        frameId, ownerId, loaderId: final.loaderId, url: final.url, path,
        evaluate: async (expression, beforeSend, mutation = false) => {
          for (let index = 0; index < path.length; index += 1) {
            const previous = path[index];
            const current = await resolveOwner(
              previous.parentSessionId,
              previous.parentFrameId,
              previous.parentContextId,
              previous.selector,
              index < path.length - 1
            );
            if (!sameStep(previous, current)) {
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

function findFrameInTree(tree: Record<string, unknown> | undefined, frameId: string): Record<string, unknown> | undefined {
  if (tree === undefined) {
    return undefined;
  }
  const frame = record(tree.frame);
  if (frame?.id === frameId) {
    return frame;
  }
  if (!Array.isArray(tree.childFrames)) {
    return undefined;
  }
  for (const childValue of tree.childFrames) {
    const childTree = record(childValue);
    const found = findFrameInTree(childTree, frameId);
    if (found !== undefined) {
      return found;
    }
  }
  return undefined;
}

function findDirectChildFrame(
  tree: Record<string, unknown> | undefined, parentFrameId: string, childFrameId: string
): Record<string, unknown> | undefined {
  if (tree === undefined) {
    return undefined;
  }
  const frame = record(tree.frame);
  if (frame?.id === parentFrameId) {
    const children = Array.isArray(tree.childFrames)
      ? tree.childFrames.map(record).map((child) => record(child?.frame)) : [];
    return children.find((child) => child?.id === childFrameId);
  }
  if (!Array.isArray(tree.childFrames)) {
    return undefined;
  }
  for (const childValue of tree.childFrames) {
    const found = findDirectChildFrame(record(childValue), parentFrameId, childFrameId);
    if (found !== undefined) {
      return found;
    }
  }
  return undefined;
}

function sameStep(left: FrameStep | undefined, right: FrameStep): boolean {
  return left !== undefined && left.selector === right.selector &&
    left.parentFrameId === right.parentFrameId && left.parentLoaderId === right.parentLoaderId &&
    left.parentUrl === right.parentUrl && left.ownerId === right.ownerId &&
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
