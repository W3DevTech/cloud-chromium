# WP-07 per-tab WebRTC baseline

Date: 2026-12-02. Platform: approved Linux x86_64 host, kernel 6.8.0-136-generic, isolated Xvfb 2200×900×24.

## Reproduction and identity

The runnable harness is [`tests/integration/webrtc-tab-capture-smoke.mjs`](../../../../../tests/integration/webrtc-tab-capture-smoke.mjs). It uses Bun, Xvfb, and a verified fork Chrome binary. From the repository root:

```sh
CLOUD_CHROME_TEST_CHROME_BINARY=/path/to/verified-bundle/chrome \
  xvfb-run -a -s '-screen 0 2200x900x24 -nolisten tcp' \
  bun tests/integration/webrtc-tab-capture-smoke.mjs
```

The harness defaults to enforcing SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`; a different reviewed executable can be pinned with `CLOUD_CHROME_TEST_CHROME_SHA256`. It verifies the executable before launch, creates fresh temporary browser profiles, and removes them after each run. Optional `CLOUD_CHROME_TEST_TEMP_DIR` selects a temporary directory, and `CLOUD_CHROME_TEST_KEEP_ARTIFACTS=1` preserves the synthetic profiles for diagnosis.

Test source SHA-256: `cd50cc81e848313c19d9795cc4ba01182f11c522d2044c415f0076d4fcdb9999`. Outer checkout at integration: `5c9cda3a688f833751a6fce9601680a40d848dc9`. Executable SHA-256: `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8` (Chromium 155.0.8052.0). Source/build provenance (separate from that executable digest): Chromium HEAD `865762b814787c735817046177fc5ba300674b8a`, staged source tree `2f4d17f6269d048ebfbfb4b0949b0a4265ffbdd2`, build overlay patch SHA-256 `3a8d456a213db310f86192050a761aad50cb8ee8083360979324d800f77f5ee8`.

## Method and results

Each run launched two Chromium processes with separate fresh profiles: a sender with a synthetic capture tab and controller tab, and an independent receiver. A local Bun server bound to `127.0.0.1` served the fixture and relayed SDP only. The peer connection used `iceServers: []`; its nominated local and remote ICE candidates were both host candidates. No STUN/TURN service or external peer was used.

The sender called `getDisplayMedia({video:{frameRate:30},audio:false})` from a trusted button click. Chromium's `--auto-select-tab-capture-source-by-title=WP07 Synthetic Capture Tab` selected the same-process test tab. After setup, `getSettings()` reported `displaySurface: browser`; sender and receiver RTP stats both reported 800×600 and VP8. In one run, the immediate track settings briefly showed the virtual display size; the harness checks the settled track settings against encoded dimensions before passing.

The fixture's color button was clicked with CDP `Input.dispatchMouseEvent`; its page handler confirmed `event.isTrusted`. The click updated a solid-color sentinel and sent its timestamp and expected color over a WebRTC data channel. The receiver measured click-to-first-matching-color on decoded video frames. This is a trusted renderer event, not a physical host input event. Each run required 24/24 valid clicks and decoded transitions; six runs passed, for 144 samples.

| Run | p50 | p95, nearest rank | Min–max | Duration | Encoded frames / average rate | Bytes sent |
|---|---:|---:|---:|---:|---:|---:|
| 1 | 328 ms | 387 ms | 298–398 ms | 10.29 s | 47 / 4.57 fps | 125,889 |
| 2 | 323 ms | 349 ms | 283–350 ms | 9.84 s | 49 / 4.98 fps | 137,721 |
| 3 | 349 ms | 416 ms | 308–427 ms | 10.54 s | 50 / 4.75 fps | 163,850 |
| 4 | 317 ms | 1,337 ms | 268–1,379 ms | 12.13 s | 49 / 4.04 fps | 122,113 |
| 5 | 324 ms | 369 ms | 292–1,471 ms | 11.14 s | 50 / 4.49 fps | 166,814 |
| 6 | 329 ms | 485 ms | 287–1,392 ms | 11.29 s | 50 / 4.43 fps | 138,189 |
| Combined | 329 ms | 428 ms | 268–1,471 ms | — | 295 / 4.52 fps | 854,576 |

The requested track rate was 30 fps; observed encoded rate across each interactive sequence was 4.04–4.98 fps. This is a short interaction workload, not sustained video throughput. Five of six runs had p95 below 500 ms; run 4 had a 1,337 ms p95 and the sample maximum was 1,471 ms. The pooled p95 should not hide that run-to-run tail variation.

## Comparison and scope

The current authenticated Linux browser-restart journey measured 513/631 ms JPEG input-to-visible-frame p50/p95. [JPEG viewer evidence](native-login-restart-linux-2026-12-02.md). The WebRTC baseline's pooled median and p95 are lower, but one of its six run-level p95s exceeded one second. These figures are directional, not an apples-to-apples transport comparison: this test is same-host, synthetic, host-candidate-only, and decodes directly in a second browser, without product authorization or the registered viewer's capture/dispatch path. It does not test relay or blocked UDP, packet loss, bandwidth limits, reconnect, CPU/GPU/memory, text clarity, or video quality.

This diagnostic does not establish product grants, leases, expiry, authorization, production signaling, viewer input policy, or integration with the existing Cloud Chromium viewer. It does not justify promoting WebRTC or selecting a fallback.
