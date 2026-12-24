# First-run onboarding: implementation design

Source of truth for layout, copy and behaviour: `mockup.dc.html` in this folder. This document says what each control really does, where the mockup's words must change to stay true, and how the work splits in two. Paths are relative to `/data/chromium-160/src` unless they start with `chromium/`.

Facts marked **[code]** were read in the source. Items marked **[check]** were not proven and the builder must verify them. Nothing here has been built or run.

## 1. Decisions in short

1. A built-in page, `chrome://cloud-chrome-onboarding/`, replaces the website tab on first run. It was designed as an ordinary tab in the first window; since then it has a window of its own (see README.md, "Own window"), which replaces what is said below about its tab.
2. Every action happens at a named button press. Skip never applies the step it skips.
3. Spaces are created when the user leaves step 3 (Accounts), not step 2 (Spaces), because the profile choice is made on step 3.
4. A Space that shares sign-ins is a new window of the current profile. A Space with its own sign-ins is a new, named, visible profile plus one window.
5. Space names are saved in Local State by Space id. The profiles involved are set to reopen their last session, because otherwise the Space windows themselves do not come back.
6. The right-hand preview is always a demonstration and is labelled "Preview". It never touches real tabs.
7. Nothing starts chosen. This differs from the mockup, which starts with Personal and Work chosen and Work separate. See section 8, decision D1.

## 2. Page, registration and first-run wiring

### Files

New directories, each added to `overlay` in `chromium/layout.json`:

- `chrome/browser/resources/cloud_chrome_onboarding/`: `BUILD.gn`, `index.html`, `onboarding.css`, `onboarding.ts`, `preview.ts`, `spaces_data.ts`, `browser_proxy.ts`
- `chrome/browser/ui/webui/cloud_chrome_onboarding/`: `BUILD.gn`, `cloud_chrome_onboarding.mojom`, `cloud_chrome_onboarding_ui.{h,cc}`, `cloud_chrome_onboarding_page_handler.{h,cc}`

Browser actions go in `chrome/browser/cloud_chrome/onboarding/`, already covered by the `chrome/browser/cloud_chrome/` overlay entry.

Copy the shape of `cloud_chrome_status`: `build_webui` with plain TypeScript, a `MojoWebUIController` with a `PageHandlerFactory`, `webui_context_type = "trusted"`, CSP with `connect-src`, `frame-src` and `form-action` set to `'none'`, and a `data-ready` attribute on `body` for tests. No Lit is needed.

`IsWebUIEnabled` returns true for regular profiles only (no Incognito or Guest) and does not depend on the Cloud browsing setting.

### Registration (same places as `cloud_chrome_status`)

| File | Patch |
|---|---|
| `chrome/browser/chrome_browser_interface_binders_webui.cc` | 0600 |
| `chrome/browser/ui/webui/chrome_web_ui_configs.cc` | 0600 |
| `chrome/browser/ui/webui/BUILD.gn`, `chrome/browser/resources/BUILD.gn` | 0600 |
| `chrome/chrome_paks.gni` (two places) | 0600 |
| `tools/gritsettings/resource_ids.spec` (a free id; 3710, 3730, 3825 and 3835 are ours already) | 0600 |
| `chrome/browser/BUILD.gn` deps | 0800 |

### First run

`StartupTabProviderImpl::GetDistributionFirstRunTabs` already inserts `cloud_chrome::GetFirstRunLandingUrl()` first **[code]**. Only `kFirstRunLandingUrl` changes, to `chrome://cloud-chrome-onboarding/`. Unchanged:

- `--cloudchromium-first-run-url=<url>` still replaces the page, and still opts a `--force-first-run` run in.
- `--force-first-run` without that switch shows no landing tab.
- `IsChromeFirstRun()` is true only for the first launch of a user data directory, so existing users do not see it after an update.

Update the comments in `first_run_landing.h` and patch 0750 that call it a website.

### Opening it again

Add one link on `chrome://settings/labs`: "Show the welcome guide". The page uses plain `chrome://` links already. The address can also be typed. An app menu item is cut (section 9).

## 3. Page behaviour

