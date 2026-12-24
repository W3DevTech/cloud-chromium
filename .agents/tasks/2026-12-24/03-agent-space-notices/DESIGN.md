# Agent Spaces: named, reused, never shown by themselves, and quiet notices

Status: design, 2026-12-24. Nothing here is built. Claims about existing code come from reading it. None was confirmed by a build, a test or a browser run. Points that need a run are marked **VERIFY**.

Builds on `../02-local-agent-space/DESIGN.md` (commit e8a5f4a). What is not mentioned here stays as it is there.

Paths under `chrome/` and `ui/` are in `/data/chromium-160/src`. Paths under `apps/` and `tests/` are in this repo. `cc/` is short for `chrome/browser/cloud_chrome/`, `views/` for `chrome/browser/ui/views/cloud_chrome/`.

## 0. Summary

- Every agent Space has a name. The same name continues in the same Space while that Space is open, also for a later agent program.
- Inside the browser one session is still one stream, one Space, one lease. The MCP server opens **one session per name**, so one agent can work on several names.
- If the person used the Space after the agent left, pressed Stop, or still had control, a returning agent gets the same Space but cannot see or do anything in it until the person presses **Hand back**.
- An agent Space opens hidden and stays hidden. Only the person switches to it.
- Start: one line of text under the Spaces button for 4 seconds.
- Agent needs the person: a small card under the Spaces button with the name, the agent's reason, Open Space and a dismiss button. After dismissal a dot stays on the Spaces button and on that Space in the overview until it is resolved.
- Both are ordinary child views of the browser window, not separate windows, so they cannot take focus or raise anything.

**Section 1 is the contract between the browser and the MCP server.**

## 1. Protocol, version 2

`kProtocolVersion` (`cc/local_agent/local_agent_protocol.h`) and `LOCAL_PROTOCOL_VERSION` (`apps/cli/src/mcp/local-connection.ts`) become 2. `/local/v1/info` lists `protocolVersions: [2]`. The route prefix `/local/v1/` stays: it is the address, not the version. Version 1 is not kept, because the browser and the MCP file ship together.

| Mismatch | What happens (existing path) |
| --- | --- |
| New MCP file, old browser, or the reverse | `find()` sees that its version is not listed and fails with `BROWSER_VERSION`: "Update CloudChromium and this MCP server so that they match." No session is opened. |
| A client skips `/info` | `POST /local/v1/session` answers 426 `UNSUPPORTED_PROTOCOL`. The text is now built from the constant ("This browser speaks version 2."). |

### 1.1 `POST /product/spaces/create`

Body: `{"name": "Book the 9am train"}`. `name` is required. Any other key is still refused (400), so a request cannot name a profile or a Space.

Answer 200: the present body plus three fields.

```json
{"spaceId":"...","runtimeState":"running","runtimeGeneration":1,
 "lease":{"holder":"agent","epoch":4,"runtimeGeneration":1},
 "name":"Book the 9am train","continued":true,"waitingForPerson":false}
```

- `name`: the agent's name for the Space, as first given.
- `continued`: an open Space was reused.
- `waitingForPerson`: the person has to press Hand back first (section 2.3). `lease.holder` is then `human`.

New errors, all with a plain message:

| Status, code | When | Message |
| --- | --- | --- |
| 400 `INVALID_NAME` | Missing, empty after cleaning, or more than 80 characters | "Give the task a name of 1 to 80 characters." |
| 409 `NAME_IN_USE` | Another live session has this name, or is opening it | "Another agent is working under this name. Use another name, or wait until it has finished." |
| 409 `TOO_MANY_SPACES` | 12 agent-made Spaces are open and none matches | "Too many agent Spaces are open. Ask the user to close some." |

The existing errors (`SPACE_EXISTS`, `ONBOARDING_OPEN`, `NO_WINDOW`, `SPACES_OFF`, `SHARED_PROFILE_MISSING`) apply to a continued Space too. `kMaxSessions` rises from 4 to 8, because one program may now hold several. The 12 is new: hidden Spaces pile up unseen, which the old "show it once" did not allow.

### 1.2 Commands

