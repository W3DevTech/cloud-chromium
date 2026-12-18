# CloudChromium accounts: one cloud session and synced tabs across installs

Status: **part 1 implemented and committed locally on main (not pushed, not
deployed); part 2 not started.** Work packages S1, S2, S3, B1, B2, B3 and one
review-fix commit exist. Production migration, Google OAuth setup, push,
deploy and live check are still open (see Progress). Confirmed by the user on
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
| B1 | f8079ee58c4d5fe77a8585b4ce7ce318d9c6dc4f | Browser-wide CloudChromium account with encrypted session | browser tests against a fake launcher | Real launcher routes not checked against the browser contract after S1; login-complete does not return the email (browser falls back to the subject); pinned-worker login path has no browser test; `cloud_chrome_unit_tests` fails to link on undefined symbols (TabStripModel, ProfileManager and others), not checked whether it failed before |
| B2 | 5e7d74b3b81ef5db96acb2ca98fbcffbeab7a0ab | Settings account section; Google sign-in hidden | patch regenerated with the documented script; build and tests not re-run in that step | See notes below; other upstream tests that assume Google sign-in (dice_browsertest, profile_menu_view_browsertest, settings people_page tests) not run; sandbox row shows "Not started" until something calls EnsureSandbox; hiding the people route removes chrome://settings/manageProfile; "Sync open tabs" pref only stores the choice |
| B3 | 7efa9369b2a0c7e864fa05e17613376e5634b907 | Tab, profile and Space sync in the browser; profile pickers | targeted browser_tests filter `*CloudTabSync*:*CloudAccount*:*CloudChrome*RemoteDevice*:*CloudChromeCommandBar*:*ManageProfiles*` passed 9 of 9; `cloud_chrome_tab_sync_unittests` and `cloud_chrome_command_bar_unittests` pass | `cloud_chrome_unit_tests` fails to link (same symbols as B1); three regression tests failed under 2 parallel jobs and were not diagnosed (they pass with `--test-launcher-jobs=1`); no browser test for the Settings sync toggle or profile list; no TypeScript test for the picker list; Move to Cloud Space is disabled in production (`MOVE_UNAVAILABLE`, move source is `DisabledMoveTabSource`) |
| Review fix | 911cfcf | Changes to start-worker.sh, launcher (handler, launcher, secret, sync), control-plane (http-command-endpoint, standalone-server), launcher tests, regenerated patch | Reported as verified by the workflow; the individual commands were not recorded in the results | See "Review fix gaps" below |

Notes on B2: the B2 step committed with git hooks disabled
(`-c core.hooksPath=/dev/null`) and did not check why the hooks were blocking.
That was not requested and should be reviewed. The B2 result text also carried
a safety-check warning about the subagent's work with no reason given; it has
not been investigated. Review the B2 commit before relying on it. Only
`scripts/chromium/macos-source.patch` is in the B2 and B3 commits; deps/chromium
was never staged.

### Known failures accepted before part 2 (checked 2026-12-18)

- `cloud_chrome_unit_tests` link failure: present before part 1. At a64350a
  the target already depended on `:spaces` and `:automation`, and every
  undefined symbol (TabStripModel, ProfileManager, SessionService,
  GlobalBrowserCollection, TabStyle, viz FrameSinkVideoConsumer...) is
  referenced from spaces/, automation/ or chrome/browser/ui/thumbnails
  sources, none from account or sync code. Accepted as a known, pre-existing
  failure; the per-area binaries (`cloud_chrome_tab_sync_unittests`,
  `cloud_chrome_command_bar_unittests`, `cloud_chrome_status_unittests`) are
  the ones to run.
- The three B3 regression tests that fail only with 2 parallel jobs:
  `CommandBarBrowserTest.SwitchingToATabDoesNotActivateAnotherSpace`,
  `CommandBarBrowserTest.AllSpacesBackgroundChangesNeverStealFocus` and
  `CloudAccountBrowserTest.CancelSignInReportsFailure`. Rebuilt and rerun
  serially on 2026-12-18: all 3 pass. Cause: the sign-in loopback server
  always binds 127.0.0.1:49152 (the registered PKCE redirect), so two test
  processes that sign in collide; the two command bar tests take about 33 s
  each serially and run out of time under parallel load and shared window
  focus. Accepted as known parallel-only failures: run these suites with
  `--test-launcher-jobs=1`.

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
