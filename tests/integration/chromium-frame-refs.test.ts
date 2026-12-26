import { expect, test } from "bun:test";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import type { FrameSnapshot, PageSummary } from "../../packages/contracts/src";
import { CloudChromeClient, HttpCommandTransport, SpaceHandle, type PageHandle } from "../../packages/sdk/src";
import {
  createStandaloneControlPlaneAsync,
  type StandaloneControlPlane
} from "../../services/control-plane/src";

const browserBinary = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;

test.skipIf(browserBinary === undefined)(
  "real Chromium iframe refs act on the exact same-origin and cross-origin documents",
  async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chromium-frame-fixture-"));
    const localSubmissions: string[] = [];
    const crossSubmissions: string[] = [];
    const cross = Bun.serve({
      hostname: "127.0.0.1", port: 0,
      async fetch(request) {
        if (request.method === "POST") {
          crossSubmissions.push(await request.text());
          return new Response("saved");
        }
        const label = new URL(request.url).pathname === "/next" ? "Remote next" : "Remote";
        return frameDocument(label);
      }
    });
    const crossOrigin = new URL(cross.url);
    crossOrigin.hostname = "localhost";
    const nestedSubmissions: string[] = [];
    const nestedChild = Bun.serve({
      hostname: "127.0.0.1", port: 0,
      async fetch(request) {
        if (request.method === "POST") {
          nestedSubmissions.push(await request.text());
          return new Response("saved");
        }
        const label = new URL(request.url).pathname === "/next" ? "Nested next" : "Nested child";
        return frameDocument(label);
      }
    });
    const nestedChildOrigin = new URL(nestedChild.url);
    nestedChildOrigin.hostname = "localhost";
    const top = Bun.serve({
      hostname: "127.0.0.1", port: 0,
      async fetch(request) {
        const path = new URL(request.url).pathname;
        if (request.method === "POST") {
          localSubmissions.push(await request.text());
          return new Response("saved");
        }
        if (path === "/frame" || path === "/next") {
          return frameDocument(path === "/next" ? "Local next" : "Local");
        }
        if (path === "/outer") {
          return new Response(`<title>Nested outer</title>
<iframe id="inner" src="${nestedChildOrigin.href}"></iframe>
<script>window.addEventListener("message", (event) => {
  if (event.data === "navigate-inner") document.querySelector("#inner").src = "${new URL("/next", nestedChildOrigin).href}";
});
window.addEventListener("load", () => parent.postMessage("Nested outer loaded", "*"));
document.querySelector("#inner").addEventListener("load", () => {
  if (document.querySelector("#inner").src.endsWith("/next")) parent.postMessage("Nested next loaded", "*");
});</script>`, { headers: { "content-type": "text/html" } });
        }
        return new Response(`<title>Top fixture</title>
<iframe id="outer" src="/outer"></iframe>
<iframe id="same" src="/frame"></iframe>
<iframe id="remote" src="${crossOrigin.href}"></iframe>
<script>
window.addEventListener("message", (event) => {
  if (event.data === "Nested next loaded") document.title = event.data;
  if (event.data === "Nested outer loaded") document.title = event.data;
  if (event.source === document.querySelector("#same").contentWindow ||
      event.source === document.querySelector("#remote").contentWindow) {
    document.title = event.data;
  }
});
</script>`, {
          headers: { "content-type": "text/html" }
        });
      }
    });
    let server: StandaloneControlPlane | undefined;
    try {
      server = await createStandaloneControlPlaneAsync({
        authToken: crypto.randomUUID(), hostname: "127.0.0.1", port: 0,
        runtime: "chromium", chromeBinary: browserBinary!, userDataRoot: join(root, "profiles"),
        noSandbox: true
      });
      const authToken = server.authToken;
      const client = new CloudChromeClient(new HttpCommandTransport({
        endpoint: server.commandUrl.href,
        fetch: (url, init) => fetch(url, { ...init, headers: {
          ...init.headers, authorization: "Bearer " + authToken
        } })
      }));
      const scope = new SpaceHandle(client, server.spaceId, server.epoch, server.runtimeGeneration);
      expect((await scope.goto(top.url.href)).status).toBe("applied");
      const page = await firstPage(scope);
      expect(await page.snapshotFrame("css:iframe")).toMatchObject({
        status: "failed", errorCode: "INVALID_ARGUMENT"
      });
      expect(() => page.snapshotFrame("css:#a >>> #b >>> #c >>> #d"))
        .toThrow("Frame paths support at most three iframe selectors");
      expect(await hasSeparateFrameTarget(server.runtime!.cdpPort!, new URL(top.url).origin)).toBe(false);
      expect(await hasSeparateFrameTarget(server.runtime!.cdpPort!, nestedChildOrigin.origin)).toBe(true);
      const nested = await snapshot(page, "#outer >>> #inner", "Nested child input");
      const nestedText = find(nested, "Nested child input");
      expect((await page.fillFrameRef(nestedText, "nested-value")).status).toBe("applied");
      expect((await page.clickFrameRef(find(nested, "Nested child submit"))).status).toBe("applied");
      await waitFor(() => nestedSubmissions.length === 1);
      expect(nestedSubmissions).toEqual(["nested-value"]);
      expect((await page.clickFrameRef(find(nested, "Nested child submit"))).status).toBe("applied");
      expect((await page.evaluate(`document.querySelector("#outer").contentWindow.postMessage("navigate-inner", "*")`)).status)
        .toBe("applied");
      await waitForFrameTitle(scope, "Nested next loaded");
      expect(await page.fillFrameRef(nestedText, "stale-nested"))
        .toMatchObject({ status: "failed", errorCode: "REF_STALE" });
      const nestedNext = await snapshot(page, "#outer >>> #inner", "Nested next input");
      const nestedNextText = find(nestedNext, "Nested next input");
      expect(nestedNextText).not.toBe(nestedText);
      expect((await page.evaluate("document.querySelector('#outer').src = " +
        JSON.stringify(new URL("/outer?replacement=1", top.url).href))).status).toBe("applied");
      await waitForFrameTitle(scope, "Nested outer loaded");
      expect(await page.fillFrameRef(nestedNextText, "stale-parent-navigation"))
        .toMatchObject({ status: "failed", errorCode: "REF_STALE" });
      const same = await snapshot(page, "#same", "Local input");
      const remote = await snapshot(page, "#remote", "Remote input");
      expect(await hasSeparateFrameTarget(server.runtime!.cdpPort!, crossOrigin.origin)).toBe(true);
      const sameText = find(same, "Local input");
      const sameButton = find(same, "Local submit");
      const remoteText = find(remote, "Remote input");
      const remoteButton = find(remote, "Remote submit");
      expect((await page.fillFrameRef(sameText, "same-origin")).status).toBe("applied");
      expect((await page.clickFrameRef(sameButton)).status).toBe("applied");
      expect((await page.fillFrameRef(remoteText, "cross-origin")).status).toBe("applied");
      expect((await page.clickFrameRef(remoteButton)).status).toBe("applied");
      await waitFor(() => localSubmissions.length === 1 && crossSubmissions.length === 1);
      expect(localSubmissions).toEqual(["same-origin"]);
      expect(crossSubmissions).toEqual(["cross-origin"]);
      expect((await page.evaluate(`
const input = document.querySelector("#same").contentDocument.querySelector("#text");
input.replaceWith(input.cloneNode());`)).status).toBe("applied");
      expect(await page.fillFrameRef(sameText, "replaced-element"))
        .toMatchObject({ status: "failed", errorCode: "REF_STALE" });

      // Only the embedded document navigates. The unchanged top-page handle
      // must still reject old child refs and observe its replacement.
      expect((await page.evaluate("document.querySelector('#same').src = '/next'")).status).toBe("applied");
      // Use a separate node ref so navigation rather than the replaced input
      // is the only reason this action is stale.
      await waitForFrameTitle(scope, "Local next");
      expect(await page.clickFrameRef(sameButton)).toMatchObject({
        status: "failed", errorCode: "REF_STALE"
      });
      const nextLocal = await snapshot(page, "#same", "Local next input");
      expect(find(nextLocal, "Local next input")).not.toBe(sameText);

      const nextRemoteUrl = new URL("/next", crossOrigin).href;
      expect((await page.evaluate("document.querySelector('#remote').src = " +
        JSON.stringify(nextRemoteUrl))).status).toBe("applied");
      await waitForFrameTitle(scope, "Remote next");
      expect(await page.fillFrameRef(remoteText, "old-navigation")).toMatchObject({
        status: "failed", errorCode: "REF_STALE"
      });
      const nextRemote = await snapshot(page, "#remote", "Remote next input");
      const nextRemoteText = find(nextRemote, "Remote next input");
      expect((await page.fillFrameRef(nextRemoteText, "cross-navigation")).status).toBe("applied");
      expect((await page.clickFrameRef(find(nextRemote, "Remote next submit"))).status).toBe("applied");
      await waitFor(() => crossSubmissions.length === 2);
      expect(crossSubmissions).toEqual(["cross-origin", "cross-navigation"]);
      expect((await firstPage(scope)).documentGeneration).toBe(page.documentGeneration);

      const created = await spaceRequest(server.spacesUrl!, authToken, {});
      expect(created.status).toBe(201);
      const { spaceId } = await created.json() as { spaceId: string };
      const opened = await spaceRequest(
        new URL("/spaces/" + spaceId + "/runtime", server.commandUrl), authToken, { action: "open" }
      );
      expect(opened.ok).toBe(true);
      const second = await opened.json() as { runtimeGeneration: number; lease: { epoch: number } };
      const other = new SpaceHandle(client, spaceId, second.lease.epoch, second.runtimeGeneration);
      expect((await other.goto(top.url.href)).status).toBe("applied");
      const otherPage = await firstPage(other);
      expect(await otherPage.fillFrameRef(nextRemoteText, "wrong-space"))
        .toMatchObject({ status: "failed", errorCode: "REF_STALE" });
      expect(crossSubmissions).toEqual(["cross-origin", "cross-navigation"]);
    } finally {
      await server?.stop();
      await top.stop(true);
      await cross.stop(true);
      await nestedChild.stop(true);
      await rm(root, { recursive: true, force: true });
    }
  },
  75_000
);

