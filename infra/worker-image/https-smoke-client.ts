import assert from "node:assert/strict";

const origin = "https://worker.test";
const certificate = Bun.file("/run/worker.pem");
const token = (await Bun.file("/run/worker-token").text()).trim();
const action = JSON.parse(await Bun.stdin.text()) as {
  kind: "request" | "isolation" | "viewer-reconnect" | "untrusted-tls";
  path?: string;
  body?: unknown;
  auth?: "valid" | "missing" | "wrong";
  first?: unknown;
  second?: unknown;
};

if (action.kind === "isolation") {
  const blocked = await fetch("http://worker-backend:8080/healthz", {
    signal: AbortSignal.timeout(1_000)
  }).then(() => false, () => true);
  console.log(JSON.stringify({ status: 200, value: blocked }));
} else if (action.kind === "untrusted-tls") {
  const blocked = await fetch(origin + "/healthz", {
    signal: AbortSignal.timeout(1_000)
  }).then(() => false, () => true);
  console.log(JSON.stringify({ status: 200, value: blocked }));
} else if (action.kind === "viewer-reconnect") {
  const first = await openViewer(action.first);
  const second = await openViewer(action.second);
  assert.equal(second.runtimeGeneration, first.runtimeGeneration);
  assert.equal(second.spaceId, first.spaceId);
  assert.equal(second.pageId, first.pageId);
  assert.ok(second.streamGeneration > first.streamGeneration);
  console.log(JSON.stringify({ status: 200, value: {
    firstFrameMs: first.firstFrameMs,
    reconnectFrameMs: second.firstFrameMs,
    frameBytes: [first.frameBytes, second.frameBytes],
    runtimeGeneration: first.runtimeGeneration,
    streamGenerations: [first.streamGeneration, second.streamGeneration]
  } }));
} else {
  console.log(JSON.stringify(await request(action.path!, action.body, action.auth)));
}

async function request(path: string, body?: unknown, auth = "valid") {
  assert.ok(path.startsWith("/") && !path.startsWith("//"));
  const start = performance.now();
  const response = await fetch(origin + path, {
    method: body === undefined ? "GET" : "POST",
    headers: {
      ...(auth === "missing" ? {} : { authorization: "Bearer " + (auth === "wrong" ? "invalid-token" : token) }),
      connection: "close",
      ...(body === undefined ? {} : { "content-type": "application/json" })
    },
    body: body === undefined ? undefined : JSON.stringify(body),
    tls: { ca: certificate, rejectUnauthorized: true },
    signal: AbortSignal.timeout(path.endsWith("/runtime") ? 35_000 : 10_000)
  });
  const value = response.headers.get("content-type")?.includes("application/json")
    ? await response.json()
    : await response.text();
  return { status: response.status, value, ms: Number((performance.now() - start).toFixed(2)) };
}

interface ViewerSurface {
  type: "surface_ready";
  runtimeGeneration: number;
  streamGeneration: number;
  descriptor: { spaceId: string; pageId: string; codec: string };
}

async function openViewer(command: unknown) {
  const start = performance.now();
  const session = await request("/viewer/session", command);
  assert.equal(session.status, 201);
  const { socketPath, ticket, frameFormat } = session.value as {
    socketPath: string;
    ticket: string;
    frameFormat: string;
  };
  assert.equal(socketPath, "/viewer/ws");
  assert.equal(frameFormat, "image/jpeg");
  assert.ok(ticket);
  const socket = new WebSocket("wss://worker.test" + socketPath, {
    protocols: ["cloud-chrome.viewer." + ticket],
    tls: { ca: certificate, rejectUnauthorized: true }
  });
  socket.binaryType = "arraybuffer";
  const closed = new Promise<void>((resolve) => socket.addEventListener("close", () => resolve(), { once: true }));
  try {
    let surface: ViewerSurface | undefined;
    const frame = await new Promise<{ surface: ViewerSurface; frameBytes: number }>((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error("Viewer timed out waiting for a JPEG frame")), 9_000);
      socket.addEventListener("message", (event) => {
        try {
          if (typeof event.data === "string") {
            const candidate = JSON.parse(event.data);
            assert.equal(candidate.type, "surface_ready");
            assert.equal(candidate.descriptor.codec, "jpeg");
            surface = candidate;
            return;
          }
          assert.ok(surface);
          assert.ok(event.data instanceof ArrayBuffer);
          const bytes = new Uint8Array(event.data);
          assert.equal(bytes[0], 0xff);
          assert.equal(bytes[1], 0xd8);
          clearTimeout(timer);
          resolve({ surface, frameBytes: bytes.length });
        } catch (error) {
          clearTimeout(timer);
          reject(error);
        }
      });
      socket.addEventListener("error", () => {
        clearTimeout(timer);
        reject(new Error("Viewer TLS WebSocket failed"));
      }, { once: true });
      socket.addEventListener("close", () => {
        clearTimeout(timer);
        reject(new Error("Viewer closed before receiving a JPEG frame"));
      }, { once: true });
    });
    return {
      runtimeGeneration: frame.surface.runtimeGeneration,
      streamGeneration: frame.surface.streamGeneration,
      spaceId: frame.surface.descriptor.spaceId,
      pageId: frame.surface.descriptor.pageId,
      frameBytes: frame.frameBytes,
      firstFrameMs: Number((performance.now() - start).toFixed(2))
    };
  } finally {
    socket.close();
    await Promise.race([closed, Bun.sleep(1_000)]);
  }
}
