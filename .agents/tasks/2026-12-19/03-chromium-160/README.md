# 03 Chromium 160 (phase 3 of the follow-up plan)

Status: the `chromium/` layout is ported to Chromium 160.0.8195.45, applies strictly to a clean
checkout of that commit, and gives a stable tree id. It **compiles and passes its tests on Linux**
(section "Linux build and tests", the build step) and is **not committed** (the repository owner commits). The `deps/chromium` gitlink is still
the old 155 pin on purpose: the fork does not contain the 160 commit yet. The build configuration
(GN arguments, see "Build configuration") is done too: release without DCHECKs, H.264/AAC on, one file per platform.

## Result

| | |
| --- | --- |
| New base commit | `c939902b6dafdbe4085a31c5703569f2efd56588` |
| Release / tag | `160.0.8195.45` (extended stable), lightweight tag `refs/tags/160.0.8195.45` at https://chromium.googlesource.com/chromium/src |
| Old base (155.0.8052.0) | `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`, still the `deps/chromium` gitlink |
| Git tree id of base + `chromium/` | `94463bc140ead6a54c3e60c5dcbfc8670843e02e` (`1d3682a6...` before the review fixes of the build step, `a422b1ed...` before the compile fixes) |
| `chromium/FINGERPRINT` | `1e4d8f26db086241b93f76eee2f97f1d4ba6a6188b32dc1d5bb6e52d8d6f099a` (`cef49c14...` before the review fixes, `0902bb7c...` before the compile fixes) |
| Old (155) tree id, for reference | `8188d33cdfebff3227ff262fc319d55b095bb35d` (equal to the old single patch, still provable, see Legacy) |

The tree id was produced three ways and is identical: by `export` from the developer working tree
(`/data/chromium-160/src`), by `apply` on a clean sparse checkout fetched from googlesource by tag
with `scripts/chromium/check-pinned-patch.sh` (apply twice: the second says "Already applied"), and
by `RealBaseTests` (apply to a shared sparse clone, then `write-tree` of the real index).

## What changed in this step

### Chromium side (the layout)

- Branding rules: three counts changed, all from upstream string additions and removals, nothing else
  matched differently. `chrome/app/chromium_strings.grd` 605 to 582,
  `chrome/app/settings_chromium_strings.grdp` 124 to 123, `components/components_chromium_strings.grd`
  19 to 22. All 19 rules match their exact count again.
- Patches: measured on this exact base (160.0.8195.45), 122 of the 359 edits of the old (155) patches (as
  counted by the strict apply of the split layout, not the 465 hunks of the old single patch) no longer
  applied (full context, no fuzz, no offset; 67 of 143 files, 8 of 10 patches; 175 more only applied at an
  offset). That count is not comparable with the "about 84 of
  360 edits" of the 18 December plan trial. That trial was run on 160.0.8195.78, and its counting method is
  not recorded; its figure sits near the one-line-context (`-C1`) column of
  `.agents/tasks/2026-12-18/01-build-fixes/B3.md` (98 failing), while the full-context column of the same
  table says 155 of 465 hunks. Different release, unit (edit or hunk), context width and patch revision, so the numbers differ.
  The old patches were ported by three-way merge
  (`scripts/chromium/port-layout.py`, below): 144 edited files = 15 unchanged upstream, 86 merged
  cleanly, 41 with conflicts resolved by hand, 2 moved. Overlay: 218 of the 220 files were copied
  unchanged; the other two are `chrome/browser/cloud_chrome/BUILD.gn` and
  `chrome/browser/ui/views/cloud_chrome/BUILD.gn`, whose `deps` changed (see "Build graph").
  Number of files per patch is unchanged except 0500 (31 to 35 files: added
  `mock_vertical_tab_strip_state_controller.h`, `vertical_tab_strip_state_controller_impl.{cc,h}`,
  `views/frame/BUILD.gn` and `pinned_tab_container_view_vertical_layout.cc`; dropped
  `vertical_tab_strip_state_controller.cc`; the controller is now an interface plus an Impl).
- Moved files: `settings_menu.html` and `settings_main.html` no longer exist; settings templates are
  Lit now (`settings_menu.html.ts`, `settings_main.html.ts`). Our anchors (`cloudAccount`, `labs`)
  and views (`<settings-cloud-account-page>`, `<settings-labs-page>`) were added there. Our overlay
  pages were already Lit. No change to `layout.json` was needed for them: the patch entries name the
  directories.
- `layout.json`: new `base` record (see tools); two path globs added to patch 0500
  (`vertical_tab_strip_state_controller_impl.*`, `mock_vertical_tab_strip_state_controller.h`); the other new
  files of 0500 are already covered by directory entries.

### Hand ports that are not mechanical (review these; the Linux build compiled them, the Mac code was not compiled)