| Method | Change |
| --- | --- |
| `task.create` | `params.name` is required and must match the session's name (same rule as 2.1). Otherwise the receipt is `failed`, `INVALID_ARGUMENT`. It is now allowed while the person has control and right after Hand back: it touches no page. Page commands stay refused in both phases, so nothing else opens up. |
| `task.interrupt` | Optional `params.reason`, a string of at most 1000 bytes. Cleaned with `SanitizeDisplayText(reason, 200)`. Not a string: `INVALID_ARGUMENT`. |

`Admit()` therefore gets `task.create` in the group that is allowed in `kPerson` and `kHandedBack` whatever the epoch. Update `LocalAgentProtocolTest.Admission`. `task.interrupt` stays refused in `kPerson`: the person has control already.

### 1.3 Control view

One additive field: `waitingForPerson`, `"asked"` (after `task.interrupt`), `"continue"` (section 2.3) or absent. The held view (`sinceSequence`, `waitMs`, up to 25 s) is used as it is.

## 2. Names and reuse

### 2.1 Matching

`NameKey(name)` in `local_agent_protocol.{h,cc}`:

1. Count characters of the raw text. Over 80: `INVALID_NAME`. Do not cut, or two long names with the same start would share a Space.
2. `SanitizeDisplayText(name, 80)`: drops control, bidirectional and zero-width characters, trims, and makes runs of white space one space. Empty: `INVALID_NAME`.
3. `base::i18n::FoldCase` of the result is the key. The unfolded result is the shown name.

So "Book  Train " and "book train" match. "Book train 2" does not. The MCP server sends the name in NFC, so the browser needs no normalisation step.

### 2.2 The record of agent-made Spaces

New struct in `LocalAgentService`, in memory only:

```cpp
struct AgentSpace {
  std::string space_id;
  raw_ptr<BrowserWindowInterface> window;
  std::u16string name_key, name;
  std::string shared_profile;      // Empty: its own profile.
  std::string first_page;
  uint64_t epoch = 0, sequence = 0;
  bool needs_hand_back = false;    // Section 2.3.
  bool visited = false;            // The person has had it on screen.
  base::TimeTicks last_start_notice, last_card;
  std::unique_ptr<AgentSpaceWatcher> watcher;  // Only while no session holds it.
};
std::map<std::string, AgentSpace> agent_spaces_;  // By space id.
```

- Added in `OnWindowCreated` once the Space is bound. Removed when its window closes, and for all when the setting is turned off.
- **Only Spaces in this map can be matched.** An ordinary Space with the same name is never looked at: `SpaceWindowSwitcher::GetName` plays no part.
- Nothing is saved. After a browser restart nothing matches, so a new Space opens. An own-profile Space is gone by then anyway. A shared-profile window that session restore brings back is an ordinary Space.

### 2.3 What a request with a name gets

Look for a live or opening session with the same key first, then in `agent_spaces_`.

| State of the matching Space | Result |
| --- | --- |
| None | New Space |
| Held or being opened by another live session | `NAME_IN_USE`. Never shared and never taken over: there is one lease, and two agents would move each other's pages. (The same MCP server asking twice never gets here: section 6.) |
| Agent finished, or its program went away, and nobody touched the Space since | Continues at once |
| The person used it since | Same Space, waits for Hand back |
| The person had control when the agent left | Same Space, waits for Hand back |
| The person pressed Stop | Same Space, waits for Hand back |
| Renamed by the person | Matches by the agent's original name. The person's name stays and is what the notices show. The new name does not match. |
| Its profile is not what a new Space would get now | Not matched. New Space. The old one becomes an ordinary Space (its record is dropped). |
| Window is closing | Not matched. New Space. |

Why wait for Hand back instead of opening a second Space: the user asked for the same Space, and two Spaces with one name confuse. Why not just continue: any program of the account can ask for a name, and the Space may now hold a sign-in the person made for themselves. Hand back is the existing, explicit way to say "the agent may go on here", and it covers all three cases with one rule.

What remains open, on purpose: a person who signs in *during* a task and presses Hand back gives that sign-in to the task. A later program that uses the same name while the Space is untouched gets it too. Settings already say that any program of the account can use the connection. See "For the user to decide".

