import { describe, expect, test } from "bun:test";
import {
  admitAgentAction,
  createControlView,
  createReceipt,
  describeAction,
  reduceControlView,
  sanitizeLabelText,
  sanitizeTaskName,
  validateControlView,
  type ControlView,
  type ControlViewEvent
} from "../src";

const agentLease = (epoch: number, runtimeGeneration = 1) =>
  ({ type: "lease", lease: { holder: "agent", principalId: "agent-1", epoch, runtimeGeneration } }) as const;
const humanLease = (epoch: number, runtimeGeneration = 1) =>
  ({ type: "lease", lease: { holder: "human", principalId: "owner-1", epoch, runtimeGeneration } }) as const;

function run(events: ControlViewEvent[], start?: ControlView): ControlView {
  let view = start ?? createControlView("space-1", 0);
  let now = 1;
  for (const event of events) view = reduceControlView(view, event, now++);
  return view;
}

const click = (id: string) => ({
  type: "action_started" as const,
  action: { actionId: id, kind: "click" as const, label: "Clicking Continue", startedAtMs: 1 },
  effectful: true
});

describe("control view state machine", () => {
  test("a Space without an agent has no view phase", () => {
    const view = run([humanLease(1)]);
    expect(view.phase).toBe("none");
    expect(view.leaseEpoch).toBe(1);
  });

  test("the agent gets control, then a takeover with nothing under way waits for the browser", () => {
    const agent = run([humanLease(1), agentLease(2)]);
    expect(agent).toMatchObject({ phase: "agent", agentPrincipalId: "agent-1", snapshotRequired: false });
    const requested = run([{ type: "takeover_requested" }], agent);
    expect(requested).toMatchObject({ phase: "takeover_requested", clickWasInFlight: false });
    // The lease flipping to the person is not yet "the person is in control".
    const leaseMoved = run([humanLease(3)], requested);
    expect(leaseMoved.phase).toBe("takeover_requested");
    const person = run([{ type: "takeover_completed" }], leaseMoved);
    expect(person).toMatchObject({ phase: "person", clickWasInFlight: false });
  });

  test("a click under way keeps the person waiting until it has finished, and says so", () => {
    const working = run([humanLease(1), agentLease(2), click("a1")]);
    expect(working.inFlight).toBe(1);
    const requested = run([{ type: "takeover_requested" }], working);
    expect(requested).toMatchObject({ phase: "click_in_flight", clickWasInFlight: true, inFlight: 1 });
    // Completing the takeover is refused while the click is still under way.
    expect(run([{ type: "takeover_completed" }], requested).phase).toBe("click_in_flight");
    const drained = run([
      { type: "action_finished", actionId: "a1", effectful: true, outcome: "applied", nowMs: 9 }
    ], requested);
    expect(drained).toMatchObject({ phase: "takeover_requested", inFlight: 0, clickWasInFlight: true });
    const person = run([humanLease(3), { type: "takeover_completed" }], drained);
    expect(person).toMatchObject({ phase: "person", clickWasInFlight: true, inFlight: 0 });
    expect(drained.action).toMatchObject({ actionId: "a1", outcome: "applied", finishedAtMs: 9 });
    // Nothing of the agent's cursor is left once the person is in control.
    expect(person.action).toBeUndefined();
  });

  test("hand back requires the agent to look at the page again before it acts", () => {
    const person = run([humanLease(1), agentLease(2), { type: "takeover_requested" },
      humanLease(3), { type: "takeover_completed" }]);
    const handedBack = run([agentLease(4)], person);
    expect(handedBack).toMatchObject({ phase: "handed_back", snapshotRequired: true, leaseEpoch: 4 });
    expect(handedBack.action).toBeUndefined();
    expect(run([{ type: "snapshot_taken" }], handedBack))
      .toMatchObject({ phase: "agent", snapshotRequired: false });
    // A snapshot in any other phase changes nothing.
    expect(run([{ type: "snapshot_taken" }], person)).toBe(person);
  });

  test("a takeover can be cancelled and the agent carries on", () => {
    const requested = run([humanLease(1), agentLease(2), { type: "takeover_requested" }]);
    expect(run([{ type: "takeover_cancelled" }], requested)).toMatchObject({ phase: "agent", clickWasInFlight: false });
  });

  test("a lease moved to the person without asking the view still shows the person in control", () => {
    expect(run([humanLease(1), agentLease(2), humanLease(3)]).phase).toBe("person");
  });

  test("a new runtime generation drops the old session", () => {
    const view = run([humanLease(1), agentLease(2), click("a1"), humanLease(1, 2)]);
    expect(view).toMatchObject({ phase: "none", inFlight: 0, runtimeGeneration: 2 });
  });

  test("sequence rises on each change and an unchanged event returns the same object", () => {
    const view = run([humanLease(1), agentLease(2)]);
    const again = reduceControlView(view, agentLease(2), 99);
    expect(again).toBe(view);
    expect(reduceControlView(view, { type: "takeover_requested" }, 99).sequence).toBe(view.sequence + 1);
  });

  test("an action target sets the click position of the current action only", () => {
    const view = run([humanLease(1), agentLease(2), click("a1")]);
    const positioned = run([{ type: "action_target", actionId: "a1", position: { x: 10, y: 20 } }], view);
    expect(positioned.action?.position).toEqual({ x: 10, y: 20 });
    expect(run([{ type: "action_target", actionId: "other", position: { x: 1, y: 1 } }], view)).toBe(view);
  });
});

