# WP-07 paired WebRTC and WebSocket video comparison

Date: 2026-12-02. Platform: approved Linux x86_64 host, Chromium 155.0.8052.0, isolated Xvfb 2200×900×24.

## Reproduction and identity

Runnable test: [`tests/integration/webrtc-wss-video-transport-compare.mjs`](../../../../../tests/integration/webrtc-wss-video-transport-compare.mjs). It requires Bun, OpenSSL, Xvfb, and the verified fork browser. From the repository root:

```sh
CLOUD_CHROME_TEST_CHROME_BINARY=/path/to/verified-bundle/chrome \
  xvfb-run -a -s '-screen 0 2200x900x24 -nolisten tcp' \
  bun tests/integration/webrtc-wss-video-transport-compare.mjs
```

The test defaults to requiring browser SHA-256 `c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`; the executable can be changed only with an explicit replacement hash. The initial paired-run harness source was `3bd6ff0c49f9f129b54602e3dd75152f0dde8c4ca341753054e20ca0fd75bebb`. After readability cleanup, the reviewed source SHA-256 is `499a4f5772e17f47e22d4680a9a31b4eba3d62c38fa302154e1e0e2e5396a76d`; all final measurements below were rerun against that exact source. Public checkout revision: `5c3df8c0b9dda1c7700acbf35fddc15d022d1733`. Browser and fork source provenance are recorded in the [per-tab WebRTC baseline](WP-07-webrtc-tab-capture-linux-2026-12-02.md#reproduction-and-identity).

The final command was run three times with the verified binary under fresh Xvfb displays and a private temporary directory. Expected: 24 trusted clicks and a trusted scroll observed by both decoders, all assertions pass. Actual: all three exited 0; each produced 24/24 decoded color transitions on both paths, correct browser-capture surface/resolution, host-only ICE candidates, no WebSocket backpressure drops, and successful scroll/text checks. Sanitized JSON output and empty stderr files are in the private run directory `/data/wp07-reviewed-rerun/final-{1,2,3}.{json,stderr}`; no credentials or non-fixture site content were used.

## Method

The test launches two isolated browser processes and captures exactly the browser tab titled `WP07 Synthetic Capture Tab`; it asserts `displaySurface=browser`. The source viewport and both encoded outputs are 800×600. One capture track is cloned to two paths in parallel: direct WebRTC and VP8 encoded with WebCodecs `VideoEncoder`, transported over TLS-pinned loopback WSS, and decoded with `VideoDecoder`. Both encoder paths use VP8, a 1 Mbit/s maximum rate, and a 30 fps target. WebRTC negotiates only local host candidates with no STUN/TURN. The ephemeral TLS key and certificate are restricted to the private temporary test directory; Chrome accepts only that certificate's ephemeral SPKI pin.

Each run dispatched 24 trusted source-page clicks and required the matching color to arrive through both decoders. Latency is measured from the page's click-handler timestamp to each decoder's output callback, avoiding a UI title or polling-only proxy. A trusted wheel scroll then moved the fixture by 132 CSS pixels. Both received paths had to match the post-scroll source screenshot more closely than the pre-scroll screenshot and reach mean RGB error below 6 in the scroll region.

The text check compares decoded pixels to the source screenshot in 12 px monospace and 16 px sans-serif regions. It reports black-pixel precision/recall at mean RGB `<180`; it is not OCR. WebRTC bytes are outbound RTP statistics. WSS reports VP8 elementary payload and WebSocket application payload, including the binary envelope and control messages but excluding TLS/TCP framing.

## Results

Across the three final-source runs (72 paired click-to-decoded-frame samples per transport), run-level p50/p95 input-to-decoded-frame latency was:

| Run | WebRTC p50/p95 | WSS VideoEncoder p50/p95 | WebRTC RTP bytes | WSS application bytes | WSS queue drops |
|---|---:|---:|---:|---:|---:|
| 1 | 294 / 353 ms | 322 / 375 ms | 207,974 | 229,973 | 0 |
| 2 | 297 / 382 ms | 328 / 393 ms | 205,902 | 225,519 | 0 |
| 3 | 305 / 359 ms | 330 / 397 ms | 205,893 | 225,519 | 0 |
| Pooled (72 samples) | 300 / 382 ms | 328 / 397 ms | — | — | 0 |

Pooled latency ranges were 254–404 ms for direct WebRTC and 262–434 ms for WSS video. Encoded VP8 payload averaged 206,589 bytes for WebRTC RTP and 224,305 bytes for WSS (about 8.6% more). Including the WSS envelope and control messages, its application payload averaged 227,004 bytes (about 9.9% more than the WebRTC RTP byte count). These are not wire-byte totals.

Across the three runs, black-pixel precision/recall ranges were:

| Fixture text | Direct WebRTC | VP8 over WSS |
|---|---:|---:|
| 12 px monospace | precision 0.897; recall 0.934–0.935 | precision 0.995–0.997; recall 0.940–0.941 |
| 16 px sans-serif | precision 0.869–0.872; recall 0.895–0.897 | precision 0.994–0.995; recall 0.939 |

For the scroll region, source pre/post reference error was 2.318. Direct WebRTC decoded-image error fell from 5.210–5.214 against the pre-scroll image to 3.174–3.181 against the post-scroll image. WSS decoded-image error fell from 4.777–4.788 to 2.748–2.753. Both paths showed the trusted scroll; WSS matched the post-scroll screenshot more closely in this fixture.

## Scope and decision relevance

This compares two local, unauthenticated media paths from one captured tab. It uses no product grant, lease, registered viewer, product signaling, external network, relay, packet loss, bandwidth shaping, reconnect, or resource/thermal measurement. It does not evaluate the existing JPEG product transport. The result is a controlled diagnostic, not transport promotion evidence. The authenticated product JPEG path separately passed a second-network transition at 559 ms; see [native JPEG network-path evidence](native-login-restart-linux-2026-12-02.md#moving-the-live-viewer-to-a-second-network-path).
