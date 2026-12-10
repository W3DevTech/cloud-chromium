# Implementation assignment map

This is the detailed layer below [plan.md](../plan.md), not a second status tracker. All package states live in [status.md](../status.md). `WP-*` names describe bounded code ownership, not assigned people.

Paths under `deps/chromium/` refer to the future fork checkout. Paths marked **new** are design assignments; source symbols marked **existing** were inspected or surfaced by gh-helper and must be rechecked at the implementation pin. Do not mistake proposed method names for Chromium APIs.

| Work package | Requirement / output | KR mapping | Dependencies |
| --- | --- | --- | --- |
| [WP-01 Contracts](contracts.md) | Identity, Space, Task, page, runtime and lease wire model | S3, A1, A3, C3 | None; can begin before submodule |
| [WP-02 Native Spaces](native-spaces.md) | Profile registry, native UX, lifecycle and scoped input | S1–S4 | WP-01; later M01 |
| [WP-03 Automation](native-automation.md) | Native observation/action adapter and cancellation | A2–A3, S3 | WP-01/02; later M01 |
| [WP-04 SDK](sdk.md) | Bun runner, durable task handles, events and selector API | A1–A4 | WP-01; fixtures before WP-03 |
| [WP-05 Identity](identity.md) | Own login, issuer adapter, team/Space authorization | I1–I3 | D1 for real issuer; fixtures now |
| [WP-06 Cloud control](cloud-control.md) | Durable registry, worker supervisor, single-writer fencing | C1–C4 | WP-01/05; D2 for hosting |
| [WP-07 Remote surface](remote-surface.md) | Native streamed tab, local metadata, input/artifact bridges | R1–R2 | WP-02/06; streaming spike |
| [WP-08 Move and UX](journeys.md) | Cross-Space URL transfer, visible state and failure recovery | R3, S4, V1 | WP-02/06/07 |
| [WP-09 Integration](verification.md) | Cross-package suites, build wiring, source-pinned handoff | F1–F3, V1–V3 | All; native work after deferred M01 |
| [WP-10 Sidebar](sidebar.md) | Primary Arc-like Space/tab navigation using vertical tabs | S2, S4, S5, R1, V1 | WP-02; later M01; D6 shell proof |
| [WP-11 Command bar](command-bar.md) | Flagged Cmd+T / sidebar "+" Space-aware command bar: current-Space tabs, Space actions, allowlisted autocomplete, All Spaces toggle; cloud and Move rows are modeled but disabled | S2, S5, R1, R3, V1 | WP-02/07/08/10; policy P1 and the other open decisions are resolved (2026-12-06); real cloud rows, Take over and Move are blocked by WP-12 (browser-side product session, not started) |
| [WP-13 Cloud launcher](cloud-launcher.md) | Sign-in and on-demand per-user boat.dev sandboxes from `cloudchromium.w3dev.app`; native launcher discovery | C1–C4, I1, R1 | WP-05/06/07; boat spike; Option 2 chosen 2026-12-10 |

## Assignment completion rule

Each package must deliver its named code, tests, integration wiring and documented failure behavior. Passing a mock-only test does not satisfy native/cloud KRs. Keep prototypes behind a feature flag until actual integration gates pass.

## Coverage / deliberate limits

Every requested feature has an assignment: own login WP-05; independent sessions WP-02/06; external Ego-style control WP-03/04; per-Space takeover WP-01/02/06; Cloud Spaces WP-06/07; move to cloud WP-08. Required user journeys are in WP-08 and negative/recovery tests in WP-09.

Primary sidebar navigation is required in WP-10; it presents existing authority/session models and does not replace them with tab groups.

WP-07 includes a [transport evaluation subtask](transport-evaluation.md) based on [existing remote-browser implementations](../research/cloud-tab-precedents.md), with independent viewer/runtime lifetimes and per-tab surface routing.

Remote device forwarding, universal credential transfer, Chrome Sync and production fleet scale are not silently included. A support matrix records their deferred state. Source answers and validation limits are in [gh-helper research](../research/implementation-queries.md).
