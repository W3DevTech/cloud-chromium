# M02 — Isolated Spaces and independent control

Objective: a human uses Space A while an agent works in B; takeover of B affects only B.

## Proposed files

- Outer contract: `packages/contracts/src/{space,task,lease,page,error}.ts` and generated versioned wire schema.
- Fork additions: `chrome/browser/cloud_chrome/spaces/{space_service,space_registry,space_profile_manager,space_control_lease}.{h,cc}`.
- Native UI: `chrome/browser/ui/views/cloud_chrome/space_switcher.*`; these names are proposed, not existing Chromium APIs.
- Existing seams to verify at the fork pin: `chrome/browser/profiles/`, `components/tabs/public/`, `content/public/browser/{browser_context,web_contents,devtools_agent_host}.h`. Upstream Actor code is a reference, not an assumed fork dependency.

## Submodules

- [Profile/session boundaries](spaces/profiles.md)
- [Ownership and cancellation](spaces/control.md)
- [Native source assignments](../implementation/native-spaces.md), [primary sidebar](../implementation/sidebar.md)

## Key results

- **S1:** two local Spaces independently persist cookies, localStorage, IndexedDB and service-worker/cache state on the same test origin; restart restores each separately.
- **S2:** human input/navigation in A and agent actions in B work concurrently without global input blocking, focus theft, or global execution pause.
- **S3:** takeover fences old commands and queued actions in B; A continues; explicit resume requires fresh observation.
- **S4:** Space/tab close, task finish, browser restart and tab movement obey ownership rules; no user tab or persistent profile is removed as incidental cleanup.
- **S5:** the vertical sidebar is the primary Space/tab navigation and shows cloud/control state; collapse/resize, keyboard navigation, accessibility and per-Space restoration pass actual UI checks.

Track evidence in [status.md](../status.md); run the negative tests in [M07](07-validation.md).