- Left column and preview follow the mockup: 500px column, 7-segment rail, 720x520 card, `.in` animation, reduced-motion handling, 3px focus outline.
- Under 1220px wide the preview hides and the left column centres. The mockup only defines 1280x800, and first windows can be smaller.
- Fonts: no network from a `chrome://` page. Use `system-ui`. Bundling Space Grotesk and Inter is a cut.
- The rail moves between steps freely and never applies anything. Going to a later step by the rail counts as skipping.
- Focus moves to the step's `h1` on each step change. Progress and errors go in an `aria-live="polite"` line.
- State such as the current step is kept in the page only. A reload starts at step 1 but shows real state from `GetState` (Spaces already created, signed in, answers given).
- Preview caption: "Preview". Fake accounts such as `you@home.example` stay inside the card only.
- All text is user-visible English in the page, as in `cloud_chrome_status`. All dynamic strings are set with `textContent`.

## 4. What each step does

### Step 1, Import

`GetState` returns the sources found by `ImporterList::DetectSourceProfiles`. Linux finds Firefox profiles, and macOS finds Safari and Firefox **[code]**. One tile per detected source. Several Firefox profiles give several tiles with the importer's own names. "Bookmarks file" and "Start fresh" are always shown. A browser that is not found is not shown.

Each tile gets a small line listing what will come across, built from the source's supported items: bookmarks, history, saved passwords, form data. Firefox on macOS has no password import **[code]**, so the line omits it. Search engines and the home page are never imported, because they would change the user's settings.

Primary press, in this order:

1. If "Make this my default browser" is on, call `SetDefaultBrowser`. The toggle itself changes nothing. When the browser is already the default, the row reads "Cloud Chromium is your default browser" with no toggle. When policy or the platform forbids it, the row is hidden.
2. If a source is chosen, call `StartImport`. The button shows progress and the step stays until `OnImportFinished`.
3. Success moves on. Failure stays, shows the reason, and the primary becomes "Continue".

Details:

- Import uses `ExternalProcessImporterHost` with a `ProfileWriter` on the page's profile, as `import_data_handler.cc` does. Clear the observer when the page goes away; the import itself continues.
- Success means at least one item finished. This is the rule Settings uses.
- "Bookmarks file" opens `ui::SelectFileDialog` for `.html`. Cancelling is not an error.
- Safari can fail because macOS protects its files. Message: "Could not read Safari's data. Export your bookmarks from Safari, then choose Bookmarks file."
- An imported source shows "Imported" and cannot be run again from this page, which avoids duplicates when the user goes back.
- Default browser follows `settings_default_browser_handler.cc`: `DefaultBrowserManager`, controller `OnAccepted`, then `UpdatePrefsForDismissedPrompt` and `CloseAllPrompts`. Report the state read back afterwards, because the user can refuse the macOS system dialog.
- Import always goes to the current profile. If the first Space is not the one the user wanted it in, that is not fixable here.

### Step 2, Spaces

Only records choices in the page. The browser is not called.

- Primary: "Continue with N Spaces" (mockup: "Create N Spaces"). The press does not create anything, so the button must not say it does. It is disabled at zero; Skip is there for that.
- Spaces already created by this page are shown as "Created" and cannot be unticked. The page never closes a window or deletes a profile.

### Step 3, Accounts

The first chosen Space in fixed order (Personal, Work, Study, Side project) uses "Your main sign-ins". Others start on "Same as <main>" and can switch to "Its own sign-ins". The footer text about browser profiles stays.

New line above the button: "Your Spaces and their tabs reopen each time you start Cloud Chromium. You can change this in Settings, On startup."

Primary: "Create N Spaces". It sends `CreateSpaces` once. Controls are disabled until the reply. Section 5 has the full order.

Skipping step 3 after choosing on step 2 creates nothing. The ready step then says "No Spaces were created. You can make them from the Spaces button."

### Step 4, Switch

Preview only, as in the mockup, using the chosen Spaces (or Personal and Work as an example if none). Shortcut text is "hold ⌥ and tap S" on macOS and "hold Alt and tap S" on Linux. Dragging a tab onto a Space and reordering Spaces are real features of the overview **[code]**.

The status line reads "In the preview you are in X" so it does not claim that the user's real window changed.

### Step 5, Cloud

A `chrome://` page cannot move to the cloud, so "Move this tab to cloud" animates the preview only. Two honest changes:

- Button: "Try it in the preview". Result: "In the preview, this tab now runs in the cloud. Note the Cloud label by the address." The "Bring back" button says "this Mac" on macOS and "this computer" on Linux.
- A real toggle below, off by default: "Turn on Cloud browsing", with "Off unless you choose it. You can change it in Settings, Labs."

The toggle calls `SetCloudBrowsingEnabled` at once and shows the value read back. It writes `cloud_chrome.browsing_enabled` for the page's profile and every profile this page created.

