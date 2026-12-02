# Initial remote-tab transport

The prototype's native viewer requests `document-jpeg-v1` from the worker over an authenticated WebSocket. The browser requests a ticket for the selected Space, page and runtime generation. The worker takes a JPEG from that tab and checks the frame, loader and viewport around capture. The viewer decodes one image at a time and retains the newest pending frame. A document or surface revision change invalidates the previously displayed control target.

The shipped product has no automatic transport switch. A closed socket puts the viewer into its disconnected state. Explicit reconnect requests a fresh ticket. The worker rejects an unknown requested frame protocol. The integrated Linux test covers visible input, reconnect and exact-byte file transfers. Some Linux runs exceed the 1,000 ms input-to-visible-frame budget. [Viewer evidence](native-client-linux-2026-12-02.md#standalone-linux-viewer-with-foreground-file-control).

Both headless Linux and Linux under Xvfb delivered distinct frames on the same animated fixture, including through a bandwidth-limited connection with injected packet loss. The results below measure received JPEG packets. Linux acceptance has since measured JPEG glyph clarity (precision 0.9848, recall 0.9734 for its stated fixture) and a live authenticated viewer transition to a second network path in 559 ms. Hosted Mac latency, network-path behavior, and text quality remain unmeasured; these Linux results do not establish Mac acceptance. [Rendering and network measurements](R1-worker-render-modes.md#bandwidth-delay-and-loss-on-the-viewer-connection), [JPEG text evidence](R1-worker-render-modes.md#text-in-the-received-jpeg), [Linux network-path evidence](native-login-restart-linux-2026-12-02.md#moving-the-live-viewer-to-a-second-network-path).

## WebRTC evaluation gate (2026-12-02)

A runnable Linux per-tab WebRTC baseline now exists, but it does not change the initial `document-jpeg-v1` choice or add automatic fallback. Across six same-host runs at 800×600, the synthetic capture measured 329 ms pooled p50 and 428 ms pooled p95; individual run p95s ranged from 349 to 1,337 ms, with a 1,471 ms maximum sample. Five runs had p95 below 500 ms. The requested 30 fps produced only 4.04–4.98 encoded fps during the short interaction workload. [WebRTC baseline and reproduction](WP-07-webrtc-tab-capture-linux-2026-12-02.md).

The current authenticated Linux browser-restart journey measured 513/631 ms JPEG input-to-visible-frame p50/p95. [JPEG restart evidence](native-login-restart-linux-2026-12-02.md). Those measurements are not directly comparable: the WebRTC baseline uses local host-only ICE candidates, synthetic input, and a second browser for decoding; it has no product authorization, registered viewer path, relay, loss, bandwidth, reconnect, resource, text-clarity, or sustained-video coverage. The observed WebRTC result is useful for follow-up, but it does not justify product promotion or a fallback policy. Keep JPEG as the initial transport until an integrated, comparable evaluation covers those conditions.

## Paired WebRTC and WSS video baseline (2026-12-02)

A second diagnostic compared direct WebRTC to VP8 `VideoEncoder`/`VideoDecoder` over SPKI-pinned local WSS, using the same captured 800×600 browser tab, fixture and trusted input. After readability cleanup, three final-source runs (72 paired clicks) measured pooled input-to-decoded-frame latency of 300/382 ms p50/p95 for WebRTC and 328/397 ms for WSS video. WSS application payload averaged 227,004 bytes per sequence versus 206,589 bytes in WebRTC's outbound RTP stats; the byte counters omit lower-layer network framing. [Runnable test and evidence](WP-07-webrtc-wss-video-compare-linux-2026-12-02.md).

The paired test also delivered a trusted 132-pixel scroll on both paths. Its thresholded pixel-mask text check found 12 px monospace precision/recall of 0.897/0.934–0.935 for WebRTC and 0.995–0.997/0.940–0.941 for VP8-over-WSS. For 16 px sans-serif, the corresponding ranges were 0.869–0.872/0.895–0.897 and 0.994–0.995/0.939. This check is not OCR and is separate from the product JPEG text result: the Linux JPEG rendering check measured 0.9848 precision and 0.9734 recall for its own glyph comparison. [JPEG text evidence](R1-worker-render-modes.md#text-in-the-received-jpeg).

The authenticated product JPEG viewer also passed moving the live session onto a second network path in 559 ms. [JPEG network-path evidence](native-login-restart-linux-2026-12-02.md#moving-the-live-viewer-to-a-second-network-path). That initial WSS run covered a direct local path without product authorization, lease handling, a registered viewer, network shaping or reconnect; it therefore does not replace the JPEG transport or add automatic fallback. Keep `document-jpeg-v1` as the initial transport pending an integrated comparison under those conditions.

## Authenticated JPEG frame timing on Linux

On December 2 the approved Linux x86_64 machine ran the native registered viewer, a separate Chromium worker, a real Go Dex login and a pinned HTTPS gateway. The test sent seven inputs and observed each color change in the presented viewer canvas. The replay measured 741 ms median and 958 ms p95, within the 1000 ms target for this run. An earlier instrumented run measured 808/1474 ms and exited 1. A separate replay measured 774/1005 ms and exited 1. The threshold failures remain part of the result. [Full timing samples for the passing replay](R1-jpeg-phase-linux-2026-12-02.json).

| Measured interval | Samples | Median | p95 |
| --- | ---: | ---: | ---: |
| Worker capture and Chromium JPEG encoding, including the CDP round trip | 22 | 204.7 ms | 338.5 ms |
| Worker base64 decode | 22 | 0.102 ms | 0.159 ms |
| Worker protocol header and JPEG buffer copy | 22 | 0.068 ms | 0.089 ms |
| Packet ready to server WebSocket send | 22 | 0 ms | 1 ms |
| Server send to client renderer message delivery on the same host | 22 | 49 ms | 159 ms |
| Renderer JPEG image decode | 22 | 30.8 ms | 117.5 ms |
| Synchronous canvas draw call | 23 | 0.6 ms | 0.8 ms |

Chromium returns the screenshot after JPEG encoding, so capture and encode share an interval. Delivery includes process wake-up and renderer event handling. The send and receive timestamps use the wall clock on one Linux kernel. The independent stage windows can contain different numbers of events. Twenty-two capture/send/receive observations had matching ordered document revisions, surface revisions and packet lengths. The canvas window also contained a draw from an earlier received frame. The draw interval ends when the canvas call returns. The input-to-visible measurement separately observes the changed pixels. The two-machine journey must measure end-to-end delay at the Mac client.

For reproduction, use a clean checkout of outer `1e96a2478a1b0f98c5a11ca6bec461c9cd0d305f`. Apply the [optional measurement patch](R1-jpeg-phase-diagnostic.patch), SHA-256 `9d65df4b3bd9caa78401b5b187fd56f97628cf855ff5e4c876995939fa617fc3`. Run `bun install` and `bun run typecheck`. Set the native browser, Go Dex issuer, CA and private credentials file as in the Linux login fixture. With a short private TMPDIR, run:

```sh
CLOUD_CHROME_TEST_FRAME_PHASE_TIMING=1 \
CLOUD_CHROME_TEST_LATENCY_REPORT="$TMPDIR/frame-timing.json" \
bun tests/integration/native-login-smoke.ts
```

The corrected patch omits correlated timings when any clock, frame alignment or timestamp check fails. The earlier diagnostic could label the interval omitted while emitting a partial estimate; that estimate was discarded. The published replay used Chromium binary SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`. Typechecking and the journey exited 0. Explicit reconnect took 635 ms and recovery after a gateway restart took 673 ms. The private command log and original report are under `/data/cc-dec02-incremental.XB5RB1/phase-replay.tUD8oM/`. Earlier client-only attempts against a separate SSH-forwarded fixture were declined before authenticated viewing and produced no frame data.

## Text in the authenticated viewer canvas

On December 2, the installed Linux fork rendered the synthetic worker text inside its signed-in viewer. After the seven latency inputs and navigation checks, the viewer opened a dedicated fixture with 12 px monospace and 16 px sans-serif text. The worker published the original 320 × 40 grayscale canvas through the forwarded fixture endpoint. The client waited until 32 visible marker cells in the decoded viewer canvas matched the current document's random 32-bit value. It compared dark pixels below intensity 128 and used a one-pixel-shifted crop of the same captured image as a negative control. The threshold was the existing 95% precision and 95% recall. This measures the chosen synthetic fonts at the decoded canvas resolution.

| Linux journey | Source / decoded / matching dark pixels | Precision | Recall | One-pixel shift precision / recall | Visible input p95 | Overall exit |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Standalone viewer and worker | 1546 / 1527 / 1507 | 98.69% | 97.48% | 47.68% / 47.09% | 1,032 ms | 1, latency threshold |
| Signed-in client in separate network namespace with SSH forwards and worker restart | 1507 / 1491 / 1467 | 98.39% | 97.35% | 47.33% / 46.98% | 768 ms | 0 |

The successful command was `dbus-run-session -- bun tests/integration/native-login-smoke.ts --client-only --restart-checks --sidebar-tab-check`. Both runs used Go Dex and Linux x86_64 fork SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`. The two fixture files had combined Git diff SHA-256 `bf8f28f75cc6ed3d9bc7dee69d3bac3d30df899781b20bf3633db209bc3cab4f` on public revision `4539299`. TypeScript checking passed. The fixture returned to its original page and matched the original blue pixels before upload, download and sidebar selection continued. The forwarded run completed gateway recovery in 641 ms, rejected the old generation after worker restart, accepted trusted input on reopen, and revoked the final session. Its private log SHA-256 was `52329fc17a1f556428fadf451a2c1dde5e555ecba9aae80131860c1483c55e37`. The hosted Mac job runs the same comparison and still needs its own measurements.

### Authenticated input with constrained bandwidth and packet loss

On December 2, the approved Linux machine ran `bun tests/integration/native-login-smoke.ts --bandwidth-loss-check` against Chromium 155.0.8052.0 (executable SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`) and Go Dex. The test candidate was based on `45bfcefb`, with bandwidth-profile patch SHA-256 `7867d5abf9fa9534fc05e85c50965f0b7fabea3c5322bf531aae4f51217c2d35`. Linux netem limited loopback to 1,024 kbit/s with 50 ms delay and 0.5% configured loss. The authenticated viewer measured seven trusted inputs by waiting for their corresponding change in the decoded canvas.

| Phase | p50 | p95 |
| --- | ---: | ---: |
| Adjacent unshaped control before | 488 ms | 593 ms |
| Constrained link | 2,125 ms | 2,828 ms |
| Adjacent unshaped control after | 505 ms | 542 ms |

The ordinary acceptance sample earlier in this run measured 653/1,284 ms and exceeded its 1,000 ms p95 budget. The full smoke therefore exited 1. The shaped samples are diagnostic. Typechecking passed, duplicate shaping was rejected, and the original queue configuration was restored. The public workflow applies the profile to the worker's WireGuard interface and records traffic counters. Standalone runs require loopback in a separate test network namespace. The packaged Mac result is pending.

A second run used a separate Linux network namespace containing the client, issuer and gateway. The test used the published measurement logic at `5f8a39b` and selected that namespace for the standalone gateway. The unshaped acceptance sample passed at 600/701 ms p50/p95. Adjacent controls measured 532/614 ms before and 557/595 ms after shaping. Under shaping the viewer measured 1,966/2,416 ms. The queue reported 1,208,647 bytes, 2,846 packets and 14 drops. The normal glyph comparison passed and its shifted negative control failed. The complete standalone smoke exited 0, including warm reconnect after gateway restart in 730 ms. Host and test loopback both showed their original queue settings afterward. [Numeric latency and traffic report](R1-constrained-input-linux-2026-12-02.json).

### Paint timing on an established viewer surface

On December 2 the approved Linux x86_64 machine compared the current worker’s two animation-frame waits before capture with a private candidate that waited one frame after it had already delivered an authenticated viewer’s current surface revision. The candidate kept two waits for a new revision and kept the document, frame, viewport and JPEG validation checks. Its real frame-scope suite passed three tests and 24 assertions, exit 0. TypeScript checking passed.

The four `dbus-run-session -- bun tests/integration/native-login-smoke.ts` runs used the same staged Chromium 155.0.8052.0 executable (SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`), a private Go Dex issuer, independent profiles and an isolated Xvfb display per run. A separate native compilation shared the host. Each run measured seven trusted inputs through the signed-in viewer and kept the existing 1,000 ms p95 limit.

| Start, UTC | Worker revision | Input to visible pixels, p50 / p95 | Journey exit |
| --- | --- | ---: | ---: |
| 18:26:33 | Current `ea949b8` | 1,604 / 1,816 ms | 1 |
| 18:28:58 | Candidate `1e73fda` | 1,600 / 1,959 ms | 1 |
| 18:31:08 | Candidate `1e73fda` | 1,616 / 2,315 ms | 1 |
| 18:33:43 | Current `ea949b8` | 1,507 / 1,617 ms | 1 |

All four runs exceeded the latency budget. The first candidate run also timed out waiting for marked composition text. The one-frame candidate showed no p95 improvement in this comparison. The released worker retains its two-frame wait. The private timing reports and test logs are under `/data/cc-dec02-incremental.XB5RB1/viewer-latency-comparison.SZbN6k/`. The hosted Mac and worker still require their own measurement.

## Signed-in viewer trace under CPU contention, December 2

The approved Linux worker ran private timing instrumentation against outer revision `c61b2b75ae9fee0c2aecd1fe2bf2aed4bcfa88b2`, staged Chromium SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`, and a fresh TLS Go Dex fixture. With private HOME, XDG and temporary directories, `CLOUD_CHROME_TEST_FRAME_PHASE_TIMING=1 dbus-run-session -- timeout 900 bun tests/integration/native-login-smoke.ts` exited 1. Agent handoff, owner recovery, file upload/download, viewer reconnect, gateway restart and sign-out completed. The 1,000 ms visible-frame gate failed.

| Elapsed from input | p50 | p95 |
| --- | ---: | ---: |
| Input dispatch completion | 302 ms | 417 ms |
| Worker title observed | 328 ms | 477 ms |
| Viewer title observed | 692 ms | 848 ms |
| Changed pixel observed | 1,119 ms | 1,707 ms |

All seven visible-frame samples in order were 1,045, 1,501, 1,321, 1,033, 1,707, 1,119 and 1,014 ms. The 14.3-second window contained 30 completed captures, 31 sends and 30 renderer draws. The screenshot command took 265/417 ms p50/p95. Client image decoding took 49/366 ms and the canvas draw call took 0.6/3.3 ms. CPU pressure (PSI some, avg10) ranged from 50.36% to 52.58% during measurement.

For the slowest sample, the worker title changed at 477 ms. The last draw before the observed pixel had a generation, revision and packet-size combination that occurred once at each measured stage. For this candidate frame, 743 ms elapsed from the observed worker title change until submission of the screenshot command. That interval can include a preceding capture, document and viewport checks, and paint waits. The frame format supplies no unique sequence and the stage counts differ, so the trace cannot establish exact pairing for every frame or determine which pre-screenshot operation caused the delay.

Private report SHA-256 `9aa73fb47a0baa472a869b8e21fbf201fcd282aa6fec9b280b81806bace3aa52`; diagnostic diff SHA-256 `ccec78bad59bfacf8e34ab9c739bdefc9b4997529b583cdff1b10c0b1395aba7`. Two earlier attempts failed during diagnostic report assembly and worker startup respectively. The three disposable issuer containers were stopped and their credentials removed.

### A completed screenshot lost at the verification deadline

A second private trace on the same Linux binary and outer revision timed every capture attempt in the signed-in journey. With the original capture and acceptance limits intact, the seven input-to-visible-frame samples were 1,191, 1,608, 1,282, 1,648, 1,486, 1,068 and 1,117 ms, giving 1,282 ms p50 and 1,648 ms p95. The test exited 1. Timing report SHA-256 `120ae7153c5789376aa00d80cffb3d8443d88ad7308de17838aea23c92eee42e`.

In the slowest sample, the viewer requested a refresh while attempt 31 was active. Its screenshot returned after 745.532 ms, leaving 4.523 ms of the 750 ms capture budget for the final document and viewport checks. The check rejected the attempt after 749.934 ms and the sampler sent no packet for it. Attempt 32 started immediately, repeated the checks and capture, and produced a frame. Two of 32 observed post-capture checks were rejected during this measurement window. The trace establishes the extra capture in this sample. The 1,000 ms acceptance gate remains open.

### Extra time for post-screenshot checks

The private Linux candidate kept the original 750 ms screenshot deadline and allowed up to 150 ms more for final document and viewport verification. On the same staged browser and outer revision as the capture trace, typechecking and four focused scope tests passed. Two complete signed-in journeys retained the 1,000 ms acceptance threshold and passed their functional checks.

| Post-screenshot allowance | All seven visible-frame samples (ms) | p50 | p95 | Journey exit |
| --- | --- | ---: | ---: | ---: |
| 150 ms | 582, 945, 733, 762, 959, 910, 1143 | 910 ms | 1143 ms | 1 |
| 0 ms | 905, 958, 1629, 1780, 687, 855, 887 | 905 ms | 1780 ms | 1 |

One candidate packet passed the final checks 2.237 ms after the original deadline. A separate screenshot command reached its own deadline at 750.453 ms before final verification started. CPU pressure differed between runs (PSI some avg10 of 0.81–1.00% for the candidate and 1.83–2.37% for the control). Both missed the target, so the public implementation retains the original deadline. Candidate diff SHA-256 `7281ca86987527ec9c4695078f1d8a43d5c8e7c26203034b460a1360d2e7e3f7`; control diff SHA-256 `26c832068ea6dac0168e81a4a73781e487aa37d0d6b394109710a87e28d96473`.

### Client graphics in the acceptance journey

The acceptance client at `acc7b48fb9ee636eacd56b971248f04f1c8c7e58` launches the packaged Mac with Chromium's default graphics settings. Earlier runs passed `--disable-gpu` on both Mac and Linux. The X11 Linux comparison continues to use that switch. The native latency report now records only the effective GPU compositing and rasterization states reported by the browser.

On December 2, the hosted arm64 Mac opened its installed Chrome 158.0.8127.89 twice in disposable profiles. The command-line and browser-level CDP probes confirmed the default launch reported both features enabled. The forced-software launch reported both as `disabled_software`. The two launches and cleanup passed, exit 0. This verifies the runner's installed browser settings; the packaged fork must report its own states during acceptance. [Hosted graphics comparison](https://github.com/W3DevTech/cloud-chromium/actions/runs/46958621107/job/143739948190).

A clean clone of the same public revision passed Bun typechecking. On the approved Linux machine, the staged fork (SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`) and a private Go Dex issuer ran `dbus-run-session -- timeout 600 bun tests/integration/native-login-smoke.ts`. Both graphics states were `disabled_software`. The seven visible-frame samples were 888, 831, 2876, 1700, 996, 881 and 845 ms. The run failed the latency gate with 888 ms p50 and 2876 ms p95, exit 1. The file journeys, exact-page SDK handoff, owner recovery, gateway restart (734 ms) and sign-out passed. The checkout stayed clean and the issuer was stopped and its credentials removed. Private timing report SHA-256 `6b5a64df49e30ceb2ded490cff3fc881bcb0afba119894a39678f137e28aacce`.

### Coalescing an input refresh during an old screenshot

A separate private trial tested dropping an unpublished periodic screenshot after a later input effect requested a refresh. It kept only one screenshot in flight and fully validated the next image. In one zero-grace control trace the old screenshot was already in flight at the input effect, returned 70 ms later and consumed another 207 ms in post-capture checks. The candidate exercised the early discard twice in one run and four times in the next. Focused scope tests and typechecking passed. The two candidate journeys measured 2079 and 2210 ms p95 and the adjacent control measured 2387 ms. All failed the unchanged 1000 ms target. The worst candidate sample did not use the early-discard path. The candidate remains experimental. Private diff SHA-256 `cefb2e3eacd25b218bb9ecd4c6a69012200304936421316dea180bbfcacedc91`.

### Renderer viewport sampling trial

On December 2, 2026 UTC, the approved Linux machine ran `dbus-run-session -- bun tests/integration/native-login-smoke.ts` with private Go Dex, a short temporary directory and the staged fork SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`. Both runs used outer base `ea54334d01aeb456ff970a15413a4295cc1caed8`. The candidate sampled the renderer viewport after two animation frames, then checked browser-observed frame identity and viewport after capture. Its runtime source diff SHA-256 was `13b5af8d72264a6a2999b599442d7078297951437590266019d98e707b995482`.

| Run | Seven trusted-input to visible-frame samples (ms) | p50 / p95 (ms) | Full exit |
| --- | --- | --- | --- |
| Public baseline | 628, 761, 600, 3265, 1114, 1359, 674 | 761 / 3265 | 1 |
| Private renderer sample | 855, 877, 922, 1043, 1070, 770, 810 | 877 / 1070 | 1 |

Both exceeded the 1,000 ms p95 gate and completed the same-page SDK handoff. One pair did not establish a repeatable performance gain. The candidate remains experimental. Earlier setup attempts with a long TMPDIR exited before measuring any input. [Worker startup diagnosis](i2-v2-cross-team-linux-2026-12-01/README.md#worker-exit-during-startup).

### Timing from a trusted renderer click

A second pair reversed the order of the previous trial and added measurement patch SHA-256 `23cefb41209da917853c269e348f39f45154909b0e61b165aaf2cd5d02289102` to both test fixtures. It observed the trusted click on the insert-text control in the Mac/Linux viewer test and measured elapsed time on the same renderer's monotonic clock until the expected canvas pixel appeared. The original timer still starts before the automation locates the control and delivers the input. Both timers ran on the approved Linux fork in these trials.

| Run order | Full input p50 / p95 (ms) | Renderer click to target pixel, in order (ms) | Full exit |
| --- | --- | --- | --- |
| Private renderer sample first | 869 / 1149 | 714, 929, 729, 934, 627, 611, 559 | 1 |
| Public baseline second | 870 / 2633 | 1030, 1656, 2457, 656, 519, 640, 594 | 1 |

The baseline's slowest pixel appeared 2,457 ms after the renderer received the trusted click. Automation setup explains only part of the full 2,633 ms observation. The private candidate again exceeded the full 1,000 ms budget. Both runs completed the remaining authenticated journeys. The fixture at `95b9c65` records the additional timing for the packaged Mac run. The production capture path still uses both browser-observed boundaries.

### Matched bandwidth, delay and loss on Linux

On December 2, the approved Linux machine gave the WebRTC UDP and WSS TCP media paths separate 1,024 kbit/s queues, each with 50 ms delay and 0.5% configured loss. The 800×600 synthetic fixture ran both transports against the same captured tab. The network namespace kept the automation connection outside the two shaped queues.

In the first constrained trial both paths decoded all 24 trusted clicks. Click-to-decoded-frame p95 was 498 ms for WebRTC and 671 ms for WSS. Neither decoded scroll image met the mean absolute pixel-error threshold, and the run exited 1. The final runner check passed scroll with p95s of 460 and 649 ms respectively. The queue counters confirmed packet drops on both media paths in each trial. The unshaped validation also showed substantial timing variation. These are capture and decode measurements. The authenticated JPEG viewer retains its own end-to-end gate and its selected transport. [Commands, samples and queue counters](WP-07-webrtc-wss-loopback-netem-linux-2026-12-02.md).

## Signed-in viewer on the staged Linux fork

On December 2, 2026, from 22:21:53 to 22:23:18 UTC, the approved Linux x86-64 host ran the product viewer and worker with the staged Chromium executable `f9c88b81ec971eac61ae9b817f616e573e550f18409c078733b4da9e02566373`. The clean test checkout was `d59a21c6ebe4c01660cb7ae028cee503a67185a0`. The product patch was `2e3e8c35dd0d29a96d7d9f0736efba1cb7d4171f40461688d81e283e132e25a7`. This run predates the keyboard-focus change. [Native source and bundle verification](native-client-linux-2026-12-02.md#final-drag-fix-linux-build-and-source-verification).

The command `dbus-run-session -- timeout 600 bun tests/integration/native-login-smoke.ts` used the private Go Dex issuer and CA, a short private temporary directory, the same browser executable on both ends and software rendering. The expected click-to-visible-pixel p95 was at most 1,000 ms. The seven measured samples, in order, were 734, 736, 691, 683, 672, 631 and 711 ms. Median latency was 691 ms and p95 was 736 ms. Measuring from the renderer’s trusted click event gave 616 ms p95. Sixteen compiler processes were active during sampling.

The full command exited 0. Sign-in, input, rendered glyphs, clipboard, upload and download, scoped SDK takeover, same-runtime reconnect, gateway restart, sign-out and viewer teardown passed. Reconnect after gateway restart took 714 ms. All 24 authenticated requests used the expected origin and the renderer received no product authorization. The earlier threshold failures remain evidence of variability. Packaged Mac input and the cross-host journey still require their own measurements.
