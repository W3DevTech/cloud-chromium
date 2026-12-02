# Authenticated product-stream phase observation

Date: 2026-12-03. Platform: approved Linux host, signed-in native fork client
and real Linux worker. Source: outer commit `707d7a09aabf3e3ac718dc5417b6e381090c60f4`
on public base `21fc967470116b9979023d3bebe753d084a853c2`; native package was
the staged Chromium 155.0.8052.0 bundle, SHA-256
`c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`.

## Method

The opt-in `CLOUD_CHROME_TEST_FRAME_PHASE_TIMING=1` probe observes the real
authenticated product stream. Worker timings use its monotonic clock for
`Page.captureScreenshot` through CDP completion (capture, JPEG encoding and
CDP round trip as one interval), Base64 decode, and product packet wrapping.
The control plane records frame-ready-to-send and send-attempt-to-accepted
intervals. A client probe installed before the product viewer listener records
packet arrival, `createImageBitmap` completion and synchronous canvas draw
duration. It matches frames only on a unique ordered combination of document
generation, surface revision and packet size. Ambiguous matches are excluded.
No page content, URL, credentials or identity is included in the report.

Command: `bun tests/integration/native-login-smoke.ts` with the opt-in flag,
private Go Dex issuer/credentials/CA, and the staged bundle above. The run
used an isolated profile/runtime and wrote a sanitized JSON report. Report SHA-256:
`57b989ebe71f470ff0ebc5eca807a9af01283a94f879e85fc8f9d445062a6666`.

## Results

There were 26 unique samples in each of the worker capture, server send,
renderer receive, image decode and canvas draw observations.

| Observed interval | p50 | p95 |
| --- | ---: | ---: |
| Worker screenshot capture + Chromium JPEG encode + CDP round trip | 207.867 ms | 372.144 ms |
| Worker Base64 decode | 0.124 ms | 0.198 ms |
| Product packet header wrapping | 0.088 ms | 0.110 ms |
| Server send wait | 0.138 ms | 0.352 ms |
| Same-host server send attempt to renderer message callback | 44 ms | 157 ms |
| Renderer `createImageBitmap` decode | 30.9 ms | 137.8 ms |
| Renderer message callback through canvas draw call | 39 ms | 147 ms |
| Synchronous canvas `drawImage` call | 0.6 ms | 0.7 ms |

The signed-in journey's visible-frame result was p50 871 ms and p95 1,734 ms
across seven input samples, so it failed the existing 1,000 ms p95 threshold.
Sign-in, handoff, input, clipboard, file upload/download, reconnect, gateway
restart and sign-out checks passed. The visible-frame failure is retained.

## Limits

The capture interval intentionally combines Chromium capture, JPEG encoding and
the CDP return path because this interface does not expose a defensible split.
The same-host send-attempt-to-renderer interval is an application-level elapsed
time, not pure network transit: it includes buffering/backpressure, transport,
OS scheduling and renderer dispatch. Sides on separate hosted Mac/Linux runners
have no shared monotonic clock; cross-host one-way latency is therefore omitted.
Per-side intervals remain available there. Canvas draw duration is not
compositor presentation time. The frame distributions cover stream frames
during the input samples but cannot be summed to explain the slowest visible
update without a unique input-to-frame causal association.

This verifies the measurement path and records one failing latency run; it does
not establish the latency target. The observer is opt-in and does not change the
stream protocol or image quality.
