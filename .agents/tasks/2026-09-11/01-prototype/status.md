# Implementation status

Updated: 2026-09-11. Overall: **not_started**. Planning: **ready**.

This is the single status source linked from both [plan.md](plan.md) and [goal.md](goal.md). States: `not_started`, `in_progress`, `blocked`, `done`. A module is done only when every listed key result has passing evidence.

| Module | State | Required key results | Evidence / blocker |
| --- | --- | --- | --- |
| M01 Foundation | not_started | F1 fork pin; F2 macOS build/launch; F3 Linux worker build | Submodule setup explicitly deferred by user |
| M02 Spaces | not_started | S1 storage isolation; S2 independent control; S3 fenced takeover; S4 lifecycle; S5 primary sidebar | Native/sidebar assignments; D6 shell decision |
| M03 SDK | not_started | A1 persistent handles; A2 actions/observation; A3 scoped escape hatches; A4 local/cloud parity | Depends on Space authority |
| M04 Identity | not_started | I1 own login; I2 team/Space ACL; I3 token lifecycle | Auth repository/provider unspecified |
| M05 Cloud | not_started | C1 worker isolation; C2 persistent profile; C3 reconnect/lease; C4 hosted runtime | Provider/account/region unspecified |
| M06 Remote tabs | not_started | R1 interactive stream; R2 bridges; R3 migration | No streaming implementation |
| M07 Acceptance | not_started | V1 end-to-end journey; V2 negative/recovery suite; V3 reproducible handoff | No implementation tests run |

## Current handoff

- Completed: initial modular plan plus expanded gh-helper/Luna code research, ten implementation assignments, primary sidebar requirement and source-level checks. See [planning evidence](evidence/planning-review.md) and [expanded research](research/implementation-queries.md).
- Next: WP-01 schemas/contracts and WP-04/06 fixtures can start without Chromium. M01 checkout/build is deferred; D1/D2/D6 remain explicit integration decisions.
- No commits, submodules, application code, cloud resources, or session transfers have been created by this planning task.
- Internet precedent review completed: [sources and adopted changes](research/cloud-tab-precedents.md). Transport evaluation, viewer grants/lifetimes, sidebar surface switching and remote prompt tests added; no implementation or performance result claimed.

## Work-package execution

Details and KR mapping: [assignment index](implementation/index.md). This table tracks code delivery, not whether assignment documents exist.

| Package | State | Next evidence / dependency |
| --- | --- | --- |
| WP-01 Contracts | not_started | Schema/transition/replay fixtures |
| WP-02 Native Spaces | not_started | Deferred M01; profile/window/control tests |
| WP-03 Native automation | not_started | Deferred M01; backend reuse spike and native adapter |
| WP-04 SDK | not_started | WP-01; fake endpoint then native/cloud parity |
| WP-05 Identity | not_started | D1; provider adapter and negative vectors |
| WP-06 Cloud control | not_started | Registry/lease/provider fixtures; D2 for hosting |
| WP-07 Remote surface | not_started | Transport comparison + viewer/runtime lifecycle gate; later capture/hosted R1 |
| WP-08 Move/UX | not_started | Transfer state machine and journey tests |
| WP-09 Integration | not_started | Contract tests now; native/cloud checks later |
| WP-10 Sidebar | not_started | Vertical-tab default/presentation adapters; D6; S5 UI evidence |

## Evidence protocol

Create `evidence/<key-result>-<short-name>.md` when executing a check. Include date, outer/fork SHA (or dirty-diff identity), platform, command/steps, expected and actual result, exit status, and artifact links. Redact credentials/site content. Failed checks also belong here; never replace failure evidence with a success claim.

Update the table with individual KR progress, for example `S1 done; S2 in_progress; S3/S4 not_started`, when a module is partially complete.
