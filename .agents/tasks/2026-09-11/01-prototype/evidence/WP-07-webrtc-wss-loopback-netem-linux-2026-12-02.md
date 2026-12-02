# WP-07 WebRTC and WSS under isolated loopback shaping

Date: 2026-12-02. Platform: approved Linux x86_64 host. Chromium: 155.0.8052.0.

## Identity and reproduction

Base revision: `4382b40d60cf93d4ece721095f1a19793a738d15`. The measured browser
was the verified staged Linux fork binary, SHA-256
`c0a0df62ba6418c9a1be6681eb6fc885a862cb7c7ca18165015f857a29bda0c8`.
Harness SHA-256: `a15256b7bb4f6327dfddc6d7d0a4d1c75fd66a37817849bfbc7a45ae1ba8e507`.
Namespace runner SHA-256:
`c455517f0281c352da5f362c0144363034a6e0200f2a4c5aa3f3552507b718e2`.

The paired fixture captures the same synthetic browser tab at 800×600 and
measures 24 trusted color changes plus a trusted scroll. The runner creates a
private network namespace with only `lo` and an unpeered `dummy0` interface.
The sole default route ends at that dummy interface without a peer or gateway;
the synthetic ICE host address `192.0.2.2` resolves through a local route on
`lo`. The WSS fixture is bound to `127.0.0.1:39731`. Each browser process uses
the verified binary and a fresh profile. Only the private network-profile run
disables `WebRtcHideLocalIpsWithMdns`, exposing the documentation-range ICE
address only between these synthetic peers inside the namespace. No product
session, external network, relay, or site content is involved.

Reproduce the ordinary fixture and the isolated unshaped and per-transport
profiles from the repository root. Supply a fresh mode-0700 output directory
for each invocation; the runner refuses existing measurement files and
always creates a fresh network namespace. The child checks that only `lo`
exists and no default route is present before mutating network state. The
output directory must be owned by the caller and private; the runner does not
change permissions on an existing directory.

```sh
CHROME=/path/to/verified-bundle/chrome
xvfb-run -a -s '-screen 0 2200x900x24 -nolisten tcp' \
  env CLOUD_CHROME_TEST_CHROME_BINARY="$CHROME" \
      CLOUD_CHROME_TEST_TEMP_DIR=/path/to/private-output/ordinary \
      bun tests/integration/webrtc-wss-video-transport-compare.mjs

infra/ci/run-webrtc-wss-transport-netns.sh baseline \
  "$CHROME" /path/to/private-output/baseline
infra/ci/run-webrtc-wss-transport-netns.sh per-transport-netem \
  "$CHROME" /path/to/private-output/netem
```

The namespace runner leaves CDP on the default unshaped band. It classifies
WebRTC UDP into one queue and TCP packets to/from the fixed WSS fixture port
into a second queue. Each queue is independently shaped at 1,024 kbit/s, 50 ms
delay, and 0.5% random loss. The queue counters count packets/bytes that actually
traversed each qdisc. This is a pair of matched per-transport paths, not a
shared 1 Mbit/s bottleneck or a measurement of aggregate capacity.

## Results

All three runs used the same binary and 800×600 fixture. The ordinary default
mode and the isolated unshaped baseline passed. The shaped run preserved the
original nonzero scroll-quality verdict: it exited 1 after the 24-click
interaction stage because neither decoded image reached the existing mean-RGB
scroll error threshold of `<6` within 30 seconds. The failure artifact records
the completed click samples and qdisc counters instead of treating the run as
a pass.

| Profile | Exit | WebRTC click p50/p95 | WSS click p50/p95 | Decode and scroll result |
|---|---:|---:|---:|---|
| Ordinary default | 0 | 384 / 487 ms | 427 / 542 ms | 24 clicks; normal scroll assertion passed |
| Isolated unshaped baseline | 0 | 340 / 400 ms | 386 / 447 ms | 24 clicks; scroll MAE 3.18 WebRTC / 2.75 WSS |
| Per-transport netem | 1 | 445 / 498 ms | 586 / 671 ms | 24/24 decoded per path; scroll MAE 12.88 WebRTC / 12.72 WSS, threshold failed |

