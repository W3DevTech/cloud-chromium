# Space control and cancellation contract

Parent: [M02](../02-spaces.md). Proposed implementation: `space_control_lease.*`, shared `packages/contracts/src/lease.ts`.

Every command binds `{principal, teamId, spaceId, taskId, runtimeId, epoch, requestId}` to its authenticated session. Validate authorization and current epoch at dispatch, before delayed mutation, and at the worker/browser endpoint. Read/observe access is separately scoped.

1. Human-owned → explicit agent grant → agent-owned. Grant does not authorize unrelated Spaces.
2. Takeover increments the epoch, fences the old owner, cancels queued work, and stops cancellable active work for that Space. Report an already-dispatched action as possibly applied; cancellation is not rollback.
3. Release physical input only after the control transition is applied. Remote takeover acknowledgment must come from the worker, not a speculative UI flag.
4. Return to agent control only after explicit grant; refresh snapshots and element generations. Never replay timed-out mutations blindly.
5. Network loss expires the lease; stale clients cannot reacquire by replaying tokens. Reconnecting viewers authenticate again and resolve current ownership.

Use per-Space scheduling with per-page serialization where required. Prevent two local/cloud controllers from simultaneously writing one Space. A task may operate several pages, but completion should not close tabs of unknown/user origin.

ABP's global mode is insufficient. If reused, replace browser-wide input loops and global pause/mode guards; preserve viewport/focus independence across Spaces. Raw CDP/evaluate routes must not bypass this gate.
