import { expect, test } from "bun:test";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { MAX_INLINE_UPLOAD_BYTES, type PageSummary } from "../../packages/contracts/src";
import { CloudChromeClient, HttpCommandTransport, SpaceHandle } from "../../packages/sdk/src";
import {
  createStandaloneControlPlane,
  createStandaloneControlPlaneAsync,
  type StandaloneControlPlane
} from "../../services/control-plane/src";

const browserPath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;

test("command listener rejects an oversized JSON file upload before dispatch", async () => {
  const server = createStandaloneControlPlane({
    authToken: crypto.randomUUID(), hostname: "127.0.0.1", port: 0
  });
  try {
    const response = await fetch(server.commandUrl, {
      method: "POST",
      headers: {
        "content-type": "application/json",
        authorization: "Bearer " + server.authToken
      },
      body: JSON.stringify({ contentBase64: "A".repeat(1_048_576) })
    });
    expect(response.status).toBe(413);
    expect(await response.json()).toEqual({ errorCode: "INVALID_ARGUMENT" });
  } finally {
    await server.stop();
  }
});

test.skipIf(browserPath === undefined)(
  "scoped upload satisfies a real Chromium file chooser and submits the selected bytes",
  async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chromium-file-fixture-"));
    const postBodies: { destination: string; bytes: Uint8Array }[] = [];
    const site = Bun.serve({
      hostname: "127.0.0.1",
      port: 0,
      async fetch(request) {
        const route = new URL(request.url).pathname;
        if (request.method === "POST") {
          postBodies.push({ destination: route, bytes: new Uint8Array(await request.arrayBuffer()) });
          return new Response("received");
        }
        const name = route === "/b" ? "B" : "A";
        return new Response(`<title>Empty ${name}</title><input id="file" type="file"><input type="file">
<input id="text" type="text"><script>
document.querySelector("#file").addEventListener("change", async (event) => {
  const file = event.target.files[0];
  if (!file) return;
  const response = await fetch("/submit-${name}", { method: "POST", body: file });
  if (response.ok) document.title = "Selected ${name} " + file.name;
});</script>`, { headers: { "content-type": "text/html" } });
      }
    });
    let server: StandaloneControlPlane | undefined;
    try {
      server = await createStandaloneControlPlaneAsync({
        authToken: crypto.randomUUID(),
        hostname: "127.0.0.1",
        port: 0,
        runtime: "chromium",
        chromeBinary: browserPath!,
        userDataRoot: join(root, "profiles"),
        noSandbox: true
      });
      const client = clientFor(server, server.authToken);
      const a = new SpaceHandle(client, server.spaceId, server.epoch, server.runtimeGeneration);
      expect((await a.goto(new URL("/a", site.url).href)).status).toBe("applied");
      const aPage = await firstPage(a);
      expect(aPage.documentGeneration).toBeGreaterThan(0);
      const aHandle = a.page(aPage.pageId, aPage.documentGeneration);
      const bytes = new Uint8Array([0, 1, 32, 65, 128, 255]);

      const created = await serverRequest(server.spacesUrl!, server.authToken, {});
      expect(created.status).toBe(201);
      const { spaceId: bId } = await created.json() as { spaceId: string };
      const opened = await serverRequest(
        new URL("/spaces/" + bId + "/runtime", server.commandUrl), server.authToken, { action: "open" }
      );
      expect(opened.ok).toBe(true);
      const bScope = await opened.json() as { runtimeGeneration: number; lease: { epoch: number } };
      const b = new SpaceHandle(client, bId, bScope.lease.epoch, bScope.runtimeGeneration);
      expect((await b.goto(new URL("/b", site.url).href)).status).toBe("applied");

      const stale = a.page(aPage.pageId, aPage.documentGeneration - 1);
      expect(await stale.uploadFile("css:#file", "stale.txt", bytes))
        .toMatchObject({ status: "failed", errorCode: "REF_STALE" });
      expect(await aHandle.uploadFile("css:#file", "../escape.txt", bytes))
        .toMatchObject({ status: "failed", errorCode: "INVALID_ARGUMENT" });
      expect(await aHandle.uploadFile("css:#text", "wrong.txt", bytes))
        .toMatchObject({ status: "failed", errorCode: "INVALID_ARGUMENT" });
      expect(await aHandle.uploadFile("css:input", "ambiguous.txt", bytes))
        .toMatchObject({ status: "failed", errorCode: "INVALID_ARGUMENT" });
      expect(() => aHandle.uploadFile("css:#file", "large.txt", new Uint8Array(MAX_INLINE_UPLOAD_BYTES + 1)))
        .toThrow("byte limit");
      const unknown = new SpaceHandle(client, "unknown-space", server.epoch, server.runtimeGeneration);
      expect(await unknown.page("page-1").uploadFile("css:#file", "unknown.txt", bytes))
        .toMatchObject({ status: "failed", errorCode: "NOT_AUTHORIZED" });
      const oldLease = new SpaceHandle(client, server.spaceId, server.epoch - 1, server.runtimeGeneration);
      expect(await oldLease.page(aPage.pageId, aPage.documentGeneration)
        .uploadFile("css:#file", "old-lease.txt", bytes))
        .toMatchObject({ status: "failed", errorCode: "LEASE_STALE" });
      const unauthorized = new SpaceHandle(
        clientFor(server, "invalid"), server.spaceId, server.epoch, server.runtimeGeneration
      );
      await expect(unauthorized.page(aPage.pageId, aPage.documentGeneration)
        .uploadFile("css:#file", "denied.txt", bytes)).rejects.toThrow("401");
      expect(postBodies).toHaveLength(0);

      const selected = await aHandle.uploadFile("css:#file", "fixture.bin", bytes);
      expect(selected).toMatchObject({
        status: "applied", result: { fileName: "fixture.bin", byteLength: bytes.byteLength }
      });
      for (let retry = 0; retry < 100 && postBodies.length === 0; retry += 1) {
        await Bun.sleep(20);
      }
      expect(postBodies).toEqual([{ destination: "/submit-A", bytes }]);
      expect((await firstPage(b)).title).toBe("Empty B");
    } finally {
      await server?.stop();
      await site.stop(true);
      await rm(root, { recursive: true, force: true });
    }
  },
  75_000
);

function clientFor(server: StandaloneControlPlane, token: string): CloudChromeClient {
  return new CloudChromeClient(new HttpCommandTransport({
    endpoint: server.commandUrl.href,
    fetch: (url, init) => fetch(url, { ...init, headers: { ...init.headers, authorization: "Bearer " + token } })
  }));
}

async function firstPage(space: SpaceHandle): Promise<PageSummary> {
  const receipt = await space.listPages();
  expect(receipt.status).toBe("applied");
  return (receipt.result as { pages: PageSummary[] }).pages[0];
}

function serverRequest(url: URL, token: string, body: object): Promise<Response> {
  return fetch(url, {
    method: "POST",
    headers: { "content-type": "application/json", authorization: "Bearer " + token },
    body: JSON.stringify(body)
  });
}
