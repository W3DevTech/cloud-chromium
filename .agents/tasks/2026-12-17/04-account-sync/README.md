# CloudChromium accounts: one cloud session and synced tabs across installs

Status: **part 1 and part 2 work packages X0, X1, Y1 and X2 are committed
locally on main (not pushed, not deployed). The review fixes (X3) are in the
working tree, NOT committed, and their verification failed or was not
completed.** Nothing is pushed, tagged or deployed; production migrations
0003 to 0008, `CLOUD_CHROME_SYNC_KEYSTORE_SECRET` in Vercel, push, deploy,
release tag and a live check with two real installs are still open (see
"Progress (part 2)"). Confirmed by the user on
2026-12-17. Two workflows implement it, in order:

- [workflow.js](workflow.js), part 1: accounts, the shared cloud session, and
  synced Spaces, profiles and open tabs.
- [workflow-sync.js](workflow-sync.js), part 2: Chromium's own sync engine
  (bookmarks, history, passwords and the other standard types) against our
  own sync server.

The main thread starts part 1 once D6 browser steps 5–9 are released, and part
2 once part 1 is committed.

## Goal

A person signs in to CloudChromium (our own account at
`https://cloudchromium.w3dev.app`, not Google) from any install. Then:

1. Every install signed in to the same account reaches the **same cloud
   sandbox** and sees the same cloud Spaces.
2. Each install's **local Spaces, profiles and open tabs** appear on the
   account's other installs, which can open them locally or move them to the
   cloud.
3. **Bookmarks, history, passwords and the other standard browser data** sync
   through Chromium's own sync engine, for every type the person allows in
   Settings.
4. Signing in stays optional. An install that never signs in keeps working with
   its system ID (decision D6).

## Starting point (research, 2026-12-17)

- **Accounts**
  - Better Auth already runs in the launcher, with email and password only and
    sign-up behind `CLOUD_CHROME_AUTH_SIGNUP_ALLOWLIST`
    (`packages/auth/src/better-auth.ts`). There is no Google login.
  - The browser has a full PKCE loopback sign-in, but it lives inside one
    `chrome://cloud-chrome-remote` page and keeps the session in memory only
    (`cloud_chrome_login_handler.cc`, `SignIn` at :882 through
    `OnLoginComplete` at :971).
  - Nothing in the browser uses the install token yet. That is D6 browser
    steps 5–9, still to be built.
- **Worker ownership**
  - A worker's owner is fixed. `CLOUD_CHROME_PRINCIPAL_ID` must match the owner
    saved in `$HOME/state/state.json`, or the worker refuses to start
    (`standalone_state_identity_mismatch`, `standalone-server.ts:519-526`).
  - No code transfers ownership. `SpaceRecord.ownerId` is set only at creation,
    and `grant()` refuses the owner role to anyone else.
  - The launcher passes the principal on each `boat.run` start
    (`launcher.ts:165-177`). The disk survives stop and resume.
  - `cloud_sandbox` rows cannot be re-keyed (`registry.ts:163-178`).
- **Local ↔ cloud channel**
  - The native bridge is **off** in launcher sandboxes. The worker needs
    `CLOUD_CHROME_NATIVE_BRIDGE_TOKEN_FILE`, and `infra/boat/start-worker.sh`
    never sets it, so every `/product/native-spaces/*` call fails.
  - This blocks local↔cloud pairing even without accounts. It belongs with
    D6, but this plan fixes it if D6 hasn't by then.
- **Local Spaces**
  - Persisted in Local State as `cloud_chrome.local_spaces` (`{id, name}`).
  - Native bindings are stored as `cloud_chrome.native_space_bindings`. Their
    `channelToken` is stored in plaintext.
  - No tab list is ever serialized; the command bar enumerates tabs live
    (`space_command_bar_environment.cc:92-165`).
  - Nothing syncs Spaces or tabs between devices, on either side.
- **Google sign-in in the fork**
  - The fork leaves Chromium's Google sign-in UI untouched: avatar menu, the
    "You and Google" settings section and the sign-in promos.
  - It is inert anyway, because the builds have no Google API keys
    (`CanEnableDiceForBuild()`).
  - Defaulting `kSigninAllowedOnNextStartup` to false removes it cleanly
    (`account_consistency_mode_manager.cc:149`).
- **Patterns to copy**
  - Encrypted token in Local State: `device_oauth2_token_store_desktop.cc`
    (OSCryptAsync).
  - Browser-wide service: `CloudUpdateService` in `GlobalFeatures`.
  - Settings handler with a button: `settings_default_browser_handler.cc` plus
    `default_browser_browser_proxy.ts`.

## Prerequisite

D6 browser steps 5–9 (install token in the browser, `CloudLauncherClient`,
cloud page enabled by the Labs toggle, "Move Tab to Cloud Space…") must be done
and released first. The workflow checks this and stops if they are missing.

## Design

### A. Server: link installs to accounts

1. **Migration `0003_install_account`**
   - Adds `cloud_install.user_id`, nullable, referencing `user` with ON DELETE
     SET NULL, plus `linked_at`.
   - Adds table `device_space_snapshot`, used by step D.
2. **Link and unlink routes**
   - `POST /api/installs/link`, with the install token in the body and the
     product session as bearer, links the install to the account.
   - `POST /api/installs/unlink` reverses it.
   - Introspect and `/api/sandbox` then resolve a linked install's token to the
     **account key and subject**. Every linked install reaches the account's
     one worker.
3. **Which sandbox the account keeps**
   - The account has no sandbox yet: the install's sandbox becomes the
     account's. The launcher re-keys the `cloud_sandbox` row in one transaction
     (`install:<id>` → `<userId>`, keeping approval).
     - On its next start the worker gets `CLOUD_CHROME_PRINCIPAL_ID=<account
       subject>` and `CLOUD_CHROME_PREVIOUS_PRINCIPAL_ID=<install subject>`.
     - `prepareLocalState` gains one guarded migration: if the saved owner
       equals the previous principal, rewrite `ownerId`, memberships and leases
       to the new principal, then save. Any other mismatch still refuses to
       start.
     - A running worker is stopped first, so the change happens on a clean
       start.
   - The account already has a sandbox: the account's sandbox wins. The
     install's sandbox is stopped and its row kept for 7 days (decision Q4),
     then it is reaped.
   - Approval follows the sandbox: an approved install makes its account
     approved.
