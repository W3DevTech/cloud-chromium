# One-click "Move Tab to Cloud", version 1: design

Status: design only, 2026-12-22. No product code changed. Behaviour reference: the approved
prototype `cloud-tab-flow-prototype.html`. Paths starting `chrome/` are in the Chromium tree
(`/data/chromium-160/src`); our own files there are exported to `chromium/overlay/`.

Marks used below: **[ran]** = I ran it today; **[read]** = seen in the code; **[to prove]** = an
assumption the named work package must prove first.

## 1. Summary

- The tab navigates, in place, to a small internal page, `chrome-untrusted://cloud-tab/<id>`,
  that draws the cloud page and collects input. The browser shows the **real cloud URL** as that
  history entry's *virtual URL*. Same tab, same sidebar place, native back and forward.
- A browser-wide `CloudSession` holds the sandbox credentials and the Space's control lease. A
  per-profile `CloudTabService` runs the moves. The page gets neither.
- No pairing. The existing calls suffice to open a page; **[ran]** with a product session only:
  `GET /product/spaces`, `POST /product/commands pages.create`, `/viewer/command`, `/viewer/session`.
- The worker needs a v2 of its viewer commands: real input events, tab size and Retina scale,
  long-poll state, frames while loading, new-tab reporting.
- Order: worker first (no Chromium build), then Chromium, then one Mac build.

### Biggest risks

1. **A rebuilt golden image does not reach the sandbox the user already has.** Existing sandboxes
   keep their own disk (`infra/boat/build-golden.ts` header). That sandbox needs an in-place update
   (section 8), or the new browser meets an old worker.
2. **Picture speed.** A 1440x900 page at 2x took 460-513 ms per capture, 227 ms at half scale
   **[ran]** (this machine, heavy load). Hence the fast-then-sharp frames in 4.3. Not measured on a boat "small".
3. **Cost.** An open viewer connection counts as activity and stops the idle shutdown
   (`WorkerActivity.hold`). A cloud tab left on screen would keep the sandbox up. Hence the pause rule in 5.3.

## 2. What the leads turned out to be

| Lead | Finding |
|---|---|
| Menu command | Confirmed. `CommandMoveToCloudSpace` in `tab_strip_model.cc` only opens `chrome://cloud-chrome-remote/?move=`. |
| Session per viewer page | Confirmed. The bearer lives in `CloudChromeLoginHandler`. But the sandbox belongs to the *install or account*, not a profile, so credentials go in one browser-wide object. |
| `pages.create` without pairing | Confirmed **[ran]**. Needs the human lease (`heldByYou`), which the default Space has. |
| Default Space and lease | Confirmed (`manual-space`). **Missing from the lead:** after a worker restart the Space is `stopped`, commands fail with `RUNTIME_REPLACED`, and epoch and generation change. `POST /product/runtime {action:"open"}` fixes it and restores the pages with the same page IDs **[ran]**. The lease lasts 24 h and nothing renews it. |
| Missing input types | Confirmed. Also: all input is refused while `page.loading` is true, and any same-document URL change makes input stale. Both would drop real typing. |
| JPEG size cap | `viewer_resize` allows at most 1920x1080 and forces scale 1. The stream samples every 250 ms and sends **no frame until the page finishes loading**. |
| Golden image | Correct for new sandboxes only. See risk 1. |
| Launcher client ~341 | Confirmed: 30 s timeout, any answer without a `state` fails at once. Note `busy` arrives as **HTTP 503 with a valid body**, so 5xx cannot be retried blindly. |

Also found: each command goes through one queue per Space and then saves a tab checkpoint to disk,
and each is kept in `appliedCommands`, which only grows. Fine for agents, wrong for keystrokes. Fixed in WP1.

Probed on our Linux build **[ran]**: open `<select>` lists appear in captures; background tabs accept
keys; captures work while loading; `target=_blank` reports its opener even with `noopener`;
Ctrl+click does not report one.

## 3. How the tab shows the cloud page

