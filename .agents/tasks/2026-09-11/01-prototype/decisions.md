# Requirements and decisions

## Accepted by the user

- macOS first, initially for the team; Chromium fork is **W3Dev/chromium**.
- The public outer repository is W3DevTech/cloud-chromium. It pins the native fork at `deps/chromium` and carries a source patch against that revision. BSD-3-Clause covers project-authored code.
- Ego-like external agent CLI/SDK, with native browser integration.
- Primary navigation must be an Arc-like sidebar: Space switching, tabs, cloud state and Space control. Reuse Chromium's current vertical-tab infrastructure; this is not an optional secondary side panel.
- Each Space has an independent profile/storage session. Login in A must not log the same site into B.
- Human/agent ownership switches per Space, never across the whole browser. Other Spaces remain independently usable.
- Authenticate the browser product with our auth server, not Google browser sign-in.
- Cloud Spaces run fully in the cloud and appear in the macOS browser through remote tab surfaces.
- A local tab can reopen in a Cloud Space; loss of unsaved page state is accepted.
- CloudChromium uses the macOS bundle identifier `dev.cloudchromium.CloudChromium`
  and a dedicated cloud-and-browser icon. Both ship through the single
  [native source patch](../../../../scripts/chromium/macos-source.patch) that CI
  applies; do not apply a separate branding patch. Retain the identifier when
  selecting a signing team under D3.

## Proposed implementation defaults (not additional user promises)

- `deps/chromium` is the pinned fork path; use a controlled gclient layout described in M01.
- macOS Apple Silicon is the first build target; Intel support is a later compatibility decision.
- A Space is the session and control boundary; an agent Task is a scoped operation inside it. Finishing a Task preserves its Space/profile unless explicitly deleted.
- Each Space has one authoritative runtime. Mixed local/cloud storage within a single Space is deferred.
- Local-to-cloud move targets an existing Cloud Space's session, or an explicitly created new Space. Re-authentication is permitted; no blanket guarantee of portable logins.
- Prototype cloud runtime: Linux worker with persistent volume, encrypted transport, bounded lifetime, and one exclusive profile writer. Provider and exact isolation technology remain open.
- Profile storage persists; after restart, tasks are restored as interrupted, not automatically resumed with stale authority.

## Integration environment

- The user approved the current Linux machine for acceptance work and asked for
  a minimal auth server with no Java. Linux integration uses one upstream Dex
  container on IPv4 loopback with TLS and a public S256 PKCE client. The selected prototype operator configuration persists signing state in a private SQLite volume. The test
  issuer is `https://127.0.0.1:19443/dex`. See the [local setup](../../../../services/auth-server/README.md).
- The current Linux machine is approved for the worker and test issuer.
- GitHub Actions hosts the full integration test. The packaged arm64 app runs on a GitHub-hosted Mac. Its worker and Go Dex issuer run on a separate GitHub-hosted Ubuntu runner. Both runners connect outbound to a temporary WireGuard relay on the approved Linux machine. The Mac uses pinned SSH to forward the issuer, HTTPS/WSS gateway and fixture page over loopback. The workflow records both hosts’ locations and the worker’s resource use. A Debian guest on the Mac remains available through the optional `runner-vm` configuration. [Acceptance workflow](../../../../.github/workflows/mac-linux-acceptance.yml).

On December 1 the user selected **one profile window per Space** for D6.
Explicit sidebar selection must show and activate the chosen Space's existing
window. Background agent work and lease changes must preserve human focus.

On December 10 the user refined this for the Labs Space layout: **a Space is
one browser window owned by one profile, and a profile may own many Spaces.**
Switching to another profile's Space is a seamless window swap (the target
window takes the same frame; the previous one is hidden), so only one Space
window is on screen. The full-height sidebar shows that Space's pinned tabs as
a 4-column grid; extensions and the app menu stay; the Space selector rail is
removed in favour of the toolbar Spaces button, its overview and Alt+S quick
switching. The profile-keyed `SpaceRegistry` (cloud, lease and command-bar
bindings) is kept as is; the window-level model sits on top of it in
`SpaceWindowSwitcher`. Rekeying the registry by window is a follow-up.

Also on December 10 the user chose to **keep agent and cloud Spaces live while
hidden**: a Space that is cloud-paired or held by an active agent lease keeps
rendering when another Space is swapped in, so the agent always sees the live
page. It still appears in the overview. Ordinary hidden Spaces stop rendering
as stock Chromium does.

On December 10 the user settled **D1** and **D2**:

- **D2:** host the worker on one boat.dev sandbox, within a $20/month budget,
  in any region. No separate VM. The product origin is the sandbox's
  `on.boat.dev` hosted-port URL, because boat.dev does not support custom
  domains. The plan and spike gates are in
  [deployment-strategy.md](deployment-strategy.md).
- **D1:** product accounts are email/password accounts managed by Better Auth,
  stored in a Neon Postgres database through Drizzle. Anyone can sign up.
  Email (verification, password reset) will use zsend.dev, configured later.
  This replaces Dex for production; Dex remains the local and CI integration
  issuer. `cloudchromium.w3dev.app` remains the product site. See
  [packages/auth](../../../../packages/auth/README.md).

On December 17 the user settled how the browser gets a cloud sandbox:

- **D6:** cloud sandboxes are keyed to the **installation, not a user
  account**. When Cloud browsing is turned on, the browser creates a system ID
  for that install, registers it with the launcher on Vercel (which holds the
  boat.dev key and records the ID in Neon) and gets one boat.dev sandbox for
  that install. There is no sign-in step in the browser. Reason given: the only
  sign-in the user saw in the browser was Google's, and an account step is not
  wanted. This changes WP-13: the launcher's `/api/sandbox` is keyed by user
  session today; it needs an install-registration route and install tokens, and
  budget limits move to per-install and daily caps.

## Open decisions

| ID | Missing input / evidence | Work that can proceed |
| --- | --- | --- |
| D3 | macOS signing/team-distribution identity | Unsigned development build; packaging design |
| D4 | Exact supported session export categories | URL-only move with explicit login fallback |
| D5 | Team Space sharing policy: personal by default vs shared sessions | Deny-by-default membership ACL; explicit grants |

Not initially promised: Chrome Sync, DRM services, universal profile import, invisible authentication migration, live memory migration, production scale, or unrestricted access to Google services. ABP is a research reference unless the exact W3Dev fork contains/adopts its changes.
