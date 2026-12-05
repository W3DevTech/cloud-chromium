# WP-05 — Identity/provider integration assignment

Parent: [M04](../modules/04-identity.md). Dex is selected for the project-owned local and integration OIDC issuer. D1 remains open for production issuer hostname, account directory, durable storage and deployment.

## Provider decision

Use the upstream Go Dex server for the runnable local issuer. The project
launcher pins its container by digest, uses a public `cloud-chromium` OIDC
client, requires S256 PKCE, and registers only the native loopback callback.
The selected prototype provider is the project's pinned Go Dex configuration.
Operator mode stores issuer signing state in a private SQLite volume and
loads operator-supplied accounts. Its public client uses a pinned loopback
TLS endpoint. The signed-in Mac acceptance workflow provisions this same
mode with temporary accounts. The in-memory configuration remains available
for disposable local development. Production DNS, account provisioning and
deployment remain open under D1. [Operator evidence](../evidence/I1-dex-operator-2026-12-05.md).

## Actual candidate source and gap

Inspected local `W3Mirror/w3dev-core/sites/app.w3dev/auth/src/` at the repository identity recorded in [research](../research/repos.md):

| Existing file / symbol | Observed behavior | Implication |
| --- | --- | --- |
| `lib/auth-code.ts:createAuthCode` | Stores session token and redirect **origin**, with five-minute expiry | Cross-domain session exchange; not proof of native OIDC authorization |
| `lib/auth-code.ts:exchangeAuthCode` | Looks up code/origin/unused/expiry, then separately marks used and returns session token | Native PKCE binding and atomic one-time consumption need verification/design; cannot reuse as worker token minting |
| `routes/auth.ts:/api/user` | Resolves bearer/cookie against session table and checks expiry | Candidate product-session adapter, not per-Space authorization |
| `routes/auth.ts:/api/logout` | Inspected handler expires cookies | Does not establish backend worker-token revocation |
| `database/schema.ts:authCode` | Session/code/origin records | A table named auth code does not establish discovery/JWKS/PKCE support |

gh-helper returned “Repository not found” for this repo. Direct source, rather than its README feature list, supports this gap map. No deployed endpoint behavior was tested.

## Code assignment

1. **New** `packages/identity/src/provider.ts`: `beginLogin`, `completeLogin`, `getSession`, `revokeSession` interface; capability negotiation for issuer/PKCE/token type. Add a test provider without assuming a selected production issuer.
2. **New** `oidc.ts`: native public-client code+PKCE, state/nonce/redirect checks and issuer/audience validation; use an established verified protocol library when choosing dependencies. No browser-bundled confidential secret.
3. **New native** `identity/account_service.*`, `identity/token_store_mac.*`: login UI callback lifecycle, platform secure storage, refresh serialization, logout notification to Space authority. No credentials injected into arbitrary pages.
4. **New** `services/control-plane/src/auth/{session,space_acl,worker_tokens}.ts`: map authenticated subject to memberships; issue short-lived audience/Space/runtime/operation-bound tokens. Backend membership, not an email suffix alone, grants Space access.
5. If the candidate server is selected, assign provider-side native-client registration, exact redirect rules, PKCE binding, atomic code consumption, discovery/key validation as required, and revocation in that repository under its own instructions. Keep browser code behind the provider adapter.

## Tests

Wrong verifier/state/nonce, code reuse/concurrent exchange, unexpected redirect, token expiry/audience mismatch, issuer-key rotation, membership removal while controlling a worker, and revoked refresh. A product session cookie must never authorize unrelated Space actions. Record candidate/provider gaps without claiming a full security audit of the existing auth service.
