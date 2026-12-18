export const meta = {
  name: 'account-sync',
  description: 'Part 1 of CloudChromium accounts: link installs, shared cloud session, synced Spaces/profiles/open tabs (Sonnet/Haiku implement, Opus reviews)',
  whenToUse: 'After D6 browser steps 5-9 are released (decisions confirmed by the user on 2026-12-17)',
  phases: [
    { title: 'Gate', detail: 'check prerequisites and a clean tree', model: 'haiku' },
    { title: 'Server', detail: 'launcher, auth, worker: link, sandbox handover, bridge, sync API', model: 'sonnet' },
    { title: 'Browser', detail: 'account service, settings, hide Google sign-in, tab sync', model: 'sonnet' },
    { title: 'Review', detail: 'security/privacy, design conformance, tests; Sonnet fixes; re-verify', model: 'opus' },
    { title: 'Report', detail: 'update the task README with what was done and verified', model: 'sonnet' },
  ],
}

// ---------------------------------------------------------------- settings
const ROOT = '/data/code/cloud-chromium'
const TASK = ROOT + '/.agents/tasks/2026-12-17/04-account-sync'
const D = (args && args.decisions) || {}
const DECISIONS = {
  googleLogin: D.googleLogin !== false,
  syncDefaultOn: D.syncDefaultOn !== false,
  keepInstallSandboxDays: D.keepInstallSandboxDays || 7,
  hideGoogleSignin: D.hideGoogleSignin !== false,
}
const MAX_FIX_ROUNDS = 2

const RULES = `
Ground rules (all mandatory):
- Repository ${ROOT}, branch main, in place. No new branches, worktrees or PRs. Never push, tag, deploy or touch production (no production database, no Vercel env changes).
- The design is ${TASK}/README.md. Read it first; follow it. Confirmed decisions: ${JSON.stringify(DECISIONS)}.
- Never write secrets, tokens or connection strings to files, logs or output. Never read ~/.config/opencode/opencode.json.
- deps/chromium is a gitlink whose fork edits live in its working tree; never stage deps/chromium. After any Chromium change, regenerate the patch with: cd ${ROOT} && bash scripts/chromium/macos-source-patch.sh > scripts/chromium/macos-source.patch
- In deps/chromium, do not use "git grep" (broken alternate object path); use grep/find on specific directories. The "alternate object path" warning is harmless.
- Chromium build: cd ${ROOT}/deps/chromium && export PATH=/data/tools/depot_tools:$PATH && autoninja -C out/WP07-R1-Coherent <targets>. Browser tests: xvfb-run -a -s "-screen 0 1400x900x24" out/WP07-R1-Coherent/browser_tests --no-sandbox --gtest_filter=<filter> --test-launcher-jobs=1 --test-launcher-retry-limit=0. Our browser tests opt into Spaces with --spaces-follow-pref-for-testing or --enable-cloud-browsing.
- Server tests: bun test in packages/launcher, packages/auth and services/control-plane; typecheck with ${ROOT}/node_modules/.bin/tsc --noEmit -p . in each package. Postgres-backed tests need a local throwaway database: docker run --rm -d --name cc-pg-wf -e POSTGRES_PASSWORD=test -p 127.0.0.1:55433:5432 postgres:16-alpine, then CLOUD_CHROME_AUTH_TEST_DATABASE_URL=postgres://postgres:test@127.0.0.1:55433/postgres. Stop only containers you started.
- Do not weaken, skip or delete existing tests to make things pass. If an existing test asserted behaviour the design deliberately changes, update it and say so.
- Do not commit; a separate step commits verified work.`

const WP_RESULT = {
  type: 'object',
  properties: {
    summary: { type: 'string', description: 'what changed, in plain words' },
    files: { type: 'array', items: { type: 'string' }, description: 'repo-relative paths changed or added (Chromium paths as deps/chromium/...)' },
    verify: { type: 'array', items: { type: 'string' }, description: 'exact shell commands that prove this work package (build, tests, typecheck)' },
    notDone: { type: 'array', items: { type: 'string' }, description: 'anything in scope left undone or unverified' },
  },
  required: ['summary', 'files', 'verify', 'notDone'],
}
const VERIFY_RESULT = {
  type: 'object',
  properties: {
    pass: { type: 'boolean' },
    failures: { type: 'array', items: { type: 'string' }, description: 'command, then the failing test or error lines' },
    ran: { type: 'array', items: { type: 'string' } },
  },
  required: ['pass', 'failures', 'ran'],
}
const FINDINGS = {
  type: 'object',
  properties: {
    findings: {
      type: 'array',
      items: {
        type: 'object',
        properties: {
          file: { type: 'string' }, line: { type: 'number' },
          severity: { type: 'string', enum: ['blocker', 'major', 'minor'] },
          problem: { type: 'string' }, fix: { type: 'string' },
        },
        required: ['file', 'severity', 'problem', 'fix'],
      },
    },
  },
  required: ['findings'],
}

