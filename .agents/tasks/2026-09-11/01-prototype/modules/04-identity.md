# M04 — Own identity and Space authorization

Objective: our server authenticates team users; runtime access is restricted to authorized Spaces.

Detailed assignment and source-level candidate gap map: [WP-05](../implementation/identity.md).

## Proposed files / references

- `packages/identity/src/{provider,oidc,claims}.ts`; `services/control-plane/src/{auth,space-acl,worker-tokens}.ts`.
- Fork `chrome/browser/cloud_chrome/identity/{account_service,token_store}.*`; use platform secure storage for local credentials.
- Potential future `deps/auth-server` only after D1 resolves. Candidate evidence: [repository research](../research/repos.md).
- Standards: [native OAuth / RFC 8252](https://www.rfc-editor.org/rfc/rfc8252), [PKCE / RFC 7636](https://www.rfc-editor.org/rfc/rfc7636), [OIDC Core](https://openid.net/specs/openid-connect-core-1_0.html).

## Work and key results

- **I1:** own-server login/logout works through a public native-client authorization-code + PKCE flow; validate state, redirect, issuer/audience and OIDC nonce as applicable. Provider capabilities must be verified; no embedded client secret. A test issuer proves plumbing, not final provider acceptance.
- **I2:** backend and runtime enforce team membership and explicit Space permissions. A user from team B cannot list, observe, stream, act on, export, or attach to team A's Space even with guessed IDs.
- **I3:** short-lived worker/Space-scoped credentials have correct audience/expiry and revocation behavior; logout/member removal fences existing control and prevents new actions. Worker tokens are not website cookies and must not expose broad refresh credentials to agents.

No automatic injection of product auth into website profiles. Login provider support for Google as an upstream identity option is independent of replacing Google's browser account service. Custom bookmark/settings sync is separate work, not implicitly provided by OAuth.

Track D1 and verification in [status.md](../status.md); do not adopt a nearby auth repo solely because its name matches.