| Option | For | Against |
|---|---|---|
| A. `chrome://` page in the same WebContents, virtual URL | Native history, focus, input methods, zoom | Remote pixels decoded in a privileged `chrome://` renderer |
| **B. Same, but `chrome-untrusted://` (chosen)** | All of A, in a renderer with no `chrome://` privileges | Needs one narrow Mojo interface and a security-chip override |
| C. Native view drawn over the live local page | Typed text survives a move back | The hidden page still runs, plays sound and can navigate; we would override title, URL, history, reload, find, accessibility and text input by hand |
| D. Swap in a second WebContents | Local page kept intact | History, "back past the move" and dozens of tab observers need custom work |
| E. Navigate the tab to the worker's own web page | Little code | Address bar shows boat.dev; a web origin holds the session. Rejected |

### 3.1 History and address bar

- The move **replaces** the local entry: `[Z local][A local]` becomes `[Z local][A cloud]`. Back from A
  returns to Z, a normal local page, and the chip disappears. Forward returns to the cloud tab.
- Each cloud navigation adds a **browser-initiated same-document entry**, `...cloud-tab/<id>#<n>`, so
  the drawing page stays loaded. Browser-initiated entries are exempt from Chrome's rule that skips
  history entries without a user gesture **[read]**, so Back always works, and the Back
  long-press list shows real titles.
- Going back or forward to `#<n>` makes the service send `viewer_navigate {action:"entry", entryId}`.
  If that entry is gone (sandbox restarted), it sends `goto` with the entry's URL.
- The cloud's own history is the truth. The service matches entries by cloud entry ID, so redirects
  (`replace`) update in place and page-driven `history.back()` moves the local index without an echo.
- Virtual URL: `LoadURLParams` cannot set one for normal loads **[read]**. Set it on `GetPendingEntry()`
  right after `LoadURLWithParams`, and on the committed entry in `DidFinishNavigation`, then call
  `NotifyNavigationStateChanged(INVALIDATE_TYPE_URL)`. Titles use `WebContents::UpdateTitleForEntry`.
  **[to prove, WP3]** including no flash of the internal URL.
- **Reload** in any form reloads the small page. The service sees the reload type and sends
  `viewer_navigate reload`. Every reload path works with no interception, and it doubles as recovery.
- **Typing an address** or using a bookmark in a cloud tab stays in the cloud: a navigation throttle
  cancels browser-initiated *new* http(s) main-frame loads in a live cloud tab and sends `goto`.
  History moves, our own "bring back" load and non-web addresses pass through.

### 3.2 Security rules

1. **Only the browser process writes the address bar**, from the worker's DevTools-observed URL
   over the browser's own authenticated request. Never from the drawing page, page script or frames.
2. **Picture and address must match.** Each frame carries its document generation. The page draws only
   the generation the browser announced; on a new document it blanks instead of keeping the old picture.
3. **Web pages cannot reach the session.** Web renderers cannot request WebUI schemes; frame-ancestors
   is `none`. The Mojo interface binds only for the exact WebUI class in a primary main frame, only when the
   tab helper owns that `<id>`. A typed or guessed ID shows "This cloud tab is not available".
4. The drawing page holds only a one-use, observe-only, 30 s viewer ticket. It never sees the bearer,
   bridge token, page ID or lease. Input goes to the browser, which adds the target itself.
5. Input is sent only for the active, visible, focused tab. New-tab reports open only http(s) URLs, only
   within 2 s of the user's own input on that page, at most 3 at a time.
6. **No padlock claim.** `GetVisibleSecurityState` gets a cloud branch: `http:` shows "Not secure",
   everything else is neutral. The site-info bubble becomes the Cloud bubble, so nobody changes *local*
   permissions while believing they apply to the cloud.
7. `GetLastCommittedURL()` returns the virtual URL **[read]**, so scheme checks elsewhere will take a cloud
   tab for a website. Our menu code must ask `CloudTabHelper` instead. WP5 audits passwords, permissions,
   extensions, translate and view-source. Page access checks use the frame origin and stay closed.
8. Credentials in URLs are refused. Mac clipboard text goes to the cloud only on the user's own paste.
9. JS dialogs from the cloud page are drawn inside the page area, labelled with the site.

Known limit: all profiles on this Mac share one cloud Space, so they share its cookies (section 10).

## 4. Worker and protocol changes

New requests are additive; the old viewer page keeps working. `page.viewer_state` returns
`viewerProtocol: 2`. If it is missing, the browser does not swap the tab, closes the page it created, and
says "Your cloud browser needs an update".

### 4.1 `page.viewer_state` as a long poll

Params `{sinceRevision?, waitMs? (max 20000), ackOpenIds?}`. Adds to today's result:

