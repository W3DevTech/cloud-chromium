// End to end: "Delete this profile's synced data" removes a profile's data from the account.
//
// Starts the launcher (the production handler) on loopback over a throwaway Postgres and launches the
// built CloudChromium as several installs of one account. The button, the confirmation dialog and
// "Delete from account" are used on chrome://settings/cloudAccount, as a person would; the server is
// read directly to see what is stored.
//
// Run (needs Docker for the database and a built browser):
//   docker run --rm -d --name cc-pg-wf -e POSTGRES_PASSWORD=test -p 127.0.0.1:55433:5432 postgres:16-alpine
//   CLOUD_CHROME_AUTH_TEST_DATABASE_URL=postgres://postgres:test@127.0.0.1:55433/postgres \
//   CLOUD_CHROME_TEST_CHROME_BINARY=/data/chromium-160/src/out/Release/CloudChromium \
//     bun tests/integration/sync-delete-profile-e2e.ts
//
// Checks: the switch says that it only hides the profile; cancelling deletes nothing; confirming leaves the
// server with no entity and no sync state for the profile and a tombstone in the profile list; this device
// and a second device that has the profile stop syncing it; another profile of the account is untouched;
// the account page shows no console errors; turning sync on again starts a new, empty profile.
import assert from "node:assert/strict";
import { resolve } from "node:path";
import { queryRows } from "../../packages/auth/src/test-database";
import {
  createAccount, Install, runWithCleanup, scratchDirectory, startLauncher, SYNC_TYPES, type TestLauncher,
} from "../fixtures/sync-e2e-harness";

const adminUrl = process.env.CLOUD_CHROME_AUTH_TEST_DATABASE_URL;
const binary = resolve(process.env.CLOUD_CHROME_TEST_CHROME_BINARY ?? "deps/chromium/out/WP07-R1-Coherent/CloudChromium");
const headless = process.env.CLOUD_CHROME_TEST_HEADFUL !== "1";
const timeoutMs = Number(process.env.CLOUD_CHROME_TEST_TIMEOUT_MS ?? 30 * 60_000);
assert(adminUrl, "Set CLOUD_CHROME_AUTH_TEST_DATABASE_URL to a throwaway Postgres (see the header of this file)");
assert(await Bun.file(binary).exists(), `No browser at ${binary}; build CloudChromium or set CLOUD_CHROME_TEST_CHROME_BINARY`);

const PASSWORD = "correct horse battery staple";
const ALICE = "alice@example.test";
const web = Bun.serve({
  hostname: "127.0.0.1", port: 0,
  fetch: (request) => new Response(`<!doctype html><title>Page ${new URL(request.url).pathname}</title><p>x</p>`, { headers: { "content-type": "text/html" } }),
});
const page = (host: string, path: string) => `http://${host}.sync.test:${web.port}${path}`;
const directory = await scratchDirectory();
let launcher: TestLauncher | undefined;
const start = (name: string, profileSyncId?: string) => Install.start({
  name, binary, directory, launcherOrigin: launcher!.origin, headless, ...(profileSyncId === undefined ? {} : { profileSyncId }),
});

async function count(sql: string): Promise<number> {
  return Number((await queryRows(launcher!.databaseUrl, sql))[0]!.n);
}
const entities = (id: string) => count(`select count(*)::int as n from sync_entity where profile_sync_id = '${id}'`);
const states = (id: string) => count(`select count(*)::int as n from sync_profile_state where profile_sync_id = '${id}'`);
const listed = async (id: string) => (await queryRows(launcher!.databaseUrl,
  `select name, deleted, hidden, avatar_index from account_profile where profile_sync_id = '${id}'`))[0];

const verified: string[] = [];
const pass = (label: string) => { verified.push(label); console.log("  ok  " + label); };

