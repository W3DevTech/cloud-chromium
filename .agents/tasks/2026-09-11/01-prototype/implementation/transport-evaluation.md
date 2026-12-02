# WP-07 subtask — Tab-surface transport evaluation

Parents: [WP-07](remote-surface.md), [research evidence](../research/cloud-tab-precedents.md). This is a decision gate inside WP-07, not a new product feature or vendor selection.

## Prototype candidates

| Candidate | Proof required | Boundary |
| --- | --- | --- |
| Native per-tab capture → encoded WebRTC | ICE/TURN connection, low-latency presentation, input/metadata channels | Primary candidate; neither transport nor a stream implies permission to act |
| Same capture → encoded secure WebSocket → WebCodecs/native decoder | Usable text/scrolling, bounded queue, network behavior under loss | Evaluate as simpler initial path or authenticated fallback; not assumed faster than WebRTC |
| Bounded CDP screencast/image stream | Basic tab selection, event/input wiring and measurable responsiveness | Diagnostic baseline; any use as degraded mode must meet declared interaction limits |

Whole-desktop Neko/Kasm/Selkies-style streaming is an optional comparison harness, not final sidebar/tab integration. Vector-command remoting and DOM reconstruction are excluded from this prototype; neither has been shown necessary to meet its requirements.

## New assignments / interface

- `packages/contracts/src/stream.ts`: `ViewerGrant`, `SurfaceDescriptor`, `SurfaceEvent`, negotiated capability/codec/viewport; durable IDs remain independent of endpoint URLs.
- Native `remote/tab_surface_session.*`: resolve tab capture, subscribe/unsubscribe viewer, stream generation and tab metadata; all backends implement the same scoped session contract.
- Native `remote/stream_transport.*`: connect/send-frame/close and explicit connection/error state; candidate implementations `webrtc_session_adapter.*` and `websocket_stream_adapter.*` only if the comparison warrants both.
- `remote/frame_scheduler.*`: bound frame queues, drop obsolete frames and resynchronize decoder/keyframe state; keep control/metadata responsive rather than queued behind megabytes of old video.
- Worker/control-plane viewer registry: issue short-lived authenticated grants with observe/control capabilities, keepalive policy and independent runtime deadline. Removing a viewer does not delete the profile or automatically stop an agent Task.

## Tab switching / browser-owned UI

Bind frames and input to `{spaceId, runtimeGeneration, pageId, streamGeneration, viewportGeneration}`. After sidebar selection, wait for the target surface/viewport acknowledgment before input; discard old-tab frames/events. Create popup/new-tab registry entries before presenting them. Background viewer subscriptions may be reduced without suspending the page or revoking a Task implicitly.

Separate page pixels from remote browser-owned dialogs, permission requests and file choosers. Route scoped events to explicit client UI/authorized handlers; a page capture can omit those surfaces. Detect unsupported flows visibly. Test both headless and headful virtual-display rendering before choosing worker mode; do not patch target-site CSS to conceal capture defects.

## Required comparison evidence

Use the same fixtures/viewport/region to compare text clarity, scrolling/video, p50/p95 input latency, frame age/drop rate, bandwidth, worker CPU/GPU/memory and startup/reconnect time. Cover direct connection, blocked UDP with relay or WSS, bandwidth limits, loss and Wi-Fi/network change. Declare usability thresholds before closing R1; no vendor FPS claim substitutes for results.

A local synthetic Linux comparison now includes separate isolated loopback UDP
and WSS netem queues, actual qdisc counters, and a retained scroll-quality
failure. See [the WP-07 constrained transport evidence](../evidence/WP-07-webrtc-wss-loopback-netem-linux-2026-12-02.md).

Test viewer expiry while browser survives, explicit runtime expiry, reconnect to warm runtime vs restarted profile, second observe-only viewer, expired grant, stale input after takeover, popup/file chooser/permission flow and tab switching mid-stream. Any fallback must preserve authorization, generations and visible degraded-state reporting; otherwise fail clearly.

Record the selected initial transport and fallback policy (including an explicit no-fallback decision if justified) in `evidence/R1-transport-decision.md`. Keep the native capture seam replaceable without requiring every prototype backend to ship.
