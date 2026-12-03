# I2, V2, and R3 Linux acceptance evidence

Date: 2026-12-01. Outer source candidate: public HEAD `fc6ed8782c96a0d50a2a4ce3d795e85c9fc49689`. Platform: Ubuntu 24.04, x86_64, Linux kernel 6.8.0-136-generic. Bun 1.4.2. Browser: approved Linux fork, Chromium 155.0.8052.0; binary SHA-256 `d82389eab03a3e113c1b83b96a9081c01a52794942d7ee1461017617ad5279a3`. The fork binary was supplied by the approved worker; this work did not compile Chromium. Its source checkout and dirty-diff hashes are recorded in `environment.txt` without local paths.

## I2 shared-store team enforcement

Two users authenticated against a real Go Dex HTTPS fixture. A validated `JsonControlPlanePersistence` snapshot seeded two Spaces, owners, memberships, and leases in one shared backend: Team A's Space and Team B's Space. One standalone control plane restored that snapshot and ran both real Chromium profiles. Each owner opened their own runtime through `/product/runtime` and successfully used `pages.list`; each `/product/spaces` response exposed only that owner's Space.

Against this shared service, both owners guessed the other team's Space ID. Both directions were checked for listing visibility, observe (`pages.list`, `page.snapshot`), act (`page.goto`), and export (`page.file_download`). Team B against Team A was checked for viewer stream, worker-token issuance, runtime attach/open, and worker-command use; a valid Team B worker token was also rejected for Team A's Space. Static operator screenshot, stream, command, and artifact paths were tested with Team B's product session and rejected it. A synthetic screenshot was made only to verify the operator-only artifact boundary. Team owners' state remained isolated.

Command (the approved browser binary and fixture paths are passed in environment variables; local values are intentionally omitted):

```sh
NODE_EXTRA_CA_CERTS="$DEX_FIXTURE_DIR/issuer.crt" \
CLOUD_CHROME_TEST_DEX_ISSUER=https://127.0.0.1:19643/dex \
CLOUD_CHROME_TEST_DEX_CREDENTIALS="$DEX_FIXTURE_DIR/credentials.json" \
CLOUD_CHROME_TEST_CHROME_BINARY="$APPROVED_FORK_CHROME" \
bun test ./tests/integration/dex-cross-team-space-authorization.test.ts
```

Result: exit 0; one test passed; 24 assertions; 18.19 seconds. The sanitized run output and exit code are in `dex-cross-team.log` and `dex-cross-team.exit`. Test source SHA-256: `2a0494a3d77c20a76e4718d4e79afc9bf81615a043f75e84f22884fc2ef15a6d`.

Backend authorization and lease checks:

```sh
bun test ./services/control-plane/test/authorization.test.ts ./services/control-plane/test/authorized-leases.test.ts ./services/control-plane/test/auth-session-acl.test.ts ./tests/integration/local-command-transport.test.ts
```

Result: exit 0; 10 tests passed; 43 assertions. These checks complement the product-boundary run and are not, on their own, runtime acceptance. Output: `backend-acl.log`.

## R3 selected-tab move

`ChromiumRuntime.listPages()` now derives the active page from browser-reported `document.visibilityState` in a bounded isolated world, not a cached SDK activation. It scans at most 64 open tabs, requires exactly one inspectable visible page, and repeats the full visibility read; ambiguity leaves all pages inactive. The CLI obtains a second `pages.list` before a default move and fails closed if the active page, URL, or transfer generation changed. Explicit `--page-id` selection remains supported without the default-selection recheck.

A real-fork regression created two synthetic tabs, then switched the browser-selected target directly through Chromium's browser-level DevTools protocol, independently of the SDK. It verified that `pages.list` reported the newly selected tab and the CLI move receipt used that tab's page ID and URL. The approved fork does not support atomic source close, so its transfer result is partial and correctly reports the source retained; the destination still receives the intended tab URL.

Command:

```sh
CLOUD_CHROME_TEST_CHROME_BINARY="$APPROVED_FORK_CHROME" \
bun test ./services/control-plane/test/r3-active-tab-real.test.ts
```

Result: exit 0; one test passed; 8 assertions. Output: `r3-active-tab-real.log`. CLI race regression (`bun test ./apps/cli/test/entry-move.test.ts`) passed both tests, including a selection change between reads that produced no transfer POST.

## V2 focused Linux checks

The approved real fork passed:

| Suite | Exit | Result |
| --- | ---: | --- |
| `services/control-plane/test/linux-chromium-launcher.test.ts` | 0 | pass |
| `tests/integration/cli-task-process.test.ts` | 0 | pass; authenticated subprocess attaches to the same Task |
| `services/control-plane/test/chromium-transfer-real.test.ts` | 0 | pass; 27 assertions, source retained where atomic close is unsupported |
| `services/control-plane/test/standalone-transfer-http.test.ts` | 0 | pass; 24 assertions |
| `services/control-plane/test/standalone-crash-recovery.test.ts` | 0 | pass; 33 assertions, SIGKILL recovery reopens profiles and fences old authority |

