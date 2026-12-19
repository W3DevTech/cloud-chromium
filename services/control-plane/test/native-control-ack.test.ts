import { describe, expect, test } from "bun:test";
import {
  NativeControlAckRegistry,
  type NativeControlTransition
} from "../src/native-control-ack";
import { DeterministicTestProvider } from "@cloud-chrome/identity";
import { SpaceAuthorizationService } from "../src/authorization";
import { SpaceAclService } from "../src/auth/space_acl";
import { ProductGateway } from "../src/auth/product-gateway";
import { LeaseService } from "../src/leases";
import { InMemoryStore } from "../src/store";
import { SpaceRegistry } from "../src/spaces";
import { TaskRegistry } from "../src/tasks";

const binding = {
  spaceId: "cloud-space-a",
  localSpaceId: "local-a",
  profileRef: "profile-a",
  runtimeGeneration: 3
};

function transition(transitionId = "takeover-a"): NativeControlTransition {
  return {
    transitionId,
    spaceId: binding.spaceId,
    holder: "human",
    principalId: "owner-a",
    expectedEpoch: 7,
    epoch: 8,
    runtimeGeneration: binding.runtimeGeneration,
    expiresAtMs: 20_000
  };
}

describe("native paired-profile control acknowledgement", () => {
  test("unpaired cloud Spaces retain their existing non-acknowledged path", () => {
    const registry = new NativeControlAckRegistry();
    registry.prepare(transition());
    expect(registry.isPending(binding.spaceId)).toBe(false);
    expect(registry.snapshot().pending).toEqual([]);
  });

  test("requires an exact local Space and profile binding to receive or ack", () => {
    const registry = new NativeControlAckRegistry();
    const paired = registry.bind(binding);
    registry.prepare(transition());
    expect(registry.next(paired.channelToken!, "local-other", "profile-a")).toEqual([]);
    expect(registry.next(paired.channelToken!, "local-a", "profile-other")).toEqual([]);
    expect(registry.next("wrong-token", "local-a", "profile-a")).toEqual([]);
    expect(registry.acknowledge("wrong-token", "local-a", "profile-a", "takeover-a"))
      .toBe("stale");
    expect(registry.isPending(binding.spaceId)).toBe(true);
    expect(registry.acknowledge(paired.channelToken!, "local-a", "profile-a", "takeover-a"))
      .toBe("applied");
    expect(registry.acknowledge(paired.channelToken!, "local-a", "profile-a", "takeover-a"))
      .toBe("idempotent");
    expect(registry.acknowledge("wrong-token", "local-a", "profile-a", "takeover-a"))
      .toBe("stale");
  });

  test("rebind keeps its channel for the same generation and rotates it on runtime replacement", () => {
    const registry = new NativeControlAckRegistry();
    const first = registry.bind(binding);
    expect(registry.bind(binding)).toEqual(first);
    registry.prepare(transition("retired-on-rebind"));
    const next = registry.bind({ ...binding, runtimeGeneration: binding.runtimeGeneration + 1 });
    expect(next.channelToken).not.toBe(first.channelToken);
    expect(registry.next(first.channelToken!, binding.localSpaceId, binding.profileRef)).toEqual([]);
    expect(registry.acknowledge(first.channelToken!, binding.localSpaceId, binding.profileRef,
      "retired-on-rebind")).toBe("stale");
    expect(registry.isPending(binding.spaceId)).toBe(false);
  });

  test("a replacement browser process rotates its channel and fences old acknowledgements", () => {
    const registry = new NativeControlAckRegistry();
    const first = registry.bind({ ...binding, nativeInstanceId: "browser-process-a" });
    registry.prepare(transition("retired-on-process-restart"));
    const replacement = registry.bind({ ...binding, nativeInstanceId: "browser-process-b" });
    expect(replacement.channelToken).not.toBe(first.channelToken);
    expect(registry.isPending(binding.spaceId)).toBe(false);
    expect(registry.acknowledge(first.channelToken!, binding.localSpaceId, binding.profileRef,
      "retired-on-process-restart")).toBe("stale");
    expect(registry.bind({ ...binding, nativeInstanceId: "browser-process-b" }))
      .toEqual(replacement);
  });

  test("preserves a pending transition over restart and retries idempotently", async () => {
    const beforeRestart = new NativeControlAckRegistry();
    const paired = beforeRestart.bind(binding);
    beforeRestart.prepare(transition());

    const afterRestart = new NativeControlAckRegistry(beforeRestart.snapshot());
    expect(afterRestart.bind(binding)).toEqual(paired);
    expect(afterRestart.prepare(transition())).toBe("pending");
    expect(afterRestart.next(paired.channelToken!, "local-a", "profile-a"))
      .toEqual([transition()]);
    const waiter = afterRestart.waitForAcknowledgement("takeover-a", 100);
    expect(afterRestart.acknowledge(paired.channelToken!, "local-a", "profile-a", "takeover-a"))
      .toBe("applied");
    await expect(waiter).resolves.toBe(true);

    const afterAckRestart = new NativeControlAckRegistry(afterRestart.snapshot());
    expect(afterAckRestart.prepare(transition())).toBe("completed");
    expect(afterAckRestart.acknowledge(paired.channelToken!, "local-a", "profile-a", "takeover-a"))
      .toBe("idempotent");
  });

  test("rejects conflicting pairings, stale runtime transitions, and old acknowledgements", () => {
    const registry = new NativeControlAckRegistry();
    const paired = registry.bind(binding);
    expect(() => registry.bind({ ...binding, localSpaceId: "local-b" }))
      .toThrow("native_space_binding_conflict");
    expect(() => registry.bind({ ...binding, spaceId: "cloud-space-b" }))
      .toThrow("native_local_space_already_bound");
    expect(() => registry.prepare({
      ...transition(),
      runtimeGeneration: binding.runtimeGeneration - 1
    })).toThrow("native_control_runtime_replaced");
    registry.prepare(transition());
    expect(registry.acknowledge(paired.channelToken!, "local-a", "profile-a", "older-transition"))
      .toBe("stale");
    expect(() => registry.prepare(transition("different-transition")))
      .toThrow("native_control_transition_pending");
    expect(registry.isPending(binding.spaceId)).toBe(true);
  });

  test("an unacknowledged transition times out without clearing its fence", async () => {
    const registry = new NativeControlAckRegistry();
    registry.bind(binding);
    registry.prepare(transition());
    await expect(registry.waitForAcknowledgement("takeover-a", 1)).resolves.toBe(false);
    expect(registry.isPending(binding.spaceId)).toBe(true);
  });

  test("transition IDs cannot alias Spaces and runtime replacement retires old channels", async () => {
    const registry = new NativeControlAckRegistry();
    const first = registry.bind(binding);
    registry.bind({ ...binding, spaceId: "cloud-space-b", localSpaceId: "local-b", profileRef: "profile-b" });
    registry.prepare(transition("shared-id"));
    const waiter = registry.waitForAcknowledgement("shared-id", 1000);
    expect(() => registry.prepare({
      ...transition("shared-id"), spaceId: "cloud-space-b", runtimeGeneration: 3
    })).toThrow("native_control_transition_id_conflict");
    expect(registry.acknowledge(first.channelToken!, "local-a", "profile-a", "shared-id"))
      .toBe("applied");
    await expect(waiter).resolves.toBe(true);

    registry.prepare(transition("old-generation"));
    const replaced = registry.bind({ ...binding, runtimeGeneration: 4 });
    expect(replaced.channelToken).not.toBe(first.channelToken);
    expect(registry.next(first.channelToken!, "local-a", "profile-a")).toEqual([]);
    expect(registry.acknowledge(first.channelToken!, "local-a", "profile-a", "old-generation"))
      .toBe("stale");
    await expect(registry.waitForAcknowledgement("old-generation", 10)).resolves.toBe(false);
    expect(() => registry.prepare({ ...transition("new-generation"), runtimeGeneration: 3 }))
      .toThrow("native_control_runtime_replaced");
    expect(registry.prepare({ ...transition("new-generation"), runtimeGeneration: 4 }))
      .toBe("pending");
    expect(() => new NativeControlAckRegistry({
      bindings: [], pending: [],
      completed: [
        transition("duplicate-receipt"),
        { ...transition("duplicate-receipt"), spaceId: "cloud-space-b" }
      ]
    })).toThrow("native_control_transition_id_conflict");
  });

  test("ProductGateway blocks paired control success and commands until native ack, then retries idempotently", async () => {
    let nowMs = 1_000;
    const provider = new DeterministicTestProvider({ nowMs });
    provider.capabilities.issuer = "https://issuer.test";
    const login = provider.beginLogin({ redirectUri: "cloud-chrome://login" });
    const code = provider.approveLogin({ flowId: login.flowId, subjectId: "owner-a" });
    const productSession = await provider.completeLogin({
      flowId: login.flowId,
      state: login.state,
      redirectUri: "cloud-chrome://login",
      code
    });
    const agentLogin = provider.beginLogin({ redirectUri: "cloud-chrome://agent-login" });
    const agentCode = provider.approveLogin({
      flowId: agentLogin.flowId,
      subjectId: "https://issuer.test#agent-a"
    });
    const agentSession = await provider.completeLogin({
      flowId: agentLogin.flowId,
      state: agentLogin.state,
      redirectUri: "cloud-chrome://agent-login",
      code: agentCode
    });
    const actor = { subjectId: "owner-a", teamId: "team-a" };
    const spaces = new SpaceRegistry();
    const space = spaces.create({
      id: binding.spaceId,
      teamId: actor.teamId,
      ownerId: actor.subjectId,
      profileRef: "worker-profile-a",
      location: "local",
      runtimeGeneration: binding.runtimeGeneration
    });
    const memberships = new SpaceAuthorizationService(spaces);
    memberships.grantOwner(space, nowMs);
    memberships.grant({
      spaceId: space.id,
      subjectId: "https://issuer.test#agent-a",
      teamId: actor.teamId,
      role: "agent",
      nowMs
    }, actor);
    const store = new InMemoryStore();
    const leases = new LeaseService(store, memberships);
    const initialLease = leases.grant({
      spaceId: space.id,
      principalId: actor.subjectId,
      holder: "human",
      runtimeGeneration: binding.runtimeGeneration,
      nowMs,
      ttlMs: 60_000
    }, actor);
    const runtime = {
      runtimeGenerationFor: (spaceId: string) =>
        spaceId === space.id ? binding.runtimeGeneration : undefined,
      apply: async () => ({})
    };
    const nativeControl = new NativeControlAckRegistry();
    const nativeBridgeToken = "test-native-bridge-token";
    const gateway = new ProductGateway(
      provider,
      new SpaceAclService(memberships),
      leases,
      runtime,
      () => nowMs,
      {
        memberships,
        leaseTtlMs: 60_000,
        tasks: new TaskRegistry(store),
        owner: actor,
        nativeControl,
        nativeBridgeToken
      }
    );
    const request = (body: unknown) => new Request("https://worker.test/product", {
      method: "POST",
      headers: {
        authorization: "Bearer " + productSession.sessionId,
        "x-cloud-chrome-native-bridge": nativeBridgeToken,
        "content-type": "application/json"
      },
      body: JSON.stringify(body)
    });
    const agentRequest = () => new Request("https://worker.test/product/logout", {
      method: "POST",
      headers: {
        authorization: "Bearer " + agentSession.sessionId,
        "content-type": "application/json"
      },
      body: "{}"
    });
    const firstBind = {
      spaceId: space.id,
      localSpaceId: "local-a",
      profileRef: "native-profile-a",
      nativeInstanceId: "browser-process-a",
      expectedChannelToken: "",
      runtimeGeneration: binding.runtimeGeneration
    };
    const bindResponse = await gateway.handle("/product/native-spaces/bind", request(firstBind), firstBind);
    const rendererAttempt = new Request("https://worker.test/product/native-spaces/bind", {
      method: "POST",
      headers: {
        authorization: "Bearer " + productSession.sessionId,
        "content-type": "application/json"
      },
      body: JSON.stringify({
        spaceId: space.id,
        localSpaceId: "renderer-chosen-space",
        profileRef: "renderer-chosen-profile",
        runtimeGeneration: binding.runtimeGeneration
      })
    });
    const deniedBind = await gateway.handle("/product/native-spaces/bind", rendererAttempt, {
      spaceId: space.id,
      localSpaceId: "renderer-chosen-space",
      profileRef: "renderer-chosen-profile",
      runtimeGeneration: binding.runtimeGeneration
    });
    expect(deniedBind.status).toBe(403);
    expect(bindResponse.status).toBe(201);
    const paired = await bindResponse.json() as { channelToken: string };
    const workerFallback = await gateway.handle("/product/worker-tokens", request({
      spaceId: space.id, operation: "pages.list", runtimeGeneration: binding.runtimeGeneration
    }), {
      spaceId: space.id, operation: "pages.list", runtimeGeneration: binding.runtimeGeneration
    });
    expect(workerFallback.status).toBe(403);
    expect(await workerFallback.json()).toMatchObject({ errorCode: "NOT_AUTHORIZED" });

    const nativeCommand = {
      protocolVersion: "v1", requestId: "paired-pages-list", method: "pages.list", params: {},
      spaceId: space.id, expectedEpoch: initialLease.epoch,
      expectedRuntimeGeneration: binding.runtimeGeneration, deadlineMs: nowMs + 10_000
    };
    for (const method of ["transfer.sourceSnapshot", "transfer.closeIfUnchanged"]) {
      const forged = { ...nativeCommand, method };
      const rejected = await gateway.handle("/product/commands", request(forged), forged);
      expect(await rejected.json()).toMatchObject({ errorCode: "INVALID_ARGUMENT" });
    }
    const deniedTransfer = await gateway.handle("/product/native-spaces/transfers", rendererAttempt, {});
    expect(deniedTransfer.status).toBe(403);
    const nativeCommandPromise = gateway.handle("/product/commands", request(nativeCommand), nativeCommand);
    await new Promise((resolve) => setTimeout(resolve, 0));
    const nativeCommandNextBody = {
      channelToken: paired.channelToken, localSpaceId: "local-a", profileRef: "native-profile-a", nativeInstanceId: "browser-process-a"
    };
    const nativeCommandNext = await gateway.handle("/product/native-spaces/commands/next",
      request(nativeCommandNextBody), nativeCommandNextBody);
    const delivered = await nativeCommandNext.json() as {
      command: { requestId: string; principalId: string; command: { method: string } } | null
    };
    expect(delivered.command).toMatchObject({
      principalId: actor.subjectId,
      command: { requestId: "paired-pages-list", method: "pages.list" }
    });
    const nativeCommandResultBody = {
      ...nativeCommandNextBody, requestId: delivered.command!.requestId,
      result: { result: { pages: [{ pageId: "native-page", lifecycleState: "open" }] } }
    };
    const nativeCommandResult = await gateway.handle("/product/native-spaces/commands/result",
      request(nativeCommandResultBody), nativeCommandResultBody);
    expect(nativeCommandResult.status).toBe(200);
    expect(await (await nativeCommandPromise).json()).toMatchObject({
      status: "applied", result: { pages: [{ pageId: "native-page", lifecycleState: "open" }] }
    });

    const controlBody = {
      spaceId: space.id,
      operation: "delegate",
      subjectId: "https://issuer.test#agent-a",
      expectedEpoch: initialLease.epoch,
      expectedRuntimeGeneration: binding.runtimeGeneration,
      transitionId: "delegate-a-1"
    };
    const controlPromise = gateway.handle("/product/control", request(controlBody), controlBody);
    for (let attempt = 0; attempt < 20 && !nativeControl.isPending(space.id); attempt++) {
      await new Promise((resolve) => setTimeout(resolve, 1));
    }
    expect(nativeControl.isPending(space.id)).toBe(true);
    const pending = await gateway.handle("/product/native-spaces/pending", request({
      channelToken: paired.channelToken,
      localSpaceId: "local-a",
      profileRef: "native-profile-a", nativeInstanceId: "browser-process-a"
    }), {
      channelToken: paired.channelToken,
      localSpaceId: "local-a",
      profileRef: "native-profile-a", nativeInstanceId: "browser-process-a"
    });
    expect(await pending.json()).toMatchObject({
      lease: null,
      transitions: [{
        transitionId: "delegate-a-1",
        spaceId: space.id,
        holder: "agent",
        principalId: "https://issuer.test#agent-a",
        expectedEpoch: initialLease.epoch,
        epoch: initialLease.epoch + 1,
        runtimeGeneration: binding.runtimeGeneration
      }]
    });

    await expect(gateway.viewerTransport(request({}), space.id, "test-page"))
      .rejects.toThrow("Native profile has not acknowledged the control transition");
    const queuedDuringTakeover = {
      ...nativeCommand,
      requestId: "paired-pages-list-during-takeover"
    };
    const queuedDuringTakeoverPromise = gateway.handle(
      "/product/commands", request(queuedDuringTakeover), queuedDuringTakeover
    );
    await new Promise((resolve) => setTimeout(resolve, 0));
    const suppressedDuringTakeover = await gateway.handle(
      "/product/native-spaces/commands/next", request(nativeCommandNextBody), nativeCommandNextBody
    );
    expect(await suppressedDuringTakeover.json()).toEqual({ command: null });
    const staleTakeoverResult = await queuedDuringTakeoverPromise;
    expect(staleTakeoverResult.status).toBe(409);
    expect(await staleTakeoverResult.json()).toMatchObject({ errorCode: "LEASE_STALE" });

    const wrongAck = await gateway.handle("/product/native-spaces/ack", request({
      channelToken: "wrong-token",
      localSpaceId: "local-a",
      profileRef: "native-profile-a",
      nativeInstanceId: "browser-process-a",
      transitionId: "delegate-a-1"
    }), {
      channelToken: "wrong-token",
      localSpaceId: "local-a",
      profileRef: "native-profile-a",
      nativeInstanceId: "browser-process-a",
      transitionId: "delegate-a-1"
    });
    expect(wrongAck.status).toBe(409);
    expect(nativeControl.isPending(space.id)).toBe(true);

    const unauthorizedAck = await gateway.handle("/product/native-spaces/ack", new Request("https://worker.test/product/native-spaces/ack", {
      method: "POST",
      headers: {
        authorization: "Bearer " + agentSession.sessionId,
        "x-cloud-chrome-native-bridge": nativeBridgeToken,
        "content-type": "application/json"
      },
      body: JSON.stringify({
        channelToken: paired.channelToken,
        localSpaceId: "local-a",
        profileRef: "native-profile-a",
        nativeInstanceId: "browser-process-a",
        transitionId: "delegate-a-1"
      })
    }), {
      channelToken: paired.channelToken,
      localSpaceId: "local-a",
      profileRef: "native-profile-a",
      nativeInstanceId: "browser-process-a",
      transitionId: "delegate-a-1"
    });
    expect(unauthorizedAck.status).toBe(403);
    expect(nativeControl.isPending(space.id)).toBe(true);

    const ack = await gateway.handle("/product/native-spaces/ack", request({
      channelToken: paired.channelToken,
      localSpaceId: "local-a",
      profileRef: "native-profile-a",
      nativeInstanceId: "browser-process-a",
      transitionId: "delegate-a-1"
    }), {
      channelToken: paired.channelToken,
      localSpaceId: "local-a",
      profileRef: "native-profile-a",
      nativeInstanceId: "browser-process-a",
      transitionId: "delegate-a-1"
    });
    expect(ack.status).toBe(200);
    expect((await controlPromise).status).toBe(200);
    expect(leases.get(space.id)?.epoch).toBe(initialLease.epoch + 1);
    const attachedProfile = {
      channelToken: paired.channelToken, localSpaceId: "local-a",
      profileRef: "native-profile-a", nativeInstanceId: "browser-process-a"
    };
    const reattached = await gateway.handle("/product/native-spaces/pending",
      request(attachedProfile), attachedProfile);
    // `controlView` is an additive field; a browser that does not know it ignores it.
    expect(await reattached.json()).toEqual({
      lease: leases.get(space.id), transitions: [],
      controlView: expect.objectContaining({ spaceId: space.id, phase: "agent" })
    });
    const unauthorizedIdempotentAck = await gateway.handle("/product/native-spaces/ack", new Request("https://worker.test/product/native-spaces/ack", {
      method: "POST",
      headers: {
        authorization: "Bearer " + agentSession.sessionId,
        "x-cloud-chrome-native-bridge": nativeBridgeToken,
        "content-type": "application/json"
      },
      body: JSON.stringify({
        channelToken: paired.channelToken,
        localSpaceId: "local-a",
        profileRef: "native-profile-a",
        nativeInstanceId: "browser-process-a",
        transitionId: "delegate-a-1"
      })
    }), {
      channelToken: paired.channelToken,
      localSpaceId: "local-a",
      profileRef: "native-profile-a",
      nativeInstanceId: "browser-process-a",
      transitionId: "delegate-a-1"
    });
    expect(unauthorizedIdempotentAck.status).toBe(403);

    const retry = await gateway.handle("/product/control", request(controlBody), controlBody);
    expect(retry.status).toBe(200);
    expect(await retry.json()).toMatchObject({
      transitionId: "delegate-a-1",
      epoch: initialLease.epoch + 1,
      holder: "agent"
    });
    expect(leases.get(space.id)?.epoch).toBe(initialLease.epoch + 1);

    const logoutPromise = gateway.handle("/product/logout", agentRequest(), {});
    for (let attempt = 0; attempt < 20 && !nativeControl.isPending(space.id); attempt++) {
      await new Promise((resolve) => setTimeout(resolve, 1));
    }
    const logoutTransition = nativeControl.pendingTransition(space.id);
    expect(logoutTransition).toMatchObject({
      holder: "human",
      principalId: actor.subjectId,
      revokedSubjectId: "https://issuer.test#agent-a",
      expectedEpoch: initialLease.epoch + 1,
      epoch: initialLease.epoch + 2
    });
    const logoutAckBody = {
      channelToken: paired.channelToken,
      localSpaceId: "local-a",
      profileRef: "native-profile-a",
      nativeInstanceId: "browser-process-a",
      transitionId: logoutTransition!.transitionId
    };
    const logoutAck = await gateway.handle(
      "/product/native-spaces/ack", request(logoutAckBody), logoutAckBody
    );
    expect(logoutAck.status).toBe(200);
    expect((await logoutPromise).status).toBe(200);
    expect(leases.get(space.id)?.epoch).toBe(initialLease.epoch + 2);

    const redelegateBody = {
      ...controlBody,
      expectedEpoch: initialLease.epoch + 2,
      transitionId: "delegate-a-2"
    };
    const redelegatePromise = gateway.handle(
      "/product/control", request(redelegateBody), redelegateBody
    );
    for (let attempt = 0; attempt < 20 && !nativeControl.isPending(space.id); attempt++) {
      await new Promise((resolve) => setTimeout(resolve, 1));
    }
    const redelegateAckBody = {
      channelToken: paired.channelToken,
      localSpaceId: "local-a",
      profileRef: "native-profile-a",
      nativeInstanceId: "browser-process-a",
      transitionId: "delegate-a-2"
    };
    expect((await gateway.handle(
      "/product/native-spaces/ack", request(redelegateAckBody), redelegateAckBody
    )).status).toBe(200);
    expect((await redelegatePromise).status).toBe(200);
    expect(leases.get(space.id)?.epoch).toBe(initialLease.epoch + 3);

    const revokeBody = {
      spaceId: space.id,
      operation: "revoke",
      subjectId: "https://issuer.test#agent-a",
      expectedEpoch: initialLease.epoch + 3,
      transitionId: "revoke-agent-a-1"
    };
    const staleRevokeBody = { ...revokeBody, expectedEpoch: initialLease.epoch + 2 };
    const staleRevoke = await gateway.handle(
      "/product/membership", request(staleRevokeBody), staleRevokeBody
    );
    expect(staleRevoke.status).toBe(409);
    expect(memberships.get(space.id, "https://issuer.test#agent-a")).toBeDefined();
    expect(leases.get(space.id)?.epoch).toBe(initialLease.epoch + 3);
    expect(nativeControl.isPending(space.id)).toBe(false);

    const revokePromise = gateway.handle("/product/membership", request(revokeBody), revokeBody);
    for (let attempt = 0; attempt < 20 && !nativeControl.isPending(space.id); attempt++) {
      await new Promise((resolve) => setTimeout(resolve, 1));
    }
    expect(nativeControl.isPending(space.id)).toBe(true);
    await expect(gateway.viewerTransport(request({}), space.id, "test-page"))
      .rejects.toThrow("Native profile has not acknowledged the control transition");
    memberships.grant({
      spaceId: space.id,
      subjectId: "https://issuer.test#agent-b",
      teamId: actor.teamId,
      role: "agent",
      nowMs
    }, actor);
    const changedSubjectBody = {
      ...revokeBody,
      subjectId: "https://issuer.test#agent-b"
    };
    const changedSubjectRetry = await gateway.handle(
      "/product/membership", request(changedSubjectBody), changedSubjectBody
    );
    expect(changedSubjectRetry.status).toBe(409);
    expect(memberships.get(space.id, "https://issuer.test#agent-b")).toBeDefined();
    expect(nativeControl.next(paired.channelToken, "local-a", "native-profile-a"))
      .toMatchObject([{
        transitionId: "revoke-agent-a-1",
        holder: "human",
        principalId: actor.subjectId,
        expectedEpoch: initialLease.epoch + 3,
        epoch: initialLease.epoch + 4
      }]);

    const revokeAckBody = {
      channelToken: paired.channelToken,
      localSpaceId: "local-a",
      profileRef: "native-profile-a",
      nativeInstanceId: "browser-process-a",
      transitionId: "revoke-agent-a-1"
    };
    const revokeAck = await gateway.handle(
      "/product/native-spaces/ack", request(revokeAckBody), revokeAckBody
    );
    expect(revokeAck.status).toBe(200);
    const revokeResponse = await revokePromise;
    expect(revokeResponse.status).toBe(200);
    expect(await revokeResponse.json()).toMatchObject({ status: "revoked" });
    expect(memberships.get(space.id, "https://issuer.test#agent-a")).toBeUndefined();
    expect(leases.get(space.id)).toMatchObject({
      holder: "human",
      principalId: actor.subjectId,
      epoch: initialLease.epoch + 4
    });

    const revokeRetry = await gateway.handle(
      "/product/membership", request(revokeBody), revokeBody
    );
    expect(revokeRetry.status).toBe(200);
    expect(leases.get(space.id)?.epoch).toBe(initialLease.epoch + 4);

    const restartedBindingBody = {
      spaceId: space.id,
      localSpaceId: "local-a",
      profileRef: "native-profile-a",
      nativeInstanceId: "browser-process-b",
      expectedChannelToken: paired.channelToken,
      runtimeGeneration: binding.runtimeGeneration
    };
    const missingPriorChannel = { ...restartedBindingBody, expectedChannelToken: "" };
    const unfencedReplacement = await gateway.handle(
      "/product/native-spaces/bind", request(missingPriorChannel), missingPriorChannel
    );
    expect(unfencedReplacement.status).toBe(409);
    expect(await unfencedReplacement.json()).toMatchObject({ errorCode: "LEASE_STALE" });
    const restartedBinding = await gateway.handle(
      "/product/native-spaces/bind", request(restartedBindingBody), restartedBindingBody
    );
    expect(restartedBinding.status).toBe(201);
    const replacement = await restartedBinding.json() as {
      channelToken: string; runtimeGeneration: number; nativeInstanceId: string
    };
    expect(replacement).toMatchObject({
      runtimeGeneration: binding.runtimeGeneration + 1,
      nativeInstanceId: "browser-process-b"
    });
    expect(replacement.channelToken).not.toBe(paired.channelToken);
    expect(spaces.get(space.id)?.runtimeGeneration).toBe(binding.runtimeGeneration + 1);
    expect(leases.get(space.id)).toMatchObject({
      holder: "human", principalId: actor.subjectId,
      epoch: initialLease.epoch + 5,
      runtimeGeneration: binding.runtimeGeneration + 1
    });

    const idempotentRestart = await gateway.handle(
      "/product/native-spaces/bind", request(restartedBindingBody), restartedBindingBody
    );
    expect(idempotentRestart.status).toBe(200);
    expect(await idempotentRestart.json()).toEqual(replacement);
    expect(leases.get(space.id)?.epoch).toBe(initialLease.epoch + 5);

    const staleOldProcessBindBody = {
      ...restartedBindingBody,
      nativeInstanceId: "browser-process-a",
      expectedChannelToken: paired.channelToken,
      runtimeGeneration: binding.runtimeGeneration + 1
    };
    const staleOldProcessBind = await gateway.handle(
      "/product/native-spaces/bind", request(staleOldProcessBindBody), staleOldProcessBindBody
    );
    expect(staleOldProcessBind.status).toBe(409);
    expect(await staleOldProcessBind.json()).toMatchObject({ errorCode: "LEASE_STALE" });

    const oldProcessPendingBody = {
      channelToken: paired.channelToken,
      localSpaceId: "local-a",
      profileRef: "native-profile-a",
      nativeInstanceId: "browser-process-a"
    };
    const oldProcessPending = await gateway.handle(
      "/product/native-spaces/pending", request(oldProcessPendingBody), oldProcessPendingBody
    );
    expect(oldProcessPending.status).toBe(403);
    nowMs += 1;
  });
});
