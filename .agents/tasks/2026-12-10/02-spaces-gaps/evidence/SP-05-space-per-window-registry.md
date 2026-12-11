# SP-05 Key Spaces by window, not by profile

Date: 2026-12-10 (commands ran 2026-12-11 UTC)
Platform: Linux x86_64 (container, root, Xvfb `1400x900x24`), Chromium debug
component build `out/WP07-R1-Coherent`.
Revision: outer `main` at
`0f07122ab021a2d20d3b1dfa2bbbe6b26220417b`; the `deps/chromium` gitlink is
unchanged at `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`. The fork working tree
holds the uncommitted Cloud Chromium Spaces layout changes plus this item's
changes, and this item's native changes are included in the regenerated
`scripts/chromium/macos-source.patch`.

## What changed

All changes are gated on the Space layout (Labs -> Cloud browsing); Labs off is
untouched stock Chromium (the registry only ever touches profiles that already
own a Space binding, and every call site resolves through `IsSpaceLayoutEnabled`
or the registry's own registration checks).

### 1. The registry resolves `window <-> space id` (`space_registry.{h,cc}`)

- `SpaceRegistry::BindProfile` no longer rejects a second Space for a profile
  (`BindResult::kProfileAlreadyBound` removed): per the spec decision 1, a
  profile can own many Spaces. A Space id still binds to exactly one profile
  for its whole runtime (`kSpaceAlreadyBound` on a conflicting rebind).
- New `GetSpaceIdsForProfile(Profile*)` returns every Space of the profile;
  `GetSpaceForProfile` stays as the profile-level lookup (first Space in stable
  id order).
- `OnBrowserCreated` is the new `window -> space id` resolver for an
  already-registered profile, in order:
  1. A window that already resolves to a Space is left alone.
  2. A **Space-layout normal window** with a restore-provided Space id
     (`BrowserWindowCreateParams::space_window_id`, see §4) binds to that exact
     id — including promoting itself to the canonical window of a profile
     Space that has no window yet, which is how a restored local Space window
     re-attaches.
  3. Otherwise, if the profile has a Space still waiting for its canonical
     window (a windowless local Space, or a `CreateWindowForSpace` creation in
     flight), the window is adopted as its secondary window — this is what
     keeps "existing local Spaces map their first window to their existing id"
     and keeps `CreateWindowForSpace`'s explicit `BindBrowserWindow` working
     (it detaches the child and promotes it).
  4. Otherwise the window becomes a **new window-scoped Space**:
     `window-<uuid>` (`CreateWindowBinding` binds profile + window and writes
     the id to the window's session extra data).
  5. Non-Space windows of the profile (popups, app windows, devtools) stay
     secondary windows of the profile's first Space, exactly as before.
- `OnBrowserDidClose` drops a window-scoped Space when its window closes:
  the binding is erased and the lease registry tombstones it
  (`ClearForProfileShutdown`) so a late authoritative snapshot cannot revive a
  dead window's lease. `local-` Spaces keep their profile identity, as before.

### 2. Every caller updated from profile keying to window keying

- `SpaceBrowserService::ShouldKeepSpaceLive(window)` resolves
  `GetLocalSpaceForWindow(window)` — the window's own Space — instead of the
  profile's Space, so a lease on one window does not keep a sibling window of
  the same profile alive.
- New `SpaceBrowserService` accessors: `GetSpaceForWindow(window)` (any
  registered Space, used by the status page), `GetLocalSpaceForWindow(window)`
  (persisted `local-` Space, used by keep-live and the sidebar cross-Space
  drag target), `GetWindowForWebContents`/`GetLocalSpaceForWebContents`
  (WebUI callers that only hold a WebContents).
  `BrowserView::IsRegisteredLocalSpaceWindow` now uses the window's own Space,
  so a second window of a local-Space profile is not a local-Space window for
  the cross-Space tab drag target.
- **Lease registry and input gate**: already keyed by Space id and resolving
  through `SpaceRegistry::GetSpaceForBrowserWindow`, so they become per-window
  automatically now that the registry assigns per-window ids; every Space
  window gets its own `SpaceInputEventHandler` (canonical binding instead of a
  child-window handler).
- **Native bindings (cloud pairing)**: `BindProductSpaceForWindow` resolves
  the window's own Space; `ApplyProductControlLease` finds the binding by
  *product Space id + profile ref* instead of by profile, so a lease lands on
  exactly the paired window's Space. Product Space ids stay unique per native
  instance; the old "one binding per profile_ref" restriction is gone because
  several Spaces of one profile legitimately share the profile. The
  `chrome://cloud-chrome-remote` handler resolves its Space from its own
  window (`GetLocalSpaceForWebContents`), pairs/reattaches through
  `BindProductSpaceForWindow`, and tears down with the new
  `ClearProductControlLeaseForLocalSpace(paired_local_space_id_)` so another
  Space window of the profile keeps its lease. The persisted bindings loader
  now accepts `window-` ids in Local State alongside `local-`.
- **Command bar**: `SpaceCommandBarEnvironment::GetCurrentSpaceId` already
  resolved `GetSpaceForBrowserWindow(window)`; with per-window ids every Space
  window of a profile now has its own current Space, lease facts, Move/All
  Spaces scope and bar (previously the second window inherited the profile's
  single Space). Sidebar snapshot entries for window-scoped Spaces fall back to
  the switcher's session name for display (catalog names stay for `local-`).
- **Status page (QA-04)**: `ComputeActiveSpace` reports the window's own Space
  (`GetSpaceForWindow`); `registered` means the window owns a registered Space.
- **Tab transfer**: unchanged mechanics — same-profile drops move the tab via
  the drag target and cross-profile drops go through the already
  window-keyed `SpaceWindowSwitcher::TransferTabToSpace`; the drag *target*
  predicate (`IsRegisteredLocalSpaceWindow`) is now per-window.
- `SpaceBrowserService::ActivateSpace` only reopens the isolated profile for
  `local-` Spaces; a window-scoped Space has no profile to reopen (its binding
  is gone once its window closes).

### 3. Session persistence of the per-window Space id

- When a window becomes (or re-binds as) a Space window, the registry writes
  its Space id into the window's session extra data under
  `kCloudChromeSpaceWindowIdKey = "cloud_chrome_space_window_id"`
  (`SessionService::AddWindowExtraData`), next to the existing per-Space
  sidebar width/collapsed keys.
- Restore paths feed it back as `BrowserWindowCreateParams::space_window_id`:
  `session_restore.cc` (`CreateRestoredBrowser`) and
  `browser_live_tab_context.cc` (session/tab-restore window creation) read the
  key from the saved window extra data; `GetExtraDataForWindow` (the
  recently-closed window path) records it; `Clone()` copies it. The registry's
  restore branch (§1 step 2) binds the recreated window to the same id.
- `chrome/browser/cloud_chrome/BUILD.gn`: `spaces` gains
  `//chrome/browser/sessions` and `//chrome/browser/ui:browser_init_state`.

### 4. Contracts

`packages/contracts` untouched — the Space id wire format was already opaque;
no field was needed.

## Tests

- `space_layout_browsertest.cc` (SpaceLayoutBrowserTest):
  - `EverySpaceWindowOwnsItsSpaceId` — a local Space plus a second Space
    window in the same profile: two distinct ids (`local-…` vs `window-…`),
    both listed by `GetSpaceIdsForProfile`, profile-level lookup still the
    catalog Space, only the first is a local Space.
  - `AgentLeaseGatesOnlyItsOwnWindowsSpace` — agent lease + product binding on
    the local Space's window: `SpaceInputGate` blocks human input only there,
    `ShouldKeepSpaceLive`/`IsKeptLive` apply only to the hidden leased window,
    and the chrome://cloud-chrome-status "Active Space" inputs report the
    agent lease for the leased window and none for the sibling window.
  - `CloudBindingsAndLeasesStayPerWindow` — both windows pair to independent
    product Spaces, product ids cannot be re-claimed, leases land on their own
    Space (`agent` on one, `human` on the other), a stale runtime generation is
    rejected, and `ClearProductControlLeaseForLocalSpace` clears one window's
    lease without touching the other's.
  - `RestoredSpaceIdBindsTheWindow` — a window created with the restore-provided
    id (the session extra data path) binds to that exact id, and closing it
    drops the window-scoped binding.
- `command_bar_browsertest.cc`:
  - `SecondWindowInAProfileGetsItsOwnBarSpace` — the second window resolves its
    own Space id, differs from the local Space's, and its command bar opens
    (registered Space window) instead of falling back to a stock new tab.
- Updated for the new model (same suites, expectations changed from
  profile-keyed to window-keyed):
  - `space_profile_manager_browsertest.cc`: `AllocatesStable…` now asserts a
    profile can own several Spaces + `GetSpaceIdsForProfile`;
    `AdoptsProfileWindowsWithoutChangingCanonicalSelection` renamed to
    `AdoptsPreexistingWindowAndScopesLaterWindowsToTheirOwnSpaces` — the
    pre-binding window stays a secondary window of the existing Space, later
    windows get their own ids/input handlers, the lease gates only the Space
    it was applied to, and a closed window-scoped Space disappears from the
    registry while profile destruction still clears the local Space binding.
  - `space_sidebar_browsertest.cc`: the macOS input test now expects the
    same-profile second window to have its own Space id and handler and to
    accept human input while the owner Space is agent-held; the cross-Space
    drop test resolves the source Space per window.
  - `space_layout_browsertest.cc`: `AgentLeaseKeepsLocalSpaceLive` uses
    `GetLocalSpaceForWindow`.

## Commands and results

Build (exit 0, "Build Succeeded"):

```
cd /data/code/cloud-chromium/deps/chromium &&
third_party/siso/cipd/siso ninja -C out/WP07-R1-Coherent chrome browser_tests
```

New/changed tests (exit 0, "SUCCESS: all tests passed.", 12/12, 356 s):

```
cd /data/code/cloud-chromium/deps/chromium && xvfb-run -a -s "-screen 0 1400x900x24" \
out/WP07-R1-Coherent/browser_tests --no-sandbox \
--gtest_filter="SpaceProfileManagerBrowserTest.*:SpaceLayoutBrowserTest.EverySpaceWindowOwnsItsSpaceId:SpaceLayoutBrowserTest.AgentLeaseGatesOnlyItsOwnWindowsSpace:SpaceLayoutBrowserTest.CloudBindingsAndLeasesStayPerWindow:SpaceLayoutBrowserTest.RestoredSpaceIdBindsTheWindow:CommandBarBrowserTest.SecondWindowInAProfileGetsItsOwnBarSpace" \
--test-launcher-jobs=1 --test-launcher-retry-limit=0
```

Guard + adjacent suites required by the item (exit 0, "SUCCESS: all tests
passed.", 88/88, 1805 s): `SpaceLayout*` (incl.
`SpaceLayoutLabsOffBrowserTest.WindowIsStock`), `SpaceRestore*`, `CommandBar*`,
`CloudStatus*`, `CloudChromiumProductName*`, `SpaceProfile*`, `SpaceInput*`,
`SpaceSidebar*`, `DevToolsActionExecutor*`, `NativePageRuntime*`,
`SnapshotRefs*`:

```
... --gtest_filter="SpaceLayout*:SpaceRestore*:CommandBar*:CloudStatus*:CloudChromiumProductName*:SpaceProfile*:SpaceInput*:SpaceSidebar*:DevToolsActionExecutor*:NativePageRuntime*:SnapshotRefs*" \
--test-launcher-jobs=1 --test-launcher-retry-limit=0
```

Patch regeneration and apply check (exit 0, "PATCH APPLIES CLEANLY"; the
`unable to normalize alternate object path` lines are a pre-existing stale
alternates warning):

```
cd /data/code/cloud-chromium &&
bash scripts/chromium/macos-source-patch.sh > .qa-tmp/qa.patch &&
mv .qa-tmp/qa.patch scripts/chromium/macos-source.patch &&
cd deps/chromium && rm -f /data/code/cloud-chromium/.qa-tmp/qa.index &&
GIT_INDEX_FILE=/data/code/cloud-chromium/.qa-tmp/qa.index git read-tree f1f1c8b &&
GIT_INDEX_FILE=/data/code/cloud-chromium/.qa-tmp/qa.index git apply --cached --check \
  /data/code/cloud-chromium/scripts/chromium/macos-source.patch
```

Expected vs actual: every run matched its expectation (no failures).

Note on the standalone `cloud_chrome_unit_tests` binary: it does not link in
this checkout, before and after this item (the link closure is missing symbols
already referenced by unchanged code, e.g.
`ProfileManager::CreateProfileAsync` from `space_profile_manager.cc`,
`browser_shutdown::HasShutdownStarted` from `space_window_switcher.cc` and
`IdentityManagerFactory::GetForProfile` from an unrelated tab helper; this
item's only new reference, `BrowserCollection::FindBrowserWithTab`, lives in
the same already-unresolvable closure). The unit-tested code paths this item
touches are covered by `cloud_chrome_status_unittests` (built here, 16/16) and
the browser suites above.

## What still resolves by profile, and why

- `SpaceRegistry::GetSpaceForProfile` / `SpaceBrowserService::
  GetLocalSpaceForProfile` remain the *profile-level* lookups (first Space of
  the profile): profile restore (`RestoreLocalSpaceProfiles`), catalog
  membership checks (`CreateLocalSpace`/`RemoveLocalSpace` keep-alives,
  persisted binding validation) and the legacy `BindProductSpaceForProfile`
  pairing used by the `NativePageRuntime` tests. Anything Space-scoped uses the
  window.
- Non-Space windows of a Space profile (popups, app/devtools windows) still
  attach as secondary windows of the profile's first Space. Keeping them
  attached preserves agent page discovery in popups and their input handling
  without inventing Space identities for windows that are not Spaces; the spec
  only requires Spaces (windows) to be keyed.
- `ClearProductControlLease(profile)` still clears every paired Space of the
  profile; it is a profile-level teardown helper. The per-window remote page
  now uses `ClearProductControlLeaseForLocalSpace`, so normal teardown is
  per-window.
- `SpaceProfileManager` still keys an on-disk profile per *catalog* Space id:
  per the spec, local Spaces keep their isolated profiles; a profile's extra
  windows share that profile by design (they are Spaces in the same profile).
- The persisted bindings loader validates `localSpaceId` against the catalog
  only for `local-` ids; `window-` ids are accepted so a paired second window
  can reattach after a restart.

## Unverified

- macOS: the `SpaceInputEventHandlerMac` path compiles but did not run (the
  updated `MacAgentInputGateIsScopedToPageAndSpaceWindows` expectations are
  compile-checked only); macOS window swap/Dock/⌘` behaviour with per-window
  Spaces is Linux-unverified. No macOS acceptance is claimed.
- End-to-end restart persistence of window-scoped ids: in this build only the
  shell profile is session-restored at startup, and the shell profile
  intentionally has no registry Spaces, so no Linux restart run exercises
  `window-` id restore end-to-end. The mechanism is covered on Linux by
  `RestoredSpaceIdBindsTheWindow` (the create-params branch) and the session
  extra-data plumbing (save via `AddWindowExtraData`, read back in
  `CreateRestoredBrowser`/`BrowserLiveTabContext`, recorded in
  `GetExtraDataForWindow`); a real quit-and-relaunch with restored local-Space
  windows remains UNVERIFIED.
- The `space_profile_manager` restart pair
  (`PRE_PreservesIndependentOriginStorageAcrossBrowserRestart`) still binds
  profile-per-Space catalog ids, not per-window ids; unmodified semantics
  documented above.
