# 08 Release fixes: Mac launch from /Volumes, windowed GPU launch in CI (items 1 and 3)

Status: **the Mac crash is NOT fixed and nothing here proves it will be.** Everything was checked on Linux only;
nothing has run on a Mac. By the rules of this task an unverified item counts as unfixed, and this one is.

- The browser change (patch `0020`) is **UNVERIFIED ON MAC** (never compiled as Objective-C++ for macOS, never
  run) and, after review, is described as what it is: a **low-confidence hedge** that is a no-op on a plain install
  and may do nothing at all (section 2). It is not a diagnosed fix.
- What this step really delivers is **diagnosis**: CI runs that capture exactly the evidence needed to name the
  cause on the first Mac run (path spellings, the sandbox's own denial log, crash reports), plus a stay-up check.
- The CI additions are **informational** (they cannot fail a build). The one thing that blocks a release,
  the unpacked windowed run in `release.yml`, is **exactly what it was before this step** (round 2 fix, below),
  now also bounded by 600 s and with a step timeout of 55 minutes that covers every bound (round 3).
- Nothing is committed (the repository owner commits).

## Review round 4 (what was wrong and what changed)

| Finding | Change |
| --- | --- |
| **Regression, found by the reviewer:** `bash infra/ci/test-bounded.sh 300` (ci.yml `ci-scripts`) hung. The test copies only `bounded()` out of `test-macos-package.sh` and runs it under `set -u`; the new `bounded()` used `$GRACE`, defined at the top of the package script and never loaded by the test, so the watcher subshell died at the unset variable, never sent KILL, and case 4 (a command that ignores TERM) ran forever. Even with `GRACE` set, the 10 s default would fail the test's own "killed by KILL (<= 8 s)" check. My earlier verify list never ran this test. | **Fixed and run.** (1) `test-bounded.sh` now defines every variable `bounded()` reads (`GRACE=3`, `active_group`, `active_watcher`) and **fails loudly** ("bounded() uses $X, which this test does not define") if `bounded()` ever starts using another top-level variable, so this cannot silently hang again. The KILL check now compares against `GRACE` (`>= GRACE s and <= 8 s`). (2) `test-macos-package.sh`: both `sleep "$GRACE"` are `sleep "${GRACE:-10}"`, so an unset `GRACE` can no longer stop a watcher under `set -u`. Result: `bash infra/ci/test-bounded.sh 300` all 12 checks ok in 22 s, and no `trap "" TERM` process left behind. |
| Found while rerunning every CI test (not in the review): `ci-scripts` has `timeout-minutes: 15`, but `test-package-smoke.sh` alone took **838 s (about 14 min)** on an idle machine (92 lines, 0 FAIL, "package smoke tests: OK"); the other tests add about a minute. On a slower runner the job would be cancelled. | `ci.yml`: job `timeout-minutes: 40`, the smoke step `timeout-minutes: 30`. Not shortened: the time is real timeouts the cases wait for. |
| Item 1 not fixed, cause not known; patch 0020 is an unverified hedge. | **Agreed; unchanged and still stated as unfixed.** There is no Mac here and nothing can be compiled or run for macOS, so no further work on the cause is possible without inventing evidence. The patch stays a labelled hedge; the first Mac run of the informational CI steps names the cause (see "Still open"). |
| Item 3 and the /Volumes check exist only as informational steps never run on a Mac; bash 3.2 job control, `kill -- -PGID` and the `mount_nullfs` translocation emulation are tested only on Linux with stubs. | **Agreed; unchanged.** Stated here as unverified on macOS: the job-control (`set -m`), process-group kill, `hdiutil attach` and `mount_nullfs` paths have only run against Linux stubs (`test-package-smoke.sh` macos/* cases) and under Linux bash (not 3.2). The first Mac run is the test. They are informational so a failure cannot fail a build. |

Rerun after the fix (all on Linux, `PYTHONDONTWRITEBYTECODE=1`): `test-decide-rerun-unacquired.py`, `test-sweep-rerun-unacquired.py`,
`test-macos-build-resume.sh`, `scripts/chromium/test-source-layout.py`, `test-patch-check.py`, `test-chromium-build-checkpoint.py`, `test-gn-args.py`,
`test-find-main-macos-package.sh`, `test-publish-release-platform.sh`, `test-bounded.sh 300`, `test-package-smoke.sh` (838 s, OK), `test-macos-release-fixes.py`,
`source-layout.py check` ("Layout OK, 11 patches") all pass; `bash -n` on every `infra/ci/*.sh`, `ast.parse` on every `infra/ci/*.py`, YAML parse of the three
workflows. Layout unchanged by this round (only `infra/ci/` and `ci.yml` were touched): `export --check` "Up to date: 47781d4d...", tree
`d1b807c2863130665efb7b8072480cbf26a5b1b8`. `out/Release` not rebuilt (no browser source changed).

## Review round 3 (what was wrong and what changed)

| Finding | Change |
| --- | --- |
| Item 1 is still not fixed or diagnosed. | **Agreed, and it stays that way here.** Nothing in this repository can be run on a Mac, so the cause of "/Volumes fails, /Applications works" is still **not known** (section 1: what the source proves, what it does not, ranked candidates). A second web search for the exact abort ("Failed to load the bundle", BundleFromPath, disk image, translocation) found no report, no crbug and no explanation, so nothing outside the repository improves on section 1. Item 1 counts as **unfixed**. The one thing that can decide it is the CI report of the first Mac run (section 1, "What decides it"), or the real v2026-12-17 crash report. |
| Patch 0020 is a low-confidence hedge never compiled for macOS; its seatbelt loop never compiled or run. | Kept, still described as a hedge, and **I reduced what "never checked" means, without claiming more**. (a) The loop is now compared by `infra/ci/test-macos-release-fixes.py` (`SeatbeltLoopTests`) with the loop upstream ships in `sandbox/policy/mac/network.sb:18-26` (running in every network helper): with the names and the rule normalised the text is identical (`param-defined?`, named `let`, `string->number`, `number->string`, `string-append`, `(param <computed name>)`), so every form it uses is one the real seatbelt compiler already accepts there. What is different and still untested: `file-read*` instead of `file*` as the operation (a standard operation used elsewhere in the same file), and the defined names. (b) The new C++ block was extracted from the working tree and syntax-checked with Chromium 160's own clang and compile flags (a real `content/browser` command line, only the file and `-fsyntax-only` changed) against the real base headers: **no error, no warning** (the file is Objective-C++ but the added block uses no Objective-C). Not checked, as before: compilation of the whole `.mm` for macOS (needs the Apple SDK), the seatbelt compiler on a Mac, any run. If the macOS build breaks on this file, the build workflow fails loudly; that is the first real check. |
| Possible regression in the release job: step 'Test the shipped macOS package' (`release.yml`) had `timeout-minutes: 30`, no `continue-on-error`, and `test-macos-package.sh` had informational bounds of 600 + 900 + 600 s plus two 120 s log saves, so two hangs could fail a release that passes. | **Fixed (verified on Linux with stubs).** (1) The informational sections (stay-up, /Volumes, translocation, including their sandbox-log saves) now share **one budget**, `CLOUDCHROMIUM_INFO_BUDGET_SECONDS` = 1200 s: each section gets `min(its own limit, budget left)` and is skipped (status 2, informational) when under 60 s remain. Own limits lowered to 300 / 600 / 300 s, the log saves to 60 s. (2) The two blocking parts that used to be unbounded are bounded and **fail** on timeout: unpack + signature check 300 s, unpacked windowed run 600 s (before, a hang there ran into the step timeout, which also failed, so no new way to fail). (3) The TERM-to-KILL grace of a bound that is hit was 3 s and is now 10 s (`CLOUDCHROMIUM_BOUNDED_GRACE_SECONDS`): in the full test run a launcher stopped at its bound under machine load did not finish stopping its browser in 3 s and left it running; the new case `unpacked-run-timeout-leaves-nothing-running` checks this. (4) Worst case of the script with the defaults: 300 + 600 + 1200 + 240 (hdiutil detach and umount, each tried twice at 60 s) + 110 (grace of the 11 bounded runs that can time out) = **2450 s = 40.8 min**; the step is now `timeout-minutes: 55` (14 minutes of headroom). `StepTimeBudgetTests` computes this from the script defaults and the workflow and fails when the worst case is within 10 minutes of the step timeout, when a section bypasses the shared budget, or when `continue-on-error` is added. `test-package-smoke.sh` has new cases: budget used up skips all three sections and the run still passes; a 1 s unpacked-run timeout fails the script; three 100 s section limits with a 12 s budget and a hanging `hdiutil` finish in 22 s with the /Volumes section cut to the budget. |
| The re-proof numbers in the claim are out of date (fingerprint, tree id) and `out/Release` was not rebuilt from this tree. | Redone at the end of round 3, see "Layout state" below: fingerprint `47781d4d...`, tree `d1b807c2...`, `export --check` "Up to date", strict apply to a clean sparse 160 checkout gives the same tree. For the binary: a dry run of `autoninja -n` for every target of the README of step 03 (`chrome` and the six test targets) says "no work to do" and no modified file of the checkout is newer than `out/Release/CloudChromium`, so the binary was built from exactly this checkout, which equals the layout, which applies to the clean base. See the remaining caveat there (point in time). |

## Review round 2 (what was wrong and what changed)

| Finding | Change |
| --- | --- |
| Root-cause text presented "the helper uses realpath(), a different string" as the mechanism. Seatbelt matches the vnode's canonical path, not the string, so a different string does not by itself explain a denial. | Section 1 rewritten: what the source proves, what it does not, candidates ranked with their confidence, and an explicit statement that the string mismatch is **not** established as the cause. The comments in the patch say the same. |
| The extra spellings in patch 0020 mostly equal `F_GETPATH`, so the patch may do nothing. | Kept (it is read-only, `.app` paths only, a no-op on a plain install, and removing it needs a decision) but relabelled everywhere as a low-confidence hedge with the condition under which it helps and the instruction to drop it if the first Mac run shows another path. See section 2. |
| The new build-workflow step could take 35 minutes with no check of the remaining job time; a successful build near its deadline plus upload plus this step crosses the 360 minute runner limit, which kills the job (`continue-on-error` cannot prevent that). On dispatch runs it also ate into the time budgeted for `verify-macos-fork.sh`. | `macos-package-check-informational.sh` now computes what is left of the 360 minutes (from `CLOUD_CHROME_JOB_START_EPOCH`), keeps back what later steps need, a start-up margin and its own clean-up time, **skips** when less than 900 s are usable, and lowers its limit to what is left. The step moved to **after** the native verification step, so it can never use time that step is budgeted. See section 3. |
| The informational wrapper's watchdog killed only the bash process of `test-macos-package.sh`, leaving the browser, `hdiutil` or a nullfs mount running into later steps. | Watchdog kills the checker's whole process group (TERM, grace, KILL). The checker traps TERM/INT, stops the section that is running (its own process group) and runs its EXIT trap (detach, unmount). The browser launcher turns SIGTERM into a failed run and stops the browser and its helpers. A mount ledger lets the wrapper unmount what a hard-killed checker left. |
| `--dwell 15` applied to the unpacked run that `release.yml` blocks on, adding an untried blocking failure to the release path. Item (3) asked for the windowed launch to be informational at first. | The blocking unpacked run is back to **no stay-up window** (`--dwell 0`, as before this step). The stay-up window is a separate informational section (`DWELL_CHECK_BLOCKING=0`) and is also used by the (informational) /Volumes and translocated runs. |
| End-of-task re-proof incomplete: `export --check` reported 16 changed files and `out/Release` was not rebuilt from the proven tree. | Redone at the end (last section): at the time of the proof `export --check` says "Up to date", the tree of the working checkout, of `export` and of a strict apply to a clean sparse 160 checkout are the same id. `out/Release` is still not rebuilt (see there). |
| The launcher run with `--root out/Release` killed another session's settings-errors browser test, never rerun. | Rerun on this machine after the fix (private profile, own display): 37 passed, 0 failed (`settings-console-errors-browser.test.ts`, evidence not written into the repository so the other session's evidence is untouched). |

## What was already there (so this is not claimed twice)

The premise "CI never launches the signed app windowed with GPU" was only half true on 2026-12-20. Commit
`21bc619` already had `infra/ci/test-macos-package.sh` (unpack the shipped zip, verify the signature, windowed run
with GPU on, then a second run from a mounted disk image under `/Volumes`, non-blocking behind a switch),
`infra/ci/smoke-packaged-browser.py`, `infra/ci/macos-package-check-informational.sh` and the `stamp-macos` step
of `release.yml`. What was missing: the build workflow `macos-fork-build.yml` had **no step** that ran any of it
(item 8 of the pending list), nothing kept the browser up after the first page, and nothing checked the
translocated case or recorded why a run failed.

## 1. Why a helper fails under /Volumes and works from /Applications

**Short answer: not known.** The crash site and the mechanism that makes it abort are proven from the source; the
reason the sandbox denies the read from `/Volumes` is not, and the earlier explanation ("the helper uses a different
path string") was too strong. Below: what is proven, what is not, the candidates with honest weights, and the
evidence the next Mac run will give.

### What the source proves (Chromium 160.0.8195.45, `/data/chromium-160/src`)

1. Every sandboxed helper (GPU, renderer, network, ...) is started with a seatbelt client fd. The helper
   executable links `libaperitif.dylib`, whose static initialiser applies the sandbox profile **before anything
   else runs**, i.e. before `ChromeMain` (`content/app/aperitif_mac.cc:71-77`, `sandbox/mac/seatbelt_exec.cc`).
   The profile is `common.sb` plus the process type's file, with parameters the browser filled in.
2. The rule that lets a helper read the app is `(allow file-read* (subpath (param bundle-path)))`
   (`sandbox/policy/mac/common.sb`), plus `(allow file-read-metadata (subpath "/"))` ("allow realpath() to work").
   `BUNDLE_PATH` is computed in the browser by `GetCanonicalPath(base::apple::MainBundlePath())`
   (`content/browser/sandbox_parameters_mac.mm`; `sandbox/policy/mac/sandbox_mac.mm:36-50`): `open()` the bundle
   directory, then `fcntl(F_GETPATH)`. `sandbox_mac.h:26` says why: "a canonical path matching what the Sandbox
   expects". The sandbox matches the **vnode's own canonical path**, not whatever string a process passed to
   `open()`. That is the key fact for everything below.
3. `ChromeMain` calls `SetUpBundleOverrides()` for every process (`chrome/app/chrome_main.cc:197`), which runs
   `SetOverrideFrameworkBundlePath(GetFrameworkBundlePath())` (`chrome/app/chrome_main_mac.mm`). In a helper,
   `GetFrameworkBundlePath()` (`chrome/common/chrome_paths_mac.mm:133`) takes `base::FILE_EXE`, which is
   `MakeAbsoluteFilePath(_NSGetExecutablePath())`, i.e. realpath() of the path the helper was started with
   (`base/base_paths_apple.cc:18-39`), and goes up three directories to the versioned framework directory.
4. `BundleFromPath` (`base/apple/bundle_locations.mm:74`) does `[NSBundle bundleWithURL:]` and
   `CHECK(bundle) << "Failed to load the bundle at " << path`. NSBundle returns nil when it cannot read the
   directory. So the abort means: **the helper could not read its own framework directory inside its pre-main
   sandbox** (or the directory was not there).

### What is NOT proven

- That the denial is a *path-spelling* problem at all. The earlier text said the browser's `F_GETPATH` string and the
  helper's `realpath()` string "can disagree". In a normal case they do not, and even where they do, the sandbox does
  not look at either string: it looks at the vnode. A different string for the same vnode is allowed or denied the
  same way. So the string difference **does not by itself explain a denial**, and a fix that only adds more spellings
  (patch 0020) may well do nothing.
- Anything about what the sandbox's own view of the path is on a `/Volumes` image. The only upstream hint that the
  sandbox's view can differ from `F_GETPATH` is the workaround at the end of the bundle rules in `common.sb`
  (macOS 11/12: paths on the data volume outside the firmlink locations are seen without the
  `/System/Volumes/Data` prefix, FB9738355 / crbug 1266490). That is the real failure class: **the sandbox's view
  differs from `F_GETPATH`**, not "the helper's string differs from the browser's string". I could not check
  whether `/Volumes` is in `/usr/share/firmlinks` or how macOS 26 treats a disk-image mount here.
- Upstream also knows `/Volumes` is special for the GPU sandbox on macOS 14 (`gpu.sb`: Metal needs a broad extension
  "when running under `/Volumes/`", crbug 41485470 and 353750118). That is about the Metal compiler, not the
  BundleFromPath abort, and I did not touch it.

### Candidates, with weights (all inference)

| | Candidate | Weight | What would show it |
| --- | --- | --- | --- |
| A | **App Translocation.** An ad-hoc signed, quarantined app that was not moved by Finder runs from a randomised read-only `nullfs` mount (`.../T/AppTranslocation/<UUID>/d/CloudChromium.app`). The sandbox's vnode view of a path through a nullfs mount (the upper nullfs vnode or the lower one) may differ from `F_GETPATH` on it. `/Applications` is the one place where translocation does not happen. Fits "/Volumes crashes, /Applications works". Caveat: Apple said translocation does not apply to signed disk images; ours is not signed. | the leading candidate, still a guess | `path-spellings-translocated.json` plus the system log; a denial for a path none of the extras name |
| B | A plain mount under `/Volumes/<name>` where the sandbox's view differs from `F_GETPATH` (the firmlink class above). | possible | `path-spellings-volumes.json` "SPELLINGS DIFFER" and a denial naming the other prefix |
| C | Not a path problem: something else NSBundle needs on a read-only image (an xattr, a resource-fork read, a metadata call) is denied. | possible; nothing in the source points to it | a denial that names a file under the framework with an operation other than `file-read-data` |

Workaround that needs no fix: move the app to `/Applications` with Finder before first launch (and, if Gatekeeper is
involved, `xattr -dr com.apple.quarantine /Applications/CloudChromium.app`).

**What decides it:** the new CI run saves, for each of the unpacked, `/Volumes` and translocated copies,
`path-spellings-<label>.json` (browser spelling vs helper spelling, the mounts), `sandbox-denials-<label>.txt` (the
system's own sandbox denial log from a run with `--enable-sandbox-logging`), crash reports and the browser log. The
crash report of the real v2026-12-17 helper, if the user still has it, shows the exact "Failed to load the bundle at
<path>" string and the sandbox denial; that alone separates A from B from C. Until one of those is read, the cause is
unknown.

## 2. The change in the tree: a low-confidence hedge (UNVERIFIED ON MAC)

Patch `0020-mac-sandbox-bundle-paths.patch` (two files, exported from the working tree; the layout entry is in
`chromium/layout.json`):

- `sandbox/policy/mac/common.sb`: two parameters, `BUNDLE_PATH_EXTRA_COUNT` and `BUNDLE_PATH_EXTRA_<n>`, and a
  guarded loop that adds `(allow file-read* (subpath ...))` for each, copied from the pattern of the network profile's
  storage paths. Undefined means no extra rule.
- `content/browser/sandbox_parameters_mac.mm`: `SetupExtraBundlePathParameters()` collects, for the browser's bundle
  and for the helper executable about to be started: the raw `NSBundle` path, its `realpath()`, the outermost `.app`
  of the helper's exec path, the outermost `.app` of its `realpath()` and its canonical path. Only absolute paths
  ending in `.app` that differ from `BUNDLE_PATH` are passed. Read-only: `file-read*` only, never a parent directory.

What it can and cannot do, stated plainly:

- **On a plain install nothing is passed** (every spelling equals `BUNDLE_PATH`), so the profile is unchanged.
- It can help only if the sandbox sees the bundle under one of these other spellings (a symlinked or renamed mount
  point, a launch through a symlink). It cannot help if the sandbox's view is something this code cannot know: the
  lower path of a translocation nullfs mount (candidate A), or a data-volume form (candidate B) other than the one
  `common.sb` already handles. For those, widening to a parent directory would be wrong; the denial log names the
  exact path to add.
- The risk of keeping it is small and the same everywhere: a syntax error in the profile would stop every helper on
  every Mac. The loop is a copy of an upstream pattern and the CI check that runs on the first Mac build would catch
  that on the unpacked run (which blocks a release), but that is untried.
- **Recommendation for the owner:** keep it only until the first Mac run's `sandbox-denials-*.txt` and
  `path-spellings-*.json` are read. If they show a denial for a path that is not one of these spellings, **drop the
  patch** and fix the real cause (or add that exact path). If they show none of this and the crash cannot be
  reproduced, it stays an unexplained one-off and the patch has no evidence behind it either.

What was checked on Linux: the helper code was compiled with Chromium's clang against the real base headers (object
produced; type-checks against real `FilePath`/`CommandLine`) and its logic run in a stand-alone harness with a
stand-in `FilePath` (same spelling: no extra; symlinked spelling: one extra; unbundled tests: none).
`generate_params.py` produces `kParamBundlePathExtraCount` and `kParamBundlePathExtraN` from the new `define` lines;
the profile text is parenthesis-balanced (`infra/ci/test-macos-release-fixes.py`). **Not checked:** compilation as
Objective-C++ for macOS, the seatbelt compiler accepting the profile, any run on a Mac. `base::Contains` does not exist
in 160; the code uses `std::ranges::contains`. The round 2 edit to this patch changed comments only.

Not done, on purpose: an "install to /Applications" prompt like Chrome's `install_from_dmg` (large, needs UI and Apple
events), and a fallback in `BundleFromPath` (without the framework bundle nothing in the helper works).

## 3. CI

| Where | What | Blocks? |
| --- | --- | --- |
| `macos-fork-build.yml`, step "Windowed GPU launch of the packaged app, also from /Volumes (informational)", **after** "Verify native Space windows..." and before the checkpoint steps | `macos-package-check-informational.sh <zip> <reports> 1800`: unpack, `codesign --verify`, plain windowed GPU-on run, stay-up run, `/Volumes` run, translocated run. Reports upload as `macos-package-check-reports` (always) | **No**: the wrapper exits 0, the step is `continue-on-error`, `timeout-minutes: 35`, and it **skips itself** when the job has too little time left (below) |
| `release.yml` `stamp-macos` (already there, unchanged except comments) | `test-macos-package.sh` on the stamped zip | Only the plain unpacked windowed run blocks, **with no stay-up window**, exactly as before this step. Stay-up, `/Volumes` and translocated only report |
| `test-macos-package.sh` | unpacked run (blocking, `--dwell 0`); **stay-up section** (unpacked app again, `--dwell` 15 s after the page rendered, a helper that dies later fails it; `DWELL_CHECK_BLOCKING=0`); `/Volumes` run and emulated **App Translocation** run (both use the stay-up window, both informational: `VOLUMES_CHECK_BLOCKING=0`, `TRANSLOCATION_CHECK_BLOCKING=0`); path-spelling report and saved sandbox denials for the two mounted runs; SIGTERM/SIGINT handler that stops the running section's group and runs the EXIT trap; mount ledger. **Round 3:** the three informational sections share a 1200 s budget (own limits 300 / 600 / 300 s), unpack 300 s and the blocking unpacked run 600 s are bounded and fail on timeout; worst case 2450 s against the release step's `timeout-minutes: 55` | see left |
| `smoke-packaged-browser.py` | `--dwell SECONDS`: after render, require the browser process and the page to stay alive (`stayedUp` in the report); SIGTERM/SIGINT become a failed run whose cleanup stops the browser, its helpers and leftovers | used by Linux too (default 0) |
| `macos-path-spellings.py` | prints raw, realpath and F_GETPATH of the app, the helper's realpath and the mounts; says "SPELLINGS DIFFER" | never fails |

### Why the step is after the verification step, and the time budget

A hosted runner kills a job at 360 minutes and marks it failed; `continue-on-error` and `timeout-minutes` on a step
cannot prevent that. The build step reserves only 900 s before that limit (`build_only` and main pushes, which is
also what `release.yml` runs) or 3600 s (other dispatch runs, which still run `verify-macos-fork.sh`), and recent
runs take about 5 h. So a successful build can end close to its own deadline, and the upload (15 minutes) and this
check (up to 35) must not pile onto it. Two measures:

1. **Order.** The step runs after `verify-macos-fork.sh`, never before it, so it cannot use time that step is
   budgeted. It runs under `if: !cancelled()` so a failing earlier step does not skip it, but the script **skips
   itself when the zip does not exist** (a failed build) and keeps `CLOUDCHROMIUM_AFTER_RESERVE_SECONDS` back: 600 s
   for the report upload, **3900 s when the job is already failing** (`job.status == 'failure'`), because the
   checkpoint save/upload steps that follow need the reserve the build budget left for them.
2. **Guard in the script.** `usable = job_start + 21600 - now - after_reserve - 300 (start margin) - 240 (clean-up)`,
   from `CLOUD_CHROME_JOB_START_EPOCH` (written to `GITHUB_ENV` by the first step). Below 900 s usable: **skipped**
   with a warning, the release job still tests the shipped zip. Otherwise the 1800 s limit is lowered to `usable`.
   Tested with a typical 5 h build (runs), a build that ended at its 900 s reserve (skipped), a failing job with the
   checkpoint reserve (skipped) and a limit lowered to what is left.

### Process group and mounts (the watchdog)

At the limit the wrapper sends TERM to the checker's **whole process group** (job control gives it its own), waits
`CLOUDCHROMIUM_KILL_GRACE_SECONDS` (45 s), then KILL. The checker traps TERM/INT: it stops the section that is
running (each section is its own process group), which includes the launcher; the launcher turns the signal into a
failed run and its cleanup stops the browser (own session) and all helpers; then the checker exits and its EXIT trap
detaches the disk image and unmounts the translocation mount. If the checker had to be killed hard, the wrapper
unmounts whatever `<reports>/mounts.ledger` still lists (the checker writes a mount's path to the ledger **before**
mounting it). Tested on Linux with stubbed `hdiutil`/`umount`: the group's children are dead after the watchdog; the
real checker stopped mid stay-up run leaves no process under the test directory; a checker that ignores TERM is
KILLed and its listed image is detached. Also proven with the real Linux browser: TERM to the launcher's group during
the stay-up window leaves no process and the report says "interrupted by signal 15".

### Honest limits

- Pushing `macos-fork-build.yml` triggers a full cache-writing Mac build (its own path filter). That is the
  rebuild the pending list wanted this to ride on.
- Hosted macOS runners are virtual machines: the GPU is Apple's paravirtualised one; a crash that needs real GPU
  hardware is invisible there. A runner without a GUI session cannot open windows and the run fails loudly.
- The translocation section **emulates** the mount (`sudo -n mount_nullfs -o rdonly <folder> .../AppTranslocation/<UUID>/d`)
  and starts the binary directly. It does not use LaunchServices or the quarantine flag, and macOS may refuse
  `mount_nullfs` even to root; then the section reports status 2 "could not mount" (never a pass).
  Whether the emulation reproduces Gatekeeper's translocation is itself unverified.
- A passing informational run on a runner proves nothing about the fix until its `path-spellings-*.json` shows a
  case where the spellings differed (or the crash reproduced and then stopped). Do not flip the blocking
  switches before that.
- The process-group logic is bash job control (`set -m`) and was only exercised with bash on Linux. macOS ships
  bash 3.2; the scripts avoid `wait -n` and associative arrays, but job-control behaviour and `kill -- -PGID` on
  macOS are **unverified**. `limited`, `bounded` and the traps need a first Mac run to be trusted.
- The stay-up window and the budget guard are new and untried on a Mac; both are informational.

Tests (all on Linux, stubbed macOS tools): `infra/ci/test-package-smoke.sh` has launcher cases for the stay-up
window (passes; a browser that dies 2 s after the page fails; SIGTERM) and macOS-script cases for the translocated
section, the stay-up section (a browser that dies after the page: unpacked run passes, only the informational
section reports, blocking only with its switch; passes; skipped at 0 s), the wrapper (timeout, failing checker, process
group, real checker stopped by the watchdog, leftover mounts, five budget cases, no zip).
`infra/ci/test-macos-release-fixes.py` (wired into `ci.yml`): the workflow step exists, is informational, sits after
the package upload and the native verification and before the checkpoint steps, has the reserve variable and the job
start; the blocking unpacked run has no stay-up window and every switch defaults to 0; the release job turns no switch
on; every workflow parses; the sandbox patch's names match the generated constants, the profile text is balanced and
guarded, only `.app` paths can be added, the patch says UNVERIFIED, `layout.json` names it.

## Incident to know about

While proving `--dwell` against the real Linux browser (round 1) I first gave the launcher `--root
/data/chromium-160/src/out/Release`. The launcher treats every process whose command line mentions the root as
its own and, after the run, sends SIGTERM then SIGKILL to the "leftovers". That matched **another session's
running browser test** (profile `/tmp/cloud-chromium-settings-errors-*`, the chrome://settings error check) and my
own shell. That run was killed and its profile directory was gone. I then repeated the proof with a private
directory (symlink to the binary). Lesson recorded: never point `--root` at a shared build directory; all real
browser runs in round 2 used a private symlink directory. **Round 2: that test was rerun** against the current
`out/Release/CloudChromium` with its own profile and display: 37 passed, 0 failed.

## Checks run (round 3, same list as round 2 plus the new tests)

`bash -n` on every `infra/ci/*.sh`, `py_compile` on the four Python files, YAML parse of every workflow, `python3 -I infra/ci/test-macos-release-fixes.py` (18 tests, 4 new for the time budget and the loop), `bash infra/ci/test-package-smoke.sh` (89 cases ok, 0 FAIL, "package smoke tests: OK"; 6 new cases; the first full run found the 3 s grace problem above, the second is clean), the Clang syntax check of the sandbox block, `export --check`, `tree`, `check-pinned-patch.sh`, `autoninja -n`. Round 2 list:

```sh
for f in infra/ci/*.sh; do bash -n $f; done            # all parse
python3 -c "compile(...)"  on smoke-packaged-browser.py, fake-cdp-browser.py, macos-path-spellings.py, test-macos-release-fixes.py
python3 -c "import yaml; yaml.safe_load(...)"           # every .github/workflows/*.yml
python3 infra/ci/test-macos-release-fixes.py            # 14 tests OK
bash infra/ci/test-package-smoke.sh                     # 83 cases ok, 0 FAIL, "package smoke tests: OK" (real-package section skipped: needs CLOUDCHROMIUM_TEST_PACKAGE)
python3 -I infra/ci/smoke-packaged-browser.py --exe <private symlink to out/Release/CloudChromium> --root <private dir> --xvfb --no-sandbox --dwell 60
   # real browser, TERM to the launcher's group after 25 s: no process left, report failure "interrupted by signal 15"
SETTINGS_ERRORS_EVIDENCE=<scratch> CLOUD_CHROME_TEST_CHROME_BINARY=out/Release/CloudChromium xvfb-run -a bun test tests/integration/settings-console-errors-browser.test.ts   # 37 pass, 0 fail
python3 scripts/chromium/source-layout.py --fork /data/chromium-160/src export --check
python3 scripts/chromium/source-layout.py --fork /data/chromium-160/src tree
CC_FORK_DIR=/data/chromium-160/src python3 scripts/chromium/test-source-layout.py   # 79 tests OK
python3 scripts/chromium/source-layout.py check
CC_SKIP_PIN=1 bash scripts/chromium/check-pinned-patch.sh   # clean sparse 160 checkout, strict apply twice
```

## Layout state (re-proved at the end of round 3, 2026-12-20 about 07:45)

| | |
| --- | --- |
| Base | `c939902b6dafdbe4085a31c5703569f2efd56588` (160.0.8195.45) |
| `chromium/FINGERPRINT` | `47781d4dce78b4d469ace7e86dc2d99b008aca71567cbafc9a15ed921d576f20` (`export --check`: "Up to date: 47781d4d..."). The round 2 values (`a741d7f2...`, tree `979324e6...`) are obsolete: the other session exported its work after me |
| Git tree id of base + `chromium/` | `d1b807c2863130665efb7b8072480cbf26a5b1b8`, from `source-layout.py tree` (working checkout) **and** from `CC_SKIP_PIN=1 bash scripts/chromium/check-pinned-patch.sh` (clean sparse checkout of the base fetched from the fork, strict apply, no offsets or fuzz, exact branding counts, 436 files written) |
| `out/Release` | `autoninja -C out/Release -n chrome cloud_chrome_unit_tests cloud_chrome_status_unittests cloud_chrome_command_bar_unittests cloud_chrome_tab_sync_unittests cloud_chrome_update_unittests browser_tests`: "ninja: no work to do". `out/Release/CloudChromium` is from 06:42, `browser_tests` 06:44; no file `git status` lists in the checkout is newer than the binary |
| `deps/chromium` gitlink | unchanged (still the old pin; that is the owner's step, hence `CC_SKIP_PIN=1`) |

What this proves, exactly: layout = checkout (same tree id, `export --check`), checkout = binary (ninja has nothing to rebuild and no
modified source is newer), layout applies strictly to the clean base (same tree id). **It is a point-in-time proof**: other sessions
edit the same checkout (it moved between round 2 and round 3), so whoever exports or builds next must run the same three
commands again. My changes in round 3 are in `infra/ci/` and `.github/workflows/release.yml` only (not in the layout), so they
cannot move any of these ids.

## Still open / for the owner

- **The crash is unfixed until a Mac run says otherwise.** Read `macos-package-check-reports` first:
  `path-spellings-*.json`, `sandbox-denials-*.txt`, `crashes/`. Decide patch `0020` from them (section 2): keep it
  only if a denial names one of its spellings; otherwise drop it and fix the cause the log shows.
- If the stay-up, `/Volumes` and translocated runs pass on a Mac: set `DWELL_CHECK_BLOCKING=1`,
  `VOLUMES_CHECK_BLOCKING=1` and `TRANSLOCATION_CHECK_BLOCKING=1` in `test-macos-package.sh`. Not before.
- The bash job-control and `kill -- -PGID` logic of the wrapper and the checker is unverified on macOS (bash 3.2).
- Still pending from the list (not this task): DCHECKs on in release (`dcheck_always_on=false` is in the GN
  args file now), the chrome:// command bar, the chrome://settings assertion, release notes for the quarantine
  workaround.
- Other sessions edit the same checkout and `chromium/` at the same time (sync, settings, command bar overlay
  files, `labs_page.ts`, `infra/ci/chromium-build-checkpoint.py`). In round 2 I did **not** export the whole
  checkout: I exported into a scratch copy of the layout, took only `patches/0020-mac-sandbox-bundle-paths.patch`
  (comment-only change) and recomputed `FINGERPRINT`, so no one else's unfinished work was recorded by me. Another
  session exported afterwards, so `chromium/` now holds their changes too; I did not touch or review them.

---

# Items 4, 5 and 9: typed chrome:// URLs, settings assertion, deleting synced data (appended by a different agent)

Everything here was built and tested in `/data/chromium-160/src` (Chromium 160.0.8195.45, `out/Release`) and exported
with `scripts/chromium/source-layout.py export`. Nothing was committed or pushed.

## 4. Typed chrome:// URLs went to search

Cause: the command bar only treated an input as a URL when it looked like a web address; `chrome://settings` fell
through to the search row. Fix (`command_bar_suggestions.{h,cc}`, `command_bar_service.{h,cc}`, both environments):

- Host allowlist: `about, bookmarks, cloud-chrome-status, downloads, extensions, flags, history, newtab, settings,
  version`. `cloud-chrome-remote` and `cloud-chrome-command-bar` are deliberately not on it. `chrome-untrusted://` is
  never allowed.
- Only when the destination equals what was typed: printable ASCII, `chrome://` prefix, no backslash, authority made
  of `[A-Za-z0-9-]`, and `GURL(typed).spec() == GURL(dest).spec()`.
- Re-checked three times: when building rows, in `CommandBarService` at execute time (the row carries
  `typed_destination`), and in `OpenUrlInNewTab(url, transition, typed_internal_page)` itself.
- Tests: unit tests (suggestions and service), and `tests/integration/command-bar-typed-urls-browser.test.ts`
  (39 real-browser tests: 12 open, 26 refused, plus one that the bar survives). Before the fix all 12 "opens" failed
  (the page went to Google search); after, all 39 pass.

## 5. chrome://settings "Assertion failed: Unreachable code hit"

Cause: `labs_page.ts` used `RouteObserverMixinLit` without overriding `currentRouteChanged`, whose default is
`assertNotReached()`. Visiting `chrome://settings/labs` fired it. Fix: the element no longer uses the mixin
(`CrLitElement` only; it never needed route changes). Test:
`tests/integration/settings-console-errors-browser.test.ts` walks the settings pages and menu and fails on any
console error (37 tests). Before: the labs page failed with the assertion. After: 37 pass.
Caveat: the "before" run of the menu walk also clicked hidden menu items, so its failure list was noisy; the labs
failure itself is the real one.

## 9. Clear browsing data, the switch wording, and deleting the profile's server data

Clear browsing data with a time range: the server already applied time-range history delete directives, so there was
no server bug. `tests/integration/sync-clear-browsing-data-e2e.ts` now locks it with the real dialog and a fake wall
clock (`tests/fixtures/fake-time.c`, LD_PRELOAD) so a 3-day-old page really exists: "Last hour" and "All time" remove
the server rows, the 3-day-old page stays after "Last hour", the second device drops them, a new install does not get
them back. Mutation proof: with range handling disabled on the server the test fails
(`evidence/clear-browsing-data-e2e-with-range-ignored-FAILS.log`). The client sends the directive after its sync
backoff, which can take minutes (the test waits for it).

Wording: the switch is now "Show this profile on my other devices". Its sub-label says it only hides the profile
and does not stop syncing or delete anything, and points to "Delete synced data".

Delete action:
- Server: `DELETE /api/sync/profiles/<uuid>` (`handler.ts`); `SyncStore.deleteProfile` writes a neutral tombstone
  (name "Deleted profile", avatar 0, not hidden) and upserts are sticky, so a deleted profile cannot be
  undeleted; then `SyncBackend.deleteProfile` purges the entities and sync state (memory and Drizzle; Drizzle
  does it in a transaction with `for update` on the state row). Install-token auth, command rate limit, 404
  `PROFILE_NOT_FOUND`, 405 for other methods. No migration (additive nothing).
- Browser: `CloudTabSyncService::DeleteProfileData` sends the DELETE (path with trailing slash because of
  `redirect_mode=kError`); on success or 404 it ends sync locally (`EndProfileSync`: both prefs off, per-account
  selected types reset, profile sync ID forgotten, pref `cloud_chrome.profile_sync_ended` set). While that pref is
  set `CloudSyncAccountSource::GetAccount()` returns nullopt, which stops the sync engine; this is needed because
  the engine keeps its sync URL (the profile ID) fixed from engine init, so without it the old session kept
  committing to the tombstoned ID. Other devices see the tombstone when they poll profiles
  (`EndSyncOfDeletedProfiles`) and end sync too.
- Settings: row "Delete synced data" with a confirm `cr-dialog`. While sync is ended the page shows
  "Turn on sync" (new profile ID, defaults) and hides the sync controls and the delete row.
- Order and residual race: tombstone first, then purge. A sync request that already passed `claimProfile` could in
  theory recreate empty state after the purge; the reaper removes it when the tombstone ages (30 days). The
  Postgres test shows the purge waits for a running request on the same profile.

Honest caveats:
- Chromium's own semantics when types are disabled: account-storage data is removed locally on the devices that
  had the profile (account bookmarks, passwords, and history that came from other devices). Each device keeps
  history of its own visits. The confirm dialog says so. We did not build migration of that data.
- An install offline for more than 30 days after the tombstone is reaped could upload under the old ID again.
- The "sync ended" and "Turn on sync" UI is only lightly polished; one screenshot after deletion showed toggles
  that looked on (possibly stale or clipped; not investigated). Strings are English only.
- No Mac testing. The baseline (pre-fix) binary is gone, so the command-bar "before" evidence is from the earlier
  run on the old binary.

## Checks run (items 4, 5, 9), all on the final binary built from the exported source

- `bun test packages/launcher` with the local throwaway Postgres (Docker, `CLOUD_CHROME_AUTH_TEST_DATABASE_URL`):
  444 pass, 0 fail. `bunx tsc -p tsconfig.json`: clean.
- Chromium: `cloud_chrome_unit_tests` 434 pass, `cloud_chrome_tab_sync_unittests` 20 pass, command-bar unit tests
  304 pass (last run before item 9; nothing in the bar changed since).
- `browser_tests` `CloudTabSyncBrowserTest.*` and `CloudAccountSettingsBrowserTest.*`: all OK (including 3 + 2 new);
  `evidence/browser-tests-cloud-sync-and-account.log`.
- Real browser (xvfb, CDP): settings console errors 37 pass; command bar typed URLs 39 pass;
  `sync-clear-browsing-data-e2e.ts` 6 checks pass; `sync-delete-profile-e2e.ts` 8 checks pass (wording, cancel does
  nothing, confirm leaves 0 entities and no state plus a tombstone, no console errors, A and B end sync, other
  profile untouched, an install naming the deleted ID cannot recreate data, turning sync on gives a new profile);
  full `tests/integration/sync-e2e.ts` 28 pass (regression).
- Layout: `export` wrote 268 overlay files and 11 patches, tree `d1b807c2863130665efb7b8072480cbf26a5b1b8`,
  fingerprint `47781d4dce78b4d469ace7e86dc2d99b008aca71567cbafc9a15ed921d576f20`; `export --check` up to date;
  `CC_SKIP_PIN=1 check-pinned-patch.sh` OK, applies strictly to the clean 160 base with the same tree id as the
  built checkout; `source-layout.py check` and `fingerprint --check` OK. The export includes the other agent's
  `0020` patch because it was already in the checkout.
- Evidence: `.agents/tasks/2026-12-20/08-release-fixes/evidence/` (logs, `delete-profile-ui/` screenshots,
  before/after folders for the command bar and settings).

Re-run: start a local Postgres, export `CLOUD_CHROME_AUTH_TEST_DATABASE_URL`, then
`bun test packages/launcher`; the e2e files run with `bun tests/integration/<file>` under `xvfb-run` against the
built browser (see the harness `tests/fixtures/sync-e2e-harness.ts`; `CLOUD_CHROME_TEST_EVIDENCE=<dir>` saves
screenshots).

## Decision after the review: the Mac sandbox hedge was dropped

Patch `0020-mac-sandbox-bundle-paths.patch` (extra bundle path spellings in the sandbox profile) was removed from the layout before the release build. It was a low-confidence hedge that had never been compiled or run on a Mac, it does nothing on a plain install, and a compile or profile error would cost a full Mac build cycle (about 15 hours). The cause of the /Volumes crash is still unknown. The informational /Volumes and App Translocation launch checks stay in CI so the first Mac run produces the data (crash reports) to diagnose it. Layout after the removal: 10 patches, 268 overlay files, fingerprint e531e520....
