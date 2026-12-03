import { describe, expect, test } from "bun:test";
import type { CommandEnvelope, ViewerGrant } from "@cloud-chrome/contracts";
import { sendViewerMessage } from "../src/http-command-endpoint";
import {
  BunCommandServer,
  HttpCommandEndpoint,
  InMemoryStore,
  LeaseService,
  LocalCommandTransport,
  type NativeCommandRuntime,
  SpaceAuthorizationService,
  SpaceRegistry
} from "../src";

interface Fixture {
  command: CommandEnvelope;
  endpoint: HttpCommandEndpoint;
  leases: LeaseService;
}

describe("viewer socket backpressure", () => {
  test("cancels a buffered frame send when its grant authority changes", async () => {
    let authorized = true;
    const data: { closed?: boolean; drainWaiter?: () => void } = {};
    const socket = {
      data,
      send: () => -1,
      close: () => { data.closed = true; }
    } as unknown as Parameters<typeof sendViewerMessage>[0];

    const pending = sendViewerMessage(socket, new Uint8Array([0xff, 0xd8]), () => authorized);
    await Bun.sleep(25);
    authorized = false;

    const result = await Promise.race([
      pending,
      Bun.sleep(500).then(() => "timed_out" as const)
    ]);
    expect(result).toBe(false);
    expect(data.drainWaiter).toBeUndefined();
  });

  test("resumes a buffered frame send when the socket drains", async () => {
    const data: { closed?: boolean; drainWaiter?: () => void } = {};
    const socket = {
      data,
      send: () => -1,
      close: () => { data.closed = true; }
    } as unknown as Parameters<typeof sendViewerMessage>[0];

    const pending = sendViewerMessage(socket, new Uint8Array([0xff, 0xd8]), () => true);
    await Bun.sleep(10);
    data.drainWaiter?.();
    expect(await pending).toBe(true);
    expect(data.drainWaiter).toBeUndefined();
  });

  test("cancels the opened frame stream if surface_ready is revoked under backpressure", async () => {
    let runtimeGeneration = 1;
    let cancelCount = 0;
    const nativeRuntime: NativeCommandRuntime = {
      apply: async () => ({}),
      runtimeGenerationFor: () => runtimeGeneration,
      openJpegFrameStream: async () => new ReadableStream<Uint8Array>({
        cancel() {
          cancelCount += 1;
        }
      })
    };
    const fixture = createFixture(nativeRuntime);
    const sessionResponse = await fixture.endpoint.handleViewerSession(request(JSON.stringify({
      ...fixture.command,
      requestId: "viewer-ready-backpressure",
      pageId: "page-1",
      method: "page.stream",
      params: {}
    })), { socketPath: "/viewer/ws", grantTtlMs: 5_000, ticketTtlMs: 5_000 });
    expect(sessionResponse.status).toBe(201);
    const session = await sessionResponse.json() as { ticket: string };
    const context = fixture.endpoint.consumeViewerStreamTicket(session.ticket)!;
    let closeCode: number | undefined;
    const socket = {
      data: { grant: context.grant, context },
      send: () => -1,
      close: (code?: number) => {
        closeCode = code;
        socket.data.closed = true;
      }
    } as unknown as Parameters<typeof sendViewerMessage>[0];
    const server = new BunCommandServer(fixture.endpoint, { port: 0 });
    const runSocket = (server as unknown as {
      startViewerSocket(socket: Parameters<typeof sendViewerMessage>[0]): Promise<void>;
    }).startViewerSocket(socket);

    await Bun.sleep(25);
    runtimeGeneration = 2;
    const result = await Promise.race([
      runSocket.then(() => "closed" as const),
      Bun.sleep(500).then(() => "timed_out" as const)
    ]);
    expect(result).toBe("closed");
    expect(closeCode).toBe(1012);
    expect(cancelCount).toBe(1);
  });
});

