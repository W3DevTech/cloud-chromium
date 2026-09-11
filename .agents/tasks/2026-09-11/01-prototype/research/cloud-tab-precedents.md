# Cloud-tab precedents — internet research, 2026-09-11

Primary project/vendor documentation was inspected; no hosted demos, binaries, accounts or benchmarks were run. The conclusions below are architecture recommendations, not measured performance or dependency selections.

## What others implemented

| Implementation | Documented approach | Relevance / boundary |
| --- | --- | --- |
| [Browserbase Live View](https://docs.browserbase.com/platform/browser/observability/session-live-view) | Interactive embedded viewer; distinct live-view URL per tab; new-tab discovery and explicit disconnect event; navbar can be hidden | Strong precedent for local sidebar + separate tab surface. A viewer address is not a persistent Space ID. Vendor backend is not our fork runtime. |
| [Browserless liveURL](https://docs.browserless.io/bql-schema/operations/mutations/live-url) / [reconnect](https://docs.browserless.io/examples/reconnect) | Configurable interaction/quality/resize; keep a browser alive across client disconnect for a bounded period | Separate viewing, control grants and browser lifetime. Warm reconnection does not prove restart persistence. |
| [Selkies components](https://github.com/selkies-project/selkies/blob/main/docs/component.md) / [firewall](https://github.com/selkies-project/selkies/blob/main/docs/firewall.md) | Current docs describe WebSocket/WebCodecs streaming and optional WebRTC media/data channels | Compare transports instead of assuming WebRTC-only. Desktop capture/input must be adapted, not mistaken for per-tab isolation. |
| [Neko](https://github.com/m1k1o/neko) / [room control](https://neko.m1k1o.net/docs/v3/api/room-control) | Containerized remote browser with WebRTC; explicit request/release/take/give-control APIs | Useful ownership UX precedent, but a shared room is not our team/Space/profile authority model. |
| [Kasm browser isolation](https://www.kasmweb.com/docs/develop/guide/browser_isolation.html) / [persistent data](https://www.kasmweb.com/docs/latest/guide/persistent_data.html) | Containerized browser rendered in local browser; launch/resume URL routing; persistent-profile options | Confirms separation of workload/session/storage. A whole remote browser desktop would duplicate our native sidebar if used unchanged. |
| [Cloudflare canvas remoting](https://developers.cloudflare.com/cloudflare-one/remote-browser-isolation/canvas-remoting/) | Describes vector drawing-command remoting instead of ordinary pixel/video streaming | Alternative architecture considered, not a reusable upstream Chromium feature. Rebuilding this deeper rendering protocol is outside the prototype. |
| [BrowserBox](https://github.com/browserbox/browserbox) | Embeddable remote-browser product; current README explicitly requires a license and says it is not open source | Product reference only. Public GitHub source is not permission to incorporate it; no code/dependency adopted. |

## Concrete changes justified

1. Add a transport-independent `TabSurfaceSession` and evaluate encoded WebRTC vs secure WebSocket delivery; keep frame capture independent of transport.
2. Make viewer grants and viewer state separate from durable Spaces, browser runtime lifetime, and control leases. [Browserless's live-view guidance](https://docs.browserless.io/bap/session-management/live-url) also treats its links as bearer secrets; our own team-authenticated grants should not become durable share URLs.
3. Connect native sidebar entries to an explicit remote tab registry and surface generation, including popup/new-tab events; test switching tabs while frames/input are in flight.
4. Add browser-owned UI event coverage (file chooser, dialogs, permissions, popup, fullscreen), because page pixels alone do not guarantee operability.
5. Add transport/network/rendering comparison and lifetime/reconnect tests before choosing the production media path. Preserve source-tab safety and profile isolation already planned.

Details: [transport evaluation gate](../implementation/transport-evaluation.md). Existing [WP-07](../implementation/remote-surface.md), [contracts](../implementation/contracts.md) and [cloud control](../implementation/cloud-control.md) incorporate these changes.

## What remains unchanged

W3Dev/chromium remains the chosen fork; local sidebar remains primary. One profile per Space, runtime-side lease fencing, own auth, and URL-based move with possible reauthentication remain required. No provider adoption, session-cookie synchronization, DOM reconstruction, automatic recording, paid service, or submodule installation was introduced.

Before borrowing any source, verify the selected revision, license/dependencies, security boundary, and whether it can host our fork. Documentation from moving branches or vendor pages can change; recheck before implementation.
