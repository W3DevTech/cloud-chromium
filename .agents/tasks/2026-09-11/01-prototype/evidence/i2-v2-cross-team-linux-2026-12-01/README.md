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
