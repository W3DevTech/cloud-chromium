# WP-02 — Native Space/profile/window assignment

Parent: [M02](../modules/02-spaces.md). Native files below are inside the **future** `deps/chromium` checkout. Source evidence uses W3Dev pin `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`; checkout/setup remains deferred.

## Existing source → new adapter

| Existing source / symbol | New code assignment |
| --- | --- |
| `chrome/browser/profiles/profile_manager.h`: `CreateProfileAsync`, `GetProfileByPath`, `GenerateNextProfileDirectoryPath` | `chrome/browser/cloud_chrome/spaces/space_profile_manager.*`: allocate/reopen profile per Space on UI thread; handle async failure/shutdown |
| `chrome/browser/ui/browser_window/public/create_browser_window.h`: `BrowserWindowCreateParams`, `CreateBrowserWindow` | `spaces/space_browser_controller.*`: create a window using the resolved profile and wait for initialization callback before tab work |
| `.../browser_window_interface.h`: `GetProfile` | `spaces/space_registry.*`: bind immutable product Space ID to profile/window; avoid adding another BrowserWindowInterface Type |
| `.../global_browser_collection.h`, `profile_browser_collection.h` | Observe window close/activation per profile; invalidate runtime bindings without deleting persistent Space identity |
| `chrome/browser/ui/tabs/tab_strip_model.h`: `AppendWebContents`, `GetWebContentsAt`, owning `profile()` | `spaces/space_tab_registry.*`: attach page IDs and creator provenance; reject a target from a different BrowserContext |
| `content/public/browser/navigation_controller.h`: `LoadURLWithParams` | Reopen cross-Space transfers under the destination profile; never detach/insert a tab to bypass profile isolation |

## Window architecture gate

The [pinned BrowserWindowInterface contract](https://github.com/W3Dev/chromium/blob/f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1/chrome/browser/ui/browser_window/public/browser_window_interface.h#L83) says desktop windows have one profile and their tabs share it. A stock tab strip cannot become a mixed-profile Space container just by attaching metadata.

First native proof: separate profile-bound windows with a product Space switcher/controller; both remain independently usable. Before visual acceptance, resolve D6: is one physical OS window required? If yes, assign a separate shell-hosting spike to replace the active profile-bound content host or compose isolated window surfaces, including omnibox/history/permission routing. Do not claim a multi-window prototype satisfies a single-window requirement.

Product Spaces are not macOS Mission Control Spaces. Do not use imagined `NSSpace` APIs or OS desktop placement as a session boundary.

## Control and lifecycle changes

- `spaces/space_control_lease.*` implements WP-01 ownership above native action adapters. State keyed by Space, never a process-global agent mode.
- `spaces/space_input_gate.*` resolves physical input to the owning Space/view; human input in A remains enabled while B is agent-controlled. Agent input targets B's widget directly rather than global mouse/keyboard focus.
- `chrome/browser/ui/views/cloud_chrome/space_switcher.*` and sibling `space_control_indicator.*` expose owner, location, takeover, pending acknowledgment and disconnected state. They call services rather than owning authority; do not put browser-dependent controllers in generic top-level `ui/views`.
- On tab detach/close, increment target generation and cancel dependent actions; on profile shutdown, invalidate weak references before releasing service state. Restore URL checkpoints but never restore active controller grants after browser restart.
- A central product registry tracks all Spaces; profile-scoped helpers live only as long as their Profile. Avoid writing product account tokens into website Preferences.

## GN and tests

Add proposed `chrome/browser/cloud_chrome/BUILD.gn` source sets (`spaces`, `automation`, `remote`, `test_support`) and a feature flag. Integrate through existing browser/UI aggregation without creating a circular dependency with profile/window targets; actual labels must pass `gn check` after checkout.

Reference existing tests: `profile_manager_browsertest.cc`, `profile_browser_collection_browsertest.cc`, `create_browser_window_browsertest.cc`, `tab_strip_model_browsertest.cc`; locate their exact target with `gn refs` rather than guessing executable names.

New `space_profile_manager_browsertest.cc`, `space_control_interactive_uitest.cc`, `space_lifecycle_browsertest.cc`: same-site Account A/B isolation, async creation failure, close mid-action, restore without stale authority, physical A input during B automation and attempted cross-profile insertion. These cover S1–S4 and UI-thread/lifetime risks beyond TypeScript fixtures.