**Used** means, after the agent left: a mouse press, key press or touch in one of its pages, a navigation the browser itself started (address bar, reload, back), or a tab added to or moved into it. Looking, scrolling, switching to it, and closing a tab are not use. `AgentSpaceWatcher` (new, `cc/local_agent/agent_space_watcher.{h,cc}`) is a `TabStripModelObserver` with one `WebContentsObserver` per tab:

- `DidGetUserInteraction(event)`: every type except `kGestureScrollBegin`.
- `DidStartNavigation(handle)`: primary main frame and not renderer-initiated.
- tab strip `kInserted` and `kReplaced`.

The first of these sets `needs_hand_back` and the watcher stops. Loads the agent started are stopped in `End()` before the watcher starts, so they do not count. It is created in `End()` and destroyed when a session takes the Space.

`End()` sets `needs_hand_back` when the reason is `stopped_by_user` or the phase was `kPerson`. Only `HandBack()` clears it. A program that connects, drops and connects again therefore stays blocked.

### 2.4 Taking an existing Space

Split `OnWindowCreated` so that new and continued Spaces share the second half, `HoldSpace(Session&, AgentSpace&)`:

1. `BindLocalAgentSpaceForWindow(window, RandomString(32))`. For a window that has a Space of its own `GiveWindowItsOwnSpace` returns true and the id stays, so page ids stay valid too. **VERIFY** in a browser test: the id is equal before and after.
2. New runtime, new `AgentControlSession` with `LocalAgentControlBackend`, `AttachWindow`.
3. `session.epoch = record.epoch + 1`. `End()` leaves a tombstone in the lease registry and an equal epoch is refused as stale. `End()` therefore copies `epoch` and `sequence` into the record. Sequences go on rising, so the bar never drops a view as old.
4. Phase: `needs_hand_back` gives `kPerson` with the lease held by the person and `needs = kContinue`. Otherwise `kHandedBack` when there is a readable page and `kAgent` when not. Take that test out of `HandBack()` into `HasReadablePage()`. So a returning agent must take a snapshot before it acts.
5. The name is set (`SetName`) for a **new** Space only. It is the plain name, without the old "Agent: " in front. `UpdateSpaceName` goes away.
6. Tasks, receipts and token are always new. An old token or task id never works again.

**Tabs.** Browser side the present rule stays: the agent can read the http, https and about:blank tabs of its window. When it continues at once, those are exactly the tabs it left. After Hand back they include the person's, as with every Hand back today; before Hand back it gets no list, title or address.

**Profile.** A Space keeps its profile for life. It is matched only if `record.shared_profile` equals the setting now. `OnSharedProfileChanged` also drops idle records that differ. Live sessions follow the existing rules there.

**Small related fix.** `SaveSpaceName` skips local agent Spaces only while bound. Also skip a window whose profile is omitted and ephemeral, or renaming an idle one leaves a useless entry on disk.

## 3. Opening a Space without showing it

### 3.1 Changes

1. Delete the "Shown this once" block (`SwitchTo`) in `OnWindowCreated`. Nothing in `cc/local_agent/` may call `SwitchTo`, `Show` or `Activate`.
2. `SpaceWindowSwitcher::CreateSpace` takes a small options struct instead of `bool show`: `{bool show = true; gfx::Rect bounds;}`. With `show == false`:
   - `from_user_gesture = false`.
   - `initial_bounds = bounds`, `initial_show_state = kNormal`.
   - The window's state gets `opened_hidden = true` **before** the first tab is opened (section 7 needs it), and `hidden_by_adopt = true`. The second matters: `OnBrowserActivated` ignores a stray activation only for windows with that flag, and today a never-shown window does not have it.
   - No `kSpaceCreated` change: it is recorded as now.
3. The service passes the anchor window's `GetBounds()`, or `GetRestoredBounds()` when it is full screen. The window sizer would otherwise add its 10 pixel tile offset. `GetBounds()` of a maximized anchor gives the page the size the person would see.
4. First appearance needs no code: `SwitchTo` → `Adopt(match_frame=true)` gives the window the current frame or maximized state and then shows it.

