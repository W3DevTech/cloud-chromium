// Agent control view, server side, against a real Chromium: an agent fills a form in a cloud-style Space,
// the person takes over partway, finishes a step with their own commands, hands control back, and the
// agent is told to look at the page again before it carries on. Runs the standalone control plane over HTTP
// with the real product gateway; needs a browser binary:
//
//   CLOUD_CHROME_TEST_CHROME_BINARY=/data/chromium-160/src/out/Release/CloudChromium \
//     bun test tests/integration/agent-control-journey.test.ts
import { mkdir, mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { expect, test } from "bun:test";
import { DeterministicTestProvider } from "../../packages/identity/src";
import type { ControlView, PageSummary } from "../../packages/contracts/src";
import { createStandaloneControlPlaneAsync } from "../../services/control-plane/src";

const chromePath = process.env.CLOUD_CHROME_TEST_CHROME_BINARY;
const ISSUER = "https://issuer.test";
const AGENT = ISSUER + "#agent-journey";

const FORM = `<!doctype html><meta charset="utf-8"><title>form</title>
<main id="step1">
  <label>Passenger name <input id="name" name="name"></label>
  <label>Email <input id="email" name="email" type="email"></label>
  <button id="next" type="button">Continue</button>
</main>
<main id="step2" hidden>
  <label>Seat <input id="seat" name="seat"></label>
  <button id="pay" type="button">Pay</button>
</main>
<script>
  const state = () => ['name', 'email', 'seat'].map((id) => id + '=' + document.getElementById(id).value).join('|') +
    '|step=' + (document.getElementById('step2').hidden ? 1 : 2) + '|paid=' + (document.body.dataset.paid ?? 'no');
  document.addEventListener('input', () => { document.title = state(); });
  document.getElementById('next').addEventListener('click', () => {
    document.getElementById('step1').hidden = true; document.getElementById('step2').hidden = false;
    document.title = state();
  });
  document.getElementById('pay').addEventListener('click', () => { document.body.dataset.paid = 'yes'; document.title = state(); });
</script>`;

test.skipIf(process.platform !== "linux" || chromePath === undefined)(
  "cloud-style Space: agent fills a form, the person takes over, finishes a step, hands back, the agent looks again",
  async () => {
    const directory = await mkdtemp(join(tmpdir(), "cloud-chromium-agent-control-"));
    const website = Bun.serve({
      hostname: "127.0.0.1", port: 0,
      fetch: () => new Response(FORM, { headers: { "content-type": "text/html; charset=utf-8" } })
    });
    const provider = new DeterministicTestProvider();
    provider.capabilities.issuer = ISSUER;
    const signIn = async (subjectId: string) => {
      const flow = provider.beginLogin({ redirectUri: "cloud-chrome://journey" });
      const code = provider.approveLogin({ flowId: flow.flowId, subjectId });
      return provider.completeLogin({
        flowId: flow.flowId, state: flow.state, redirectUri: "cloud-chrome://journey", code
      });
    };
    const owner = await signIn("space-owner");
    const agent = await signIn(AGENT);
    let instance: Awaited<ReturnType<typeof createStandaloneControlPlaneAsync>> | undefined;
    try {
      instance = await createStandaloneControlPlaneAsync({
        authToken: "journey-fixture-token", runtime: "chromium", chromeBinary: chromePath,
        hostname: "127.0.0.1", port: 0, principalId: "space-owner", noSandbox: true, headless: true,
        userDataRoot: join(directory, "profiles"), workerLocation: "cloud",
        productIdentityProvider: provider
      });
      const spaceId = instance.spaceId;
      const product = async (path: string, body: unknown, who: typeof owner) => {
        const response = await fetch(new URL(path, instance!.commandUrl), {
          method: "POST",
          headers: { authorization: "Bearer " + who.sessionId, "content-type": "application/json" },
          body: JSON.stringify(body ?? {})
        });
        return { status: response.status, body: await response.json() as Record<string, any> };
      };

      // The owner lets the agent in, opens the Space's browser, and delegates.
      expect((await product("/product/membership", { spaceId, operation: "grant-agent", subjectId: AGENT }, owner)).status)
        .toBe(200);
      const spaces = (await (await fetch(new URL("/product/spaces", instance.commandUrl), {
        headers: { authorization: "Bearer " + owner.sessionId }
      })).json()) as { id: string; lease: { epoch: number; runtimeGeneration: number } }[];
      const space = spaces.find((entry) => entry.id === spaceId)!;
      const generation = space.lease.runtimeGeneration;
      let counter = 0;
      const send = (who: typeof owner, epoch: number, method: string, params: unknown = {}, extra: Record<string, unknown> = {}) =>
        product("/product/commands", {
          protocolVersion: "v1", requestId: "journey-" + ++counter, spaceId, expectedEpoch: epoch,
          expectedRuntimeGeneration: generation, method, params, deadlineMs: Date.now() + 20_000, ...extra
        }, who);
      const currentEpoch = async () => ((await (await fetch(new URL("/product/spaces", instance!.commandUrl), {
        headers: { authorization: "Bearer " + owner.sessionId }
      })).json()) as { id: string; lease: { epoch: number } }[]).find((entry) => entry.id === spaceId)!.lease.epoch;
      // With AGENT_CONTROL_JOURNEY_EVIDENCE=<dir> the control view after each step is written there.
      const trace: { step: string; view: ControlView }[] = [];
      const view = async (step?: string) => {
        const current = (await product("/product/control/view", { spaceId }, owner)).body.controlView as ControlView;
        if (step !== undefined) trace.push({ step, view: current });
        return current;
      };
      const control = (operation: string, extra: Record<string, unknown> = {}) =>
        currentEpoch().then((epoch) => product("/product/control", {
          spaceId, operation, expectedEpoch: epoch, expectedRuntimeGeneration: generation, ...extra
        }, owner));

      const delegated = await control("delegate", { subjectId: AGENT });
      expect(delegated.status).toBe(200);
      let agentEpoch = delegated.body.epoch as number;

      const created = await send(agent, agentEpoch, "pages.create", { url: website.url.href });
      expect(created.body.status).toBe("applied");
      const page = created.body.result.page as PageSummary;
      // Whoever holds the lease reads the page title; the other one is only an observer.
      const title = async () => {
        const lease = (await (await fetch(new URL("/product/spaces", instance!.commandUrl), {
          headers: { authorization: "Bearer " + owner.sessionId }
        })).json() as { id: string; lease: { epoch: number; heldByYou: boolean } }[]).find((entry) => entry.id === spaceId)!.lease;
        const listed = await send(lease.heldByYou ? owner : agent, lease.epoch, "pages.list", {});
        if (listed.body.result === undefined) throw new Error("pages.list failed: " + JSON.stringify(listed));
        return (listed.body.result.pages as PageSummary[]).find((entry) => entry.pageId === page.pageId)!.title;
      };
      const act = (who: typeof owner, epoch: number, method: string, params: unknown, extra: Record<string, unknown> = {}) =>
        send(who, epoch, method, params, { pageId: page.pageId, ...extra });
      await Bun.sleep(500);

      // The agent names its Task and fills the first field.
      const task = await send(agent, agentEpoch, "task.create", { name: "Book the 9am train" });
      expect(task.body.status).toBe("applied");
      const taskId = task.body.result.task.id as string;
      const name = await act(agent, agentEpoch, "page.fill",
        { selector: { kind: "css", value: "#name" }, value: "A. Traveller" }, { taskId });
      expect(name.body.status).toBe("applied");
      expect(await view("agent filled the first field")).toMatchObject({
        phase: "agent", taskName: "Book the 9am train",
        action: { kind: "type", label: "Typing", outcome: "applied" }
      });

      // The person takes over partway. The agent's next action is refused with the reason.
      const takeover = await control("takeover");
      expect(takeover.status).toBe(200);
      expect(takeover.body).toMatchObject({ holder: "human", controlView: { phase: "person", pausedTaskIds: [taskId] } });
      trace.push({ step: "person took over", view: takeover.body.controlView });
      const refused = await act(agent, agentEpoch, "page.fill",
        { selector: { kind: "css", value: "#email" }, value: "agent@example.test" }, { taskId });
      expect(refused.body).toMatchObject({ status: "failed", refusal: { reason: "person_in_control", retryable: true } });
      const refusedAtNewEpoch = await act(agent, takeover.body.epoch as number, "page.click",
        { selector: { kind: "css", value: "#next" } }, { taskId });
      expect(refusedAtNewEpoch.body.refusal.reason).toBe("person_in_control");

      // The person finishes a step with their own commands: the email, then Continue.
      const personEpoch = takeover.body.epoch as number;
      expect((await act(owner, personEpoch, "page.fill", { selector: { kind: "css", value: "#email" }, value: "me@example.test" })).body.status)
        .toBe("applied");
      expect((await act(owner, personEpoch, "page.click", { selector: { kind: "css", value: "#next" } })).body.status)
        .toBe("applied");
      expect(await title()).toContain("name=A. Traveller|email=me@example.test");
      expect(await title()).toContain("step=2");

      // Hand back: the agent must look at the page again before it acts.
      const handback = await control("handback");
      expect(handback.status).toBe(200);
      expect(handback.body).toMatchObject({
        holder: "agent", principalId: AGENT, controlView: { phase: "handed_back", snapshotRequired: true }
      });
      agentEpoch = handback.body.epoch as number;
      trace.push({ step: "person handed back", view: handback.body.controlView });
      const eager = await act(agent, agentEpoch, "page.fill",
        { selector: { kind: "css", value: "#seat" }, value: "12A" }, { taskId });
      expect(eager.body).toMatchObject({
        status: "failed", errorCode: "LEASE_STALE",
        refusal: { reason: "snapshot_required", currentEpoch: agentEpoch }
      });
      expect(await title()).not.toContain("seat=12A");

      const looked = await act(agent, agentEpoch, "page.snapshot", {}, { taskId });
      expect(looked.body.status).toBe("applied");
      const names = (looked.body.result.snapshot.nodes as { name?: string }[]).map((node) => node.name);
      expect(names).toContain("Seat");
      expect(await view("agent looked again")).toMatchObject({ phase: "agent", snapshotRequired: false });

      // The agent carries on and its click shows where it lands.
      expect((await act(agent, agentEpoch, "page.fill",
        { selector: { kind: "css", value: "#seat" }, value: "12A" }, { taskId })).body.status).toBe("applied");
      expect((await act(agent, agentEpoch, "page.click",
        { selector: { kind: "role", role: "button", name: "Pay" } }, { taskId })).body.status).toBe("applied");
      const finished = await view("agent clicked Pay");
      expect(finished.action).toMatchObject({ kind: "click", label: "Clicking Pay", outcome: "applied" });
      expect(finished.action!.position!.x).toBeGreaterThan(0);
      expect(finished.action!.position!.viewportWidth).toBeGreaterThan(0);
      expect(await title()).toContain("seat=12A|step=2|paid=yes");
      if (process.env.AGENT_CONTROL_JOURNEY_EVIDENCE !== undefined) {
        await mkdir(process.env.AGENT_CONTROL_JOURNEY_EVIDENCE, { recursive: true });
        await writeFile(join(process.env.AGENT_CONTROL_JOURNEY_EVIDENCE, "cloud-journey-control-views.json"),
          JSON.stringify(trace, null, 2) + "\n");
      }
    } finally {
      await instance?.stop();
      website.stop(true);
      await rm(directory, { recursive: true, force: true });
    }
  },
  120_000
);