Per-suite logs and exit files are in this directory. The added runtime-management actor path also passed `standalone-space-control.test.ts` (14 assertions). `bun run typecheck`, `bun test ./apps/cli/test/entry-move.test.ts` (2 tests), and `git diff --check` passed.

The broader existing Dex integration is still red at its later transfer assertion: it expected phase `completed` but received `failed` at the transfer assertion (exit 1, 61 assertions reached). `dex-product-identity-baseline.log` records only the sanitized assertion. The standalone transfer suites pass and show the approved fork lacks atomic source close; do not claim the broader Dex suite fully passes.

Credentials, certificates, profile data, raw protocol transcripts, copied page content, and private filesystem paths are excluded from this evidence. Page content was synthetic.

## Transfer follow-up on December 1

The full Dex identity integration previously expected every transfer to complete. On this fork, the source snapshot has no `sourceDocumentIdentity`. The safe source-close fence returns `REF_STALE` after destination readiness. The resulting record has terminal phase `failed`, but `result.outcome` is `partial`; destination is ready and the source remains open. This is the intended safe result for a fork without conditional atomic close, not a routing or authority defect.

The Dex test now accepts `completed` only when source identity exists and source closure is confirmed. Otherwise it requires a partial result with the source retained and verifies the source page still exists. Latest public-main run on this fork: exit 0; 1 test passed; 85 assertions; 26.02 seconds. Output: `dex-product-identity-conditional.log`.

The hosted workflow exports `CLOUD_CHROME_TEST_REQUIRE_ATOMIC_MOVE=1`. All three real transfer/Dex suites now assert source identity availability under that setting. On the approved older binary, the Dex strict-mode check failed at the identity assertion (`expected true`, `received false`; 61 earlier assertions reached; exit 1), as required. This is an expected negative acceptance check: the older binary cannot pass the hosted atomic-close requirement. Sanitized summary: `dex-product-identity-strict-expected-failure.log`.

## R3 browser-selected tab behavior and scan cost

Each `pages.list` performs one bounded parallel visibility scan in `Page.createIsolatedWorld`, checking up to 64 open tabs. The public protocol requires a Boolean `active` on each page. The listing marks one page active only when every inspected page has a known visibility and exactly one is visible. An ambiguous listing has `activePageId: null` and every page reports `active: false`. This preserves truthful active-tab reporting while keeping ambiguity fail-closed. The CLI default move obtains a second independent `pages.list` and rejects a changed active page, URL, or transfer generation. Explicit `--page-id` remains supported.

The real-fork R3 regression switched Chromium's selected target directly through browser-level DevTools, independently of the SDK. It verified that `pages.list` and the move receipt named the selected tab. One authoritative `pages.list` with two open tabs took 69 ms; the test enforces a 1.5-second bound. Result on latest public main: exit 0; 1 test passed; 9 assertions. Output: `r3-active-tab-real.log`; timing summary: `active-tab-scan.txt`.

The CLI changed-selection-during-read test passed and confirmed no transfer request was submitted. `bun run typecheck`, backend ACL/lease tests (10 tests, 43 assertions), CLI move tests (2 tests), CLI main tests (6 tests), and standalone Space control (14 assertions) passed on this candidate.

Credentials, certificates, profile data, protocol transcripts, copied page content, and private filesystem paths are omitted. Test pages were synthetic.

The original failing baseline and its exit code are preserved. [Transfer outcome fields](transfer-diagnosis.txt).

A second verification against the shared-backend and broad Dex suites together used a new HTTPS issuer on the approved Linux machine. The two suites passed 109 assertions, exit 0. The independent real Chromium external-tab-switch regression and the CLI tests passed 14 assertions, exit 0. The two-tab selection read took 91 ms. TypeScript checking passed with the existing required Boolean `PageSummary.active` wire field preserved.

## Two cloud Spaces on the sandboxed Linux fork

On December 2, 2026 UTC, commit `bd4ffb02745ad8c7735c7ce68344cdbe767b2a00` ran on the approved x86_64 Linux machine with Bun 1.4.2, a private Go Dex TLS fixture and two sandboxed Chromium profiles. The staged fork executable SHA-256 was `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`. The unprivileged test user accessed the staged browser through a read-only private mount. The selected test source SHA-256 was `7b0f783b49f016741170d107c74c6bbd81b543d94a4f033aabde5fffb009f105`.

With the real issuer URL, credential file, CA and browser supplied through the workflow environment, the command was:

```sh
CLOUD_CHROME_TEST_HOSTED_CLOUD_ISOLATION=1 bun test ./tests/integration/dex-hosted-cloud-space-isolation.test.ts
```

Expected and observed: each team saw its own cloud Space and kept its fixture account. Both directions rejected foreign page listing, snapshots, navigation, downloads, streaming, runtime access, and worker token issuance. Each team's valid worker token failed against the other team's Space. Replacing D's runtime advanced its generation and preserved its account while C remained accessible under its original account. The selected run passed all 75 assertions in about 50 seconds, exit 0. Typecheck exited 0. Ordinary integration discovery passed 16 tests with 12 fixture-dependent skips.

