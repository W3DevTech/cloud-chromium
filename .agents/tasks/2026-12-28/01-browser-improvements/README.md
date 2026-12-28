# Browser improvements from the December Ardia releases

Requested 2026-12-28. Owner is the main CloudChromium thread. The user asked for implementation of the roadmap discussed in the side chat. Track progress here with commits, tests and remaining gaps.

Use the [0.2.52 notes](https://ardia.dev/release-notes/0.2.52/), [0.2.53 notes](https://ardia.dev/release-notes/0.2.53/) and [December 27 nightly, 0.2.54-nightly.1](https://ardia.dev/release-notes/) as behavioral references. Implement with CloudChromium's existing Chromium, Spaces, command bar, machine and agent systems. The nightly features are experimental. Agent supervision and machine routing are CloudChromium extensions.

## Delivery order

Prioritize Link Peek, Split View, smart routing and agent-aware memory management. Start by checking existing coverage and reproducing relevant failures. When Chromium already meets an item, record the evidence and cover any fork-specific regression risk. Use the existing overlay and patch export workflow. Keep changes in focused commits on main, preserve unrelated work and follow the user's push and release instructions.

### 1. Reliability and resource management

- [ ] Restore the last usable session after a missing, locked or damaged session file. Exercise restart, upgrade and logout with recent pins, tab order, Spaces, window bindings and back/forward history. Preserve recoverable entries. Respect history deletion and private browsing. Never restore agent secrets or replay form submissions.
- [ ] Protect drafts, before-unload pages, form results, active transfers, calls, live connections, active agent tasks and pending approvals during cleanup and suspension. Under pressure, prefer expensive idle tabs and process them incrementally. Surface the reason for protection, high usage warnings and safe sleep or keep-active actions. Verify recovery after a task ends.
- [ ] Test two same-site tabs with one blocked by a dialog, and a slow extension in a separate profile. Verify other work remains responsive.
- [ ] Run Sway/Wayland regressions for sidebar clicks versus drags, touch and swipe navigation, tiling, focus, cross-window drops, splits and background agent rendering. Record what needs physical hardware.

### 2. Everyday browsing

- [ ] Offer opt-in reuse of matching open tabs in the same profile. Preserve explicit new-tab requests, private boundaries, query strings and fragments. Never switch into a hidden agent tab. Let users choose whether command-bar results favor open tabs.
- [ ] Add a compact command-bar mode with optional pinned suggestions before typing. Keep keyboard navigation and a clear way to open a fresh tab. Support recent-tab switching across Spaces with profile filtering and clear destination labels.
- [ ] Shift-click opens a temporary link preview. Escape dismisses it and restores focus. Allow promotion to a full tab or split without losing the source. Keep sidebar hover expansion independent.
- [ ] Alt+Shift-click opens a link beside the page. Support keyboard access, resizing, swapping, closing either pane and returning to a single page. Resolve existing shortcut conflicts per platform. Test both panes on Wayland.

### 3. Routing and agent supervision

- [ ] Provide ordered, editable domain rules for a Space, profile and optional paired machine. Include a rule preview, reorder, disable and remove. Test exact and subdomain matches, lookalike domains, conflicting rules, unavailable machines and revoked access. Document precedence with explicit user gestures, Peek and reuse.
- [ ] Make remote destinations clear before transfer. Use existing machine permissions and hosted sign-in consent. Send only the intended URL through the authorized path. Avoid silent fallback to another profile or machine. Keep private, privileged and agent-controlled navigation out of automatic routing.
- [ ] Let users deliberately observe an agent beside their own tab. Show task and control state with Take over, Hand back and Stop. Preserve input ownership, secure prompts and Vault redaction. Verify no focus stealing, no secret exposure to agent output and safe handling of disconnects.

### 4. Personalization and additional features

- [ ] Add profile or Space theme controls with live preview and reset, plus a configurable address-bar action for copy link, bookmark, find or supported system sharing. Check contrast and narrow windows.
- [ ] Provide full-page capture for user pages and a lightweight quick browser with an optional global shortcut. Respect compositor permissions and secure surfaces. Provide in-app access where global shortcuts are unavailable.
- [ ] Add live GitHub pull request folders with custom filters, extension-managed sidebar tab groups, file drops onto browser chrome and additional browser import sources. Verify permissions, empty and error states, group updates and import previews. Use synthetic data for testing.
- [ ] Improve Picture-in-Picture captions and controls, profile transitions and supported trackpad feedback. Honor reduced motion and system preferences.

## Completion evidence

For each phase, record implemented behavior, existing coverage, tests run and platform gaps. Include focused unit and browser tests, a Linux Sway walkthrough using synthetic profiles and agent tasks, and relevant macOS checks. Verify cross-profile isolation, keyboard access, private browsing and secret handling throughout. Report unsupported features honestly and keep public release separate.

## Implementation log

### Linux Chromium 160, first pass

- The stock session backend already searches newest to oldest for a readable marker in components/sessions/core/command_storage_backend.cc (FindLastSessionFile). See CommandStorageBackendParamTest.DeterminePreviousSessionLatestValid. Startup then discards older files. This is not a second backup. A valid marker followed by damage, concurrent locking and history deletion need separate coverage before changing retention.
- Patch 0890 adds an independent page live-state flag. An agent session watches its tab strip from successful lease acquisition until session end, across inserts, replacements and removals. The flag blocks external, urgent, proactive and frozen-growth discard and adds an active-task freeze reason. The extension's auto-discard setting is left alone. Automatic discard checks exit warnings and POST results. Frozen growth also checks edits, form interaction, WebRTC and perceptible activity. This does not cover every socket or transfer.
- The browser delegate in 0880 opens a read-only, tab-scoped preview for trusted renderer link gestures requesting a new window. It excludes popup failures, context menu commands, POSTs, embedded credentials and agent pages. The dialog offers Dismiss, Open in tab and Open beside. Promotion navigates the original URL again. It does not carry preview state into the new tab.
- Patch 0900 maps Alt+Shift+left click and equivalent keyboard modifiers to native split navigation. Existing Ctrl+Alt or Command+Option handling and the synthetic input guard remain. The native browser owns the split layout, divider, pane operations and existing-split behavior.
- The command bar offers compact rows, pinned-first empty results, same-profile tab filtering, exact-address preference and Open new. Only preference bits are persisted. Other Spaces still require explicit scope for each show. The browser excludes agent pages from tab enumeration and lookup. Exact reuse compares the full HTTP(S) URL with query and fragment. The fresh-tab action goes through the normal browser suggestion and lease checks. This covers the command bar, not all browser entry points.
- The first Wayland run used a relative socket. Three fixtures replaced XDG_RUNTIME_DIR, so Chromium exited before their tests. Using an absolute Wayland socket fixed the harness. Four focused Sway cases passed (EditModeDragReorder, PeekKeepsSource, AltShiftOpensBeside, ProtectsOnlyDuringTask).
- Linux Release builds of chrome, browser_tests and cloud_chrome_unit_tests passed. All 535 native unit cases and 25 command bar row-model tests passed. One initial browser test could not spawn the GPU process because a concurrent relink replaced the running binary. Subsequent runs use the completed build.

Unchecked items above remain open. No public release was made.

### Wayland verification after 7105fc8

- Source export matched the checkout at b0823f3b20a00d137d642a1d306857e7f2f9aaf6d753027c6f1f65a94e84a062. All 99 Xvfb browser tests passed (SpaceRestoreBrowserTest, CommandBarBrowserTest, AgentSignInTest, AgentSecretCardTest and MachineFakeTest).
- The first tiled Sway suite passed 60 of 63 cases. A hidden Space had a real frame acknowledgement stall. Thumbnail capture now borrows the hidden Wayland drawing hold and releases it on completion, cancellation or watchdog expiry, preserving a concurrent agent hold. A keyboard test also needed to wait for asynchronous activation.
- Rebuilt both binaries. All 62 tiled cases passed with a virtual keyboard (wtype) in headless Sway. The remaining resize case passed under floating Sway, which permits the requested 440 px window. Covered overview reorder, tab drops, background thumbnails, split navigation, agent dialogs and input ownership. No physical touchpad or touchscreen, macOS or slow extension run.

### Local domain routing after 896c6b5

- Open the command bar with a blank query and choose Routes. Add a domain and choose an open local Space. The saved rule binds the Space and its profile. Only the domain, subdomain option, enabled state and a display key persist in that profile's command bar storage. The rules can be edited, reordered, disabled and removed.
- For an explicit HTTP(S) address, the first enabled exact or dot-boundary match previews the destination. Select the result to navigate. Enter while the query is pending does not confirm a matched rule. A missing destination has an explanation and no automatic fallback. Open new stays in the source Space. A manually selected existing tab wins over suggestions. Peek and split gestures bypass the command bar.
- The browser retains the actual target behind a show-specific token, rechecks the source and destination and opens a new tab in the selected window. No existing page is reparented. Private profiles, agent pages, paired runtimes, privileged addresses and embedded credentials are excluded. This path does not contact a machine. The existing remote Move flow re-reads the committed address before transfer, so automatic forwarding through that flow could send a redirect instead of the intended address.
- Release build and layout check passed. All 538 native unit cases and 27 Bun cases passed. All 19 previous command bar browser cases passed on headless Sway. The new RouteOpensOnlyInChosenProfile case passed separately with two profiles and a query and fragment. The editor itself still needs an end-to-end interaction check. Remote destinations and agent supervision remain open.

### Editor verification after 3c4386c

- EditAndPreviewLocalRoute now exercises the actual WebUI in an isolated profile. It saves, disables, enables, edits, previews and removes a subdomain rule, and verifies that the cross-profile result has no implicit selection. An initial test switched back to the first window before the second had settled, losing the popup. Waiting on a cached widget then crashed the fixture. The corrected test uses the newly created active Space and looks up the current widget on each focus check.
- Both routing browser cases passed together in three fresh headless Sway sessions. All 428 overlay files matched the built checkout byte for byte. The layout and fingerprint check passed.
