# Agent Spaces: named, reused, in profiles you allow, never shown by themselves, and quiet notices

Status: built and checked on Linux, 2026-12-25; what was checked is in [README.md](README.md). The text below was written before the build, so claims about existing code came from reading it. Points marked **VERIFY** needed a run.

Builds on `../02-local-agent-space/DESIGN.md` (commit e8a5f4a). What is not mentioned here stays as it is there. Replaced there: 2.5 (body of the create request), 4.2 (sharing a profile), 4.3 (showing the Space once), the shared-profile half of "Restart" in 3, the `SHARED_PROFILE_MISSING` error, and in 8 the "Profile for agents" menu.

Paths under `chrome/` and `ui/` are in `/data/chromium-160/src`. Paths under `apps/` and `tests/` are in this repo. `cc/` is short for `chrome/browser/cloud_chrome/`, `views/` for `chrome/browser/ui/views/cloud_chrome/`.

## 0. Summary

- Every agent Space has a name. The same name continues in the same Space while that Space is open, also for a later agent program.
- Inside the browser one session is still one stream, one Space, one lease. The MCP server opens **one session per name**, so one agent can work on several names.
- If the person used the Space after the agent left, pressed Stop, or still had control, a returning agent gets the same Space but cannot see or do anything in it until the person presses **Hand back**.
- **Each profile has a switch, "Agents can use this profile", off at first.** It replaces the single "Profile for agents" menu. An agent sees the names of switched-on profiles only, and may choose one or ask for an empty profile. If it does not choose: the one that is on, or the one the person used last, or with none on the empty profile of today. The answer says which.
- An agent Space opens hidden and stays hidden. Only the person switches to it.
- Start: one line of text under the Spaces button for 4 seconds, ending in the profile's name when the Space uses one of the person's profiles.
- Agent needs the person: a small card under the Spaces button with the name, the profile, the agent's reason, Open Space and a dismiss button. After dismissal a dot stays on the Spaces button and on that Space in the overview until it is resolved.
- Both are ordinary child views of the browser window, not separate windows, so they cannot take focus or raise anything.

**Section 1 is the contract between the browser and the MCP server.**

## 1. Protocol, version 2

`kProtocolVersion` (`cc/local_agent/local_agent_protocol.h`) and `LOCAL_PROTOCOL_VERSION` (`apps/cli/src/mcp/local-connection.ts`) become 2. `/local/v1/info` lists `protocolVersions: [2]`. The route prefix `/local/v1/` stays: it is the address, not the version. Version 1 is not kept, because the browser and the MCP file ship together.

| Mismatch | What happens (existing path) |
| --- | --- |
| New MCP file, old browser, or the reverse | `find()` sees that its version is not listed and fails with `BROWSER_VERSION`: "Update CloudChromium and this MCP server so that they match." No session is opened. |
| A client skips `/info` | `POST /local/v1/session` answers 426 `UNSUPPORTED_PROTOCOL`. The text is now built from the constant ("This browser speaks version 2."). |

### 1.1 `POST /product/spaces/create`

Body: `{"name": "Book the 9am train", "profile": "Work"}`.

| Key | Meaning |
| --- | --- |
| `name` | Required. |
| `profile` | Optional string: the id or the name of a profile from 1.4. |
| `emptyProfile` | Optional, only `true`: a new empty profile, even when profiles are switched on. |

`profile` together with `emptyProfile`, a wrong type or any other key: 400 `INVALID_ARGUMENT`. A request still cannot name a Space.

Answer 200: the present body plus these fields.

```json
{"spaceId":"...","runtimeState":"running","runtimeGeneration":1,
 "lease":{"holder":"agent","epoch":4,"runtimeGeneration":1},
 "name":"Book the 9am train","continued":true,"waitingForPerson":false,
 "profile":{"kind":"shared","id":"p-4be01c77","name":"Work"},
 "profileChosenBy":"space",
 "availableProfiles":[{"id":"p-4be01c77","name":"Work"},{"id":"p-90d2aa15","name":"Shop"}]}
```

- `name`: the agent's name for the Space, as first given.
- `continued`: an open Space was reused.
- `waitingForPerson`: the person has to press Hand back first (section 2.3). `lease.holder` is then `human`.
- `profile`: what the Space uses. `{"kind":"empty"}` for the agent's own temporary profile.
- `profileChosenBy`: `agent` (the request named it), `browser` (the default, 2A.3) or `space` (the Space was there already).
- `availableProfiles`: the same list as 1.4, so that an agent that did not choose learns what else there is.

New errors, all with a plain message:

| Status, code | When | Message |
| --- | --- | --- |
| 400 `INVALID_NAME` | Missing, empty after cleaning, or more than 80 characters | "Give the task a name of 1 to 80 characters." |
| 409 `NAME_IN_USE` | Another live session has this name, or is opening it | "Another agent is working under this name. Use another name, or wait until it has finished." |
| 409 `PROFILE_NOT_AVAILABLE` | The request names a profile that does not exist, is not switched on, cannot be offered now or does not load | "No profile called \"Work\" is available to agents." The answer is the same in every case, so it does not reveal a profile that is off. |
| 409 `PROFILE_AMBIGUOUS` | Two available profiles have the requested name | "More than one available profile has this name. Use its id." |
| 409 `NAME_IN_OTHER_PROFILE` | The Space of this name is open in another profile than the requested one (2.3) | "This name is already open in another profile. Leave the profile out to go on there, or use another name." |
| 409 `NAME_NOT_AVAILABLE` | A Space of this name is open in a profile that agents may no longer use | "This name belongs to an open Space that agents can no longer use. Use another name." |
| 409 `TOO_MANY_SPACES` | 12 agent-made Spaces are open and none matches | "Too many agent Spaces are open. Ask the user to close some." |

The existing errors (`SPACE_EXISTS`, `ONBOARDING_OPEN`, `NO_WINDOW`, `SPACES_OFF`) apply to a continued Space too. `SPACES_OFF` also covers a chosen profile whose own Spaces setting is off. `SHARED_PROFILE_MISSING` goes away. `kMaxSessions` rises from 4 to 8, because one program may now hold several. The 12 is new: hidden Spaces pile up unseen, which the old "show it once" did not allow.

### 1.2 Commands

| Method | Change |
| --- | --- |
| `task.create` | `params.name` is required and must match the session's name (same rule as 2.1). Otherwise the receipt is `failed`, `INVALID_ARGUMENT`. It is now allowed while the person has control and right after Hand back: it touches no page. Page commands stay refused in both phases, so nothing else opens up. |
| `task.interrupt` | Optional `params.reason`, a string of at most 1000 bytes. Cleaned with `SanitizeDisplayText(reason, 200)`. Not a string: `INVALID_ARGUMENT`. |

`Admit()` therefore gets `task.create` in the group that is allowed in `kPerson` and `kHandedBack` whatever the epoch. Update `LocalAgentProtocolTest.Admission`. `task.interrupt` stays refused in `kPerson`: the person has control already.

### 1.3 Control view

One additive field: `waitingForPerson`, `"asked"` (after `task.interrupt`), `"continue"` (section 2.3) or absent. The held view (`sinceSequence`, `waitMs`, up to 25 s) is used as it is.

### 1.4 `GET /local/v1/profiles`