function frameDocument(label: string): Response {
  return new Response(`<style>body { margin: 4px; } input,button { display:block; }</style>
<input id="text" aria-label="${label} input">
<button onclick="fetch('/submit', { method: 'POST', body: document.querySelector('#text').value })">
${label} submit</button>
<script>parent.postMessage(${JSON.stringify(label)}, "*")</script>`, {
    headers: { "content-type": "text/html" }
  });
}

async function snapshot(page: PageHandle, selector: string, requiredLabel: string): Promise<FrameSnapshot> {
  let last = "no receipt";
  for (let retry = 0; retry < 40; retry += 1) {
    const receipt = await page.snapshotFrame("css:" + selector);
    const result = receipt.result as FrameSnapshot | undefined;
    last = receipt.status === "applied"
      ? JSON.stringify(result?.nodes.map(({ label }) => label) ?? [])
      : receipt.errorCode ?? receipt.status;
    if (receipt.status === "applied" && result?.nodes.some(({ label }) => label === requiredLabel)) {
      return result;
    }
    await Bun.sleep(50);
  }
  throw new Error("Did not observe " + requiredLabel + "; last result: " + last);
}

function find(snapshotResult: FrameSnapshot, label: string): string {
  const node = snapshotResult.nodes.find((candidate) => candidate.label === label);
  if (node === undefined) {
    throw new Error("Missing frame ref for " + label);
  }
  return node.ref;
}

