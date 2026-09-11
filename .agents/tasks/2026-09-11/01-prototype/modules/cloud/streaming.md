# Remote rendering transport

Parents: [M05](../05-cloud.md), [M06](../06-remote-tabs.md).

Prior-art review: [cloud-tab precedents](../../research/cloud-tab-precedents.md). Required selection gate: [transport evaluation](../../implementation/transport-evaluation.md).

## Proposed implementation

- Fork worker: `chrome/browser/cloud_chrome/remote/{tab_capture,input_router,stream_session}.*`.
- Fork Mac client: `chrome/browser/ui/views/cloud_chrome/remote_tab_view.*`; connect local native controls to remote tab metadata.
- Shared services: `services/control-plane/src/signaling.ts`, `services/worker/src/stream-session.ts`, `packages/contracts/src/stream.ts`.

## Research spike and boundaries

1. Start with one test tab: capture → encode → authenticated transport → native-integrated viewer → input mapped back to that tab. WebRTC is a candidate, not a hard prerequisite. Keep URL/title/loading/navigation state as separate structured messages.
2. Inspect Chromium `remoting/protocol/` and `remoting/host/` as references. CRD is desktop-oriented; do not assume its complete host/client stack yields a tab surface or works with our auth service unchanged.
3. Compare per-tab capture over WebRTC with encoded secure WebSocket delivery; use bounded CDP screencast as a diagnostic baseline. Select based on measured frame pacing, text clarity, overhead, network reachability and integration cost. Capture strategy and transport are separate choices.
4. Test viewport resize/device scale, focus, scrolling, keyboard shortcuts and IME. Input must reference Space, runtime generation and tab; arrival on a stream is not authorization.
5. Provision signaling/TURN if selected transport requires it. Evaluate an authenticated fallback without assuming it must ship. Bind viewer grants to Space/page/generation and capabilities; revoke input on ownership change while preserving authorized observation separately.

## Acceptance evidence

Record capture/encode/network/decode latency and p50/p95 click-to-visible-update for a declared region/network; propose and record the usable latency threshold before closing R1. Validate packet loss/reconnect and two simultaneous Spaces. A video-only demo without correctly routed input is insufficient.

Audio, camera/microphone, passkeys and full remote accessibility need explicit support entries. The prototype may defer them with visible limitations; do not label an unsupported bridge as local-equivalent behavior.
