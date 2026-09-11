# M03 — Ego-style external agent SDK

Objective: external agents control local and cloud Spaces through one small API.

Code assignments: [native adapter](../implementation/native-automation.md), [SDK/runner](../implementation/sdk.md), [wire contracts](../implementation/contracts.md).

## Proposed files / implementation seams

- `packages/sdk/src/{client,space,task,page,selectors,events}.ts`; `apps/cli/src/{main,run}.ts` (Bun).
- `packages/contracts/` owns protocol versioning, scoped handles, structured errors and receipts.
- Fork `chrome/browser/cloud_chrome/automation/{controller,snapshot_builder,action_router}.*` uses verified `WebContents`/`DevToolsAgentHost` and input APIs.
- [Ego behavior reference](../research/repos.md), [Space authority](spaces/control.md).

## API surface

- Create/resume/list Spaces and Tasks; stable page labels within a Task; explicit adoption/release and `finish({keep})`.
- Navigate; semantic snapshots; selectors and short-lived refs; screenshot; click/fill/scroll/keyboard; condition waits; evaluate; bounded raw protocol access.
- Popup/dialog/download/upload events; file chooser handling; structured receipts and cancellation/timeout outcomes.
- `handOff()` and explicit takeover operate only on the selected Space. JavaScript process exit does not close the browser/profile.

## Key results

- **A1:** two separate CLI invocations resume the same Task and page labels without creating a new Space; browser restart invalidates live refs cleanly.
- **A2:** fixtures prove DOM actions, cross-origin frames, screenshot/coordinate input, navigation waits, upload/download and popup/dialog behavior. Refs include frame/document generation and fail when stale.
- **A3:** foreign-Space IDs, stale leases and unauthorized evaluate/CDP calls are denied. Native input and raw control never bypass ownership.
- **A4:** the same example script works against local and cloud runtimes; cloud actions execute on the worker. Agent-created tabs obey keep rules and user-created tabs survive task completion.

MVP compatibility means documented Ego-style semantics, not unverified binary/API compatibility. Use a concise support matrix in test evidence; report gaps rather than claiming full parity.