**No relaunch and no new window are needed.** The pref is read live **[code]**: the tab menu checks it each time it is built, `CloudTabHelper::CanMove` checks it per call, and the sidebar status button observes it. The command bar's cloud rows are built from the pref when their source is created, so a window that already opened its command bar may lack those rows until reopened; those rows are disabled placeholders anyway.

After turning on, show: "On now, in the windows you have open. To use it, right-click a tab and choose Move tab to Cloud."

Keep the mockup's early-access note. Approval is real: a new install waits for it, and turning the setting on does not request or skip it.

### Step 6, Sync

- "Sign in" calls `SignIn`, which uses `CloudAccountService::SignIn` and opens the sign-in page in a new foreground tab, as Settings does. The onboarding tab stays and shows "Finish signing in in the other tab" with Cancel. On success the browser activates the onboarding tab again.
- `OnAccountChanged` updates the page. Failure shows `link_error()` or the message from the callback.
- After sign-in, three rows as in the mockup:

| Row | Initial | Writes |
|---|---|---|
| Open tabs | On | `cloud_chrome.tab_sync_enabled` and Chromium's `kTabs` |
| Bookmarks and history | Off | `kBookmarks` and `kHistory` |
| Passwords | Off | `kPasswords` |

- "Open tabs" is on because signing in turns it on. The copy says so before the press: "Signing in shares your open tabs, and the names and pictures of your profiles, with your other devices." The second half is needed because `cloud_chrome.profile_sync_enabled` defaults to true **[code]**.
- Choices apply to the page's profile and every profile this page created. The preference is per profile.
- `SyncUserSettings::SetSelectedType` hits `NOTREACHED` when signed out and `CHECK`s that the type is registered **[code]**. The handler must test both first. Until each profile's `SyncService` is ready, the rows are disabled ("Getting sync ready").
- Going back or signing in earlier shows the current values, never the defaults.

### Step 7, Ready

Shortcut labels come from `GetState().platform`. All four were checked in code:

| Action | macOS | Linux | Source |
|---|---|---|---|
| Command bar | ⌘T | Ctrl+T | `IDC_NEW_TAB`, command bar feature on by default |
| Switch Space | ⌥S | Alt+S | `BrowserView::HandleSpaceLayoutAccelerator` |
| Hide or show the sidebar | ⌘⇧L | Ctrl+Shift+L | `IDC_TOGGLE_VERTICAL_TABS_COLLAPSE`, always enabled |
| Address bar | ⌘L | Ctrl+L | `IDC_FOCUS_LOCATION` |

On macOS ⌥S types a character while a text field has focus. That is existing behaviour.

Analytics card: two equal buttons, neither selected. Each calls `SetAnalyticsEnabled(bool)`, which calls `AnalyticsService::SetEnabled`. That records the answer in Local State, so `ShouldAsk()` becomes false and `AnalyticsPromptController` stops **[code]**. If the service is missing or this build is not eligible, the card is hidden and nothing is recorded. "Start browsing" without an answer is not an answer: the normal prompt asks later. (Since 2026-12-24 the prompt is disabled by default, so statistics simply stay off.)

"Start browsing" calls `Finish`, which navigates this tab to the New Tab page. It applies nothing else.

### Holding back the analytics prompt

The prompt appears 3 seconds after a window opens, so it would cover this page. In `AnalyticsPromptController::TryShow`, if any tab of any window has the onboarding URL as its last committed URL, call `Schedule(retry_delay_)` and return. Checking only the active tab is not enough: during sign-in another tab is active. The retry is 45 seconds, so the question comes soon after the page is left unanswered.

## 5. Creating Spaces

New class `cloud_chrome::onboarding::SpaceSetup` in `chrome/browser/cloud_chrome/onboarding/space_setup.{h,cc}`. It is owned by a browser-wide holder, not the page handler, so closing the tab midway does not leave half-recorded work.

### Saved record

Local State dictionary `cloud_chrome.onboarding.spaces`, keyed by template (`personal`, `work`, `study`, `side_project`):

```
{ "work": { "space_id": "window-<uuid>", "profile_dir": "Profile 1", "own_sign_ins": true } }
```

An entry is **live** when its Space id is still registered. An entry whose Space was closed counts as not created, but its `profile_dir` is reused if that profile still exists.

### Order

`CreateSpaces(requests)` runs one request at a time, in the fixed template order:

