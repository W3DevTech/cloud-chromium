import { expect, test } from "bun:test";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { MAX_INLINE_DOWNLOAD_BYTES, type PageSummary } from "../../packages/contracts/src";
import {
  CloudChromeClient,
  createCommand,
  decodeInlineDownload,
  HttpCommandTransport,
  SpaceHandle
} from "../../packages/sdk/src";
import { startLoopbackChromiumWorker } from "./fixtures/loopback-worker";

const browserPath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;

test.skipIf(browserPath === undefined)(
  "same-origin Chromium downloads use only the selected worker Space's cookies and stay byte-bounded",
  async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chromium-download-fixture-"));
    let crossOriginRequests = 0;
    const crossOrigin = Bun.serve({
      hostname: "127.0.0.1", port: 0,
      fetch() { crossOriginRequests += 1; return new Response("other origin"); }
    });
    const siteRequests: string[] = [];
    const binaryA = new Uint8Array([0, 1, 128, 255, 0, 42]);
    const binaryB = new Uint8Array([0, 2, 128, 255, 0, 42]);
    const site = Bun.serve({
      hostname: "127.0.0.1",
      port: 0,
      fetch(request) {
        const path = new URL(request.url).pathname;
        if (path === "/file") {
          const cookie = request.headers.get("cookie") ?? "";
          siteRequests.push(cookie);
          const body = cookie === "fixtureSession=A" ? binaryA
            : cookie === "fixtureSession=B" ? binaryB : undefined;
          return body === undefined
            ? new Response("missing session", { status: 401 })
            : new Response(body, { headers: {
              "content-type": "application/octet-stream",
              "content-disposition": 'attachment; filename="fixture.bin"'
            } });
        }
        if (path === "/large") {
          const block = new Uint8Array(32 * 1024);
          let remaining = MAX_INLINE_DOWNLOAD_BYTES + block.length;
          return new Response(new ReadableStream<Uint8Array>({
            pull(controller) {
              if (remaining === 0) {
                controller.close();
                return;
              }
              controller.enqueue(block);
              remaining -= block.length;
            }
          }));
        }
        if (path === "/redirect") {
          return Response.redirect(crossOrigin.url, 307);
        }
        if (path !== "/a" && path !== "/b") {
          return new Response("not found", { status: 404 });
        }
        const session = path === "/b" ? "B" : "A";
        return new Response(`<title>Download fixture</title>
<a id="file" href="/file" download="fixture.bin">Download</a>
<a id="large" href="/large" download="large.bin">Large download</a>
<a id="cross" href="${crossOrigin.url}" download>Cross-origin</a>
<a id="redirect" href="/redirect" download>Redirect</a>`, { headers: {
          "content-type": "text/html",
          "set-cookie": "fixtureSession=" + session + "; HttpOnly; SameSite=Lax; Path=/"
        } });
      }
    });
    let worker: Awaited<ReturnType<typeof startLoopbackChromiumWorker>> | undefined;
    try {
      worker = await startLoopbackChromiumWorker(join(root, "profiles"), browserPath!);
      expect(worker.pid).not.toBe(process.pid);
      const info = worker.connection;
      const transport = new HttpCommandTransport({
        endpoint: info.commandUrl,
        fetch: (url, init) => fetch(url, { ...init, headers: {
          ...init.headers, authorization: "Bearer " + info.authToken
        } })
      });
      const client = new CloudChromeClient(transport);
      const a = new SpaceHandle(client, info.spaceId, info.epoch, info.runtimeGeneration);
      expect((await a.goto(new URL("/a", site.url).href)).status).toBe("applied");
      const aPage = await firstPage(a);

      const created = await changeWorker(new URL("/spaces", info.commandUrl), info.authToken, {});
      expect(created.status).toBe(201);
      const { spaceId } = await created.json() as { spaceId: string };
      const opened = await changeWorker(
        new URL("/spaces/" + spaceId + "/runtime", info.commandUrl), info.authToken, { action: "open" }
      );
      expect(opened.ok).toBe(true);
      const scopeB = await opened.json() as { runtimeGeneration: number; lease: { epoch: number } };
      const b = new SpaceHandle(client, spaceId, scopeB.lease.epoch, scopeB.runtimeGeneration);
      expect((await b.goto(new URL("/b", site.url).href)).status).toBe("applied");
      const bPage = await firstPage(b);

      const command = createCommand({
        spaceId: info.spaceId,
        pageId: aPage.pageId,
        expectedEpoch: info.epoch,
        expectedRuntimeGeneration: info.runtimeGeneration,
        expectedDocumentGeneration: aPage.documentGeneration
      }, "page.file_download", { selector: "#file" });
      const receipt = await client.dispatch(command);
      expect((await client.dispatch(command))).toEqual(receipt);
      const replay = await changeWorker(new URL(info.commandUrl), info.authToken, command);
      expect(replay.headers.get("cache-control")).toBe("no-store");
      const downloadA = decodeInlineDownload(receipt);
      const downloadB = decodeInlineDownload(await b.page(bPage.pageId, bPage.documentGeneration)
        .downloadFile("css:#file"));
      expect(downloadA).toEqual({ fileName: "fixture.bin", bytes: binaryA });
      expect(downloadB).toEqual({ fileName: "fixture.bin", bytes: binaryB });
      expect(siteRequests).toEqual(["fixtureSession=A", "fixtureSession=B"]);
      const selectedSavePath = join(root, "selected-output.bin");
      await writeFile(selectedSavePath, downloadB.bytes, { flag: "wx" });
      expect(new Uint8Array(await readFile(selectedSavePath))).toEqual(binaryB);

      const page = a.page(aPage.pageId, aPage.documentGeneration);
      expect(await page.downloadFile("css:#large")).toMatchObject({
        status: "failed", errorCode: "INVALID_ARGUMENT"
      });
      expect(await page.downloadFile("css:#cross")).toMatchObject({
        status: "failed", errorCode: "INVALID_ARGUMENT"
      });
      expect(await page.downloadFile("css:#redirect")).toMatchObject({
        status: "failed", errorCode: "INVALID_ARGUMENT"
      });
      expect(crossOriginRequests).toBe(0);
      const stopped = await changeWorker(
        new URL("/spaces/" + info.spaceId + "/runtime", info.commandUrl), info.authToken, { action: "stop" }
      );
      expect(stopped.ok).toBe(true);
      expect(await client.dispatch(command)).toMatchObject({
        status: "failed", errorCode: "RUNTIME_REPLACED"
      });
      expect(siteRequests).toEqual(["fixtureSession=A", "fixtureSession=B"]);
    } finally {
      await worker?.stop();
      await site.stop(true);
      await crossOrigin.stop(true);
      await rm(root, { recursive: true, force: true });
    }
  },
  90_000
);

async function firstPage(space: SpaceHandle): Promise<PageSummary> {
  const receipt = await space.listPages();
  expect(receipt.status).toBe("applied");
  return (receipt.result as { pages: PageSummary[] }).pages[0];
}

function changeWorker(url: URL, token: string, body: object): Promise<Response> {
  return fetch(url, {
    method: "POST",
    headers: { authorization: "Bearer " + token, "content-type": "application/json" },
    body: JSON.stringify(body)
  });
}
