import { expect, test } from "bun:test";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import type {
  BrowserEvent,
  BrowserEventPayloadMap,
  BrowserEventType,
  PageSummary
} from "../../packages/contracts/src";
import {
  CloudChromeClient,
  EventCursorConsumer,
  HttpCommandTransport,
  SpaceHandle
} from "../../packages/sdk/src";
import {
  createStandaloneControlPlaneAsync,
  type StandaloneControlPlane
} from "../../services/control-plane/src";

const browserBinary = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;

test.skipIf(browserBinary === undefined)(
  "real Chromium external popup closure and modal events stay scoped and replies unblock actions",
  async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chromium-popup-dialog-fixture-"));
    let releasePendingNavigation!: () => void;
    let markPendingNavigation!: () => void;
    const pendingNavigation = new Promise<void>((resolve) => {
      markPendingNavigation = resolve;
    });
    const pendingNavigationResponse = new Promise<void>((resolve) => {
      releasePendingNavigation = resolve;
    });
    let closePopupRequested = false;
    const fixture = Bun.serve({
      hostname: "127.0.0.1",
      port: 0,
      async fetch(request) {
        const path = new URL(request.url).pathname;
        if (path === "/close-popup-now") {
          return new Response(closePopupRequested ? "yes" : "no");
        }
        if (path === "/pending-navigation") {
          markPendingNavigation();
          await pendingNavigationResponse;
          return new Response("<title>Late navigation response</title>");
        }
        const markup = path === "/popup" ? "<title>Popup fixture</title><p>original popup document</p>" : `
<title>Source fixture</title>
<button id="popup" onclick="window.popup = window.open('/popup', 'test-popup')">Open popup</button>
<button id="alert" onclick="alert('Fixture alert'); document.title = 'Alert accepted'">Alert</button>
<button id="confirm" onclick="document.title = confirm('Fixture confirm') ? 'Yes' : 'No'">Confirm</button>
<button id="prompt" onclick="document.title = prompt('Fixture prompt', 'initial')">Prompt</button>
<script>setInterval(async () => {
  if (await fetch('/close-popup-now').then((response) => response.text()) === 'yes') {
    window.popup?.close();
  }
}, 25)</script>`;
        return new Response(markup, { headers: { "content-type": "text/html" } });
      }
    });
    let server: StandaloneControlPlane | undefined;
    try {
      server = await createStandaloneControlPlaneAsync({
        authToken: crypto.randomUUID(),
        hostname: "127.0.0.1",
        port: 0,
        runtime: "chromium",
        chromeBinary: browserBinary!,
        userDataRoot: join(root, "profiles"),
        noSandbox: true
      });
      const client = new CloudChromeClient(new HttpCommandTransport({
        endpoint: server.commandUrl.href,
        fetch: (url, init) => fetch(url, { ...init, headers: {
          ...init.headers, authorization: "Bearer " + server!.authToken
        } })
      }));
      const space = new SpaceHandle(client, server.spaceId, server.epoch, server.runtimeGeneration);
      const initial = await space.goto(fixture.url.href);
      expect(initial.status).toBe("applied");
      const source = (await pages(space))[0];
      const page = space.page(source.pageId, source.documentGeneration);
      const events = space.browserEvents();
      const cursor = new EventCursorConsumer<BrowserEventPayloadMap[BrowserEventType]>();
      expect((await cursor.consume(events)).status).toBe("ok");
      expect(cursor.currentCursor).toBe(0);

      const popClick = page.click("css:#popup");
      const popup = await nextEvent("popup.opened", cursor, space);
      expect((await popClick).status).toBe("applied");
      expect(popup).toMatchObject({
        spaceId: space.spaceId,
        runtimeGeneration: space.runtimeGeneration,
        payload: { pageId: source.pageId, openerPageId: source.pageId,
          documentGeneration: source.documentGeneration }
      });
      const popupPage = (await pages(space)).find(({ pageId }) => pageId === popup.payload.popupPageId);
      expect(popupPage?.pageId).toBeDefined();
      expect(popupPage?.pageId).not.toBe(source.pageId);
      expect(popupPage?.url).toBe(new URL("/popup", fixture.url).href);
      expect((await pages(space))).toHaveLength(2);

      const originalPopup = popupPage!;
      const navigatingPopup = space.page(originalPopup.pageId, originalPopup.documentGeneration);
      const popupNavigation = navigatingPopup.goto(new URL("/pending-navigation", fixture.url).href);
      await Promise.race([
        pendingNavigation,
        Bun.sleep(3_000).then(() => { throw new Error("Popup navigation did not reach the held response"); })
      ]);
      const closeRequestedAt = Date.now();
      closePopupRequested = true;
      const closeReceipt = await Promise.race([
        popupNavigation,
        Bun.sleep(3_000).then(() => { throw new Error("Navigation receipt did not settle after popup close"); })
      ]);
      expect(Date.now() - closeRequestedAt).toBeLessThan(2_000);
      expect(closeReceipt).toMatchObject({ status: "failed", errorCode: "REF_STALE" });
      releasePendingNavigation();
      await Bun.sleep(150);
      const afterExternalClose = await pages(space);
      expect(afterExternalClose.map(({ pageId }) => pageId)).toEqual([source.pageId]);
      expect(afterExternalClose[0]).toMatchObject({
        url: fixture.url.href,
        documentGeneration: source.documentGeneration
      });

      const created = await command(server.spacesUrl!, server.authToken, {});
      const { spaceId: outsiderId } = await created.json() as { spaceId: string };
      const opened = await command(
        new URL("/spaces/" + outsiderId + "/runtime", server.commandUrl), server.authToken, { action: "open" }
      );
      expect(opened.ok).toBe(true);
      const outsiderScope = await opened.json() as { runtimeGeneration: number; lease: { epoch: number } };
      const outsider = new SpaceHandle(
        client, outsiderId, outsiderScope.lease.epoch, outsiderScope.runtimeGeneration
      );

      // Runtime.evaluate blocks on the modal. The same handle must still be
      // able to reply after reading the scoped browser event from another lane.
      const alertAction = page.evaluate("alert('Fixture alert'); document.title = 'Alert accepted'");
      const alert = await nextEvent("dialog.opened", cursor, space);
      expect(alert.payload).toMatchObject({ kind: "alert", pageId: source.pageId, message: "Fixture alert" });
      const observer = await outsider.browserEvents().replay(0);
      expect(observer).toMatchObject({ status: "ok", events: [] });
      expect(await outsider.page("page-1").acceptDialog(alert.payload.dialogId))
        .toMatchObject({ status: "failed", errorCode: "REF_STALE" });
      const stale = space.page(source.pageId, source.documentGeneration - 1);
      expect(await stale.acceptDialog(alert.payload.dialogId))
        .toMatchObject({ status: "failed", errorCode: "REF_STALE" });
      expect((await page.acceptDialog(alert.payload.dialogId)).status).toBe("applied");
      expect((await alertAction).status).toBe("applied");
      const alertClosed = await nextEvent("dialog.closed", cursor, space);
      expect(alertClosed.payload).toMatchObject({ action: "accept", dialogId: alert.payload.dialogId });
      expect(await page.acceptDialog(alert.payload.dialogId))
        .toMatchObject({ status: "failed", errorCode: "REF_STALE" });
      expect((await pages(space)).find(({ pageId }) => pageId === source.pageId)?.title).toBe("Alert accepted");

      const confirmAction = page.evaluate("document.title = confirm('Fixture confirm') ? 'Yes' : 'No'");
      const confirm = await nextEvent("dialog.opened", cursor, space);
      expect(confirm.payload.kind).toBe("confirm");
      expect((await page.dismissDialog(confirm.payload.dialogId)).status).toBe("applied");
      expect((await confirmAction).status).toBe("applied");
      const confirmClosed = await nextEvent("dialog.closed", cursor, space);
      expect(confirmClosed.payload).toMatchObject({ action: "dismiss", dialogId: confirm.payload.dialogId });
      expect((await pages(space)).find(({ pageId }) => pageId === source.pageId)?.title).toBe("No");

      const promptAction = page.evaluate("document.title = prompt('Fixture prompt', 'initial')");
      const prompt = await nextEvent("dialog.opened", cursor, space);
      expect(prompt.payload).toMatchObject({ kind: "prompt", message: "Fixture prompt", defaultValue: "initial" });
      expect((await page.acceptDialog(prompt.payload.dialogId, "submitted")).status).toBe("applied");
      expect((await promptAction).status).toBe("applied");
      const promptClosed = await nextEvent("dialog.closed", cursor, space);
      expect(promptClosed.payload).toMatchObject({ action: "accept", dialogId: prompt.payload.dialogId });
      expect(promptClosed.payload.promptText).toBeUndefined();
      expect((await pages(space)).find(({ pageId }) => pageId === source.pageId)?.title).toBe("submitted");

      const stopped = await command(
        new URL("/spaces/" + space.spaceId + "/runtime", server.commandUrl), server.authToken, { action: "stop" }
      );
      expect(stopped.ok).toBe(true);
      await expect(events.replay(cursor.currentCursor)).rejects.toMatchObject({ code: "RUNTIME_REPLACED" });
    } finally {
      releasePendingNavigation();
      await server?.stop();
      await fixture.stop(true);
      await rm(root, { recursive: true, force: true });
    }
  },
  75_000
);

async function pages(space: SpaceHandle): Promise<PageSummary[]> {
  const receipt = await space.listPages();
  expect(receipt.status).toBe("applied");
  return (receipt.result as { pages: PageSummary[] }).pages;
}

async function nextEvent<TType extends BrowserEventType>(
  type: TType,
  cursor: EventCursorConsumer<BrowserEventPayloadMap[BrowserEventType]>,
  space: SpaceHandle
): Promise<BrowserEvent<TType>> {
  const source = space.browserEvents();
  for (let retry = 0; retry < 100; retry += 1) {
    const replay = await cursor.consume(source);
    if (replay.status !== "ok") {
      throw new Error("Fixture browser event cursor requires resync");
    }
    const event = replay.events.find((value) => value.type === type);
    if (event !== undefined) {
      return event as BrowserEvent<TType>;
    }
    await Bun.sleep(30);
  }
  throw new Error("Timed out waiting for " + type);
}

function command(url: URL, token: string, body: object): Promise<Response> {
  return fetch(url, {
    method: "POST",
    headers: { authorization: "Bearer " + token, "content-type": "application/json" },
    body: JSON.stringify(body)
  });
}