1. Refuse with `kBusy` if a run is in progress.
2. Remember the onboarding window.
3. For each template:
   1. Live entry: report `kAlreadyCreated` and do nothing else.
   2. First template, when the onboarding window has no saved name and no record: name this window. No window is created.
   3. Shared: `SpaceWindowSwitcher::CreateSpace(current profile)`.
   4. Own sign-ins: reuse the recorded profile, or call `ProfileManager::CreateMultiProfileAsync(name, icon, /*is_hidden=*/false)`. Save `profile_dir` **before** opening a window, so a retry cannot create a second profile. Then set its colour, copy choices already made (Cloud browsing, sync types), and call `CreateSpace(new profile)`.
   5. `SetName`, then save `space_id`.
4. For each profile that now owns a Space, set startup to `SessionStartupPref::LAST`, only if `SessionStartupPref::TypeIsDefault` is true. A choice the user or a policy made is never replaced.
5. `SwitchTo(onboarding window)`, because `CreateSpace` shows each new window and hides the previous one **[code]**.
6. Reply with one result per template.

Colour: `ThemeService::SetUserColorAndBrowserColorVariant` with the template's strong colour from the mockup, for new profiles only. A shared Space has no colour of its own, because the theme belongs to the profile, and the user's existing profile is not recoloured.

### Failures

- One failure does not undo or stop the others. The page lists the result per Space. The primary becomes "Try again" and sends only the failed ones; "Continue" is also offered.
- `CreateSpace` returns null when the Space layout is off (`--disable-spaces` or the pref). `GetState().spaces_available` is false in that case. Steps 2 to 4 are then left out of the rail and the count.
- If the onboarding window closes during a run, the remaining Spaces are still created and step 5 is skipped.

### Going back

Created Spaces are locked in both steps. Adding another one and pressing again creates only that one. Changing a created Space between shared and separate is not possible here, because tabs cannot change profile.

### When the page is opened again later

If the current window already has a saved name, it is never renamed. The first chosen template then gets a new window like the others. This protects a Space the user named by hand.

## 6. Space names across restart (required)

Today `SpaceWindowSwitcher` keeps names in memory only. The Space id already survives, as window extra data `cloud_chrome_space_window_id` **[code]**.

- Local State list `cloud_chrome.space_names`, entries `{id, name}`, registered in `SpaceBrowserService::RegisterLocalStatePrefs`.
- `SpaceWindowSwitcher` gets two callbacks, set by `SpaceBrowserService::window_switcher()`: `NameLoader(window)` and `NameSaver(window, name)`. The service maps a window to its id with `GetSpaceForWindow`. The switcher stays free of Local State.
- `SetName` updates memory and calls the saver. An empty name removes the entry. `GetName` uses memory, then the loader, then "Space". Loading on read avoids depending on whether the switcher or registry sees the new window first.
- Names given in the overview's edit mode also persist, since they use `SetName`.
- Do not remove names when a window closes. Reopening a closed window restores its id, and should restore its name. Bound the list to 100 entries, dropping the oldest whose Space is not open.
- `RemoveLocalSpace` removes the entry for that id.

Names stay on this computer. They are not sent to analytics.

Restore needs more than names. The default startup setting opens a New Tab page, not the last session **[code]**, so without `SessionStartupPref::LAST` only one window returns after a normal quit. `StartupBrowserCreator::ProcessLastOpenedProfiles` reopens other profiles only when their startup pref is not the default **[code]**, so each created profile needs it too.

Pinned sites belong to a window's tabs, so restoring the session restores them.

## 7. Work split

### Shared contract: `cloud_chrome_onboarding.mojom`

Part A writes this file first and commits it with the build files. Part B does not change it without telling A.