| Area | What upstream did | What was done |
| --- | --- | --- |
| `chrome/BUILD.gn` | removed the aperitif helper block | took upstream; our edits there are only the executable/bundle names |
| Command ids | 40306/40307 and 54021-54023 are now upstream ids | `IDC_CLOUDCHROMIUM_UPDATE` is **40308**, `IDC_CREATE_LOCAL_SPACE` is **54024**. No overlay file uses the numbers; they are only used through the names |
| `browser_command_controller.cc` | command dispatch (`HandleCommandWithDisposition`) removed, commands run through actions | took upstream; only `UpdateCommandEnabled(IDC_CLOUDCHROMIUM_UPDATE, true)` remains. The new-tab and close-window behaviour moved into `browser_actions.cc`: NewTab calls `cloud_chrome::command_bar::MaybeShowCommandBar(bwi)` first, CloseWindow calls `chrome::MaybeRequestCloseSpaceWindow(bwi)` |
| `chrome/browser/ui/BUILD.gn` | `static_library("ui")` removed, split into many source sets | took upstream; see "Build graph" |
| Vertical tab strip state | class split into `VerticalTabStripStateController` (interface) and `...Impl` | interface gained `ForceVerticalTabsForSpaceLayout()` and `IsSpaceLayout()`; Impl (+ mock) gained the Space layout state, the width clamp 200-360, the early returns in `SetVerticalTabsEnabled`/`OnModeChanged`, no expand-on-hover in Space layout |
| `vertical_tab_strip_region_view.{h,cc}` | views are now children of `content_area_view_`; width constants moved to `tabs::` | product sidebar, cloud hint and badge are added to `content_area_view_`; `GetCollapsedWidth()` is 0 in Space layout; min/max/snap widths use `tabs::kSpaceSidebarMin/MaxWidth` in Space layout; the keyboard accessible resize area class kept |
| `browser_view_tabbed_layout_impl.cc` | glass-corner code moved to `DoPostLayoutVisualAdjustments` | our `space_content_card` rounding re-implemented there (member `space_content_card_applied_` is `mutable`) |
| `pinned_tab_container_view*` | vertical layout moved to `pinned_tab_container_view_vertical_layout.cc` | the four-column grid hunk is in that new file; `UsesFourColumnGrid()` stays in the main file |
| Settings `route.ts` | `createSection` takes a 4th icon argument; `getTopLevelRoute` checks `settingsRefresh2026` | CLOUD_ACCOUNT uses icon `settings:person`, LABS uses `settings20:stream-science` (icon choices are a guess, check them in the UI) |
| `sync_service_impl.cc` | `params.service_url` and `http_factory_getter` removed from `TryStartImpl`; `kSyncUnsubscribeFromTypesWithPermanentErrors` removed | `RefreshSyncServiceUrl(true)` is called before the engine components factory reads `sync_service_url_`; our `IsGoogleOnlyDataType` kept, the removed feature flag not re-added |
| `sync_auth_manager.cc` | `FetchAccessToken` / `RequestAccessTokenNow` | `DCHECK(!IsFetchingAccessToken()); RequestAccessTokenNow();` kept next to our custom account source |
| `account_consistency_mode_manager.cc` | new `kSigninAllowedOnNextStartupCache` pref | both prefs register `false` |
| Devtools (`page_handler.*`, `emulation_handler.cc`, test) | `StartScreenRecording` is asynchronous with a callback; `ResetWebContentsEmulation()` split from `Disable()`; the view may be gone after a capture | `frame_rate` kept on `StartScreencast`; `++device_metrics_revision_` is the first line of `Disable()`; `ScreenshotCaptured` checks our revision and the 160 null-view guard |
| `settings_localized_strings_provider.cc` | `generalPageTitle` replaced by `performanceGeneralPageTitle` | upstream line plus all our cloud/labs strings |

### Build graph (the part that gn can check without compiling)

`gn gen` and `gn check` run on the 160 tree (Linux x64, release, no compile). Findings, all fixed in
the exported layout except the last item:

- Our `cloud_chrome` test targets depended on `//chrome/browser/ui`, which no longer exists. The two
  dependencies were removed (`//chrome/browser` already provides what they need).
- 26 missing dependencies that the old single `ui` target used to provide were added: `cloud_browsing`,
  `spaces`, `tab_sync`, `account`, `views/cloud_chrome`, `webui/cloud_chrome_status` and
  `cloud_chrome_command_bar` (+ mojo bindings) to `browser_commands_impl`,
  `browser_live_tab_context_impl`, `browser_view`, `vertical_tab_strip_region_view`, `prefs:impl`,
  `webui/settings:settings`, `webui/signin:profile`, `chrome/browser:core`,
  `chrome_browser_interface_binders_webui_parts_desktop`, `profiles:profile_util` for the two
  cloud_chrome libraries, and the browser test source set. `gn gen` succeeds and 51 `gn check`
  errors went down to 10.
- **Not fixed (owner/next step):** the 10 remaining errors are all `#include "chrome/browser/ui/browser.h"`
  in the `cloud_chrome` browser tests. Chromium 160 hides `Browser`: `//chrome/browser/ui:browser_header`
  is visible only to `ui:core` and `browser_window/internal`, and no upstream browser test includes
  `browser.h` any more. Product code in the overlay already uses `BrowserWindowInterface`; the tests
  must be ported to it (browser test step).

Ordering inside the `deps` lists was not normalised (`gn format` was not run on files that upstream
formats); the dependency additions are inserted at the top of the list.

### Tools, tests and pin handling

The commit pin and the layout are now tied together, and the old pin lives in history only.

- `chromium/layout.json` has a `base` record: `commit`, `version`, `tag`, `upstream`. This is the single
  place where the layout says which Chromium it is made for. `format` stays 1; `base` is optional for
  loading so that layouts from history (which have none) can still be read.
- `scripts/chromium/source-layout.py`:
  - `--base` defaults to the layout's base and may only restate it. Any other commit is refused with a
    message unless `--allow-other-base` is given (that is the upgrade trial mode).
  - New `--layout-rev REV` reads `chromium/` as committed at REV (via `git archive`, a temporary
    folder) and, for a layout without a base record, takes the base from the `deps/chromium` gitlink at
    that revision. `check`, `tree`, `fingerprint`, `apply` and `equal` accept it; `export` refuses it.
  - New `base [--field commit|version|tag|upstream]` prints the record (the shell scripts use it).
  - New `check --pin` fails while the `deps/chromium` gitlink at `HEAD` is not the layout's base.
  - `equal` has a default reference only for the legacy base; `equal --legacy` does the 155 comparison
    (see Legacy). The 155 constants sit in one marked section at the top of the file.
- New `scripts/chromium/port-layout.py`: the three-way merge used here (how to repeat, below).
- `check-pinned-patch.sh` takes the base from the layout, fetches it from the fork and, while the fork
  lacks it, from upstream by tag, runs the strict apply twice, and finishes with `check --pin`
  (`CC_SKIP_PIN=1` skips only that last comparison, for use before the gitlink moves; CI never sets it).
  `trial-newer-chromium.sh` uses the layout base (fork, else upstream tag) as its control.
- `prove-source-equality.sh` without arguments now proves the legacy 155 equality; with arguments it
  passes them to `equal`.
- `run-macos-cache-warmer.py` keeps `EXPECTED_FORK` at the 155 commit and says so (the shard lists
  `infra/ci/macos-cache-warm-shard-*.tsv` belong to that commit; regenerating them is a later step).