The shaped run's receiver recorded 86 WebRTC decoded frames and 87 WSS decoded
frames, with all 24 click transitions on each path. WSS had zero decode errors,
zero skipped frames, and zero backpressure skips. Its fixture encoder reported
315,166 video bytes. Actual qdisc counters were:

| Queue | Classified traffic | Bytes | Packets | Random drops |
|---|---|---:|---:|---:|
| `10:` | IPv4/IPv6 UDP (selected host ICE pair) | 749,560 | 2,305 | 17 |
| `20:` | IPv4/IPv6 TCP to/from WSS fixture port | 672,330 | 453 | 2 |

The selected ICE pair used UDP host candidates `192.0.2.2` on both ends; both
candidate route lookups resolved through `lo`. During the shaped interaction
window, loopback RX/TX increased by 5,732 packets and 1,792,633 bytes. CPU PSI
`some avg10` was 0.98% at the start and 0.21% at the end; `full avg10` remained
0.00%. The ordinary run had one 1.4-second sample, while its 24-sample p95s
remained 487 ms WebRTC and 542 ms WSS.

Artifacts are one JSON value each: the pass summaries contain the fixture and
latency metrics, and the shaped failure JSON contains the click samples,
scroll verdict, qdisc counters and CPU PSI. Raw launcher/stdout/stderr files are
separate. The artifacts contain only synthetic colors, timings, candidate
addresses from the private namespace, and network counters; no credentials,
cookies, or page text. A false `CC_WP07_IN_NETNS=1` marker was rejected before
any network mutation; after the runner moved to unconditional `unshare`, a
stubbed invocation confirmed the same environment variable cannot bypass the
namespace creation. An accidental direct child-mode invocation in the host
namespace was rejected before mutation. Host loopback link state and qdisc
remained byte-for-byte unchanged in both guard checks.

After the final runner wrapper change, fresh output directories were used to
verify the public entry point once for each profile. Both invocations produced
one parseable `measurement.json` and preserved the actual scroll verdict. These
are wrapper-flow checks, not a replacement for the original comparison: the
later baseline had elevated CPU pressure and three roughly 1.3-second samples,
so this pair does not support a relative latency conclusion.

| Final entry-point profile | Exit | WebRTC p50/p95 | WSS p50/p95 | Scroll / counters |
|---|---:|---:|---:|---|
| Isolated unshaped baseline | 0 | 321 / 1,320 ms | 378 / 1,355 ms | Passed; CPU PSI some avg10 1.02% → 1.65% |
| Per-transport netem | 0 | 368 / 460 ms | 511 / 649 ms | Passed; UDP queue 683 packets / 7 drops; WSS TCP queue 323 packets / 1 drop |

The final shaped run's scroll MAE was 3.16 WebRTC and 2.81 WSS. The earlier
shaped run's scroll threshold failure remains recorded above and in the JSON;
this later successful verdict does not erase it.

## Earlier failures

The first isolated topology had only loopback and timed out during ICE
gathering. A private dummy interface without a default interface let gathering
complete but yielded wildcard candidates and no remote candidate pair. The
final isolated setup adds only an unpeered dummy default and uses the
documentation-range address locally through `lo`; the selected pair and route
are checked in the test. The first constrained run then reached all clicks but
failed the same scroll threshold without emitting its samples. The follow-up
retained the completed 24-sample arrays and queue counters in the failure
artifact shown above. No qdisc was installed on the host network.

## Scope

This remains a local transport diagnostic, not product or hosted acceptance.
It does not test relay/WSS fallback after UDP is blocked, a real WAN path,
authenticated viewers, runtime authorization, device resource use, or a shared
congestion bottleneck. The constrained scroll-quality failure is retained as a
failure; this result does not select or promote either transport.
