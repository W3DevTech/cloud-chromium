# Codex goal: Cloud Chrome team prototype

## Objective

Deliver an installable macOS browser based on `W3Dev/chromium` with primary sidebar navigation, isolated local/cloud Spaces, external agent automation, our own authentication, and human takeover limited to the selected Space.

## Start / resume

1. Read applicable repository instructions, then [plan.md](plan.md), [decisions.md](decisions.md), and [status.md](status.md).
2. Read the module and linked [implementation assignment](implementation/index.md) for the next unfinished key result; verify source revisions before relying on research.
3. Inspect both outer-repo and submodule changes. Preserve user work; do not infer completion from an existing binary or documentation.

## Execution contract

- [status.md](status.md) is the sole source of implementation state. Update it when work starts, a key result passes, a blocker changes, and before handoff.
- Record test command, revision, environment, outcome, and artifact link for completed key results under `evidence/`. Keep the main docs concise.
- Use Bun/TypeScript for custom SDK/services/tooling where appropriate. Preserve Chromium's native C++/GN/depot_tools/Python build workflow.
- Use Luna subagents for bounded repository exploration or independent module work. Give each a precise scope and inspect their evidence.
- Submodule setup is deferred by the user. Until that stage, work on contracts, service logic and fixtures without registering/downloading Chromium. Later keep the fork at `deps/chromium` and record its tested SHA; do not substitute upstream or ABP.
- Use `feat/`, `fix/`, or `chore/` branches. Keep nested-repo commits and outer gitlink updates explicit. This file itself is not authorization to push, deploy, incur cloud costs, or transfer real session credentials.
- Implement server/runtime authorization, not merely UI toggles. Space B takeover must not pause or disable human activity in Space A.
- Implement the [sidebar assignment](implementation/sidebar.md) using existing vertical-tab infrastructure. A toolbar-only Space menu or auxiliary SidePanel is not the requested primary navigation.
- Do not silently choose an unspecified auth repository, cloud account, or deployment region. Progress with interfaces/local fixtures while recording the missing decision.
- Do not mark cloud acceptance complete using only local mocks. Do not call a plan, SDK-only demo, or unlaunched build the finished prototype.

## Required outcomes

Use the measurable key results in [M01](modules/01-foundation.md), [M02](modules/02-spaces.md), [M03](modules/03-sdk.md), [M04](modules/04-identity.md), [M05](modules/05-cloud.md), [M06](modules/06-remote-tabs.md), and [M07](modules/07-validation.md).

## Handoff

Report completed key results, exact source revisions, verification evidence, remaining failures, and next action. Set the overall implementation state to `done` only after every required key result passes; otherwise retain an honest partial or blocked state.