Page size: the first layout of a `BrowserView` runs although the window was never shown; only later ones are put off, and not when the size changed or the contents have no size. If a snapshot test shows a page of size 0, call `DeprecatedLayoutImmediately()` once after creation. Loads and rendering: binding the Space makes `ShouldKeepSpaceLive` true, which holds a capturer on each tab. That is the same mechanism as for a hidden Space, but those had been shown once. **VERIFY** for a never-shown window: `innerWidth/innerHeight` match the anchor's page area, `document.visibilityState` is `visible`, a lazy-loaded image and a `requestAnimationFrame` page finish, and the overview has a thumbnail.

| Platform | Expectation | Check |
| --- | --- | --- |
| Wayland (Sway) | The surface is never mapped, so the compositor cannot focus or tile it. The main risk is frames: with no mapped surface the display may never draw. Reading does not need drawn frames; thumbnails and rAF pages might. | Real run |
| X11 | Not mapped. Patch 0760 covers a hidden window that is shown later. | Browser tests on Xvfb, plus focus check |
| macOS | Not ordered in, no Dock or Mission Control entry. | Cannot be tested here. Say so in the README. |

### 3.2 Other ways an agent window could appear

1. **The visible Space closes.** `OnBrowserClosed` reveals the most recently used other Space, which can be an agent's. Add `SetAutoRevealCallback(base::RepeatingCallback<bool(BrowserWindowInterface*)>)` and skip windows for which it says no. The service says no for an agent-made Space that an agent controls (`AgentControlled()`), or that was never `visited`.
2. **No window of the person's is left.** `CheckLastWindow` counts live agent Spaces. Count the same set as in 1, and drop its early return when no session is live. These Spaces then close with the last window, as live ones do today, and the browser quits. A result the person never opened is lost with it; so it is when they quit.
3. **`visited`** is set from `window_switcher()->RegisterOnChanged` when `visible_space()` is that window.
4. **Pages.** `window.focus()`, `alert()`, a permission prompt, HTTP sign-in, file chooser, `print()` and `beforeunload` in a hidden, never-shown window. None may show the window or a floating dialog. **VERIFY** each with a page in the test server. Where one does, refuse it at the delegate for a Space that is not visible, and list it in the README.
5. **Links from other programs.** A never-shown shared-profile window must not be picked as the last active window of its profile. **VERIFY** by opening an address the way another program does, with an idle shared-profile agent Space open: it must land in the person's window.

## 4. Notices: model

New `cc/agent_control/agent_notices.{h,cc}`: a plain class, no views, owned by `SpaceBrowserService` next to `agent_control()` (`agent_notices()`), because `BrowserView` can outlive `LocalAgentService`.

```cpp
struct NeedsPerson {
  std::string space_id;
  std::u16string name;    // SpaceWindowSwitcher::GetName at the time it is shown.
  std::u16string reason;  // Empty for kContinue or when the agent gave none.
  enum class Kind { kAsked, kContinue } kind;
  bool seen = false;      // Dismissed or opened: only the dot remains.
};
class AgentNotices {
  void AgentStarted(const std::string& space_id, bool continued);
  void SetNeedsPerson(NeedsPerson);
  void ClearNeedsPerson(const std::string& space_id);
  void MarkSeen(const std::string& space_id);
  std::vector<NeedsPerson> Cards(BrowserWindowInterface* window) const;  // Unseen, newest first.
  std::vector<std::string> Dots(BrowserWindowInterface* window) const;   // Every unresolved one.
  ...RegisterOnChanged, RegisterOnStarted
};
```

`Cards` and `Dots` leave out the Space that `window` shows, and are empty for a window that is not `visible_space()`. So exactly one window shows a notice at any time, and it moves along when the person switches.

`LocalAgentService` is the only caller of the first three. The cloud path is untouched.

### 4.1 Which events need the person

Only these two:

| Event | Card |
| --- | --- |
| The agent calls `request_takeover` (`task.interrupt` applied in `kAgent` or `kHandedBack`) | Yes, with its reason |
| A returning agent waits for Hand back (section 2.3) | Yes, fixed text |

Everything else shows nothing: a sign-in page, an error, a page dialog, a slow page, the task finishing, the program going away, a refused request, `NAME_IN_USE`. The person pressing Take over themselves shows nothing either.

### 4.2 When it clears

- Hand back, Stop, the Space closes, or the session ends for any reason: card and dot go.
- Dismiss, or the person opens the Space by any route (`visible_space()` becomes it): `seen`. The card goes. The dot returns if they leave the Space without handing back.
- Never by a timer.