```
viewerProtocol: 2, stateRevision, viewportRevision,
history: { index, entries: [{ id, url, title }] },   // at most 50, URLs via visibleViewerUrl
opened:  [{ openId, pageId, url, foreground }],      // repeated until acknowledged
dialog:  { dialogId, kind, message, defaultPrompt } | null,
cursor, editable, deviceScaleFactor
```

Waiting must happen **outside** `withSpaceOperation`, or one waiting tab blocks the whole Space.

### 4.2 `page.viewer_input` type `events`

`{type:"events", seq, viewportRevision, events:[...]}`, at most 32 per request:

- `mouse`: `move|down|up`, x and y (0..1), button, buttons, clickCount, modifiers. Covers hover, drag,
  double, triple and right click.
- `wheel`: x, y, deltaX, deltaY, modifiers.
- `key`: `down|up`, key, code, windowsVirtualKeyCode, location, modifiers, text?, commands?.
- `text`: committed text from input methods, emoji and dictation.
- `release`: let go of everything held.

Rules:

- Check document generation always, viewport revision for mouse and wheel only. Accept input while
  loading once the new document has committed. Same-document URL changes no longer make input stale.
- Apply in order. Reject a repeated or older `seq`. Input is never retried automatically.
- The worker tracks held buttons and keys, and releases them on lease change, document change, or 3 s
  without a message. The browser sends a keep-alive each second during a long drag.
- `events`, `viewer_state` and `viewer_resize` skip the per-command checkpoint, receipt cache and
  `appliedCommands`. The checkpoint is saved after main-frame navigations instead, at most every 2 s, and on stop.

### 4.3 Size, scale and frames

- `page.viewer_resize {width, height, deviceScaleFactor}`: 240x160 to 3840x2160 CSS px, scale 1 to 2.
  The worker lowers the scale if the total passes 9.2 million pixels, and returns the scale used.
- Capture is allowed while loading after commit. The scroll position is no longer part of the
  before/after check, which today drops frames during scrolling. Frame and loader identity and size stay.
- Two kinds of frame, same `document-jpeg-v1` packet: **fast** (1x) while input or change is recent,
  **sharp** (full scale) after 200 ms of quiet. Size check accepts either. Unchanged frames are not sent.
- Pace: up to 15 a second for 2 s after input or change, 4 a second otherwise, 1 a second after 10 s
  still. One capture at a time.
- `Emulation.setFocusEmulationEnabled` on viewed pages, so carets and timers behave.

### 4.4 Other worker items

- `viewer_navigate` gains `action:"entry"` with `entryId`, and `stop`.
- New `page.viewer_dialog {dialogId, accept, text?}`; unanswered dialogs otherwise freeze the page.
- New tabs: use `openerId`. For Ctrl/Cmd+click and middle click, which report none, use the page with
  user input in the last second.
- `GET /product/spaces` adds `isDefault: true` for the worker's own Space.
- Closing the last page: open `about:blank` first instead of failing.
- Viewer grants last 5 minutes. No change; the page opens a new socket at 4:30 before dropping the old one.

## 5. Browser side

### 5.1 Objects

| Object | Lifetime | Job |
|---|---|---|
| `CloudSession` | Browser-wide, `GlobalFeatures`, beside `CloudLauncherClient` | `EnsureReady()`: launcher, runtime open, pick the Space. Holds origin, bearer, epoch, generation in memory. Sends all worker requests. Refreshes and retries once on `LEASE_STALE` or `RUNTIME_REPLACED` |
| `CloudTabService` | Per profile (KeyedService); none for Incognito or Guest | Starts, cancels and finishes moves; saved bindings; opening child tabs; cleanup |
| `CloudTabHelper` | Per tab | State machine, history matching, state poll, input queue |
| `CloudTabUI` + `cloud_tab` page | Per document | Canvas, input capture, cards for paused, lost and dialogs |

`CloudChromeLoginHandler` (2,215 lines, also agent control and pairing) is left alone. Both can run at once,
since a product session allows several clients.

Mojo, `cloud_tab.mojom`:

```
PageHandler:  Attach(css size, scale), SetViewport(...), SendInput(array<InputEvent>),
              CopySelection(), Paste(string text), AnswerDialog(id, accept, text), RequestStream(), Resume(), BringBack()
Page:         SetStream(url, ticket, protocol), SetDocument(generation, viewport_revision),
              SetCursor(...), SetEditable(bool), ShowCard(kind, text), ShowDialog(...)
```

