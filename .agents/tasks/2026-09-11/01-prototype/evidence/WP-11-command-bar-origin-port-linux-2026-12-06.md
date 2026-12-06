# WP-11 command bar: decision changes and port onto origin/main, Linux, 2026-12-06

- Platform: Linux x86_64. **No macOS run. No Chromium build, `gn gen` or `gn check` on the `origin/main` base. No browser test was linked or run. The bar has never been shown in a browser.**
- Two bases are involved, and results are labelled by which one they were produced on.
  - **Stale dev base (S):** outer `main` `47cb34983a5153d1f8f599e94bccd24de5ccb3c8` plus a dirty tree; fork `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1` plus a dirty tree, build directory `deps/chromium/out/Default` (component debug). The earlier `WP-11-command-bar-*` evidence files were produced here.
  - **Ported base (P):** outer `origin/main` `ce7eb57cc27c39bcedde1a8adcc963f81055dc6c` on branch `wp11-command-bar`; fork `f1f1c8be96a1` (the same pin) as a sparse worktree with `scripts/chromium/macos-source.patch` applied. `macos-source.patch` sha256 prefix `c093c60615d1fc2c`.
- The earlier evidence files describe policy P1 with an expired lease allowed and cross-Space activation at sidebar parity. Both were superseded by the user's decisions of 2026-12-06 (below); this file is the evidence for the changed behavior.

## 1. Decision changes (base S)

Decisions are recorded in `implementation/command-bar.md`, "Decisions recorded 2026-12-06".

- **(a) P1.** The code did **not** do what the decision requires: `CommandBarLeasePolicy::Evaluate` allowed an expired lease on a paired Space (rule 3 of the earlier P1). It now returns `LEASE_EXPIRED` for an expired lease (`expires_at <= now`, any holder, any generation) on a paired Space, tested before the generation and holder checks like `SpaceInputGate`'s `kLeaseStale`. No lease and an unexpired unowned lease stay allowed. A last status row explains the state; the disabled Take over row says the lease expired.
- **(d) Cross-Space activation consults the target Space's lease.** New `CommandBarEnvironment::GetLeaseFactsForSpace(space_id)` (production: same binding and lease registries as the window's own facts; fake: `space_facts`, `SetSpaceLease`, `PairSpace`). `CommandBarAction::kSwitchOtherSpaceTab` now applies the P1 rules to the target's facts. `AllSpacesTabProvider` disables each other-Space tab row with `AGENT_OWNS_SPACE`, `LEASE_EXPIRED` or `RUNTIME_REPLACED` (rows stay listed). `ExecuteOtherSpaceTab` re-evaluates on fresh facts after the `TARGET_GONE` checks, refuses with `ROW_DISABLED` plus the reason, keeps the bar open and republishes the rows, and activates nothing. The bar's own window is checked with `kSwitchTab`; the current Space's lease plays no part. The name-only "Switch to Space" row (`ActivateSpace`) is unchanged.
- **(b), (c), (e) and the default-scope wording** are documentation only. (e) is recorded as WP-12 and nothing of it was built.
- File identities (sha256 prefixes, under `deps/chromium/chrome/browser/`): `cloud_chrome/command_bar/command_bar_lease_policy.cc` e16aa15e, `command_bar_lease_policy.h` 3ad5cc2e, `command_bar_lease_policy_unittest.cc` 88034eab, `all_spaces_tab_provider.cc` 417d5746, `all_spaces_tab_provider_unittest.cc` 74fa8544, `command_bar_all_spaces_unittest.cc` 74adc80c, `command_bar_service.cc` 42dd6931, `command_bar_service_unittest.cc` 79a3ece8, `command_bar_environment.h` 4eb64657, `fake_command_bar_environment.cc` 1036c141, `fake_command_bar_environment.h` 4a7ac8c5, `space_command_bar_environment.cc` 0f0e0673, `space_action_provider.cc` d8504a26, `cloud_chrome/spaces/command_bar_browsertest.cc` 91da5bdf.

