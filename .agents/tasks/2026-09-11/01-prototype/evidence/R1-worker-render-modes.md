# Linux worker rendering modes

On December 1, 2026 UTC, the approved Linux x86_64 machine ran the same moving canvas and text fixture against two fresh Chromium profiles. The staged fork executable SHA-256 was `d82389eab03a3e113c1b83b96a9081c01a52794942d7ee1461017617ad5279a3`. Both runs used Bun 1.4.2, an 800 × 600 viewport and the same authenticated loopback viewer endpoint. The local process ran as root with the browser sandbox disabled for this comparison. The hosted workflow runs the packaged worker as the runner user.

Command from the repository root:

```sh
CLOUD_CHROME_TEST_CHROME_BINARY=/path/to/chrome xvfb-run -a bun tests/integration/worker-render-modes.ts
```

The check requires successful source navigation and resize, the negotiated document-tagged JPEG protocol, twelve 800 × 600 JPEG frames, and visible change between images. It consumes frame data in memory and prints aggregate measurements. Exit 0 for both modes.

| Mode | Browser and service startup | Viewer request to first packet | Distinct images / packets | Received packets/s | Payload kbit/s |
| --- | ---: | ---: | ---: | ---: | ---: |
| Headless | 7,215 ms | 398 ms | 12 / 12 | 4.09 | 378.34 |
| Headful under Xvfb | 7,827 ms | 375 ms | 12 / 12 | 4.07 | 375.01 |

Rates cover the eleven intervals following the first packet. Payload size includes the twelve-byte document tag and excludes WebSocket, TLS, and IP headers. First-packet time includes viewer grant issuance. These measurements cover the existing worker capture path on loopback. Mac display latency, hosted bandwidth, loss, text clarity and video behavior require separate checks. The hosted Ubuntu job repeats the comparison after the Mac journey and saves its own measurements.

### Native capture pacing

On December 1, 2026 UTC, the Linux machine ran the four Chromium `CaptureScreenshotTest` cases selected by `scripts/verify-linux.sh` under Xvfb with `--test-launcher-jobs=1 --test-launcher-retry-limit=0`. The `content_browsertests` executable SHA-256 was `1ff4acceeb8f23dbe907bf5c0bbd106be0b4ed22f5c7b696f41987fe44a0e789`. The no-sandbox option was required for the local root process. All four passed, exit 0. They exercised repeating an unchanged surface, paced backpressure, idle behavior without an explicit frame rate, and sending the last repaint. [Observed native outcomes](native-capture-results.json).

### Release candidate on December 2

The same command ran at outer revision `52098f9` on the approved Linux machine against the staged fork executable with SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`. Both modes delivered 12 distinct 800 × 600 images in 12 packets after navigation and resize. Exit 0.

| Mode | Browser and service startup | Viewer request to first packet | Received packets/s | Payload kbit/s |
| --- | ---: | ---: | ---: | ---: |
| Headless | 6,804 ms | 307 ms | 4.09 | 377.22 |
| Headful under Xvfb | 7,353 ms | 369 ms | 4.09 | 376.27 |

These measurements use loopback on the Linux host. The hosted workflow repeats the same command on Ubuntu after the Mac client journey.

### Bandwidth, delay and loss on the viewer connection

On December 2, the approved Linux host used the same fork binary and viewport as the release-candidate check above. The outer revision was `0a84b6a` with the fixed render-test port introduced in this revision. An isolated network namespace applied a 2 Mbit/s rate, 20 ms delay and 5% random loss to TCP packets in either direction on the control-plane/viewer endpoint. Chromium's DevTools and fixture connections used unshaped ports. Both modes received 12 distinct images in 12 packets. The kernel reported four drops and 117 packets sent through the shaped queue across the two modes. Exit 0.

| Mode | Startup | First packet | Received packets/s | JPEG payload kbit/s |
| --- | ---: | ---: | ---: | ---: |
| Headless | 6,707 ms | 395 ms | 4.05 | 373.90 |
| Headful under Xvfb | 7,085 ms | 719 ms | 4.10 | 378.60 |

From the repository root on the approved Linux host, with Bun, Xvfb, iproute2 and the fork executable selected, run the following with network namespace privileges. Each filter matches the viewer endpoint and the namespace is discarded when the command exits.

```sh
export CLOUD_CHROME_TEST_CHROME_BINARY=/path/to/chrome
export CLOUD_CHROME_TEST_RENDER_CONTROL_PORT=41327
unshare -n -- bash -eu <<'SH'
ip link set lo up
tc qdisc add dev lo root handle 1: prio bands 3 priomap 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0
tc qdisc add dev lo parent 1:3 handle 30: netem delay 20ms loss 5% rate 2mbit
for field in src_port dst_port; do
  tc filter add dev lo parent 1: protocol ip flower ip_proto tcp "$field" "$CLOUD_CHROME_TEST_RENDER_CONTROL_PORT" flowid 1:3