New, no token, same header and peer checks as `/local/v1/info`. No session is needed, so an agent can look before it opens anything. A token would protect nothing: any program that can reach the socket can open a session.

```json
{"profiles":[{"id":"p-4be01c77","name":"Work","isDefault":true},
             {"id":"p-90d2aa15","name":"Shop","isDefault":false}]}
```

- **Only available profiles (2A.2) are listed.** Nothing says how many others exist. An empty list means that a task gets an empty profile.
- `name` is `ProfileAttributesEntry::GetName()`, the name the person sees in Settings and the overview, through `SanitizeDisplayText(name, 80)`. No e-mail address, account, avatar, directory or path.
- `id` is `p-` and the first 8 hex characters of SHA-256 of the user data directory, a line break and the profile's directory name. It survives a rename.
- `isDefault`: what a request without a profile gets now.

`/info` stays as it is and names no profile.

### 1.5 End of a session

`sharing_changed` stays as the reason and now means: the profile's switch was turned off, or the profile was locked. No new reason. Deleting a profile closes its windows first, which gives `space_closed`.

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
  base::FilePath shared_profile;   // Empty: its own temporary profile.
  std::set<std::string> known_pages;  // Section 2.4, Tabs.
  std::string first_page;
  uint64_t epoch = 0, sequence = 0;
  bool needs_hand_back = false;    // Section 2.3.
  bool visited = false;            // The person has had it on screen.
  base::TimeTicks last_start_notice, last_card;
  std::unique_ptr<AgentSpaceWatcher> watcher;  // Only while no session holds it.
};
std::map<std::string, AgentSpace> agent_spaces_;  // By space id.
```

- Added in `OnWindowCreated` once the Space is bound. Removed only when its window closes. Turning the connection or the profile's switch off sets `needs_hand_back` and keeps the record, so the name stays taken.
- **One name is never on two agent Spaces.** The search below and the reservation of the name happen in one step on the UI thread, before a profile is loaded, whatever profile is asked for. There is one table for all profiles, not one per profile.
- **Only Spaces in this map can be matched.** An ordinary Space with the same name is never looked at: `SpaceWindowSwitcher::GetName` plays no part.
- Nothing is saved. After a browser restart nothing matches, so a new Space opens. No agent Space is left then: an empty profile is deleted, and an agent window in a shared profile is not part of session restore (2A.4).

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
| Request names no profile | Continues where the Space is, in a shared or an empty profile, even if the default is another one by now |
| Request names the profile the Space uses (or `emptyProfile` for an empty one) | Same as above |
| Request names another profile | `NAME_IN_OTHER_PROFILE`. No second Space, and the Space does not move: a window cannot change its profile. |
| Its profile's switch is off, or the profile is locked, whatever profile is requested | `NAME_NOT_AVAILABLE`, as long as the window is open. If the switch is turned on again: same Space, waits for Hand back. |
| The connection was off in between | Same Space, waits for Hand back |
| Window is closing | Not matched. New Space. |

When several lines fit, this order decides: `NAME_IN_USE`; the Space's own profile is off (`NAME_NOT_AVAILABLE`); the requested profile is not available (`PROFILE_NOT_AVAILABLE`); the requested profile is another one (`NAME_IN_OTHER_PROFILE`); waits for Hand back; continues at once. `NAME_IN_USE` comes first so that one agent learns nothing about another's profile. A failed request for a new Space leaves the name free again.

Why wait for Hand back instead of opening a second Space: the user asked for the same Space, and two Spaces with one name confuse. Why not just continue: any program of the account can ask for a name, and the Space may now hold a sign-in the person made for themselves. Hand back is the existing, explicit way to say "the agent may go on here", and it covers all three cases with one rule.

The rule is the same in a shared profile. The profile's cookies are open to every agent there anyway, but the page the person left open, with a half-written form or a private message, is not theirs to read.

What remains open, on purpose, in an **empty** profile: a person who signs in *during* a task and presses Hand back gives that sign-in to the task. A later program that uses the same name while the Space is untouched gets it too. In a **shared** profile a sign-in goes further: it stays in the profile, for the person and for every later agent under any name, also after the Space is closed. The switch's confirmation says so. Settings already say that any program of the account can use the connection. See "For the user to decide".

**Used** means, after the agent left: a mouse press, key press or touch in one of its pages, a navigation the browser itself started (address bar, reload, back), or a tab added to or moved into it. Looking, scrolling, switching to it, and closing a tab are not use. `AgentSpaceWatcher` (new, `cc/local_agent/agent_space_watcher.{h,cc}`) is a `TabStripModelObserver` with one `WebContentsObserver` per tab:

- `DidGetUserInteraction(event)`: every type except `kGestureScrollBegin`.
- `DidStartNavigation(handle)`: primary main frame and not renderer-initiated.
- tab strip `kInserted` and `kReplaced`.

The first of these sets `needs_hand_back` and the watcher stops. Loads the agent started are stopped in `End()` before the watcher starts, so they do not count. It is created in `End()` and destroyed when a session takes the Space.

`End()` sets `needs_hand_back` when the reason is `stopped_by_user`, `disabled` or `sharing_changed`, or the phase was `kPerson`. Turning a switch off sets it on idle records too. Only `HandBack()` clears it. A program that connects, drops and connects again therefore stays blocked.

### 2.4 Taking an existing Space

Split `OnWindowCreated` so that new and continued Spaces share the second half, `HoldSpace(Session&, AgentSpace&)`:

1. `BindLocalAgentSpaceForWindow(window, RandomString(32))`. For a window that has a Space of its own `GiveWindowItsOwnSpace` returns true and the id stays, so page ids stay valid too. **VERIFY** in a browser test: the id is equal before and after.
2. New runtime, new `AgentControlSession` with `LocalAgentControlBackend`, `AttachWindow`.
3. `session.epoch = record.epoch + 1`. `End()` leaves a tombstone in the lease registry and an equal epoch is refused as stale. `End()` therefore copies `epoch` and `sequence` into the record. Sequences go on rising, so the bar never drops a view as old.
4. Phase: `needs_hand_back` gives `kPerson` with the lease held by the person and `needs = kContinue`. Otherwise `kHandedBack` when there is a readable page and `kAgent` when not. Take that test out of `HandBack()` into `HasReadablePage()`. So a returning agent must take a snapshot before it acts.
5. The name is set (`SetName`) for a **new** Space only. It is the plain name, without the old "Agent: " in front. `UpdateSpaceName` goes away.
6. Tasks, receipts and token are always new. An old token or task id never works again.

**Tabs.** An agent sees tabs of its own Space only, never another window of the profile. New limit inside its Space: `IsListed` also needs the page id in `known_pages`. That set holds the tabs the agent opened, tabs those pages opened, and every tab that was there when the person pressed Hand back. In a shared profile the person can move a real signed-in tab into the Space while the agent works, from the command bar or by dragging; it stays unlisted until the next Hand back. `End()` keeps the set in the record. When the agent continues at once, it sees exactly the tabs it left. Before a Hand back that it waits for, it gets no list, title or address.

**Profile.** A Space keeps its profile for life. Whether agents may use it is read from the switch each time (`IsAvailable(record.shared_profile)`), never copied into the record. Section 2A.5 says what happens when it changes.

**Small related fix.** `SaveSpaceName` skips local agent Spaces only while bound. Also skip a window whose profile is omitted and ephemeral, or renaming an idle one leaves a useless entry on disk.

Added after review: a tab that leaves the agent's window is forgotten at once, so bringing it back does not show it before the next Hand back. A first tab in which the person has a page at Hand back is no longer the "untouched" one that `pages.create` loads into. If the person has no window left when the profile has loaded, the request fails with `NO_WINDOW`. `DeveloperToolsAvailability` is also observed while the profile is loaded, so a change ends its sessions.

## 2A. Profiles agents can use

### 2A.1 The switch

**Stored** as a new boolean in the profile's `ProfileAttributesEntry` (Local State, `profile.info_cache`): `AreLocalAgentsAllowed()` / `SetLocalAgentsAllowed(bool)`, default false, with `ProfileAttributesStorageObserver::OnProfileLocalAgentsAllowedChanged(path)`. Reasons: it can be read without loading the profile, it is deleted together with the profile, so a new profile in the same directory starts off, and it is never part of sync. A profile added from the account on another computer is off there. The main switch stays `cloud_chrome.local_agent_enabled`. Both must be on.

**Where it appears**

1. **Settings > Labs > Local agents**, in place of the menu: one row for every ordinary profile, in the usual order, with its picture, its name and a switch. All profiles are in one list, so each is one click away whichever profile is open. The list is hidden while the main switch is off; the choices are kept.
2. **The profile menu** (the picture in the toolbar), while the main switch is on: a button "Agents can use this profile: Off" or "...: On". It opens the list in 1. It changes nothing itself, so there is one place with the warning.

Not on "Customize profile" (`/manageProfile`): that route is not registered in this product, because `page_visibility.ts` hides the people section it belongs to.

**Texts**

| Element | Text |
| --- | --- |
| Main switch and its warning | Unchanged |
| List title | Profiles agents can use |
| Below it | Agents see the names of the profiles you turn on. If none is on, each agent gets an empty profile without sign-ins, which is deleted when you close its Space. |
| Row, off | WORK |
| Row, on | WORK / Agents can open and read any site you are signed in to in this profile. |
| Row, on and used | ... and " 1 agent is using it now." or " 2 agents are using it now." |
| Row that cannot be on | WORK / "Sign in to this profile first." (locked), "Not available for this profile." (supervised), or "Turned off by your organization." |
| Switch, accessible name | Agents can use WORK |
| Confirm, title | Let agents use "WORK"? |
| Confirm, body 1 | Any program running under your account on this computer can then open and read pages as you, on every site you are signed in to in this profile. |
| Confirm, body 2 | An agent that does not choose a profile may get this one. Pages it opens go into this profile's history. If you sign in to a site to help an agent, that sign-in stays in this profile. |
| Confirm, buttons | Cancel / Let agents use it |

The confirmation comes each time a switch is turned on. Turning it off asks nothing and works at once.

**Who can change it.** Only the person, on the Settings page. `cloudLocalAgentSetProfileAllowed(id, allowed)` in `CloudLocalAgentHandler` is the only writer. It takes only profiles it lists itself, and refuses when its own page is in a Space whose lease an agent holds. The attribute is not a preference, so extensions cannot reach it through `settingsPrivate`. There is no route on the socket, no command-line switch and no sync for it. Agents cannot open `chrome:` pages. Limit, as for the main switch: a program of the same account can edit the browser's files while it is closed, or use a remote debugging port if the browser was started with one.

**Moving from the released menu (e8a5f4a).** At `Start()`, if `cloud_chrome.local_agent_shared_profile` names a profile that exists and is not hidden, its switch is turned on; then the preference is cleared. That person has already confirmed the same thing, and with one profile on, agents get that profile as before. New for them: agents can now also ask for an empty profile. If the profile is gone, nothing is on and agents get an empty one. No notice. The preference stays registered for one release, so the step runs once also for late updates. Everybody else starts with every switch off.

### 2A.2 Which profiles are available

`IsAvailable(path)` in `local_agent_profile.{h,cc}` replaces `IsShareableProfile`. It is asked for the list, at the request, again when the profile has loaded and again before the window is bound.

| Never offered | Test |
| --- | --- |
| Guest, system | Not in `ProfileAttributesStorage` as an ordinary entry. Also refuse by `ProfileManager::GetGuestProfilePath` / `GetSystemProfilePath`. |
| Incognito | Has no entry. `LoadProfileByPath(incognito=false)` returns the regular profile. |
| Another agent's temporary profile, any hidden or ephemeral one | `IsOmitted()` or `IsEphemeral()` |
| Locked | `IsSigninRequired()` |
| Supervised | `IsSupervised()` |
| Being deleted | `IsProfileDirectoryMarkedForDeletion(path)` |
| Forbidden by policy | See below |

**Policy.** There is no policy made for this. Two existing ones say the same in effect and are respected: `RemoteDebuggingAllowed` = false (Local State) makes no profile available, and `DeveloperToolsAvailability` = 2 (in the profile) makes that profile unavailable. The second can be read only once the profile is loaded: if it turns up after loading, the request fails with `PROFILE_NOT_AVAILABLE` and the switch is turned off, so the profile is not named again. `IncognitoModeAvailability` = forced is caught by the browser's own `GetBrowserWindowCreationStatusForProfile`. A managed profile without these policies can be switched on like any other.

### 2A.3 Choosing

| Request | Available profiles | Result |
| --- | --- | --- |
| Name of an open agent Space | Any | That Space (2.3) |
| `profile` | It is one of them | That profile |
| `profile` | It is not | `PROFILE_NOT_AVAILABLE`. Never another one instead. |
| `emptyProfile` | Any | New empty profile. **An agent can always ask for less.** |
| Nothing | None | New empty profile |
| Nothing | One | That one |
| Nothing | Several | The one the person used last; the answer names it and the others |

- `profile` is compared with the ids first, then with the names by `NameKey`.
- **Used last** means the profile of the ordinary Space the person last had on screen, not of an agent's. The service keeps that order in memory from `window_switcher()->RegisterOnChanged`. Before there is one, and for profiles not in it: `profile.last_used`, then `GetActiveTime()`, then display order. `GetActiveTime()` alone is not enough: it is written at most once an hour.
- The default is decided once, when the request arrives. If that profile then fails to load, the request fails with `PROFILE_NOT_AVAILABLE`. It never falls back, neither to an empty profile nor to another person's sign-ins.

### 2A.4 A profile that is not open

`LoadSharedProfile` uses `LoadProfileByPath`, which shows no window, no picker and no first-run page: those come from `OpenBrowserWindowForProfile` and the startup code, which are not used. `CreateSpace` already sets `should_trigger_session_restore = false`. Four things still go wrong when an agent's window is the first of its profile, and are part of this work:

1. **It would replace the profile's saved session.** `SessionService::WindowOpened` calls `RestoreIfNecessary`, which can move the current session to "last" before it looks at that flag. The person's own tabs could then be missing the next time. The agent's window is therefore created with `omit_from_session_restore = true` (an existing parameter that `ShouldTrackBrowser` and `ExitTypeService` respect). It follows that no agent Space comes back after a restart, also not one the person used since. The pages stay in the history.
2. **The profile would open at the next start.** `ProfileManager::OnBrowserOpened` puts it on the list of active profiles. Skip normal windows that are omitted from session restore, in `OnBrowserOpened` and `OnBrowserClosed` alike, so that the counts match.
3. **Opening the profile would show the agent's window.** `OpenBrowserWindowForProfile`, links from other programs and others take `ProfileBrowserCollection::FindTabbedBrowser`. It skips windows for which `IsAgentOnly(window)` is true (3.2), so the person gets a window of their own, with their session restored.
4. **It would run the person's extensions and sync.** That is so for every open profile and stays. The profile is unloaded when its last window closes.

**VERIFY** 1 to 3 with a profile that has two saved tabs and is closed: agent works in it, browser restarts, person opens it, both tabs are there. Also that a profile that was never opened, such as one just added from the account, shows no welcome page.

The 30 s limit for opening a Space covers the load. If the request has ended by then, only a temporary profile is deleted; the person's is left alone.

### 2A.5 Changes while an agent works

| Event | What happens |
| --- | --- |
| The switch is turned off | At once: every session in that profile ends with `sharing_changed`. Running commands fail, loads the agent started stop, bar and card go. The Space stays open as the person's: the page may hold something they need. Its record waits for Hand back and answers `NAME_NOT_AVAILABLE` until the switch is on again. A request that is still loading the profile fails with `PROFILE_NOT_AVAILABLE`. What an agent has read already cannot be taken back. |
| The main switch is turned off | The same for all profiles, with `disabled` |
| The profile is locked (`OnProfileSigninRequiredChanged`) | Sessions end with `sharing_changed`. The browser closes the windows itself, and with them the records go. |
| The profile is deleted | `DeleteProfileHelper` closes the windows first: `space_closed`. If a page stops the closing, nothing is deleted and the remaining Spaces go on. The switch goes with the profile's entry. |
| The profile is renamed | Nothing ends. The new name shows in the notices, the bar and the list. Ids stay. |
| The person signs out of a site | The agent sees the signed-out page and has to ask. Nothing ends. |
| The person signs out of the CloudChromium account | Nothing ends. Sync pauses; the profile, its cookies and its switch are local. |
| The person closes their own windows of that profile | The agent goes on; its window keeps the profile open. The rule for the very last window (3.2) stays. |

### 2A.6 What an agent does in the person's profile

- **Cookies and sign-ins:** the site sees the person. The agent still has no command to read cookies, passwords or bookmarks. A login form may be filled in by the password manager when it loads. Resolved by a run: a snapshot never had the password, but it had its dots, both as the field's value and as text inside the field, so it said how long the password is. `SnapshotBuilder` now leaves out both; the field's label stays. This applies to every snapshot, also in the cloud.
- **Downloads:** the earlier design let them through in a shared profile. Now that the Space is hidden, a file could land in Downloads unseen. `ChromeDownloadManagerDelegate::CheckDownloadAllowed` refuses while an agent holds the lease of the tab's Space. Nothing is written into the profile's own download setting. The person can download there once they have control. `page_open` then reports that the address gave no page, as today. Empty profiles keep their block.
- **Permission prompts:** while an agent holds the lease, every permission is denied for that page and nothing is saved: `ChromePermissionsClient::IsActorOperatingOnWebContents` also returns true for such a tab, and `PermissionContextBase::GetPermissionStatus` then answers `ACTOR_OVERRIDE`. This also holds back a camera or location permission the person gave the site earlier. Without it, unanswered prompts would count against the site in the person's profile, and it could end up blocked for them. When the person has control everything works as normal.
- Corrected after review: refusing only while an agent holds the lease left the reason above unmet, because a page in a Space nobody has opened goes on running after the agent finishes, leaves or asks for help. Downloads and permissions are refused while an agent holds the lease **or** the window is agent-only (3.2 point 1). Pages there also cannot start another program (`HandleExternalProtocol`), whatever the person once allowed. The Settings switch handler uses the same, wider test.
- **History:** pages go into the profile's history, and to the person's other devices if history sync is on, as with any window. No separate marking. The confirmation says it.
- **Open tabs on other devices:** `CloudTabSyncService::CollectLocalSpaces` skips Spaces for which `IsAgentOnly(window)` is true. A finished Space the person has opened is published like any other. **VERIFY** the same for the "open tabs" type of account sync.
- **Take over and Hand back** do not change. During control the person acts as themselves in their own profile. Hand back gives the agent the tabs of this Space, not more of the profile: it had the sign-ins already.
- **Two agents in one profile** have separate Spaces and see only their own tabs, but share cookies: one that signs out of a site or changes a setting affects the other, and the person. The tool text says so.

## 3. Opening a Space without showing it

### 3.1 Changes

1. Delete the "Shown this once" block (`SwitchTo`) in `OnWindowCreated`. Nothing in `cc/local_agent/` may call `SwitchTo`, `Show` or `Activate`.
2. `SpaceWindowSwitcher::CreateSpace` takes a small options struct instead of `bool show`: `{bool show = true; gfx::Rect bounds;}`. With `show == false`:
   - `omit_from_session_restore = true` (2A.4).
   - `from_user_gesture = false`.
   - `initial_bounds = bounds`, `initial_show_state = kNormal`.
   - The window's state gets `opened_hidden = true` **before** the first tab is opened (section 7 needs it), and `hidden_by_adopt = true`. The second matters: `OnBrowserActivated` ignores a stray activation only for windows with that flag, and today a never-shown window does not have it.
   - No `kSpaceCreated` change: it is recorded as now.
   Found while building: the welcome guide also calls `CreateSpace` with `show == false`, for the person's own Spaces, which session restore has to keep. So the struct has a second flag, `for_agent`, which implies hidden; everything above hangs on it, and `show == false` alone behaves as before.
3. The service passes the anchor window's `GetBounds()`, or `GetRestoredBounds()` when it is full screen. The window sizer would otherwise add its 10 pixel tile offset. `GetBounds()` of a maximized anchor gives the page the size the person would see.
4. First appearance needs no code: `SwitchTo` → `Adopt(match_frame=true)` gives the window the current frame or maximized state and then shows it.

Page size: the first layout of a `BrowserView` runs although the window was never shown; only later ones are put off, and not when the size changed or the contents have no size. If a snapshot test shows a page of size 0, call `DeprecatedLayoutImmediately()` once after creation. Loads and rendering: binding the Space makes `ShouldKeepSpaceLive` true, which holds a capturer on each tab. That is the same mechanism as for a hidden Space, but those had been shown once. **VERIFY** for a never-shown window: `innerWidth/innerHeight` match the anchor's page area, `document.visibilityState` is `visible`, a lazy-loaded image and a `requestAnimationFrame` page finish, and the overview has a thumbnail.

| Platform | Expectation | Check |
| --- | --- | --- |
| Wayland (Sway) | The surface is never mapped, so the compositor cannot focus or tile it. Found in the real run: with no configure event the frame was held for good and rAF pages stopped after one frame. `WaylandFrameManager` now answers the frames of a window that was never shown as not presented (patch 0870). A window that was shown and hidden again keeps the upstream handling, so after the person has looked at an agent's Space and left it, its rAF pages pause until it is on screen again (reading it still works). Changing that too would break an upstream test (crbug.com/582622866). | Real run |
| X11 | Not mapped. Patch 0760 covers a hidden window that is shown later. | Browser tests on Xvfb, plus focus check |
| macOS | Not ordered in, no Dock or Mission Control entry. | Cannot be tested here. Say so in the README. |

### 3.2 Other ways an agent window could appear

1. **The visible Space closes.** `OnBrowserClosed` reveals the most recently used other Space, which can be an agent's. Add `SetAutoRevealCallback(base::RepeatingCallback<bool(BrowserWindowInterface*)>)` and skip windows for which it says no. The service says no for an agent-made Space that an agent controls (`AgentControlled()`), or that was never `visited`. This test is `IsAgentOnly(window)`, reachable through `SpaceBrowserService`; 2A.4 and 2A.6 use it too.
2. **No window of the person's is left.** `CheckLastWindow` counts live agent Spaces. Count the same set as in 1, and drop its early return when no session is live. These Spaces then close with the last window, as live ones do today, and the browser quits. A result the person never opened is lost with it; so it is when they quit.
3. **`visited`** is set from `window_switcher()->RegisterOnChanged` when `visible_space()` is that window.
4. **Pages.** `window.focus()`, `alert()`, a permission prompt, HTTP sign-in, file chooser, `print()`, `window.open()` (a popup is a window of its own) and `beforeunload` in a hidden, never-shown window. None may show the window or a floating dialog. **VERIFY** each with a page in the test server. Where one does, refuse it at the delegate for a Space that is not visible, and list it in the README.
   Found by the tests: only `window.open()` on a site the person allows its pop-ups (possible in their own profile) showed the window, as a tab or a popup. `CanCreateWindow` now refuses a page whose tab is in an agent's window that is not on screen, so there "tabs those pages opened" happens only while the Space is on screen. The others showed nothing.
5. **Links from other programs.** A never-shown shared-profile window must not be picked as the last active window of its profile (`FindTabbedBrowser`, 2A.4). **VERIFY** by opening an address the way another program does, with an idle shared-profile agent Space open: it must land in the person's window. Found by the test: the startup code has its own search (`GetExistingBrowserForOpenBehavior`) that did pick the agent's window; it skips it now too.

## 4. Notices: model

New `cc/agent_control/agent_notices.{h,cc}`: a plain class, no views, owned by `SpaceBrowserService` next to `agent_control()` (`agent_notices()`), because `BrowserView` can outlive `LocalAgentService`.

```cpp
struct NeedsPerson {
  std::string space_id;
  std::u16string name;    // SpaceWindowSwitcher::GetName at the time it is shown.
  std::u16string profile; // Read when shown. "Empty profile" for a temporary one.
  std::u16string reason;  // Empty for kContinue or when the agent gave none.
  enum class Kind { kAsked, kContinue } kind;
  bool seen = false;      // Dismissed or opened: only the dot remains.
};
class AgentNotices {
  void AgentStarted(const std::string& space_id, bool continued,
                    std::u16string shared_profile);  // Empty: temporary.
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

As built, the sketch above differs: the struct is `PersonNeed` and holds the window, the profile path, the reason and the kind (names are read by the view when shown); `ClearNeedsPerson` takes `handed_back`, after which a later need is news again; there is one `RegisterOnChanged` and no `RegisterOnStarted`, with `StartLine(window)` for the starts; `Dots` returns the needs, not ids. The class takes a callback that gives the shown window and Space, so it is tested without a browser. The 10-minute times of 4.3 are kept in this class, not in the service's Space record. `LocalAgentService` has no observer of its own.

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

Corrected after review: the 10 minutes of 4.3 count from a card that was shown (announced), not from a need whose card was held back.

## 5. Notices: views

New `views/agent_notice_controller.{h,cc}`, owned by `BrowserView` and created and destroyed beside `agent_control_controller_`; and `views/agent_notice_view.{h,cc}`. Modelled on `AgentControlWindowController` and its overlay: a last child of `BrowserView` with its own layer, taking events only inside its own bounds.

Why not a bubble or a toast: a bubble is a window of its own (activation, Wayland popups, order), and the upstream toast sits in the middle of the page edge, belongs to a tab, and people can turn it down with `kToastAlertLevel`.

### 5.1 Place

- Below the toolbar, 8 px under it, its end edge aligned with the end edge of `toolbar_->spaces_button()`, at least 8 px from the window edge. If the button is hidden, align with the toolbar's end.
- As built, the start line is at most as wide as the card, and the 8 px from the window edge wins over the end alignment (the Spaces button can sit closer to the edge than that).
- Width `min(320, window width - 16)`. Views mirror it for right-to-left, so it sits at the top left there, under the button. Convert the button's rect as `EnsureSpacesOverview` does.
- The controller places it again on `BrowserView` bounds changes and after toolbar layout. The sidebar, open or collapsed, does not matter: the card hangs on the other side.
- When a card and a start notice are both there, the start notice is below the card.
- While the Spaces overview is open the views are hidden. The overview shows the dots.
- The agent control overlay is also a last child. The notice must be above it: re-add order is handled by the controller calling `ReorderChildView(notice, children().size())` when it shows. The overview stays above both.

While the find bar is open and would be under the card, the card and the line go below it (added after review).

### 5.2 Start notice

One line, `STYLE_BODY_5`, `kColorSysOnSurfaceSubtle` on `kColorSysSurface`, 1 px `kColorSysDivider` (corrected after review: the tonal outline is blue, louder than the card's grey), 8 px corners, no shadow, no icon, no buttons. The name is cut with an ellipsis.

| Case | Text |
| --- | --- |
| New Space, empty profile | Agent started "Book the 9am train" |
| New Space, one of the person's profiles | Agent started "Book the 9am train" · Work |
| Continued at once | Agent continued "Book the 9am train", with "· Work" as above |
| Several within 1 second | 3 agents started, with "· Work" only if all use that profile |

The profile is plain text in the same size and colour, no picture and no colour of its own. It is a second label, at most 100 px wide, so a long task name cannot push it out. An empty profile is not mentioned: there is nothing of the person's in it.

- Waits 1 second to gather starts, fades in (150 ms), stays 4 seconds, fades out (300 ms). With reduced motion it appears and goes without fading. A pointer over it does not hold it.
- It never takes focus, is not focusable and lets clicks through (`SetCanProcessEventsWithinSubtree(false)`).
- Screen reader: `AnnouncePolitely` once with the same text, with "in profile Work" for "· Work".
- **Not shown** when: the person is in that Space (its bar says it), the window is full screen or not on screen, or a further task starts in a Space whose agent is still connected. It is then dropped, not saved for later. A Space that waits for Hand back gets a card instead.
- A new line that arrives while one is showing replaces it and starts the 4 seconds again.

### 5.3 Card

One Space:

```
 ┌──────────────────────────────────┐
 │ ● Agent needs you              ✕ │  STYLE_BODY_3_MEDIUM
 │ Book the 9am train               │  one line, ellipsis
 │ Work                             │  STYLE_BODY_5, subtle
 │ The agent says: "Please sign in  │  STYLE_BODY_5, subtle, up to 3 lines
 │ to the train site"               │
 │                    [ Open Space ]│  MdTextButton, tonal
 └──────────────────────────────────┘
```

- Same surface as the control bar (`kColorSysSurface`, 12 px corners, `kColorSysOutline`), with a soft shadow, and a dot in `kColorSysPrimary`. These colour ids follow light, dark and high contrast.
- The profile line is the profile's name, or "Empty profile". Here it is always shown, because the person may be about to sign in: in "Work" the sign-in stays, in an empty profile it goes with the Space.
- No reason given: that line is left out. `kContinue`: "An agent wants to continue here. Open the Space and press Hand back to allow it."
- **The agent's text is untrusted.** The title is fixed text of ours and always the first line. The reason always follows "The agent says:" and is in quotation marks. Both name and reason went through `SanitizeDisplayText`, are shown with plain `views::Label`, never `StyledLabel`, and hold no links. Put U+2068 before and U+2069 after each inserted text, so a right-to-left name cannot reorder our words. `SetTooltipText` gives the full text when it is cut.

Several: one card, not a pile.

```
 │ ● 2 agents need you            ✕ │   ✕ dismisses all
 │ Book the 9am train · Work [Open] │   name and profile on one line, then the reason, wrapped
 │ "Please sign in"                 │
 │ Compare prices · Empty profile   │
 │                           [Open] │
 │ "Choose a size"                  │
```

The profile beside a name is at most 100 px wide, as in 5.2; our own words "Empty profile" are always shown whole (a run showed "Empty profi...").

At most 3 rows, newest first, then a text button "Show all in Spaces" that opens the overview.

- **Open Space** calls `window_switcher()->SwitchTo(window)`. The bar in that Space then shows Hand back. It does not hand anything back.
- **Dismiss** calls `MarkSeen` for the Spaces in the card. It does not answer the agent.
- Not focused when it appears. The card is an `AccessiblePaneView`, added to `BrowserView::GetAccessiblePanes` after the toolbar when visible, so F6 reaches it. Tab moves between the buttons. Escape inside it dismisses and gives focus back to where it was.
- Role `kGroup` with the name "Agent needs you". Announced once with `AnnounceAlert`: "Agent needs you: Book the 9am train, profile Work. The agent says: ...". No second announcement when it moves to another window or is laid out again. Button names say which: "Open Space Book the 9am train", "Dismiss".

Added after review: with focus or the pointer in the card a new request goes below the others, and the focused button stays focused. Every request is shown whole, on the card and in the bar of 5.6. Alt+S skips agent-only Spaces that do not need the person. The profile menu's close button names the agents' Spaces apart from the person's windows, short enough to show whole: "Close profile and 2 agent Spaces", or "Close 2 windows and 2 agent Spaces". The menu's agent button opens `labs?localAgents=<profile directory>`, and the page scrolls to the list and focuses that switch.

### 5.4 The dot

- **Spaces button:** an 8 px `kColorSysPrimary` dot with a 2 px `kColorToolbar` ring at the top end corner, a child view added to the button by `AgentNoticeController`, which also sets the tooltip and name (as built; `ToolbarView` is not changed, so there is no `SetSpacesAttention`). It is there while `Dots(window)` is not empty, so also while the card shows. Tooltip and accessible name become "Spaces, 1 agent needs you" or "Spaces, 2 agents need you".
- **Overview:** on the tile, the same dot before the name, and the profile label becomes "Needs you · Work". The label itself exists (`ProfileDisplayName`). For a temporary profile it reads "Empty profile" instead of the internal name "Agent". The tile's accessible name ends with ", needs you". `TileView::Refresh` reads it, and `SpaceOverviewView` refreshes on `RegisterOnChanged`.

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

`ControlView` and `Presentation` also get `std::u16string profile`, set only by the local service. The bar draws it after the status in the subtle colour, in every phase: "Agent is in control · Work", "You are in control · Empty profile". It is a separate label, so status, detail and announcements keep their texts; the bar's accessible description names it.

## 6. MCP server

### 6.1 Sessions

`LocalConnection` holds a map of sessions by name key (the same rule as 2.1; `toLowerCase` for folding). Rare folding differences end in `NAME_IN_USE`, not in a wrong Space.

- `openSession(name, profile)`: returns the live session of that name, or opens a stream and then `POST /product/spaces/create`. A stream whose create fails is released, so it does not use up one of the 8. If the live session of that name is in another profile than the one asked for, it fails with `NAME_IN_OTHER_PROFILE` itself, by the same rule as 2.3.
- `fetch` picks the token by `spaceId` in the body (commands, control view). `/product/runtime` and `/product/control/view` carry it already.
- `listProfiles()`: finds the browser and calls 1.4. Opens no session.
- Local `listSpaces` asks each live session and joins the answers.
- `live`, `fault`, `check`, `settle`, `release` take the session number a task holds in `task.connection`. `Stop` on one name leaves the others working.
- `createTask` (local) uses the create answer directly instead of `resolveSpace`. The `creating` mutex is one per name (corrected after review), so a slow profile load for one name does not use up another call's time.
- Found while building: locally `task_create` has no `spaceId` any more (the name decides the Space). For a name whose session this server still holds, the server itself checks `NAME_NOT_AVAILABLE` and the profile errors against a fresh `/local/v1/profiles`, and `pages` lists only tabs that tasks of this session opened or adopted, so that a tab of the person's still needs `adopt`.

### 6.2 Tools

| Tool | Local change |
| --- | --- |
| `profile_list` | **New, local only** (not registered in cloud mode). No input. Answer: `profiles` as in 1.4. Text: `Profiles you may use: Work (p-4be01c77, default), Shop (p-90d2aa15). Tasks there run with the user's sign-ins.`, or `The user has not let agents use a profile. Tasks start in an empty profile without sign-ins.` |
| `task_create` | `name` required. New optional `profile` (string, 1 to 80: "Name or id from profile_list. Leave it out for the default.") and `emptyProfile` (boolean: "Start without any sign-ins. Use this when the task needs none."). Both together: `INVALID_INPUT`, nothing is sent. `emptyProfile: false` is the same as leaving it out. In cloud mode `name` stays optional and the two others do not exist: `registerTools` builds the schema from `session.local`. Answer adds `profile`, `profileChosenBy`, `availableProfiles`, `continued`, `control` (`agent` or `human`), and `pages` (id, title, address) when it continues at once. Those pages count as opened by the task, no `adopt` needed. After a wait for Hand back they need `adopt`, as today. |
| `request_takeover` | Sends the reason to the browser with `task.interrupt` through `this.command`, not `task.handle.interrupt`, which has no parameters. The SDK stays as it is. `reason` max is 200 in local mode. |
| `control_status` | New optional `waitSeconds`, 0 to 25, local only. Waits with the held view until the phase changes, then answers. It waits only while the person has control; otherwise it answers at once. |
| `resume_control` | No change. It reports only. |
| `task_list` | Lists the tasks of all sessions of this server, with the Space's name and `profile`. |
| `task_stop` | Releases only that name's session. |

`task_create` texts:

- New: `Task ... ("Book the 9am train") started in a new Space. The user is not looking at it. PROFILE Next: page_open.`
- PROFILE, chosen by the agent: `It uses the user's profile "Work", with their sign-ins.`
- PROFILE, default of several: `It uses the user's profile "Work", with their sign-ins, because they used it last. Also available: "Shop". For another one, stop this task and start one under another name.` With only one available, the text ends after "sign-ins".
- PROFILE, empty: `It uses an empty profile without sign-ins.`
- Corrected after review: for a **continued** Space in an empty profile the text is `It uses its own profile, separate from the user's. Sign-ins the user made in this Space are still there.` (2.3 says they are). Also: when the pages of a continued Space cannot be listed, the answer says so; the next step is `page_snapshot` when a look is required. A Space that continues at once is not said to have been changed by the person. `request_takeover` while the person has control already counts as done.
- Continued: `... continues in its open Space. PROFILE Open pages: ... Next: page_snapshot.`
- Waiting: `... has an open Space, but the user has used it since. They have to open it and press Hand back first. Tell them, then call control_status with waitSeconds 25.` In this case the call **succeeds** with `control: "human"` and `observedHuman` set, so page tools fail with `PERSON_IN_CONTROL`.

### 6.3 How the agent waits

`request_takeover` returns at once, as today. A tool call cannot stay open for minutes: clients end calls after about a minute. So:

1. `request_takeover` with a reason. The browser shows the card.
2. The agent tells the user in the chat what is needed.
3. It either ends its turn, or calls `control_status` with `waitSeconds: 25` a few times. The text says to stop after about 5 minutes and leave it to the user.
4. When control is back: `page_snapshot`, then go on. A task that waited from its start has no page of its own, and `page_list` is refused until a look: `page_snapshot` once (it answers `NO_PAGE`, which says so), then `page_list`, then `page_snapshot` with `pageId` and `adopt`.

The task stays active meanwhile. There is no time limit in the browser: the lease does not run out while the stream is open.

### 6.4 Texts to change

- `MCP_LOCAL_INSTRUCTIONS`: Space opens in the background; use one name per piece of work and the same name to go on with it; use another name for unrelated work; call `request_takeover` only when the user has to do something, because it interrupts them; how to wait. On profiles: a task may run in one of the user's profiles, signed in as them; do only what the user asked for there; call `profile_list` when the user names a profile; use `emptyProfile` when no sign-in is needed; do not start a task in a second profile to get around a refusal.
- `LOCAL_DESCRIPTIONS`: `task_create` (today: "starts signed out unless the user chose to share a profile"), `request_takeover` ("Shows the user a small notice with your reason. Plain text, no secrets."), `control_status`.
- `ENDED.stopped_by_user`: "The user stopped the agent. Do not start again unless they ask you to."
- `ENDED.sharing_changed`: "The user no longer lets agents use this profile. Do not go on in another profile unless they ask you to."
- `HTTP_ERRORS` and `McpErrorCode`: `INVALID_NAME`, `NAME_IN_USE`, `TOO_MANY_SPACES`, `NAME_IN_OTHER_PROFILE`, `NAME_NOT_AVAILABLE`, `PROFILE_AMBIGUOUS` ("Call profile_list and use the id."), `PROFILE_NOT_AVAILABLE` ("Call profile_list. Only the user can allow a profile, in Settings > Labs. Do not use another one without asking."). `SHARED_PROFILE_MISSING` goes.

## 7. Default browser bar

`kMigratedDefaultBrowser` is off by default, so `DefaultBrowserInfoBarManager` makes the bar when a tab is inserted. That is before the Space is bound, so the binding cannot be asked.

- `SpaceWindowSwitcher::WasOpenedHidden(window)` returns the `opened_hidden` flag from 3.1. It is set before the first tab and never cleared.
- `DefaultBrowserSurfaceManager::IsBrowserValidForShowing` returns false for such a window. This also stops the bubble variant and keeps agent windows out of the "last window closed" count.
- A tracker can already have accepted the window before the flag was set. So `OnTabStripModelChanged` also checks the tab's window (`tabs::TabInterface::MaybeGetFromContents`) before it makes a bar.
- Corrected while building the UI: the migrated path is the one this build runs. `kMigratedDefaultBrowser` is off in code, but the field trial testing config of an unbranded build turns it on, so the bar showed in agent windows. The `BrowserFilter` of the default browser spec in `chrome/browser/ui/infobars/browser_infobar_registry.cc` now leaves out windows opened hidden; `AgentNoticeBrowserTest.NoDefaultBrowserBarForAgents` checks it. The changes above stay for builds where the old path runs.

The two startup files and the registry are claimed by patch 0750.

## 8. Files

| Area | Files |
| --- | --- |
| New | `cc/local_agent/agent_space_watcher.{h,cc}`, `cc/agent_control/agent_notices.{h,cc}`, `agent_notices_unittest.cc`, `views/agent_notice_controller.{h,cc}`, `views/agent_notice_view.{h,cc}`, `views/agent_notice_browsertest.cc`, `cc/local_agent/local_agent_browsertest_base.h` (the fixture both browser test files share) |
| Service | `cc/local_agent/local_agent_service.{h,cc}`, `local_agent_protocol.{h,cc}`, `local_agent_server.{h,cc}` (route 1.4), `local_agent_profile.{h,cc}`, tests beside them |
| Profiles | `chrome/browser/profiles/profile_attributes_entry.{h,cc}`, `profile_attributes_storage.{h,cc}`, `profile_attributes_storage_observer.h`, `profile_manager.cc`; `chrome/browser/ui/browser_window/internal/profile_browser_collection.cc` |
| Settings | `ui/webui/settings/cloud_local_agent_handler.{h,cc}`, `resources/settings/labs_page/labs_page.{ts,html.ts}`, `chrome/app/settings_strings.grdp`, `settings_localized_strings_provider.cc` |
| Profile menu | `chrome/browser/ui/views/profiles/profile_menu_view.{h,cc}` |
| While an agent has control | `chrome/browser/download/chrome_download_manager_delegate.cc`, `chrome/browser/permissions/chrome_permissions_client.cc`, `cc/sync/cloud_tab_sync_service.cc` |
| Spaces | `cc/spaces/space_window_switcher.{h,cc}`, `space_browser_service.{h,cc}` |
| Bar | `cc/agent_control/control_view.h`, `control_presentation.cc` |
| Window | `chrome/browser/ui/views/frame/browser_view.{h,cc}`, `views/space_overview_view.{h,cc}` |
| Default browser bar | `default_browser_surface_manager.cc`, `default_browser_infobar_manager.cc`, `ui/infobars/browser_infobar_registry.cc` |
| Build | `BUILD.gn` of `cc/`, `views/` and the test targets |
| MCP | `apps/cli/src/mcp/{local-connection,session,server,control-plane,errors}.ts` |
| Docs | `apps/cli/docs/mcp.md`, `apps/cli/README.md` |

Paths are already covered by `chromium/layout.json` (overlay for `cc/`, `views/`, the Labs page and the handler; patches 0200, 0400, 0500, 0750 and 0800), except the two files under `download/` and `permissions/`. Add those as a new patch, `0860-agent-spaces.patch`. Run `source-layout.py export` and `check` after the build.

Texts in views are literals, as in the control bar and the overview. The settings texts are strings, as today. `IDS_SETTINGS_LOCAL_AGENTS_PROFILE_LABEL`, `_NEW_PROFILE`, `_NEW_PROFILE_NOTE` and the `_SHARE_*` strings go; the others stay true and do not change.

Order that keeps things testable: protocol and reuse (1, 2), the switch and profiles (2A), hidden opening (3), MCP (6), notices (4, 5), default browser bar (7).

## 9. Tests

**Unit** (`cloud_chrome_unit_tests`)

- `NameKey`: case, spaces, bidirectional characters, empty, 80 and 81 characters, two long names with the same start.
- `Admit`: the new `task.create` rows. All page commands still refused in `kPerson`.
- `AgentNotices`: cards and dots per window, seen, cleared, order, the 10 minute rule with a mock clock.
- `Present()` with a note and with a profile.
- The create body: `profile`, `emptyProfile`, both, wrong types, unknown keys. Profile ids are stable over a rename.
- The attribute: off for a new entry, kept over a restart, gone with the profile, observer called once per change.

**Browser** (`LocalAgentBrowserTest`, new `AgentNoticeBrowserTest`). `ShowsTheSpaceOnce` becomes `NeverShowsTheSpace`. `HowSessionsEnd` and the `{}` create bodies change. `SharedProfileIsTheUsersChoice`, `SettingsPage` and `SharedLocalSpaceProfile` use the switch. `SharedProfileOutlivesItsSession` now expects no agent window after the restart.

- Never shown: `visible_space()` and the active window stay the person's through create, open, snapshots, takeover request and finish. The agent window's `IsVisible()` is false throughout. The page size matches. The first `SwitchTo` has the current frame, and maximized when that is.
- Section 3.2: each of the five points.
- Reuse: same name after finish, after the client left, other case and spaces; same Space id; higher epoch; snapshot required first; old token and task id refused.
- Not reused: an ordinary Space renamed to that name; after the Space closed.
- Name and profile: no profile, the same one, another one, `emptyProfile`, in both directions; two requests for one name with different profiles at the same moment. After each, exactly one agent Space has the name. After a profile's switch or the main switch went off and on: same Space, waits for Hand back.
- The switch: off for every profile at first; only on after the confirmation; Cancel and Escape leave it off; the handler refuses hidden and unknown ids, and a page in a Space an agent holds; `settingsPrivate` cannot write it. Profile menu: right state, opens the list, absent while the main switch is off.
- Moving from the old menu: a shared profile, a missing one, none; runs once.
- List and errors: with two on and one off, the name of the third is in no answer, and asking for it gives the same answer as a made-up name. No list entry for guest, system, hidden, locked, supervised and deleted profiles, or with either policy set.
- Default: none, one, several; follows the person's last ordinary Space and not a visit to an agent's; `emptyProfile` with one on. A failed load gives an error and opens nothing.
- A closed profile: 2A.4, with its saved tabs, the next start, opening it from the profile menu, and a link from another program.
- 2A.5: switch off during a command, while the profile loads and while the person has control; lock; delete; rename; account sign-out. Other profiles' sessions go on.
- 2A.6: the profile's cookie is sent; another window's tab is not listed; a tab moved in is listed only after Hand back; a download is refused, and works after Take over; a permission request is denied, leaves no saved setting, and an earlier grant works again after Take over; no agent tab is published; a password field has no value.
- `NAME_IN_USE`, also for two requests at the same moment. Two names on two sessions, Stop on one.
- Waits for Hand back: after a click, typing, address bar navigation, a new tab, Stop, and leaving during takeover. Not after scrolling or only looking. While waiting, `pages.list`, `page.snapshot` and `pages.create` are refused and the answers hold no title or address. Reconnecting does not get around it.
- Rename by the person stays, and the old name still matches.
- Profile name in the start notice (shared only), card, bar and tile, also after a rename, with a long name and right-to-left.
- Start notice: shown once, gone after its time, not for a second task, not in that Space, one line for several. Focus stays in the page.
- Card: text, markup shown as text, long name and reason, Open, dismiss, dot on button and tile, cleared by Hand back, Stop, close and session end. Not when in that Space. Dot after leaving. Moves with a switch. Full screen by page and by person. Overview open. 400 px window. Right-to-left. F6 and Escape. Accessible names and one announcement.
- Default browser bar: shown in a normal window, not in own-profile and shared-profile agent windows, nor in a tab opened there later.

**MCP** (`bun run test:mcp`): `fake-local-browser.ts` keeps several sessions, names and records, protocol 2. Tests: name required locally and optional in cloud mode, two names at once with the right token each, same name reuses the session, continue, wait for Hand back, `NAME_IN_USE`, reason sent, `waitSeconds`, Stop on one of two, version 1 browser refused. `profile_list` with none and several and that it opens no session; not registered in cloud mode; `profile` by name and id; `profile` with `emptyProfile`; each profile error; the task text for each way of choosing. Under Bun and as the bundle under Node.

**Real browser**, private Sway on Xvfb with a throwaway profile: extend `tests/integration/local-agent-e2e.ts` (create, finish, continue with a second MCP process; a second throwaway profile switched on in Local State, chosen by name, then `emptyProfile`). Never use the desktop user's profiles. By hand with screenshots, light and dark: the list in Settings and its confirmation, profile menu, start notice, card for one and three, dot, overview, first switch. Check with `swaymsg -t get_tree` that the agent window is absent and that focus did not change until the switch.

Cannot be tested here: macOS, a real screen reader. The README must say so.

## 10. Docs

`apps/cli/docs/mcp.md`: rewrite "Sessions" (names, one session per name, what happens on return, waiting for Hand back), the intro of the local section ("in the background"), the tool table (`profile_list`, `task_create`, `control_status`, `request_takeover`), a new part "Profiles" (the switch, how one is chosen, the empty profile, what stays in the profile, downloads and permissions, restart) in place of the last sentence about sharing one of your profiles, troubleshooting for `NAME_IN_USE`, `NAME_IN_OTHER_PROFILE`, `NAME_NOT_AVAILABLE`, `PROFILE_NOT_AVAILABLE`, `TOO_MANY_SPACES` and `BROWSER_VERSION`. `apps/cli/README.md`: the sentence about the new Space, and that it starts signed out unless a profile is switched on.

## 11. For the user to decide

The implementer builds the default.

| Question | Default | Other choice |
| --- | --- | --- |
| An agent asks for a name whose Space you have used, stopped, or still control | Same Space, but it sees nothing until you press Hand back | Continue at once (less secure), or open a second Space |
| One profile is on and an agent does not say which profile it wants | It gets that profile, with your sign-ins | An empty profile unless it asks. Safer, but agents have to know that they can ask |
| Several are on and an agent does not say | The one you used last. The agent is told which, and what else there is | Refuse until it chooses, or let you mark one as the default |
| You had already shared a profile in the old menu | Its switch is on after the update | Off, and you turn it on again |
| An agent's Space in your own profile after a browser restart | Does not come back. The pages are in the history | Bring it back as an ordinary Space |
| Files and site permissions (camera, location) while an agent has control in your profile | Refused. They work once you take over | Allow what the profile allows |
| Company-managed profiles | Can be switched on, unless a policy forbids remote debugging or developer tools | Never offer them |
| You signed in during a task in an **empty** profile and handed back. The task ends. A later agent uses the same name and you did not touch the Space since | Continues at once, with that sign-in | Ask for Hand back every time you have ever had control there. Safer, one more click per return |
| The browser is minimized when an agent needs you | The card waits until you look at the browser | A system notification |
| You close your last window while agents' Spaces you never opened are left | They close too and the browser quits | Keep the browser open and show one of them |
