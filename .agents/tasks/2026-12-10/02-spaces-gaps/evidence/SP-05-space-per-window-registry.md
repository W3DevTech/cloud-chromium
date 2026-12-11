# SP-05 Key Spaces by window, not by profile

Date: 2026-12-10 (commands ran 2026-12-11 UTC; this update is the
review-findings pass over commit `271997b`)
Platform: Linux x86_64 (container, root, Xvfb `1400x900x24`), Chromium debug
component build `out/WP07-R1-Coherent`.
Revision: outer `main` at
`0c12e1209daf3c2c7ec7eb82e66dbf0230bce6fe`; the `deps/chromium` gitlink is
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
     re-attaches. **(Review fix, finding 6)** a restore-provided id may only
     *mint* a Space when it is a `window-` id; a stale `local-` id without a
     registry binding (for example a removed local Space) is ignored and the
     window falls through to the normal assignment, so a durable-looking
     binding with no catalog entry can no longer be created.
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
     secondary windows of the profile: **(Review fix, finding 5)** of the
     *opener's* Space when it can be resolved
     (`OpenerSpaceIdForWindow`: the active tab's
     `GetFirstWebContentsInLiveOriginalOpenerChain` →
     `GlobalBrowserCollection::FindBrowserWithTab` → that window's Space),
     otherwise the profile's first Space (stable id order) as before — never
     an arbitrary map-order Space.
- `OnBrowserDidClose` drops a window-scoped Space when its window closes:
  the binding is erased and the lease registry tombstones it
  (`ClearForProfileShutdown`) so a late authoritative snapshot cannot revive a
  dead window's lease. **(Review fix, finding 5)** before the binding is
  erased its child windows are re-resolved explicitly (`OnBrowserCreated`
  re-runs the full window resolution per child): a popup rejoins its opener's
  Space or the profile's first remaining Space, a Space-layout window gets a
  fresh window-scoped Space; with no Space left in the profile a child is
  detached cleanly (its input handler and close subscription are destroyed
  with the binding, nothing dangles). `local-` Spaces keep their
  identity/profile when their window closes, as before.

### 2. Every caller updated from profile keying to window keying

- `SpaceBrowserService::ShouldKeepSpaceLive(window)` resolves the window's own
  Space instead of the profile's Space, so a lease on one window does not keep
  a sibling window of the same profile alive.
  **(Review fix, finding 2)** it now resolves `GetSpaceForWindow(window)` —
  any registered Space, not only a durable `local-` one — so a paired or
  agent-leased `window-<uuid>` Space keeps rendering while hidden exactly like
  a local Space; previously every window-scoped Space stopped rendering when
  hidden even with a binding or an agent lease (the stale-frame problem the
  keep-live policy exists to prevent).
- New `SpaceBrowserService` accessors: `GetSpaceForWindow(window)` (any
  registered Space, used by the status page and keep-live),
  `GetLocalSpaceForWindow(window)` (persisted `local-` Space, used by the
  sidebar cross-Space drag target), `GetWindowForWebContents`/
  `GetSpaceForWebContents` (WebUI callers that only hold a WebContents).
  **(Review fix, finding 2)** `GetLocalSpaceForWebContents` became
  `GetSpaceForWebContents`: it resolves the hosting window's Space whatever
  its kind, so the `chrome://cloud-chrome-remote` page can pair, reattach,
  poll control and tear down a `window-` Space from the UI (all eight call
  sites in `cloud_chrome_login_handler.cc`: `ValidateCurrentHumanLease`,
  `CreateAndPairNativeSpace`, `ReattachNativeSpace`, `OnReattachBindResponse`,
  `PairNativeSpace`, `OnPairSpaceList`, `OnNativeControlPoll`,
  `EnsureNativePageRuntime`). Previously only the C++ API
  `BindProductSpaceForWindow` could touch a `window-` Space.
- **Lease registry and input gate**: keyed by Space id and resolving through
  `SpaceRegistry::GetSpaceForBrowserWindow`, so they are per-window now that
  the registry assigns per-window ids; every Space window gets its own
  `SpaceInputEventHandler` (canonical binding instead of a child-window
  handler).
- **Native bindings (cloud pairing)**: `BindProductSpaceForWindow` resolves
  the window's own Space; `ApplyProductControlLease` finds the binding by
  *product Space id + profile ref* instead of by profile, so a lease lands on
  exactly the paired window's Space. Product Space ids stay unique per native
  instance. The persisted bindings loader now accepts `window-` ids in Local
  State alongside `local-`, and **(Review fix, finding 1)** its collision rule
  matches the runtime rule exactly: it collides only on `product_space_id`.
  The old extra `profile_ref` collision dropped the second binding of a
  profile on the next launch (a `local-` and a `window-` binding of the same
  profile are both persisted), so the per-window cloud binding did not survive
  a restart.
- **(Review fix, finding 4)** the service observes
  `SpaceRegistry::RegisterOnChanged` (`OnRegistryChanged`, subscribed in the
  constructor): it keeps a snapshot of the registry's Space ids and, when a
  **non-local** Space id leaves the registry (its window closed and the
  binding was erased), drops the dead `window-<id>` entry from
  `native_bindings_` and `native_command_consumers_` and re-persists Local
  State. Previously the stale entry kept its product Space id claimed
  (`BindProductSpaceForWindow` rejected that id for every other Space until
  Local State was cleaned) and the persisted list grew with every paired
  window. Bindings loaded at startup for Spaces that have no window *yet* are
  never pruned (the snapshot only ever prunes ids it has seen registered), so
  a paired `window-` Space can still reattach after a restart.
- **Command bar**: `SpaceCommandBarEnvironment::GetCurrentSpaceId` already
  resolved `GetSpaceForBrowserWindow(window)`; with per-window ids every Space
  window of a profile now has its own current Space, lease facts, Move/All
  Spaces scope and bar. Sidebar snapshot entries for window-scoped Spaces fall
  back to the switcher's session name for display (catalog names stay for
  `local-`).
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
  `browser_live_tab_context.cc` (`GetExtraDataForWindow` save side and the
  window-restore `Create` reader for session/tab restore) read the key from
  the saved window extra data; `Clone()` copies it. The registry's restore
  branch (§1 step 2) binds the recreated window to the same id.
