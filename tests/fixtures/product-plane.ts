// The real standalone control plane with the product gateway (as in agent-control-journey.test.ts), a signed-in
// owner and agent, a loopback web site and a real CloudChromium (CLOUD_CHROME_TEST_CHROME_BINARY).
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { DeterministicTestProvider } from "../../packages/identity/src";
import type { CommandEnvelope, ControlView } from "../../packages/contracts/src";
import { createStandaloneControlPlaneAsync } from "../../services/control-plane/src";
import { browserBinary } from "./mcp-harness";

const ISSUER = "https://issuer.test";
export const AGENT = ISSUER + "#agent-mcp";

/** The real standalone control plane with the product gateway (as in agent-control-journey.test.ts) and a real browser. */
export async function startProductPlane(html: string | ((path: string) => string)) {
  const directory = await mkdtemp(join(tmpdir(), "cloud-chromium-mcp-control-"));
  const website = Bun.serve({
    hostname: "127.0.0.1", port: 0, fetch: (request) => new Response(typeof html === "string" ? html : html(new URL(request.url).pathname), { headers: { "content-type": "text/html; charset=utf-8" } })
  });
  const provider = new DeterministicTestProvider();
  provider.capabilities.issuer = ISSUER;
  const signIn = async (subjectId: string) => {
    const flow = provider.beginLogin({ redirectUri: "cloud-chrome://mcp" });
    const code = provider.approveLogin({ flowId: flow.flowId, subjectId });
    return provider.completeLogin({ flowId: flow.flowId, state: flow.state, redirectUri: "cloud-chrome://mcp", code });
  };
  const owner = await signIn("space-owner");
  const agent = await signIn(AGENT);
  const plane = await createStandaloneControlPlaneAsync({
    authToken: "mcp-fixture-token", runtime: "chromium", chromeBinary: browserBinary, hostname: "127.0.0.1", port: 0,
    principalId: "space-owner", noSandbox: true, headless: true, userDataRoot: join(directory, "profiles"),
    workerLocation: "cloud", productIdentityProvider: provider
  });
  const spaceId = plane.spaceId;
  const product = async (path: string, body: unknown, who: typeof owner) => {
    const response = await fetch(new URL(path, plane.commandUrl), {
      method: "POST", headers: { authorization: "Bearer " + who.sessionId, "content-type": "application/json" }, body: JSON.stringify(body ?? {})
    });
    return { status: response.status, body: await response.json() as Record<string, any> };
  };
  const lease = async () => ((await (await fetch(new URL("/product/spaces", plane.commandUrl), {
    headers: { authorization: "Bearer " + owner.sessionId }
  })).json()) as { id: string; lease: { epoch: number; runtimeGeneration: number; heldByYou: boolean } }[]).find((entry) => entry.id === spaceId)!.lease;
  const control = async (operation: string, extra: Record<string, unknown> = {}) => {
    const current = await lease();
    return product("/product/control", {
      spaceId, operation, expectedEpoch: current.epoch, expectedRuntimeGeneration: current.runtimeGeneration, ...extra
    }, owner);
  };
  const view = async () => (await product("/product/control/view", { spaceId }, owner)).body.controlView as ControlView;
  /** A command of the person (the owner) or of the agent through the product gateway. */
  const send = async (who: typeof owner, method: string, params: unknown, extra: Record<string, unknown> = {}) => {
    const current = await lease();
    return product("/product/commands", {
      protocolVersion: "v1", requestId: "t-" + crypto.randomUUID(), spaceId, expectedEpoch: extra.expectedEpoch ?? current.epoch,
      expectedRuntimeGeneration: current.runtimeGeneration, method, params, deadlineMs: Date.now() + 20_000, ...extra
    }, who);
  };
  return {
    plane, owner, agent, spaceId, website, product, lease, control, view, send,
    productUrl: new URL("/product/commands", plane.commandUrl),
    stop: async () => {
      await plane.stop();
      website.stop(true);
      await rm(directory, { recursive: true, force: true });
    }
  };
}