Frames flow worker to page over its own WebSocket with the ticket, as the viewer does today; CSP
`connect-src` stays `wss://*.on.boat.dev`, plus loopback under the test switch.

### 5.2 Calls for one move

1. `CloudLauncherClient::EnsureSandbox` (registers, starts, polls; section 7).
2. `POST /product/runtime {spaceId, action:"open"}`. Safe when already running.
3. `GET /product/spaces`: pick `isDefault`, else the only Space with `location:"cloud"` not hosted by a native
   client. Lease expired but ours: `POST /product/control takeover`. Lease held by an agent: stop with
   "An agent is using your cloud browser. Try again when it finishes."
4. `POST /product/commands pages.create {url}`. A lost reply is retried with the **same requestId**, so no duplicate page.
5. `page.viewer_state`: check protocol 2. `page.viewer_resize` to the tab's size.
6. Wait until a document has committed, at most 15 s. Then re-check URL and typed text, and swap.
7. After the swap: `POST /viewer/session`, long-poll state, input batches.

Input: one request in flight per tab; everything else queues and is sent together. Moves and wheel
events merge; clicks and keys never do.

### 5.3 States

| State | User sees | Leaves on |
|---|---|---|
| Local | Normal tab | "Move Tab to Cloud": Asking if text was typed, else Starting |
| Asking | "Move this tab? Text you typed on this page will not move." Stay / Move anyway | Stay: Local. Move: Starting |
| Starting | Page fully usable. Spinner on the tab. Chip "Opening in cloud…", after 3 s "Starting cloud…". Clicking it cancels | Ready: Opening. Failure: Failed. Cancel: Local |
| Opening | Same chip | Document committed: swap. Failure: Failed |
| Failed | Page untouched. Chip "Try again", reason in its tooltip and bubble | Click: Starting. Any navigation clears it |
| Cloud: live | Cloud mark, "Cloud" chip | Bring back; hidden 30 s or no input for 10 min: Paused; connection drop: Reconnecting |
| Cloud: paused | Last picture dimmed, "Paused. Click to continue"; after a short hide it resumes by itself | Tab shown or clicked: Reconnecting |
| Cloud: reconnecting | Last picture; a note after 1 s; no input accepted | OK: live. After the section 7 budget: Lost |
| Cloud: lost | Card: "Cloud unavailable" with **Try again** and **Open on This Mac** | Either button |

Details that matter:

- **Cancel** always wins. Each move has an attempt number; late answers are ignored and a page created late
  is closed. A sandbox already starting is not stopped; its own idle shutdown handles it.
- **The user browses on while waiting:** the tab's *current* URL is moved. If it changed after
  `pages.create`, send `goto`. If it is no longer a website, the move is cancelled.
- **Typed text** uses Chromium's `PageNode::HadUserEdits()` **[read]**, checked at the start and before the
  swap. It also fires for text already submitted without leaving the page; one extra question is acceptable.
  A page's own "Leave site?" prompt still appears; choosing Stay cancels the move.
- **Bring Tab Back:** loads the current cloud URL locally, replacing the entry, then removes this tab's
  cloud entries with `DeleteNavigationEntries`, so Back never leads into a closed cloud page. The cloud page closes.
- **Back past the move, or tab closed:** the cloud page stays 60 s for Forward or Reopen Closed Tab, then closes.
  Quitting the browser closes nothing.
- **Duplicate:** the copy has the same `<id>`; the second tab gets a new ID and its own cloud page.
- **Browser restart:** history entries keep URL, title and `<id>` **[to prove, WP4]**. The restored tab shows
  its address and a card, "Continue in cloud" / "Open on This Mac". It does **not** start the sandbox by itself.
  Continue reattaches to the saved page ID, or opens the URL again.
- **Sandbox restart:** new epoch and generation, same page IDs. Reconnect handles it. Sites that use
  session-only cookies may ask to sign in again.
- **Account switch or sign-out:** drop the session; cloud tabs become Lost with "Open on This Mac".

Binding pref per profile, `cloud_chrome.cloud_tabs`: `{id: {spaceId, pageId, lastUrl, lastSeen}}`, no tokens.
On connect, bindings with no tab for 24 h have their pages closed. Pages we did not create are never touched.