- `chrome/browser/cloud_chrome/BUILD.gn`: `spaces` gains
  `//chrome/browser/sessions` and `//chrome/browser/ui:browser_init_state`.

### 4. Contracts

`packages/contracts` untouched — the Space id wire format was already opaque;
no field was needed.

## Review findings on commit `271997b` and how each was addressed

1. **Persisted bindings loader still rejects two bindings of one profile**
   — fixed: `LoadNativeSpaceBindings` collides only on `product_space_id`
   (`space_browser_service.cc`), matching `BindProductSpaceForWindow`;
   `PersistedBindingsReloadTwoSpacesOfOneProfile` persists a `local-` and a
   `window-` binding of one profile and reloads both through a fresh
   `SpaceBrowserService` (the restart path).
2. **Window-scoped Spaces get no keep-live and cannot be paired from the UI**
   — fixed: `ShouldKeepSpaceLive` uses `GetSpaceForWindow`; the remote
   handler uses `GetSpaceForWebContents` everywhere
   (`GetLocalSpaceForWebContents` removed).
   `WindowScopedSpaceKeepsLiveAndGatesItsOwnWindow` covers the keep-live gap
   (binding alone, then binding + agent lease, hidden, sibling window asleep).
   The end-to-end UI pairing of a `window-` Space on
   chrome://cloud-chrome-remote needs a signed-in product server and stays
   UNVERIFIED (see below); the resolution change itself is what unblocks it.
3. **Tests do not cover the window-scoped Space** — added:
   `WindowScopedSpaceKeepsLiveAndGatesItsOwnWindow` (leased + bound hidden
   `window-` Space kept live),
   `PersistedBindingsReloadTwoSpacesOfOneProfile` (persisted-binding reload),
   `RestoredWindowExtraDataRoundTrip` (save payload `GetExtraDataForWindow`
   -> window destroyed -> `BrowserLiveTabContext::Create` from exactly that
   extra data rebinds the same id; this is the restore-side read the session
   and tab restore share), `NonSpaceWindowJoinsAProfileSpace` (deterministic
   child attach) and `StaleRestoredLocalIdDoesNotCreateASpace` (finding 6);
   `CloudBindingsAndLeasesStayPerWindow` now also closes the `window-` window
   and asserts the binding prune and the freed product id (finding 4).
