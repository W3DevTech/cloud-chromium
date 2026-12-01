import { expect, test } from "bun:test";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { createCommand } from "../../packages/sdk/src";
import {
  InMemoryStore,
  createStandaloneControlPlaneAsync,
  LeaseService,
  LocalCommandTransport,
  SpaceAuthorizationService,
  SpaceRegistry
} from "../../services/control-plane/src";

test("viewer file actions require human control without changing SDK file authority", async () => {
  const spaces = new SpaceRegistry();
  const space = spaces.create({
    id: "viewer-file-space", teamId: "fixture-team", ownerId: "fixture-owner",
    profileRef: "viewer-file-profile", location: "local"
  });
  const actor = { subjectId: space.ownerId, teamId: space.teamId };
  const authorization = new SpaceAuthorizationService(spaces);
  authorization.grantOwner(space, Date.now());
  const leases = new LeaseService(new InMemoryStore(), authorization);
  const lease = leases.grant({
    spaceId: space.id, principalId: actor.subjectId, holder: "agent",
    runtimeGeneration: space.runtimeGeneration, nowMs: Date.now(), ttlMs: 60_000
  }, actor);
  const methods: string[] = [];
  const transport = new LocalCommandTransport(leases, actor, {
    nativeRuntime: {
      async apply(command, fence) {
        fence?.();
        methods.push(command.method);
        return {};
      }
    }
  });
  const scope = {
    spaceId: space.id,
    pageId: "page-1",
    expectedEpoch: lease.epoch,
    expectedRuntimeGeneration: space.runtimeGeneration,
    expectedDocumentGeneration: 0
  };
  for (const method of ["page.viewer_file_upload", "page.viewer_file_download"]) {
    expect(await transport.send(createCommand(scope, method, {})))
      .toMatchObject({ status: "failed", errorCode: "NOT_AUTHORIZED" });
  }
  for (const method of ["page.file_upload", "page.file_download"]) {
    expect(await transport.send(createCommand(scope, method, {}))).toMatchObject({ status: "applied" });
  }
  expect(methods).toEqual(["page.file_upload", "page.file_download"]);
});

const browserBinary = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;

test.skipIf(browserBinary === undefined)(
  "point-selected viewer files use the current browser surface and keep downloads out of replay cache",
  async () => {
    const root = await mkdtemp(join(tmpdir(), "viewer-file-command-fixture-"));
    const bytes = new Uint8Array([12, 88, 123, 0, 255]);
    let uploaded: Uint8Array | undefined;
    let downloadRequests = 0;
    const fixture = Bun.serve({
      hostname: "127.0.0.1", port: 0,
      async fetch(request) {
        const path = new URL(request.url).pathname;
        if (request.method === "POST") {
          uploaded = new Uint8Array(await request.arrayBuffer());
          return new Response("uploaded");
        }
        if (path === "/file") {
          downloadRequests += 1;
          return new Response(bytes);
        }
        return new Response(`<input type="file" style="position:absolute;top:20px;left:20px"
onchange="fetch('/upload',{method:'POST',body:this.files[0]})">
<a download="viewer.bin" href="/file" style="position:absolute;top:100px;left:20px">Ready</a>`, {
          headers: { "content-type": "text/html" }
        });
      }
    });
    let server: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>> | undefined;
    try {
      server = await createStandaloneControlPlaneAsync({
        runtime: "chromium", authToken: crypto.randomUUID(), hostname: "127.0.0.1", port: 0,
        chromeBinary: browserBinary!, userDataRoot: join(root, "profiles"), noSandbox: true
      });
      const scope = {
        spaceId: server.spaceId, pageId: server.pageId, expectedEpoch: server.epoch,
        expectedRuntimeGeneration: server.runtimeGeneration
      };
      const commandEndpoint = server.commandUrl;
      const viewerEndpoint = new URL("/viewer/command", commandEndpoint);
      const authToken = server.authToken;
      const post = async (url: URL, command: object) => {
        const response = await fetch(url, {
          method: "POST",
          headers: {
            authorization: "Bearer " + authToken, "content-type": "application/json",
            ...(url === viewerEndpoint ? { origin: "chrome://cloud-chrome-remote" } : {})
          },
          body: JSON.stringify(command)
        });
        expect(response.ok).toBe(true);
        return await response.json() as { status: string; errorCode?: string; result?: unknown };
      };
      expect((await post(commandEndpoint, createCommand(scope, "page.goto", { url: fixture.url.href })))
        .status).toBe("applied");
      const metadata = await post(viewerEndpoint, createCommand(scope, "page.viewer_state", {}));
      expect(metadata.status).toBe("applied");
      const surface = metadata.result as {
        documentGeneration: number; surfaceRevision: number; viewportWidth: number; viewportHeight: number
      };
      const context = { ...scope, expectedDocumentGeneration: surface.documentGeneration };
      const upload = {
        surfaceRevision: surface.surfaceRevision,
        x: 55 / surface.viewportWidth,
        y: 30 / surface.viewportHeight,
        fileName: "viewer.bin",
        contentBase64: Buffer.from(bytes).toString("base64")
      };
      const stale = await post(viewerEndpoint, createCommand(context, "page.viewer_file_upload", {
        ...upload, surfaceRevision: surface.surfaceRevision + 1
      }));
      expect(stale).toMatchObject({ status: "failed", errorCode: "REF_STALE" });
      expect(uploaded).toBeUndefined();
      expect((await post(viewerEndpoint, createCommand(context, "page.viewer_file_upload", upload)))
        .status).toBe("applied");
      for (let pending = 0; uploaded === undefined && pending < 50; pending += 1) {
        await Bun.sleep(20);
      }
      expect(uploaded).toEqual(bytes);

      const request = createCommand(context, "page.viewer_file_download", {
        x: 32 / surface.viewportWidth,
        y: 106 / surface.viewportHeight,
        surfaceRevision: surface.surfaceRevision
      });
      expect(await post(viewerEndpoint, request)).toMatchObject({
        status: "applied",
        result: { fileName: "viewer.bin", byteLength: bytes.byteLength,
          contentBase64: Buffer.from(bytes).toString("base64") }
      });
      expect(await post(viewerEndpoint, request)).toMatchObject({
        status: "unknown", errorCode: "OUTCOME_UNKNOWN"
      });
      expect(downloadRequests).toBe(1);
    } finally {
      await server?.stop();
      await fixture.stop(true);
      await rm(root, { recursive: true, force: true });
    }
  },
  60_000
);
