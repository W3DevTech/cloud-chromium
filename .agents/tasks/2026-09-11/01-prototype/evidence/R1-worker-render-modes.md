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