- Tests: `test-source-layout.py` has `BaseRecordTests` (record, defaults, refusal, `--allow-other-base`,
  `check --pin`, old layout read from history, export refusal), `PortTests` (the merge on a fixture),
  `RealBaseTests` now follows the layout's base (needs a checkout holding it: `CC_FORK_DIR` or
  `deps/chromium`; skipped otherwise), and `LegacyLayoutTests` (the 155 layout from history equals the
  old single patch; needs a checkout holding the 155 base). The existing tests use a fixture layout with
  a base record and pass `--allow-other-base` where they simulate a newer upstream.
- Consumers that read the gitlink (`build-linux-fork.sh`, `macos-fork-build.yml`,
  `macos-cache-warmer.yml`, `verify-build-inputs.sh`, `mac-linux-acceptance.yml`) are unchanged. They
  pass `--base "$(git rev-parse HEAD:deps/chromium)"`, so with the 160 layout and the 155 gitlink they
  fail with the message "made for Chromium 160.0.8195.45 ... but --base is f1f1c8be..." until the
  gitlink moves. That is intended: nothing can build a mismatched pair. The patch-check workflow fails
  on the same condition (`check --pin`) until the gitlink is moved.
- `infra/ci/chromium-build-checkpoint.py` is a consumer too (`patch_delta`, used by the checkpoint source
  transition and by the timestamp retime). It used to pass `--base HEAD`, which the new base check read
  as another commit and refused ("made for Chromium 160.0.8195.45 ... but --base is HEAD"), so every
  same-pin checkpoint resume would have failed. Fixed twice: `patch_delta` resolves `HEAD^{commit}` in the
  source checkout and passes the commit; and `source-layout.py` itself now resolves any symbolic `--base`
  (HEAD, tag, branch) with `git rev-parse` in the fork before comparing, and fails with "does not name a
  commit" for an unknown name. The checkpoint test fixture layouts now carry a base record (they had none,
  which is why the test did not catch it; with the fix reverted the test fails), and
  `BaseRecordTests.test_a_symbolic_base_means_the_commit_it_names` covers the tool side.
- `verify-build-inputs.sh` requires `source-layout.py` to be identical between a producing run and the
  checkout, so packages made before this change are never accepted for the new layout (they are 155
  packages anyway).

### Legacy (155) knowledge

Only in git history and in one marked section each in `source-layout.py` (`LEGACY_BASE`,
`LEGACY_LAYOUT_REV`, `LEGACY_REFERENCE`), `test-source-layout.py` (`LEGACY_LAYOUT_REV`) and
`run-macos-cache-warmer.py` (`EXPECTED_FORK`). The 155 layout is the `chromium/` folder at commit
`a92b45a15b74fce990ca08fc6ad3c60c099f2e85`. To check it, from git history and not from the working tree:

```sh
python3 scripts/chromium/source-layout.py --layout-rev a92b45a check
bash scripts/chromium/prove-source-equality.sh     # 155 layout (history) == old single patch (21bc619)
```

The second one needs a checkout that holds the 155 base commit (read only; `deps/chromium` works while
it has the old objects, else `CC_FORK_DIR=...`). Verified here: EQUAL, tree
`8188d33cdfebff3227ff262fc319d55b095bb35d`.

## Build configuration (GN arguments, DCHECKs, H.264/AAC)

Done in this step; nothing was built (only `gn gen` dry runs on the 160 tree).

| Argument | Before | Now | Why |
| --- | --- | --- | --- |
| `dcheck_always_on` | not set: Chromium defaults it to **true** for every non-official build (`build_with_chromium && !is_official_build`), so the shipped release had DCHECKs (the `thread_restrictions.cc` DCHECK abort in `.qa-tmp/qa05-firstrun.log` was one) | `false` | release builds carry no DCHECKs |
| `proprietary_codecs` | default false (only Chrome branding turns it on) | `true` | H.264, AAC (and MP3-in-MP4 etc.) |
| `ffmpeg_branding` | default `"Chromium"` | `"Chrome"` | the Chrome build of FFmpeg holds the H.264/AAC decoders |

Verified with `gn gen` on 160 (Linux x64): `gn args --list` reports `dcheck_always_on = false`,
`proprietary_codecs = true`, `ffmpeg_branding = "Chrome"`; with the old argument string it reported
`true`, `false`, `"Chromium"`. Side effects that follow from `proprietary_codecs=true` and are expected:
`enable_platform_hevc = true`, `enable_hls_demuxer`, `enable_mse_mpeg2ts_stream_parser` on (all default on
with proprietary codecs; not separately reviewed). `enable_expensive_dchecks` follows `dcheck_always_on` and is
false. 38187 targets generated (old string: 38159).

**One file per platform:** `infra/ci/gn-args/linux.gn` and `infra/ci/gn-args/macos.gn` (`name=value` lines,
comments allowed; today the two are identical). `infra/ci/gn-args.py PLATFORM [--lines | --write OUTDIR | --path] [--omit NAME]`
reads them. The readers:

| Reader | How |
| --- | --- |
| `infra/ci/build-linux-fork.sh`, `infra/ci/build-macos-fork.sh` | `gn_args="$(python3 "$repo/infra/ci/gn-args.py" PLATFORM)"` for the checkpoint and `gn gen --args` (Linux); macOS writes `out/CloudChrome/args.gn` with `--write` |
| `macos-fork-build.yml`, `mac-linux-acceptance.yml` (checkpoint save) | `--gn-args "$(python3 infra/ci/gn-args.py PLATFORM)"` |
| `macos-cache-warmer.yml` and `scripts/chromium/run-macos-cache-warmer.py` | the workflow writes `args.gn` with `--write`; the script's `EXPECTED_GN_ARGS` is `gn-args.py`'s `lines("macos")` |
| `Makefile` (`make gen`, local Linux build) | writes `$CHROMIUM_OUT/args.gn` from the file (without `cc_wrapper` when `sccache` is not on PATH); refuses to replace any existing `args.gn` whose arguments differ from the file unless `FORCE=1`. A file with only the gn comment (Chromium defaults: debug, component build, DCHECKs on) and an empty file count as different, so the existing local `out/Default` is not turned into a release build by accident. `make args` still edits by hand |

