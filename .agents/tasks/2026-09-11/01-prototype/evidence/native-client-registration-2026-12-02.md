# Native client Space registration on the hosted product service

On December 2, 2026 UTC, the approved Ubuntu 24.04 x86_64 machine exercised the product gateway at revision `277ca9e`, including binding support at `11d089d`. The client used Bun 1.4.2, a disposable Go Dex issuer and Chromium 155.0.8052.0 with executable SHA-256 `ecf77577bb68fa60c90d59299fd3bd551aafc98b3302a5f0997f1b3f17a766ca`. The service was configured with cloud worker placement and two product principals on separate teams.

With the test issuer, CA, credentials file and fork executable configured, the following commands exited 0:

```sh
bun run typecheck
bun test tests/integration/dex-cross-team-space-authorization.test.ts tests/integration/dex-product-identity.test.ts
env -u CLOUD_CHROME_TEST_DEX_ISSUER -u CLOUD_CHROME_TEST_CHROME_BINARY bun test ./packages/contracts/test ./packages/sdk/test ./packages/identity/test ./services/control-plane/test ./tests/integration ./apps/cli/test ./services/worker/test
```

Both real Dex tests passed with 154 assertions. Registering a local product record required the configured owner's authenticated session and the native bridge credential. A different team's user with the bridge credential was denied, as was the owner with only the session. Ordinary product Space creation still returned a cloud Space. The new local record accepted profile binding and rejected both hosted runtime startup and worker credential issuance. After restarting the product service it retained local client ownership, remained available for rebind at a higher generation, and had no hosted Chromium runtime. The outer suites passed 217 tests with 1,166 assertions and 21 environment-dependent skips.

The binding requests in this test came from its product HTTP client. Verification of pairing in Chromium's native UI, OS input in A and simultaneous SDK effects in B belongs to the two-window journey.

## Authenticated native command delivery

The same checks were repeated at `f97feda` with the native command broker integrated. The two real Go Dex tests passed with 164 assertions, and the outer suites passed 221 tests with 1,186 assertions and 21 skips. Typechecking and both test commands above exited 0. The two focused broker and control suites separately passed 12 tests with 99 assertions.

The Linux HTTP test used two real Chromium profiles and verified each owner's pages before pairing. It then exercised the paired product HTTP handoff with an explicit protocol peer standing in for the native consumer. The peer received the caller's request ID and authenticated principal, returned a result, and retried its acknowledgment. A foreign authenticated user was denied before and after the valid acknowledgment. Invalid event cursors and error messages were rejected. Focused tests also verified that waiting for an undelivered command expires at the caller's deadline and that loss of a result after delivery returns an unknown outcome without replaying the effect.

Native browser-process restart without a product service restart still needs its own instance fence and end-to-end verification.

## Linux browser regression after integrating the command broker

At 2026-12-02 00:31:59 UTC the approved Linux x86_64 worker ran `scripts/verify-linux.sh` on clean public revision `aeedd2545fd29ddcf2123a672f3e539ca012ab6c` with Bun 1.4.2, `CLOUD_CHROME_TEST_REQUIRE_ATOMIC_MOVE=1`, and `CLOUD_CHROME_TEST_CHROME_BINARY` pointing to the fork executable with SHA-256 `ecf77577bb68fa60c90d59299fd3bd551aafc98b3302a5f0997f1b3f17a766ca`. The expected outcome was successful typechecking, passing outer tests and a passing real-browser suite with atomic moves required.

All three stages exited 0. The outer suite passed 221 tests with 1,186 assertions and 21 skips. The browser suite passed all 34 tests across 15 files with 464 assertions in 357.51 seconds. This run covers the existing Linux fork executable. The newly developed native consumer and viewer changes still require fresh binaries and their own authenticated acceptance run.

## Browser process replacement at the product boundary

On December 2, 2026 the approved Linux x86_64 host tested revision `670a26e` with the Go Dex fixture, Bun 1.4.2 and the fork executable identified above. The three commands at the top of this file exited 0. The two Dex integration tests passed with 170 assertions. The outer suite passed 222 tests with 1,201 assertions and 21 environment-dependent skips.

With the product service running continuously, the authenticated owner registered a local profile and submitted a second browser instance ID with the previous channel token. The expected and observed behavior was a one-step runtime generation increase and rotation of the channel. Retrying the identical request recovered the same new channel. The old instance received HTTP 403 when polling for a command. The focused product gateway test also checked the owner’s human lease, its incremented epoch and rejection of an old instance attempting to bind again. The cross-team Dex test supplied both instance IDs as a protocol client. A real fork process restart and subsequent agent regrant are still outstanding.

## Secure WebSocket from the native viewer

On December 2, 2026 the approved Linux x86_64 host launched fork executable `ecf77577bb68fa60c90d59299fd3bd551aafc98b3302a5f0997f1b3f17a766ca` with a disposable headless profile, the CloudChromeRemoteViewer feature and a configured HTTPS worker origin. A loopback Bun TLS fixture presented a disposable certificate whose public key was pinned for this browser. The real `chrome://cloud-chrome-remote/` document opened the corresponding `wss://` viewer socket with a synthetic subprotocol. The fixture required the native viewer origin and exact subprotocol. The expected two-way frame exchange succeeded. The first attempt evaluated during initial navigation and lost its execution context. Repeating after the WebUI document loaded succeeded. This transport check used synthetic frames. Product-issued tickets, real streaming pixels and authenticated reconnect remain part of the paired journey.

## Mac native compiler failure and corrected package inputs

On December 2, 2026 the hosted Apple Silicon build of `f4cf528` failed in the targeted native compilation stage. The input monitor and sidebar browser test were expected to compile. Clang rejected the nonvirtual base destructor override, lookup of Chromium Views types inside the product namespace, and a focus call absent from the pinned OmniboxView interface. The action exited 1 before app launch. [Mac build failure](https://github.com/W3DevTech/cloud-chromium/actions/runs/46769057080).

Revision `61b8b12` removes the invalid override, explicitly qualifies the Chromium Views types and uses the pinned OmniboxView focus API. A Linux Clang translation unit including the corrected native monitor header and real omnibox header checked the concrete client type and focus signature with exit 0. The complete revised source patch round-tripped against the public Chromium gitlink and has SHA-256 `3bd0eca5abe40a4ba4f3e54d3cba3705f0a4443456fc85852a6b36853cea49fd`. The two-platform attempt using the previous source was superseded. Only the replacement hosted Mac compiler, app launch and native tests can establish the Mac result. [Paired replacement build](https://github.com/W3DevTech/cloud-chromium/actions/runs/46783354484).