async function waitForFrameTitle(space: SpaceHandle, title: string): Promise<void> {
  for (let retry = 0; retry < 40; retry += 1) {
    const receipt = await space.listPages();
    const result = receipt.result as { pages: PageSummary[] } | undefined;
    if (receipt.status === "applied" && result?.pages[0]?.title === title) {
      return;
    }
    await Bun.sleep(40);
  }
  throw new Error("The iframe did not report its new document");
}

async function hasSeparateFrameTarget(port: number, origin: string): Promise<boolean> {
  const response = await fetch("http://127.0.0.1:" + port + "/json/list");
  const targets = await response.json() as Array<{ type: string; url: string }>;
  return targets.some((target) => target.type === "iframe" && new URL(target.url).origin === origin);
}

async function waitFor(predicate: () => boolean): Promise<void> {
  for (let retry = 0; retry < 100; retry += 1) {
    if (predicate()) {
      return;
    }
    await Bun.sleep(20);
  }
  throw new Error("Fixture made no submission");
}

async function firstPage(space: SpaceHandle): Promise<PageHandle> {
  const receipt = await space.listPages();
  expect(receipt.status).toBe("applied");
  const page = (receipt.result as { pages: PageSummary[] }).pages[0];
  return space.page(page.pageId, page.documentGeneration);
}

function spaceRequest(url: URL, token: string, body: object): Promise<Response> {
  return fetch(url, {
    method: "POST",
    headers: { "content-type": "application/json", authorization: "Bearer " + token },
    body: JSON.stringify(body)
  });
}
