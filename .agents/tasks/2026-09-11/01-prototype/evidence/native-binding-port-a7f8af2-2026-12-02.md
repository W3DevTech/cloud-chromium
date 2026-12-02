# Native local Space binding port acceptance

- Date: 2026-12-02
- Base revision: `a7f8af256f4ce841defe9ceca841b998a9dcf4a6`
- Platform: Linux x86_64, Bun 1.4.2, Node extra CA configured for an ephemeral Go Dex fixture.
- Worktree: disposable checkout; release checkout was not modified.
- Patch scope: native control binding and ACK fencing, private bridge-secret file handling, persistence, authorization helper, and Dex cross-team/rebind/logout coverage. Command-broker routes/runtime routing were intentionally excluded.
- Diff identity before adding this evidence: `1ce9b59e7485c4bdba296e2b7678af31790b104c38a60f8abf4ea89d24d8a6af` (SHA-256 of `git diff --binary`).

## Results

- `bun run typecheck`: exit 0.
- `bun test ./services/control-plane/test/native-control-ack.test.ts ./services/control-plane/test/native-bridge-secret.test.ts ./services/control-plane/test/persistence.test.ts`: exit 0; 13 passed, 0 failed, 97 assertions.
- `bun test ./packages/contracts/test ./services/control-plane/test ./tests/integration`: exit 0; 173 passed, 20 skipped, 0 failed, 863 assertions. Real browser/Dex tests not enabled by this generic workspace invocation.
- Real shared Go Dex: `bun test ./tests/integration/dex-cross-team-space-authorization.test.ts`: exit 0; 1 passed, 45 assertions. Proved product-authenticated binding, denial without bridge credential, cross-team denial, one-local-profile collision denial, runtime generation rebind/channel rotation, stale channel denial, persisted binding shape, logout, and re-login with durable binding continuity. The test only asserts public binding fields and does not print bearer/channel/bridge credentials.
- Real shared Go Dex: `bun test ./tests/integration/dex-product-identity.test.ts`: exit 0; 1 passed, 94 assertions.
- `git diff --check`: exit 0.

## Debug history

- The first focused run exposed that the pre-existing paired gateway test used a cloud Space, which correctly fails the new local-only binding rule. Its fixture now models a local Space.
- The first Dex run showed duplicate profile binding escaped as an unclassified server failure. ProductGateway now maps that conflict to `INVALID_ARGUMENT`; the subsequent Dex run passed.
- The first logout assertion expected 401; the product gateway's established revoked-session response is 403. The corrected assertion and relogin continuity check passed.

## Limits

This validates outer control-plane binding semantics against the real Dex issuer and local Chromium runtime fixture. It does not validate native Chromium UI pairing or the separate command broker/local-WebContents adapter. Those remain separate native/browser acceptance work.