function createFixture(
  nativeRuntime?: NativeCommandRuntime,
  nowMs: () => number = () => Date.now()
): Fixture {
  const spaces = new SpaceRegistry();
  const space = spaces.create({
    id: "space-http",
    teamId: "team-http",
    ownerId: "owner-http",
    profileRef: "profile-http",
    location: "local"
  });
  const authorization = new SpaceAuthorizationService(spaces);
  const createdAtMs = nowMs();
  authorization.grantOwner(space, createdAtMs);
  const leases = new LeaseService(new InMemoryStore(), authorization);
  const lease = leases.grant({
    spaceId: space.id,
    principalId: space.ownerId,
    holder: "human",
    runtimeGeneration: space.runtimeGeneration,
    nowMs: createdAtMs,
    ttlMs: 60_000
  }, { subjectId: space.ownerId, teamId: space.teamId });
  const transport = new LocalCommandTransport(
    leases,
    { subjectId: space.ownerId, teamId: space.teamId },
    { nativeRuntime, nowMs }
  );
  return {
    command: {
      protocolVersion: "v1",
      requestId: "http-request",
      spaceId: space.id,
      pageId: "page-1",
      expectedEpoch: lease.epoch,
      expectedRuntimeGeneration: lease.runtimeGeneration,
      method: "page.goto",
      params: { url: "https://example.test" },
      deadlineMs: Date.now() + 10_000
    },
    endpoint: new HttpCommandEndpoint(transport),
    leases
  };
}

function request(body: string, headers: Record<string, string> = {
  "content-type": "application/json"
}): Request {
  return new Request("http://localhost/commands", {
    method: "POST",
    headers,
    body
  });
}