done
trap 'tc -s qdisc show dev lo' EXIT
xvfb-run -a bun tests/integration/worker-render-modes.ts
SH
```

### Text in the received JPEG

On December 2, the approved Linux host ran the loopback command from outer revision `2a9b8a5` and the shaped command from `f126bbe`. Both used the same updated harness (SHA-256 `202ae7512618b26897e6f1329ee888233e4dde0874058fe3ec71ca138f23ee8b`). Both used the staged executable `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8` with the corrected content component `dfe784487d8e58f5b8903f85b318085fba74bbd7fe4b93853d268df601087b7a`. The synthetic fixture drew 12 px monospace and 16 px sans-serif black text on white and supplied its original 320 × 40 canvas raster. FFmpeg decoded the matching region from the last received JPEG. The test required at least 95% of decoded dark pixels to match the original text (precision) and at least 95% of the original dark pixels to survive capture (recall). Both images used the same intensity threshold of 128. This check covers the selected fonts, sizes and viewport at the worker's native resolution.

| Connection and mode | First packet | Received packets/s | Matching dark pixels / source / decoded | Precision | Recall |
| --- | ---: | ---: | ---: | ---: | ---: |
| Loopback, headless | 281 ms | 4.10 | 1427 / 1466 / 1449 | 98.48% | 97.34% |
| Loopback, headful Xvfb | 394 ms | 4.10 | 1427 / 1466 / 1449 | 98.48% | 97.34% |
| Shaped loopback, headless | 1467 ms | 2.80 | 1427 / 1466 / 1449 | 98.48% | 97.34% |
| Shaped loopback, headful Xvfb | 664 ms | 4.05 | 1427 / 1466 / 1449 | 98.48% | 97.34% |

Every configuration received 12 distinct images and the two commands exited 0. Netem recorded ten packet drops across the shaped runs. As a negative control, shifting only the decoded crop one pixel horizontally made the headless check fail its glyph assertion with exit 1. The hosted runner will record its own measurements when the packaged Mac journey reaches the worker rendering comparison.

### Worker process resources after twelve frames

On December 2, the approved Linux host ran the unshaped command above at outer revision `5c3df8c` plus this sampler change, using the same staged browser and corrected content component. It recorded one sample for the Chromium descendants of each mode's own control-plane process before decoding the diagnostic text crop. Both fresh profiles delivered 12 distinct frames and passed the glyph checks. The command exited 0.

| Rendering mode | Live Chromium processes | Sum of resident memory (KiB) | Sum of user and system CPU time (seconds) |
| --- | ---: | ---: | ---: |
| Headless | 10 | 4,196,896 | 45.95 |
| Headful under Xvfb | 10 | 4,333,132 | 48.39 |

Resident memory includes shared pages counted in multiple processes. CPU time is cumulative for the live processes since launch, including startup and navigation. These are endpoint samples for one workload. The sampler also passed a scope check with a CPU-consuming child and an unrelated process tree (one process and 0.29 CPU seconds versus zero processes and zero seconds). The hosted resource TSV adds `chrome_sum_cpu_seconds` to each measurement on the Ubuntu worker.

## Final staged Linux worker, December 3

At 06:33 UTC on the approved x86-64 Linux worker, an unprivileged user ran `xvfb-run -a bun tests/integration/worker-render-modes.ts` from outer revision `25f712da719f712a6071ab8825cb9d4185435f2c`. Both runs used Bun 1.4.2 and the sandboxed staged Chromium executable with SHA-256 `97738d7df24c6e66ffc6e2aaa9ea33713f617a0d6713d64f989c146f7faf52f0`. The expected and observed exit status was 0. Both modes delivered 12 distinct 800 × 600 JPEGs in 12 packets. Against the fixture glyphs, both achieved 98.48% precision and 97.34% recall, above the 95% threshold for each measure.

| Linux rendering mode | Startup | First frame | Steady frames/s | Payload kbit/s |
| --- | ---: | ---: | ---: | ---: |
| Headless | 8,058 ms | 723 ms | 4.10 | 556.60 |
| Headful under Xvfb | 8,591 ms | 676 ms | 4.09 | 555.84 |

Measurements cover the worker's local viewer connection. The packaged Mac journey measures input-to-visible latency across hosts separately. [Machine-readable results and worker resource samples](final-linux-render-modes-2026-12-03.jsonl).
