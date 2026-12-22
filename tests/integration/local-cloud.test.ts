import { expect, test } from "bun:test";
import type { Receipt } from "@cloud-chrome/contracts";
import { startLocalCloud } from "../fixtures/local-cloud";

const chromeBinary = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;

test.skipIf(!chromeBinary)("an install gets a worker from the local cloud and opens a page", async () => {
  const site = Bun.serve({
    hostname: "127.0.0.1", port: 0,
    fetch: () => new Response("<title>local page</title>", { headers: { "content-type": "text/html" } })
  });
  const cloud = await startLocalCloud({ chromeBinary: chromeBinary! });
  try {
    const registered = await (await fetch(cloud.origin + "/api/installs", { method: "POST" })).json() as {
      installToken: string;
    };
    const authorization = "Bearer " + registered.installToken;
    const sandbox = async () => {
      const response = await fetch(cloud.origin + "/api/sandbox", { method: "POST", headers: { authorization } });
      const text = await response.text();
      return { status: response.status, body: text.startsWith("{") ? JSON.parse(text) : text };
    };
    const running = async () => {
      const deadline = Date.now() + 60_000;
      for (;;) {
        const reply = await sandbox();
        if (reply.body.state === "running") return reply.body as { workerOrigin: string };
        if (Date.now() > deadline) throw new Error("never ran: " + JSON.stringify(reply));
        await Bun.sleep(200);
      }
    };
    let { workerOrigin } = await running();

    const worker = async (path: string, body?: unknown) => await (await fetch(workerOrigin + path, {
      method: body === undefined ? "GET" : "POST",
      headers: { authorization, "content-type": "application/json" },
      ...(body === undefined ? {} : { body: JSON.stringify(body) })
    })).json() as any;
    interface Space {
      id: string; isDefault?: boolean; location: string; runtimeGeneration: number;
      lease: { epoch: number; heldByYou: boolean };
    }
    const defaultSpace = async () => {
      const spaces = await worker("/product/spaces") as Space[];
      expect(spaces.filter((space) => space.isDefault)).toHaveLength(1);
      return spaces.find((space) => space.isDefault)!;
    };
    let space = await defaultSpace();
    expect(space).toMatchObject({ location: "cloud", lease: { heldByYou: true } });
    await worker("/product/runtime", { spaceId: space.id, action: "open" });
    const command = async (path: string, method: string, params: unknown, pageId?: string) => await worker(path, {
      protocolVersion: "v1", requestId: crypto.randomUUID(), spaceId: space.id, method, params,
      ...(pageId === undefined ? {} : { pageId }),
      expectedEpoch: space.lease.epoch, expectedRuntimeGeneration: space.runtimeGeneration,
      deadlineMs: Date.now() + 20_000
    }) as Receipt;
    const created = await command("/product/commands", "pages.create", { url: site.url.href });
    expect(created.status).toBe("applied");
    const pageId = (created.result as { page: { pageId: string } }).page.pageId;
    const state = await command("/viewer/command", "page.viewer_state", {}, pageId);
    expect(state.result).toMatchObject({ viewerProtocol: 2, canControl: true });
    const ticket = await fetch(workerOrigin + "/viewer/session", {
      method: "POST",
      headers: { authorization, "content-type": "application/json" },
      body: JSON.stringify({
        protocolVersion: "v1", requestId: crypto.randomUUID(), spaceId: space.id, pageId, method: "page.stream",
        params: { frameProtocol: "document-jpeg-v1" }, expectedEpoch: space.lease.epoch,
        expectedRuntimeGeneration: space.runtimeGeneration, deadlineMs: Date.now() + 10_000
      })
    });
    expect(ticket.status).toBe(201);

    // The switches.
    await cloud.set({ fail: { status: 502, count: 1 } });
    expect(await sandbox()).toEqual({ status: 502, body: "Bad gateway" });
    await cloud.set({ busy: 1 });
    expect(await sandbox()).toMatchObject({ status: 503, body: { state: "busy" } });
    await cloud.set({ drop: 1 });
    await expect(sandbox()).rejects.toThrow();
    await cloud.set({ slowMs: 700 });
    const started = Date.now();
    await sandbox();
    expect(Date.now() - started).toBeGreaterThanOrEqual(700);
    await cloud.set({ slowMs: 0, unreachable: true });
    await expect(sandbox()).rejects.toThrow();
    const reachable = await fetch(cloud.controlUrl + "/switches", { method: "POST", body: '{"unreachable":false}' });
    expect(reachable.status).toBe(200);
    expect((await sandbox()).status).toBe(200);

    // Asleep: the sandbox takes a while to come back, with the page still there.
    await cloud.sleep();
    await cloud.set({ asleepMs: 2_000 });
    expect((await sandbox()).body).toMatchObject({ state: "starting" });
    const asleep = Date.now();
    ({ workerOrigin } = await running());
    expect(Date.now() - asleep).toBeGreaterThanOrEqual(1_800);
    space = await defaultSpace();
    await worker("/product/runtime", { spaceId: space.id, action: "open" });
    space = await defaultSpace();
    const restored = await command("/viewer/command", "page.viewer_state", {}, pageId);
    expect(restored.result).toMatchObject({ viewerProtocol: 2, url: site.url.href });
  } finally {
    await cloud.stop();
    await site.stop(true);
  }
}, 120_000);