4. **Native binding state is never cleaned when a window-scoped Space dies**
   — fixed: `SpaceBrowserService::OnRegistryChanged` prunes
   `native_bindings_`/`native_command_consumers_` for window-scoped ids that
   left the registry and re-persists Local State (see §2). Covered by the
   extended `CloudBindingsAndLeasesStayPerWindow`.
5. **Non-Space windows attach to an arbitrary "first" Space** — fixed:
   opener's Space first (`OpenerSpaceIdForWindow`), otherwise the profile's
   first Space in stable id order (deterministic, `local-` sorts before
   `window-`); children are re-resolved explicitly when their window-scoped
   Space dies (§1 step 5). Covered by `NonSpaceWindowJoinsAProfileSpace`
   (deterministic attach + clean detach on close). A *real* opener-driven
   popup (window.open with popup features) is not produced by this fork's
   window model in a testable way (page-created windows are same-window tabs
   here), so the opener branch itself has no dedicated runtime test.
6. **A restored `local-` id can create a Space with no catalog entry** —
   fixed: the restore branch only mints a Space for `window-` ids; a
   `local-` id requires an existing registry binding (which only the durable
   catalog path creates). Covered by `StaleRestoredLocalIdDoesNotCreateASpace`.

Labs off: unchanged from the first pass — `OnBrowserCreated` returns unless
the profile already has a Space, `IsSpaceWindowCandidate` checks
`IsSpaceLayoutEnabled`, session extra data is only written for windows the
registry knows, and the ungated restore-side reads of
`kCloudChromeSpaceWindowIdKey` are ignored unless the layout is on. No
Labs-off regression was found; `SpaceLayoutLabsOffBrowserTest.*` stays green.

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
    rejected, `ClearProductControlLeaseForLocalSpace` clears one window's
    lease without touching the other's, **and (review pass) closing the
    `window-` window drops its binding, keeps the local Space's, and frees
    its product Space id for a new window**.
  - `RestoredSpaceIdBindsTheWindow` — a window created with the restore-provided
    id (the session extra data path) binds to that exact id, and closing it
    drops the window-scoped binding.
  - `WindowScopedSpaceKeepsLiveAndGatesItsOwnWindow` (new, review pass) — a
    hidden `window-` Space is not kept live unpaired; pairing alone keeps it
    rendering (capturer count, `document.visibilityState`); an agent lease on
    it gates input only in its own window; clearing the lease keeps it live
    through the binding; the sibling window stays human-controlled and asleep.
  - `PersistedBindingsReloadTwoSpacesOfOneProfile` (new, review pass) — a
    `local-` and a `window-` binding of one profile both survive a reload
    through a fresh `SpaceBrowserService` (`InitializeProfiles` ->
    `LoadNativeSpaceBindings`), each with its own product Space id.
  - `RestoredWindowExtraDataRoundTrip` (new, review pass) — the live window
    saves its id in `GetExtraDataForWindow`; after the window (and its
    window-scoped Space) is closed, `BrowserLiveTabContext::Create` from
    exactly that extra data rebinds the same Space id.
  - `NonSpaceWindowJoinsAProfileSpace` (new, review pass) — a popup window of
    a Space profile joins exactly the profile's first Space (deterministic)
    and is detached cleanly on close.
  - `StaleRestoredLocalIdDoesNotCreateASpace` (new, review pass) — a window
    restored with a stale `local-` id becomes a fresh `window-` Space; the
    stale id never registers.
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

Review-pass new/changed tests (exit 0, "SUCCESS: all tests passed.", 7/7,
175 s):