### 5.4 What the user sees and where it hooks in

- **Tab menu:** "Move Tab to Cloud" / "Cancel Move to Cloud" / "Bring Tab Back to This Mac" (Linux and Windows:
  "This Computer"). Shown for a single http(s) tab with Cloud browsing on in Labs, as today. Disabled for
  `localhost`, `.local` and private IP addresses, which the cloud cannot reach.
- **Chip:** Chromium's page action framework (`PageActionController::ShowSuggestionChip`, `OverrideText`).
  In Cloud it opens a bubble: "This page is running in the cloud, not on your Mac." plus "Bring Tab Back to This Mac".
- **Cloud mark and spinner:** `TabUIHelper::GetFavicon()` returns the cloud icon. This stays **out of** the
  vertical tab strip views the other agent is changing. In v1 the mark replaces the site icon, as in the prototype.
  The accessible tab name says "in the cloud".
- **Keyboard:** the page sends typing, editing keys and A, C, X, V, Z, Y, B, I, U, K, Enter combinations to the
  cloud. Other Cmd/Ctrl shortcuts stay with the browser (new tab, close, reload, switch tab). On a Mac, Cmd becomes
  Ctrl for the Linux page, and Option/Cmd with arrows or Backspace map to the Linux equivalents.
- **Copy and paste:** plain text, through the existing `viewer_clipboard`; the browser process writes the Mac clipboard.
- **Zoom:** works by itself, since zoom changes the page's CSS size and scale and both are sent to the worker.
- **`chrome://cloud-chrome-remote`** stays reachable by typing it. Remove its uses in the tab menu and the
  "go to chrome://cloud-chrome-remote" texts in the command bar and status page. The disabled Move and Cloud
  rows in the command bar are hidden (they say "not in use yet").

## 6. Files

**Worker and server**

- `services/control-plane/src/`: `chromium-runtime.ts`, new `viewer-input.ts` and `viewer-state.ts` (keep the
  2,895-line file from growing), `viewer-frame-scope.ts`, `chromium-page-events.ts`, `local-command-transport.ts`,
  `space-runtime-manager.ts`, `auth/product-gateway.ts`, `standalone-server.ts`
- `packages/contracts/src/` and the generated schema: new method and params
- `infra/boat/update-worker.ts` (new, section 8)

**Chromium, ours (overlay)**

- `chrome/browser/cloud_chrome/launcher/cloud_launcher_client.{h,cc}` and its browser test
- `chrome/browser/cloud_chrome/account/cloud_account_service.cc` (gives the launcher the account name)
- `chrome/browser/cloud_chrome/cloud_tabs/` (new): `cloud_session`, `cloud_tab_service`, `cloud_tab_service_factory`,
  `cloud_tab_helper`, `cloud_tab_history`, `cloud_tab_input_queue`, `cloud_tab_navigation_throttle`, `cloud_tab_prefs`,
  each `.h`, `.cc` and a unit test, plus `cloud_tab_browsertest.cc`
- `chrome/browser/ui/webui/cloud_tab/` (new): `cloud_tab_ui.{h,cc}`, `cloud_tab.mojom`, `BUILD.gn`
- `chrome/browser/resources/cloud_tab/` (new): `cloud_tab.html`, `.css`, `cloud_tab.ts`, `frames.ts`, `input.ts`,
  `key_map.ts`, `BUILD.gn`. `readViewerFrame` and `readSession` move to a shared file, not a copy
- `chrome/browser/ui/views/cloud_chrome/`: `cloud_tab_bubble`, `cloud_tab_move_dialog`, `cloud_tab_page_action`
- `chrome/browser/cloud_chrome/command_bar/`, `status/`: texts and hidden rows

**Chromium, edits to upstream files (patches)**

- `chrome/browser/ui/tabs/tab_menu_model.cc`, `tab_strip_model.{h,cc}`, `tab_features.{h,cc}`,
  `components/tabs/public/tab_context_menu_command.h`
- `chrome/browser/ui/tab_ui_helper.cc` (icon, throbber)
- `chrome/browser/ui/page_action/action_ids.h`, `page_action_properties_provider.cc`, `page_action_icon_type.h`,
  `chrome/browser/ui/actions/chrome_action_id.h`, `browser_actions.cc`