No script spells out an argument any more (`infra/ci/test-gn-args.py` fails if one does).

**Recipe hashes** (`infra/ci/chromium-build-checkpoint.py`): new function `recipe_files(platform)` (the list that used to be
inline in `identity`) now also holds `infra/ci/gn-args.py` and `infra/ci/gn-args/<platform>.gn`. So (a) a changed argument changes the recipe
and `compatible_transition_identity` refuses the checkpoint ("changed incompatibly"), (b) every checkpoint made before this
change has another recipe file set ("checkpoint build recipe file set changed") and is refused. Old Mac checkpoints are unusable, as accepted.
`infra/ci/verify-build-inputs.sh` also compares the two new files (so Mac and Linux packages built with DCHECKs on are never
reused), and `macos-fork-build.yml` starts on a push to `main` that changes them. `build-macos-fork.sh` changed, which is allowed.
Tests: `infra/ci/test-gn-args.py` (new, wired into `ci.yml`: files, required values, reader outputs, malformed input refused,
no script repeats an argument, every consumer reads the file, warmer equals the macOS file); `infra/ci/test-chromium-build-checkpoint.py`
(+2 tests: recipe lists, a changed argument and a pre-file checkpoint are refused; the real-Siso miniature uses the real recipe list).

Run here (all pass): `python3 infra/ci/test-gn-args.py` (14), `python3 infra/ci/test-chromium-build-checkpoint.py` (10, and 10 with
`CLOUD_CHROME_TEST_CHROMIUM_SOURCE=/data/chromium-160/src`, which also runs the real Siso restore miniature), `test-patch-check.py` (20),
`CC_FORK_DIR=/data/chromium-160/src python3 scripts/chromium/test-source-layout.py` (79), `test-find-main-macos-package.sh`,
`test-macos-build-resume.sh`, `bash -n infra/ci/*.sh`, all workflows parse as YAML. The `make gen` recipe was run against
`/data/chromium-160/src/out/GnArgsCheck` (new args, rerun, refusal of other args, `FORCE=1`); this out directory is left in place
(Linux args without `cc_wrapper`).

How to repeat the dry run:

```sh
export PATH=/data/tools/depot_tools:$PATH DEPOT_TOOLS_UPDATE=0 PYTHONDONTWRITEBYTECODE=1
cd /data/chromium-160/src
gn gen out/GnArgsCI --args="$(python3 /data/code/cloud-chromium/infra/ci/gn-args.py linux)"
gn args out/GnArgsCI --list=dcheck_always_on --short; gn args out/GnArgsCI --list=proprietary_codecs --short; gn args out/GnArgsCI --list=ffmpeg_branding --short
```

Not testable here (Mac only): `gn gen` with `target_os="mac"` stops in `mac_sdk.gni` (needs Xcode and the Apple SDK, with or without
`use_system_xcode=false`), so these are unchecked on the Mac: that `proprietary_codecs=true` + `ffmpeg_branding="Chrome"` generate and compile
(FFmpeg mac-arm64 Chrome config files, the Mac AAC/H.264 paths in `media/`), that `dcheck_always_on=false` does not break an `IS_MAC` code path that
only compiles with DCHECKs (unused-variable warnings are errors in Chromium builds), and the whole `build-macos-fork.sh` flow with `--write`.
The H.264/AAC playback check on Linux passed (see "Linux build and tests"); the Mac one is untested.

Owner notes for this part:

- The next Mac build is a full rebuild and compiles FFmpeg with Chrome branding: expect a long cold run. sccache entries for the 155 tree are useless
  anyway (new base). The cache-warm shard lists and `EXPECTED_FORK` in `run-macos-cache-warmer.py` stay 155 specific (the warmer already accepted only one
  fork commit); after the gitlink moves, regenerate the shards before using it. The GN arguments check in the warmer is current.
- HEVC platform decoding is on as a consequence of `proprietary_codecs`; decide separately if a patent-encumbered codec set is acceptable for distribution
  (H.264/AAC were explicitly approved; HEVC and AC-3/E-AC-3 are not on that list). If not, add `enable_platform_hevc=false` and the related flags to both
  files; it is a one-line change per platform and the recipe hash follows by itself.
- `make gen` now replaces the arguments of an out directory only with `FORCE=1`; an existing `args.gn` with other content, with only the default comment or empty makes it stop with a message (review finding: the comment-only file used to normalise to empty and was overwritten silently). Checked with a stub `gn` and a scratch out directory: comment-only, empty and hand-edited files are refused and left unchanged, `FORCE=1` replaces them, the same arguments (reordered, other whitespace or comments) and a missing file pass.
- GitHub Actions workflows and `infra/ci/gn-args.py` read relative paths; the files must be committed together (nothing is committed by this step).

## Linux build and tests (the build step)

Done in `/data/chromium-160/src` (outside the repository; `out/Release`, not the 155 `out/Default` of `deps/chromium`).

How to repeat (about 45 minutes cold on 48 cores; incremental rebuilds take seconds to minutes):

```sh
export PATH=/data/tools/depot_tools:$PATH PYTHONDONTWRITEBYTECODE=1
cd /data/chromium-160/src
# the same arguments the CI uses (infra/ci/gn-args/linux.gn); sccache is not installed here, so cc_wrapper is left out
python3 /data/code/cloud-chromium/infra/ci/gn-args.py linux --write out/Release --omit cc_wrapper
gn gen out/Release            # args.gn: is_debug=false, dcheck_always_on=false, proprietary_codecs=true, ffmpeg_branding="Chrome", no symbols
autoninja -C out/Release chrome cloud_chrome_unit_tests cloud_chrome_status_unittests cloud_chrome_command_bar_unittests \
  cloud_chrome_tab_sync_unittests cloud_chrome_update_unittests browser_tests
```

The product binary is `out/Release/CloudChromium` (it reports `CloudChromium 160.0.8195.45`; chrome://version and
`navigator.userAgent` still say `Chrome/160.0.8195.45`).

