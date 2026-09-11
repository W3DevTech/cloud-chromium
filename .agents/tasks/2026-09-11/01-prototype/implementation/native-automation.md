# WP-03 — Native automation/observation assignment

Parent: [M03](../modules/03-sdk.md); prerequisites [authority contract](contracts.md), [Space registry](native-spaces.md). All native paths are inside the future fork checkout.

## Verified primitives / exact assignments

| Existing primitive | New file(s) under `chrome/browser/cloud_chrome/automation/` |
| --- | --- |
| `content/public/browser/devtools_agent_host.h`: `GetOrCreateForTab`, `AttachClient`, `DispatchProtocolMessage`, `DetachClient` | `devtools_client_adapter.*`: in-process client; request/reply map, event forwarding, detached-target errors; no exposed global debugging port |
| `content/public/browser/web_contents.h`: `RequestAXTreeSnapshot(callback, ax_mode, max_nodes, timeout, policy)` | `snapshot_builder.*`: bounded semantic tree; explicit cross-frame policy and serializable refs |
| `content/public/browser/render_widget_host_view.h`: `CopyFromSurface` | `snapshot_capture.*`: one-off screenshot callback/errors; stream capture belongs to WP-07 |
| `chrome/browser/actor/actor_task.h`: `Pause`, `Resume`, `CancelOngoingActions` | Optional `actor_adapter.*`: map Task to actor lifecycle only after dependency spike; never require Google account entitlement by assumption |
| `content/public/browser/browser_thread.h` | `command_dispatcher.*`: transport parsing off UI thread; post authorized work to UI; weak callbacks on shutdown |

`DevToolsAgentHost::DispatchProtocolMessage` sends a command to the agent host; `DevToolsAgentHostClient::DispatchProtocolMessage` receives protocol messages from it. Keep these directions explicit; helper wording conflated them.

## External control boundary

New `local_endpoint.*` accepts authenticated same-user local connections (platform IPC or authenticated loopback, chosen in implementation). Authenticate a client once, then scope each command. Never trust a request-supplied `Profile*`, target ID or file path. `command_dispatcher` re-resolves product IDs through Space registry and checks lease epoch immediately before mutation.

`action_router.*` owns method allowlisting, target validation and per-page serialization. Native action backend is replaceable behind this interface. Choose one authoritative executor per action: do not dispatch through both Actor and CDP or maintain contradictory cancellation state machines.

## Actor reuse spike

gh-helper identified `ActorKeyedService::{CreateTask,PerformActions,StopTask,RequestTabObservation}` and `ActorTask::{Act,Pause,Resume,Stop}` as useful orchestration. Direct pinned `actor_task.h` verifies that Resume requires caller refresh, and pending actions can be cancelled. Before wiring, inspect `actor/BUILD.gn`, factory feature gates, Glic mojom types and observation dependencies.

Exit with a recorded choice: reuse a thin Actor adapter if it operates with our authority/identity, or retain our task service with in-process CDP/AX primitives. This is an implementation spike, not an unresolved public product behavior. Preserve Actor callbacks and tab-detach semantics if reused; Space leases remain the authorization source.

## Observation details and tests

- `ref_registry.*` maps ref → Space/page/frame/document/snapshot generation and backing node. Navigation, detach, mutation and runtime replacement invalidate appropriately; stale IDs fail explicitly.
- AX snapshots require a deliberate policy: same-origin pruning cannot be advertised as full iframe coverage. Re-query cross-process frames using a validated frame-aware backend and report unsupported/ambiguous nodes.
- `selector_resolver.*` resolves exactly one actionable target; check visibility/hit testing and input compatibility. A raw DOM `.click()` fallback must not silently replace native input semantics.
- New tests: `automation_authority_browsertest.cc`, `snapshot_refs_browsertest.cc`, `action_cancellation_browsertest.cc`. Reference existing Actor unit/Glic action lifecycle tests as patterns, not a Google-dependent acceptance environment.
- Cover stale lease during wait, user takeover during queued click, navigation replacement, AX max-node/timeout, cross-origin iframe, closed tab, and unauthorized browser-wide CDP command. Native integration must prove these after the deferred checkout.
