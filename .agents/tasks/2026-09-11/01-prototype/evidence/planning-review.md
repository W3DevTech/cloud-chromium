# Planning validation — 2026-09-11

Scope: documentation only. No implementation key result is claimed complete.

- Local Git checks: `git status --short --branch`, `git remote -v`, and `git rev-parse --show-toplevel` confirmed an empty outer repository on unborn `main`, no configured remote, and the requested root.
- Live `gh api` metadata, commit and comparison reads confirmed the W3Dev fork URL/default branch and SHA recorded in [research](../research/repos.md). The comparison direction was checked explicitly: upstream was ahead of W3Dev, not vice versa.
- A Bun recursive Markdown check verified local file links, final newlines and absence of trailing whitespace. No broken links or formatting errors were reported.
- Luna foundation review identified a gclient/submodule orchestration risk. [M01](../modules/01-foundation.md) now requires proving the layout in scratch before syncing a working submodule, and specifies the exact URL/path/candidate SHA.
- Luna cloud/control review found no concrete unintended global handoff or guaranteed session-migration behavior in the written plan.
- Initial entry points were `plan.md` 37 lines and `goal.md` 31 lines; later steering added short links/invariants. Detailed assignments remain separate from those entry points.

## Expanded planning pass

- User deferred submodule setup and requested code-grounded assignments; the implementation index now links ten work packages with existing source seams, proposed files, dependencies and tests.
- Luna agents and the parent queried gh-helper on upstream Chromium; selected headers were checked at the W3Dev pin. Auth repo indexing failed, so local auth-code/routes/schema were inspected without changing them.
- Native profile/window invariant, AX frame policy, Actor resume/cancel behavior and continuous video-capture API informed concrete assignments. Findings and rejected helper inferences are recorded in `research/implementation-queries.md`.
- User required primary Arc-like sidebar navigation. Verified vertical-tab region/controller/preferences and added WP-10/S5, updated both entry points and the tracker. No horizontal-toolbar-only substitute is considered complete.

Limitations: source inspection is not runtime testing; external source URLs were collected from research rather than exhaustively link-crawled. Auth issuer, cloud deployment and signing inputs remain unresolved. No application builds/tests, real credential transfers, submodule downloads, commits or deployments occurred.

## Internet precedents pass

Reviewed official Browserbase/Browserless live-view docs, Selkies components/transports, Neko room control, Kasm isolation/persistence, Cloudflare remoting and BrowserBox's current repository description. [Research record](../research/cloud-tab-precedents.md) distinguishes documented features from our proposed adaptations.

Changed WP-07 to compare authenticated transports behind one tab-surface contract; added independent viewer grants/lifetime, per-tab selection acknowledgment and browser-owned UI coverage. Added comparison/recovery tests and kept all implementation statuses `not_started`. No external software/service was installed, purchased or exercised.
