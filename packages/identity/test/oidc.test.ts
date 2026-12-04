import { expect, test } from "bun:test";
import type { CustomFetch } from "openid-client";
import { OpenIdLoginProvider } from "../src";

const issuer = new URL("https://issuer.example.test/");
const redirectUri = new URL("http://127.0.0.1:49152/callback");
const clientId = "public-cloud-chromium";
const encode = (input: Uint8Array): string =>
  Buffer.from(input).toString("base64url");

test("public OIDC login binds PKCE, nonce, redirect and signed issuer identity to one callback", async () => {
  const signing = await crypto.subtle.generateKey({
    name: "RSASSA-PKCS1-v1_5", modulusLength: 2048,
    publicExponent: new Uint8Array([1, 0, 1]), hash: "SHA-256"
  }, true, ["sign", "verify"]);
  const jwk = { ...await crypto.subtle.exportKey("jwk", signing.publicKey), kid: "fixture", alg: "RS256", use: "sig" };
  const utf8 = new TextEncoder();
  const claimSegment = (input: unknown) => encode(utf8.encode(JSON.stringify(input)));
  let authorization: URL;
  let invalid: "nonce" | "audience" | "signature" | "issuer" | "expired" | undefined;
  let exchanges = 0;
  const fetch: CustomFetch = async (url, options) => {
    switch (new URL(url).pathname) {
      case "/.well-known/openid-configuration":
        return Response.json({
          issuer: issuer.href,
          authorization_endpoint: new URL("authorize", issuer).href,
          token_endpoint: new URL("token", issuer).href,
          jwks_uri: new URL("keys", issuer).href,
          response_types_supported: ["code"],
          id_token_signing_alg_values_supported: ["RS256"],
          subject_types_supported: ["public"],
          code_challenge_methods_supported: ["S256"],
          token_endpoint_auth_methods_supported: ["none"]
        });
      case "/keys":
        return Response.json({ keys: [jwk] });
      case "/token": {
        exchanges++;
        const body = new URLSearchParams(String(options.body));
        expect(body.get("code")).toBe("fixture-authorization-code");
        expect(body.get("client_id")).toBe(clientId);
        expect(body.has("client_secret")).toBe(false);
        expect(body.get("redirect_uri")).toBe(redirectUri.href);
        const verifier = body.get("code_verifier")!;
        expect(encode(new Uint8Array(await crypto.subtle.digest("SHA-256", utf8.encode(verifier)))))
          .toBe(authorization.searchParams.get("code_challenge")!);
        const now = Math.floor(Date.now() / 1000);
        const data = claimSegment({ alg: "RS256", kid: "fixture" }) + "." + claimSegment({
          iss: invalid === "issuer" ? "https://other.invalid" : issuer.href,
          sub: "fixture-user", aud: invalid === "audience" ? "foreign-client" : clientId,
          nonce: invalid === "nonce" ? "other-nonce" : authorization.searchParams.get("nonce"),
          iat: now - 60, exp: invalid === "expired" ? now - 1 : now + 120
        });
        const signature = new Uint8Array(await crypto.subtle.sign("RSASSA-PKCS1-v1_5", signing.privateKey, utf8.encode(data)));
        if (invalid === "signature") {
          signature[0] ^= 1;
        }
        return Response.json({ access_token: "fixture-issuer-token", token_type: "Bearer",
          id_token: data + "." + encode(signature) });
      }
      default:
        throw new Error("unexpected_issuer_request");
    }
  };
  const provider = await OpenIdLoginProvider.discover({ issuer, clientId, redirectUri, fetch });
  const start = async () => {
    const flow = await provider.beginLogin({ redirectUri: redirectUri.href });
    authorization = new URL(flow.authorizationUrl);
    expect(authorization.searchParams.get("code_challenge_method")).toBe("S256");
    expect(authorization.searchParams.get("scope")).toBe("openid");
    return { flowId: flow.flowId, state: flow.state, redirectUri: redirectUri.href, code: "fixture-authorization-code" };
  };
  const callback = await start();
  await expect(provider.completeLogin({ ...callback, redirectUri: "http://127.0.0.1:49152/other" }))
    .rejects.toMatchObject({ code: "LOGIN_REDIRECT_MISMATCH" });
  await expect(provider.completeLogin({ ...callback, state: "different" }))
    .rejects.toMatchObject({ code: "LOGIN_STATE_MISMATCH" });
  expect(exchanges).toBe(0);
  const results = await Promise.allSettled([provider.completeLogin(callback), provider.completeLogin(callback)]);
  expect(results.map((result) => result.status)).toEqual(["fulfilled", "rejected"]);
  expect(exchanges).toBe(1);
  const result = results[0]!;
  if (result.status !== "fulfilled") {
    throw result.reason;
  }
  expect(result.value.subjectId).toBe(issuer.href + "#fixture-user");
  expect(result.value.sessionId).not.toBe("fixture-issuer-token");
  expect(provider.getSession(result.value.sessionId)).toEqual(result.value);
  provider.revokeSession(result.value.sessionId);
  expect(provider.getSession(result.value.sessionId)).toBeUndefined();
  for (const failure of ["nonce", "audience", "signature", "issuer", "expired"] as const) {
    invalid = failure;
    await expect(provider.completeLogin(await start())).rejects.toMatchObject({ code: "LOGIN_CODE_INVALID" });
  }
});