// Commits are serialized so the two tracks never fight over the git index.
let commitChain = Promise.resolve()
function commit(label, files, message, phaseName) {
  const run = () => agent(`${RULES}
Commit verified work on main. Stage exactly these paths (skip any that do not exist; never stage deps/chromium itself, stage scripts/chromium/macos-source.patch instead when Chromium files are listed):
${files.join('\n')}
Then: git -C ${ROOT} commit -m ${JSON.stringify(message)}
If nothing is staged, do nothing. Return the new commit hash, or "none".`,
    { label: 'commit:' + label, phase: phaseName, model: 'haiku' })
  const next = commitChain.then(run, run)
  commitChain = next.catch(() => null)
  return next
}

// Implement → verify → (fix → verify)* → commit, for one work package.
async function workPackage(wp, phaseName) {
  const built = await agent(`${RULES}

Work package ${wp.id}: ${wp.title}
${wp.brief}

Implement it completely, with tests as described. Run the build and tests yourself until they pass. Return what changed, the exact commands that prove it, and anything left undone.`,
    { label: wp.id + ':build', phase: phaseName, model: 'sonnet', schema: WP_RESULT })
  if (!built) return { id: wp.id, ok: false, reason: 'implementation agent failed' }

  let check = null
  for (let round = 0; round <= MAX_FIX_ROUNDS; round++) {
    check = await agent(`${RULES}

Independently verify work package ${wp.id} (${wp.title}). Do not edit source files.
Run every command below exactly, plus: git -C ${ROOT} status --short, and confirm each listed file exists.
${built.verify.join('\n')}
${wp.extraVerify || ''}
pass=true only if every command succeeded. Report failing commands with the relevant error lines.`,
      { label: `${wp.id}:verify${round}`, phase: phaseName, model: 'haiku', schema: VERIFY_RESULT })
    if (check && check.pass) break
    if (round === MAX_FIX_ROUNDS) break
    log(`${wp.id}: verification failed, fix round ${round + 1}`)
    await agent(`${RULES}

Work package ${wp.id} (${wp.title}) fails verification. Fix the cause (not the tests), then re-run the commands until they pass.
Failures:
${(check ? check.failures : ['verifier returned nothing']).join('\n')}
Commands:
${built.verify.join('\n')}`,
      { label: `${wp.id}:fix${round + 1}`, phase: phaseName, model: 'sonnet' })
  }
  if (!check || !check.pass) {
    return { id: wp.id, ok: false, reason: 'still failing after fixes', failures: check ? check.failures : [], built }
  }
  const files = wp.chromium ? built.files.concat(['scripts/chromium/macos-source.patch']) : built.files
  const hash = await commit(wp.id, files, wp.commitMessage, phaseName)
  return { id: wp.id, ok: true, commit: hash, built }
}

async function track(wps, phaseName) {
  const results = []
  for (const wp of wps) {
    const r = await workPackage(wp, phaseName)
    results.push(r)
    if (!r.ok) {
      log(`${phaseName}: ${wp.id} failed; later packages in this track skipped`)
      break
    }
  }
  return results
}