```
module cloud_chrome_onboarding.mojom;

enum Platform { kLinux, kMac };
enum SpaceTemplate { kPersonal, kWork, kStudy, kSideProject };
enum SpaceResultCode { kCreated, kAlreadyCreated, kFailed, kBusy };
enum ImportResult { kSucceeded, kFailed, kCancelled };
enum DefaultBrowserState { kUnavailable, kNotDefault, kDefault };
enum AnalyticsState { kUnavailable, kUnanswered, kSharing, kNotSharing };
enum SyncChoice { kOpenTabs, kBookmarksAndHistory, kPasswords };

struct ImportSource {
  int32 id;                  // Index in the handler's list.
  string name;
  bool is_bookmarks_file;
  bool bookmarks; bool history; bool passwords; bool form_data;
  bool imported;
};
struct SpaceRequest { SpaceTemplate template_id; bool own_sign_ins; };
struct SpaceResult { SpaceTemplate template_id; SpaceResultCode code; };
struct CreatedSpace { SpaceTemplate template_id; bool own_sign_ins; };
struct AccountState {
  bool available; bool signed_in; bool in_progress; bool sync_ready;
  string email; string error;
  bool open_tabs; bool bookmarks_and_history; bool passwords;
};
struct OnboardingState {
  Platform platform;
  array<ImportSource> sources;
  DefaultBrowserState default_browser;
  bool spaces_available;
  array<CreatedSpace> created_spaces;
  bool cloud_browsing_enabled;
  AccountState account;
  AnalyticsState analytics;
};

interface PageHandlerFactory {
  CreatePageHandler(pending_remote<Page> page,
                    pending_receiver<PageHandler> handler);
};
interface PageHandler {
  GetState() => (OnboardingState state);
  StartImport(int32 source_id);
  SetDefaultBrowser() => (DefaultBrowserState state);
  CreateSpaces(array<SpaceRequest> requests) => (array<SpaceResult> results);
  SetCloudBrowsingEnabled(bool enabled) => (bool enabled_now);
  SignIn();
  CancelSignIn();
  SetSyncChoice(SyncChoice choice, bool enabled) => (AccountState account);
  SetAnalyticsEnabled(bool enabled) => (AnalyticsState state);
  Finish();
};
interface Page {
  OnImportFinished(int32 source_id, ImportResult result);
  OnAccountChanged(AccountState account);
};
```

The handler treats page input as untrusted: check that `source_id` exists, drop duplicate templates, and map template names in C++. The page never sends a name, path or URL.

### Part A: the page

Owns the resources directory, the mojom, the UI controller, registration, and a page handler that forwards to a C++ interface:

- `chrome/browser/cloud_chrome/onboarding/onboarding_actions.h`: abstract `OnboardingActions` with one method per `PageHandler` call plus an observer for the two `Page` events.
- `FakeOnboardingActions` for tests, installed with `SetOnboardingActionsFactoryForTesting`.
- Until Part B lands, the default factory returns a stub that reports everything as unavailable. The stub must never report success.

Also owns the Labs link, `browser_proxy.ts` and page tests. Part A does **not** change `kFirstRunLandingUrl`.

### Part B: browser actions and wiring

Owns `onboarding_actions_impl.{h,cc}`, `space_setup.{h,cc}`, name persistence, the prompt hold-back, prefs registration and `first_run_landing.h`. Switches `kFirstRunLandingUrl` last, after Part A's page and B's actions both pass.

The only files both touch are `chrome/browser/cloud_chrome/BUILD.gn` and the shared `BUILD.gn` deps. Run B's checkout edits after A's contract commit, since both parts share one checkout.

### Browser tests

`chrome/browser/cloud_chrome/onboarding/onboarding_page_browsertest.cc` (A, with the fake):

- `OnboardingPageTest.ShowsOnlyDetectedSources`
- `OnboardingPageTest.NothingIsChosenAtStart`
- `OnboardingPageTest.SkippingEveryStepCallsNoAction`
- `OnboardingPageTest.RailNavigationCallsNoAction`
- `OnboardingPageTest.ImportFailureStaysOnStepWithMessage`
- `OnboardingPageTest.CreateSpacesSentOnceFromAccountsStep`
- `OnboardingPageTest.CreatedSpacesAreLockedAfterGoingBack`
- `OnboardingPageTest.RetrySendsOnlyFailedSpaces`
- `OnboardingPageTest.CloudDemoDoesNotTurnOnCloudBrowsing`
- `OnboardingPageTest.ShortcutLabelsMatchPlatform`
- `OnboardingPageTest.UnavailableInIncognito`
- `OnboardingPageTest.LabsLinkOpensPage`

`chrome/browser/cloud_chrome/onboarding/onboarding_actions_browsertest.cc` (B, real actions with local fakes):

- `OnboardingActionsTest.ImportsBookmarksFile`
- `OnboardingActionsTest.SharedSpaceUsesSameProfile`
- `OnboardingActionsTest.OwnSignInsCreatesNamedProfileWithColor`
- `OnboardingActionsTest.OnboardingWindowStaysVisibleAfterCreate`
- `OnboardingActionsTest.SecondCreateMakesNoDuplicates`
- `OnboardingActionsTest.RetryReusesProfileAfterWindowFailure`
- `OnboardingActionsTest.DoesNotRenameNamedWindow`
- `OnboardingActionsTest.KeepsStartupChoiceMadeByUser`
- `OnboardingActionsTest.CloudBrowsingAppliesToCreatedProfilesWithoutRelaunch`
- `OnboardingActionsTest.SyncChoicesApplyToCreatedProfiles`
- `OnboardingActionsTest.SyncChoiceWhileSignedOutIsRefused`
- `OnboardingActionsTest.AnalyticsAnswerStopsPrompt` (Linux, like the existing analytics tests)
- `OnboardingActionsTest.PromptWaitsWhileOnboardingIsOpen` (Linux)