4. **Native bridge in launcher sandboxes**
   - The launcher derives a per-sandbox bridge token (HMAC, like the sandbox
     secret) and passes it at start.
   - `start-worker.sh` writes it to a 0600 file and sets
     `CLOUD_CHROME_NATIVE_BRIDGE_TOKEN_FILE`.
   - The `running` reply of `/api/sandbox` includes it for the authenticated
     caller.
5. **Google login (optional, decision Q1)**
   - Better Auth `socialProviders.google` is enabled only when
     `GOOGLE_CLIENT_ID` and `GOOGLE_CLIENT_SECRET` are set in Vercel.
   - The sign-up allowlist applies to Google accounts too.

### B. Browser: our own account sign-in

1. **`CloudAccountService`**
   - A browser-wide service in `GlobalFeatures` that takes over the PKCE
     loopback flow from the login handler.
   - Its product origin defaults to `https://cloudchromium.w3dev.app`; the
     switch still overrides it.
   - The session token is stored OSCrypt-encrypted in Local State, together
     with the email and subject.
   - After sign-in it calls `/api/installs/link`. Sign-out revokes the session
     and unlinks.
   - The bridge `channelToken` values move to encrypted storage too.
2. **The cloud page** uses the service's session instead of its own. Its
   sign-in button becomes "Signed in as … · Manage" when already signed in.
3. **Settings → "CloudChromium account"** shows the email or a "Sign in"
   button, the system ID, cloud sandbox status, "Sync open tabs" (step D) and
   "Sign out". This needs a settings handler plus a proxy, and a prefs
   allowlist entry for the toggle.
4. **Hide Chromium's Google sign-in**
   - Default `kSigninAllowedOnNextStartup` to false.
   - Hide the "You and Google" section, then remove the sync promo from the
     profile menu and the app menu.
   - The avatar button stays for profiles.
5. **Status page** rows show account (email or "Not signed in"), linked yes or
   no, and sandbox state.

### C. Cloud session across installs

- No new code beyond A and B: cloud Spaces belong to the account subject, so
  `/product/spaces` lists the same Spaces on every linked install.
- Each install pairs its own local Spaces as native Spaces under the same
  owner. Bindings are per Space, so installs don't collide.
- Browser test: two profiles standing in for two installs, both linked to one
  fake account, list the same cloud Space.

### D. Synced tabs ("Spaces on your other devices")

- **Server**
  - `PUT /api/sync/spaces` with the install token or session uploads
    `{installId, deviceName, spaces:[{spaceId, name, tabs:[{title, url,
    active}]}]}`.
  - `GET /api/sync/spaces` returns the account's other installs.
  - Limits: 64 Spaces × 200 tabs, 256 KB per install. Rows of installs not seen
    in 30 days are dropped.
- **Browser**
  - `CloudTabSyncService` uploads at most every 30 s, and only when changed.
  - It skips incognito, `chrome://`, `file://` and `devtools://` URLs, and
    strips URL fragments.
  - The command bar gets an "Other devices" section: open a tab locally, or
    "Move to Cloud Space" with the existing move flow.
  - It runs only when signed in and "Sync open tabs" is on (decision Q3).

### Out of scope

Chrome Sync data (history, bookmarks, passwords, extensions), end-to-end
encryption of synced tabs, real-time push (polling is enough), team sharing.

### E. Synced profiles

- **What syncs:** the account keeps the list of its synced profiles (name,
  avatar, a stable `profileSyncId`). That needs a `account_profile` table plus
  `GET` and `PUT /api/sync/profiles`.
- **New install:** it offers "Profiles on your account" (Settings and the
  profile picker). Choosing one creates the local profile bound to that
  `profileSyncId`.
- **Shared ID:** each profile's Chromium sync data (part 2) is stored under
  that `profileSyncId`. So a profile's bookmarks and history follow it to every
  install, and Spaces with their own profiles never mix data.

### F. Chromium sync engine against our server (part 2)

Research on 2026-12-17 (`components/sync` in this tree) shows this works
without Google.

- **Server**
  - `POST /api/sync/<profileSyncId>/command/` speaks Chromium's sync protocol
    (`ClientToServerMessage` and `ClientToServerResponse` protobufs, COMMIT and
    GET_UPDATES). Entities live in Neon.
  - The server only needs the entity envelope. `specifics` is stored as opaque
    bytes.
  - It creates the NIGORI root and keystore keys per profile. The keys are
    encrypted at rest with a server secret.
  - It sets the poll interval to 5 minutes. There is no push without Google's
    FCM; the client commits immediately anyway.
  - Reference: `components/sync/engine/loopback_server/`. Proto files are
    copied from `components/sync/protocol/` (BSD).
  - Quota: 200 MB per profile; responses stay under Vercel's 4.5 MB body limit.
- **Browser auth**
  - The preferred approach seeds `IdentityManager` with a synthetic
    CloudChromium primary account (consent level `kSignin`, consumer account
    type). A custom token source returns our account bearer for the sync
    consumer.
  - Chromium's sync, Settings "Manage what you sync", passwords and history
    then work unchanged. Integration tests do the same with
    `FakeSyncSigninDelegateDesktop`.
  - Fallback if a spike shows the first approach is not workable: patch
    `SyncAuthManager` (a synthetic account plus a custom token in
    `RequestAccessToken`), and patch the `HasPrimaryAccount` gates in
    `people_handler.cc`.
  - The sync URL defaults to our launcher; `--sync-url` still overrides it.
