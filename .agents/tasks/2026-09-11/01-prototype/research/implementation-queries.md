# Implementation research and corrections — 2026-09-11

This pass used Luna subagents and the connected gh-helper `ask_question` on `chromium/chromium`, followed by selected raw-header checks at W3Dev SHA `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`. Queries requested code assignments and test/GN seams, not implementation execution.

## Query subjects → accepted findings

| Query | Source leads | How used |
| --- | --- | --- |
| Profiles, windows and Space lifecycle | ProfileManager, BrowserWindowInterface, CreateBrowserWindow, profile/global collections | WP-02 profile/window adapters and native tests |
| Actor cancellation and observation | ActorKeyedService, ActorTask, Glic action/lifecycle tests, DevToolsAgentHost | WP-03 optional Actor reuse spike and callback/ownership design |
| Tab capture, input and remote surface | RenderWidgetHostView, tab_desktop_media_list, InputInjectorImpl, remoting peer sessions | WP-07 continuous capture plus custom viewer/transport/input assignments |
| Root cross-check of profile/capture/DevTools seams | [gh-helper answer](https://deepwiki.com/search/planning-code-assignments-for_d0daf404-4ce5-4199-924b-847e14bb38dc) | Treated as incomplete leads; direct headers corrected omissions/confusion |
| `W3Mirror/w3dev-core` native auth capability | gh-helper returned Repository not found | Inspected local auth-code/routes/schema instead; WP-05 conditional gap map |
| Sidebar/vertical tabs and profile boundary | [gh-helper answer](https://deepwiki.com/search/current-chromium-has-verticals_25943568-8650-4b5a-8a54-1e656151ba18), followed by pinned source checks | WP-10 extends vertical tabs rather than auxiliary SidePanel |

## Direct checks that changed the plan

- [BrowserWindowInterface](https://github.com/W3Dev/chromium/blob/f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1/chrome/browser/ui/browser_window/public/browser_window_interface.h#L83): one Profile/BrowserContext per desktop window, same for contained tabs. Therefore mixed-profile stock-tab-strip assumptions are invalid; D6 and a shell integration gate are explicit.
- [RenderWidgetHostView](https://github.com/W3Dev/chromium/blob/f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1/content/public/browser/render_widget_host_view.h#L224): `CopyFromSurface` is one-off capture; `CreateVideoCapturer` supplies continuous frames. The worker needs transport/encoding/backpressure and a custom viewer beyond this primitive.
- [WebContents](https://github.com/W3Dev/chromium/blob/f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1/content/public/browser/web_contents.h#L640): AX snapshot has explicit frame policy, mode, node bound and timeout. The in-browser snapshot variant requires accessibility already enabled.
- [ActorTask](https://github.com/W3Dev/chromium/blob/f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1/chrome/browser/actor/actor_task.h#L217): Pause may cancel existing action; Resume requires updated browser state; CancelOngoingActions exists. Reuse still requires a build/dependency proof, not assumed Google integration.
- [VerticalTabStripRegionView](https://github.com/W3Dev/chromium/blob/f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1/chrome/browser/ui/views/frame/vertical_tab_strip_region_view.h), [controller](https://github.com/W3Dev/chromium/blob/f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1/chrome/browser/ui/tabs/vertical_tab_strip_state_controller.h), [preferences](https://github.com/W3Dev/chromium/blob/f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1/chrome/browser/ui/tabs/tab_strip_prefs.cc): sidebar infrastructure already exists at the fork pin; enabled preference defaults false, so primary navigation needs a product default plus UI integration/tests.

## Rejected/unproven helper inferences

Some answers used current upstream snippets without proving the requested revision. One confused product Spaces with macOS desktops and suggested an OS Space API; that is not our design. Some omitted AX/video capture entirely, and DevTools command/client message directions were ambiguous. No helper answer is treated as a ready-made patch or a stable API guarantee.

The assignment docs label newly proposed files and methods. Native compile/link compatibility, exact final GN aggregation labels, auth issuer support, cloud provider, remote viewer choice and one-window shell behavior remain explicit verification gates. This is a code-grounded implementation plan, not a claim that those integrations already work.
