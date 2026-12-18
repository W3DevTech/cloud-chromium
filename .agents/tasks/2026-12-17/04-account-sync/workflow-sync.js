export const meta = {
  name: 'account-sync-part2',
  description: 'Part 2 of CloudChromium accounts: Chromium sync (bookmarks, history, passwords, ...) against our own sync server (Sonnet/Haiku implement, Opus reviews)',
  whenToUse: 'After part 1 (workflow.js) is committed on main',
  phases: [
    { title: 'Gate', detail: 'part 1 committed, clean tree, no build running', model: 'haiku' },
    { title: 'Spike', detail: 'prove the browser auth approach with a browser test', model: 'sonnet' },
    { title: 'Server', detail: 'sync protocol server in the launcher', model: 'sonnet' },
    { title: 'Browser', detail: 'auth seam, Settings sync controls, passphrase', model: 'sonnet' },
    { title: 'End to end', detail: 'real browser against the local sync server, all types', model: 'sonnet' },
    { title: 'Review', detail: 'security/privacy, design conformance, tests; Sonnet fixes; re-verify', model: 'opus' },
    { title: 'Report', detail: 'update the task README', model: 'sonnet' },
  ],
}

// ---------------------------------------------------------------- settings
const ROOT = '/data/code/cloud-chromium'
const TASK = ROOT + '/.agents/tasks/2026-12-17/04-account-sync'
const D = (args && args.decisions) || {}
const DECISIONS = {
  syncedTypesDefaultOff: D.syncedTypesDefaultOff !== false,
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
const SPIKE = {
  id: 'X0', chromium: true, title: 'Spike: Chromium sync with a CloudChromium account and our token',
  brief: `Design section F, "Browser auth". Decide between the preferred approach (seed IdentityManager with a synthetic CloudChromium primary account at ConsentLevel::kSignin with a consumer account type, plus a token source that returns the CloudChromium account bearer for OAuthConsumerId::kSync) and the fallback (patch components/sync/service/sync_auth_manager.cc: synthetic account in DetermineAccountToUse/RegisterForAuthNotifications/IsActiveAccountInfoFullyLoaded, custom token in RequestAccessToken feeding AccessTokenFetched, managed status forced to consumer).
Prove the chosen one with a browser test: the browser signs in to the CloudChromium account through CloudAccountService (part 1, with the fake launcher), sync starts against an in-test sync server reached over HTTP with --sync-url (components/sync/test/embedded_fake_server_adapter.h or FakeServer), the Authorization header carries our bearer, and a bookmark added locally reaches the fake server. Also prove the managed-status check resolves to consumer so HISTORY is not stopped.
Write the decision and evidence into ${TASK}/README.md under a new "Part 2 spike" heading (which approach, why, what was patched). Keep the patch minimal; later packages build on it.`,
  commitMessage: 'Run Chromium sync with a CloudChromium account (spike and auth seam)',
}

const SERVER = [
  {
    id: 'Y1', title: 'Sync protocol server in the launcher',
    brief: `Design section F, "Server", in packages/launcher (and packages/auth for the schema).
- Copy the needed .proto files from deps/chromium/components/sync/protocol/ (with their BSD license header and a README naming the Chromium revision) into packages/launcher/proto/sync and decode/encode with protobufjs (add the dependency). Treat EntitySpecifics as opaque bytes except for reading the data-type field number.
- POST /api/sync/<profileSyncId>/command/ (Chromium appends /command/ and a query string to --sync-url): bearer = CloudChromium product session or linked install token whose account owns profileSyncId (account_profile from part 1). Implement GET_UPDATES (per-type progress markers, batching under 4 MB, changes_remaining), COMMIT (versioning, conflicts, client-tag uniqueness, deletions, parent ids for bookmarks), the NIGORI permanent root and per-profile keystore keys returned when need_encryption_key is set (keys encrypted at rest with CLOUD_CHROME_SYNC_KEYSTORE_SECRET; refuse to start sync without it), ClientCommand poll interval 300 s, and a 200 MB per-profile quota (return the protocol's throttled/quota error).
- Migration: sync_entity (profile_sync_id, data_type, id_string, parent_id, version, ctime/mtime, name, client_tag_hash, originator ids, deleted, specifics bytea, unique (profile_sync_id, data_type, client_tag_hash)), sync_profile_state (keystore keys, next version).
- Reference behaviour: deps/chromium/components/sync/engine/loopback_server/loopback_server.cc. Port its key behaviours and port a representative set of its tests to bun tests. Include a test that replays real request bytes: generate fixtures by serializing ClientToServerMessage with protobufjs from the copied protos.`,
    commitMessage: 'Serve Chromium sync from the launcher',
  },
]

const BROWSER = [
  {
    id: 'X1', chromium: true, title: 'Sync settings under the CloudChromium account',
    brief: `Design section F, "Browser auth", "Encryption" and "Defaults", building on the spike (read the "Part 2 spike" section of ${TASK}/README.md).
- The sync server URL defaults to https://cloudchromium.w3dev.app/api/sync/<profileSyncId> (components/sync/base/sync_util.cc GetSyncServiceURL fallback, using the profile's profileSyncId from part 1); --sync-url still overrides.
- Settings: under the CloudChromium account section, "Manage what you sync" reuses Chromium's sync controls page (people_page/sync_controls*.ts via people_handler.cc) working with our account, plus "Encrypt synced data with your own passphrase" (sync_encryption_options). Remove remaining Google wording in those pages.
- Defaults: SESSIONS (open tabs) and DEVICE_INFO on after sign-in; ${DECISIONS.syncedTypesDefaultOff ? 'bookmarks, history, passwords and every other type off until the person turns them on or chooses "Sync everything"' : 'all supported types on'}. Google-only types (wallet, contact info, shared tab groups, send-tab-to-self) never offered.
- No FCM: make sure the sync service does not wait on or error about invalidations; polling at the server-provided interval is the mechanism.
- Browser tests (fake launcher + in-test sync server): toggles save and change the selected types; passphrase flow encrypts and a second profile with the passphrase decrypts; signing out stops sync and clears account-scoped password storage as Chrome does.`,
    commitMessage: 'Manage CloudChromium sync in Settings, with an optional passphrase',
  },
]

const E2E = {
  id: 'X2', chromium: true, title: 'End to end: two browser profiles syncing through the real launcher server',
  brief: `Prove the real server (part 2 Y1) with the real browser.
- Add a test harness script (tests/integration/sync-e2e.ts or similar, following tests/integration/native-login-smoke.ts) that starts the launcher locally against a throwaway Postgres, creates an account, launches the built browser twice (two user-data dirs = two installs) signed in to that account with --sync-url pointing at the local launcher, and checks over CDP or chrome://sync-internals that bookmarks, history, passwords (with and without a custom passphrase), open tabs (Tabs from other devices), preferences and reading list added in one appear in the other. Also check a second account sees nothing.
- Fix whatever this exposes in the server or browser. Record which types were verified and any that were not.`,
  commitMessage: 'Verify Chromium sync end to end through the launcher',
}

// ---------------------------------------------------------------- run
phase('Gate')
const gate = await agent(`${RULES}

Check whether part 2 may start. Do not edit anything.
1. Part 1 is committed: git -C ${ROOT} log --oneline -40 contains its commits (messages starting "Link browser installs to CloudChromium accounts", "Add a browser-wide CloudChromium account", "Sync Spaces, profiles and open tabs"), and ${TASK}/README.md has a Progress section for part 1 with no failed packages.
2. git -C ${ROOT} status --short shows no modified tracked files other than the deps/chromium gitlink.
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

// The spike decides the browser approach; the server does not depend on it.
const [spikeAndBrowser, serverResults] = await parallel([
  async () => {
    const spike = await workPackage(SPIKE, 'Spike')
    if (!spike.ok) return [spike]
    return [spike].concat(await track(BROWSER, 'Browser'))
  },
  () => track(SERVER, 'Server'),
])
const before = (spikeAndBrowser || []).concat(serverResults || [])
const allOk = before.length === 1 + BROWSER.length + SERVER.length && before.every((r) => r && r.ok)
let e2e = null
if (allOk) {
  e2e = await workPackage(E2E, 'End to end')
} else {
  log('End-to-end skipped: an earlier package failed')
}
const all = before.concat(e2e ? [e2e] : [])
const done = all.filter((r) => r && r.ok)
log(`${done.length}/${1 + BROWSER.length + SERVER.length + 1} work packages verified and committed`)

phase('Review')
const changed = done.flatMap((r) => r.built.files)
const LENSES = [
  { key: 'security', ask: 'security and privacy: can one account read or write another account\'s or profile\'s sync data; keystore key handling and encryption at rest; passwords never stored unencrypted; protobuf parsing limits and quota abuse; bearer handling in the browser auth seam' },
  { key: 'design', ask: `conformance to ${TASK}/README.md and the confirmed decisions; missing pieces; behaviour for a profile that never signs in (must be unchanged); protocol conformance against components/sync/engine/loopback_server` },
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
    reviewFix = { fixed, check, commit: check && check.pass ? await commit('review', files, 'Address review findings for CloudChromium sync', 'Review') : 'not committed: verification failed' }
  }
}

phase('Report')
const report = await agent(`${RULES}

Update ${TASK}/README.md: change Status to what is actually true, and add a "Progress" section listing per work package what was built, the commit, the commands that verified it, and anything not done or unverified. Also list the review findings and what happened to each, the minor findings left open, and the remaining steps that need the user (production migrations, CLOUD_CHROME_SYNC_KEYSTORE_SECRET in Vercel, push and deploy, release tag, live check with two real installs). Be factual; do not claim anything the results below do not show. Then commit only that README with message "Record the account sync part 2 results".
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
