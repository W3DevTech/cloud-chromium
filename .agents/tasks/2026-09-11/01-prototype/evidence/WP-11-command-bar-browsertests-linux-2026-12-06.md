# WP-11 command bar browser tests and unit tests, Linux, 2026-12-06

> Port note, 2026-12-06: this file was produced on a stale local checkout before the command bar was ported onto `origin/main`, and is copied unchanged below this note. The runs it records were not repeated on the `origin/main` base. What was and was not re-verified there is in [WP-11-command-bar-origin-port-linux-2026-12-06.md](WP-11-command-bar-origin-port-linux-2026-12-06.md).

- Platform: Linux x86_64 (shared host, load average above 50 during the build attempt).
- Outer revision: `47cb34983a5153d1f8f599e94bccd24de5ccb3c8` plus a dirty tree. Chromium revision: `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1` plus a dirty tree.
- New test source: `deps/chromium/chrome/browser/cloud_chrome/spaces/command_bar_browsertest.cc`, SHA-256 `145bc7cd545bf320f8c77f0a9e39282f515cce48e835de7d5be39c51a0f658cc` at the time of the checks below (before the final edits to this document only).
- Build directory: `deps/chromium/out/Default` (empty `args.gn`, component debug build, Ninja state; `.ninja_log` was absent so Ninja treats every output as dirty).
- Browser tests were never linked or run. Nothing below is runtime evidence for the bar. No macOS evidence exists.

## 1. Unit tests: built and run

```sh
cd deps/chromium
PATH=/data/tools/depot_tools:$PATH third_party/ninja/ninja -C out/Default cloud_chrome_command_bar_unittests
out/Default/cloud_chrome_command_bar_unittests
```

- Build: exit 0 (3858 steps; GN regenerated because `chrome/browser/cloud_chrome/BUILD.gn` changed). Binary mtime 2026-12-06 18:30.
- Run: exit 0, `[108/108]`, `SUCCESS: all tests passed.` These are the pure-logic tests (lease policy, entry policy, service, suggestions, providers) against fakes. They are not native acceptance of the bar.

## 2. Browser tests: compile-check only

`BUILD.gn` change: `spaces/command_bar_browsertest.cc` added to the `browser_tests` source set (`is_mac || is_linux`), dep `:command_bar` added.

The real compile command for `space_sidebar_browsertest.o` was taken from `ninja -t commands`, the source swapped for the new file, `-o` replaced by `-fsyntax-only`, run from `out/Default`:

- First run: exit 1, two errors (`::views::LabelButton` incomplete type in the new file). Fixed by adding `ui/views/controls/button/label_button.h`.
- Second run: exit 0, no diagnostics.

This proves the file parses and type-checks against the checked-out fork headers with the production flags. It does not link and does not prove any test passes.

## 3. Browser tests: full build attempted and abandoned

```sh
nice -n 10 third_party/ninja/ninja -C out/Default browser_tests
```

`ninja -n browser_tests` reports 60504 steps (the stale directory has no usable build log). The build was stopped by hand at about step 18500 after the rate fell to roughly 75 steps per minute in the v8 sources on a host at load 54, which projects to many hours. No `FAILED` step had occurred. `out/Default/browser_tests` is therefore still the old 2026-09-23 binary, which does not contain these tests (and which `WP-10-sidebar-runtime-linux-2026-12-02.md` records as failing gtest listing under Xvfb). Command that would run them once built:

```sh
PATH=/data/tools/depot_tools:$PATH testing/xvfb.py out/Default/browser_tests --no-sandbox \
  --test-launcher-jobs=1 --test-launcher-retry-limit=0 \
  --gtest_filter='CommandBarBrowserTest.*:CommandBarFlagOffBrowserTest.*'
```

## Baseline caveat for a future run

`CreateLocalSpace` and Space window creation are the paths behind the WP-10 baseline failure. The initial-tab fix is in `space_browser_controller.cc` but its runtime rerun is still pending, so a failure in these tests that occurs before the bar is opened is attributed to that baseline first. Autocomplete under a Space profile (Shortcuts database lock) is a second known risk for the tests that issue a non-empty query.