Earlier trials failed when the unprivileged user could not traverse the private build directory, when the synthetic login cookie expired at browser shutdown, and when lease assertions assumed the initial seed matched the running lease. The final run used the accessible read-only mount, a persistent synthetic cookie and the lease returned by the product. The workflow now selects this check explicitly on the hosted Ubuntu worker after the Mac journeys. Its hosted result is pending.

## Worker exit during startup

On December 2, 2026 UTC, the approved Linux x86_64 machine reproduced a Chromium startup failure using the staged fork with SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`. A long private TMPDIR exceeded Chromium's Unix socket path limit and the browser exited before publishing its ephemeral debugging port.

A Bun 1.4.2 probe called `ChromiumRuntime.launch` with that binary, a fresh profile, port 0 and an 8,000 ms startup deadline. At `4382b40` it returned the last missing-port-file error after 8,087 ms. At `896e761aeb885a98e9d2d05f5b00c66cca974c57`, the same probe observed the expected `chromium_exited_before_devtools_ready` error after 3,818 ms, including process-group cleanup. Both probes exited 0 after checking their observed error against the expected result. The ordinary latency fixture uses a short TMPDIR.

With the staged browser selected through `CLOUD_CHROME_TEST_CHROME_BINARY`, `bun test ./services/control-plane/test/linux-chromium-launcher.test.ts` passed three tests and 21 assertions, exit 0. The suite covered premature worker exit with an absent port file, a fixed-port HTTP response that never completes, concurrent writer exclusion, and recovery after killing the control plane with a real browser. `bun run typecheck` exited 0.

At `8030358`, the outer suite command from `scripts/verify-linux.sh` (with the browser environment unset) passed 231 tests and 1,241 assertions, with 23 environment-dependent skips and zero failures in 21.72 seconds.

## Atomic transfer after another browser target closes

On December 2, 2026 UTC, the approved Linux x86_64 machine exercised a user closing a tab after its target had been identified. Chromium returned a target-specific error when asked for the closed tab's document identity. At `b539584`, the next source read on a different live tab lost its identity as well, so future transfers in that runtime could no longer close their source atomically.

Using Bun 1.4.2 and the staged fork SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`, the command was:

```sh
CLOUD_CHROME_TEST_CHROME_BINARY="$STAGED_FORK" CLOUD_CHROME_TEST_REQUIRE_ATOMIC_MOVE=1 \
  bun test ./services/control-plane/test/chromium-transfer-real.test.ts -t 'closed target'
```

The regression expected the surviving tab to return its original document identity. On the baseline it got an absent identity, exit 1. At `ae121064f67c6cbef12e120009bfc10926809460` the real browser emitted the tab destruction event, the stale lookup returned no identity, and the surviving tab retained its identity, exit 0. Only CDP's method-not-found error now disables future queries for that runtime. The real transfer scenario in the same suite passed its 27 assertions for atomic close, correct accounts, retry, navigation and takeover, exit 0.

A separate two-read probe on the older fork (SHA-256 `d82389eab03a3e113c1b83b96a9081c01a52794942d7ee1461017617ad5279a3`) observed one unsupported protocol call and two live source reads without an identity, exit 0. Typecheck passed.

## Final Linux runtime and two Go Dex teams

On December 3, 2026 at 06:31 UTC, the approved x86-64 Linux worker ran the cloud isolation test from outer revision `25f712da719f712a6071ab8825cb9d4185435f2c`. The unprivileged process used Bun 1.4.2, a disposable Go Dex TLS issuer with two accounts, and two sandboxed Chromium profiles. The staged executable SHA-256 was `97738d7df24c6e66ffc6e2aaa9ea33713f617a0d6713d64f989c146f7faf52f0` and its package manifest SHA-256 was `00b30c8f6314590cf90f8f42f5489bb0e0c698e8a9c5a5122c1242a1b2ab8ecd`. A read-only filesystem view gave the test account access to this runtime. The test file had SHA-256 `7b0f783b49f016741170d107c74c6bbd81b543d94a4f033aabde5fffb009f105`.

With the staged binary, fixture issuer URL, private credentials file and issuer CA selected through the test environment, the command was:

```sh
CLOUD_CHROME_TEST_HOSTED_CLOUD_ISOLATION=1 bun test ./tests/integration/dex-hosted-cloud-space-isolation.test.ts
```

The expected exit was 0. The suite exited 0 in 41.90 seconds, with one passing case, 75 assertions, and zero failures or skips. Each team saw only its own Space. Both Spaces kept independent accounts at the same origin. Cross-team command, viewer, runtime and token requests were rejected, including use of one Space's worker token against the other. Restarting one runtime advanced its generation and epoch, preserved both accounts, and kept the other Space's lease stable. The disposable issuer and credentials were removed after the test. The hosted cross-platform workflow has a separate invocation of this test on its Ubuntu runner.