- `chrome/browser/ssl/chrome_security_state_util.cc`; `chrome/browser/ui/views/location_bar/location_bar_view.cc` (site-info click)
- `chrome/browser/chrome_content_browser_client_navigation_throttles.cc`
- `chrome/browser/ui/webui/chrome_untrusted_web_ui_configs.cc`, `chrome_browser_interface_binders_webui.cc`
- `chrome/browser/global_features.{h,cc}`, `prefs/browser_prefs.cc`, `profiles/chrome_browser_main_extra_parts_profiles.cc`
- `generated_resources.grd` (two capitalisations), `chrome_paks.gni`, `tools/gritsettings/resource_ids.spec`, `BUILD.gn` files

`chromium/layout.json`: add the new overlay folders, and a new patch `0850-cloud-tabs.patch` for files no patch owns yet.
Files already owned by `0600` and `0800` stay there, since each file may live in one patch only.

## 7. Launcher client fixes (same browser build)

`cloud_launcher_client.cc`:

- One **180 s deadline** per `EnsureSandbox` run instead of `kMaxPolls`. Each request may take 60 s, or whatever
  is left if less.
- Read the body's `state` **first**, whatever the HTTP status. `busy` (503) and `starting` keep their
  `retryAfterSeconds`; `waitlist` ends the run.
- Otherwise retry on: no response, timeout, 408, 425, 429 on `/api/sandbox/`, any 5xx, or a 200 with an unreadable
  body. Wait 1, 2, 4, 8, then 15 s with ±20 % jitter, or `Retry-After` when given.
- Do not retry: 401 (register again once, as now), other 4xx, a disallowed worker origin.
- **Registration is not idempotent** and has a daily cap. Retry connection failures and 5xx; after a *timeout*
  retry once only. Its 429 stays final.
- If the system reports no network at all, fail at once with "You are offline."
- At the deadline, name the last cause: could not reach, busy, or still starting. The analytics error is sent once per run.

Waitlist text. The launcher target cannot depend on the account target (the dependency already runs the other
way), so `CloudAccountService` gives the client a callback for the current account name.

- Signed in and linked: "Your account name@example.com is waiting for approval. Send this email address to the
  CloudChromium operator."
- Signed in, not linked yet: the email and the system ID.
- Signed out: the system ID, as now.

`viewer.ts` adds "System ID: …" itself today; it must stop doing so when the message already covers it. The chip's
bubble shows the same text with a Copy button.

## 8. Getting the worker into sandboxes

- **New sandboxes:** rebuild the golden image with `build-golden.ts <commit>`.
- **The existing sandbox:** new script `infra/boat/update-worker.ts <sandbox-id> <commit>`. It sends the runtime
  folders as `--working-tree` does, into a new folder, runs `bun install`, stops the worker cleanly (which saves tabs),
  swaps the folders and starts it through the launcher. `~/state` (cookies, tabs) is not touched. The old folder is
  kept for rollback.
- Deleting the sandbox to get a new one also works but **loses every cloud sign-in**. Not recommended.
- Order: worker rollout first. Old browsers work with the new worker. A new browser with an old worker fails safely (section 4).

## 9. Work packages

Each ends with its tests passing. WP1a-c need no Chromium build and can start now. WP2 onwards need the Chromium checkout, so they
start **after the sidebar restyle is finished and exported**.

| # | Kind | Content | Done when |
|---|---|---|---|
| WP1a | Worker | v2 state, input, dialog, new tabs, `isDefault`, cheap command path | Real-Chromium tests: typing with key events, hover, double and right click, drag, held-button release, input during load, a waiting poll does not block another tab |
| WP1b | Worker | Resize with scale, frames while loading, fast and sharp frames | Tests check sizes at 1x and 2x and frames before load ends; a script prints capture times and bytes |
| WP1c | Test tool | `tests/fixtures/local-cloud.ts`: the real launcher handler with a fake boat that runs `worker-entry.ts` locally, plus switches for asleep, slow, 5xx, dropped and unreachable | A script registers an install, gets a worker and opens a page |
| WP2 | Chromium, small | Launcher retries and waitlist text (section 7) | Extended `cloud_launcher_browsertest.cc` |
| WP3 | Chromium | **Spike first:** virtual URL, same-document entries, replace, restore. Then `CloudSession`, `CloudTabHelper`, page with picture only | A browser test moves a tab; URL, title, back, forward and reload are right; no internal URL is ever visible |
| WP4 | Chromium | State machine, cancel, typed-text question, bring back, pause, reconnect, restart, bindings | One browser test per row of 5.3 |
| WP5 | Chromium | Input capture, key map, copy and paste, dialogs, child tabs, throttle, security chip and audit | Security and input tests in section 9.1 |
| WP6 | Chromium UI | Menu items, chip, bubble, dialog, cloud mark, hidden old page and texts | Screenshots in light and dark, compared with the prototype |
| WP7 | Integration | Full journey on Linux, layout export, review, then rollout and Mac build | Section 9.1 green, then section 9.2 |

