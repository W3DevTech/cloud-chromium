import { describe, expect, test } from "bun:test";
import type { CommandEnvelope, Receipt } from "@cloud-chrome/contracts";
import {
  CloudChromeClient,
  createCommand,
  SpaceHandle,
  TaskHandle,
  type CommandDispatchOptions
} from "../src";

class RecordingTransport {
  readonly commands: CommandEnvelope[] = [];

  async send<TParams>(
    command: CommandEnvelope<TParams>,
    _options?: CommandDispatchOptions
  ): Promise<Receipt> {
    this.commands.push(command);
    return {
      requestId: command.requestId,
      status: "applied",
      runtimeGeneration: command.expectedRuntimeGeneration
    };
  }
}

describe("SDK Space, Task, and Page handles", () => {
  test("binds every action to Space, Task, Page, and generations", async () => {
    const transport = new RecordingTransport();
    const client = new CloudChromeClient(transport);
    const space = new SpaceHandle(client, "space-a", 4, 9);
    const task = space.task("task-a");
    const page = task.page("page-a", 12);

    await task.adopt("page-a", true);
    await page.snapshot();
    await page.click("role:button[name=Continue]");
    await page.fill("css:#email", "user@example.test");
    await page.keyPress("Enter");
    await page.mouseClick(20, 30);
    await page.evaluate("document.title", []);
    await page.waitFor("text=Done", { timeoutMs: 2_000 });
    await page.acceptDialog("dialog-1", "approved");
    await page.dismissDialog("dialog-2");
    await page.setFileChooserFiles("chooser-1", {
      grantId: "upload-grant",
      direction: "upload"
    });
    await page.saveDownload("download-1", {
      grantId: "download-grant",
      direction: "download"
    });
    await page.cancelDownload("download-2");
    await task.handOff("human-a");
    await task.finish(["page-a"]);

    expect(transport.commands.map((command) => command.method)).toEqual([
      "task.page.adopt",
      "page.snapshot",
      "page.click",
      "page.fill",
      "page.key_press",
      "page.mouse_click",
      "page.evaluate",
      "page.wait_for",
      "page.dialog.accept",
      "page.dialog.dismiss",
      "page.file_chooser.set_files",
      "page.download.save",
      "page.download.cancel",
      "task.hand_off",
      "task.finish"
    ]);
    for (const command of transport.commands) {
      expect(command.spaceId).toBe("space-a");
      expect(command.taskId).toBe("task-a");
      expect(command.expectedEpoch).toBe(4);
      expect(command.expectedRuntimeGeneration).toBe(9);
      expect(command.pageId === undefined || command.pageId === "page-a").toBe(true);
      expect(command.deadlineMs).toBeGreaterThan(Date.now());
    }
    expect(transport.commands[1]?.expectedDocumentGeneration).toBe(12);
    expect(transport.commands[0]?.pageId).toBeUndefined();
  });

  test("supports explicit document-generation refresh and cancellation", async () => {
    const transport = new RecordingTransport();
    const client = new CloudChromeClient(transport);
    const page = new TaskHandle(client, "space-a", 1, 2, "task-a").page("page-a");
    const refreshed = page.withDocumentGeneration(3);

    await refreshed.goto("https://example.test");
    const controller = new AbortController();
    controller.abort();
    const cancelled = await refreshed.click("css:#submit", { signal: controller.signal });

    expect(cancelled.status).toBe("cancelled");
    expect(transport.commands).toHaveLength(1);
    expect(transport.commands[0]?.expectedDocumentGeneration).toBe(3);
  });

  test("exposes page lifecycle operations and scopes every page action", async () => {
    const transport = new RecordingTransport();
    const space = new SpaceHandle(new CloudChromeClient(transport), "space-a", 4, 9);

    await space.goto("https://one.test");
    await space.listPages();
    await space.createPage("https://two.test");
    await space.activatePage("page-2");
    await space.page("page-2").screenshot();
    await space.closePage("page-2");

    expect(transport.commands.map((command) => [command.method, command.pageId])).toEqual([
      ["page.goto", "page-1"],
      ["pages.list", undefined],
      ["pages.create", undefined],
      ["page.activate", "page-2"],
      ["page.screenshot", "page-2"],
      ["page.close", "page-2"]
    ]);
    expect(transport.commands[0]?.expectedDocumentGeneration).toBeUndefined();
    for (const command of transport.commands) {
      expect(command.spaceId).toBe("space-a");
      expect(command.expectedEpoch).toBe(4);
      expect(command.expectedRuntimeGeneration).toBe(9);
    }

    const customSpace = new SpaceHandle(
      new CloudChromeClient(transport),
      "space-custom",
      7,
      11,
      "initial-custom-page"
    );
    await customSpace.goto("https://custom.test");
    expect(transport.commands.at(-1)?.pageId).toBe("initial-custom-page");
  });

  test("rejects invalid command scope and unsupported selectors locally", () => {
    expect(() => createCommand({
      spaceId: "",
      expectedEpoch: 1,
      expectedRuntimeGeneration: 1
    }, "page.goto", { url: "https://example.test" })).toThrow();
    expect(() => createCommand({
      spaceId: "space-a",
      expectedEpoch: -1,
      expectedRuntimeGeneration: 1
    }, "page.goto", { url: "https://example.test" })).toThrow();

    const page = new TaskHandle(new CloudChromeClient(new RecordingTransport()), "space-a", 1, 1, "task-a")
      .page("page-a");
    expect(() => page.click("#submit")).toThrow();
  });

  test("returns an unknown outcome when an in-flight transport ignores abort", async () => {
    const client = new CloudChromeClient({
      send: async () => new Promise<Receipt>(() => undefined)
    });
    const command = createCommand({
      spaceId: "space-a",
      expectedEpoch: 1,
      expectedRuntimeGeneration: 1
    }, "page.goto", { url: "https://example.test" });
    const controller = new AbortController();
    const pending = client.dispatch(command, { signal: controller.signal });
    controller.abort();

    await expect(pending).resolves.toMatchObject({
      status: "unknown",
      errorCode: "OUTCOME_UNKNOWN"
    });
  });
});
