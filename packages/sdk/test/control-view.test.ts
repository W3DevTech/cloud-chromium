import { describe, expect, test } from "bun:test";
import {
  createControlView, type CommandEnvelope, type ControlRefusal, type Receipt
} from "@cloud-chrome/contracts";
import {
  CloudChromeClient,
  ControlViewClient,
  controlViewUrl,
  createCommand,
  HttpCommandTransport,
  HttpCommandTransportError,
  parseRefusal,
  presentationParams,
  ReceiptFailureException,
  receiptRefusal,
  SpaceHandle,
  decodeInlineDownload,
  type FetchLike,
  type HttpRequestInit
} from "../src";

const refusal: ControlRefusal = {
  reason: "snapshot_required",
  message: "The person changed the page and handed control back.",
  retryable: true,
  nextStep: "Send page.snapshot with the current epoch.",
  currentEpoch: 9
};

function transport(reply: (command: CommandEnvelope) => Record<string, unknown>) {
  const sent: CommandEnvelope[] = [];
  const fetcher: FetchLike = async (_input, init) => {
    const command = JSON.parse(init.body) as CommandEnvelope;
    sent.push(command);
    return { ok: true, status: 200, json: async () => ({ requestId: command.requestId, runtimeGeneration: command.expectedRuntimeGeneration, ...reply(command) }) };
  };
  return { sent, http: new HttpCommandTransport({ endpoint: "https://control.example.test/product/commands", fetch: fetcher }) };
}

describe("receipt refusal", () => {
  test("the HTTP transport keeps the refusal next to the unchanged errorCode", async () => {
    const { http } = transport(() => ({ status: "failed", errorCode: "LEASE_STALE", refusal }));
    const receipt = await http.send(createCommand({ spaceId: "s", expectedEpoch: 1, expectedRuntimeGeneration: 2 }, "page.click", {}));
    expect(receipt.errorCode).toBe("LEASE_STALE");
    expect(receipt.refusal).toEqual(refusal);
    expect(receiptRefusal(receipt)).toEqual(refusal);
  });

  test("a receipt without one has none, and a malformed one is dropped instead of failing the receipt", async () => {
    const none = transport(() => ({ status: "applied" }));
    expect((await none.http.send(createCommand({ spaceId: "s", expectedEpoch: 1, expectedRuntimeGeneration: 2 }, "pages.list", {}))).refusal).toBeUndefined();
    for (const bad of [
      { ...refusal, reason: "made_up" }, { ...refusal, retryable: "yes" }, { ...refusal, currentEpoch: -1 },
      { ...refusal, message: 3 }, "text", [], null
    ]) {
      expect(parseRefusal(bad)).toBeUndefined();
      const odd = transport(() => ({ status: "failed", errorCode: "LEASE_STALE", refusal: bad }));
      const receipt = await odd.http.send(createCommand({ spaceId: "s", expectedEpoch: 1, expectedRuntimeGeneration: 2 }, "pages.list", {}));
      expect(receipt).toMatchObject({ status: "failed", errorCode: "LEASE_STALE" });
      expect("refusal" in receipt).toBe(false);
    }
    const { currentEpoch: _unused, ...withoutEpoch } = refusal;
    expect(parseRefusal(withoutEpoch)).toEqual(withoutEpoch);
  });

  test("failures that become exceptions carry the refusal", async () => {
    const failed: Receipt = { requestId: "r", status: "failed", errorCode: "LEASE_STALE", runtimeGeneration: 1, refusal };
    const error = new ReceiptFailureException(failed, "Could not fetch Task");
    expect(error.code).toBe("LEASE_STALE");
    expect(error.refusal).toEqual(refusal);
    expect(error.message).toContain(refusal.message);
    expect(() => decodeInlineDownload(failed)).toThrow(ReceiptFailureException);
    const { http } = transport(() => ({ status: "failed", errorCode: "LEASE_STALE", refusal }));
    const space = new SpaceHandle(new CloudChromeClient(http), "space-a", 1, 2);
    await expect(space.attachTask("task-a")).rejects.toMatchObject({ code: "LEASE_STALE", refusal });
    await expect(space.browserEvents().replay(0)).rejects.toMatchObject({ refusal });
    // No refusal: the plain exception as before.
    const plain = new ReceiptFailureException({ ...failed, refusal: undefined }, "x");
    expect(plain.refusal).toBeUndefined();
    expect(plain.message).toBe("x");
  });
});