If the WP3 spike fails on history, the fallback is one history entry per move, with the Back and Forward commands
sent to the cloud. That loses the long-press list and swipe gestures, not the feature.

### 9.1 Test plan on Linux, no boat.dev

- **Setup:** WP1c launcher and worker on loopback; our browser under Xvfb with
  `--cloudchromium-launcher-origin-for-testing=http://127.0.0.1:<port>`; a local fixture site; the worker runs our
  Linux build or a locally installed Chrome. Real X11 input through the existing `tests/fixtures/x11-input.ts`, not
  synthetic page events. The fixture site is on loopback, so a test-only switch lifts the localhost rule from 5.4.
- **Journey** (`tests/integration/cloud-tab-e2e.ts`), matching the prototype's list: move; click links; back and
  forward; type; sign in once and stay signed in; typed-text question; bring back; unreachable, then Try again.
- **Failures:** asleep for 40 s while the local page is used; 503 `busy`; plain 502; request hanging past 60 s; cancel in
  each step, including a late `pages.create` answer; worker killed while live; worker restarted (new generation);
  expired lease; agent holding the lease; the 5-minute grant change with no visible gap.
- **History:** move from the middle of a history, back past the move, forward again, duplicate, close and reopen,
  move to another window, browser restart with the sandbox up, down, and with the page gone.
- **Security:** a web page linking to, framing, fetching or `window.open`-ing `chrome-untrusted://cloud-tab/<real id>`
  fails; a compromised-page test sends another tab's ID, a fake URL and input while hidden, all refused; the address
  never shows document N with a picture of N-1; no bearer or bridge token in the renderer, prefs, session files or logs.
- **Speed:** key press to changed picture, at 1x and 2x, with 0, 50 and 150 ms added delay. Target 250 ms plus network at
  1x. A target to check, not a promise.
- **Regression:** `bun test`, typecheck, `cloud_chrome_unit_tests`, the cloud, account and Spaces browser tests, the
  old viewer page, sync e2e, `source-layout.py check`.
- **Not testable here:** Mac keyboard and input methods, Retina sharpness, boat network delay, "small" sandbox speed.

### 9.2 What needs the user

| Step | Why |
|---|---|
| Rebuild the golden image | Creates a paid temporary sandbox and replaces the shared snapshot |
| Update their existing sandbox in place | Touches their sandbox and restarts its worker; about a minute offline. Needs its ID |
| One real move against boat.dev | Starts their sandbox, uses paid time |
| Sandbox size, only if speed tests are poor | "default" instead of "small" costs more |
| Mac test on their machine | Cmd keys, input methods, Retina, trackpad scrolling and swipes |

The Mac build uses the free CI runner and takes many hours (the last task's notes say about 15), so section 7, this
feature and the sidebar restyle should share one build. No database migration, no new Vercel setting.

Decisions made here that the user may want to overrule: a cloud tab pauses after 10 minutes without input; a restored
cloud tab asks before starting the cloud; Back past the move shows the earlier page on the Mac.

## 10. Not in v1

- Copying sign-ins (Phase 7), form contents, scroll position, or the tab's earlier history.
- Sound, camera, microphone, passkeys, printing, file upload and download, drag and drop of files. A download shows
  "Downloads are not available in cloud tabs yet. Bring the tab back to this Mac."
- The browser's own right-click menu on cloud pages (right-click does reach the site), find in page, translate,
  extensions, autofill, DevTools on the cloud page, screen reader access to the page contents, pinch zoom, rich clipboard.
- Video streaming instead of JPEG. Site icons on cloud tabs.
- A cloud Space per profile and a picker for several Spaces. Until then all profiles share one set of cloud cookies,
  which the release notes should say.
- Moving several tabs at once, moving from the command bar, and automatic worker updates in existing sandboxes.
