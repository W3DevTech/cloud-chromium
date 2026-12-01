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
    fetch(request) {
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
