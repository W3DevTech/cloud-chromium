import assert from "node:assert/strict";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { afterEach, describe, expect, test } from "bun:test";
import { serveNativeCommandGate, type NativeCommandGateServer } from "./native-command-gate";

describe("native command gate fixture", () => {
  let upstream: ReturnType<typeof Bun.serve> | undefined;
  let gate: NativeCommandGateServer | undefined;
  let stateDirectory: string | undefined;

  afterEach(async () => {
    await gate?.stop(true);
    gate = undefined;
    await upstream?.stop(true);
    upstream = undefined;
    if (stateDirectory) await rm(stateDirectory, { recursive: true, force: true });
    stateDirectory = undefined;
  });

  test("reports an unavailable upstream and forwards the next request after recovery", async () => {
    upstream = Bun.serve({ hostname: "127.0.0.1", port: 0, fetch: () => new Response("ready") });
    const port = upstream.port!;
    stateDirectory = await mkdtemp(join(tmpdir(), "native-command-gate-test-"));
    gate = await serveNativeCommandGate(0, `http://127.0.0.1:${port}`, stateDirectory, "https://worker.test");
    await upstream.stop(true);
    upstream = undefined;

    const url = `http://127.0.0.1:${gate.port}/product/spaces`;
    const headers = { "x-forwarded-host": "worker.test" };
    const unavailable = await fetch(url, { headers });
    expect(unavailable.status).toBe(502);
    expect(await unavailable.json()).toEqual({ errorCode: "NATIVE_TEST_UPSTREAM_UNAVAILABLE" });

    upstream = Bun.serve({ hostname: "127.0.0.1", port, fetch: () => Response.json([]) });
    const recovered = await fetch(url, { headers });
    expect(recovered.status).toBe(200);
    expect(await recovered.json()).toEqual([]);
  });

  test("captures private session metadata and holds only the matching real next response", async () => {
    upstream = Bun.serve({
      hostname: "127.0.0.1",
      port: 0,
      async fetch(request) {
        if (new URL(request.url).pathname === "/product/native-spaces/commands/next") {
          return Response.json({ command: { requestId: "bridge-delivery-1", command: { method: "page.goto", requestId: "request-gated-1" } } });
        }
        if (new URL(request.url).pathname === "/product/login/complete") {
          return Response.json({ sessionId: "private-synthetic-session" }, { status: 201 });
        }
        return Response.json([]);
      },
    });
    stateDirectory = await mkdtemp(join(tmpdir(), "native-command-gate-test-"));
    gate = await serveNativeCommandGate(0, `http://127.0.0.1:${upstream.port}`,
      stateDirectory, "https://worker.test");

    const auth = await fetch(`http://127.0.0.1:${gate.port}/product/login/complete`, {
      method: "POST",
      headers: { "x-forwarded-host": "worker.test" },
      body: "{}",
    });
    expect(auth.status).toBe(201);
    expect(await gate.sessionCount()).toBe(1);
    expect(await gate.sessionAt(0)).toBe("private-synthetic-session");
    const list = await fetch(`http://127.0.0.1:${gate.port}/product/spaces`, {
      headers: { authorization: "Bearer unrelated-request-token", "x-forwarded-host": "worker.test" },
    });
    expect(list.status).toBe(200);
    expect(await gate.sessionCount()).toBe(1);
    expect(await gate.authorizationObservations()).toEqual([{
      host: "worker.test", method: "GET", path: "/product/spaces", status: 200,
    }]);

    await gate.arm("request-gated-1");
    const poll = fetch(`http://127.0.0.1:${gate.port}/product/native-spaces/commands/next`, {
      method: "POST", headers: { "x-forwarded-host": "worker.test" }, body: "{}",
    });
    await gate.waitUntilDelivered("request-gated-1");
    await gate.release("request-gated-1");
    const response = await poll;
    expect(await response.json()).toEqual({
      command: { requestId: "bridge-delivery-1", command: { method: "page.goto", requestId: "request-gated-1" } },
    });

    const foreignHost = await fetch(`http://127.0.0.1:${gate.port}/product/spaces`, {
      headers: { "x-forwarded-host": "attacker.test" },
    });
    expect(foreignHost.status).toBe(421);
    expect(await gate.sessionAt(0)).toBe("private-synthetic-session");
    await gate.cleanup();
    expect(await gate.sessionCount()).toBe(0);
    expect(await gate.sessionAt(0)).toBeUndefined();
    expect(await gate.authorizationObservations()).toEqual([]);
  });
});
