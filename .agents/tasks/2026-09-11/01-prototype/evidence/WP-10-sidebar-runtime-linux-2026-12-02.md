# WP-10 Linux sidebar runtime evidence — 2026-12-02

- Platform: Linux x86_64, isolated Xvfb from Chromium `testing/xvfb.py`.
- Browser test binary: `deps/chromium/out/WP07-R1-Coherent/browser_tests`, SHA-256 `aeef389ee39b6af1dfbba2adb736c7ab82d8625077d29e78269167b5307c228d`.
- Chromium source HEAD: `865762b814787c735817046177fc5ba300674b8a`.
- Chromium tracked dirty-diff SHA-256: `da1ff4231e6810b939ce70cf96d7968f6ec776f209c3e2e8dc55895160779e44`.
- Sidebar test source SHA-256: `30643ebcb60765ebde29e0a3452e22308d51fc4e27426ec71c25531bd473a6cd` (`space_sidebar_browsertest.cc`, untracked at test time).
- Input/keyboard test source SHA-256: `77d40d12dd545e7c89c86f61c47b958a2a936ea1215f5374231c45237bd6f0c8`.
- This binary predates native pairing adapter `0aaf4d1`; these results cover only the sidebar UI slice.

## Checks

Command, run from `deps/chromium`:

```sh
PATH=/data/tools/depot_tools:$PATH timeout 240s testing/xvfb.py \
  out/WP07-R1-Coherent/browser_tests --no-sandbox \
  --test-launcher-jobs=1 --test-launcher-retry-limit=0 \
  --test-launcher-timeout=90 \
  --gtest_filter='SpaceSidebarBrowserTest.SpaceWindowsUseVerticalTabNavigationByDefault:SpaceSidebarBrowserTest.RestoresPerSpaceSidebarPresentation:SpaceSidebarBrowserTest.SidebarCreatesAndReopensPersistentLocalSpace'
```

The test framework used temporary browser-test profiles and one Xvfb display. No credentials or site content were used. No build graph was written.

| Test | Expected | Actual |
| --- | --- | --- |
| `PRE_RestoresPerSpaceSidebarPresentation` | Save different width/collapse settings for two Space profiles | Passed |
| `RestoresPerSpaceSidebarPresentation` | Restore each Space's own width and collapse state | Passed |
| `SpaceWindowsUseVerticalTabNavigationByDefault` | Verify default vertical navigation, production sidebar accessibility names, collapse/expand width behavior, selector keyboard focus/order, selection and active-window behavior | Passed |
| `SidebarCreatesAndReopensPersistentLocalSpace` | Create a persistent local Space, open it with a selected WebContents, close and reopen it | Failed at `space_sidebar_browsertest.cc:657`: the newly created window's `GetActiveWebContents()` was null. The test process then crashed in `ShortcutsDatabase::Init()` with `database is locked` during failure teardown. |

Overall command exit status: **1** (one test crashed). Three tests passed. The failure shows that the tested creation path produced a visible active local Space window without an active tab/WebContents; creation/reopen acceptance is not established.

The selector test dispatches keyboard events through the production Views widget and checks cached accessibility names. It does not claim physical OS keyboard delivery or screen-reader inspection. Width/collapse is exercised through the vertical-tab controller rather than a pointer drag.

The older `out/Default/browser_tests` package could not be used: gtest listing under Xvfb failed at startup with the libc++ hardening assertion `char_traits::copy: source and destination ranges overlap`.