Results on the final tree (layout fingerprint `1e4d8f26...`, binaries built 19 December 16:05, every check below was run on exactly these binaries; the logs are in `/data/chromium-160/logs/bt/final_set1.log`, `final_set2.log`, `sync-e2e-160.log`):

| Check | Result |
| --- | --- |
| `chrome` and all test targets | build succeeds (`out/Release/CloudChromium` 564 MB, no DCHECKs) |
| `cloud_chrome_unit_tests` | 363 of 363 pass (`--test-launcher-jobs=4`) |
| `cloud_chrome_status_unittests` / `command_bar` / `tab_sync` / `update` | 22 / 290 / 18 / 9, all pass |
| Browser tests, the filter of the 205/206 result, plain `xvfb-run` (no window manager, like the CI) | 235 of 236 executed tests pass; the only failure is `AppMenuModelTest.ModelHasIcons` (known, the "Create local Space" item has no icon; it failed the same way on 155). The filter lists 241 tests: 5 are `DISABLED_` (4 `SpaceSidebarBrowserTest.DISABLED_*` and one `DISABLED_PRE_`, not run on 155 either) and 6 of the 236 are `PRE_` halves of restart tests. Without the `PRE_` halves: 229 of 230 pass. No timeout, no crash. The earlier claim "231 of 232" was wrong: it was never reached on the final binary (the AppMenu sign-in tests crashed and two restore tests timed out, both fixed below) |
| Browser tests, second set (account, tab sync, devtools executor, snapshot refs, native page runtime, input events, vertical tab strip) | 87 of 87 pass |
| H.264/AAC (`check-media-codecs.mjs`) | pass: canPlayType avc1+mp4a "probably", MSE true, MediaCapabilities true; a 2 s 320x240 H.264+AAC mp4 plays to the end, 50 frames decoded, 0 dropped, audio and video bytes decoded (VP9 and Opus as controls) |
| Existing profile (`check-existing-profile.mjs`, five profiles written by 155.0.8052.0: `/tmp/cloud-chrome-sync-e2e-{rTYfN4,7sTlJ4,wYl1wO}/alice-b` which hold history that came from another device by sync, and `...-{7sTlJ4,rTYfN4}/alice-a`) | pass on all five when started with the flags the profile was made with (see below): opens, `Last Version` 155.0.8052.0 to 160.0.8195.45, history rows kept 7 of 7, 7 of 7, 6 of 6, 6 of 6, 5 of 5 and visits that came from the other device by sync kept 4 of 4 on the three `alice-b` profiles, account still linked, encrypted session and install token blobs, install id, profile name and profile sync ids unchanged, clean exit 0, no crash report. The checker copies the profile first; the original was not opened |
| Sync end to end (`tests/integration/sync-e2e.ts`: launcher on loopback, throwaway Postgres in Docker, three scenarios with two installs each, all driven in the 160 `CloudChromium`) | pass, 28 checks, exit 0 (bookmarks, reading list, history incl. clearing and client redirects, autofill, open tabs, preferences, passwords, second account isolation, custom passphrase). The Postgres container was started for the run and stopped after it |

The browser-test filter (the one behind "205 of 206" on 155; `--test-launcher-jobs=1 --test-launcher-retry-limit=0`, under `xvfb-run -a -s '-screen 0 1400x900x24'`, with `--no-sandbox`):

```
CloudLauncher*:CloudStatus*:CloudUpdate*:CloudChromeSettingsToggles*:CommandBar*:SpaceLayout*:SpaceSidebar*:SpaceRestore*:SpaceProfileManager*:ProductName*:CloudChromiumProductName*:AppMenuModel*:BrowserCommandController*:BrowserActions*:TabMenuModel*
```

The count is 236 executed of 241 listed now (206 on 155) because upstream added tests in the `AppMenu*`, `BrowserActions`, `BrowserCommandController*` and `TabMenuModel*` suites (our own suites have the same counts). Second set:
`CloudAccount*:CloudTabSync*:DevToolsActionExecutor*:SnapshotRefs*:NativePageRuntime*:SpaceInputEventHandler*:VerticalTabStripRegionView*`.
The tests run without a window manager (plain `xvfb-run`, like the CI). Under `openbox` the Spaces set (`SpaceRestore*:SpaceLayout*:SpaceSidebar*:SpaceProfileManager*`, 62 executed) passes except `SpaceRestoreBrowserTest.WidthAndCollapsedStateSurviveRestart`, see the leftovers.

The two new checkers (both need `node` 22+, `xvfb-run` for the second; the first needs `ffmpeg` only to make a test file):

```sh
ffmpeg -f lavfi -i testsrc=duration=2:size=320x240:rate=25 -f lavfi -i sine=frequency=440:duration=2 \
  -c:v libx264 -pix_fmt yuv420p -c:a aac -shortest /tmp/h264_aac.mp4
node scripts/chromium/check-media-codecs.mjs out/Release/CloudChromium --video /tmp/h264_aac.mp4   # --expect-absent for a build that must not play them
xvfb-run -a node scripts/chromium/check-existing-profile.mjs out/Release/CloudChromium --source OLD_USER_DATA_DIR
# a profile that the sync end-to-end test made (signed in against its loopback launcher), for example 7sTlJ4/alice-b:
xvfb-run -a node scripts/chromium/check-existing-profile.mjs out/Release/CloudChromium \
  --source /tmp/cloud-chrome-sync-e2e-7sTlJ4/alice-b --chrome-flag=--enable-cloud-browsing \
  --chrome-flag=--cloudchromium-launcher-origin-for-testing=http://127.0.0.1:36577 \
  --chrome-flag=--password-store=basic --chrome-flag=--use-mock-keychain
```

