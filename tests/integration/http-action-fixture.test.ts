import { describe, expect, test } from "bun:test";
import {
  BrowserEventWaitRegistry,
  CloudChromeClient,
  HttpCommandTransport,
  TaskHandle
} from "../../packages/sdk/src";
import {
  BunCommandServer,
  FileGrantService,
  HttpCommandEndpoint,
  InMemoryStore,
  LeaseService,
  LocalCommandTransport,
  LocalNativeFixture,
  SpaceAuthorizationService,
  SpaceRegistry,
  TaskRegistry
} from "../../services/control-plane/src";

describe("SDK browser-owned action fixture over local HTTP", () => {
  test("routes popup/dialog/file chooser/download flows with Space-scoped grants", async () => {
    const nowMs = Date.now();
    const spaces = new SpaceRegistry();
    const space = spaces.create({
      id: "space-action-fixture",
      teamId: "team-action",
      ownerId: "owner-action",
      profileRef: "profile-action",
      location: "local"
    });
    const authorization = new SpaceAuthorizationService(spaces);
    authorization.grantOwner(space, nowMs);
    const leases = new LeaseService(new InMemoryStore(), authorization);
    const lease = leases.grant({
      spaceId: space.id,
      principalId: space.ownerId,
      holder: "human",
      runtimeGeneration: space.runtimeGeneration,
      nowMs,
      ttlMs: 60_000
    }, { subjectId: space.ownerId, teamId: space.teamId });
    const tasks = new TaskRegistry(new InMemoryStore());
    const task = tasks.create({ spaceId: space.id, createdBy: space.ownerId });
    tasks.bindPage(space.id, task.id, "home", "page-1", true);

    const fileGrants = new FileGrantService();
    const uploadGrant = fileGrants.issue({
      grantId: "upload-action",
      spaceId: space.id,
      principalId: space.ownerId,
      direction: "upload",
      nowMs,
      ttlMs: 60_000
    });
    const downloadGrant = fileGrants.issue({
      grantId: "download-action",
      spaceId: space.id,
      principalId: space.ownerId,
      direction: "download",
      nowMs,
      ttlMs: 60_000
    });
    const foreignGrant = fileGrants.issue({
      grantId: "foreign-upload",
      spaceId: "another-space",
      principalId: space.ownerId,
      direction: "upload",
      nowMs,
      ttlMs: 60_000
    });

    const nativeFixture = new LocalNativeFixture(() => nowMs);
    nativeFixture.seedPage({
      spaceId: space.id,
      pageId: "page-1",
      clickEffects: [
        { selector: "text:Open popup", effect: { type: "popup", url: "https://popup.test" } },
        { selector: "text:Ask", effect: { type: "dialog", dialogId: "dialog-1", kind: "confirm", message: "Continue?" } },
        { selector: "text:Choose", effect: { type: "file_chooser", chooserId: "chooser-1", multiple: false } },
        { selector: "text:Download", effect: { type: "download", downloadId: "download-1", suggestedFilename: "report.txt", totalBytes: 12 } }
      ]
    });
    const waits = new BrowserEventWaitRegistry();
    const unsubscribe = nativeFixture.subscribe((event) => waits.publish(event));
    const localTransport = new LocalCommandTransport(
      leases,
      { subjectId: space.ownerId, teamId: space.teamId },
      { tasks, fileGrants, nativeFixture, nowMs: () => nowMs }
    );
    const server = new BunCommandServer(
      new HttpCommandEndpoint(localTransport),
      { port: 0 }
    ).start();

    try {
      const client = new CloudChromeClient(new HttpCommandTransport(server.url.toString()));
      const page = new TaskHandle(
        client,
        space.id,
        lease.epoch,
        lease.runtimeGeneration,
        task.id
      ).page("page-1");

      const popup = waits.armPopup("page-1");
      const popupReceipt = await page.click("text:Open popup");
      expect(popupReceipt).toMatchObject({ status: "applied", eventCursor: 1 });
      await expect(popup.promise).resolves.toMatchObject({
        type: "popup.opened",
        payload: { openerPageId: "page-1", url: "https://popup.test" }
      });

      const dialog = waits.armDialog("page-1");
      expect((await page.click("text:Ask")).status).toBe("applied");
      await expect(dialog.promise).resolves.toMatchObject({ payload: { dialogId: "dialog-1" } });
      const closed = waits.arm("dialog.closed", "page-1");
      expect((await page.acceptDialog("dialog-1")).status).toBe("applied");
      await expect(closed.promise).resolves.toMatchObject({ payload: { action: "accept" } });

      const chooser = waits.armFileChooser("page-1");
      expect((await page.click("text:Choose")).status).toBe("applied");
      await expect(chooser.promise).resolves.toMatchObject({ payload: { chooserId: "chooser-1" } });
      expect((await page.setFileChooserFiles("chooser-1", uploadGrant)).status).toBe("applied");

      const started = waits.armDownloadStarted("page-1");
      expect((await page.click("text:Download")).status).toBe("applied");
      await expect(started.promise).resolves.toMatchObject({ payload: { downloadId: "download-1" } });
      const completed = waits.armDownloadCompleted("page-1");
      const saved = await page.saveDownload("download-1", downloadGrant);
      expect(saved).toMatchObject({ status: "applied", eventCursor: 6 });
      await expect(completed.promise).resolves.toMatchObject({
        payload: { artifactId: "artifact-2", bytes: 12 }
      });

      expect((await page.setFileChooserFiles("not-open", foreignGrant))).toMatchObject({
        status: "failed",
        errorCode: "NOT_AUTHORIZED"
      });
      expect((await page.goto("https://next.test")).status).toBe("applied");
      expect((await page.click("text:Download"))).toMatchObject({
        status: "failed",
        errorCode: "REF_STALE"
      });
      expect(nativeFixture.page(space.id, "page-1")).toMatchObject({
        savedDownloadIds: ["download-1"],
        uploadedFileGrantIds: ["upload-action"],
        documentGeneration: 1
      });
    } finally {
      unsubscribe();
      await server.stop();
    }
  });
});