### 4.3 No nagging

- A new request after Hand back is a new card. That needs the person's Hand back each time, so an agent cannot loop on it.
- A session that drops and comes back: a card for the same Space within 10 minutes of the last one (`last_card`) starts as `seen`, so only the dot shows.
- Start notice: not repeated for the same Space within 10 minutes (`last_start_notice`).

## 5. Notices: views

New `views/agent_notice_controller.{h,cc}`, owned by `BrowserView` and created and destroyed beside `agent_control_controller_`; and `views/agent_notice_view.{h,cc}`. Modelled on `AgentControlWindowController` and its overlay: a last child of `BrowserView` with its own layer, taking events only inside its own bounds.

Why not a bubble or a toast: a bubble is a window of its own (activation, Wayland popups, order), and the upstream toast sits in the middle of the page edge, belongs to a tab, and people can turn it down with `kToastAlertLevel`.

### 5.1 Place

- Below the toolbar, 8 px under it, its end edge aligned with the end edge of `toolbar_->spaces_button()`, at least 8 px from the window edge. If the button is hidden, align with the toolbar's end.
- Width `min(320, window width - 16)`. Views mirror it for right-to-left, so it sits at the top left there, under the button. Convert the button's rect as `EnsureSpacesOverview` does.
- The controller places it again on `BrowserView` bounds changes and after toolbar layout. The sidebar, open or collapsed, does not matter: the card hangs on the other side.
- When a card and a start notice are both there, the start notice is below the card.
- While the Spaces overview is open the views are hidden. The overview shows the dots.
- The agent control overlay is also a last child. The notice must be above it: re-add order is handled by the controller calling `ReorderChildView(notice, children().size())` when it shows. The overview stays above both.

### 5.2 Start notice

One line, `STYLE_BODY_5`, `kColorSysOnSurfaceSubtle` on `kColorSysSurface`, 1 px `kColorSysTonalOutline`, 8 px corners, no shadow, no icon, no buttons. The name is cut with an ellipsis.

| Case | Text |
| --- | --- |
| New Space | Agent started "Book the 9am train" |
| Continued at once | Agent continued "Book the 9am train" |
| Several within 1 second | 3 agents started |

- Waits 1 second to gather starts, fades in (150 ms), stays 4 seconds, fades out (300 ms). With reduced motion it appears and goes without fading. A pointer over it does not hold it.
- It never takes focus, is not focusable and lets clicks through (`SetCanProcessEventsWithinSubtree(false)`).
- Screen reader: `AnnouncePolitely` once with the same text.
- **Not shown** when: the person is in that Space (its bar says it), the window is full screen or not on screen, or a further task starts in a Space whose agent is still connected. It is then dropped, not saved for later. A Space that waits for Hand back gets a card instead.
- A new line that arrives while one is showing replaces it and starts the 4 seconds again.

### 5.3 Card

One Space:

```
 ┌──────────────────────────────────┐
 │ ● Agent needs you              ✕ │  STYLE_BODY_3_MEDIUM
 │ Book the 9am train               │  one line, ellipsis
 │ The agent says: "Please sign in  │  STYLE_BODY_5, subtle, up to 3 lines
 │ to the train site"               │
 │                    [ Open Space ]│  MdTextButton, tonal
 └──────────────────────────────────┘
```

- Same surface as the control bar (`kColorSysSurface`, 12 px corners, `kColorSysOutline`), with a soft shadow, and a dot in `kColorSysPrimary`. These colour ids follow light, dark and high contrast.
- No reason given: that line is left out. `kContinue`: "An agent wants to continue here. Open the Space and press Hand back to allow it."
- **The agent's text is untrusted.** The title is fixed text of ours and always the first line. The reason always follows "The agent says:" and is in quotation marks. Both name and reason went through `SanitizeDisplayText`, are shown with plain `views::Label`, never `StyledLabel`, and hold no links. Put U+2068 before and U+2069 after each inserted text, so a right-to-left name cannot reorder our words. `SetTooltipText` gives the full text when it is cut.

Several: one card, not a pile.

