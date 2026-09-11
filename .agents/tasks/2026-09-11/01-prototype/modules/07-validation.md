# M07 — Acceptance and reproducible handoff

Objective: demonstrate the complete team workflow and provide evidence another developer can reproduce.

Build/test ownership and pre-checkout work: [WP-09](../implementation/verification.md).

## Proposed verification files

- `tests/fixtures/session-site/` (same-origin login/storage fixtures, cross-origin frames and files).
- `tests/integration/{space-isolation,takeover,sdk,identity,cloud-reconnect,tab-transfer}.test.ts`.
- Fork native browser tests beside `chrome/browser/cloud_chrome/` for native input/control and lifecycle behavior.
- Evidence lives in this task's `evidence/`, linked from [status.md](../status.md). Test filenames/commands remain proposed until implemented.

## V1 — Acceptance journey

1. Build/install/launch the macOS fork; authenticate against the selected own auth server.
2. Use the primary vertical sidebar to create/switch local Spaces A and B. Log fixture Account 1 into A; B remains logged out and can use Account 2. Verify collapse/resize/keyboard/accessible Space and tab navigation.
3. External SDK operates B while a human browses A. Take over B; prove stale and queued B actions cannot continue and A is unaffected.
4. Create Cloud Spaces C/D on hosted Linux workers. Prove profile/session and team isolation.
5. Open C inside the Mac UI; complete input, clipboard/upload/download and SDK actions with scoped handoff.
6. Disconnect/reconnect C; restart its worker separately. Demonstrate documented persistence and invalidation behavior.
7. Move a local tab to C; accept page-state loss; verify destination account remains C's and failure preserves the source.

## V2 — Negative and recovery suite

Reject foreign Space/team IDs, stale epochs, expired/revoked credentials, old-runtime tokens, unauthorized raw protocol calls and duplicate profile writers. Cover tab close mid-action, runtime loss, transfer retry, logout during control, malformed input and user-created tab preservation. Inspect screenshots/logs for accidental credential retention.

## V3 — Handoff package

Provide exact outer/fork SHAs, dependency/toolchain pins, build/test commands, launch instructions, signed/internal distribution status, cloud configuration without secrets, known limitations and an SDK example. Reproduce the critical journey from those instructions. Document how future Chromium updates are built and checked.

No `done` status without actual expected/observed outcomes. A localhost worker is useful development evidence but cannot substitute for hosted-cloud V1 checks. Auth/cloud/signing inputs may remain explicit blockers while independent implementation proceeds.
