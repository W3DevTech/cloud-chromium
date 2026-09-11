# WP-09 — Integration/build assignment

Parent: [M07](../modules/07-validation.md). Keep status and evidence in the task directory; do not add duplicate completion checklists to every package.

## Before the deferred Chromium checkout

1. Establish Bun workspace contracts/test harness with named schemas and deterministic time/lease fixtures.
2. Implement fake native-runtime and cloud-provider adapters exercising the same command/auth/receipt schemas as the eventual endpoints.
3. Test control-plane storage transactions, SDK reconnect/idempotency, issuer-adapter failure cases and transfer state machine.
4. Record this as package-level progress only. Native/profile/capture/hosted KRs remain unverified.

## Native build integration, later

- Native implementation lives inside the fork's proposed `chrome/browser/cloud_chrome/` source sets, not uncompiled C++ files in the outer JS workspace.
- Add feature flag/build integration through the narrow browser startup/service/UI registration points selected in WP-02. Respect Chromium dependency layering; use `gn check` to catch cycles.
- Use existing Profile/window collection browser tests and Actor/DevTools tests as patterns. New native tests must exercise our services without requiring Google Glic eligibility.
- Resolve actual test executable with `gn refs out/<config> <test-path> --testonly=true --type=executable`; build/run the returned target with focused filters. Suggested commands are not evidence until executed against a real checkout.
- Pin outer SHA, fork gitlink, dependency state and GN args together. Verify OS SDK/architecture and Linux compositor setup before claiming reproducibility.

## Cross-package matrix

| Journey | Unit/contract proof | Native / hosted proof |
| --- | --- | --- |
| Two Space profiles | Registry uniqueness | Same-origin cookies/IDB/service workers isolated after restart |
| Human A + agent B | Epoch/CAS tests | Concurrent real input and B native actions; scoped takeover |
| External SDK | Two runner invocations, refs/events | Actual iframe/input/files/dialog fixtures |
| Own login | Protocol negative vectors | Selected own issuer and revoked membership during control |
| Cloud Space | Allocation/volume lease model | Hosted worker, persistent profile, reconnect/old-worker fencing |
| Remote surface | Stream generations/input transforms | Continuous frames, focus/IME, latency and network loss |
| Move | Idempotent transfer transitions | Correct destination account and safe source close |

R1/C3 also require the [transport/lifecycle gate](transport-evaluation.md): viewer expiry with browser still alive, runtime expiry, warm reconnect vs profile restart, stale input during sidebar switching, browser-owned prompts and selected authenticated fallback behavior. Compare rendering modes without modifying fixture CSS to hide defects.

## Handoff artifacts

Populate `evidence/<KR>-*.md`, a versioned feature support matrix, test reports and SDK example. Document expected errors and known limitations. Include local/cloud instructions and cleanup commands that identify exact resources; no credentials in task docs. A docs-only review cannot satisfy V1–V3.
