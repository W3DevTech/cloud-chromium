# Linux takeover with a live viewer and a queued browser navigation

On December 1, 2026 the approved x86_64 Linux host ran two complementary
checks using the test sources in this commit. The real queue test used
Chromium 155.0.8052.0, binary SHA-256
`fb9972ec183a1bb58380872861857a59ae42b1420a0d90b2ceeae39f3bbbd9a2`,
and Bun 1.4.2. The two local headless profiles ran with the test-only
`noSandbox` option.

A fixture held an agent's navigation in Space B. After a second navigation
entered B's real runtime queue, the owner took over B. The human navigated
Space A successfully while B was still waiting. Releasing the first
navigation let the queue advance. The pending agent request returned
`NOT_AUTHORIZED`, its URL never reached the fixture server, and a fresh
human navigation in B succeeded.

```sh
CLOUD_CHROME_TEST_CHROME_BINARY=/absolute/path/to/chrome \
bun test ./services/control-plane/test/space-runtime-manager.test.ts -t 'already queued navigation'
```

The test exited 0 with seven assertions. [Queue result](wp02-linux-takeover-2026-12-01/queued-navigation.log).

The independent HTTPS/WSS test used the sandboxed OCI worker image
`sha256:f98223d687b1807b7f085a5356785c07e67f20aab96d8c83c36986d6bf73469a`.
The Dex owner delegated D to an agent, navigated C while the agent read D,
and took over D after its agent viewer received a JPEG. The viewer closed
with code 1012. A stale agent navigation was rejected and both profiles
retained their own cookies. An initial run exposed a missing socket handle
in the test cleanup. The corrected helper returns the socket and uses the
standard WSS protocol argument with the fixture CA.

```sh
bun infra/worker-image/product-https-smoke.ts IMAGE SECCOMP_PROFILE
```

The command exited 0 with six checks passing. [Worker result](wp02-linux-takeover-2026-12-01/product-worker.log).
The hosted Mac journey has a separate platform gate.

### Fresh iframe observation after an explicit grant

On December 1, 2026 UTC, two real Go Dex accounts exercised the product control API on the approved Linux x86_64 machine using Bun 1.4.2 and Chromium executable SHA-256 `d82389eab03a3e113c1b83b96a9081c01a52794942d7ee1461017617ad5279a3`. The delegated agent observed an iframe field. The owner took control and explicitly delegated the same Space back to the same agent. The document stayed open. Using the new lease epoch with the previous field reference returned `REF_STALE`. A new snapshot returned a different reference and the fill succeeded.

With a disposable HTTPS issuer, run `bun test tests/integration/dex-product-identity.test.ts tests/integration/chromium-frame-refs.test.ts` with the fixture issuer, private credentials path, CA and fork executable configured. Both tests passed, 134 assertions, exit 0. The independent iframe suite includes same-origin, cross-origin and nested frames. Typechecking passed. These checks cover the product worker's iframe reference path. Paired native windows, OS input and native accessibility references have separate acceptance checks.
