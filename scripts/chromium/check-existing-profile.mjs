#!/usr/bin/env node
// Checks that a built CloudChromium opens a profile that an older build made, and keeps its data.
//
//   xvfb-run -a node scripts/chromium/check-existing-profile.mjs CHROME_BINARY --source OLD_USER_DATA_DIR \
//     [--chrome-flag FLAG]... [--keep]
//
// --chrome-flag adds a command line flag for the browser under test (repeatable). A profile that was signed in
// against a test launcher (the sync end-to-end test: tests/integration/sync-e2e.ts) holds a session for that
// launcher's origin and its OSCrypt blobs for the "basic" password store. Without the same origin the account
// is not ours, sync is "Not signed in" and Chromium then removes the history that came from other devices
// (HistorySyncBridge::ApplyDisableSyncChanges). That is the same on every Chromium version, so such a profile
// needs the flags it was made with, for example:
//   --chrome-flag=--enable-cloud-browsing \
//   --chrome-flag=--cloudchromium-launcher-origin-for-testing=http://127.0.0.1:PORT \
//   --chrome-flag=--password-store=basic --chrome-flag=--use-mock-keychain
// (PORT is in the profile's history: the .../auth/authorize URL of the sign-in).
//
// The old user data directory is COPIED into a temporary one first and never opened in place (a browser
// upgrades the profile files it opens, and an old build must still be able to use the original).
// Then the new binary is started on the copy (headed: run it under xvfb-run; the window and session restore
// are part of what is checked), and the script checks, over the DevTools protocol and in the files:
//   - the browser starts, keeps running and has a window with a page target;
//   - the product version is the new build's;
//   - chrome://version shows the copy as profile path;
//   - after a clean Browser.close: "Last Version" is the new version (the profile was migrated), the
//     history rows, the CloudChromium account state (linked, encrypted session and install token blobs
//     unchanged, install id unchanged) and the profile name are all still there, and the process exited 0.
// The encrypted blobs are OSCrypt values; an unchanged blob after a run means the new build did not
// fail to read and then clear them (it does not prove they decrypt; the account page does that in use).