describe("task name and action label", () => {
  test("a Task can carry a name, and without one the params are as before", async () => {
    const { sent, http } = transport(() => ({ status: "applied" }));
    const space = new SpaceHandle(new CloudChromeClient(http), "space-a", 1, 2);
    await space.createTask();
    await space.createTask({ timeoutMs: 5_000 });
    await space.createTask({ name: "Book the 9am train" });
    expect(sent.map((command) => command.params)).toEqual([{}, {}, { name: "Book the 9am train" }]);
    expect(() => space.createTask({ name: "  " })).toThrow("name");
    expect(() => space.createTask({ name: "x".repeat(201) })).toThrow("name");
  });

  test("click and fill send the target's name for the control bar, never the typed value", async () => {
    const { sent, http } = transport(() => ({ status: "applied" }));
    const page = new SpaceHandle(new CloudChromeClient(http), "space-a", 1, 2).task("t").page("p", 3);
    await page.click("css:#pay", { actionLabel: "Pay" });
    await page.fill("css:#card", "4111 1111 1111 1111", { actionLabel: "Card number" });
    await page.clickFrameRef("f1e2", { actionLabel: "Continue" });
    await page.fillFrameRef("f1e3", "secret", { actionLabel: "Password" });
    await page.click("css:#plain");
    await page.keyPress("Enter", { actionLabel: "ignored" });
    const [click, fill, frameClick, frameFill, plain, key] = sent.map((command) => command.params as Record<string, any>);
    expect(click!.presentation).toEqual({ targetName: "Pay" });
    expect(fill!.presentation).toEqual({ targetName: "Card number" });
    expect(JSON.stringify(fill!.presentation)).not.toContain("4111");
    expect(frameClick!.presentation).toEqual({ targetName: "Continue" });
    expect(frameFill!.presentation).toEqual({ targetName: "Password" });
    expect(JSON.stringify(frameFill!.presentation)).not.toContain("secret");
    expect(plain).not.toHaveProperty("presentation");
    expect(key).not.toHaveProperty("presentation");
  });

  test("labels are cleaned and cut to 60 characters", () => {
    expect(presentationParams(undefined)).toBeUndefined();
    expect(presentationParams("  \u0000 \n ")).toBeUndefined();
    expect(presentationParams("Pay\nnow\u202e")).toEqual({ presentation: { targetName: "Pay now" } });
    const long = presentationParams("x".repeat(200))!.presentation.targetName;
    expect(long.length).toBe(60);
    expect(long.endsWith("\u2026")).toBe(true);
  });
});

describe("ControlViewClient", () => {
  const view = { ...createControlView("space-a", 1), phase: "handed_back" as const, leaseEpoch: 9, snapshotRequired: true, agentPrincipalId: "agent" };

  test("the control view route belongs to the product endpoint only", () => {
    expect(controlViewUrl("https://host.test/product/commands")).toBe("https://host.test/product/control/view");
    expect(controlViewUrl("https://host.test/api/product/commands?x=1")).toBe("https://host.test/api/product/control/view");
    expect(controlViewUrl("https://host.test/commands")).toBeUndefined();
    expect(controlViewUrl("not a url")).toBeUndefined();
    expect(new ControlViewClient({ endpoint: "http://127.0.0.1:1/commands" }).supported).toBe(false);
    expect(new ControlViewClient({ endpoint: "http://127.0.0.1:1/product/commands" }).supported).toBe(true);
  });

  test("reads the phase and the lease epoch of a Space", async () => {
    const calls: { input: string; init: HttpRequestInit }[] = [];
    const client = new ControlViewClient({
      endpoint: "https://host.test/product/commands",
      fetch: async (input, init) => {
        calls.push({ input, init });
        return { ok: true, status: 200, json: async () => ({ controlView: view, watched: true }) };
      }
    });
    const controller = new AbortController();
    const reading = await client.read("space-a", { sinceSequence: 3, waitMs: 1000, signal: controller.signal });
    expect(reading.controlView).toMatchObject({ phase: "handed_back", leaseEpoch: 9, snapshotRequired: true });
    expect(reading.watched).toBe(true);
    expect(calls[0]!.input).toBe("https://host.test/product/control/view");
    expect(calls[0]!.init.method).toBe("POST");
    expect(JSON.parse(calls[0]!.init.body)).toEqual({ spaceId: "space-a", sinceSequence: 3, waitMs: 1000 });
    expect(calls[0]!.init.signal).toBe(controller.signal);
    // No credential is added by the client: the fetch it is given does that.
    expect(calls[0]!.init.headers).not.toHaveProperty("authorization");
  });

  test("an endpoint without a view, an HTTP failure and a bad answer are errors, not empty views", async () => {
    await expect(new ControlViewClient({ endpoint: "https://host.test/commands" }).read("space-a")).rejects.toThrow("no control view");
    const failing = new ControlViewClient({
      endpoint: "https://host.test/product/commands",
      fetch: async () => ({ ok: false, status: 403, json: async () => ({ errorCode: "NOT_AUTHORIZED" }) })
    });
    await expect(failing.read("space-a")).rejects.toBeInstanceOf(HttpCommandTransportError);
    const odd = new ControlViewClient({
      endpoint: "https://host.test/product/commands",
      fetch: async () => ({ ok: true, status: 200, json: async () => ({ controlView: { phase: "weird" } }) })
    });
    await expect(odd.read("space-a")).rejects.toThrow("invalid");
    await expect(odd.read(" ")).rejects.toThrow("spaceId");
  });
});
