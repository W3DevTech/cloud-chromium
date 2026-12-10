# Cloud Chrome prototype plan

Build a macOS-first team browser using `W3Dev/chromium`, with primary Arc-like sidebar navigation, isolated local/cloud Spaces and an Ego-style external agent SDK. This is an implementation plan; no prototype has been built.

## Tracking and reading order

- [status.md](status.md) is the single implementation tracker: module state, key-result evidence, next action, and blockers.
- [goal.md](goal.md) is the Codex execution contract; [decisions.md](decisions.md) separates accepted requirements from open choices.
- [deployment-strategy.md](deployment-strategy.md) records the approved hosting plan, product origin and account storage (D1, D2).
- [research/repos.md](research/repos.md) records inspected repositories, source revisions, and integration boundaries.
- [Cloud-tab precedents](research/cloud-tab-precedents.md) informs the transport/viewer-lifecycle gate within WP-07; no vendor is selected by this research.
- [Implementation assignments](implementation/index.md) maps requirements to concrete work packages, source seams, contracts and tests.
- Module documents use objectives and measurable key results. Their proposed code paths are relative to the project root unless stated otherwise; they do not imply files already exist.

## Delivery sequence

| Stage | Objective / module | Depends on |
| --- | --- | --- |
| 1 | [M01: reproducible fork baseline](modules/01-foundation.md) | Fork access and build resources |
| 2 | [M02: isolated Spaces and scoped control](modules/02-spaces.md) | M01 |
| 3 | [M03: external SDK](modules/03-sdk.md) | M02 contracts; local actions |
| 4 | [M04: own identity and authorization](modules/04-identity.md) | Provider selection; M02 contracts |
| 5 | [M05: persistent Cloud Spaces](modules/05-cloud.md) | M01 Linux build; M02/M04 |
| 6 | [M06: integrated remote tabs and migration](modules/06-remote-tabs.md) | M03/M05 |
| 7 | [M07: team acceptance and handoff](modules/07-validation.md) | M01–M06 |

Research spikes may run in parallel. Establish the two-Space isolation/takeover proof before expanding the SDK. Prove one remote interactive tab before investing in cloud capacity automation.

Submodule setup is **deferred by the user**. Contract/service/SDK-fixture work can precede M01; native builds and integration gates require the later checkout. Do not download or register Chromium during this documentation task.

## Architectural invariants

1. One Space owns one independent profile/session; tasks operate inside Spaces.
2. A Space has one authoritative runtime and one human/agent controller at a time. Different Spaces operate concurrently.
3. The runtime validates scoped authority for every action, including raw protocol/evaluation escape hatches.
4. Product identity comes from our auth server; website identity remains in the Space profile.
5. Moving a tab reopens its URL remotely. Unsaved state loss is accepted; session transfer is best effort and must not overwrite another Space's account.
6. Chromium is a pinned submodule, not copied into the outer repo. Other repositories are added only after identification and evaluation.
7. The sidebar is the primary Space/tab/control surface, extending Chromium's vertical-tab infrastructure. Vertical tabs do not relax profile isolation.

## Completion

Complete only when all required key results in [status.md](status.md) have reproducible evidence and the [acceptance journey](modules/07-validation.md) passes. Documentation readiness and implementation readiness are separate states.
