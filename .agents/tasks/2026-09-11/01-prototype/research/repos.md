# Repository research — 2026-09-11

Read-only research by Luna subagents, with primary-source cross-checks. No browser execution, dependency installation, fork checkout, or build was performed. Branch tips are snapshots, not permanent compatibility promises.

## Required repository: W3Dev/chromium

- [Repository](https://github.com/W3Dev/chromium): public fork of `chromium/chromium`, default `main`.
- Inspected SHA: [`f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`](https://github.com/W3Dev/chromium/commit/f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1), committed 2026-09-10; [version](https://github.com/W3Dev/chromium/blob/f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1/chrome/VERSION) `155.0.8052.0`.
- `gh api repos/W3Dev/chromium/compare/main...chromium:main` returned `ahead_by=343`, `behind_by=0`, merge base equal to W3Dev tip: upstream head was 343 commits ahead of this fork. There were no divergent product commits in that comparison. This is **not an ABP-derived fork**.
- Planned dependency: URL `https://github.com/W3Dev/chromium.git`, path `deps/chromium`, initial candidate pin as above. Chromium `DEPS`/gclient still manages its additional dependencies; see [M01](../modules/01-foundation.md).

Source seams at that SHA (not guaranteed stable public SDK APIs):

| Area | Existing source path inside fork |
| --- | --- |
| Profile lifecycle | `chrome/browser/profiles/profile_manager.h` |
| Native windows/tabs | `chrome/browser/ui/browser.h`, `chrome/browser/ui/tabs/tab_strip_model.h` |
| Navigation | `content/public/browser/navigation_controller.h` |
| In-process CDP client | `content/public/browser/devtools_agent_host.h` (`GetOrCreateForTab`, `AttachClient`, `DispatchProtocolMessage`) |
| Page observation | `content/public/browser/web_contents.h`; verify AX snapshot/frame policy at implementation |
| macOS / Views | `chrome/browser/ui/cocoa/`, `chrome/browser/ui/views/frame/browser_view.cc` |

## Upstream/reference repositories

- [chromium/chromium](https://github.com/chromium/chromium): source/build reference and upstream maintenance source, not an alternate product fork. Prior gh-helper `ask_question` research surfaced Actor/Glic; direct upstream [actor_task.h](https://github.com/chromium/chromium/blob/main/chrome/browser/actor/actor_task.h) and [actor_keyed_service.h](https://github.com/chromium/chromium/blob/main/chrome/browser/actor/actor_keyed_service.h) verified control states and profile scoping. These moving-main references are research leads, not a verified dependency at the W3Dev pin. Actor has Chrome/Glic dependencies and in-memory tasks; do not assume an independent SDK or restart-persistence solution.
- [Chromium remoting](https://github.com/chromium/chromium/tree/main/remoting): inspect `remoting/docs/architecture.md`, `remoting/protocol/{webrtc_transport,webrtc_connection_to_client,authenticator,session}.h`, and `remoting/host/`. CRD is a desktop-remoting reference, not a ready-made tab streaming service with our identity backend. No CRD Google service access assumed.
- [theredsix/agent-browser-protocol](https://github.com/theredsix/agent-browser-protocol): optional source reference only, **not a required submodule**. Prior inspection at `883cc32cd1ed8557f5cdd94074292ec5ced6a85a` found REST/MCP, native action plumbing, snapshots/events and global human-mode controls in `chrome/browser/abp/`. Its Chromium M146 base and global mode must not determine this project's architecture. Inspect `LICENSE.abp` and modified-source notices before any port.
- gh-helper could answer upstream Chromium questions; ABP returned “Repository not found” from its indexed question backend, so direct source was used. Indexed answers were treated as research leads, not proof of implementation.

## Auth candidate — not selected

Local `W3Mirror/w3dev-core` at `08dc0b994253aec021f27f1d570359b827019638` contains `sites/app.w3dev/auth/` (`@w3dev/auth`). Source files: `README.md`, `src/lib/auth.ts`, `src/middleware/auth-middleware.ts`, `src/database/schema.ts`, `src/lib/user-client-service.ts`.

Its README describes Hono/Better-Auth, Cloudflare D1 and hosted login; source contains client/role/session structures. This is a plausible existing team-auth seam, **not verified OIDC issuer/PKCE support**. The inspected source search did not establish issuer discovery/JWKS/native authorization endpoints. README cloning instructions also point to a different historical repo layout. Resolve D1 before selecting a repo or adding `deps/auth-server`; don't silently copy this package or claim its deployed behavior.

## Supporting primary references

- Ego behavior was read from the local skill at `/Users/ashutosh/.codex/skills/ego-browser/SKILL.md` (version 2.0.0, dated 2026-09-01). It describes public behavior, not Ego's implementation. Its TaskSpace lifecycle is adapted into durable Spaces plus scoped Tasks here; this is not a claim of exact API compatibility.
- [Chromium macOS build](https://chromium.googlesource.com/chromium/src/+/main/docs/mac_build_instructions.md)
- [Profile architecture](https://www.chromium.org/developers/design-documents/profile-architecture/), [user-data directory](https://chromium.googlesource.com/chromium/src/+/HEAD/docs/user_data_dir.md)
- [OAuth for native apps](https://www.rfc-editor.org/rfc/rfc8252), [OIDC Core](https://openid.net/specs/openid-connect-core-1_0.html)
- [Device-bound sessions](https://www.w3.org/TR/dbsc/): reason not to promise universal credential migration.

Only W3Dev/chromium is a confirmed repository dependency. Streaming library/provider and auth-server choice remain evaluated integration decisions, not invented required repos.
