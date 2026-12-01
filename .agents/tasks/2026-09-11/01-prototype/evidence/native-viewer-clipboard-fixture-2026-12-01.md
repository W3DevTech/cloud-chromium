# Native viewer controls fixture verification

- Date: 2026-12-01
- Outer repository base: `96f7d4ad248796bc7110c7d403253bda4c3f0d68`
- Platform: Linux x86_64; disposable Xvfb is required for clipboard acceptance.
- Source diff: see the accompanying review patch; no credentials or fixture private files are included.

## Harness changes

The seven-sample input probe now checks that the next text and alternate pixel color are absent before dispatch. It arms the viewer-title MutationObserver, viewer canvas RAF pixel watcher, and (when standalone) worker-title MutationObserver before dispatching the native viewer click. The observers timestamp the first matching event in their own renderer contexts. This removes repeated DevTools polling during dispatch and avoids deriving causal latency from sequential waits. The default p95 limit remains 1000 ms. Dispatch completion and each independent observation are reported separately.

The fixture also has the corrected accumulating-text suffix, trusted-scroll title, deterministic alternate-color sentinel, a fresh editable paste field, server-observed copy selection, and exact clipboard byte checks. Linux starts a private Xvfb display before touching its clipboard. macOS clipboard acceptance requires `CLOUD_CHROME_TEST_EPHEMERAL_RUNNER=1`; that macOS pasteboard run has not been performed here.

## Verification

`bun run typecheck` and `git diff --check` pass on this source revision.

The exact fixture HTML was exercised independently in Chromium 148.0.7778.96 using a fresh temporary profile and loopback server, with trusted CDP input appended into the same worker input as in the routed flow. All seven sample suffixes produced the expected distinct alternating renderer colors (green for samples 0/2/4/6, blue for 1/3/5). This validates the fixture's suffix-to-color logic in a working browser; it does not exercise the fork viewer, synchronized frame transport, or the 1000 ms threshold.

An earlier concurrent-polling version (before renderer-armed probes) completed all seven samples against the compiled legacy viewer with the default 1000 ms threshold and failed at p95 1147.8 ms (`dispatch 168.8/233.2`, worker title `452.3/501.2`, viewer title `1027.1/1148.1`, visible frame `1037.9/1147.8` ms). That run is superseded and is not evidence for the current renderer-armed measurement.

The currently available immutable staged Chromium binary does not contain `chrome://cloud-chrome-remote` and fails the viewer navigation with `ERR_FAILED`. The local `Default` binary closed the worker DevTools connection during startup. The current shared product binary is still being built in the serialized Siso output. Therefore no actual 1000 ms result is claimed for the renderer-armed probe yet; the legacy controls flow and clipboard assertions must be rerun against the released product binary. The legacy bearer adapter remains Linux-only and is renderer-controls diagnostics, never browser-login acceptance.

## Limits

The full native login, clipboard journey, and current probe result remain dependent on a released product browser binary. The hosted macOS run is additionally required to verify pasteboard contents on its disposable runner. Renderer timestamps can compare when independent state changes became observable; they do not, by themselves, identify which internal subsystem caused a delay.
