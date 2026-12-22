// Shared setup for the version 2 viewer tests: a real worker, a fixture site and
// the calls a cloud tab makes.
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import type { CommandEnvelope, Receipt, ViewerInputEvent, ViewerStateV2 } from "@cloud-chrome/contracts";
import { createStandaloneControlPlaneAsync } from "../../src/standalone-server";

export type State = ViewerStateV2 & {
  url: string; title: string; loading: boolean; documentGeneration: number; surfaceRevision: number;
  viewportWidth: number; viewportHeight: number; canGoBack: boolean;
};

export async function viewerWorker(routes: (url: URL) => Response | Promise<Response>) {
  const root = await mkdtemp(join(tmpdir(), "cloud-chrome-viewer-v2-"));
  const site = Bun.serve({ hostname: "127.0.0.1", port: 0, idleTimeout: 60, fetch: (request) => routes(new URL(request.url)) });
  const token = crypto.randomUUID();
  const worker = await createStandaloneControlPlaneAsync({
    runtime: "chromium", hostname: "127.0.0.1", port: 0, authToken: token,
    chromeBinary: process.env.CLOUD_CHROME_TEST_CHROME_BINARY!,
    userDataRoot: join(root, "profiles"), statePath: join(root, "state.json"),
    noSandbox: true, startupTimeoutMs: 15_000
  });
  const headers = { authorization: "Bearer " + token, "content-type": "application/json" };
  const post = async (
    url: URL, method: string, params: unknown, pageId: string | undefined, extra: Partial<CommandEnvelope> = {}
  ) => await (await fetch(url, {
    method: "POST", headers,
    body: JSON.stringify({
      protocolVersion: "v1", requestId: crypto.randomUUID(), method, params,
      spaceId: worker.spaceId, ...(pageId === undefined ? {} : { pageId }),
      expectedEpoch: worker.epoch, expectedRuntimeGeneration: worker.runtimeGeneration,
      deadlineMs: Date.now() + 30_000, ...extra
    } satisfies CommandEnvelope)
  })).json() as Receipt;
  const viewerUrl = new URL("/viewer/command", worker.commandUrl);

  /** One cloud tab on a page. */
  const tab = (pageId: string) => {
    const viewer = (method: string, params: unknown = {}, extra: Partial<CommandEnvelope> = {}) =>
      post(viewerUrl, method, params, pageId, extra);
    const state = async (params: Record<string, unknown> = {}): Promise<State> => {
      const receipt = await viewer("page.viewer_state", params);
      if (receipt.status !== "applied") throw new Error("viewer_state " + receipt.errorCode);
      return receipt.result as State;
    };
    const until = async (matches: (value: State) => boolean): Promise<State> => {
      const deadline = Date.now() + 10_000;
      let latest: State | undefined;
      while (Date.now() < deadline) {
        latest = await state().catch(() => latest);
        if (latest !== undefined && matches(latest)) return latest;
        await Bun.sleep(30);
      }
      throw new Error("state never matched: " + JSON.stringify(latest));
    };
    const send = async (events: ViewerInputEvent[], extra: Record<string, unknown> = {}) => {
      const current = await state();
      return viewer("page.viewer_input",
        { type: "events", seq: current.inputSeq + 1, viewportRevision: current.viewportRevision, events, ...extra },
        { expectedDocumentGeneration: current.documentGeneration });
    };
    const goto = async (path: string) => {
      const receipt = await post(worker.commandUrl, "page.goto", { url: new URL(path, site.url).href }, pageId);
      if (receipt.status !== "applied") throw new Error("goto " + receipt.errorCode);
    };
    return { pageId, viewer, state, until, send, goto };
  };

  /** Evaluate in a page directly over DevTools, to see what the page saw. */
  const evaluate = async (expression: string, pageId = worker.pageId): Promise<any> => {
    const runtime = worker.runtimeManager!.get(worker.spaceId) as unknown as {
      cdpPort: number; pages: Map<string, { targetId: string }>;
    };
    const port = runtime.cdpPort;
    const targetId = runtime.pages.get(pageId)!.targetId;
    const targets = await (await fetch(`http://127.0.0.1:${port}/json/list`)).json() as Array<{
      id: string; webSocketDebuggerUrl: string;
    }>;
    const target = targets.find((entry) => entry.id === targetId);
    if (target === undefined) throw new Error("no target for " + pageId);
    const socket = new WebSocket(target.webSocketDebuggerUrl);
    try {
      await new Promise((resolve, reject) => { socket.onopen = resolve; socket.onerror = reject; });
      const reply = new Promise<any>((resolve) => { socket.onmessage = (event) => resolve(JSON.parse(String(event.data))); });
      socket.send(JSON.stringify({ id: 1, method: "Runtime.evaluate", params: { expression, returnByValue: true } }));
      return (await reply).result.result.value;
    } finally {
      socket.close();
    }
  };

  return {
    worker, site, token, headers, post, tab, evaluate,
    first: tab(worker.pageId),
    async stop() {
      await worker.stop();
      await site.stop(true);
      await rm(root, { recursive: true, force: true });
    }
  };
}

export const html = (body: string) =>
  new Response("<!doctype html><meta charset=utf-8>" + body, { headers: { "content-type": "text/html", "cache-control": "no-store" } });
