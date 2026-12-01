import { describe, expect, test } from "bun:test";
import { ContractErrorException, type CommandEnvelope } from "@cloud-chrome/contracts";
import {
  HttpCommandTransport,
  HttpCommandTransportError,
  createCommand,
  type FetchLike,
  type HttpRequestInit,
  type HttpResponseLike
} from "../src";

function command(): CommandEnvelope<{ url: string }> {
  return createCommand(
    {
      spaceId: "space-a",
      expectedEpoch: 2,
      expectedRuntimeGeneration: 7
    },
    "page.goto",
    { url: "https://example.test" }
  );
}

function response(body: unknown, ok = true, status = 200): HttpResponseLike {
  return {
    ok,
    status,
    json: async () => body
  };
}

describe("HttpCommandTransport", () => {
  test("posts JSON and validates a successful receipt", async () => {
    const sent: { input: string; init: HttpRequestInit }[] = [];
    const fetcher: FetchLike = async (input, init) => {
      sent.push({ input, init });
      const parsed = JSON.parse(init.body) as CommandEnvelope;
      return response({
        requestId: parsed.requestId,
        status: "applied",
        eventCursor: 12,
        result: { pages: [{ pageId: "page-2" }] },
        runtimeGeneration: parsed.expectedRuntimeGeneration
      });
    };
    const transport = new HttpCommandTransport({
      endpoint: "https://control.example.test/commands",
      fetch: fetcher
    });
    const controller = new AbortController();

    const receipt = await transport.send(command(), { signal: controller.signal });

    expect(receipt).toEqual({
      requestId: receipt.requestId,
      status: "applied",
      eventCursor: 12,
      result: { pages: [{ pageId: "page-2" }] },
      runtimeGeneration: 7
    });
    expect(sent[0]?.input).toBe("https://control.example.test/commands");
    expect(sent[0]?.init.method).toBe("POST");
    expect(sent[0]?.init.headers).toEqual({
      accept: "application/json",
      "content-type": "application/json"
    });
    expect(sent[0]?.init.signal).toBe(controller.signal);
    expect(JSON.parse(sent[0]?.init.body ?? "{}")).toMatchObject({
      method: "page.goto",
      spaceId: "space-a"
    });
  });

  test("propagates fetch failures and exposes non-success HTTP responses", async () => {
    const networkFailure = new Error("network unavailable");
    const networkTransport = new HttpCommandTransport(
      "https://control.example.test/commands",
      async () => {
        throw networkFailure;
      }
    );
    await expect(networkTransport.send(command())).rejects.toBe(networkFailure);

    const httpTransport = new HttpCommandTransport({
      endpoint: "https://control.example.test/commands",
      fetch: async () => response({ code: "NOT_AUTHORIZED" }, false, 403)
    });
    const error = await httpTransport.send(command()).catch((value: unknown) => value);

    expect(error).toBeInstanceOf(HttpCommandTransportError);
    expect(error).toMatchObject({
      status: 403,
      body: { code: "NOT_AUTHORIZED" }
    });
  });

  test("rejects malformed receipts with a stable contract error", async () => {
    const transport = new HttpCommandTransport({
      endpoint: "https://control.example.test/commands",
      fetch: async () => response({
        requestId: "wrong-request",
        status: "applied",
        runtimeGeneration: 7
      })
    });

    const error = await transport.send(command()).catch((value: unknown) => value);

    expect(error).toBeInstanceOf(ContractErrorException);
    expect(error).toMatchObject({
      code: "INVALID_ARGUMENT",
      message: "Receipt requestId does not match the command"
    });
  });

  test("passes AbortSignal through and propagates an aborted request", async () => {
    const controller = new AbortController();
    const abortError = new Error("request aborted");
    const transport = new HttpCommandTransport({
      endpoint: "https://control.example.test/commands",
      fetch: async (_input, init) => {
        expect(init.signal).toBe(controller.signal);
        controller.abort();
        throw abortError;
      }
    });

    await expect(transport.send(command(), { signal: controller.signal })).rejects.toBe(abortError);
    expect(controller.signal.aborted).toBe(true);
  });
});