- **Encryption** (Chrome's model)
  - Passwords are always encrypted.
  - The default is keystore keys held by our server. History syncs in this
    mode.
  - Settings offers "Encrypt synced data with your own passphrase" (scrypt).
    With it the server cannot read anything, and history sync stops, exactly as
    in Chrome.
- **Types:**
  - Bookmarks, history (plus delete directives), passwords, preferences,
    themes, extensions, reading list, saved tab groups, open tabs (SESSIONS,
    which gives Chrome's "Tabs from other devices"), autofill addresses and
    device info.
  - Google-only types stay off: wallet, contact info, shared tab groups,
    send-tab-to-self.
- **Defaults:**
  - Open tabs, profiles and Spaces are on after sign-in (part 1, plus SESSIONS
    in part 2).
  - Bookmarks, history, passwords and the rest are each a toggle in Settings →
    "Manage what you sync", off until the person turns them on (or chooses
    "Sync everything").

## Part 2 spike (X0, 2026-12-18)

**Decision: the fallback.** The browser patches `SyncAuthManager`, behind a
small seam; it does not seed `IdentityManager`. The design named the seeded
account as the preferred approach, and the spike stopped using it for these
reasons.

- **Seeding `IdentityManager` reaches too far.** Sync gets its account from
  `IdentityManager::GetPrimaryAccountInfo(kSignin)` and its token from
  `CreateAccessTokenFetcherForAccount`, and that goes through
  `ProfileOAuth2TokenService`. Its refresh token is exchanged at Google's
  OAuth endpoint. To get our bearer out instead, we would have to replace the
  token service delegate. We would also have to put a Google-shaped primary
  account into `AccountTrackerService` and `PrimaryAccountManager`, which
  requires "sign-in allowed" (decision Q5 turns it off). That signed-in
  profile would also drive the account reconcilor, the Dice and avatar
  surfaces and the "You and Google" UI that Q5 hides.
- **The fallback stays inside `components/sync/service`.** The sync engine only
  reads the account and the token through `SyncAuthManager`, so nothing else
  in Chromium learns about the CloudChromium account.
- **The managed status is decided at once.** `AccountManagedStatusFinder` looks
  at the email domain, and for an unknown domain it waits on a network lookup.
  The fallback sets a consumer status directly.

**What was patched** (all in `deps/chromium`, regenerated into
`scripts/chromium/macos-source.patch`)

| File | Change |
| --- | --- |
| `components/sync/service/sync_custom_account_source.h` (new) | `SyncCustomAccountSource`: `GetAccount()`, `IsLoaded()`, `FetchAccessToken()`, `SetAccountChangedCallback()`. |
| `components/sync/service/sync_auth_manager.{h,cc}` | An optional source. With one, `DetermineAccount()` returns its account with `is_sync_consented = false` (ConsentLevel::kSignin) and `managed_status = kConsumerNotWellKnown`. `RegisterForAuthNotifications` hooks the change callback; `IsActiveAccountInfoFullyLoaded` follows the source; `RequestAccessToken` calls the source and feeds `AccessTokenFetched` (a transient `FromConnectionError` is retried with the existing backoff); `InvalidateAccessToken` skips the `IdentityManager` cache. A source that arrives with its managed status already known skips the finder. Without a source nothing changes. |
| `components/sync/service/sync_service_impl.{h,cc}`, `BUILD.gn` | `InitParams::custom_account_source` is handed to the `SyncAuthManager`. |
| `chrome/browser/sync/sync_service_factory.cc` | Sets the source from `CloudSyncAccountSource::CreateForProfile()` (null when the browser has no account service). |
| `chrome/browser/cloud_chrome/sync/cloud_sync_account_source.{h,cc}` (new, in `:tab_sync`) | The source for `CloudAccountService`. The account is present only when signed in, linked and not signing out; its `gaia` is the account subject and its email the account email. The bearer is this install's token (`CloudLauncherClient::EnsureRegistered`), the same token tab sync uses. The server resolves it to the account through the link; it does not expire, so an expired product session does not stop sync. |

`scripts/chromium/macos-source-patch.sh` now also stages `components/sync/service`
(tracked changes and the new `sync_custom_account_source.h`), which its path
list did not cover before; without that the patch would miss the seam.

Consequences for later packages:

- Sync runs in transport mode (`HasSyncConsent()` is false). Types use the
  account stores (for example `account_bookmark_bar_node()` for bookmarks), and
  history and tabs are opt-in through `SyncUserSettings::SetSelectedType`.
- `people_handler.cc` and the other `HasPrimaryAccount` UI gates are not
  touched yet; X1 handles them.
- The sync URL is still Chromium's default unless `--sync-url` is set; X1
  makes it default to the launcher with the `profileSyncId`.

**Evidence** (`CloudAccountSyncBrowserTest`, `cloud_account_sync_browsertest.cc`,
2 of 2 pass with `--test-launcher-jobs=1`)

- `NoAccountNoSync`: before sign-in the sync account is empty, the disable
  reason is `NOT_SIGNED_IN`, and no sync request went out.
- `SignInStartsSyncWithOurBearerAndUploadsBookmarks`: the browser signs in
  through `CloudAccountService` against a fake launcher and links. Then, with
  `--sync-url` at an in-test `FakeServer` over HTTP:
  - `GetAccountInfo()` is the CloudChromium email and subject, and
    `HasSyncConsent()` is false.
  - The transport state reaches `ACTIVE`, and every sync command carried
    `Authorization: Bearer <install token>`.
  - `HISTORY` and `BOOKMARKS` are active. `HISTORY` fails its precondition for
    enterprise accounts, so this shows the managed status resolved to consumer.
  - A bookmark added to the account bookmark bar appears on the fake server.
- `SyncAuthManagerCustomAccountTest` (4 tests; all 77 `*SyncAuthManager*` tests and
  the `*SyncService*` unit tests pass) in `sync_auth_manager_unittest.cc` covers
  the seam: consumer status without the finder, a Google primary account being
  ignored, token fetch and retry, sign-out, and the first "signed out" being
  reported once loaded.

**Not covered by the spike:** the real launcher sync route (Y1), the Settings
and `people_handler.cc` gates, defaults for selected types, a restart with a
saved session (account present only after the service loads, which the seam
handles with `IsLoaded()`), and a server-side unlink.

## Decisions (confirmed by the user, 2026-12-17)

| ID | Question | Answer |
| --- | --- | --- |
| Q1 | Google login on our sign-in page | Yes. It turns on when the Google OAuth client id and secret are set in Vercel. |
| Q2 | What syncs | Everything the person allows in Settings, including history, bookmarks and passwords (part 2). |
| Q3 | On by default after sign-in | Open tabs, profiles and Spaces. |
| Q4 | Install sandbox vs account sandbox | The account's wins; the install's is deleted after 7 days. |
| Q5 | Hide Chromium's Google sign-in UI | Yes. Our account takes its place, including Settings → "Manage what you sync". |

## Work the workflow does not do (stays with the main thread and the user)

- Pushing to main, which deploys the launcher, and tagging releases.
- Running migration `0003` in production (Neon URL through the secret prompt).
- Creating the Google OAuth client and setting Vercel env vars (Q1), and the
  sync keystore secret (part 2).
- Live checks against production with a real account.

## How to run

From the main thread, once the user has confirmed and the prerequisite is
released:

```
Workflow({ scriptPath: ".agents/tasks/2026-12-17/04-account-sync/workflow.js" })
# after part 1 is committed:
Workflow({ scriptPath: ".agents/tasks/2026-12-17/04-account-sync/workflow-sync.js" })
```

Both scripts hold the confirmed decisions as defaults.

In both workflows Sonnet and Haiku agents implement, and Opus reviews the result
and checks the review fixes. They work on `main` in place
(no worktrees, no PRs), commit locally after each verified stage and never
push, tag or touch production.

## Progress (part 1, workflow run 2026-12-17/18)

Commits are local on main. Nothing is pushed, tagged or deployed. Chromium
changes live in the deps/chromium working tree (a gitlink) and reach the repo
only as `scripts/chromium/macos-source.patch`.

### Work packages

| WP | Commit | Built | Verified by (as reported) | Not done / unverified |
| --- | --- | --- | --- | --- |
| S1 | 17f4e59 | Launcher routes to link and unlink installs to accounts | launcher unit tests with fakes | `BoatHttpClient.delete` uses `DELETE /sandboxes/{id}`, an assumed boat.dev endpoint not checked against the real API; unlink does not give an adopted sandbox back (install returns to `install:<id>` with no approval row, unless its old sandbox is inside the 7-day window); worker-side migration reading `CLOUD_CHROME_PREVIOUS_PRINCIPAL_ID` not in S1 (see S2 and the review fix); launcher README not updated |
| S2 | 40a61c1 | Sandbox handover to the account; native bridge enabled in launcher sandboxes | bash syntax check of start-worker.sh, unit tests | Not run in a real boat sandbox; postgres tests in packages/auth not run (package unchanged) |
| S3 | 1bd19c07e23da72ac399661cfa0d56d725131478 | Synced Spaces and profiles API; optional Google sign-in (allowlist hook, redirect URL) | tests for redirect URL and allowlist hook | Migration 0004 not applied to production; Google client id and secret not set in Vercel; Google round trip not exercised against Google; sync routes not in launcher README; control-plane tests not run |
| B1 | f8079ee58c4d5fe77a8585b4ce7ce318d9c6dc4f | Browser-wide CloudChromium account with encrypted session | browser tests against a fake launcher | Real launcher routes not checked against the browser contract after S1; login-complete does not return the email (browser falls back to the subject); pinned-worker login path has no browser test; `cloud_chrome_unit_tests` link failure: pre-existing, fixed 2026-12-18 (see below) |
| B2 | 5e7d74b3b81ef5db96acb2ca98fbcffbeab7a0ab | Settings account section; Google sign-in hidden | patch regenerated with the documented script; build and tests not re-run in that step | See notes below; other upstream tests that assume Google sign-in (dice_browsertest, profile_menu_view_browsertest, settings people_page tests) not run; sandbox row shows "Not started" until something calls EnsureSandbox; hiding the people route removes chrome://settings/manageProfile; "Sync open tabs" pref only stores the choice |
| B3 | 7efa9369b2a0c7e864fa05e17613376e5634b907 | Tab, profile and Space sync in the browser; profile pickers | targeted browser_tests filter `*CloudTabSync*:*CloudAccount*:*CloudChrome*RemoteDevice*:*CloudChromeCommandBar*:*ManageProfiles*` passed 9 of 9; `cloud_chrome_tab_sync_unittests` and `cloud_chrome_command_bar_unittests` pass | `cloud_chrome_unit_tests` link fixed and three parallel-only test results explained 2026-12-18 (see below); no browser test for the Settings sync toggle or profile list; no TypeScript test for the picker list; Move to Cloud Space is disabled in production (`MOVE_UNAVAILABLE`, move source is `DisabledMoveTabSource`) |
| Review fix | 911cfcf | Changes to start-worker.sh, launcher (handler, launcher, secret, sync), control-plane (http-command-endpoint, standalone-server), launcher tests, regenerated patch | Reported as verified by the workflow; the individual commands were not recorded in the results | See "Review fix gaps" below |

Notes on B2: the B2 step committed with git hooks disabled
(`-c core.hooksPath=/dev/null`) and did not check why the hooks were blocking.
That was not requested and should be reviewed. The B2 result text also carried
a safety-check warning about the subagent's work with no reason given; it has
not been investigated. Review the B2 commit before relying on it. Only
`scripts/chromium/macos-source.patch` is in the B2 and B3 commits; deps/chromium
was never staged.

### Gate items resolved before part 2 (2026-12-18)

- `cloud_chrome_unit_tests` now links and passes (all tests, 4 parallel
  jobs). The link failure predated part 1: the target depended on `:spaces`
  and `:automation`, which call into the browser without linking it. Fix:
  the target now depends on `//chrome/browser`, `//chrome/browser/ui` and
  `//base/test:run_all_unittests` (in place of gtest_main). Running it showed
  one stale test case, `SnapshotCaptureTest` building a negative
  `gfx::Rect` (which gfx::Rect clamps to 0); that impossible case was removed.
- The three B3 browser tests reported under 2 parallel jobs
  (`CommandBarBrowserTest.SwitchingToATabDoesNotActivateAnotherSpace`,
  `CommandBarBrowserTest.AllSpacesBackgroundChangesNeverStealFocus`,
  `CloudAccountBrowserTest.CancelSignInReportsFailure`) pass when the
  suites are run as intended, with `--test-launcher-jobs=1` (rebuilt and
  rerun 2026-12-18: 3 of 3 pass). This is a test-run setting, not a failed
  package: sign-in binds the registered redirect port 127.0.0.1:49152, so
  two sign-in tests cannot run at once, and the two command bar tests
  depend on window focus. Run the `CloudAccount*` and `CommandBar*`
  browser tests with `--test-launcher-jobs=1`.

### Review findings (Opus) and outcome

The review fix commit 911cfcf is reported as addressing the review. The
results do not give a per-finding outcome, so the table states only what the
fix report supports. Confirm each against the code before treating it as closed.

| Severity | Finding | Outcome |
| --- | --- | --- |
| Blocker | Browser forgets the account locally (expired or undecryptable session in FinishLoading, SignOut with expired session) while the server keeps the install linked (cloud_account_service.cc) | Fix commit covers account handling; per-finding result not recorded |
| Blocker | Handover race: `advance()` clears `previousPrincipal` on /healthz 200 without a restart under the new principal (launcher.ts) | Fix report says handover now waits for a worker that reports a principal proof, and start-worker.sh replaces a running worker; only syntax-checked, tested against a fake boat |
| Blocker | Product session expires (15 minutes by default) and sync silently stops (cloud_account_service.cc) | Fix commit covers account handling; per-finding result not recorded. The report says a linked browser with an expired session shows the stored email |
| Major | Handover race, variant in `linkInstall` (launcher.ts) | As above |
| Major | Install tab snapshot not removed on sign-out, unlink or sync off (sync.ts, handler.ts) | Fix touched sync.ts, handler.ts and sync tests; per-finding result not recorded |
| Major | `avatarIndex` only clamped to 0..1000, can crash release builds (cloud_tab_sync_model.cc) | Per-finding result not recorded |
| Major | Sign-out only unlinks when `signed_in()` (cloud_account_service.cc) | Per-finding result not recorded |
| Major | Re-link pushes the 7-day sandbox deletion back (link.test.ts, launcher.ts) | Fix touched link.test.ts and launcher.ts; per-finding result not recorded |
| Major | No test for snapshot after unlink (sync.test.ts) | Fix added tests to sync.test.ts; exact coverage not recorded |
| Major | Browser tests share fixed port 39518 (cloud_tab_sync_browsertest.cc) | Per-finding result not recorded |
| Major | Failure branches of session handling untested (cloud_account_browsertest.cc) | Per-finding result not recorded |

### Minor findings left open (not addressed by the review fix)

- `SYNC_MAX_PROFILES` (100) limits only one PUT; `account_profile` can grow without bound (sync.ts).
- A profile deleted on one install is not tombstoned, so it stays in "Profiles on your account" elsewhere (cloud_tab_sync_service.cc).
- The Settings "Sign in" button path, the sandbox-state mapping and the "Profiles on your account" UI have no tests (cloud_account_settings_browsertest.cc).
- No two-profile browser test for one account listing the same cloud Space (design section C).
- `productAuthFromEnvironment` Google wiring is untested (packages/auth/test/google-login.test.ts).

### Review fix gaps

- The golden boat snapshot must be rebuilt from the new control-plane code. Handover waits for a worker that reports a principal proof and old workers do not send one, so an account link that adopts an install sandbox will not finish on a sandbox from the old snapshot.
- No real boat sandbox was run; the start-worker.sh replace-the-running-worker path is only syntax-checked.
- A server-side unlink (for example "remove this device" from another device) is not noticed by a browser that thinks it is linked: its sync requests get 403 and the local linked flag is not reset.
- Settings has no "session expired, sign in again" hint.
- The throwaway Postgres container cc-pg-wf was started by the workflow and stopped.

### Remaining steps that need the user

1. Run production migration 0003 (and 0004, which S3 reports adds the sync tables; confirm which number applies) using the Neon URL through the secret prompt.
2. Create the Google OAuth client and set the Google client id and secret in Vercel (Q1); Vercel env goes through request_secret.
3. Rebuild the golden boat snapshot from the new control-plane code.
4. Review the B2 commit (hooks disabled, safety-check warning).
5. Push to main and deploy the launcher.
6. Tag a release.
7. Live check against production with a real account, including a real boat sandbox handover.
8. Part 2 (workflow-sync.js) has not been run.

## X1: sync settings under the CloudChromium account (2026-12-18)

- **Sync URL.** `GetSyncServiceURL` takes the profile sync ID and falls back to
  `https://cloudchromium.w3dev.app/api/sync/<profileSyncId>` (after `--sync-url`
  and `--gaia-config`). `SyncServiceImpl` refreshes its URL when the engine
  starts; that is when the ID is made, if the profile has none. Nothing is
  made before sign-in. Without an ID the Google URLs still apply.
- **Defaults.** `SyncPrefs::SetCloudAccountDefaults` (set when a custom account
  source is used): only open tabs are selected by default; device info always
  syncs; "Sync everything" is per account (key `sync_everything` in the
  per-account types pref) and off until chosen. Turning one type off ends it.
- **Google-only types** (Wallet, contact info, shared tab groups, send tab to
  self) have no controllers with a custom account, so they are never offered.
- **No FCM.** With a custom account `SyncServiceImpl` never starts or stops
  listening for invalidations; the engine reports invalidations off and polls
  at the server's interval.
- **Settings.** The CloudChromium account page embeds `settings-sync-controls`
  ("Manage what you sync") and `settings-sync-encryption-options`, plus an
  existing-passphrase prompt. `PeopleHandler::GetSyncStatusDictionary` reports
  a CloudChromium account as signed in and syncing. Encryption strings in
  `shared_settings_localized_strings_provider.cc` no longer mention Google.
- **Patch script.** `macos-source-patch.sh` also stages `components/sync/base`
  and the untracked `cloud_account_page`, `cloud_account_handler.*` and
  `cloud_account_profiles_handler.*` files, which it missed before.
- **Tests** (`cloud_account_sync_browsertest.cc` and unit tests): defaults,
  Google-only types and FCM; toggles through the Settings page; "Sync
  everything"; passphrase from the UI and a second profile that decrypts;
  sign-out stops sync and clears the account password store; default URL.

## X2: two installs syncing through the real launcher (2026-12-18)

`tests/integration/sync-e2e.ts` (helpers in `tests/fixtures/sync-e2e-harness.ts`,
a test-only extension in `tests/fixtures/sync-e2e-extension/`, throwaway
databases in `packages/auth/src/test-database.ts`) runs the launcher handler
that production runs, on loopback over a throwaway Postgres, and launches the
built `CloudChromium` several times, one user-data directory per install. The
browsers sign in through the real PKCE flow (Settings, then the sign-in page,
approved with the account password), link, and sync through
`/api/sync/<profileSyncId>/command/`. Nothing is faked on either side. Data is
added and read through the browser's own APIs (an unpacked test extension for
bookmarks, reading list, history and `chrome.sessions`, plus the Settings and
password manager pages), and every wait refreshes from the server first because
there is no push.

```
docker run --rm -d --name cc-pg-wf -e POSTGRES_PASSWORD=test -p 127.0.0.1:55433:5432 postgres:16-alpine
CLOUD_CHROME_AUTH_TEST_DATABASE_URL=postgres://postgres:test@127.0.0.1:55433/postgres bun tests/integration/sync-e2e.ts
```

**Verified (23 checks, about 4 minutes):**

| Scenario | What was checked |
| --- | --- |
| One account, two installs, keystore encryption | Both link to one account. Only open tabs are on by default. Bookmarks, reading list, history (a page visited in A is in B's history), open tabs (A's tab under Tabs from other devices in B), a preference (Home button) and a password (plaintext read in B) added in A appear in B. Bookmark and reading list entries flow back B to A. A deleted bookmark is deleted in the other install. The server never stores the password in plaintext. |
| A second account | Its browser has none of the first account's bookmarks, reading list, history, tabs, preference or passwords, and the first account's installs never receive its bookmark. A browser on the second account pointed at the first account's profile ID is not registered, reads nothing, writes nothing, and the ID stays with its owner. |
| Custom passphrase | D sets it. E is asked for the passphrase (Settings) and reads nothing before it. A wrong passphrase is refused. After the right one E has the bookmark, the password, the reading list entry, the open tab and the preference. History stops syncing, as in Chrome. The server's stored rows contain none of the bookmark, reading list, tab, history or password text. |

**Not verified (no check in the harness):** themes, extensions, autofill
addresses and saved tab groups (selected on in the run, no data created for
them); sign-out and server-side unlink; the "Profiles on your account" list and
creating a local profile from it (the second install shares a profile sync ID
seeded into its Preferences instead, which is what choosing a profile does);
history deletion directives; the packaged Mac build; a long-running poll
(refresh is triggered by the harness, the 5-minute poll interval is not waited
for).

**What the run found and fixed:**

1. **Another account could take a profile's data** (server). `PUT
   /api/sync/profiles` let any account register any profile ID, and the sync
   route only checked that the caller's account listed the ID. An account that
   learned an ID got that profile's bookmarks, history and the rest. Now one
   account owns an ID: migration `0006_profile_id_unique` adds a unique index,
   and a clash is `409 PROFILE_ID_TAKEN` (`SyncProfileTakenError`, atomic for the
   whole request). The old `sync.test.ts` case that asserted the clash was
   harmless ("Bob's same-named profile id does not touch Alice's row") now asserts
   the refusal.
2. **First sync request of a new profile got 403** (server). The engine starts
   as soon as the install links, and often beat the profile's `PUT`; the 403
   stalled sync (no sync controls). The first command now registers an
   unregistered ID to the caller (`claimProfile`, placeholder name replaced by
   the next upload); an ID another account owns or this account deleted is still
   refused. `sync-protocol.test.ts` expected `403` for an unknown profile; it now
   expects the claim.
3. **Everything encrypted with a custom passphrase was filed under the wrong
   data type** (server). `dataTypeOfSpecifics` took `EntitySpecifics.encrypted`
   (field 1) for a data type. Commits of encrypted bookmarks, tabs and so on were
   refused with `INVALID_MESSAGE`, so after the passphrase was set nothing new
   from that install ever reached the server. Field 1 is now skipped. A new test
   commits encrypted bookmarks and preferences, downloads them under their own
   types and re-encrypts them.
4. **A second install never asked for the passphrase** (browser).
   `PeopleHandler` reports `passphraseRequired` only when
   `IsInitialSyncFeatureSetupComplete()`, which is never true in transport mode,
   so Settings never showed the prompt. A CloudChromium account now counts.
5. **Default sync URL for tests.** `GetSyncServiceURL` takes
   `--cloudchromium-launcher-origin-for-testing` (https, or http on loopback)
   as the prefix of the CloudChromium sync URL, so browsers that make their own
   profile ID reach the local launcher without `--sync-url`. Unit test added in
   `sync_util_unittest.cc`.

The harness mirrors the site's trailing-slash handling (`withoutTrailingSlash`)
and gives each request its own client address, because Better Auth rate-limits
per address.


## X3: review fixes (2026-12-18)

Changes after the Opus review of X1/X2. Existing tests changed on purpose are listed at the end.

Server (packages/launcher, packages/auth):
- Log redaction: `describeForLog` in handler.ts logs a Drizzle query error as `database_error[:SQLSTATE]` only (no SQL, no parameters).
- Limits: COMMIT at most 200 entries, 64 progress markers, field length caps, per-account rate limit (300 sync commands a minute, 429 RATE_LIMITED), at most 100 profiles per account including tombstones (403 PROFILE_LIMIT_REACHED), 50,000 entities per profile, a 20 s request deadline (503 SYNC_BUSY) and a 10 s statement timeout. `client_command.max_commit_batch_size` is sent.
- Quota counts the whole stored row (`rowBytes`, plus 256 bytes), not only the specifics. There is no account-wide byte quota: 100 profiles x 200 MB is the bound.
- GET_UPDATES selects ids and sizes first and loads only the rows that fit the byte limit.
- CLEAR_SERVER_DATA always changes the birthday.
- HISTORY_DELETE_DIRECTIVES (global id, time range, url) are applied on the server: matching history rows become tombstones. Directive bounds (`start_time_usec`, `end_time_usec`) are microseconds since the UNIX epoch and are converted to the 1601 epoch (offset 11644473600000000) before they are compared with `visit_time_windows_epoch_micros`; `global_id` is already 1601 and is not converted. Semantics follow `DeleteDirectiveHandler`: bounds are inclusive; a time range or global id directive missing a required field, a time range with start >= end, and a URL directive without url or end time are ignored (they delete nothing); a time range without `app_id` applies to every app, with `app_id` only to that app; a global id directive deletes every visit in [start, end] whose final (chain end) URL is the final URL of a visit it names (found first, then deleted, across pages). Only the last `redirect_entries` URL is compared, as Chromium does (`ExpireHistoryForTimes` works on `GetVisibleVisitsInRange`, which returns chain-end visits only), so visits that share a redirect source but end on another page survive; a URL directive ignores `app_id`, as the client does (`DeleteURLsUntil`). The earlier code compared Unix bounds with 1601 visit times, so clearing history never deleted anything on the server. History rows older than 90 days are removed by the reaper (`sync_entity.stored_at`, migration 0007).
- History delete directives and client redirects (2026-12-18, after X3). Chromium uploads a client redirect (`location.replace`, meta refresh) as two HISTORY entities: the source with `redirect_chain_end_incomplete`, and the destination with `redirect_chain_start_incomplete` and `originator_referring_visit_id` set to the source's `originator_visit_id`. The client's `ExpireHistoryBackend::ExpireVisitsInternal` deletes all redirect parents back to the chain start whatever their time, app or page. The server now does the same for the global id and time range forms: every matched entity with `redirect_chain_start_incomplete` also removes the live entity of the same `originator_cache_guid` whose redirect entries carry that visit id, repeatedly (a multi-step chain), across pages, times and app ids. The lookup is one index built per directive, so the work is linear in the number of entities, and an entity already marked ends any cycle. A plain referrer (no start flag), and the same visit id from another originator, are never followed. The url form does not follow parents, because the client's `DeleteURLs` does not. Deliberate: a url directive matches any redirect entry's URL, so one naming only a redirect source deletes the whole entity, destination included (the client has no separate row to keep). Before this, clearing a page reached by a client redirect left the source row live and a new install downloaded it. Tests: eight unit cases in `sync-protocol.test.ts` ("client redirects"), and a client-redirect case in `sync-e2e` (clear the destination through chrome://history; neither row stays live; a new install's `chrome.history.getVisits(source)` is empty).
- Reaper (2026-12-18): one failing `boat.delete` or stop no longer aborts `/api/cron/reap`. Each record, and each of the two listings, fails on its own; a record whose delete failed keeps its approval and is retried on the next run; `sync.reap` still runs. Failures are logged with the sandbox id and an error code only. If anything failed the route answers 502 `REAP_INCOMPLETE` with `stopped`, `deleted`, `failed` and `counts`, so the GitHub workflow's `curl --fail-with-body` goes red. A clean run answers 200 with the old body.
- sync-e2e cleanup (2026-12-18): browsers start as their own process group, and every browser, the launcher and the scratch directory are stopped or removed on success, failure, timeout (`CLOUD_CHROME_TEST_TIMEOUT_MS`, default 40 minutes), SIGINT, SIGTERM and SIGHUP, and a synchronous exit hook SIGKILLs any browser tree still alive. `CLOUD_CHROME_TEST_KEEP_SCRATCH=1` keeps the scratch directory. A SIGKILL of the harness itself cannot be handled.
- Profile hidden flag (`account_profile.hidden`, migration 0008). The reaper keeps a profile's data until its tombstone is older than the cutoff.
- CI starts a Postgres service and the five Postgres suites fail (not skip) when `CI` is set without the database URL.
- New tests: rollback and parallel first requests on Postgres, redaction, rate limit, profile cap, limits, directives, expiry.

Browser (deps/chromium):
- `SyncService::UploadsToGoogle()` is false for a CloudChromium account, so `GetUploadToGoogleState` is NOT_ACTIVE and Safe Browsing history sync checks are off.
- Addresses: CONTACT_INFO stays registered for a CloudChromium account (the earlier "contact info off" line is withdrawn: autofill addresses only sync through it, and it needs no Google service). The existing browser test that expected it to be absent was changed.
- "Sync this profile" off now only hides the profile (`hidden=true`); nothing is deleted and the data keeps syncing. Delete is a separate, explicit action.
- Profile sync IDs are kept per account (`cloud_chrome.profile_sync_ids_by_account`, owner pref). A profile created from "Profiles on your account" gets its ID recorded in Local State before the profile exists and the engine adopts it. A second account on the same profile gets its own ID. On a 409 the IDs are rotated at the next profile poll; the running engine only uses the new ID at its next start (known limitation).
- New tests: SyncServiceImpl never touches invalidations for a cloud account, pending token fetch cases in SyncAuthManager, the existing-passphrase prompt in Settings, ID binding, account switch.
- Tests: `sync-protocol.test.ts` builds directives as the Chromium handler does (Unix-epoch bounds, global ids as 1601 times) and covers a guard that fails with the old code (16 of them failed with the offset set to 0), inclusive boundaries, incomplete directives, app_id, other visits surviving matching across pages and a shared redirect source ending on different pages (the other page survives). The old tests used 1601 bounds and expected app visits to survive a directive without app_id; both were wrong and were corrected.
- sync-e2e: install A visits two pages and removes one through chrome://history (open the entry's menu, click "Remove from history"), which is `BrowsingHistoryService::RemoveVisits` and sends a global_id directive, the path a person uses. (`chrome.history.deleteUrl` is not that path: it sends a url directive via `HistoryService::DeleteLocalAndRemoteUrl`, so it is not used here.) The check is that the server has no live HISTORY row for the cleared page while the other page still has one, B drops it, and a NEW install on the account receives the kept page and the address but not the cleared page. The directive can reach the server only after the client's backoff, so that wait is up to 180 s. An autofill address saved in A through the Settings autofill API (`chrome.autofillPrivate.saveAddress`, stored as an account address, CONTACT_INFO) arrives in B and in the new install.
- sync-e2e: the history-under-passphrase check is now a hard assertion (nothing in the second install, no new HISTORY rows); the passphrase prompt is driven through the page's input and button.

Changed on purpose: the quota test numbers, the reaper test (a recent tombstone keeps its data), the browser assertion that CONTACT_INFO is not registered, and the toggle-off assertion (deleted became hidden).

Test timing: the test "matching works across pages of history" commits 700 visits one by one (page size 500) and takes about 4 s on Postgres, so it has an explicit 30 s timeout (bun's default 5 s failed once). The visits are kept. The launcher suite then passed four full runs in a row.

Verified 2026-12-18 (history fix, global id chain-end fix): launcher 162, auth 20 and control-plane 165 tests pass (12 skipped in control-plane); `tsc --noEmit` clean; `xvfb-run bun tests/integration/sync-e2e.ts` passed (26 checks) with the removal driven through chrome://history. Not verified: engine restart on an ID change; "Clear browsing data" (time range directive) in a real browser, covered only by unit tests; the url directive in a real browser (unit tests only).

## Progress (part 2, workflow run 2026-12-18)

Commits are local on main. Chromium edits live in the deps/chromium working
tree (a gitlink) and reach the repo only as `scripts/chromium/macos-source.patch`.

### Work packages

| WP | Commit | Built | Verified by (as reported) | Not done / unverified |
| --- | --- | --- | --- | --- |
| X0 | f530041 | Spike: Chromium sync engine runs with a CloudChromium account through a custom account source (auth seam) | components SyncService unit tests and the CloudChromium browser tests; the spike test used an in-test FakeServer | No real launcher route in the test; Settings gates (`people_handler.cc`) and default selected types left to X1; restart with a saved session, server-side unlink (403), passwords and encryption not tested; sync runs in transport mode; upstream tests that assume Google sign-in (`sync_service_factory_unittest`, sync integration tests) not run |
| Y1 | a75b3ee | Sync server in the launcher (`/api/sync/<profileSyncId>/command/`), Postgres store, migration 0005, keystore keys sealed with `CLOUD_CHROME_SYNC_KEYSTORE_SECRET` | launcher unit tests with a Memory backend and protobufjs fixtures, Postgres-backed tests | Not tested against a real Chromium client in Y1 itself; migration 0005 not run in production; secret not set in Vercel (route answers 503 until it is); not ported: password notes carry-over, GC directives and full-update types, data type migrations, bag of chips, collaboration metadata, datatype-specific commit errors; the 2 MiB entity cap, 600 s client throttle and 4.5 MB body cap are our choices, not protocol values |
| X1 | 2f6b6fd | Sync URL defaults to the launcher with the profile sync ID; default types (open tabs and device info on, the rest off); Settings sync controls, "Sync everything" per account and optional passphrase; patch script extended | Browser tests and unit tests in `cloud_account_sync_browsertest.cc`; the commit step did not rebuild or rerun anything, so the commit itself did not re-prove them | Only FakeServer in X1 tests; no Mocha/WebUI test for the new page; new strings are plain English, not GRD/GRDP; `DeviceStatisticsScheduler` keeps the sync URL from construction; history under an own passphrase untested then; two similar "open tabs" toggles; macOS and Android not built |
| X2 | 54f9294 | End to end run of real CloudChromium installs through the real launcher handler on a throwaway Postgres (`tests/integration/sync-e2e.ts`, harness in `tests/fixtures/`); fixes found by it (account ownership of profile IDs, migration 0006, first-request claim, encrypted-field data type bug, passphrase prompt in transport mode, `--cloudchromium-launcher-origin-for-testing`) | Launcher tests 106 pass; auth tests 19 pass; control-plane tests 165 pass, 12 skip; typechecks clean; `components_unittests --gtest_filter='SyncUtil*'` 8 pass; `browser_tests --gtest_filter='CloudAccountSync*'` 3 pass; `bun tests/integration/sync-e2e.ts` 23 checks pass | Themes, extensions, autofill addresses, saved tab groups not verified end to end; sign-out, server-side unlink and the "Profiles on your account" adoption flow not covered; the 5-minute poll not waited for; after the last rebuild only the DefaultUrl browser test was rerun; migration 0006 not applied to production; a reaped tombstoned profile ID could in theory be reclaimed by another account |
| X3 (review fixes) | **not committed** | Server and browser changes for the review findings (see "X3: review fixes" above) | The run's own result says `verified: false`. The listed commands and results for X3 are not recorded as passing, so treat X3 as unverified until the suites and `sync-e2e` are rerun | See below |

### Review findings (Opus) and what happened

The review fix step reported its changes in the "X3" section above. It was not
verified (`verified: false`) and not committed, so "addressed" below means
"changed in the working tree", not "proved". Items not covered by the X3
description are stated as such.

Blockers:
- Failed sync query logs the user's synced data (handler.ts). X3: `describeForLog` logs only `database_error[:SQLSTATE]`; new redaction test; unverified.
- Turning "Sync this profile" off deletes the account's profile data (cloud_tab_sync_service.cc). X3: the toggle now sets `hidden=true` (migration 0008), the reaper keeps data until the tombstone is older than the cutoff; unverified. Side effect: data keeps syncing while hidden. A separate explicit delete action is not built.
- Profile created from "Profiles on your account" connected to the wrong data. X3: the chosen ID is recorded in Local State before the profile exists and the engine adopts it; ID-binding test added; unverified. The real flow was not run end to end.

Majors:
- `GetUploadToGoogleState` returned ACTIVE for our server. X3: `SyncService::UploadsToGoogle()` false for a CloudChromium account; unverified.
- History the user clears never deleted on the server. X3: HISTORY_DELETE_DIRECTIVES applied (global id, time range, url) and 90-day history expiry in the reaper (migration 0007); unit and Postgres tests; the sync-e2e check for it was not confirmed to have run.
- Quota counted only specifics. X3: whole row counted plus 256 bytes; no account-wide byte quota (bound is 100 profiles x 200 MB).
- Unlimited profiles per account. X3: 100 per account including tombstones, 403 PROFILE_LIMIT_REACHED.
- Unlimited COMMIT size and no timeouts. X3: 200 entries, 64 markers, field caps, 300 commands per minute per account (429), 20 s deadline (503 SYNC_BUSY), 10 s statement timeout.
- GET_UPDATES loaded all rows. X3: ids and sizes first, then only rows that fit.
- Account switch left sync broken. X3: profile sync IDs kept per account; on 409 the IDs rotate at the next profile poll, but the running engine uses the new ID only at its next start (known limitation).
- Autofill addresses never synced. X3: CONTACT_INFO stays registered for a CloudChromium account (the earlier "contact info off" decision is withdrawn). The AUTOFILL (form entries) type is not asserted active in the browser test fixture.
- CI skipped Postgres suites. X3: CI starts a Postgres service and the five Postgres suites fail when `CI` is set without the URL. The CI run itself has not been observed.
- Test findings (CLEAR_SERVER_DATA birthday, sync-e2e history assertion, existing-passphrase prompt test, FCM/invalidation unit tests, pending token fetch tests, Postgres rollback and parallel first request tests): X3 reports tests added or tightened; none confirmed passing.

### Minor findings left open (not stated as addressed by X3)

- Tombstones keep the deleted item's name (bookmark title), and are not re-encrypted under a later passphrase.
- `sync_profile_state` has no owner column or foreign key; a deleted user's data can be claimed in the window before the reaper runs. The reaper's two deletes are not in one transaction.
- Profile claim happens before the request body is read.
- Google-only type filter misses USER_EVENTS, SECURITY_EVENTS and the password sharing invitation types.
- Sign-out sends an `/event` request the launcher does not handle, so the install's DEVICE_INFO and SESSIONS entities stay listed.
- Tests missing: history under a passphrase in a browser test, `people_handler` cloud account branches, `SyncServiceImpl` custom-account unit tests, CloudSyncAccountSource failure branches, several engine branches (undelete, tag clash, deleted parent, permanent folder change, size cap, truncation, malformed tokens), `readBinary` limits (413, gzip bomb, 415), `launcherFromEnvironment` keystore secret wiring, thief scenario assertions in sync-e2e.
- The "recorded request bytes" fixtures were generated with protobufjs from the copied protos, not recorded from Chromium.

### Not done or unverified across part 2

- X3 verification: server suites, Chromium build, browser tests and the full sync-e2e run after the review fixes are not recorded as passing.
- Migrations 0005 to 0008 were run only on throwaway Postgres, not in production.
- Engine restart on a profile sync ID change.
- The rebuilt boat golden snapshot from part 1 is still pending.
- No real launcher run against production, no run with two real installs.

### Remaining steps that need the user

1. Re-run the X3 verification (launcher, auth and control-plane tests with the throwaway Postgres, Chromium build, browser tests, `bun tests/integration/sync-e2e.ts`) and commit X3 only if it passes.
2. Production migrations 0003 to 0008 (Neon URL through the secret prompt; migrations are pre-approved).
3. Set `CLOUD_CHROME_SYNC_KEYSTORE_SECRET` in Vercel (through request_secret; the sync route answers 503 until then).
4. Push and deploy.
5. Release tag.
6. Live check with two real installs on one account, including sign-out and "Profiles on your account".
