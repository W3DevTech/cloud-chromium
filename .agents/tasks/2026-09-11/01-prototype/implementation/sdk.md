# WP-04 — SDK and command-runner assignment

Parent: [M03](../modules/03-sdk.md). New TypeScript/Bun code; depends on [WP-01](contracts.md), then [native adapter](native-automation.md).

## File/function ownership

| New file | Responsibility |
| --- | --- |
| `packages/sdk/src/client.ts` | Version negotiation, authenticated transport, deadline/cancellation, reconnect; no silent retry of unknown mutations |
| `space.ts` / `task.ts` | Create/resume Space/Task handles; explicit control grants, handoff, adoption and finish |
| `page.ts` | Page-scoped methods with current runtime/document binding; serialize action requests |
| `selectors.ts` | Parse supported ref/text/role/CSS selector grammar; reject unsupported syntax before dispatch |
| `events.ts` | Register waits before triggering popup/download; consume ordered events and handle resync |
| `apps/cli/src/run.ts` | Run a user script in a fresh Bun process with SDK handles; browser process persists independently |
| `apps/cli/src/main.ts` | Connection/profile/Space selection, structured stdout and diagnostics on stderr |

## Surface / acceptance matrix

- Required core: `space`, `task`, `page`, `goto`, `snapshot`, `screenshot`, `click`, `fill`, keyboard/mouse, `evaluate`, condition waits, `handOff`, `finish`.
- Required file/event flows: popup and dialog waits, absolute local file upload via authorized broker, download save to user-chosen local path; artifacts must survive CLI exit only when explicitly saved.
- Advanced subset: raw CDP methods require capability filtering and target binding. Browser-wide `Target`/profile operations cannot escape Space ACL through a passthrough method.
- Stateful ref rule: ref carries page/frame/document/snapshot generation. Mutation or runtime change invalidates refs conservatively; stable selectors can be resolved afresh. Multi-frame ambiguity is an error.
- `finish` ends a Task and applies explicit keep rules to known agent-created tabs; it does not destroy the durable Space/profile. `openedBy=unknown` is user-owned for cleanup.

## Test assignments

`packages/sdk/test/{transport,handles,selectors,events,finish}.test.ts` verifies two processes resume same Task; script exit preserves browser; stale refs fail; popup wait is armed first; cancel returns honest applied/unknown status; missing response does not duplicate a payment-like fixture action. `examples/local-and-cloud.ts` uses the same API with runtime selection supplied by Space metadata.

Start against a deterministic test endpoint using WP-01 fixtures. Later native/cloud integration must pass the same contract suite and actual file/dialog/frame journeys. Do not implement Playwright compatibility by inference from similar method names.