```
 │ ● 2 agents need you            ✕ │   ✕ dismisses all
 │ Book the 9am train        [Open] │   name, then the reason, one line each
 │ "Please sign in"                 │
 │ Compare prices            [Open] │
 │ "Choose a size"                  │
```

At most 3 rows, newest first, then a text button "Show all in Spaces" that opens the overview.

- **Open Space** calls `window_switcher()->SwitchTo(window)`. The bar in that Space then shows Hand back. It does not hand anything back.
- **Dismiss** calls `MarkSeen` for the Spaces in the card. It does not answer the agent.
- Not focused when it appears. The card is an `AccessiblePaneView`, added to `BrowserView::GetAccessiblePanes` after the toolbar when visible, so F6 reaches it. Tab moves between the buttons. Escape inside it dismisses and gives focus back to where it was.
- Role `kGroup` with the name "Agent needs you". Announced once with `AnnounceAlert`: "Agent needs you: Book the 9am train. The agent says: ...". No second announcement when it moves to another window or is laid out again. Button names say which: "Open Space Book the 9am train", "Dismiss".

### 5.4 The dot

- **Spaces button:** an 8 px `kColorSysPrimary` dot with a 2 px `kColorToolbar` ring at the top end corner, a child view added to the button in `ToolbarView`, set with `ToolbarView::SetSpacesAttention(int count)`. It is there while `Dots(window)` is not empty, so also while the card shows. Tooltip and accessible name become "Spaces, 1 agent needs you" or "Spaces, 2 agents need you".
- **Overview:** on the tile, the same dot before the name, and "Needs you" in place of the profile label. The tile's accessible name ends with ", needs you". `TileView::Refresh` reads it, and `SpaceOverviewView` refreshes on `RegisterOnChanged`.

### 5.5 Window states

| State | Start notice | Card |
| --- | --- | --- |
| Person already in that Space | None | None. The bar shows it (5.6). |
| Full screen by a page (video) | Dropped | Held until full screen ends. Not over a video. |
| Full screen by the person (F11) | Dropped | Shown at the top end corner, also when the toolbar is hidden |
| Minimized or no window on screen | Dropped | Held. Shown when a Space is on screen again |
| Narrow window | Shrinks | Shrinks. Buttons keep their size |
| Several windows | Only in the visible Space | Same |
| Popup or app windows | None | None |

Page full screen is `FullscreenController::IsWindowFullscreenForTabOrPending()`.

### 5.6 The bar inside the Space

`ControlView` gets `std::u16string person_note`, set only by the local service. In `Present()` for `kPerson`, a non-empty note is the detail text:

- asked: `The agent says: "Please sign in"` (or, without a reason, "The agent asked you to take over")
- continue: `An agent wants to continue here. Press Hand back to allow it.`

The status stays "You are in control", the button Hand back. Stop during `continue` ends the session and leaves the Space blocked for the next one as before.

## 6. MCP server

### 6.1 Sessions

`LocalConnection` holds a map of sessions by name key (the same rule as 2.1; `toLowerCase` for folding). Rare folding differences end in `NAME_IN_USE`, not in a wrong Space.

- `openSession(name)`: returns the live session of that name, or opens a stream and then `POST /product/spaces/create`. A stream whose create fails is released, so it does not use up one of the 8.
- `fetch` picks the token by `spaceId` in the body (commands, control view). `/product/runtime` and `/product/control/view` carry it already.
- Local `listSpaces` asks each live session and joins the answers.
- `live`, `fault`, `check`, `settle`, `release` take the session number a task holds in `task.connection`. `Stop` on one name leaves the others working.
- `createTask` (local) uses the create answer directly instead of `resolveSpace`. The `creating` mutex stays.

### 6.2 Tools

| Tool | Local change |
| --- | --- |
| `task_create` | `name` required. In cloud mode it stays optional: `registerTools` builds the schema from `session.local`. Answer adds `continued`, `control` (`agent` or `human`), and `pages` (id, title, address) when it continues at once. Those pages count as opened by the task, no `adopt` needed. After a wait for Hand back they need `adopt`, as today. |
| `request_takeover` | Sends the reason to the browser with `task.interrupt` through `this.command`, not `task.handle.interrupt`, which has no parameters. The SDK stays as it is. `reason` max is 200 in local mode. |
| `control_status` | New optional `waitSeconds`, 0 to 25, local only. Waits with the held view until the phase changes, then answers. |
| `resume_control` | No change. It reports only. |
| `task_list` | Lists the tasks of all sessions of this server, with the Space's name. |
| `task_stop` | Releases only that name's session. |

