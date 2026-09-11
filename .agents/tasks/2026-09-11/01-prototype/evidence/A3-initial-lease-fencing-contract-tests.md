# A3 initial lease-fencing contract tests

- Date: 2026-09-11
- Platform: Linux dev container (Ubuntu 24.04.4 LTS)
- Outer repo revision: `e3bc117d81ac73211fa48ca3a96f576c18994dd3`
- Fork revision: not applicable (M01 checkout deferred)
- Workspace state: dirty, newly added scaffold files only

## Scope

Initial implementation scaffold for WP-01/WP-04/WP-06/WP-09 with executable lease-fencing checks:

- Contracts: `Space`, `Lease`, `CommandEnvelope`, `Receipt`, error codes
- Lease transitions: initial grant and takeover epoch increment
- Command fencing: stale epoch and runtime generation mismatch rejection
- Control-plane lease evaluation and SDK dispatch integration

## Commands

1. `source ~/.bashrc && bun --version`
2. `source ~/.bashrc && bun install`
3. `source ~/.bashrc && bun test`

## Expected

- Bun available and dependencies install successfully.
- Unit and integration tests pass, including stale lease rejection after takeover.

## Actual

- Bun installed and resolved to version `1.4.2`.
- `bun install` succeeded.
- `bun test` passed:
  - `tests/integration/contracts-leases.test.ts`
  - `packages/contracts/test/schema.test.ts`
  - `packages/contracts/test/lease.test.ts`
  - `services/control-plane/test/leases.test.ts`
- Aggregate result: `5 pass`, `0 fail`.

## Exit status

- Test command exit code: `0`

## Notes

- This evidence demonstrates partial progress toward A3/C3 semantics and WP-01 contract execution.
- It does not claim completion for A1-A4, C1-C4, or M07 acceptance journeys.