describe("HTTP command endpoint", () => {
  test("maps a JSON command to a lease-fenced receipt", async () => {
    const fixture = createFixture();
    const response = await fixture.endpoint.handle(
      request(JSON.stringify(fixture.command))
    );

    expect(response.status).toBe(200);
    expect(response.headers.get("content-type")).toContain("application/json");
    expect(await response.json()).toMatchObject({
      requestId: "http-request",
      status: "applied",
      runtimeGeneration: 1
    });
  });

  test("rejects malformed HTTP requests before command dispatch", async () => {
    const fixture = createFixture();

    expect((await fixture.endpoint.handle(new Request("http://localhost/commands"))).status)
      .toBe(405);
    expect((await fixture.endpoint.handle(new Request("http://localhost/commands", {
      method: "POST",
      headers: { "content-type": "text/plain" },
      body: "{}"
    }))).status).toBe(415);
    expect((await fixture.endpoint.handle(request("not-json"))).status).toBe(400);
    expect((await fixture.endpoint.handle(request("{}"))).status).toBe(400);
  });

  test("serves the endpoint through a real local Bun listener", async () => {
    const fixture = createFixture();
    const server = new BunCommandServer(fixture.endpoint, { port: 0 }).start();
    try {
      const response = await fetch(server.url, {
        method: "POST",
        headers: { "content-type": "application/json" },
        body: JSON.stringify({ ...fixture.command, requestId: "network-request" })
      });
      expect(response.status).toBe(200);
      expect(await response.json()).toMatchObject({
        requestId: "network-request",
        status: "applied"
      });
    } finally {
      await server.stop();
    }
  });

  test("does not reopen an idempotently cached stream after its lease is taken over", async () => {
    let streamOpens = 0;
    let sourceCancelled = false;
    const nativeRuntime: NativeCommandRuntime = {
      apply: async () => ({}),
      openMjpegStream: async () => {
        streamOpens += 1;
        return new ReadableStream<Uint8Array>({
          cancel() {
            sourceCancelled = true;
          }
        });
      }
    };
    const fixture = createFixture(nativeRuntime);
    const command: CommandEnvelope = {
      ...fixture.command,
      method: "page.stream",
      params: {}
    };
    const first = await fixture.endpoint.handleStream(request(JSON.stringify(command)));
    expect(first.status).toBe(200);
    const firstReader = first.body!.getReader();
    const pendingRead = firstReader.read();

    fixture.leases.grant({
      spaceId: "space-http",
      principalId: "owner-http",
      holder: "human",
      runtimeGeneration: 1,
      nowMs: Date.now(),
      ttlMs: 60_000
    }, { subjectId: "owner-http", teamId: "team-http" });

    const retried = await fixture.endpoint.handleStream(request(JSON.stringify(command)));
    expect(retried.status).toBe(200);
    expect(await retried.json()).toMatchObject({
      status: "failed",
      errorCode: "LEASE_STALE"
    });
    expect(streamOpens).toBe(1);
    expect(await promiseWithin(pendingRead, 3_000)).toMatchObject({ done: true });
    expect(sourceCancelled).toBe(true);
    await firstReader.cancel();
  });

  test("deduplicates concurrent page creation with the same request ID", async () => {
    let release!: () => void;
    const gate = new Promise<void>((resolve) => {
      release = resolve;
    });
    let createCalls = 0;
    const nativeRuntime: NativeCommandRuntime = {
      apply: async (command) => {
        if (command.method === "pages.create") {
          createCalls += 1;
          await gate;
          return { result: { page: { pageId: "page-2" } } };
        }
        return {};
      }
    };
    const fixture = createFixture(nativeRuntime);
    const command: CommandEnvelope = {
      ...fixture.command,
      pageId: undefined,
      method: "pages.create",
      params: { url: "about:blank" }
    };
    const first = fixture.endpoint.handle(request(JSON.stringify(command)));
    const second = fixture.endpoint.handle(request(JSON.stringify(command)));
    await new Promise((resolve) => setTimeout(resolve, 0));
    expect(createCalls).toBe(1);
    release();

    const [firstResponse, secondResponse] = await Promise.all([first, second]);
    const [firstReceipt, secondReceipt] = await Promise.all([
      firstResponse.json(),
      secondResponse.json()
    ]);
    expect(firstReceipt).toEqual(secondReceipt);
    expect(firstReceipt).toMatchObject({
      status: "applied",
      result: { page: { pageId: "page-2" } }
    });
  });

  test("keeps an idle MJPEG response alive beyond Bun's default timeout", async () => {
    let sourceCancelled = false;
    let secondFrameTimer: ReturnType<typeof setTimeout> | undefined;
    const nativeRuntime: NativeCommandRuntime = {
      apply: async () => ({}),
      openMjpegStream: async () => new ReadableStream<Uint8Array>({
        start(controller) {
          controller.enqueue(new TextEncoder().encode("frame-one"));
          secondFrameTimer = setTimeout(() => {
            controller.enqueue(new TextEncoder().encode("frame-two"));
          }, 10_500);
        },
        cancel() {
          sourceCancelled = true;
          if (secondFrameTimer !== undefined) {
            clearTimeout(secondFrameTimer);
          }
        }
      })
    };
    const fixture = createFixture(nativeRuntime);
    const server = new BunCommandServer(fixture.endpoint, {
      port: 0,
      authentication: { token: "long-lived-stream-token" }
    }).start();
    const controller = new AbortController();
    let reader: ReadableStreamDefaultReader<Uint8Array> | undefined;
    try {
      const response = await fetch(new URL("/stream", server.url), {
        method: "POST",
        headers: {
          authorization: "Bearer long-lived-stream-token",
          "content-type": "application/json"
        },
        body: JSON.stringify({
          ...fixture.command,
          requestId: "long-lived-stream-request",
          method: "page.stream",
          params: {}
        }),
        signal: controller.signal
      });
      expect(response.status).toBe(200);
      expect(response.headers.get("content-type"))
        .toBe("multipart/x-mixed-replace; boundary=cloud-chrome-frame");
      reader = response.body?.getReader();
      expect(reader).toBeDefined();
      expect(new TextDecoder().decode((await reader!.read()).value)).toContain("frame-one");

      const second = await reader!.read();
      expect(new TextDecoder().decode(second.value)).toContain("frame-two");
      expect(second.done).toBe(false);
    } finally {
      controller.abort();
      await reader?.cancel().catch(() => undefined);
      await server.stop();
    }
    expect(sourceCancelled).toBe(true);
  }, 20_000);

  test("serves authenticated Space listing, creation, and runtime actions", async () => {
    const fixture = createFixture();
    const calls: string[] = [];
    const server = new BunCommandServer(fixture.endpoint, {
      port: 0,
      authentication: { token: "space-control-token" },
      spaceControl: {
        list: () => [{ spaceId: "space-http" }],
        create: () => ({ spaceId: "space-created" }),
        setRuntime: async (spaceId, action) => {
          calls.push(spaceId + ":" + action);
          return { spaceId, runtimeState: action === "open" ? "running" : "stopped" };
        }
      }
    }).start();
    const spacesUrl = new URL("/spaces", server.url);
    const auth = { authorization: "Bearer space-control-token" };
    try {
      expect((await fetch(spacesUrl)).status).toBe(401);

      const list = await fetch(spacesUrl, { headers: auth });
      expect(list.status).toBe(200);
      expect(await list.json()).toEqual([{ spaceId: "space-http" }]);

      const create = await fetch(spacesUrl, { method: "POST", headers: auth });
      expect(create.status).toBe(201);
      expect(await create.json()).toEqual({ spaceId: "space-created" });

      const open = await fetch(new URL("/spaces/space-http/runtime", server.url), {
        method: "POST",
        headers: { ...auth, "content-type": "application/json" },
        body: JSON.stringify({ action: "open" })
      });
      expect(open.status).toBe(200);
      expect(await open.json()).toMatchObject({ runtimeState: "running" });
      expect(calls).toEqual(["space-http:open"]);

      const invalidAction = await fetch(new URL("/spaces/space-http/runtime", server.url), {
        method: "POST",
        headers: { ...auth, "content-type": "application/json" },
        body: JSON.stringify({ action: "restart" })
      });
      expect(invalidAction.status).toBe(400);
    } finally {
      await server.stop();
    }
  });

  test("issues a one-use observe grant and streams generation-tagged JPEG frames", async () => {
    const jpeg = new Uint8Array([0xff, 0xd8, 0x01, 0xff, 0xd9]);
    let runtimeGeneration = 1;
    const nativeRuntime: NativeCommandRuntime = {
      apply: async () => ({}),
      runtimeGenerationFor: () => runtimeGeneration,
      openJpegFrameStream: async () => new ReadableStream<Uint8Array>({
        start(controller) {
          controller.enqueue(jpeg);
        }
      })
    };
    const fixture = createFixture(nativeRuntime);
    const server = new BunCommandServer(fixture.endpoint, {
      port: 0,
      authentication: { token: "viewer-secret" }
    }).start();
    const sessionUrl = new URL("/viewer/session", server.url);
    const socketUrl = new URL("/viewer/ws", server.url);
    socketUrl.protocol = "ws:";
    const command: CommandEnvelope = {
      ...fixture.command,
      requestId: "viewer-stream-request",
      pageId: "page-1",
      method: "page.stream",
      params: {}
    };
    let socket: WebSocket | undefined;
    try {
      const origin = "chrome://cloud-chrome-remote";
      const preflight = await fetch(sessionUrl, {
        method: "OPTIONS",
        headers: { origin, "access-control-request-method": "POST" }
      });
      expect(preflight.status).toBe(204);
      expect(preflight.headers.get("access-control-allow-origin")).toBe(origin);
      const foreign = await fetch(sessionUrl, {
        method: "OPTIONS",
        headers: { origin: "https://fixture.invalid", "access-control-request-method": "POST" }
      });
      expect(foreign.headers.get("access-control-allow-origin")).toBeNull();
      const unauthorized = await fetch(sessionUrl, {
        method: "POST",
        headers: { origin, "content-type": "application/json" },
        body: JSON.stringify(command)
      });
      expect(unauthorized.status).toBe(401);
      expect(unauthorized.headers.get("access-control-allow-origin")).toBe(origin);

      for (const [scope, errorCode] of [
        [{ expectedEpoch: command.expectedEpoch + 1 }, "LEASE_STALE"],
        [{ expectedRuntimeGeneration: command.expectedRuntimeGeneration + 1 }, "RUNTIME_REPLACED"],
      ] as const) {
        const denied = await fetch(sessionUrl, {
          method: "POST",
          headers: { authorization: "Bearer viewer-secret", "content-type": "application/json" },
          body: JSON.stringify({ ...command, ...scope, requestId: "viewer-denied-" + errorCode })
        });
        expect(denied.status).toBe(409);
        const receipt = await denied.json();
        expect(receipt).toMatchObject({ status: "failed", errorCode, runtimeGeneration: 1 });
        expect(receipt).not.toHaveProperty("ticket");
      }

      const response = await fetch(sessionUrl, {
        method: "POST",
        headers: {
          origin,
          authorization: "Bearer viewer-secret",
          "content-type": "application/json"
        },
        body: JSON.stringify(command)
      });
      expect(response.status).toBe(201);
      expect(response.headers.get("access-control-allow-origin")).toBe(origin);
      expect(response.headers.get("cache-control")).toBe("no-store");
      const session = await response.json() as {
        grant: {
          capabilities: string[];
          pageId: string;
          runtimeGeneration: number;
          spaceId: string;
          streamGeneration: number;
        };
        ticket: string;
        socketPath: string;
        frameFormat: string;
      };
      expect(session.grant).toMatchObject({
        capabilities: ["observe", "view"],
        pageId: "page-1",
        runtimeGeneration: 1,
        spaceId: "space-http",
        streamGeneration: 1
      });
      expect(session.frameFormat).toBe("image/jpeg");
      expect(session.socketPath).toBe("/viewer/ws");

      socket = new WebSocket(socketUrl, `cloud-chrome.viewer.${session.ticket}`);
      socket.binaryType = "arraybuffer";
      const readyMessage = await receiveWebSocketMessage(socket);
      expect(typeof readyMessage).toBe("string");
      expect(JSON.parse(readyMessage as string)).toMatchObject({
        type: "surface_ready",
        runtimeGeneration: 1,
        streamGeneration: 1,
        descriptor: {
          codec: "jpeg",
          pageId: "page-1",
          spaceId: "space-http"
        }
      });

      const frameMessage = await receiveWebSocketMessage(socket);
      expect(frameMessage).toBeInstanceOf(ArrayBuffer);
      expect([...new Uint8Array(frameMessage as ArrayBuffer)]).toEqual([...jpeg]);
      runtimeGeneration = 2;
      const endedMessage = await receiveWebSocketMessage(socket);
      expect(JSON.parse(endedMessage as string)).toMatchObject({
        type: "runtime_ended",
        reason: "runtime_replaced_or_grant_expired"
      });
      expect(await receiveWebSocketClose(socket)).toBe(1012);
    } finally {
      socket?.close();
      await server.stop();
    }
  });

  test("measures the authenticated media WebSocket RTT with automatic pong control frames", async () => {
    const priorTimingFlag = Bun.env.CLOUD_CHROME_TEST_FRAME_PHASE_TIMING;
    Bun.env.CLOUD_CHROME_TEST_FRAME_PHASE_TIMING = "1";
    const phaseGlobal = globalThis as typeof globalThis & {
      __cloudChromeTestFramePhaseEvents?: Array<Record<string, string | number>>;
    };
    const priorEvents = phaseGlobal.__cloudChromeTestFramePhaseEvents;
    phaseGlobal.__cloudChromeTestFramePhaseEvents = [];
    const nativeRuntime: NativeCommandRuntime = {
      apply: async () => ({}),
      runtimeGenerationFor: () => 1,
      openJpegFrameStream: async () => new ReadableStream<Uint8Array>()
    };
    const fixture = createFixture(nativeRuntime);
    const server = new BunCommandServer(fixture.endpoint, {
      port: 0,
      authentication: { token: "viewer-rtt-secret" }
    }).start();
    const sessionResponse = await fetch(new URL("/viewer/session", server.url), {
      method: "POST",
      headers: { authorization: "Bearer viewer-rtt-secret", "content-type": "application/json" },
      body: JSON.stringify({
        ...fixture.command,
        requestId: "viewer-rtt-request",
        pageId: "page-1",
        method: "page.stream",
        params: {}
      })
    });
    const session = await sessionResponse.json() as { ticket: string };
    const socketUrl = new URL("/viewer/ws", server.url);
    socketUrl.protocol = "ws:";
    const socket = new WebSocket(socketUrl, `cloud-chrome.viewer.${session.ticket}`);
    try {
      expect(sessionResponse.status).toBe(201);
      expect(JSON.parse((await receiveWebSocketMessage(socket)) as string).type)
        .toBe("surface_ready");
      const deadline = Date.now() + 4_000;
      while (Date.now() < deadline && !phaseGlobal.__cloudChromeTestFramePhaseEvents?.some(event =>
        event.phase === "viewer-websocket-control-rtt" && event.outcome === "pong")) {
        await Bun.sleep(20);
      }
      const probe = phaseGlobal.__cloudChromeTestFramePhaseEvents?.find(event =>
        event.phase === "viewer-websocket-control-rtt" && event.outcome === "pong");
      expect(probe).toMatchObject({
        phase: "viewer-websocket-control-rtt",
        outcome: "pong",
        connectionId: expect.stringMatching(/^[0-9a-f]{16}$/),
        connectionSequence: expect.any(Number),
        probeSequence: expect.any(Number),
        applicationRttMs: expect.any(Number),
        pingPayloadBytes: 16
      });

      const closed = receiveWebSocketClose(socket);
      socket.send("application data remains forbidden");
      expect(await closed).toBe(1008);
    } finally {
      socket.close();
      await server.stop();
      phaseGlobal.__cloudChromeTestFramePhaseEvents = priorEvents;
      if (priorTimingFlag === undefined) delete Bun.env.CLOUD_CHROME_TEST_FRAME_PHASE_TIMING;
      else Bun.env.CLOUD_CHROME_TEST_FRAME_PHASE_TIMING = priorTimingFlag;
    }
  });

  test("expires one-use viewer tickets and rejects grants after runtime replacement", async () => {
    let nowMs = Date.now();
    let runtimeGeneration = 1;
    const nativeRuntime: NativeCommandRuntime = {
      apply: async () => ({}),
      runtimeGenerationFor: () => runtimeGeneration,
      openJpegFrameStream: async () => new ReadableStream<Uint8Array>()
    };
    const fixture = createFixture(nativeRuntime, () => nowMs);
    const response = await fixture.endpoint.handleViewerSession(
      request(JSON.stringify({
        ...fixture.command,
        requestId: "viewer-expiring-request",
        pageId: "page-1",
        method: "page.stream",
        params: {}
      })),
      { socketPath: "/viewer/ws", grantTtlMs: 1_000, ticketTtlMs: 1_000 }
    );
    expect(response.status).toBe(201);
    const session = await response.json() as {
      grant: { runtimeGeneration: number; spaceId: string };
      ticket: string;
    };
    expect(fixture.endpoint.consumeViewerTicket(session.ticket)).toBeDefined();
    expect(fixture.endpoint.consumeViewerTicket(session.ticket)).toBeUndefined();

    const secondResponse = await fixture.endpoint.handleViewerSession(
      request(JSON.stringify({
        ...fixture.command,
        requestId: "viewer-expiring-request-2",
        pageId: "page-1",
        method: "page.stream",
        params: {}
      })),
      { socketPath: "/viewer/ws", grantTtlMs: 1_000, ticketTtlMs: 1_000 }
    );
    const secondSession = await secondResponse.json() as {
      grant: ViewerGrant;
      ticket: string;
    };
    runtimeGeneration = 2;
    expect(fixture.endpoint.isViewerGrantCurrent(secondSession.grant)).toBe(false);
    expect(await fixture.endpoint.openViewerFrameStream(secondSession.grant))
      .toBeUndefined();

    nowMs += 1_000;
    expect(fixture.endpoint.consumeViewerTicket(secondSession.ticket)).toBeUndefined();
  });

  test("expires the viewer socket while leaving its runtime available", async () => {
    const nativeRuntime: NativeCommandRuntime = {
      apply: async () => ({}),
      runtimeGenerationFor: () => 1,
      openJpegFrameStream: async () => new ReadableStream<Uint8Array>()
    };
    const fixture = createFixture(nativeRuntime);
    const server = new BunCommandServer(fixture.endpoint, {
      port: 0,
      authentication: { token: "viewer-expiry-secret" },
      viewerGrantTtlMs: 1_000,
      viewerTicketTtlMs: 1_000
    }).start();
    const sessionResponse = await fetch(new URL("/viewer/session", server.url), {
      method: "POST",
      headers: {
        authorization: "Bearer viewer-expiry-secret",
        "content-type": "application/json"
      },
      body: JSON.stringify({
        ...fixture.command,
        requestId: "viewer-expiry-stream",
        pageId: "page-1",
        method: "page.stream",
        params: {}
      })
    });
    const session = await sessionResponse.json() as { ticket: string };
    const socketUrl = new URL("/viewer/ws", server.url);
    socketUrl.protocol = "ws:";
    const socket = new WebSocket(socketUrl, `cloud-chrome.viewer.${session.ticket}`);
    const closed = receiveWebSocketClose(socket);
    try {
      expect(sessionResponse.status).toBe(201);
      expect(JSON.parse((await receiveWebSocketMessage(socket)) as string).type)
        .toBe("surface_ready");
      expect(await closed).toBe(4001);
      expect(fixture.endpoint.isViewerGrantCurrent({
        viewerId: "independent-runtime-probe",
        subjectId: "owner-http",
        spaceId: "space-http",
        pageId: "page-1",
        runtimeGeneration: 1,
        streamGeneration: 1,
        capabilities: ["view"],
        expiresAtMs: Date.now() + 10_000
      })).toBe(true);
    } finally {
      socket.close();
      await server.stop();
    }
  });
});