`task_create` texts:

- New: `Task ... ("Book the 9am train") started in a new Space. The user is not looking at it. Next: page_open.`
- Continued: `... continues in its open Space. Open pages: ... Next: page_snapshot.`
- Waiting: `... has an open Space, but the user has used it since. They have to open it and press Hand back first. Tell them, then call control_status with waitSeconds 25.` In this case the call **succeeds** with `control: "human"` and `observedHuman` set, so page tools fail with `PERSON_IN_CONTROL`.

### 6.3 How the agent waits

`request_takeover` returns at once, as today. A tool call cannot stay open for minutes: clients end calls after about a minute. So:

1. `request_takeover` with a reason. The browser shows the card.
2. The agent tells the user in the chat what is needed.
3. It either ends its turn, or calls `control_status` with `waitSeconds: 25` a few times. The text says to stop after about 5 minutes and leave it to the user.
4. When control is back: `page_snapshot`, then go on.

The task stays active meanwhile. There is no time limit in the browser: the lease does not run out while the stream is open.

### 6.4 Texts to change

- `MCP_LOCAL_INSTRUCTIONS`: Space opens in the background; use one name per piece of work and the same name to go on with it; use another name for unrelated work; call `request_takeover` only when the user has to do something, because it interrupts them; how to wait.
- `LOCAL_DESCRIPTIONS`: `task_create`, `request_takeover` ("Shows the user a small notice with your reason. Plain text, no secrets."), `control_status`.
- `ENDED.stopped_by_user`: "The user stopped the agent. Do not start again unless they ask you to."
- `HTTP_ERRORS`: `INVALID_NAME`, `NAME_IN_USE`, `TOO_MANY_SPACES`.

## 7. Default browser bar

`kMigratedDefaultBrowser` is off by default, so `DefaultBrowserInfoBarManager` makes the bar when a tab is inserted. That is before the Space is bound, so the binding cannot be asked.

- `SpaceWindowSwitcher::WasOpenedHidden(window)` returns the `opened_hidden` flag from 3.1. It is set before the first tab and never cleared.
- `DefaultBrowserSurfaceManager::IsBrowserValidForShowing` returns false for such a window. This also stops the bubble variant and keeps agent windows out of the "last window closed" count.
- A tracker can already have accepted the window before the flag was set. So `OnTabStripModelChanged` also checks the tab's window (`tabs::TabInterface::MaybeGetFromContents`) before it makes a bar.
- The migrated path is not covered. Leave a comment there.

Both files are covered by the `chrome/browser/ui/startup/` path of patch 0750.

## 8. Files

| Area | Files |
| --- | --- |
| New | `cc/local_agent/agent_space_watcher.{h,cc}`, `cc/agent_control/agent_notices.{h,cc}`, `agent_notices_unittest.cc`, `views/agent_notice_controller.{h,cc}`, `views/agent_notice_view.{h,cc}`, `views/agent_notice_browsertest.cc` |
| Service | `cc/local_agent/local_agent_service.{h,cc}`, `local_agent_protocol.{h,cc}`, tests beside them |
| Spaces | `cc/spaces/space_window_switcher.{h,cc}`, `space_browser_service.{h,cc}` |
| Bar | `cc/agent_control/control_view.h`, `control_presentation.cc` |
| Window | `chrome/browser/ui/views/frame/browser_view.{h,cc}`, `toolbar/toolbar_view.{h,cc}`, `views/space_overview_view.cc` |
| Default browser bar | `default_browser_surface_manager.cc`, `default_browser_infobar_manager.cc` |
| Build | `BUILD.gn` of `cc/`, `views/` and the test targets |
| MCP | `apps/cli/src/mcp/{local-connection,session,server,control-plane}.ts` |
| Docs | `apps/cli/docs/mcp.md`, `apps/cli/README.md` |

Paths are already covered by `chromium/layout.json` (overlay for `cc/` and `views/`, patches 0500 and 0750). Run `source-layout.py export` and `check` after the build.

