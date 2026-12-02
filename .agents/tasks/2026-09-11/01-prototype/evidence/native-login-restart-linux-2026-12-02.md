# Client-only native login and restart journey on Linux

## Run identity

On December 2, 2026, the approved Linux x86_64 host ran the current client-only
native login journey with the release-candidate Chromium bundle. The harness
source was public revision `a57d9fa06d3df0f1955418f0d0036691348ee696`:

| Input | Identity |
| --- | --- |
| `tests/integration/native-login-smoke.ts` | SHA-256 `ea8f3469af31274d8c71b191ce774ced8bc50bae115ae4b3766417c5e522f066` |
| `tests/fixtures/native-viewer-page.ts` | SHA-256 `2c7de824e0780bf9979cae668d03cfcb44d78c1a1ce755fdb7c711fdf61a64bf` |
| `tests/fixtures/native-viewer-server.ts` | SHA-256 `ef3a1c625e4f52e7b8508e0ba32d8932ef034b912f093c5fa781be68e384aeab` |
| Staged `chrome` | SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8` |
| Bundle `SHA256SUMS` | SHA-256 `3237b97b4ac3f0d7b94a69eede3a7d6073725dfcb1420ebda4bf418f714e3e0c` |
| `build-provenance.json` | SHA-256 `b39c37b1baae8af2ab25148ad702d235d13fab6e3431ebb19194281b09574348` |

The staged bundle reports Chromium `155.0.8052.0`. Its pinned fork base was
`f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`, tracked source diff SHA-256
`56c654d21be8bf1d6b342d972ff42fb5d90be76ab18c0042ee4c644669658fb1`, and
untracked source SHA-256
`0a7589f33d93ff16d8933c62f88711345d674ce9a64e0a0e1f753cfede9a6215`.
The build provenance records outer source head
`579b6fb9b86529d428b736cfcd2a3dfa6343c843`. The bundle checksum command
`sha256sum --check --quiet SHA256SUMS` exited 0.

## Command and locality

The exact test command was:

```sh
bun tests/integration/native-login-smoke.ts --client-only --restart-checks
```

It ran as a non-root user inside the `ccnr` network namespace and a private
mount namespace, using a private 1 GiB temporary filesystem and an overlay of
the checksummed bundle. A private runner supplied the test-only Dex, TLS, SSH,
and browser paths without printing their credentials. It set
`CLOUD_CHROME_TEST_CHROME_BINARY` to the staged executable and invoked the
command above. The test used a real Go Dex issuer, the TLS product gateway,
and a separate Chromium worker process over the isolated test network. Client
and worker were on the same approved Linux host; this was not hosted Mac or
cross-host acceptance. The combined stdout/stderr log and the private fixture
remain in local scratch; no credential or fixture content is included here.

## Results

| Check | Expected | Observed |
| --- | --- | --- |
| Dex sign-in and native viewer | Authenticate without renderer-held product authorization; deliver trusted input to the visible worker page | Passed. Product requests remained on the pinned TLS origin; the renderer saw no product authorization header. |
| Input latency | Seven changing inputs; p95 below the 1,000 ms budget | Passed. Dispatch p50/p95: 155/195 ms; viewer-title: 386/452 ms; visible frame: 513/631 ms. The largest measured animation-frame gap was 102 ms. |
| Clipboard and file transfer | Keep host clipboard isolated; upload and download exact bytes | Passed. No worker copy/paste events were observed; selected upload and downloaded bytes matched the fixture exactly. |
| TLS gateway interruption | Reconnect to the same Space, page, and runtime | Passed. Reconnected in 678 ms after reconnect was requested. |
| Control-plane restart | Reject the previous runtime generation without a ticket; require fresh sign-in and restore viewer control | Passed. The old viewer request returned HTTP 409 `RUNTIME_REPLACED` with no ticket. A fresh product session reopened the Space, and trusted input reached the reopened worker page. |
| Logout and teardown | Revoke the active product session and clear the viewer session | Passed. |
| Full invocation | All client-only restart checks pass | Exit 0. Summary: 24 authenticated product requests, all TLS-pinned; 6 observed viewer-session requests; five WebSocket upgrades returned 101. |

The combined stdout/stderr artifact remains in local scratch as
`native-login-current-final27.log` (SHA-256
`13e814ba5137a28f16bfcf89a2376b818cf42f5b8fe95c3d75d9d83f1d9331f2`); it is
not copied into the repository. This report contains only sanitized results.
The run covers the Linux client-only gateway and control-plane restart path.
It does not claim macOS, cross-host, or authenticated two-Space acceptance.

## Moving the live viewer to a second network path

On December 2, the approved Linux x86_64 host ran the sandboxed, checksummed client described above with a new browser profile and a separate worker process. The test used two veth pairs with distinct subnets between the client and a relay namespace. Loopback forwards preserved the pinned TLS origins for the real Go Dex issuer and product gateway. The source checkout was `40541a8` plus this harness change. The executed `native-login-smoke.ts` had SHA-256 `a70784a1b60f60d0483c8beb52a6a22f27c6ea4be4a6e2f92422ff8c69fc5990`.

```sh
bun tests/integration/native-login-smoke.ts --client-only --restart-checks --network-change-check
```

With the authenticated viewer streaming, the switch helper signaled a privileged supervisor in the disposable client namespace. The supervisor replaced the route to the fixed relay address with a route through the second interface, closed the old TCP connections to that address with `ss -K`, and brought the first client link down. It verified the worker's TLS health endpoint over the second link before returning. The relay recorded nine connections to the product endpoint from subnet A and six from subnet B. The gateway and worker stayed up during the switch. Cleanup removed the test interfaces, relay processes and client namespace.

| Check in the combined run | Observed |
| --- | --- |
| Seven changing inputs before interruption | Visible-frame p50/p95 of 467/590 ms |
| Restart of the product TLS gateway | Same Space, page and runtime recovered in 958 ms from the reconnect click |
| Change to the second network path | The disconnected viewer hid the old frame. A new WebSocket and higher stream generation restored the same Space, page and runtime in 559 ms from the reconnect click. A trusted click reached the worker's original page. |
| Subsequent control-plane restart | Previous generation rejected, fresh sign-in and trusted input on replacement runtime passed |
| TLS and session isolation | 26 authenticated requests stayed on the pinned product origin. Six WebSocket upgrades succeeded. The renderer saw no product authorization header. |
| Full command | Exit 0. Combined log SHA-256 `ba1c0596e511193bdb4c8f14eadfba8516fbdb795cc06a190807cf1193c55101`. |

A separate switch-only run also passed (520 ms recovery, 604 ms visible-frame p95, exit 0). The timings start at the explicit reconnect action. These runs cover a real Linux network path change on one host. The hosted Mac uses the private WireGuard workflow for its own acceptance.

## Registered viewer timing report

On December 2 the Linux x86_64 client and worker used the checksummed `c0a0df62…a0c8` fork and a fresh private Go Dex fixture. The client ran `bun tests/integration/native-login-smoke.ts --client-only --restart-checks` with the report patch on `d689123`, a pinned HTTPS gateway, and private SSH forwards. The report records timing values and phase names. The seven input-to-visible-frame observations were 861, 905, 825, 821, 769, 652 and 830 ms. Median was 825 ms and p95 was 905 ms, within the 1000 ms target for this run. Explicit disconnect and reconnection, including confirmation of the browser title and active session, took 675 ms. Recovery after a gateway restart took 1026 ms. These recovery durations have separate measurements and no input-latency threshold. [Timing artifact](native-viewer-timings-linux-2026-12-02.json).

The remaining control-plane restart failed because the private local fixture helper used different ports from the running worker. This run records successful input and gateway phases and a failed overall journey. It ran on the approved Linux machine. The GitHub workflow will collect the same report from the packaged Mac during acceptance.

Three subsequent measurements used the same fork, Bun entry point and report diff (SHA-256 `030a101b1bd714235b95e1d379ad37ba9b3fe0732d4d37170b767bc23e022c28`). They used private SSH forwards on the approved x86_64 Linux machine. The network path stayed fixed. [Per-input timings and recovery observations](native-viewer-repeat-linux-2026-12-02.json).

| Run | Visible frame p50 / p95 | Same-runtime reconnect | Gateway restart reconnect | Outcome |
| --- | ---: | ---: | ---: | --- |
| Corrected fixture ports | 669 / 805 ms | 1065 ms | 889 ms | All journey assertions reached teardown. The shell exit code was not captured. |
| Missing fixture path in wrapper | 1645 / 2003 ms | 1944 ms | 993 ms | All seven inputs exceeded 1000 ms. Later the wrapper omitted the restart fixture path. Exit 1. |
| Complete repeat | 673 / 934 ms | 816 ms | 829 ms | All seven inputs met the threshold. Clipboard, files, restart, fresh authentication, trusted input, stale-generation rejection and sign-out passed. Exit 0. |

The full repeat ran `bun tests/integration/native-login-smoke.ts --client-only --restart-checks` with the fixture directory supplied, a fresh browser profile and a writable private temporary directory. The private gateway recorded 28 requests to the pinned origin, six viewer-session requests and five WebSocket upgrades. The renderer observed no product Authorization header. The private report, command output and captured exit code live under `/data/cc-r1-measurement.RkLNZ9/explicit-exit-3/`. These runs show material variation on the same host. The cause of the slower run has not been isolated.

### Opening a persisted stopped worker from the signed-in client

On December 2, the approved Linux x86_64 machine reproduced a client-only failure with a persisted Space at runtime generation 9. The store reported `stopped`. The unmodified client at `90f74c7` completed native Go Dex sign-in, submitted the startup scope and timed out waiting for an authenticated surface (exit 1). The client and worker used private fixture ports with pinned TLS, a separate client network namespace and SSH for fixture management.

The corrected acceptance client uses its observed browser-owned session to request the existing product runtime-open operation, checks the returned Space ID, running state and lease generation, and uses that lease to connect the viewer. The first corrected run reopened the Space, passed trusted input, clipboard, exact-byte files and gateway recovery, then failed the explicit old-session revocation assertion after a purported control-plane restart (exit 1). The fixture's recorded service PID was stale. The replacement process failed to acquire the existing state lock, while the older service still answered health checks. The old helper also read the previous startup record from an append-only log.

The restart helper now checks the recorded process's service entry point and fixture state path before signaling it. It requires the replacement's own startup record and health checks before publishing its new scope. With the stale PID in place it exited 1 before signaling. After verifying the process that held the fixture listener and state path, the operator restored the correct PID file. The helper restarted that service and returned 0.

The full repeat ran `bun tests/integration/native-login-smoke.ts --client-only --restart-checks` without supplying initial epoch or generation variables. It opened the stopped Space, delivered all seven visible inputs (p50 686 ms, p95 740 ms), reconnected in 723 ms and recovered from gateway restart in 1,133 ms. Control-plane restart revoked the previous session. The fresh browser sign-in verified rejection of the old runtime generation, reopened the correct worker, delivered trusted pointer input and revoked the session on viewer teardown. Exit 0. TypeScript checking, shell syntax and whitespace checks passed.

The client executable SHA-256 was `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`. The acceptance client and restart-helper diff on public base `4bd967a` had SHA-256 `e0cbbc3020773ef594856698f0e1aa230d3fae8487b8329a2554f985c91925ec`. The Linux fixture helper used its own isolated ports. The successful combined log SHA-256 was `bd12915891c8696e5388a35c85e04429a5a62301a34ee1ee74767f512b290ee9`. This was a Linux client reusing a test worker on the approved machine. The hosted Mac and Ubuntu jobs will test their own binaries and network.

### Selecting a local tab and a connected cloud tab in the native sidebar

On December 2, the signed-in Linux client opened a separate ordinary local tab while viewing its authenticated Linux worker. It located both native tab chips by their accessibility roles and names. The cloud chip displayed the remote title and control availability. The measured centers were stacked vertically. A physical XTest click on the local chip made the local document visible and hid the cloud viewer. Clicking the cloud chip returned to the original Space, page and runtime, with the local tab hidden. Both selections kept the same X11 window focused. A trusted click through the restored interactive surface reached the worker's original field.

The full command `dbus-run-session -- bun tests/integration/native-login-smoke.ts --client-only --restart-checks --sidebar-tab-check` exited 0 with private HTTPS, SSH forwards and a separate client network namespace. The real fork executable was `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`. The client ran the sidebar test diff `d5fb51f1c9d2c959c64b68088194dab746c1a58d75e26be9dbec41eb7797b52d` on public base `3dde3a2`. The shell log SHA-256 was `29bda2ea948b3f4b0ae5f341810093fc55bfa82f65d1060ac6347d69166d90cc`. All seven visible inputs completed, with p50 615 ms and p95 688 ms. Gateway restart reconnected in 884 ms. Control-plane restart fenced the old generation, and the reopened viewer again accepted trusted input.

The initial standalone attempt could not locate the native local tab without activating the accessibility bus in the browser. A run with both accessibility settings reached and passed both tab clicks but exceeded the existing latency threshold at 2,035 ms. A separate client-only attempt that enabled the accessibility bus without forcing Chromium accessibility also timed out locating the tab. The verified repeat used both settings and excluded web-document descendants from tab lookup. The packaged Mac journey exercises the same tab selections through macOS Accessibility and Quartz.

### Typing across local and cloud sidebar selections

On December 2, the approved Linux host ran `dbus-run-session -- bun tests/integration/native-login-smoke.ts --sidebar-tab-check` with accessibility enabled, a private Go Dex issuer, and fork executable SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`. The candidate used outer `64f5aeb` and patch SHA-256 `746f934fbef0cb4e43e982986ca39fb78d4b3b2c59290136e90e6b58ca639c6a`.

The test first focused the worker's text field. After clicking the ordinary local tab in the native sidebar, a trusted content click focused its field and XTest typed a unique marker. Only the local field received it. After selecting the cloud tab again, the worker still reported its original focus state. A distinct edit through the registered viewer arrived in the worker field with its exact value. The local field kept its own marker, the window retained focus and the cloud Space, page and runtime stayed the same. The standalone journey exited 0 with visible-frame p95 of 917 ms. Private raw log SHA-256 `e52ec1322178998fb024f95e27d9122d1e366f89c46e856445a452cacfac8be7`. The packaged Mac workflow includes this check in the native viewer journey.
