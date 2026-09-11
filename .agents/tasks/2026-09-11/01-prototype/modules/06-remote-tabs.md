# M06 — Integrated cloud tabs and move workflow

Objective: a cloud tab appears inside the macOS browser and can be operated by either its authorized human or external agent.

Code and UI assignments: [remote surface](../implementation/remote-surface.md), [transfer journeys](../implementation/journeys.md), [primary sidebar](../implementation/sidebar.md).

## Proposed files

- Fork `chrome/browser/ui/views/cloud_chrome/{remote_tab_view,cloud_indicator,transfer_dialog}.*`.
- `packages/contracts/src/{stream,transfer,artifact}.ts`; `services/control-plane/src/transfers.ts`.
- `services/worker/src/{clipboard,downloads,uploads}.ts`; local native bridges remain behind user/Space authorization.
- Subreferences: [streaming](cloud/streaming.md), [tab migration](cloud/migration.md).

## Key results

- **R1:** a hosted remote tab renders inside the fork's local UI; native URL/title/back/forward/loading controls stay synchronized. Click/type/scroll/resize work, reconnect restores the correct target, and takeover is limited to this Space. Record measured latency and limitations.
- **R2:** explicit text clipboard paste/copy, file upload and download work end to end with per-Space routing, bounded payloads and user-selected local paths. No host-global clipboard leakage or cross-Space artifact access.
- **R3:** Move to Cloud opens the intended URL using the destination session; successful handoff closes the local tab only after destination readiness. Failure/cancel retains the source tab. An existing destination account is never silently overwritten.

Keep a visible local/cloud indicator. Do not promise zero latency, transparent device access, or preserved running-page memory. Unsupported media/device bridges must be documented in the support matrix.

Track in [status.md](../status.md).