`chrome/browser/cloud_chrome/spaces/space_restore_browsertest.cc` (B):

- `PRE_SpaceNamesSurviveRestart` and `SpaceNamesSurviveRestart`
- `PRE_SpacesOfTwoProfilesReopen` and `SpacesOfTwoProfilesReopen`
- `ReopenedSpaceKeepsItsName`

`chrome/browser/cloud_chrome/first_run_landing_browsertest.cc` (B):

- `FirstRunLandingTest.FirstRunOpensOnboarding`
- `FirstRunLandingTest.SwitchOverridesOnboarding`
- `FirstRunLandingTest.ForcedFirstRunAloneShowsNoLanding`

Test notes: Space tests need `--enable-cloud-browsing` or `--spaces-follow-pref-for-testing`, because the test launcher adds `--disable-spaces`. The first of these also forces Cloud browsing on **[code]**, so the Cloud browsing tests must use the second. Account tests use the fake launcher pattern from `analytics_browsertest.cc`. Default browser must stay faked: never call the real one in a test.

After the tests, run the real binary once in a private headless display with a fresh user data directory, take a screenshot of each step, then quit and relaunch to confirm the Spaces return with names.

## 8. Decisions for the owner

- **D1, nothing pre-chosen.** The mockup starts with Personal and Work ticked and Work separate. The project rule is that nothing is pre-ticked, so v1 starts empty. The preview still shows Personal and Work as an example. If the owner prefers the mockup, it is one default in `spaces_data.ts`, and still nothing is created before the button press.
- **D2, reopening tabs.** Creating Spaces changes "On startup" to "Continue where you left off" for the profiles involved. The page says so above the button. Without this, Spaces vanish after a normal quit.
- **D3, changed words.** "Create N Spaces" moves from step 2 to step 3, "Move this tab to cloud" becomes "Try it in the preview", and the sign-in and status lines change as given in section 4. The reason in each case is that the mockup's words would claim something that did not happen.

## 9. Cut from v1

| Cut | Why |
|---|---|
| Real pinned sites in new Spaces | The mockup only shows them in the preview, no control offers them, and guessing sites would open pages nobody asked for |
| A colour for Spaces that share sign-ins | The theme belongs to the profile |
| Custom Space names on the page | Not in the mockup; the overview can rename |
| Choosing an existing profile for a Space | A first run has one profile; the overview's "Create Space with" covers it later |
| Bundled Space Grotesk and Inter | Adds binary files and licence notices; `system-ui` is used |
| Moving a Space between profiles | Tabs cannot change profile |
| Import from Chrome or Arc | No importer; the mockup already directs to a bookmarks file |
| App menu item for the guide | The Labs link is enough |
| Resuming at the same step after a reload | Real state is shown, so little is lost |
| Translations | Other Cloud Chromium pages are English only |

## 10. Risks and checks

1. **Flicker.** `CreateSpace` shows each new window before the switch back. If it looks bad, add a variant that does not switch. **[check]** that a window never shown still appears correctly on first switch.
2. **Multi-profile restore.** Restoring several profiles with one visible Space is the least proven part. `SpacesOfTwoProfilesReopen` must pass before the first-run URL is switched. **[check]**
3. **Sync readiness.** A new profile's `SyncService` may not be ready when a choice is made. Keep the choice pending for that profile and apply it when ready, and report `sync_ready` false until then. **[check]** whether password sync needs an extra unlock step for this account type; if so, hide the row rather than show a toggle that does nothing.
4. **Profile names on other devices.** After sign-in, created profiles such as "Work" are listed on the user's other devices. The page says so before sign-in.
5. **Safari import** may be blocked by macOS and cannot be tested on Linux. It needs a manual run on a Mac.
6. **Firefox running** during import: Chromium shows its own lock warning dialog. Leave it.
7. **Two "open tabs" settings** exist (ours and Chromium's `kTabs`). The page must change both, or "off" would not be true.
8. **Website copy** may still say the site opens on first run. Search the site and docs when switching the URL.
