# QA follow-ups after release v2026-12-09

Status: **recorded, not started.** Nothing here is implemented. Start only when the user says so, using the [workflow](workflow.md).

Source: the user's manual QA of the published macOS build (`v2026-12-09`, tag commit `71fb60d` on `origin/main`). Findings below were verified by reading the repository on 2026-12-10; nothing was launched on macOS. Treat each "Cause" as a diagnosis to re-check at implementation time, not proven fact.

## Working rules (set by the user, 2026-12-10)

- All work happens on `main`. No new branches, no new worktrees, no pull requests.
- The user starts the workflow explicitly; nothing runs before that.
- Open PRs were reviewed first. PR #1 ("Prepare workspace and Linux image for Chromium builds", stale since 2026-10-01, conflicting, partly superseded) was reviewed and closed on 2026-12-10. No PRs remain open.

## Prerequisite: reconcile local `main` with `origin/main` (needs a user decision)

"Work on main" is ambiguous today because the checkout at `/data/code/cloud-chromium` has a diverged `main`:

- 578 commits on `origin/main` are missing locally, and 107 local commits are not on `origin/main`.
- Commit `47cb349` (the branding patch) is one of those local-only commits; the published release (`v2026-12-09`, `71fb60d`) does not contain it.
- 232 files are modified or untracked in the working tree, and there is one stash.
- `origin/main` is also checked out as a separate branch in `/data/cc-cloudchromium-rename` at `a12ab6a`.

Do not start until the user says which `main` is authoritative and what happens to the local-only commits and uncommitted changes. Proposed: `origin/main` is authoritative; port the icon work from `47cb349` into `macos-source.patch` (QA-01) and leave the rest of the local state untouched until reviewed.

## Base
- CI builds macOS by applying only `scripts/chromium/macos-source.patch` (`.github/workflows/macos-fork-build.yml`). Native changes that live in any other patch file never ship.

## Items

| ID | Item | Kind | Depends on |
| --- | --- | --- | --- |
| [QA-01](items/QA-01-icon-not-shipped.md) | App icon still stock Chromium in the release | native patch | none |
| [QA-02](items/QA-02-product-name-strings.md) | Window titles and menus still say "Chromium" | native patch | QA-01 (same patch file) |
| [QA-03](items/QA-03-command-bar-inactive.md) | Cmd+T command bar does nothing with Cloud browsing on | native patch | QA-02 |
| [QA-04](items/QA-04-cloud-browsing-guide-and-status.md) | No guide and no way to tell whether Cloud browsing works | native + WebUI | QA-03 |
| [QA-05](items/QA-05-first-run-landing.md) | First launch should open `https://cloudchromium.w3dev.app/` | native patch | QA-06 for a live URL (not for code) |
| [QA-06](items/QA-06-marketing-site.md) | Build the Astro site and deploy it to Vercel | web, independent | none |

Native items QA-01 to QA-05 all edit `scripts/chromium/macos-source.patch`, so they run one after another. QA-06 touches only the new `apps/site` directory, so its edits can overlap with them, but because everything shares one checkout on `main`, commits and pushes are serialized (one at a time, `git pull --rebase` before each push).

## Cross-cutting rules for every item

- Follow `AGENTS.md`: update `status.md` only to match evidence; record date, revision, platform, commands, expected/actual, exit status under `evidence/`; do not describe mock tests as native acceptance.
- A change to the Chromium fork ships through `scripts/chromium/macos-source.patch` and must pass `git apply --check` against the pinned `deps/chromium` revision. Re-generate it with `scripts/chromium/macos-source-patch.sh`.
- macOS behaviour (icon, Cmd+T, window titles) is only verified by a macOS build. Linux evidence does not close those items.
- Do not advance the `deps/chromium` pin as a side effect.
- No secrets in files or prompts. Vercel credentials come from repository secrets.

## Decisions

Answered by the user on 2026-12-10:

1. **First-run URL scope (QA-05):** every first launch (first launch of each profile / user-data-dir), regardless of the Labs state. Opens as a normal tab.
2. **Command bar flag (QA-03):** the Labs toggle is the only user-facing switch. The feature flags stay only as developer overrides.
3. **Vercel target (QA-06):** team id `team_bhbVYR6BqVYMXKwAp7F1k5ib`, project id `prj_jyWnBtG7JLuC86Wjv0it8VyDBKJe`. The token is collected through the secure input and stored as the repository secret `VERCEL_TOKEN`; never put it in a file or prompt. The two ids are not secret and go in the workflow files.

Still open:

4. **Deploy action name (QA-06):** you wrote `W3Dev/deploy-vercel`; the repository that exists is `W3Dev/vercel-deploy`. Using `W3Dev/vercel-deploy` unless told otherwise.
5. **DNS (QA-06):** the `cloudchromium.w3dev.app` domain must be attached to the Vercel project and its DNS record created; who owns that step is not yet stated.
6. **Site content scope (QA-06):** which features the site may claim. Default: only what `status.md` records as verified, with experimental and unsigned caveats stated.