### Commands and results (base S)

```sh
cd deps/chromium
third_party/siso/cipd/siso ninja -C out/Default -local_jobs 16 -remote_jobs 0 cloud_chrome_command_bar_unittests
out/Default/cloud_chrome_command_bar_unittests
third_party/siso/cipd/siso ninja -C out/Default -local_jobs 16 -remote_jobs 0 \
  obj/chrome/browser/cloud_chrome/command_bar_spaces/space_command_bar_environment.o \
  obj/chrome/browser/cloud_chrome/browser_tests/command_bar_browsertest.o
```

- Unit build: exit 0 (`Build Succeeded: 560 steps`, the first build after the edits).
- Unit run: exit 0, `[275/275]`, `SUCCESS: all tests passed.` Previous count 256; 19 net new. The changed or added tests: `CommandBarLeasePolicyTest` (expired blocks for every holder, at a mismatched generation and exactly at `expires_at`; unpaired space with an expired lease still allowed; five `OtherSpaceTab*` target-facts tests incl. unregistered target), `AllSpacesTabProviderTest.TargetSpaceLeaseDisablesOnlyThatSpacesRows` and `CurrentSpaceLeaseDoesNotDisableTargetRows`, `AllSpacesTest` (current Space's lease does not gate; agent-owned, stale and runtime-replaced targets disabled and refused at Enter; human and no-owner targets stay activatable; target flips to an agent or lapses between render and Enter; a gone target is `TARGET_GONE`; Switch to Space keeps parity), `CommandBarServiceTest.ExpiredLeaseShowsAnExplainedBlockedState` (replaces `ExpiredLeaseDoesNotBlockTheBar`) and `CommandBarSuggestionsServiceTest.ExpiredLeaseDisablesSuggestions` / `LeaseLapsingBetweenRenderAndEnterRejects`. The replaced tests were `ActivationFollowsSidebarParityInAnAgentLeasedSpace`, `PairedSpaceWithoutLiveOwnerIsAllowed`, `ExpiredLeaseAtMismatchedGenerationIsAllowed` and the old `LeaseExpiringExactlyNowIsExpired`.
- Mutation check (not part of the tree; one combined build, sources restored from backups and the suite re-run green, exit 0, `[275/275]`): the policy's expiry rule disabled, `kSwitchOtherSpaceTab` removed from the gated actions, and the service's execute-time target check disabled. 15 distinct tests failed (policy, provider, service and All Spaces suites), exit 1. A given test is not attributed to one mutation.
- Compile checks: exit 0 for the production `space_command_bar_environment.o` (new `GetLeaseFactsForSpace` and shared `FactsForSpace`) and for `command_bar_browsertest.o` including the new `AllSpacesRefusesAnAgentOwnedTargetSpace`. These are compile checks only.
- `AllSpacesRefusesAnAgentOwnedTargetSpace` (browser test) and the expired-lease browser case are **not run** (`browser_tests` was not linked); the expired and replaced target cases have unit tests only.

## 2. Port onto origin/main (base P)

- Method: `git worktree add -b wp11-command-bar /data/cc-wt/command-bar origin/main`; a sparse fork worktree (`git worktree add --no-checkout --detach /data/cc-wt/fork-base f1f1c8be96a1`, `git sparse-checkout set --no-cone`, 55 tracked files plus six product directories); `git apply` of `origin/main`'s patch (clean, 47 modified files, 84 new); then the bar's files copied in from the stale fork.
- **Equality check that replaces an API adaptation:** `cmp` of all 208 paths of the new patch between the stale fork (with the decision changes) and the patched sparse tree reports no difference, and `diff -rq` of `cloud_chrome/`, `resources/cloud_chrome_command_bar`, `resources/cloud_chrome_remote`, `ui/views/cloud_chrome`, `ui/webui/cloud_chrome_command_bar` and `ui/webui/cloud_chrome_remote` reports none. So `origin/main`'s versions of `SpaceBrowserService`, `SpaceRegistry`, `SpaceSidebarController`, the lease registry and the views were already identical to the ones the bar was written against, and no adaptation was needed. The stale fork differs from the ported tree only in `chrome/BUILD.gn`, `BRANDING`, `chrome_constants.cc`, `testfile`, `.cc-private-overlay-check` and `third_party/crossbench-web-tests`, none of which the bar uses.
- `macos-source-patch.sh`: now lists `chrome/browser/resources/cloud_chrome_command_bar`, `chrome/browser/ui/webui/cloud_chrome_command_bar`, `tools/metrics/histograms/metadata/page/histograms.xml` and `.../ui/histograms.xml` (the last two were not covered by `git add -u`, so the `TopChromeWebUIName` entries would otherwise have been missing from the patch), and honours an optional `CC_FORK_DIR` to point at a different fork checkout (used here for the sparse tree; the default is unchanged).
- Regenerated `macos-source.patch`: 208 file entries (was 131). Per-file comparison with the old patch: 121 of the old 131 entries are unchanged, 10 changed (`generated_resources.grd`, `chrome/browser/BUILD.gn`, `chrome/browser/cloud_chrome/BUILD.gn`, `chrome/browser/resources/BUILD.gn`, `chrome/browser/ui/BUILD.gn`, `views/cloud_chrome/BUILD.gn`, `ui/webui/BUILD.gn`, `chrome_web_ui_configs.cc`, `chrome_paks.gni`, `resource_ids.spec`), none dropped, 77 added (69 new bar files, 8 hunks in files the old patch did not touch). 69 entries are under a `command_bar` path.

### Commands and results (base P)

| Check | Result |
| --- | --- |
| `git apply --check` of the old patch on the sparse base, then `git apply` | exit 0, applied cleanly |
| `CC_FORK_DIR=<sparse base> scripts/chromium/macos-source-patch.sh` | exit 0, 208 entries, 0 deletions |
| `git apply --reverse --check` of the new patch on a pristine sparse base | exit 1 (not yet applied: expected) |
| `git apply --check` of the new patch on a pristine sparse base | exit 0 |
| `scripts/chromium/apply-source-patch.sh` run twice against a second pristine sparse worktree (submodule directory temporarily symlinked, restored afterwards) | first run exit 0 and the tree is identical to the patched base; second run exit 0 (the reverse check recognises it as already applied) |
| Regenerating from the patched sparse tree | `cmp` identical to the committed patch |
| `bun test chrome/browser/resources/cloud_chrome_command_bar/row_model.test.ts` in the sparse tree | 24 pass, 0 fail |
| `bun install` in the worktree | exit 0 |
| `bun test ./packages/contracts/test ./services/control-plane/test ./tests/integration` | exit 0; 195 pass, 24 skip, 0 fail; 219 tests across 63 files |
| `bun run typecheck` (`tsc -p tsconfig.json`) | exit 0 |

The two Bun commands do not exercise any file this package touches (the package changes no TypeScript outside the page under `chrome/browser/resources`); they confirm the outer baseline of `origin/main` plus these edits.

## Not verified

- No Chromium build of the ported tree: `gn gen`, `gn check` and compilation are impossible on a sparse tree, and a full build was not attempted. Equality with the stale fork, where the bar built and its unit target passed, is the only link between the two.
- `cloud_chrome_unit_tests` (holds `autocomplete_suggestion_mapping_unittest.cc`) and `browser_tests` were not linked or run on either base for this change. The bar has never been shown or driven in a browser.
- No macOS evidence of any kind (Cmd+T dispatch, key-window handoff, blur dismissal, `ActivateSpace` window activation).
- Windows and ChromeOS desktop builds are unsupported (open item 12 of the design document).
- The `chrome/browser/ui/BUILD.gn` change that moves the existing `views/cloud_chrome` dependency under `!is_android` (made in the review-fix slice) is a deviation from `origin/main`'s unconditional entry and is untested on Android.
- Cloud rows, Take over, Sign in and Move stay disabled placeholders; nothing about them works, and they are blocked by WP-12, which is not started.