**Why the flags (the "synced history is lost" finding of the review).** The first runs of `check-existing-profile.mjs` on the `alice-b` profiles went
from 7 to 3 history rows (6 to 2 on `wYl1wO`): every row that came from the other device by sync was deleted. It is not a 160 regression and not a
product bug of the old-profile upgrade. These profiles were signed in against a test launcher on `http://127.0.0.1:PORT`; `CloudAccountService`
keeps a session of another product origin but does not use it, so a browser started without `--cloudchromium-launcher-origin-for-testing=http://127.0.0.1:PORT`
has no account, `chrome://sync-internals` says `Disable Reasons: Not signed in`, and Chromium then clears the history of other devices
(`HistorySyncBridge::ApplyDisableSyncChanges` calls `DeleteAllForeignVisitsAndResetIsKnownToSync`; with sync off nothing can be kept in sync).
The same happens on 155: the control with the 155 e2e binary `deps/chromium/out/WP07-R1-Coherent/CloudChromium` (read only, run on copies)
gives 7 to 3 rows without the flags and 7 to 7 with them, exactly like 160 (the earlier 155 control used `out/Default/chrome`, a September
build without the account sync code, which is why it was no control). With the flags 160 keeps all rows
(sync is then enabled and waits for the launcher, which is gone; `Disable Reasons: None`). The checker now takes `--chrome-flag`, counts the
visits that came from other devices (`visit_source.source = 0`) and fails with a hint when they drop. The origin port is in the profile: the
`.../auth/authorize` row of its history, or `grep -ao '127.0.0.1:[0-9]*' Default/Preferences` (46495 for `wYl1wO`, whose history has no authorize row).
A profile of a real person (production origin) needs no flags. The full sync run against the real launcher (the row above) is the check that
history arrives and survives with a reachable server.

Notes on the checkers: there is no usable negative control build here (the 155 `deps/chromium/out/Default/chrome` is a DCHECK build that
crashes at startup on a fresh profile, and the Playwright Chromium here also plays H.264). The failure path was proved instead with
`--expect-absent` against the codec build (6 checks fail as they should) and with a truncated mp4 (decoded frames and bytes fail). The profile
checker removes the stale `DevToolsActivePort` of the copy and leaves the `Singleton*` links alone on purpose (a profile from a crashed or
running browser is refused by Chromium, which is the real behaviour). An old variations seed makes V8 print
`unrecognized flag --scavenger_direct_old_allocation`; it is harmless noise.

### Compile fixes (what upstream changed, what was done)

All edits are in `chromium/` (the patch named is the one that holds the file). Nothing was done to the Mac files.

| Area | Fix |
| --- | --- |
| Profile picker (0300) | the port merge left two `profilesListLoaded_` accessors; one removed, the remaining one is `private` (lint) |
| `profile_picker_main_view.html.ts`, `cloud_account_page.html.ts` (0300, 0400) | WebUI lint: loop variable of a plain template loop must be named `item` |
| `sync_service_impl.cc` (0200) | `AUTOFILL_WALLET_OFFER` no longer exists; the case is gone (also in `cloud_account_sync_browsertest.cc`) |
| Command bar (0600) | `AutocompleteProvider::Type` is an enum class (`Type::kHistoryQuick | ...`, cast to `int` for the mask); `AutocompleteMatchType` lives in `omnibox::` with `k` names; test updated |
| `tab_menu_model.cc`, `tab_strip_model.cc` (0500, 0800) | `IsContextMenuCommandEnabled` takes a `TabHandle` (an `index` variable resolved to libc `index`); Move-to-Cloud-Space checks the context tab's URL; the command was missing from the `-Wswitch` list of `ShouldActivateWindowForContextMenuCommand` |
| `browser_view.cc` (0500) | `contents_web_view()` is gone; focus goes to `GetContentsView()` when the widget is active |
| `tab_strip_view.cc`, `tab_view.cc` (0500) | `raw_ref` is not testable as a bool; missing include for the vertical region view |
| `vertical_tab_strip_state_controller_impl.{h,cc}` (0500) | `IsSpaceLayout()` moved out of line (chromium-style forbids inline virtual bodies) |
| Dispositions | `WindowOpenDisposition::NEW_FOREGROUND_TAB` is `kNewForegroundTab` in six overlay files |
| Devtools (0100, overlay test) | `DevToolsAgentHost` got a pure virtual `GetStoragePartition`; the fake in `devtools_client_adapter_unittest.cc` implements it |
| Space layout and sidebar tests | `TabSlotView` is gone (`::views::View*`); the pinned container is a `TabCollectionAnimatingLayoutManager` |

### Product fixes found by the tests (real behaviour, not only test edits)

1. **Spaces restore (`space_window_switcher.{h,cc}`, overlay).** After a restart both Space windows are shown by session restore, and
   without a window manager the switcher adopted them back and forth for ever: each `Adopt()` hid the other window, and that window then
   reported a (stale) activation, which adopted it again. The main thread never became idle, so the test's first `RunUntilIdle()` timed out
   (`SpaceRestoreBrowserTest.WidthAndCollapsedStateSurviveRestart` and `PinnedTabsPerSpaceSurviveRestart` on the reviewer's run; the earlier
   attempt only narrowed the race). Found with `eu-stack` on the spinning process and a log of every activation and `Adopt()`. Now:
   - `Adopt()` marks the windows it hides (`hidden_by_adopt`); an activation reported for such a window that is not on screen is always
     stale and ignored (a hidden window is only brought back by `SwitchTo()`, `CreateSpace()` or by being shown);
   - while `SessionRestore::IsRestoring(profile)` the switcher does not hide anything. It only remembers the most recently activated Space,
     because session restore activates the session's last active window at the very end, and on X11 `Activate()` on a window that was
     already hidden does nothing, so hiding early lost that activation;
   - when the restore has finished (`SessionRestore::RegisterOnSessionRestoredCallback`, which runs in the task that finished it) the
     switcher settles at once on that Space and hides the others, before later focus events for the restored windows arrive and find
     them hidden (they are then ignored as stale); the 300 ms follow-up `EnforceSingleVisibleSpace()` stays as a second pass;
   - minimized windows count as shown and are hidden too.
   Result without a window manager: all 7 `SpaceRestoreBrowserTest` tests pass (5 runs of the suite in a row on the final binary, plus the full filter run).
2. **Sync settings were cleared (`sync_service_impl.cc`, 0200).** 160 clears the per-account sync prefs of accounts that are not in the
   cookie jar whenever the cookie jar is fresh. The CloudChromium account is never in a cookie jar, so every choice (bookmarks, history) was
   undone and sync never turned those types on. `MaybeClearAccountKeyedPreferences` now does nothing when a custom account source is in
   use. All seven `CloudAccountSyncBrowserTest` failures came from this.

