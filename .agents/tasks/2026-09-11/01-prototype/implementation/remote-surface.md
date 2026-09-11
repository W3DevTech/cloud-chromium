# WP-07 — Capture, transport, native viewer and bridges

Parents: [M05](../modules/05-cloud.md), [M06](../modules/06-remote-tabs.md). This is custom integration; no inspected repo supplies a complete cloud-tab product.

Prior-art changes and transport/lifecycle gate: [research](../research/cloud-tab-precedents.md), [transport evaluation](transport-evaluation.md). Keep capture, transport and viewer identity separate.

## Worker capture: native assignments

- Existing `content/public/browser/render_widget_host_view.h` explicitly recommends `CreateVideoCapturer()` for continuous media frames and `CopyFromSurface()` for one-off snapshots. The pinned header also warns suspended/occluded views can return old/failed snapshots.
- **New** `chrome/browser/cloud_chrome/remote/tab_surface_capture.*`: resolve authorized Space/page → WebContents → view; configure/start `viz::ClientFrameSinkVideoCapturer`; deliver frames with stream generation; handle buffer lifetime/backpressure, resize, surface replacement and close.
- Existing `chrome/browser/media/webrtc/tab_desktop_media_list.h` is a tab picker/thumbnail reference, not the streaming service. Do not implement remote browsing as a screenshot polling loop merely because its previews work.
- **New** `remote/tab_surface_session.*` / `stream_transport.*`: tab-scoped transport interface. Evaluate WebRTC adapter with own signaling/ICE/TURN against encoded secure WebSocket delivery; select via the linked gate. `remoting/protocol/{webrtc_connection_to_client,webrtc_transport,session}.h` is one reference; CRD desktop/auth semantics are not adopted wholesale.

## Mac viewer: native assignments

- **New** `chrome/browser/ui/views/cloud_chrome/remote_tab_view.*`: receive decoded frames, present with correct scale, show connection/ownership state, and report viewport changes. Local browser controls use remote metadata, not a locally loaded copy of the website.
- **New** `remote/remote_tab_model.*`: URL/title/favicon/navigation capabilities/loading/security-origin display, bound to Space/tab/runtime/stream generation. Resolve remote navigation through the worker; keep remote web origin distinct from a privileged local viewer URL.
- Prototype viewer alternatives: internal WebUI hosting the negotiated video/WebCodecs viewer and a narrow Mojo bridge, or a dedicated native rendering surface. Decide via the first interactive-tab spike; neither is a stock remote WebContents API. Restrict the bridge and do not expose worker credentials to page script.
- **New** `remote/scoped_input_router.*`: transform client viewport coordinates into target view coordinates; validate lease/generation before native dispatch. Keyboard/IME and modifier state need their own path; `InputInjectorImpl` synthetic gestures alone are insufficient.

## Bridges / source patterns

- **New** `remote/clipboard_broker.*`, `artifact_bridge.*` with worker service counterparts: explicit clipboard direction, per-Space buffers, bounded types, user-selected upload/download paths and transfer IDs.
- `remoting/host/peer_session_impl.*` and its fake session/input tests are patterns for transport teardown and callback lifetime. Its desktop-global clipboard/input semantics must not replace Space isolation.
- On takeover/disconnect reset pressed-key/pointer state only for the affected remote session; avoid stuck modifiers or a late mouse-up reaching a different tab.
- Do not allow stream viewer focus to grant control. Worker lease acknowledgment gates input; observe-only sessions remain observe-only.
- Route popup/new-tab and browser-owned dialog/permission/file-chooser events independently of page pixels. Native sidebar selection subscribes to the correct page/stream generation before enabling input; unsupported remote prompts must be visible failures.

## Verification / exit gate

New `tab_surface_capture_browsertest.cc`, `remote_tab_model_unittest.cc`, `scoped_input_router_unittest.cc` plus hosted `tests/integration/remote-tab.test.ts`.

Prove continuous frames, resize/device scale, hidden/occluded capture behavior, navigation/target replacement, reconnect with stale-frame rejection, packet loss and selected transport/fallback behavior, malformed channel input, keyboard state reset, clipboard isolation and artifact ACL. Measure p50/p95 input-to-visible-update and establish an explicit acceptance threshold before R1 completion. Audio/device/accessibility gaps belong in the support matrix, not hidden behind “feels local.”
