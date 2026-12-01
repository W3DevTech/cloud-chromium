import { describe, expect, test } from "bun:test";
import {
  DeterministicTestProvider,
  IdentityProviderError
} from "../src";

describe("provider-neutral identity fixture", () => {
  test("keeps product sessions separate from website cookies", async () => {
    let nowMs = 1_000;
    const provider = new DeterministicTestProvider({
      nowMs: () => nowMs,
      loginTtlMs: 100,
      sessionTtlMs: 500
    });
    const start = provider.beginLogin({
      redirectUri: "cloud-chrome://login",
      state: "state-a",
      codeVerifier: "verifier-a",
      nonce: "nonce-a"
    });

    expect(start.capabilities).toEqual({
      providerId: "deterministic-test",
      supportsPkce: "supported",
      tokenType: "opaque",
      supportsRefreshTokens: "unsupported"
    });
    expect(start.capabilities.issuer).toBeUndefined();

    const code = provider.approveLogin({ flowId: start.flowId, subjectId: "subject-a" });
    const session = await provider.completeLogin({
      flowId: start.flowId,
      redirectUri: "cloud-chrome://login",
      state: start.state,
      code,
      codeVerifier: "verifier-a",
      nonce: "nonce-a"
    });

    expect(session).toMatchObject({
      subjectId: "subject-a",
      credentialType: "product-session",
      issuedAtMs: 1_000,
      expiresAtMs: 1_500
    });
    expect("cookie" in session).toBe(false);
    expect(await provider.getSession({ sessionId: session.sessionId, nowMs })).toEqual(session);

    await provider.revokeSession(session.sessionId);
    expect(await provider.getSession({ sessionId: session.sessionId, nowMs })).toBeUndefined();
  });

  test("rejects mismatched login correlation and one-time code reuse", () => {
    const provider = new DeterministicTestProvider({ nowMs: 2_000 });
    const start = provider.beginLogin({
      redirectUri: "cloud-chrome://login",
      state: "state-b",
      verifier: "verifier-b",
      nonce: "nonce-b"
    });
    const code = provider.approveLogin({ flowId: start.flowId, subjectId: "subject-b" });
    const base = {
      flowId: start.flowId,
      redirectUri: "cloud-chrome://login",
      state: start.state,
      code,
      verifier: "verifier-b",
      nonce: "nonce-b"
    };

    expect(() => provider.completeLogin({ ...base, state: "wrong-state" })).toThrow(
      IdentityProviderError
    );
    expect(() => provider.completeLogin({ ...base, redirectUri: "cloud-chrome://other" })).toThrow(
      IdentityProviderError
    );
    expect(() => provider.completeLogin({ ...base, verifier: "wrong-verifier" })).toThrow(
      IdentityProviderError
    );
    expect(() => provider.completeLogin({ ...base, nonce: "wrong-nonce" })).toThrow(
      IdentityProviderError
    );
    expect(() => provider.completeLogin({ ...base, code: "wrong-code" })).toThrow(
      IdentityProviderError
    );

    const session = provider.completeLogin(base);
    expect(session.subjectId).toBe("subject-b");
    const reused = (() => {
      try {
        provider.completeLogin(base);
        return undefined;
      } catch (error) {
        return error;
      }
    })();
    expect(reused).toMatchObject({ code: "LOGIN_CODE_REUSED" });
  });

  test("expires pending login flows and product sessions deterministically", () => {
    let nowMs = 3_000;
    const provider = new DeterministicTestProvider({
      nowMs: () => nowMs,
      loginTtlMs: 10,
      sessionTtlMs: 10
    });
    const expiredStart = provider.beginLogin({ redirectUri: "cloud-chrome://login" });
    nowMs = 3_011;
    expect(() => provider.approveLogin({
      flowId: expiredStart.flowId,
      subjectId: "subject-c"
    })).toThrow("Login flow has expired");

    nowMs = 4_000;
    const start = provider.beginLogin({ redirectUri: "cloud-chrome://login" });
    const code = provider.approveLogin({ flowId: start.flowId, subjectId: "subject-c" });
    const session = provider.completeLogin({
      flowId: start.flowId,
      redirectUri: "cloud-chrome://login",
      state: start.state,
      code
    });
    nowMs = 4_010;
    expect(provider.getSession({ sessionId: session.sessionId, nowMs })).toBeUndefined();
  });
});
