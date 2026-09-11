# Implementation status

Updated: 2026-09-11. Overall: **in_progress**. Planning: **ready**.

This is the single status source linked from both [plan.md](plan.md) and [goal.md](goal.md). States: `not_started`, `in_progress`, `blocked`, `done`. A module is done only when every listed key result has passing evidence.

| Module | State | Required key results | Evidence / blocker |
| --- | --- | --- | --- |
| M01 Foundation | in_progress | F1 in_progress (gitlink pinned + local init); F2 not_started; F3 not_started | Full Chromium dependency sync and native builds not run yet |
| M02 Spaces | not_started | S1 storage isolation; S2 independent control; S3 fenced takeover; S4 lifecycle; S5 primary sidebar | Native/sidebar assignments; D6 shell decision |
| M03 SDK | in_progress | A1 in_progress (local handles/scaffold); A2 not_started; A3 in_progress (lease fencing); A4 not_started | Initial Bun SDK scaffold and integration tests in evidence |
| M04 Identity | not_started | I1 own login; I2 team/Space ACL; I3 token lifecycle | Auth repository/provider unspecified |
| M05 Cloud | in_progress | C1 not_started; C2 not_started; C3 in_progress (lease/runtime contract path); C4 not_started | Provider/account/region unspecified |
| M06 Remote tabs | not_started | R1 interactive stream; R2 bridges; R3 migration | No streaming implementation |
| M07 Acceptance | in_progress | V1 not_started; V2 in_progress (initial negative vectors); V3 in_progress (evidence protocol active) | Contract/control-plane/sdk scaffold tests passing |

## Current handoff

- Completed: initial modular plan plus expanded gh-helper/Luna code research, ten implementation assignments, and an executable Bun/TypeScript scaffold for contracts, SDK, control-plane leases, transfers, and integration tests.
- Evidence: [A3 initial lease-fencing tests](evidence/A3-initial-lease-fencing-contract-tests.md).
- Next: run full Chromium dependency sync/bootstrap for M01 reproducibility, then continue WP-01 schema generation/events/transfer contracts and expand WP-06 runtime/authorization fixtures; D1/D2/D6 remain explicit integration decisions.
- No commits, hosted cloud resources, or real session transfers have been created. Submodule metadata has been added and pinned.
- Internet precedent review completed: [sources and adopted changes](research/cloud-tab-precedents.md). Transport evaluation, viewer grants/lifetimes, sidebar surface switching and remote prompt tests added; no implementation or performance result claimed.

## Work-package execution

Details and KR mapping: [assignment index](implementation/index.md). This table tracks code delivery, not whether assignment documents exist.

| Package | State | Next evidence / dependency |
| --- | --- | --- |
| WP-01 Contracts | in_progress | Add schema generator/events cursor/replay vectors |
| WP-02 Native Spaces | not_started | Depends on M01 full dependency sync/build; then profile/window/control tests |
| WP-03 Native automation | not_started | Depends on M01 full dependency sync/build; backend reuse spike and native adapter |
| WP-04 SDK | in_progress | Expand task/page/events APIs and cancellation semantics |
| WP-05 Identity | not_started | D1; provider adapter and negative vectors |
| WP-06 Cloud control | in_progress | Implement runtime allocation/auth fixtures and ACL checks |
| WP-07 Remote surface | not_started | Transport comparison + viewer/runtime lifecycle gate; later capture/hosted R1 |
| WP-08 Move/UX | in_progress | Add transfer phase guards, retries, and failure-path tests |
| WP-09 Integration | in_progress | Broaden integration suite with runtime-generation and replay cases |
| WP-10 Sidebar | not_started | Depends on M01 full dependency sync/build; vertical-tab default/presentation adapters; D6; S5 UI evidence |

## Evidence protocol

Create `evidence/<key-result>-<short-name>.md` when executing a check. Include date, outer/fork SHA (or dirty-diff identity), platform, command/steps, expected and actual result, exit status, and artifact links. Redact credentials/site content. Failed checks also belong here; never replace failure evidence with a success claim.

Update the table with individual KR progress, for example `S1 done; S2 in_progress; S3/S4 not_started`, when a module is partially complete.
