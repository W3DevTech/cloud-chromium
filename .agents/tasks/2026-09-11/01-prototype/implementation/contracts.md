# WP-01 — Shared authority and wire contracts

Parent: [assignments](index.md). Code ownership: **new** `packages/contracts/src/`, protocol schema/generation and contract tests. No Chromium checkout required to define/test this boundary.

## Entities and invariants

| Entity | Required fields / responsibility |
| --- | --- |
| Space | `id`, `teamId`, `ownerId`, `profileRef`, `location`, `runtimeGeneration`, `lifecycleState`; immutable Space identity |
| Task | `id`, `spaceId`, `createdBy`, `state`, page-label map, explicit keep/adopt records; multiple tasks may exist but one controller lease owns actuation |
| Page | `id`, `spaceId`, runtime-local target binding, `documentGeneration`, URL/title, `openedBy`; labels belong to Tasks |
| Lease | `spaceId`, `holder`, `principalId`, monotonically increasing `epoch`, expiry, `runtimeGeneration` |
| Command | `protocolVersion`, `requestId`, scoped IDs, expected epoch/generation, method, parameters, bounded deadline |
| Receipt | request ID, `accepted/applied/failed/cancelled/unknown`, error code, events cursor, updated generation; receipt alone is not semantic success |
| ViewerGrant | viewer ID, authenticated subject, Space/page/runtime generation, stream generation, capabilities, expiry; neither endpoint URL nor observing grants control |

The endpoint derives principal/team from authentication; client-supplied IDs are assertions to validate, not authority. Store local registry durably in a dedicated product-data store outside individual website profiles. Cloud metadata lives in the control-plane database, with the same wire invariants.

## Exact new files and assignments

- `space.ts`, `task.ts`, `page.ts`, `lease.ts`: validation/schema and explicit state-transition helpers.
- `command.ts`, `receipt.ts`, `error.ts`: discriminated method/result types and stable errors (`NOT_AUTHORIZED`, `LEASE_STALE`, `RUNTIME_REPLACED`, `REF_STALE`, `DEADLINE_EXCEEDED`, `OUTCOME_UNKNOWN`).
- `schema/` plus a generator: single versioned JSON/wire definition consumed by TypeScript and the native parser; do not maintain contradictory TS/C++ contracts manually.
- `events.ts`: monotonically ordered cursor per runtime/Space; reconnect may report `RESYNC_REQUIRED` if events expired.
- `transfer.ts`: explicit source/destination Space IDs, idempotency key and terminal transfer state; no implicit cookie export.
- `stream.ts`: viewer states `connecting/streaming/reconnecting/expired/closed`, separate from runtime state; tab/viewport generation acknowledgments and `runtime_ended`/`resync_required` events. See [transport gate](transport-evaluation.md).

## Command lifecycle

Authenticate → authorize method/Space → compare epoch/runtime → validate target generation → serialize conflicting actions → recheck authority before mutation → execute → emit receipt/event → observe result. Cancellation fences future work; already-dispatched writes can return unknown outcome.

Takeover uses an atomic epoch increment and runtime acknowledgment. Worker replacement increments runtime generation; an old worker loses its storage/control lease before a new writer starts. Graceful shutdown, disconnect and authorization removal are distinct transitions.

## Tests and handoff

Proposed `packages/contracts/test/{schema,transitions,replay}.test.ts`: malformed messages, mixed Space/page IDs, epoch regression, stale runtime, duplicate mutating request, cancellation after dispatch, expired cursor. Run through Bun; generate native-parser fixtures from the same test vectors. No access token or exported website credential enters a durable command log.