function receiveWebSocketMessage(socket: WebSocket): Promise<string | ArrayBuffer> {
  return new Promise((resolve, reject) => {
    const timeout = setTimeout(() => reject(new Error("websocket_message_timeout")), 5_000);
    socket.addEventListener("message", (event) => {
      clearTimeout(timeout);
      resolve(event.data as string | ArrayBuffer);
    }, { once: true });
    socket.addEventListener("error", () => {
      clearTimeout(timeout);
      reject(new Error("websocket_connection_failed"));
    }, { once: true });
  });
}

function receiveWebSocketClose(socket: WebSocket): Promise<number> {
  return new Promise((resolve, reject) => {
    const timeout = setTimeout(() => reject(new Error("websocket_close_timeout")), 5_000);
    socket.addEventListener("close", (event) => {
      clearTimeout(timeout);
      resolve(event.code);
    }, { once: true });
  });
}

function promiseWithin<T>(promise: Promise<T>, timeoutMs: number): Promise<T> {
  return new Promise<T>((resolve, reject) => {
    const timeout = setTimeout(() => reject(new Error("promise_timeout")), timeoutMs);
    promise.then(
      (value) => {
        clearTimeout(timeout);
        resolve(value);
      },
      (error: unknown) => {
        clearTimeout(timeout);
        reject(error);
      }
    );
  });
}