// ---------------------------------------------------------------- work packages
const SERVER = [
  {
    id: 'S1', title: 'Link installs to accounts (launcher + auth)',
    brief: `Design section A steps 1-3 (server side only, not the worker change).
- Migration 0003_install_account via drizzle-kit generate in packages/auth: cloud_install.user_id (nullable, FK user ON DELETE SET NULL), cloud_install.linked_at, and table device_space_snapshot (user_id FK cascade, install_id FK cascade, device_name, payload jsonb, updated_at; primary key (user_id, install_id)).
- InstallRegistry: link(installId, userId), unlink(installId), and resolve() also returning userId when linked (Memory and Drizzle).
- Handler: POST /api/installs/link (body {installToken}, bearer = product session) and POST /api/installs/unlink (bearer = install token or session). caller() and introspect: a linked install token resolves to the account key and account subject; an unlinked one keeps install:<id>.
- SandboxRegistry: rekey(fromKey, toKey) in one transaction, only when toKey has no row; approval follows. Launcher.linkInstall(): account has no sandbox -> stop the install's sandbox if running, rekey, remember the previous principal for the next start (new nullable column cloud_sandbox.previous_principal, in the same migration); account has a sandbox -> stop the install's sandbox and mark it for deletion after ${DECISIONS.keepInstallSandboxDays} days (reap deletes it).
- Tests in packages/launcher/test for every branch (memory and Postgres), including: two installs linked to one account reach one worker key; unlink restores install:<id>; a stranger's session cannot link someone else's install token.`,
    commitMessage: 'Link browser installs to CloudChromium accounts in the launcher',
  },
  {
    id: 'S2', title: 'Worker owner handover and native bridge in launcher sandboxes',
    brief: `Design section A steps 3 (worker side) and 4.
- services/control-plane standalone-server.ts prepareLocalState: when CLOUD_CHROME_PREVIOUS_PRINCIPAL_ID is set and the saved owner equals it, rewrite ownerId, memberships and leases from the previous to the new principal and persist; every other mismatch still throws standalone_state_identity_mismatch. Unit tests for: migrate, unrelated mismatch refused, no-op when already migrated.
- Launcher passes CLOUD_CHROME_PREVIOUS_PRINCIPAL_ID on start when the row has previous_principal, and clears it after the worker reports healthy.
- Native bridge: launcher derives a per-sandbox bridge token (HMAC over sandboxId with a distinct label, like sandboxSecret), passes it at start; infra/boat/start-worker.sh writes it to a 0600 file under $STATE and exports CLOUD_CHROME_NATIVE_BRIDGE_TOKEN_FILE; GET/POST /api/sandbox includes nativeBridgeToken in the running reply for the authenticated caller only. Tests: launcher reply shape, start env, and the worker-introspection test exercising a /product/native-spaces route with the token.`,
    commitMessage: 'Hand a sandbox over to its account and enable the native bridge in launcher sandboxes',
  },
  {
    id: 'S3', title: 'Synced Spaces API and optional Google login',
    brief: `Design section D (server) and A step 5.
- PUT /api/sync/spaces (bearer: linked install token or session; body {installId, deviceName, spaces:[{spaceId,name,tabs:[{title,url,active}]}]}) validates limits (64 spaces, 200 tabs each, 256 KB, http/https URLs only, fragments stripped) and upserts device_space_snapshot. GET /api/sync/spaces returns the account's other installs' snapshots (not the caller's own). Unlinked installs get 403. Reap drops snapshots of installs unseen for 30 days.
- Synced profiles (design section E): table account_profile (user_id, profile_sync_id uuid, name, avatar_index, updated_at, deleted) in a migration; GET/PUT /api/sync/profiles for a signed-in or linked caller; tests including cross-account isolation.
- Better Auth socialProviders.google enabled only when GOOGLE_CLIENT_ID and GOOGLE_CLIENT_SECRET are set${DECISIONS.googleLogin ? '' : ' (decision: leave disabled; skip this item)'}; the sign-up allowlist hook still applies; the sign-in page shows "Continue with Google" only when enabled. Tests for both configurations.`,
    commitMessage: 'Add the synced Spaces and profiles API and optional Google sign-in',
  },
]