Texts in views are literals, as in the control bar and the overview. The settings texts stay true and do not change.

Order that keeps things testable: protocol and reuse (1, 2), hidden opening (3), MCP (6), notices (4, 5), default browser bar (7).

## 9. Tests

**Unit** (`cloud_chrome_unit_tests`)

- `NameKey`: case, spaces, bidirectional characters, empty, 80 and 81 characters, two long names with the same start.
- `Admit`: the new `task.create` rows. All page commands still refused in `kPerson`.
- `AgentNotices`: cards and dots per window, seen, cleared, order, the 10 minute rule with a mock clock.
- `Present()` with a note.

**Browser** (`LocalAgentBrowserTest`, new `AgentNoticeBrowserTest`). `ShowsTheSpaceOnce` becomes `NeverShowsTheSpace`. `HowSessionsEnd` and the `{}` create bodies change.

- Never shown: `visible_space()` and the active window stay the person's through create, open, snapshots, takeover request and finish. The agent window's `IsVisible()` is false throughout. The page size matches. The first `SwitchTo` has the current frame, and maximized when that is.
- Section 3.2: each of the five points.
- Reuse: same name after finish, after the client left, other case and spaces; same Space id; higher epoch; snapshot required first; old token and task id refused.
- Not reused: an ordinary Space renamed to that name; after the profile setting changed; after the Space closed; after the setting went off and on.
- `NAME_IN_USE`, also for two requests at the same moment. Two names on two sessions, Stop on one.
- Waits for Hand back: after a click, typing, address bar navigation, a new tab, Stop, and leaving during takeover. Not after scrolling or only looking. While waiting, `pages.list`, `page.snapshot` and `pages.create` are refused and the answers hold no title or address. Reconnecting does not get around it.
- Rename by the person stays, and the old name still matches.
- Start notice: shown once, gone after its time, not for a second task, not in that Space, one line for several. Focus stays in the page.
- Card: text, markup shown as text, long name and reason, Open, dismiss, dot on button and tile, cleared by Hand back, Stop, close and session end. Not when in that Space. Dot after leaving. Moves with a switch. Full screen by page and by person. Overview open. 400 px window. Right-to-left. F6 and Escape. Accessible names and one announcement.
- Default browser bar: shown in a normal window, not in own-profile and shared-profile agent windows, nor in a tab opened there later.

**MCP** (`bun run test:mcp`): `fake-local-browser.ts` keeps several sessions, names and records, protocol 2. Tests: name required locally and optional in cloud mode, two names at once with the right token each, same name reuses the session, continue, wait for Hand back, `NAME_IN_USE`, reason sent, `waitSeconds`, Stop on one of two, version 1 browser refused. Under Bun and as the bundle under Node.

**Real browser**, private Sway on Xvfb with a throwaway profile: extend `tests/integration/local-agent-e2e.ts` (create, finish, continue with a second MCP process). By hand with screenshots, light and dark: start notice, card for one and three, dot, overview, first switch. Check with `swaymsg -t get_tree` that the agent window is absent and that focus did not change until the switch.

Cannot be tested here: macOS, a real screen reader. The README must say so.

## 10. Docs

`apps/cli/docs/mcp.md`: rewrite "Sessions" (names, one session per name, what happens on return, waiting for Hand back), the intro of the local section ("in the background"), the tool table (`task_create`, `control_status`, `request_takeover`), troubleshooting for `NAME_IN_USE`, `TOO_MANY_SPACES` and `BROWSER_VERSION`. `apps/cli/README.md`: the sentence about the new Space.

## 11. For the user to decide

The implementer builds the default.

| Question | Default | Other choice |
| --- | --- | --- |
| An agent asks for a name whose Space you have used, stopped, or still control | Same Space, but it sees nothing until you press Hand back | Continue at once (less secure), or open a second Space |
| You signed in during a task and handed back. The task ends. A later agent uses the same name and you did not touch the Space since | Continues at once, with that sign-in | Ask for Hand back every time you have ever had control there. Safer, one more click per return |
| The browser is minimized when an agent needs you | The card waits until you look at the browser | A system notification |
| You close your last window while agents' Spaces you never opened are left | They close too and the browser quits | Keep the browser open and show one of them |