describe("admission of agent actions", () => {
  const base = (phase: ControlView["phase"], extra: Partial<ControlView> = {}): ControlView => ({
    ...createControlView("space-1", 0), phase, agentPrincipalId: "agent-1", leaseEpoch: 5, runtimeGeneration: 1, ...extra
  });
  const act = (view: ControlView, method: string, expectedEpoch = 5, principalId = "agent-1") =>
    admitAgentAction(view, { method, principalId, expectedEpoch });

  test("the agent in control is admitted", () => {
    expect(act(base("agent"), "page.click")).toBeUndefined();
  });

  test("while a takeover is pending every agent action is refused, retryably", () => {
    for (const phase of ["takeover_requested", "click_in_flight"] as const) {
      for (const method of ["page.click", "page.fill", "page.snapshot", "pages.list"]) {
        expect(act(base(phase), method)).toMatchObject({ reason: "takeover_pending", retryable: true });
      }
    }
  });

  test("while the person is in control nothing from the agent is accepted", () => {
    for (const method of ["page.click", "page.fill", "page.goto", "page.mouse_click", "page.snapshot", "pages.list"]) {
      expect(act(base("person"), method)).toMatchObject({ reason: "person_in_control" });
    }
  });

  test("after a hand back only looking is accepted until the agent has looked", () => {
    const view = base("handed_back", { snapshotRequired: true });
    for (const method of ["page.click", "page.fill", "page.goto", "page.key_press", "page.mouse_click",
      "page.frame_click", "page.frame_fill", "page.evaluate", "pages.create"]) {
      expect(act(view, method)).toMatchObject({ reason: "snapshot_required", currentEpoch: 5 });
    }
    for (const method of ["page.snapshot", "page.frame_snapshot", "page.screenshot", "pages.list", "task.get"]) {
      expect(act(view, method)).toBeUndefined();
    }
    // A look that still carries the old epoch is told the new one.
    expect(act(view, "page.snapshot", 3)).toMatchObject({ reason: "snapshot_required", currentEpoch: 5 });
  });

  test("other principals and Spaces without an agent are not the view's business", () => {
    expect(act(base("person"), "page.click", 5, "owner-1")).toBeUndefined();
    expect(act(base("none"), "page.click")).toBeUndefined();
  });
});