const BROWSER = [
  {
    id: 'B1', chromium: true, title: 'CloudAccountService with encrypted session',
    brief: `Design section B steps 1, 2 and 5, in deps/chromium.
- New chrome/browser/cloud_chrome/account/ CloudAccountService owned by GlobalFeatures (pattern: CloudUpdateService). Moves the PKCE loopback flow out of chrome/browser/ui/webui/cloud_chrome_remote/cloud_chrome_login_handler.cc (SignIn, OnLoginStart, OnCallback, OnLoginComplete, CancelSignIn, SignOut, RevokeSessionOnTeardown and helpers). Product origin defaults to https://cloudchromium.w3dev.app; --cloud-chrome-product-origin still overrides.
- Session token, email and subject stored OSCrypt-encrypted in Local State (pattern: chrome/browser/device_identity/device_oauth2_token_store_desktop.cc). Native binding channelToken values move to encrypted storage too, migrating existing plaintext entries.
- After sign-in: POST /api/installs/link with the install token from the D6 install client. Sign-out: revoke and unlink.
- The cloud page's login handler uses the service's session; the page shows "Signed in as <email>" when already signed in.
- chrome://cloud-chrome-status rows: account, linked, sandbox state (cloud_status_model + provider + unittests).
- Browser tests with a fake launcher on EmbeddedTestServer: sign-in completes and persists across a browser restart (PRE_ test), sign-out clears it, link is called, status rows render. Build chrome, browser_tests, cloud_chrome_status_unittests.`,
    commitMessage: 'Add a browser-wide CloudChromium account with an encrypted session',
  },
  {
    id: 'B2', chromium: true, title: 'Settings account section and hiding Google sign-in',
    brief: `Design section B steps 3 and 4.
- Settings: a "CloudChromium account" section (pattern: settings_default_browser_handler.cc + default_browser_browser_proxy.ts; strings in chrome/app/settings_strings.grdp; route like the Labs page) with email or "Sign in", system ID, sandbox status, a "Sync open tabs" toggle bound to new profile pref cloud_chrome.tab_sync_enabled (default ${DECISIONS.syncDefaultOn}, added to settings_private prefs_util.cc allowlist) and "Sign out".
${DECISIONS.hideGoogleSignin ? `- Hide Google sign-in: default kSigninAllowedOnNextStartup to false (chrome/browser/signin/account_consistency_mode_manager.cc), hide the "You and Google" settings section, and remove the sync promo rows from the profile menu and app menu. Keep the avatar button for profiles.` : '- Decision: leave Chromium Google sign-in UI as is.'}
- Browser tests: the section renders signed-out and signed-in states against the fake launcher; the toggle saves; Google sign-in is not offered. Build chrome and browser_tests.`,
    commitMessage: 'Add the CloudChromium account section to Settings and hide Google sign-in',
  },
  {
    id: 'B3', chromium: true, title: 'Spaces, profiles and open-tab sync; "Other devices" in the command bar',
    brief: `Design section D (browser).
- CloudTabSyncService: when signed in, linked and cloud_chrome.tab_sync_enabled is on, uploads local Spaces' tabs (title, url, active) to PUT /api/sync/spaces at most every 30 s and only on change; skips incognito and chrome://, file://, devtools:// URLs; strips fragments; respects the server limits. Polls GET /api/sync/spaces every 60 s while a window is focused.
- Profiles (design section E): each signed-in profile gets a stable profileSyncId (profile pref); the profile list is published with PUT /api/sync/profiles (name, avatar); Settings account section and the profile picker offer "Profiles on your account" to create a local profile bound to an existing profileSyncId. Toggle: profile pref cloud_chrome.profile_sync_enabled, default on.
- Command bar: an "Other devices" section listing the snapshot tabs; actions "Open here" and "Move to Cloud Space" (reuse the existing move flow).
- Unit tests for filtering and change detection; browser tests with the fake launcher for upload, the toggle off (nothing sent), and the Other devices rows. Build chrome, browser_tests and the relevant unittests.`,
    commitMessage: 'Sync Spaces, profiles and open tabs across signed-in installs',
  },
]

// ---------------------------------------------------------------- run
phase('Gate')
const gate = await agent(`${RULES}

Check whether this workflow may start. Do not edit anything.
1. D6 browser steps 5-9 are done: ${ROOT}/.agents/tasks/2026-12-17/02-install-keyed-cloud/README.md marks them done, and deps/chromium contains the install client (grep -rl "installs" deps/chromium/chrome/browser/cloud_chrome for a launcher client and an install token pref).
2. git -C ${ROOT} status --short shows no modified tracked files other than the deps/chromium gitlink (untracked files are fine).
3. No other autoninja or browser_tests process is running (pgrep -af "autoninja|browser_tests").
Return ready=true only if all three hold.`,
  { label: 'gate', phase: 'Gate', model: 'haiku', schema: {
    type: 'object',
    properties: { ready: { type: 'boolean' }, missing: { type: 'array', items: { type: 'string' } } },
    required: ['ready', 'missing'],
  } })
if (!gate || !gate.ready) {
  log('Not starting: ' + (gate ? gate.missing.join('; ') : 'gate agent failed'))
  return { started: false, missing: gate ? gate.missing : ['gate agent failed'] }
}

