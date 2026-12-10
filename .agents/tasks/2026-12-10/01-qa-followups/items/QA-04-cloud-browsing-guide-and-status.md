# QA-04 No guide, and no way to tell whether Cloud browsing works

## Report

After turning on Cloud browsing there is no explanation of how it works and no way to check that it is working.

## Current state (verified by reading)

- The Labs page (`chrome://settings/labs`) has a single toggle with a short description. After relaunch, nothing visible tells the user what changed.
- There is no status surface, no first-time guidance and no health check. The control plane, sign-in, runtimes and lease state exist as scaffolding (`services/control-plane`, `packages/sdk`), but nothing in the browser reports them.
- `AGENTS.md` warns that stores and transports are scaffolding: there is no durable storage, real authorization or hosted runtime yet. The guide must not promise more than that.

## Work

Deliver in this order; each step is useful alone.

1. **Honest guide text on the Labs page.** What turns on (Spaces, product sidebar, command bar), what does not work yet, that a relaunch is needed, and a link to the docs page on the site (QA-06). Keep claims within what `status.md` records as verified.
2. **Status page** `chrome://cloud-chrome-status` (or a section on the Labs page): a checklist with a pass/fail/unknown state and a plain-language reason for each:
   - Cloud browsing enabled, and whether a relaunch is pending.
   - Signed in with the product auth server.
   - Control plane reachable (endpoint shown, redacted).
   - Active Space, its runtime generation and lease owner/epoch.
   - Command bar available (ties to QA-03).
   - Last error, with the stable machine-readable error code.
3. **Self-test button** that runs a bounded local check (create a local Space, open a tab in it, confirm isolation from the default profile) and shows the result. No cloud call unless the user is signed in.
4. **Visible indicator** in the sidebar when Cloud browsing is on (a small state badge linking to the status page).
5. **First-time hint** the first time the toggle is on after relaunch: a dismissible card with three steps.

Data for the checklist should come from existing contracts in `packages/contracts` (lease and error codes) via the native bridge; do not invent a second status model. If a datum does not exist natively yet, show "unknown" and say why.

## Acceptance

- With Labs off, none of this appears.
- With Labs on, a user with no knowledge of the project can open the status page and learn whether each part works; failure states name the failing part and the next action.
- Unit tests for the checklist state mapping; browser test that the page loads and reflects a forced failure (for example unreachable control plane).
- Evidence file; `status.md` updated only to match.

## Depends on

QA-03 (command-bar row), QA-06 (docs link target). The Labs copy can ship before the site exists if it uses a placeholder, but then the link must be fixed before release.
