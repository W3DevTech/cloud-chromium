import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { expect, test } from "bun:test";
import type { PageSummary, Receipt, TransferRecord } from "@cloud-chrome/contracts";
import { createStandaloneControlPlaneAsync, type StandaloneSpaceSummary } from "../src";

const executablePath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;

test.skipIf(executablePath === undefined)("standalone URL move uses both leases and persists the completed transfer", async () => {
  const root = await mkdtemp(join(tmpdir(), "cloud-chrome-http-move-"));
  const site = Bun.serve({
    hostname: "127.0.0.1", port: 0,
    fetch(request) {
      const url = new URL(request.url);
      const account = url.searchParams.get("account");
      const session = account ?? (request.headers.get("cookie")?.includes("account=B") ? "B" : "A");
      const headers = new Headers({ "content-type": "text/html" });
      if (account !== null) {
        headers.set("set-cookie", "account=" + account + "; Path=/; HttpOnly; SameSite=Lax");
      }
      return new Response("<title>Account " + session + "</title>", { headers });
    }
  });
  const statePath = join(root, "state.json");
  const authToken = crypto.randomUUID();
  const config = {
    runtime: "chromium" as const, hostname: "127.0.0.1", port: 0, authToken,
    chromeBinary: executablePath, userDataRoot: join(root, "profiles"), statePath,
    noSandbox: true, startupTimeoutMs: 15_000
  };
  let plane: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>> | undefined;
  try {
    plane = await createStandaloneControlPlaneAsync(config);
    const headers = { authorization: "Bearer " + authToken, "content-type": "application/json" };
    const spacesUrl = plane.spacesUrl!;
    const [source] = await (await fetch(spacesUrl, { headers })).json() as StandaloneSpaceSummary[];
    const target = await (await fetch(spacesUrl, { headers, method: "POST" })).json() as StandaloneSpaceSummary;
    const destination = await (await fetch(new URL("/spaces/" + target.spaceId + "/runtime", spacesUrl), {
      headers, method: "POST", body: JSON.stringify({ action: "open" })
    })).json() as StandaloneSpaceSummary;
    const command = async (space: StandaloneSpaceSummary, method: string, params: unknown = {}, pageId?: string) => {
      const response = await fetch(plane!.commandUrl, {
        method: "POST", headers,
        body: JSON.stringify({
          protocolVersion: "v1", requestId: crypto.randomUUID(), method, params, pageId,
          spaceId: space.spaceId, expectedEpoch: space.lease.epoch,
          expectedRuntimeGeneration: space.runtimeGeneration, deadlineMs: Date.now() + 15_000
        })
      });
      const receipt = await response.json() as Receipt;
      expect(receipt.status).toBe("applied");
      return receipt.result;
    };
    const pages = async (space: StandaloneSpaceSummary) =>
      (await command(space, "pages.list") as { pages: PageSummary[] }).pages;
    await command(destination, "page.goto", { url: new URL("/?account=B", site.url).href }, "page-1");
    const url = new URL("/move", site.url).href;
    await command(source!, "page.goto", { url }, "page-1");
    await command(source!, "pages.create", { url: "about:blank" });
    const page = (await pages(source!)).find((entry) => entry.pageId === "page-1")!;
    const body = {
      transferId: "http-move", sourceSpaceId: source!.spaceId, sourcePageId: page.pageId,
      sourceRuntimeGeneration: page.runtimeGeneration, sourceTabGeneration: page.transferGeneration,
      sourceEpoch: source!.lease.epoch, url: page.url, destinationSpaceId: destination.spaceId,
      destinationRuntimeGeneration: destination.runtimeGeneration, destinationEpoch: destination.lease.epoch,
      deadlineMs: Date.now() + 30_000
    };
    const submit = (payload: unknown, authenticated = true) => fetch(plane!.transfersUrl!, {
      method: "POST", headers: authenticated ? headers : { "content-type": "application/json" },
      body: JSON.stringify(payload)
    });
    expect((await submit(body, false)).status).toBe(401);
    expect((await submit({ ...body, transferId: ".." })).status).toBe(400);
    expect((await submit({ ...body, url: "file:///etc/passwd" })).status).toBe(400);
    expect((await submit({ ...body, destinationEpoch: body.destinationEpoch + 1 })).status).toBe(409);
    expect((await pages(destination))).toHaveLength(1);
    const results = await Promise.all([submit(body), submit(body)]);
    expect(results.map(({ status }) => status)).toEqual([200, 200]);
    const [first, second] = await Promise.all(results.map(async (response) =>
      await response.json() as TransferRecord));
    const atomicCloseAvailable = first.sourceDocumentIdentity !== undefined;
    if (process.env.CLOUD_CHROME_TEST_REQUIRE_ATOMIC_MOVE === "1") {
      expect(atomicCloseAvailable).toBe(true);
    }
    expect(first).toMatchObject(atomicCloseAvailable
      ? { phase: "completed", result: { destinationReady: true, sourceClosed: true } }
      : { phase: "failed", result: { outcome: "partial", destinationReady: true,
          sourceRetained: true, sourceClosed: false } });
    expect(second).toEqual(first);
    expect((await submit({ ...body, url: new URL("/different", site.url).href })).status).toBe(409);
    const destinationPages = await pages(destination);
    expect(destinationPages).toHaveLength(2);
    expect(destinationPages.find((entry) => entry.pageId === first!.destinationTabId))
      .toMatchObject({ title: "Account B", url });
    expect((await pages(source!)).map((entry) => entry.pageId).includes("page-1"))
      .toBe(!atomicCloseAvailable);
    const durable = JSON.parse(await readFile(statePath, "utf8")) as { transfers: TransferRecord[] };
    expect(durable.transfers).toEqual([first!]);
    await plane.stop();
    plane = await createStandaloneControlPlaneAsync(config);
    const statusUrl = new URL("/transfers/http-move", plane.transfersUrl!);
    expect((await fetch(statusUrl)).status).toBe(401);
    const status = await fetch(statusUrl, { headers });
    expect(status.status).toBe(200);
    expect(await status.json()).toEqual(first);
    expect((await submit(body)).status).toBe(409);
  } finally {
    await plane?.stop();
    site.stop(true);
    await rm(root, { recursive: true, force: true });
  }
}, 75_000);
