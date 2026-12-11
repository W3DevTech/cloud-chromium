# SP-05 review (commit 271997b)

Reviewed: space_registry.cc, space_browser_service.cc, session/restore plumbing, cloud_chrome_login_handler.cc call sites, and the new browser tests. Tests were not re-run.

## 1. important - Persisted bindings loader still rejects two bindings of one profile
- File: chrome/browser/cloud_chrome/spaces/space_browser_service.cc:~262-272 (`RegisterLocalStatePrefs` collision loop).
- The loop still treats `existing.profile_ref == binding.profile_ref` as a collision. SP-05 deliberately allows several bound Spaces per profile (`BindProductSpaceForWindow` comment: "profile_ref is no longer unique"), and the loader now accepts `window-` ids so "a paired second window can reattach after a restart".
- The two rules contradict each other. A `local-` binding and a `window-` binding of the same profile are both persisted. On the next launch the second one loaded is dropped as a "collision", so the per-window cloud binding does not survive a restart. The evidence presents the `window-` loader acceptance as working.
- Fix: collide only on `product_space_id`, matching the runtime rule. Add a test that persists two bindings for one profile and reloads them.

## 2. important - Window-scoped (`window-`) Spaces get no keep-live and cannot be paired from the UI
- File: space_browser_service.cc:73-93 (`ShouldKeepSpaceLive`) and :571-579 (`GetLocalSpaceForWindow`). Also cloud_chrome_login_handler.cc:650, 1037, 1157, 1308, 1367, 1430, which use `GetLocalSpaceForWebContents`.
- `ShouldKeepSpaceLive` resolves through `GetLocalSpaceForWindow`, which returns nullopt unless the id starts with `local-` and has a catalog name. Every extra Space window that SP-05 creates (`window-<uuid>`) is therefore never kept live, even when it has a cloud binding or an agent lease.
- The item says "Leases/bindings for a Space apply only to that window" and "`ShouldKeepSpaceLive` also resolves by profile" should be fixed. For `window-` Spaces the gate (input) works, but a hidden agent-leased `window-` Space stops rendering. That is the stale-frame problem the keep-live policy exists to prevent.
- The chrome://cloud-chrome-remote handler resolves its Space only through `GetLocalSpaceForWebContents`, so it cannot pair, reattach or clear a `window-` Space. Only the C++ API `BindProductSpaceForWindow` works, which is what the tests use.
- The evidence does not list either gap under "What still resolves by profile" or "Unverified".
- Fix: use `GetSpaceForWindow` for keep-live and for the remote-handler pairing, or disclose the limitation and gate it in the UI.

## 3. important - Tests do not cover the window-scoped Space for the claimed behaviours
- File: spaces/space_layout_browsertest.cc:917-980 (`AgentLeaseGatesOnlyItsOwnWindowsSpace`), :986-1037 (`CloudBindingsAndLeasesStayPerWindow`).
- In `AgentLeaseGatesOnlyItsOwnWindowsSpace` the agent lease and the keep-live assertion are on the `local-` window. The `window-` Space is only the negative control, so keep-live for a leased `window-` Space (finding 2) is untested. The item requires "keep-live applies only to it" in two Space windows, either way round.
- `CloudBindingsAndLeasesStayPerWindow` never reloads persisted bindings, so finding 1 passes unnoticed. It never closes the `window-` window either, so finding 4 is invisible.
- `RestoredSpaceIdBindsTheWindow` (:1041) only exercises the `BrowserWindowCreateParams::space_window_id` path. Nothing tests the write side (`AddWindowExtraData`), `GetExtraDataForWindow`, or `CreateRestoredBrowser`. The evidence acknowledges that a real restart is unverified, but it says the plumbing is "covered".
- Fix: add tests with a leased and bound `window-` Space (hidden, kept live), a persisted-binding reload, and an extra-data round trip.

## 4. important - Native binding state is never cleaned when a window-scoped Space dies
- File: space_registry.cc:~246-262 (`OnBrowserDidClose` erases the binding and tombstones the lease). SpaceBrowserService never observes this, so `native_bindings_` and `native_command_consumers_` keep the dead `window-<id>` entry, and it is persisted to Local State.
- Consequences:
  - The stale entry keeps its `product_space_id` claimed. `BindProductSpaceForWindow` rejects that product id for any other Space ("One product Space is bound at most once") until Local State is cleaned.
  - `ClearProductControlLease(profile)` and `ApplyProductControlLease` can still match a binding whose Space no longer exists. That case is handled only by the later `registry_.GetProfile` check.
  - The persisted list grows with every paired window.
- Only `RemoveLocalSpace` erases bindings.
- Fix: erase the binding and its consumer when the registry drops a `window-` Space, or observe `RegisterOnChanged` and prune. Persist afterwards.

## 5. minor - Non-Space windows attach to an arbitrary "first" Space
- File: space_registry.cc:~331-338 (`OnBrowserCreated` fallback).
- Popup, devtools and app windows attach to the first binding in map order, which is lexicographic by id. With several `window-<uuid>` Spaces that is effectively random. A popup opened from window B can end up as a secondary window of window A's Space, so it takes that Space's input gating and lease.
- If that Space's window closes, its children are dropped (`bindings_.erase`). The popup then belongs to no Space and has no input handler.
- The evidence discloses the "first Space" attachment but not the random choice or the child loss.
- Fix: attach to the opener's Space when known, and re-home or detach children explicitly.

## 6. minor - A restored id with a `local-` prefix can create a Space with no catalog entry
- File: space_registry.cc:~290-296 (restored branch of `OnBrowserCreated`).
- `Find(*restored)` returning null calls `CreateWindowBinding` with whatever id came from session extra data. A stale `local-…` id (for example a removed local Space) creates a binding that `IsLocalSpaceId` treats as durable. It is not erased on close, but it has no catalog name or profile keep-alive.
- Fix: only accept `window-` ids in that branch, or require a catalog entry for `local-` ids.

## Labs off
No Labs-off regression found. `OnBrowserCreated` returns unless the profile already has a Space, and `IsSpaceWindowCandidate` checks `IsSpaceLayoutEnabled`. The session extra data is only written for windows the registry knows. The restore-side reads of `kCloudChromeSpaceWindowIdKey` are ungated but harmless, since the registry ignores the id unless the layout is on.

## Spec coverage summary
- Work 1 (stable id per window): done, with `window-<uuid>` ids persisted in session extra data.
- Work 2 (registry resolves window to space and profile to ids): done. Several callers are not updated for `window-` Spaces: keep-live and the remote page (finding 2).
- Work 3 (per-window leases and bindings): input gate and lease registry are per window. Persistence, cleanup, keep-live and UI pairing are not (findings 1, 2, 4).
- Work 4 (contracts): untouched, consistent with the evidence.
