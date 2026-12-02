import { expect, test } from "bun:test";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import {
  ContractErrorException,
  type CommandEnvelope,
  type PageSnapshot,
  type PageSummary
} from "../../packages/contracts/src";
import { CloudChromeClient, HttpCommandTransport, SpaceHandle } from "../../packages/sdk/src";
import { createStandaloneControlPlaneAsync, type StandaloneControlPlane } from "../../services/control-plane/src";

const browserBinary = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
const cliEntry = fileURLToPath(new URL("../../apps/cli/src/entry.ts", import.meta.url));
const exampleScript = fileURLToPath(new URL("../../examples/sdk-page-snapshot.ts", import.meta.url));

test.skipIf(browserBinary === undefined)(
  "real Chromium returns a bounded main-frame accessibility snapshot without control values",
  async () => {
    const root = await mkdtemp(join(tmpdir(), "cloud-chromium-accessibility-snapshot-"));
    const privateValue = "NEVER_RETURN_THIS_TEXT_INPUT_VALUE";
    const editedText = "PRIVATE_EDITABLE_FIXTURE_CONTENT";
    const childFrameText = "CHILD_FRAME_PRIVATE_MARKER";
    const otherTabText = "OTHER_TAB_PRIVATE_MARKER";
    const fixture = Bun.serve({
      hostname: "127.0.0.1",
      port: 0,
      fetch(request) {
        const path = new URL(request.url).pathname;
        if (path === "/other") {
          return new Response(`<title>Other tab</title><button>${otherTabText}</button>`, {
            headers: { "content-type": "text/html" }
          });
        }
        const longName = "L".repeat(300);
        const childHtml = `<button>${childFrameText}</button>`;
        return new Response(`<title>Snapshot fixture</title>
<button id="target" style="position:absolute;left:40px;top:50px;width:120px;height:40px">Click by coordinate</button>
<label for="secret">Credential label</label><input id="secret" value="${privateValue}">
<div contenteditable="true" aria-label="Editable note">${editedText}</div>
<button aria-label="${longName}">long label</button>
<iframe title="Isolated child frame" srcdoc="${childHtml.replaceAll('"', "&quot;")}"></iframe>`, {
          headers: { "content-type": "text/html" }
        });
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
      const opened = await space.goto(fixture.url.href);
      expect(opened.status).toBe("applied");
      const page = opened.result as PageSummary;
      const other = await space.createPage(new URL("/other", fixture.url).href);
      expect(other.status).toBe("applied");

      const receipt = await space.page(page.pageId, page.documentGeneration).snapshot();
      expect(receipt.status).toBe("applied");
      const result = receipt.result as PageSnapshot;
      expect(result.page).toMatchObject({
        pageId: page.pageId,
        spaceId: space.spaceId,
        runtimeGeneration: space.runtimeGeneration,
        documentGeneration: page.documentGeneration
      });
      expect(result.snapshot.nodes).toContainEqual(expect.objectContaining({
        role: "button",
        name: "Click by coordinate"
      }));
      expect(result.snapshot.nodes).toContainEqual(expect.objectContaining({
        role: "textbox",
        name: "Credential label"
      }));
      const longNameNode = result.snapshot.nodes.find(({ name }) => name?.startsWith("L"));
      expect(longNameNode?.name).toHaveLength(256);
      expect(result.snapshot.nodes.length).toBeLessThanOrEqual(200);
      expect(result.snapshot.nodes.every(({ depth }) => (depth ?? 0) <= 12)).toBe(true);
      const serialized = JSON.stringify(result);
      expect(serialized).not.toContain(privateValue);
      expect(serialized).not.toContain(editedText);
      expect(serialized).not.toContain(childFrameText);
      expect(serialized).not.toContain(otherTabText);
      expect(serialized).not.toContain("backendDOMNodeId");
      expect(serialized).not.toContain("ref");

      const taskReceipt = await space.createTask();
      expect(taskReceipt.status).toBe("applied");
      const taskId = (taskReceipt.result as { task: { id: string } }).task.id;
      expect((await space.task(taskId).bindPage("fixture", page.pageId)).status).toBe("applied");
      const cli = Bun.spawn([
        process.execPath, cliEntry, "run", "--space", space.spaceId,
        "--task", taskId, "--epoch", String(space.epoch),
        "--runtime-generation", String(space.runtimeGeneration), exampleScript
      ], {
        stdout: "pipe",
        stderr: "pipe",
        env: {
          PATH: process.env.PATH,
          CLOUD_CHROME_COMMAND_URL: server.commandUrl.href,
          CLOUD_CHROME_AUTH_TOKEN: server.authToken,
          CLOUD_CHROME_EXAMPLE_PAGE_ID: page.pageId,
          CLOUD_CHROME_EXAMPLE_DOCUMENT_GENERATION: String(page.documentGeneration)
        }
      });
      const cliTimeout = setTimeout(() => cli.kill(), 20_000);
      try {
        const [code, stdout, stderr] = await Promise.all([
          cli.exited,
          new Response(cli.stdout).text(),
          new Response(cli.stderr).text()
        ]);
        if (code !== 0) throw new Error("SDK example CLI failed: " + (stderr || stdout));
        const output = JSON.parse(stdout || stderr) as {
          status: string;
          value?: PageSnapshot;
        };
        expect(output.status).toBe("completed");
        expect(output.value?.page.pageId).toBe(page.pageId);
        expect(output.value?.snapshot.nodes).toContainEqual(expect.objectContaining({
          role: "button",
          name: "Click by coordinate"
        }));
        const cliValue = JSON.stringify(output.value);
        expect(cliValue).not.toContain(privateValue);
        expect(cliValue).not.toContain(editedText);
        expect(cliValue).not.toContain(childFrameText);
        expect(cliValue).not.toContain(otherTabText);
      } finally {
        clearTimeout(cliTimeout);
      }

      const snapshotCommand: CommandEnvelope = {
        protocolVersion: "v1",
        requestId: crypto.randomUUID(),
        spaceId: space.spaceId,
        pageId: page.pageId,
        expectedEpoch: space.epoch,
        expectedRuntimeGeneration: space.runtimeGeneration,
        expectedDocumentGeneration: page.documentGeneration,
        method: "page.snapshot",
        params: {},
        deadlineMs: Date.now() + 10_000
      };
      const runtime = server.runtime!;
      let beforeReadChecks = 0;
      await expect(runtime.apply(snapshotCommand, () => {
        beforeReadChecks += 1;
        throw new ContractErrorException("LEASE_STALE", "stale before fixture snapshot");
      })).rejects.toMatchObject({ code: "LEASE_STALE" });
      expect(beforeReadChecks).toBe(1);

      let afterReadChecks = 0;
      await expect(runtime.apply({ ...snapshotCommand, requestId: crypto.randomUUID() }, () => {
        afterReadChecks += 1;
        if (afterReadChecks === 2) {
          throw new ContractErrorException("LEASE_STALE", "stale after fixture snapshot");
        }
      })).rejects.toMatchObject({ code: "LEASE_STALE" });
      expect(afterReadChecks).toBe(2);

      await expect(runtime.apply({
        ...snapshotCommand,
        requestId: crypto.randomUUID(),
        expectedDocumentGeneration: page.documentGeneration - 1
      }, () => {})).rejects.toMatchObject({ code: "REF_STALE" });
    } finally {
      await server?.stop();
      await fixture.stop(true);
      await rm(root, { recursive: true, force: true });
    }
  },
  60_000
);