### Test edits (the test was wrong for this product or racy, the product is right)

| Test | Reason |
| --- | --- |
| `AppMenuModelTest` and its subclasses, in particular `ProfileSyncOnTest`, `AppMenuModelSigninPromoTest.WebSignedIn`, `AppMenuModelPasskeysLockedTest.ProfileSyncPasskeysLockedErrorShownAndOpensUnlockTab`, `SignedOut` (0800) | Google sign-in is off by default here (`kSigninAllowedOnNextStartup` registers `false`), which removes the sign-in and sync entries from the profile menu. The first version of the edit turned `kSigninAllowed` on inside each test. That crashed `WebSignedIn` and the passkeys test every time: `AccountConsistencyModeManager` computes the method once when the profile's services are created and `GetAccountConsistencyMethod()` CHECKs it against `kSigninAllowed` (`CHECK_EQ(..., account_consistency_)` at `account_consistency_mode_manager.cc:315`, 2 against 0) on the first sign-in navigation. The fixture now sets `kSigninAllowedOnNextStartup` to `true` in `SetUpBrowserContextKeyedServices`, before the services exist, so the method really is Dice for these tests; the four per-test edits are gone |
| `BrowserCommandControllerBrowserTestRefreshOnly.ExecuteShowSyncSettings`, `...CustomizeChromeBrowserTest.ExecuteProfileMenuCustomizeChrome/SettingsPage` (0800) | the product hides the Google people section, so the 160 settings router has no `/syncSetup` or `/manageProfile` and opens `chrome://settings/`; the expectation says so |
| `SpaceRestoreBrowserTest` `PRE_` tests | wait for every tab's first navigation and write the session (`SaveNow`) before the process exits; without it the second window was sometimes missing from the saved session (a test race, the product writes the session on a normal quit) |
| `SpaceLayoutBrowserTest.PinnedTabsUseFourColumnGrid` | asks the layout manager's target manager for the layout at the scroll viewport's width |
| `SpaceInputEventHandlerBrowserTest.SidebarSnapshot...` | the product sidebar and the tab strip are children of the region's content area, so the index check uses that parent |
| `CommandBarBrowserTest.AgentOwnedSpace...` | waits for the new tab page to commit before reading its URL |

`chrome/browser/ui/browser_command_controller_browsertest.cc` was added to the paths of patch 0800 in `chromium/layout.json`.

### Known leftovers of this step

- `AppMenuModelTest.ModelHasIcons` fails (same as on 155, expected).
- `gn check //chrome/browser/cloud_chrome/*` still lists the 10 browser tests that include `chrome/browser/ui/browser.h`
  ("not visible", `//chrome/browser/ui:browser_header`). The build links and runs; it is the same warning as before the compile step.
- `browser_tests` prints `libc++ Hardening assertion !empty() failed: front() called on an empty vector` once at the very end of a test
  launcher run after "PASSED" (exit of the launcher process, after all results). Not looked into.
- **Restore with a window manager (Linux).** Under `openbox` (`xvfb-run bash -c 'openbox & sleep 1; ./browser_tests ...'`)
  `SpaceRestoreBrowserTest.WidthAndCollapsedStateSurviveRestart` still fails (the other 61 Spaces tests pass; `LastActiveSpaceRestoresVisible`
  too): after a restart the Space that was restored last is the visible one instead of the one that was last active. With a window manager
  the final `Activate()` of session restore is a round trip through the window manager, so its activation arrives after the restore has
  finished and after the switcher has settled on the most recently activated Space; the switcher only sees activation notifications and cannot
  tell that one from the stray ones (without a window manager there is a stray activation of the first window right after the restore, which is
  why the settle must not wait). A real fix needs session restore to tell the switcher which window it activated last (a small hook in
  `session_restore.cc`, which already carries a Space hunk in 0500; it adds a dependency from `//chrome/browser/sessions` on the Space code
  or an observer interface). Not done: the CI has no window manager, and the Linux build is not a shipping target. I did not run 155 under a window manager.
- Everything in the Mac-only list below, and a 160 `deps/chromium` fork checkout, still need the owner.

## How to repeat the port (next Chromium upgrade)

```sh
export PATH=/data/tools/depot_tools:$PATH DEPOT_TOOLS_UPDATE=0 PYTHONDONTWRITEBYTECODE=1
# 1. new checkout (shallow is enough; hooks are needed for gn)
mkdir /data/chromium-NEW && cd /data/chromium-NEW
git init -q src && git -C src fetch --depth 1 https://chromium.googlesource.com/chromium/src refs/tags/NEW.TAG
git -C src checkout -q --detach FETCH_HEAD
gclient config --spec 'solutions = [{"name": "src", "url": "https://chromium.googlesource.com/chromium/src.git", "managed": False}]'
gclient sync --no-history --nohooks --revision src@FETCH_COMMIT && gclient runhooks
# 2. what fails (read only): per branding rule, per file, per patch
python3 scripts/chromium/patch-check.py trial chromium /data/chromium-NEW/src
python3 scripts/chromium/source-layout.py --fork /data/chromium-NEW/src --base COMMIT --allow-other-base tree
# 3. fix the branding counts in chromium/branding/rules.json, put the new "base" record in chromium/layout.json
# 4. merge: writes branded files, merges the edited files, copies the overlay, lists conflicts
python3 scripts/chromium/port-layout.py --old-layout-rev <commit with the old layout> \
  --old-fork <checkout holding the old base> --new-fork /data/chromium-NEW/src
# 5. resolve the conflict markers (<<<<<<< NEW-BASE / ||||||| OLD-BASE / ======= / >>>>>>> OURS)
git -C /data/chromium-NEW/src grep -n '^<<<<<<< NEW-BASE'
# 6. gn gen out/Check && gn check out/Check '//chrome/browser/*' ...   (finds missing BUILD deps early)
# 7. export, prove
python3 scripts/chromium/source-layout.py --fork /data/chromium-NEW/src export
python3 scripts/chromium/source-layout.py check && python3 scripts/chromium/source-layout.py tree --fork /data/chromium-NEW/src
bash scripts/chromium/check-pinned-patch.sh        # strict apply on a fresh sparse checkout, twice
```

