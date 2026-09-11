# Requirements and decisions

## Accepted by the user

- macOS first, initially for the team; Chromium fork is **W3Dev/chromium**.
- Outer repository is `cloud-chrome`; Chromium will be a Git submodule. An auth-server repo may also become a submodule once identified.
- Chromium submodule setup is explicitly deferred to a later stage; documentation/source research and independent code planning proceed without it.
- Ego-like external agent CLI/SDK, with native browser integration.
- Primary navigation must be an Arc-like sidebar: Space switching, tabs, cloud state and Space control. Reuse Chromium's current vertical-tab infrastructure; this is not an optional secondary side panel.
- Each Space has an independent profile/storage session. Login in A must not log the same site into B.
- Human/agent ownership switches per Space, never across the whole browser. Other Spaces remain independently usable.
- Authenticate the browser product with our auth server, not Google browser sign-in.
- Cloud Spaces run fully in the cloud and appear in the macOS browser through remote tab surfaces.
- A local tab can reopen in a Cloud Space; loss of unsaved page state is accepted.

## Proposed implementation defaults (not additional user promises)

- `deps/chromium` is the pinned fork path; use a controlled gclient layout described in M01.
- macOS Apple Silicon is the first build target; Intel support is a later compatibility decision.
- A Space is the session and control boundary; an agent Task is a scoped operation inside it. Finishing a Task preserves its Space/profile unless explicitly deleted.
- Each Space has one authoritative runtime. Mixed local/cloud storage within a single Space is deferred.
- Local-to-cloud move targets an existing Cloud Space's session, or an explicitly created new Space. Re-authentication is permitted; no blanket guarantee of portable logins.
- Prototype cloud runtime: Linux worker with persistent volume, encrypted transport, bounded lifetime, and one exclusive profile writer. Provider and exact isolation technology remain open.
- Profile storage persists; after restart, tasks are restored as interrupted, not automatically resumed with stale authority.

## Open decisions

| ID | Missing input / evidence | Work that can proceed |
| --- | --- | --- |
| D1 | Auth-server repo and issuer/protocol support | OIDC adapter contract and test issuer |
| D2 | Cloud provider/account, region, budget, credentials | Local Linux worker and transport proof |
| D3 | macOS signing/team-distribution identity | Unsigned development build; packaging design |
| D4 | Exact supported session export categories | URL-only move with explicit login fallback |
| D5 | Team Space sharing policy: personal by default vs shared sessions | Deny-by-default membership ACL; explicit grants |
| D6 | Whether all profile-bound Spaces must occupy one physical macOS window | Sidebar design and isolated profile/window proof; explicitly test unified-shell integration before visual acceptance |

Not initially promised: Chrome Sync, DRM services, universal profile import, invisible authentication migration, live memory migration, production scale, or unrestricted access to Google services. ABP is a research reference unless the exact W3Dev fork contains/adopts its changes.