const exitCode = await runWithCleanup(async () => {
  launcher = await startLauncher(adminUrl, [ALICE]);
  console.log(`launcher ${launcher.origin}, browser ${binary}`);
  await createAccount(launcher.origin, ALICE, PASSWORD);

  const doomed = crypto.randomUUID();
  const other = crypto.randomUUID();
  const a = await start("del-a", doomed);
  const b = await start("del-b", doomed);
  const e = await start("del-e", other);
  for (const install of [a, b, e]) {
    await install.signIn(ALICE, PASSWORD);
    await install.selectTypes(SYNC_TYPES);
  }
  await a.eventually("transport active", async () => (await a.transportState()) === "Active");

  // The switch says what it does.
  const text = await a.profileSyncSwitchText();
  assert.match(text.label, /other devices/i);
  assert.doesNotMatch(text.label, /^Sync this profile$/i);
  assert.match(text.subLabel, /only hides/i);
  assert.match(text.subLabel, /does not (stop|delete)/i);
  assert.match(text.subLabel, /Delete synced data/);
  pass("the switch is named for what it does, and its description says it only hides the profile and deletes nothing");

  // Data in the profile that will be deleted, in another profile of the account, and an open tab.
  await a.addBookmark("Bookmark in the doomed profile", "https://bookmark.example/doomed");
  const visited = await a.openTab(page("deleted", "/visited"));
  await Bun.sleep(1500);
  await a.browser.close(visited);
  await e.addBookmark("Bookmark in the other profile", "https://bookmark.example/other");
  await a.eventually("the doomed profile has data on the server", async () => (await entities(doomed)) > 0);
  await e.eventually("the other profile has data on the server", async () => (await entities(other)) > 0);
  await b.eventually("B has the bookmark", async () => (await b.bookmarks()).includes("Bookmark in the doomed profile | https://bookmark.example/doomed"));
  await b.eventually("B has the visited page", async () => (await b.history()).some((entry) => entry.endsWith(page("deleted", "/visited"))));
  const before = await entities(doomed);
  const otherBefore = await entities(other);
  assert.equal(await states(doomed), 1);

  // Cancel: nothing happens.
  const cancelErrors = await a.deleteProfileData({ confirm: false });
  assert.deepEqual(cancelErrors, [], "no console errors while the dialog is opened and cancelled");
  await Bun.sleep(1500);
  assert.equal(await entities(doomed), before, "cancelling deletes nothing");
  assert.equal((await listed(doomed))?.deleted, false);
  assert.equal((await a.syncPrefs()).bookmarksSynced, true, "cancelling leaves sync on");
  pass("cancelling the confirmation deletes nothing and leaves sync on");

  // Confirm.
  const errors = await a.deleteProfileData({ confirm: true });
  assert.deepEqual(errors, [], "no console errors on the account page while the profile is deleted");
  assert.equal(await entities(doomed), 0, "no entity of the profile is left on the server");
  assert.equal(await states(doomed), 0, "no sync state of the profile is left on the server");
  const row = (await listed(doomed))!;
  assert.equal(row.deleted, true);
  assert.equal(row.name, "Deleted profile");
  assert.equal(row.hidden, false);
  pass("confirming: the server has no entity and no sync state for the profile, only a tombstone without its name");

  // This device stops syncing the profile.
  await a.eventually("A stops syncing", async () => (await a.accountState()).syncEnded);
  assert.equal(await a.browser.run<boolean>(a.settings, "return !!deepQuery('#turnOnProfileSync') && !deepQuery('#deleteProfileData') && !deepQuery('settings-sync-controls')"), true,
    "the account section offers to turn sync on again, with no sync controls and no delete button");
  // What was stored with the account goes from the device (the account bookmark bar); local history stays.
  assert.deepEqual(await a.bookmarks(), [], "the account's bookmarks are removed from this device, as the dialog says");
  assert((await a.history()).some((entry) => entry.endsWith(page("deleted", "/visited"))), "browsing history stays on this device");
  await Bun.sleep(5000);
  assert.equal(await entities(doomed), 0, "this device does not upload the profile again");
  assert.equal(await states(doomed), 0);
  assert.equal((await listed(doomed))?.deleted, true);
  assert.equal(await a.browser.run<boolean>(a.settings, "return deepQuery('#profileSync').checked"), false, "the show-on-other-devices switch is off");
  pass("this device stops syncing the profile, keeps the history of its own visits, drops the account's bookmarks as the dialog says, and does not upload it again");

  // The second device that has the profile stops too, and uploads nothing more.
  await b.eventually("B stops syncing", async () => (await b.accountState()).syncEnded, 120_000);
  await b.addBookmark("Added after the deletion", "https://bookmark.example/after", "1");
  await Bun.sleep(5000);
  assert.equal(await entities(doomed), 0, "the second device does not recreate the profile's data");
  assert.equal(await states(doomed), 0);
  // History that came from another device is removed when history sync ends (as Chromium does); the page was visited on A.
  assert(!(await b.history()).some((entry) => entry.endsWith(page("deleted", "/visited"))), "history that came from the other device is removed from the second device");
  pass("a second device that had the profile stops syncing it and cannot bring the data back");

  // Another profile of the account is untouched.
  assert.equal(await entities(other), otherBefore, "the account's other profile keeps its data");
  assert.equal((await listed(other))?.deleted, false);
  pass("the account's other profile keeps its data and its place in the list");

  // An install that still names the deleted profile (a device that was off when it was deleted) gets none of
  // its data: the server answers its sync requests with a refusal and holds no state for the ID.
  const c = await start("del-c", doomed);
  await c.signIn(ALICE, PASSWORD, { expectSync: false });
  await c.eventually("C stops syncing the deleted profile", async () => (await c.accountState()).syncEnded, 120_000);
  assert.equal(await entities(doomed), 0, "an install that names the deleted profile cannot recreate its data");
  assert.equal(await states(doomed), 0);
  assert.equal((await listed(doomed))?.deleted, true);
  assert(!(await c.bookmarks()).includes("Bookmark in the doomed profile | https://bookmark.example/doomed"));
  pass("an install that names the deleted profile gets none of its data and cannot bring it back");
  await c.stop();

  // Turning sync on again starts from nothing, under a new ID.
  await a.turnOnProfileSync();
  assert.deepEqual(Object.entries(await a.syncPrefs()).filter(([key, on]) => key.endsWith("Synced") && on).map(([key]) => key), ["tabsSynced"],
    "sync starts from the defaults of a new sign-in (open tabs only)");
  await a.selectTypes(SYNC_TYPES);
  const bar = await a.eventually("the account bookmark bar is back", async () => await a.accountBookmarkBar());
  await a.addBookmark("Bookmark after turning sync on again", "https://bookmark.example/again", bar);
  await a.eventually("a new profile appears on the account", async () => (await count(
    `select count(*)::int as n from account_profile where deleted = false and profile_sync_id not in ('${doomed}', '${other}')`)) > 0, 120_000);
  assert.equal(await entities(doomed), 0, "the deleted profile stays empty");
  assert.equal(await states(doomed), 0);
  assert.equal((await listed(doomed))?.deleted, true);
  pass("turning sync on again starts a new profile on the account, from the defaults; the deleted one stays empty");
  console.log(`\nverified ${verified.length} checks`);
}, { timeoutMs });
web.stop(true);
process.exit(exitCode);