Files that conflicted and were resolved by hand (the 41): `chrome/BUILD.gn`,
`chrome/app/chrome_command_ids.h`, `chrome/browser/BUILD.gn`, `chrome/browser/global_features.{cc,h}`,
settings `route.ts` and `settings_menu.ts`, `profile_picker_main_view.ts`,
`account_consistency_mode_manager.cc`, `sync_service_factory.cc`, `chrome/browser/ui/BUILD.gn`,
`chrome_action_id.h`, `browser_actions.cc`, `browser_command_controller.cc`,
`browser_live_tab_context.cc`, `browser_window_features.cc`, `tab_strip_model.{cc,h}`, the vertical tab
strip controller files, `app_menu_model.cc`, `browser_view.{cc,h}`, `browser_view_tabbed_layout_impl.cc`,
`vertical_tab_strip_region_view.{cc,h}`, `profile_menu_view.cc`, `pinned_tab_container_view.{cc,h}`,
`toolbar_view.cc`, both settings string providers, `chrome/test/BUILD.gn`, `sync_auth_manager.cc` and
its unit test, `sync_service_impl.cc`, `tab_context_menu_command.h`, and the five devtools files.

## Owner steps (manual)

1. Get the upstream commit into the fork `W3Dev/chromium` so the gitlink can point at it. The checkout
   made here is shallow, and a push from a shallow clone is refused, so use a clone that has the
   history: in a full clone of the fork (for example `deps/chromium`, whose objects the owner manages),
   `git fetch https://chromium.googlesource.com/chromium/src refs/tags/160.0.8195.45` and then
   `git push origin FETCH_HEAD:refs/heads/cloudchromium-160` (any branch name; keep it, builds fetch the
   commit by id). The commit id is the same as the tag's, so the proof above holds for the fork.
2. Move the gitlink in one commit with the layout: `git -C deps/chromium checkout --detach c939902b6dafdbe4085a31c5703569f2efd56588`
   (this changes the `deps/chromium` working tree, so it is the owner's call; the developer edits there
   are now obsolete, the layout is the source of truth), then `git add deps/chromium chromium` plus the
   tool, test, script and README changes, and commit.
3. Check: `python3 scripts/chromium/source-layout.py check --pin` and `bash scripts/chromium/check-pinned-patch.sh`
   (both need the gitlink moved), and `scripts/chromium/source-fingerprint.sh --check`.
4. Re-run the macOS build only after step 2. Until then every build recipe refuses the pair (see above).
   The warm shard lists and `EXPECTED_FORK` are 155 specific.
5. The CI checks `chromium-patch-check.yml` will be red on the first commit that carries the layout if
   the gitlink is not moved in the same commit; that is the intended alarm.

## Not done in this step (next steps)

- Everything Mac (no Mac was used): see the list below. The compile, tests, H.264/AAC and old-profile checks are done on Linux (next section).

- GN args and recipe hashes: done (see "Build configuration"). A checkpoint made at the 155 pin does not match the 160 pin or the new recipe.
- Mac-only and untested: `gn gen` for `target_os="mac"` cannot run here (it needs the Apple SDK), so
  these are unchecked on 160: `chrome/app/app-Info.plist`, `helper-alerts-Info.plist` and the icon
  `chrome/app/theme/chromium/mac/app.icns` (patch 0010), `space_input_event_handler_mac.{h,mm}`, the
  `is_mac` branches of `chrome/browser/cloud_chrome/BUILD.gn` and the `cloud_chrome_*` webui BUILD
  files, the `is_linux || is_mac` block in `chrome/browser/BUILD.gn`, the `IS_MAC` branches in
  `browser_view.cc` (the Space accelerators are registered next to the `#if IS_MAC` block) and in
  `space_registry.*`, `loopback_callback_server.cc`, `update_manifest.cc`, `cloud_update_service.cc`.
  `chromium_strings.grd` branding was counted on the shared files only.
- Mac, behaviour only checked on Linux/X11 (it compiles on Mac by construction, nothing else was run there): the restore handling of
  `space_window_switcher.cc` (defer hiding while `SessionRestore::IsRestoring`, settle in the restore-finished callback, ignore activations of
  windows the switcher hid). On X11 `Activate()` of a hidden window is a no-op and focus events trail the restore; Cocoa orders these differently,
  so run `SpaceRestoreBrowserTest.*` on the Mac build before relying on it. The tests in `space_restore_browsertest.cc` are platform neutral.
- `packages/launcher/proto/sync/README.md` still says Chromium 155.0.8052.0 and the old revision (a
  protocol note and a test that checks it; not part of this step).
- The icon names in the settings routes and the `IDC_` values are choices to review in the running UI.

## How it was checked

The compile, test, H.264/AAC and old-profile commands are in "Linux build and tests". The layout checks:

```sh
python3 scripts/chromium/source-layout.py check                 # Layout OK, base 160.0.8195.45
python3 scripts/chromium/source-layout.py --fork /data/chromium-160/src export --check   # Up to date
CC_FORK_DIR=/data/chromium-160/src python3 scripts/chromium/test-source-layout.py        # all pass
python3 scripts/chromium/test-patch-check.py
python3 infra/ci/test-chromium-build-checkpoint.py
bash infra/ci/test-find-main-macos-package.sh; bash infra/ci/test-macos-build-resume.sh
CC_SKIP_PIN=1 CC_FORK_URL=/nonexistent bash scripts/chromium/check-pinned-patch.sh       # upstream fallback
bash scripts/chromium/prove-source-equality.sh                                           # legacy 155 equality
gn gen out/Check && gn check out/Check '//chrome/browser/*' '//chrome/test/*' '//components/sync/*'
python3 infra/ci/test-gn-args.py                                                            # GN arguments files and their readers
```

The checkout `/data/chromium-160` (with `out/Check`, 589 GB were free) can be deleted once the layout is
committed and the compile step has its own checkout; nothing in the repository depends on it.