describe("action descriptions", () => {
  test("a click names the target the way the page labelled it", () => {
    expect(describeAction({ method: "page.click", params: { selector: { kind: "role", role: "button", name: "Continue" } } }))
      .toEqual({ kind: "click", label: "Clicking Continue" });
    expect(describeAction({ method: "page.click", params: { selector: { kind: "text", value: "Sign in" } } }).label)
      .toBe("Clicking Sign in");
    expect(describeAction({ method: "page.click", params: { selector: "role:button[name=\"Pay\"]" } }).label)
      .toBe("Clicking Pay");
  });

  test("a ref is named through the snapshot the agent saw", () => {
    const nameForRef = (ref: string) => ref === "e5" ? "Email address" : undefined;
    expect(describeAction({ method: "page.frame_fill", params: { ref: "e5", value: "x" } }, { nameForRef }).label)
      .toBe("Typing in Email address");
    expect(describeAction({ method: "page.frame_click", params: { ref: "e9" } }, { nameForRef }).label).toBe("Clicking");
  });

  test("typed values never reach the label", () => {
    const secret = "hunter2-correct-horse";
    const described = describeAction({
      method: "page.fill",
      params: { selector: { kind: "role", role: "textbox", name: "Password" }, value: secret }
    });
    expect(described.label).toBe("Typing in Password");
    expect(JSON.stringify(described)).not.toContain(secret);
    expect(describeAction({ method: "page.key_press", params: { key: "Enter" } }).label).toBe("Pressing Enter");
    for (const method of ["page.key_press", "page.element_press"]) {
      for (const key of ["h", "7", "\u{1f511}"]) expect(describeAction({ method, params: { key } }).label).toBe("Pressing a key");
    }
    expect(describeAction({ method: "page.element_fill", params: { target: { selector: "#pw" }, value: "hunter2" } }).label).toBe("Typing");
  });

  test("a coordinate click carries its position and a hint names the target", () => {
    expect(describeAction({ method: "page.mouse_click", params: { x: 12.5, y: 40 } }))
      .toEqual({ kind: "click", label: "Clicking", position: { x: 12.5, y: 40 } });
    expect(describeAction({
      method: "page.click",
      params: { selector: { kind: "css", value: "#go" }, presentation: { targetName: "Place order" } }
    }).label).toBe("Clicking Place order");
  });

  test("navigation shows the host, not the whole address", () => {
    expect(describeAction({ method: "page.goto", params: { url: "https://shop.example.com/a?token=secret#x" } }).label)
      .toBe("Opening shop.example.com");
  });

  test("page-controlled names are cleaned and cut", () => {
    expect(sanitizeLabelText("  Pay\u202e now \n\t\u0007 please  ")).toBe("Pay now please");
    const long = sanitizeLabelText("x".repeat(500));
    expect(long.length).toBe(60);
    expect(long.endsWith("\u2026")).toBe(true);
    expect(sanitizeLabelText(42)).toBe("");
    expect(sanitizeTaskName("  Book \n a flight ")).toBe("Book a flight");
    expect(sanitizeTaskName("   ")).toBeUndefined();
  });
});

describe("additive wire shapes", () => {
  test("a receipt may carry a refusal and an older reader still sees the old fields", () => {
    const receipt = createReceipt({
      requestId: "r1", status: "failed", errorCode: "LEASE_STALE", runtimeGeneration: 3,
      refusal: { reason: "snapshot_required", message: "m", retryable: true, nextStep: "n", currentEpoch: 4 }
    });
    expect(receipt.refusal?.reason).toBe("snapshot_required");
    const { refusal: _ignored, ...older } = receipt;
    expect(older).toEqual({ requestId: "r1", status: "failed", errorCode: "LEASE_STALE", runtimeGeneration: 3 });
    expect(createReceipt({ requestId: "r2", status: "applied", runtimeGeneration: 1 }))
      .not.toHaveProperty("refusal");
  });

  test("validateControlView accepts a real view and rejects a damaged one", () => {
    const view = run([humanLease(1), agentLease(2)]);
    expect(() => validateControlView(view)).not.toThrow();
    expect(() => validateControlView({ ...view, phase: "paused" as never })).toThrow();
    expect(() => validateControlView({ ...view, inFlight: -1 })).toThrow();
    expect(() => validateControlView({ ...view, pausedTaskIds: [1 as never] })).toThrow();
  });
});
