import { expect, test } from "bun:test";
import { fileURLToPath } from "node:url";

const entry = fileURLToPath(new URL("../src/entry.ts", import.meta.url));

test("move CLI replays a completed transfer before observing the changed active tab", async () => {
  const token = "fixture-source-token";
  const transferId = "retry-after-source-close";
  const paths: string[] = [];
  let humanActivePageId = "page-human-2";
  const transfer = {
    transferId,
    sourceSpaceId: "local-space",
    sourcePageId: "page-original",
    sourceRuntimeGeneration: 4,
    sourceTabGeneration: 7,
    sourceDocumentIdentity: "browser-document-identity",
    destinationSpaceId: "guest-space",
    destinationRuntimeGeneration: 9,
    destinationTabId: "remote-page-3",
    destinationTabGeneration: 2,
    destinationUrl: "https://fixture.invalid/account",
    url: "https://fixture.invalid/account",
    phase: "completed",
    createdAtMs: 1,
    updatedAtMs: 2,
    actor: { subjectId: "owner", teamId: "team" }
  };
  const server = Bun.serve({
    hostname: "127.0.0.1", port: 0,
    async fetch(request) {
      const path = new URL(request.url).pathname;
      paths.push(path);
      if (request.headers.get("authorization") !== "Bearer " + token) {
        return Response.json({ errorCode: "NOT_AUTHORIZED" }, { status: 401 });
      }
      if (path === "/transfers/" + transferId && request.method === "GET") {
        return Response.json(transfer);
      }
      if (path === "/commands") {
        // If the retry incorrectly reselects a page, pages.list would now
        // choose this different human tab and the command would be visible.
        return Response.json({
          requestId: "unexpected-command", status: "applied",
          result: { pages: [{ pageId: humanActivePageId, active: true, lifecycleState: "open" }] }
        });
      }
      return Response.json({ errorCode: "NOT_FOUND" }, { status: 404 });
    }
  });
  try {
    const child = Bun.spawn([
      process.execPath, "--no-env-file", entry, "move",
      "--source-space", "local-space", "--source-epoch", "3",
      "--source-runtime-generation", "4", "--destination-space", "guest-space",
      "--destination-epoch", "5", "--destination-runtime-generation", "9",
      "--transfer-id", transferId
    ], {
      env: {
        ...process.env,
        CLOUD_CHROME_COMMAND_URL: new URL("/commands", server.url).href,
        CLOUD_CHROME_AUTH_TOKEN: token,
        CLOUD_CHROME_PRODUCT_SESSION_PATH: undefined,
        CLOUD_CHROME_PRODUCT_SESSION_STORE: undefined
      }, stdout: "pipe", stderr: "pipe"
    });
    const [exitCode, stdout, stderr] = await Promise.all([
      child.exited, new Response(child.stdout).text(), new Response(child.stderr).text()
    ]);
    expect({ exitCode, stderr }).toEqual({ exitCode: 0, stderr: "" });
    expect(JSON.parse(stdout)).toMatchObject({
      status: "completed", transferId,
      result: { transferId, phase: "completed", sourcePageId: "page-original" }
    });
    expect(paths).toEqual(["/transfers/" + transferId]);
  } finally {
    server.stop(true);
  }
});

test("move CLI fails closed when the browser selected tab changes during source inspection", async () => {
  const token = "fixture-source-token";
  const transferId = "move-after-human-tab-switch";
  const selectedIds: string[] = [];
  let listCount = 0;
  let transferPosted = false;
  const server = Bun.serve({
    hostname: "127.0.0.1", port: 0,
    async fetch(request) {
      const path = new URL(request.url).pathname;
      if (request.headers.get("authorization") !== "Bearer " + token) {
        return Response.json({ errorCode: "NOT_AUTHORIZED" }, { status: 401 });
      }
      if (path === "/transfers/" + transferId && request.method === "GET") {
        return Response.json({ errorCode: "NOT_FOUND" }, { status: 404 });
      }
      if (path === "/commands") {
        const command = await request.json() as { requestId: string };
        listCount += 1;
        const activeId = listCount === 1 ? "page-original" : "page-selected-by-user";
        selectedIds.push(activeId);
        return Response.json({
          requestId: command.requestId, status: "applied", epoch: 3, runtimeGeneration: 4,
          result: { pages: [
            { pageId: "page-original", url: "https://source.invalid/one", active: activeId === "page-original", lifecycleState: "open", transferGeneration: 7 },
            { pageId: "page-selected-by-user", url: "https://source.invalid/two", active: activeId === "page-selected-by-user", lifecycleState: "open", transferGeneration: 3 }
          ] }
        });
      }
      if (path === "/transfers" && request.method === "POST") {
        transferPosted = true;
        return Response.json({ transferId, phase: "requested" }, { status: 201 });
      }
      return Response.json({ errorCode: "NOT_FOUND" }, { status: 404 });
    }
  });
  try {
    const child = Bun.spawn([
      process.execPath, "--no-env-file", entry, "move",
      "--source-space", "local-space", "--source-epoch", "3",
      "--source-runtime-generation", "4", "--destination-space", "guest-space",
      "--destination-epoch", "5", "--destination-runtime-generation", "9",
      "--transfer-id", transferId
    ], {
      env: {
        ...process.env,
        CLOUD_CHROME_COMMAND_URL: new URL("/commands", server.url).href,
        CLOUD_CHROME_AUTH_TOKEN: token,
        CLOUD_CHROME_PRODUCT_SESSION_PATH: undefined,
        CLOUD_CHROME_PRODUCT_SESSION_STORE: undefined
      }, stdout: "pipe", stderr: "pipe"
    });
    const [exitCode, stdout, stderr] = await Promise.all([
      child.exited, new Response(child.stdout).text(), new Response(child.stderr).text()
    ]);
    expect({ exitCode, stdout, stderr, selectedIds, transferPosted }).toEqual({
      exitCode: 2, stdout: "", stderr: expect.stringContaining("source_tab_selection_changed"),
      selectedIds: ["page-original", "page-selected-by-user"], transferPosted: false
    });
    expect(stderr).toContain("source_tab_selection_changed");
  } finally {
    server.stop(true);
  }
});