import { spawn, execFileSync } from 'node:child_process';
import { cpSync, mkdtempSync, readFileSync, rmSync, existsSync, readdirSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const args = process.argv.slice(2);
let binary = null;
let source = null;
let keep = false;
const chromeFlags = [];
for (let i = 0; i < args.length; i++) {
  const a = args[i];
  if (a === '--source') source = args[++i];
  else if (a === '--keep') keep = true;
  else if (a === '--chrome-flag') chromeFlags.push(args[++i]);
  else if (a.startsWith('--chrome-flag=')) chromeFlags.push(a.slice('--chrome-flag='.length));
  else if (!a.startsWith('--') && binary === null) binary = a;
  else { console.error('unknown argument: ' + a); process.exit(2); }
}
if (!binary || !source) {
  console.error('usage: check-existing-profile.mjs CHROME_BINARY --source OLD_USER_DATA_DIR [--chrome-flag FLAG]... [--keep]');
  process.exit(2);
}

const failures = [];
const check = (name, ok, detail = '') => {
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${name}${detail ? ' : ' + detail : ''}`);
  if (!ok) failures.push(name);
};
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
async function waitFor(fn, ms, what) {
  const end = Date.now() + ms;
  for (;;) {
    const v = await fn();
    if (v) return v;
    if (Date.now() > end) throw new Error('timeout waiting for ' + what);
    await sleep(250);
  }
}

const work = mkdtempSync(join(tmpdir(), 'cc-profile-'));
const dir = join(work, 'profile');
console.log('copying', source, '->', dir);
cpSync(source, dir, { recursive: true, verbatimSymlinks: true });
// The singleton files are symlinks to a dead process of the old run. Chromium must cope with that itself,
// so they are deliberately left in place. DevToolsActivePort is only the old run's port announcement; the
// script must not mistake it for the new browser's, so it is removed from the copy.
rmSync(join(dir, 'DevToolsActivePort'), { force: true });

const readJson = (p) => JSON.parse(readFileSync(p, 'utf8'));
const historyQuery = (sql) => {
  const db = join(dir, 'Default', 'History');
  if (!existsSync(db)) return null;
  // Copy first: the database may still have a WAL that belongs to the running browser.
  const tmp = join(work, 'History.copy');
  rmSync(tmp, { force: true });
  for (const ext of ['-wal', '-shm']) rmSync(tmp + ext, { force: true });
  cpSync(db, tmp);
  for (const ext of ['-wal', '-shm']) if (existsSync(db + ext)) cpSync(db + ext, tmp + ext);
  return Number(execFileSync('sqlite3', [tmp, sql], { encoding: 'utf8' }).trim());
};
const historyRows = () => historyQuery('select count(*) from urls');
// Visits that came from another device by sync (visit_source.source 0 is SOURCE_SYNCED).
const syncedVisits = () => historyQuery('select count(*) from visit_source where source = 0');
const snapshot = () => {
  const ls = readJson(join(dir, 'Local State'));
  const prefs = readJson(join(dir, 'Default', 'Preferences'));
  return {
    lastVersion: existsSync(join(dir, 'Last Version')) ? readFileSync(join(dir, 'Last Version'), 'utf8').trim() : null,
    historyRows: historyRows(),
    syncedVisits: syncedVisits(),
    linked: ls.cloud_chrome?.account?.linked,
    session: ls.cloud_chrome?.account?.session_encrypted,
    installId: ls.cloud_chrome?.install?.id,
    installToken: ls.cloud_chrome?.install?.token_encrypted,
    profileName: prefs.profile?.name,
    syncIds: JSON.stringify(prefs.cloud_chrome ?? null),
  };
};

const before = snapshot();
console.log('before', JSON.stringify({ ...before, session: !!before.session, installToken: !!before.installToken, syncIds: undefined }));
if (chromeFlags.length) console.log('browser flags:', chromeFlags.join(' '));
check('the old profile has data to lose', before.historyRows > 0 && before.linked === true && !!before.session && !!before.installToken,
  `history rows ${before.historyRows}, linked ${before.linked}`);

const chrome = spawn(binary, [
  `--user-data-dir=${dir}`, '--no-sandbox', '--remote-debugging-port=0', '--no-first-run',
  '--no-default-browser-check', '--window-size=1280,800', ...chromeFlags, 'about:blank',
], { stdio: ['ignore', 'ignore', 'pipe'] });
let stderr = '';
chrome.stderr.on('data', (d) => { stderr += d; });
const exited = new Promise((res) => chrome.on('exit', (code, sig) => res({ code, sig })));
let result = null;

try {
  const portFile = join(dir, 'DevToolsActivePort');
  await waitFor(() => existsSync(portFile) && readFileSync(portFile, 'utf8').split('\n').length >= 2, 60000, 'DevToolsActivePort');
  const [port] = readFileSync(portFile, 'utf8').split('\n');
  const json = (path) => fetch(`http://127.0.0.1:${port}${path}`).then((r) => r.json());
  const version = await waitFor(async () => { try { return await json('/json/version'); } catch { return null; } }, 30000, '/json/version');
  console.log('browser', version.Browser);
  const pages = await waitFor(async () => {
    const t = (await json('/json/list')).filter((x) => x.type === 'page');
    return t.length ? t : null;
  }, 60000, 'a page target (window restored)');
  check('browser started on the old profile and has a window', pages.length >= 1, `${pages.length} page target(s): ${pages.map((p) => p.url).join(' ')}`);
  await sleep(5000);
  check('browser still running after 5 s', chrome.exitCode === null && chrome.signalCode === null);

  const target = pages[0];
  const ws = new WebSocket(target.webSocketDebuggerUrl);
  await new Promise((res, rej) => { ws.onopen = res; ws.onerror = rej; });
  let nextId = 1; const pending = new Map();
  ws.onmessage = (m) => { const msg = JSON.parse(m.data); if (msg.id && pending.has(msg.id)) { pending.get(msg.id)(msg); pending.delete(msg.id); } };
  const send = (method, params = {}) => new Promise((res) => { const id = nextId++; pending.set(id, res); ws.send(JSON.stringify({ id, method, params })); });
  await send('Page.enable');
  await send('Page.navigate', { url: 'chrome://version' });
  await sleep(2500);
  const text = (await send('Runtime.evaluate', { expression: 'document.body.innerText', returnByValue: true })).result?.result?.value ?? '';
  const pathLine = /Profile Path\s*\n?\s*(\S+)/.exec(text)?.[1] ?? '';
  check('chrome://version reports the copy as profile path', pathLine.startsWith(dir), pathLine);
  check('chrome://version shows the new version', text.includes(version.Browser.split('/')[1]), version.Browser);
  ws.close();

  // Clean shutdown through the protocol, then the on-disk state.
  const bws = new WebSocket(version.webSocketDebuggerUrl);
  await new Promise((res, rej) => { bws.onopen = res; bws.onerror = rej; });
  bws.send(JSON.stringify({ id: 1, method: 'Browser.close' }));
  result = await Promise.race([exited, sleep(60000).then(() => ({ code: 'timeout' }))]);
  check('clean exit', result.code === 0, JSON.stringify(result));
  await sleep(500);

  const after = snapshot();
  console.log('after', JSON.stringify({ ...after, session: !!after.session, installToken: !!after.installToken, syncIds: undefined }));
  check('"Last Version" is now the new version', after.lastVersion === version.Browser.split('/')[1], `${before.lastVersion} -> ${after.lastVersion}`);
  check('history rows kept', after.historyRows >= before.historyRows, `${before.historyRows} -> ${after.historyRows}`);
  check('history rows that came from other devices (sync) kept', after.syncedVisits >= before.syncedVisits,
    `${before.syncedVisits} -> ${after.syncedVisits}` + (after.syncedVisits < before.syncedVisits
      ? ' (sync was probably off in this run: see --chrome-flag in the header of this script)' : ''));
  check('account still linked', after.linked === true);
  check('encrypted account session unchanged', after.session === before.session);
  check('encrypted install token unchanged', after.installToken === before.installToken);
  check('install id unchanged', after.installId === before.installId, after.installId);
  check('profile name unchanged', after.profileName === before.profileName, after.profileName);
  check('profile sync ids unchanged', after.syncIds === before.syncIds);
  check('no fatal error in the browser log', !/FATAL|Check failed|Segmentation|Received signal/.test(stderr), (stderr.match(/.*(FATAL|Check failed|Received signal).*/) ?? [''])[0].slice(0, 200));
  const crashes = existsSync(join(dir, 'Crashpad', 'pending')) ? readdirSync(join(dir, 'Crashpad', 'pending')).length : 0;
  check('no crash report written', crashes === 0, String(crashes));
} catch (e) {
  check('script ran', false, String((e && e.stack) || e));
  console.error(stderr.slice(-2500));
} finally {
  try { chrome.kill('SIGKILL'); } catch {}
  if (keep) console.log('kept', work); else setTimeout(() => { try { rmSync(work, { recursive: true, force: true }); } catch {} }, 500);
}
if (failures.length) { console.log(`\n${failures.length} check(s) failed`); process.exit(1); }
console.log('\nthe existing profile opens and keeps its data');
setTimeout(() => process.exit(0), 700);
