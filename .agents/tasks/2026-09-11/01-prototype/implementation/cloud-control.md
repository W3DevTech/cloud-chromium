# WP-06 — Cloud registry and worker assignment

Parent: [M05](../modules/05-cloud.md). These are new project services, not features already provided by Chromium/ABP.

## Storage model (logical schema; DB/provider choice remains open)

| Record | Constraints |
| --- | --- |
| `spaces` | UUID, team/owner, location, profile ref, lifecycle; ownership ACL enforced on all lookups |
| `space_members` | unique `(space_id, subject_id)`, role; sharing is explicit |
| `runtime_allocations` | Space, generation, worker ID, state, last heartbeat; at most one writable active allocation |
| `control_leases` | Space PK, holder, epoch, expiry; compare-and-swap transitions |
| `profile_leases` | Space/profile PK, worker generation, expiry; prevent simultaneous writers |
| `tab_checkpoints` | Space/page ID, latest acknowledged URL/title; no live heap guarantee |
| `viewer_sessions` | viewer ID, subject, Space/page/runtime generation, expiry and capabilities; independent of profile lifetime and control lease |
| `transfers` | unique principal/idempotency key, source/destination, phase and resulting tab ID |
| `artifacts` / `audit_events` | scoped ownership, expiry/size; redact site credentials and page content by default |

## New file assignments

- `services/control-plane/src/spaces.ts`: create/list/delete with ACL, durable metadata and explicit profile-deletion workflow.
- `runtimes.ts`, `scheduler.ts`: `allocate`, `heartbeat`, `stop`, `replace`; provider interface supplies launch/stop/volume operations. Retry allocation idempotently.
- `leases.ts`: atomic grants/takeover/revocation. Issue runtime-bound authorization after database commit; await runtime fencing acknowledgment before interactive takeover succeeds.
- `signaling.ts`: authenticated stream-session setup, viewer/Space binding, transport negotiation, TURN credential expiry if used, and reconnect/resync.
- `artifacts.ts`: authorize uploads/downloads by Space; constrained worker paths, size bounds, signed short-lived retrieval if object storage is selected.
- `services/worker/src/supervisor.ts`: launch fork, readiness probe, crash observer, graceful shutdown. Never launch arbitrary client-provided executable/flags.
- `profile-volume.ts`: exclusive mount, safe shutdown/checkpoint, runtime-generation fencing; stopped profile persistence separate from ephemeral worker filesystem.
- `session-registry.ts`, `auth.ts`: map authorized Space/page IDs to native endpoints; verify every action, viewer and artifact request.

## Lifecycle integration

Creating a cloud Space reserves storage but need not start a worker. Opening it allocates/reuses a runtime, then authenticates a stream. Client disconnect expires control according to policy while profile remains. Replacement requires fencing/stopping the previous writer; database expiry alone cannot prove a partitioned worker has stopped writing. Use storage/orchestrator fencing or refuse replacement until exclusivity is proven.

Track viewer grant expiry, controller lease expiry, worker keepalive deadline and persistent-profile retention independently. A viewer reconnect reauthenticates and resolves current page/runtime generations; it neither restarts a still-live browser nor reacquires control implicitly. Runtime expiry ends all its streams, while persisted Space/profile records survive according to explicit retention. These distinctions follow the [live-view/reconnect precedents](../research/cloud-tab-precedents.md).

## Tests

Proposed `tests/integration/cloud-control.test.ts`: concurrent allocation, failed launch, stale heartbeat, network-partitioned old writer, wrong-team stream attach, reconnect, membership revocation and artifact traversal. Local fake provider tests may begin before the submodule; C4 still requires actual hosted Linux execution.