```
cd /data/code/cloud-chromium/deps/chromium && xvfb-run -a -s "-screen 0 1400x900x24" \
out/WP07-R1-Coherent/browser_tests --no-sandbox \
--gtest_filter="SpaceLayoutBrowserTest.WindowScopedSpaceKeepsLiveAndGatesItsOwnWindow:SpaceLayoutBrowserTest.PersistedBindingsReloadTwoSpacesOfOneProfile:SpaceLayoutBrowserTest.RestoredWindowExtraDataRoundTrip:SpaceLayoutBrowserTest.NonSpaceWindowJoinsAProfileSpace:SpaceLayoutBrowserTest.StaleRestoredLocalIdDoesNotCreateASpace:SpaceLayoutBrowserTest.CloudBindingsAndLeasesStayPerWindow:SpaceLayoutBrowserTest.RestoredSpaceIdBindsTheWindow" \
--test-launcher-jobs=1 --test-launcher-retry-limit=0
```

Guard + adjacent suites required by the item (exit 0, "SUCCESS: all tests
passed.", 99/99, 2080 s): `SpaceLayout*` (incl.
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
- `SpaceBrowserService::GetLocalSpaceForWindow` remains a *local-Space-only*
  window lookup, used by `BrowserView::IsRegisteredLocalSpaceWindow` (the
  cross-Space tab drag target): only a durable catalog Space offers a
  same-profile cross-Space drop, a `window-` Space does not.
- Non-Space windows of a Space profile (popups, app/devtools windows) attach
  as secondary windows: of their opener's Space when it can be resolved,
  otherwise of the profile's first Space in stable id order (deterministic).
  Keeping them attached preserves agent page discovery in popups and their
  input handling without inventing Space identities for windows that are not
  Spaces; the spec only requires Spaces (windows) to be keyed. When the
  window-scoped Space that owns them closes, they are re-resolved explicitly
  (§1 step 5) instead of being dropped silently.
- `ClearProductControlLease(profile)` still clears every paired Space of the
  profile; it is a profile-level teardown helper. The per-window remote page
  uses `ClearProductControlLeaseForLocalSpace`, so normal teardown is
  per-window.
- `SpaceProfileManager` still keys an on-disk profile per *catalog* Space id:
  per the spec, local Spaces keep their isolated profiles; a profile's extra
  windows share that profile by design (they are Spaces in the same profile).
- The persisted bindings loader validates `localSpaceId` against the catalog
  only for `local-` ids; `window-` ids are accepted so a paired second window
  can reattach after a restart. Startup loading never prunes such a binding
  (pruning only fires for ids the service has seen registered in this run),
  so the reattach window is not closed by the finding-4 cleanup.
- `BindProductSpaceForProfile` (the legacy profile-level pairing) still binds
  the profile's first Space; per-window pairing is
  `BindProductSpaceForWindow`.

## Unverified

- macOS: the `SpaceInputEventHandlerMac` path compiles but did not run (the
  updated `MacAgentInputGateIsScopedToPageAndSpaceWindows` expectations are
  compile-checked only); macOS window swap/Dock/⌘` behaviour with per-window
  Spaces is Linux-unverified. No macOS acceptance is claimed.
- End-to-end restart persistence of window-scoped ids: in this build only the
  shell profile is session-restored at startup, and the shell profile
  intentionally has no registry Spaces, so no Linux restart run exercises
  `window-` id restore end-to-end. The mechanism is covered on Linux by
  `RestoredSpaceIdBindsTheWindow` (the create-params branch) and
  `RestoredWindowExtraDataRoundTrip` (the extra-data save payload -> restore
  reader round trip); a real quit-and-relaunch with restored local-Space
  windows remains UNVERIFIED.
- The end-to-end `chrome://cloud-chrome-remote` UI pairing/reattach of a
  `window-` Space (finding 2's UI half) needs a signed-in product server
  session and is UNVERIFIED here; the resolution change
  (`GetSpaceForWebContents`) that unblocks it is covered indirectly by the
  `NativePageRuntime*` suite (which exercises the handler with a `local-`
  Space) plus the per-window pairing tests above.
- The opener-resolution branch of `OpenerSpaceIdForWindow` has no dedicated
  runtime test: page-created windows in this fork's window model are
  same-window tabs, so no testable popup-with-opener browser window exists;
  the deterministic fallback and the explicit child re-resolution are covered
  by `NonSpaceWindowJoinsAProfileSpace` and the registry close path.
- The `space_profile_manager` restart pair
  (`PRE_PreservesIndependentOriginStorageAcrossBrowserRestart`) still binds
  profile-per-Space catalog ids, not per-window ids; unmodified semantics
  documented above.
