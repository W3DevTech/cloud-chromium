# CloudChromium accounts: one cloud session and synced tabs across installs

Status: **confirmed by the user on 2026-12-17, not started.** Two workflows
implement it, in order:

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
