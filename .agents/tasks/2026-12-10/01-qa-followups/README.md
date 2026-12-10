# QA follow-ups after release v2026-12-09

Status: **implemented on Linux, macOS pending CI.** The user started the [workflow](workflow.md) on 2026-12-10. Each item was coded by an opencode `aistack/coding-go` run launched by a haiku agent, checked by the orchestrator's scripts (patch regenerated and applying at `f1f1c8b`, outer tests and typecheck, Linux build, the item's browser tests), then committed to `main` and pushed.

| ID | Commit | Evidence | Verified | Not verified |
| --- | --- | --- | --- | --- |
| QA-01 | `244ed58`, `43bc3a6` | [QA-01-icon.md](evidence/QA-01-icon.md) | patch carries `app.icns`, plist edits, bundle id; applies; Linux build | Dock/Finder icon and bundle plist on a macOS build |
| QA-02 | `26189d9` | [QA-02-product-name.md](evidence/QA-02-product-name.md) | product-name strings and tabbed window title (browser tests) | macOS menu bar, About dialog, helper names |
| QA-03 | `c65b83a` | [QA-03-command-bar.md](evidence/QA-03-command-bar.md) | Labs-only Cmd+T opens the bar; 19/19 `CommandBarBrowserTest` pass (was 17 broken) | Cmd+T on a Mac |
| QA-04 | `7da423a` | [QA-04-guide-status.md](evidence/QA-04-guide-status.md) | Labs guide, `chrome://cloud-chrome-status`, sidebar badge, first-time hint | self-test button (not built), macOS |
| QA-05 | `ea088f3` | [QA-05-first-run.md](evidence/QA-05-first-run.md) | first-run tab with override, not on second launch (browser tests) | macOS first launch |
| QA-06 | `f9f9051`, `f275265` | [QA-06-site.md](evidence/QA-06-site.md) | https://cloudchromium.w3dev.app/ serves all four pages over HTTPS (deployed by `site-deploy.yml`) | — |

Source: the user's manual QA of the published macOS build (`v2026-12-09`, tag commit `71fb60d` on `origin/main`). Findings below were verified by reading the repository on 2026-12-10; nothing was launched on macOS. Treat each "Cause" as a diagnosis to re-check at implementation time, not proven fact.

## Working rules (set by the user, 2026-12-10)

- All work happens on `main`. No new branches, no new worktrees, no pull requests.
- The user starts the workflow explicitly; nothing runs before that.
- Open PRs were reviewed first. PR #1 ("Prepare workspace and Linux image for Chromium builds", stale since 2026-10-01, conflicting, partly superseded) was reviewed and closed on 2026-12-10. No PRs remain open.

Combined Linux regression on the final tree (2026-12-10): 61 tests across SpaceLayout, CommandBar, CloudStatus, product name, SpaceProfile, SpaceInput, SpaceSidebar, DevToolsActionExecutor, NativePageRuntime and SnapshotRefs: 59 passed, 2 skipped (need the isolated-X11 XTest helper), 1 flaky (`CommandBarBrowserTest.EscapeClosesBarAndRestoresFocus`, about 2 runs in 5). The test was fixed (see the QA-03 evidence); after the fix it passed 10 of 10 alone, and `CommandBar*:SpaceLayout*:CloudStatus*:CloudChromiumProductName*` passed 45 of 45.

The macOS build of the final patch runs in CI (`macos-fork-build.yml` on push to `main`); macOS acceptance for QA-01 to QA-05 depends on it.

## Prerequisite: reconcile local `main` with `origin/main` (resolved 2026-12-10)

Resolved: local `main` was synced to `origin/main`; the old local-only work is kept in `refs/archive/stale-main-2026-12-06`, and QA-01 ported the branding from `47cb349`. The original note follows.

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

Resolved during the run:

4. **Deploy action name (QA-06):** `W3Dev/vercel-deploy`, pinned to a commit.
5. **DNS (QA-06):** attached by the user; the domain served the site on 2026-12-10. The Vercel project's Node.js setting is 26.x, which Vercel rejects; the site pins Node 24 in `engines`.
6. **Site content scope (QA-06):** which features the site may claim. Default: only what `status.md` records as verified, with experimental and unsigned caveats stated.
