# Signed-in Linux viewer frame timing, December 3, 2026

On the approved x86-64 Linux worker, the staged Chromium executable had SHA-256 `f9c88b81ec971eac61ae9b817f616e573e550f18409c078733b4da9e02566373`. The client ran on an isolated Xvfb display. Each run used a disposable local Dex issuer and the product viewer, worker and media WebSocket. The native build was running concurrently.

After starting the fixture with `bash services/auth-server/start-local.sh` and setting the test issuer, CA, credentials, executable and absolute report path, the test command was `CLOUD_CHROME_TEST_FRAME_PHASE_TIMING=1 bun tests/integration/native-login-smoke.ts`. The expected visible-frame p95 is at most 1,000 ms across seven trusted inputs. The worker collected successful Viz copy-output durations and native JPEG encoding durations through its loopback DevTools connection during the input window. Counts can differ at window boundaries. The distributions cannot identify the cause of an individual slow input.

| Outer revision or diff | Viz readback p50/p95 ms | JPEG p50/p95 ms | Visible p50/p95 ms | Exit |
| --- | --- | --- | --- | --- |
| 2538b57 + diagnostic diff 7b922e2 | 59.114/71.444 | 12.597/19.038 | 916/1084 | 1 |
| Development version of 81f8bee (report b046bb4) | 62.416/84.266 | 12.295/21.990 | 844/926 | 0 |
| 81f8bee | 59.404/76.258 | 13.545/24.836 | 807/1703 | 1 |
| 60a39b5 | 55.335/69.675 | 13.642/25.221 | 809/1547 | 1 |

The first three measurements recorded zero renderer samples. The test read the socket subprotocol before the opening handshake completed. At 60a39b5 the probe checked the negotiated subprotocol when each message arrived. It recorded 27 worker captures, sends, renderer receives, image decodes and canvas draws, 29 successful Viz copies and 30 JPEG encodes. Media RTT p50/p95 was 1.339/2.265 ms. The same-host send-attempt-to-renderer callback interval was 25/208 ms and renderer decode was 32.7/130.9 ms. Across separate hosts the report omits one-way intervals computed from independent clocks.

SHA-256 identities for the private numeric JSON reports in table order:

- `d2d01d75aca9e8960b4c34b4387bffe8509be99383eae4c771708e217302f5b0`
- `b046bb4ac39ebc21f2d31933a495ef1fe57695f232ff1e64f9c469c4d48eb998`
- `3dcd4e094d874eb981a733fd887677d0973af8a2433f431ca788ecd4834d3153`
- `03ec1366a04041972eeffa49370426e435fc72de9a953b791fd8debd91a4bfd3`

Two local checks of the hosted fixture directory layout each recorded three real screenshots with three successful Viz copies and three JPEG encodes. Hosted Mac-to-Ubuntu timing still requires matching packages and a signed-in workflow run.

At `36e9573`, opt-in timing requires positive counts for every measured stage. The signed-in rerun collected 25 full capture-to-draw frames, 26 Viz copies (56.880/84.026 ms) and 27 JPEG encodes (13.183/20.420 ms). Visible p50/p95 was 867/1,969 ms, exit 1. Reconnect, restart and sign-out passed. Numeric report SHA-256: `ad880054468e1c3eb0934bbfcd222bae2655ce441f78893a056b9b12b2a21d22`. The TypeScript check passed. The outer command `bun test ./packages/contracts/test ./services/control-plane/test ./tests/integration` passed 195 tests and skipped 23 environment-dependent tests, exit 0.

At `0cab471`, the full signed-in smoke ran in the disposable Dex container’s Linux network namespace with `--bandwidth-loss-check` and frame-phase timing enabled. The ordinary sample passed at 588/741 ms. Before shaping the control measured 670/856 ms. At 1,024 kbit/s, 50 ms delay and 0.5% configured loss it measured 2,134/3,244 ms. After removing the queue the control measured 556/606 ms. Queue counters showed 1,927,506 bytes, 3,741 packets and 25 drops. The four windows recorded 26, 33, 25 and 29 frames respectively at all five stages. Transfer of file bytes, takeover, reconnect, restart and sign-out passed. Exit 0. This test shaped the isolated Linux loopback. The hosted workflow shapes the Ubuntu WireGuard interface. Numeric report SHA-256: `be31deab6c6b2242558a96c7d6d02a6e1b3a00f592950dc609ae49b68eaccd96`.