// Server and browser tracks touch different trees, so they run side by side;
// inside each track the packages run in order.
const [serverResults, browserResults] = await parallel([
  () => track(SERVER, 'Server'),
  () => track(BROWSER, 'Browser'),
])
const all = (serverResults || []).concat(browserResults || [])
const done = all.filter((r) => r && r.ok)
log(`${done.length}/${SERVER.length + BROWSER.length} work packages verified and committed`)

phase('Review')
const changed = done.flatMap((r) => r.built.files)
const LENSES = [
  { key: 'security', ask: 'security and privacy: token storage and leakage, link/unlink authorization (can anyone link or read another account\'s data?), sandbox handover races, bridge token exposure, synced URL filtering, input limits' },
  { key: 'design', ask: `conformance to ${TASK}/README.md and the confirmed decisions; missing pieces; behaviour for an install that never signs in (must be unchanged)` },
  { key: 'tests', ask: 'test quality: do the tests exercise the real paths (not mocks of the thing under test)? any weakened, skipped or deleted tests? untested branches in the new code' },
]
const reviews = changed.length === 0 ? [] : await parallel(LENSES.map((l) => () => agent(`${RULES}

Review these changes for ${l.ask}. Read the code; use git -C ${ROOT} log -${done.length} -p and the Chromium working tree. Report only real, specific problems with a concrete fix; no style nits.
Files: ${changed.join(', ')}`,
  { label: 'review:' + l.key, phase: 'Review', model: 'opus', schema: FINDINGS })))
const findings = reviews.filter(Boolean).flatMap((r) => r.findings).filter((f) => f.severity !== 'minor')
const minor = reviews.filter(Boolean).flatMap((r) => r.findings).filter((f) => f.severity === 'minor')
if (minor.length) log(`${minor.length} minor findings recorded, not fixed`)

let reviewFix = null
if (findings.length) {
  log(`${findings.length} blocker/major findings; fixing`)
  const fixed = await agent(`${RULES}

Fix these review findings. For each, either fix it (with a test where it is a behaviour bug) or explain precisely why it is not a real problem. Then run the affected builds and tests until they pass.
${JSON.stringify(findings, null, 2)}`,
    { label: 'review:fix', phase: 'Review', model: 'sonnet', schema: WP_RESULT })
  if (fixed) {
    const check = await agent(`${RULES}

Verify the review fixes. Do not edit source files. Read the changed code and check that each finding below is really resolved, or that the reason given for not fixing it holds. Then run every command.
Findings:
${JSON.stringify(findings, null, 2)}
What the fixer reported:
${JSON.stringify(fixed, null, 2)}
Commands:
${fixed.verify.join('\n')}
pass=true only if every finding is settled and every command succeeds. List each unsettled finding and each failing command in failures.`,
      { label: 'review:verify', phase: 'Review', model: 'opus', schema: VERIFY_RESULT })
    const touchesChromium = fixed.files.some((f) => f.startsWith('deps/chromium'))
    const files = touchesChromium ? fixed.files.concat(['scripts/chromium/macos-source.patch']) : fixed.files
    reviewFix = { fixed, check, commit: check && check.pass ? await commit('review', files, 'Address review findings for CloudChromium accounts', 'Review') : 'not committed: verification failed' }
  }
}

phase('Report')
const report = await agent(`${RULES}

Update ${TASK}/README.md: change Status to what is actually true, and add a "Progress" section listing per work package what was built, the commit, the commands that verified it, and anything not done or unverified. Also list the review findings and what happened to each, the minor findings left open, and the remaining steps that need the user (production migration 0003, Google OAuth client and Vercel env, push and deploy, release tag, live check). Be factual; do not claim anything the results below do not show. Then commit only that README with message "Record the account sync workflow results".
Results: ${JSON.stringify({ all: all.map((r) => r && { id: r.id, ok: r.ok, commit: r.commit, reason: r.reason, failures: r.failures, notDone: r.built && r.built.notDone }), findings, minor, reviewFix: reviewFix && { commit: reviewFix.commit, notDone: reviewFix.fixed.notDone, verified: reviewFix.check && reviewFix.check.pass } })}`,
  { label: 'report', phase: 'Report', model: 'sonnet' })

return {
  started: true,
  packages: all.map((r) => r && { id: r.id, ok: r.ok, commit: r.commit, reason: r.reason }),
  findings: findings.length,
  minorOpen: minor.length,
  reviewFixCommit: reviewFix ? reviewFix.commit : null,
  report,
}
