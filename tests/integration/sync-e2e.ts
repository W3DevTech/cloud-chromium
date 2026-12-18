// End to end: Chromium sync between built browsers and the real launcher.
//
// Starts the launcher (the same handler production runs) on loopback over a
// throwaway Postgres, creates accounts, and launches the built CloudChromium
// several times, each with its own user-data directory (one install each). The
// browsers sign in through the real PKCE sign-in, link to their account, and
// sync through POST /api/sync/<profileSyncId>/command/. Data added in one
// install is read in the other through the browser's own APIs.
//
// Run (needs Docker for the database and a built browser):
//   docker run --rm -d --name cc-pg-wf -e POSTGRES_PASSWORD=test -p 127.0.0.1:55433:5432 postgres:16-alpine
//   CLOUD_CHROME_AUTH_TEST_DATABASE_URL=postgres://postgres:test@127.0.0.1:55433/postgres \
//   CLOUD_CHROME_TEST_CHROME_BINARY=deps/chromium/out/WP07-R1-Coherent/CloudChromium \
//     bun tests/integration/sync-e2e.ts
//
// Scenarios:
//   1. One account, two installs, keystore encryption (the default): bookmarks,
//      history, passwords, open tabs, preferences and the reading list added in
//      the first appear in the second; changes flow back; a deletion follows.
//   2. A second account sees nothing of the first, even when its browser is
//      pointed at the first account's profile.
//   3. A custom passphrase: the second install needs it, and the server stores
//      nothing readable.
import assert from "node:assert/strict";
import { join, resolve } from "node:path";
import { queryRows } from "../../packages/auth/src/test-database";
import {
  createAccount, Install, runWithCleanup, scratchDirectory, startLauncher, SYNC_TYPES, type TestLauncher,
} from "../fixtures/sync-e2e-harness";

const adminUrl = process.env.CLOUD_CHROME_AUTH_TEST_DATABASE_URL;
const binary = resolve(process.env.CLOUD_CHROME_TEST_CHROME_BINARY ??
  "deps/chromium/out/WP07-R1-Coherent/CloudChromium");
const headless = process.env.CLOUD_CHROME_TEST_HEADFUL !== "1";
// The whole run is limited, so a hang ends in the same cleanup as a failure (browsers, launcher, scratch directory).
const timeoutMs = Number(process.env.CLOUD_CHROME_TEST_TIMEOUT_MS ?? 40 * 60_000);
assert(adminUrl, "Set CLOUD_CHROME_AUTH_TEST_DATABASE_URL to a throwaway Postgres (see the header of this file)");
assert(await Bun.file(binary).exists(), `No browser at ${binary}; build CloudChromium or set CLOUD_CHROME_TEST_CHROME_BINARY`);

const PASSWORD = "correct horse battery staple";
const ALICE = "alice@example.test";
const BOB = "bob@example.test";
const CAROL = "carol@example.test";

const verified: string[] = [];
const notVerified: string[] = [];
function pass(label: string) {
  verified.push(label);
  console.log("  ok  " + label);
}

const web = Bun.serve({
  hostname: "127.0.0.1", port: 0,
  fetch(request) {
    const { pathname: path, port } = new URL(request.url);
    // A client redirect (not an HTTP one): Chromium records the source and the destination as one chain
    // and uploads two history entities, linked by originator_referring_visit_id.
    const script = path === "/redirect-source" ? `<script>location.replace(${JSON.stringify(`http://histdest.sync.test:${port}/redirect-dest`)})</script>` : "";
    return new Response(`<!doctype html><title>Page ${path}</title>${script}<p>${path}</p>`, { headers: { "content-type": "text/html" } });
  },
});
const page = (host: string, path: string) => `http://${host}.sync.test:${web.port}${path}`;

const directory = await scratchDirectory();
let launcher: TestLauncher | undefined;

async function start(name: string, profileSyncId?: string): Promise<Install> {
  const install = await Install.start({
    name, binary, directory, launcherOrigin: launcher!.origin, headless,
    ...(profileSyncId === undefined ? {} : { profileSyncId }),
  });
  return install;
}

/** Everything the server stored for one profile, as text one can search. */
async function storedText(profileSyncId: string): Promise<string> {
  const rows = await queryRows(launcher!.databaseUrl,
    `select encode(specifics, 'escape') as text, name from sync_entity where profile_sync_id = '${profileSyncId}'`);
  return rows.map((row) => String(row.text) + " " + String(row.name)).join("\n");
}

async function entityCount(profileSyncId: string): Promise<number> {
  const rows = await queryRows(launcher!.databaseUrl, `select count(*)::int as n from sync_entity where profile_sync_id = '${profileSyncId}'`);
  return Number(rows[0]!.n);
}

const exitCode = await runWithCleanup(async () => {
  launcher = await startLauncher(adminUrl, [ALICE, BOB, CAROL]);
  console.log(`launcher ${launcher.origin}, browser ${binary}`);
  for (const email of [ALICE, BOB, CAROL]) await createAccount(launcher.origin, email, PASSWORD);

  // ---- 1. One account, two installs, keystore encryption ----
  console.log("scenario 1: one account on two installs");
  const aliceProfile = crypto.randomUUID();
  const a = await start("alice-a", aliceProfile);
  const b = await start("alice-b", aliceProfile);
  await a.signIn(ALICE, PASSWORD);
  await b.signIn(ALICE, PASSWORD);
  const linked = await queryRows(launcher.databaseUrl,
    `select count(*)::int as n from cloud_install i join "user" u on u.id = i.user_id where u.email = '${ALICE}'`);
  assert.equal(linked[0]!.n, 2, "both installs link to the one account");
  pass("two installs signed in and linked to one account");
  // Only open tabs are on until the person turns the rest on.
  const defaults = await a.syncPrefs();
  assert.equal(defaults.tabsSynced, true);
  for (const type of SYNC_TYPES.filter((type) => type !== "tabs")) {
    assert.equal(defaults[type + "Synced"], false, `${type} is off by default`);
  }
  pass("only open tabs sync until the person turns more on");
  await a.selectTypes(SYNC_TYPES);
  await b.selectTypes(SYNC_TYPES);
  await a.eventually("transport active", async () => (await a.transportState()) === "Active");

  // What install A adds.
  await a.addBookmark("Bookmark from A", "https://bookmark.example/from-a");
  await a.addReadingListEntry("Reading from A", "https://reading.example/from-a");
  const historyTab = await a.openTab(page("history", "/visited-on-a"));
  await Bun.sleep(1500);
  await a.browser.close(historyTab);
  await a.openTab(page("tabs", "/open-on-a"));
  const homeBefore = await a.homeButton();
  await a.setHomeButton(!homeBefore);
  await a.addPassword("https://login.example", "ada", "Secret-password-from-A");

  const clearedUrl = page("histclear", "/to-clear");
  const keptUrl = page("histkeep", "/to-keep");
  for (const url of [clearedUrl, keptUrl]) {
    const tab = await a.openTab(url);
    await Bun.sleep(1500);
    await a.browser.close(tab);
  }
  const redirectSource = page("histsource", "/redirect-source");
  const redirectDest = page("histdest", "/redirect-dest");
  {
    const tab = await a.openTab(redirectSource);
    await Bun.sleep(4000); // long enough for the script to navigate and the visit to be recorded
    await a.browser.close(tab);
  }
  await a.addAddress({ NAME_FULL: "Ada Lovelace", ADDRESS_HOME_STREET_ADDRESS: "12 Analytical Street", ADDRESS_HOME_CITY: "London",
    ADDRESS_HOME_ZIP: "N1 9GU", ADDRESS_HOME_COUNTRY: "GB" });

  // What install B sees.
  await b.eventually("bookmark", async () => (await b.bookmarks()).includes("Bookmark from A | https://bookmark.example/from-a"));
  pass("bookmarks: added in A, present in B");
  await b.eventually("reading list", async () => (await b.readingList()).includes("Reading from A | https://reading.example/from-a"));
  pass("reading list: added in A, present in B");
  await b.eventually("history", async () => (await b.history()).includes("Page /visited-on-a | " + page("history", "/visited-on-a")));
  pass("history: a page visited in A is in B's history");
  await b.eventually("both pages to clear and keep", async () => {
    const history = await b.history();
    return history.some((entry) => entry.endsWith(clearedUrl)) && history.some((entry) => entry.endsWith(keptUrl));
  });
  await b.eventually("address", async () => (await b.addresses()).includes("12 Analytical Street, London"));
  pass("autofill: an address saved in A (Settings) is in B");
  await b.eventually("open tabs from other devices", async () =>
    (await b.foreignTabs()).includes("Page /open-on-a | " + page("tabs", "/open-on-a")));
  pass("open tabs: A's tab is under Tabs from other devices in B");
  await b.eventually("preference", async () => (await b.homeButton()) === !homeBefore);
  pass("preferences: the Home button setting changed in A reaches B");
  await b.eventually("password", async () => {
    const found = (await b.passwords()).find((entry) => entry.label === "ada @ login.example");
    return found?.password === "Secret-password-from-A" ? found : false;
  });
  pass("passwords (keystore encryption): saved in A, readable in B");

  // And back: B to A, then a deletion.
  const fromB = await b.addBookmark("Bookmark from B", "https://bookmark.example/from-b");
  await b.addReadingListEntry("Reading from B", "https://reading.example/from-b");
  await a.eventually("B's bookmark", async () => (await a.bookmarks()).includes("Bookmark from B | https://bookmark.example/from-b"));
  await a.eventually("B's reading list entry", async () => (await a.readingList()).includes("Reading from B | https://reading.example/from-b"));
  pass("changes flow both ways (bookmarks, reading list)");
  await b.removeBookmark(fromB);
  await a.eventually("deletion", async () => !(await a.bookmarks()).includes("Bookmark from B | https://bookmark.example/from-b"));
  pass("a deleted bookmark is deleted in the other install");

  // Clearing history in A removes it from the server, so a NEW install never downloads it.
  const liveHistory = async (needle: string) => Number((await queryRows(launcher!.databaseUrl,
    `select count(*)::int as n from sync_entity where profile_sync_id = '${aliceProfile}' and data_type = 963985 and not deleted ` +
    `and position('${needle}' in encode(specifics, 'escape')) > 0`))[0]!.n);
  assert((await liveHistory("histclear.sync.test")) > 0, "the page to clear is on the server before it is cleared");
  await a.removeFromHistoryPage(clearedUrl, "histclear.sync.test");
  assert(!(await a.history()).some((entry) => entry.endsWith(clearedUrl)), "A no longer has the cleared page");
  await a.eventually("server forgets the cleared page", async () => (await liveHistory("histclear.sync.test")) === 0,
    180_000); // the client sends the delete directive after its own backoff, which can take a while
  assert((await liveHistory("histkeep.sync.test")) > 0, "an uncleared page is still on the server");
  pass("clearing history: the server has no live history row for the cleared page, and still has the other");

  // A page reached through a client redirect is two rows on the server: the source (chain end incomplete)
  // and the destination (chain start incomplete, referring to the source). Clearing the destination
  // removes the source on the client, so neither row may stay live and a new install must not get the source.
  await a.eventually("both rows of the client redirect reach the server", async () =>
    (await liveHistory("histdest.sync.test")) > 0 && (await liveHistory("histsource.sync.test")) > 0);
  assert.notEqual(await a.visitsOf(redirectSource), "[]", "A has the redirect source before it is cleared");
  await a.removeFromHistoryPage(redirectDest, "histdest.sync.test");
  assert.equal(await a.visitsOf(redirectSource), "[]", "A no longer has a visit to the redirect source");
  await a.eventually("server forgets both rows of the client redirect", async () =>
    (await liveHistory("histdest.sync.test")) === 0 && (await liveHistory("histsource.sync.test")) === 0, 180_000);
  pass("clearing a page reached by a client redirect: neither the destination nor the redirect source stays live on the server");
  await b.eventually("B drops the cleared page", async () => !(await b.history()).some((entry) => entry.endsWith(clearedUrl)));
  const f = await start("alice-f", aliceProfile);
  await f.signIn(ALICE, PASSWORD);
  await f.selectTypes(SYNC_TYPES);
  await f.eventually("the uncleared page arrives in a new install", async () => (await f.history()).some((entry) => entry.endsWith(keptUrl)));
  await f.eventually("the address arrives in a new install", async () => (await f.addresses()).includes("12 Analytical Street, London"));
  await f.refresh();
  await Bun.sleep(3000);
  assert(!(await f.history()).some((entry) => entry.endsWith(clearedUrl)), "a new install never receives the cleared page");
  pass("a new install on the account gets the uncleared page and not the cleared one");
  assert.equal(await f.visitsOf(redirectSource), "[]", "a new install has no visit to the redirect source");
  assert(!(await f.history()).some((entry) => entry.endsWith(redirectDest) || entry.endsWith(redirectSource)));
  pass("a new install has no visits to the cleared client redirect's source or destination");
  await f.stop();

  // The server keeps passwords encrypted, but can read the keystore-encrypted rest.
  const aliceStored = await storedText(aliceProfile);
  assert(!aliceStored.includes("Secret-password-from-A"), "the server never stores a plaintext password");
  pass("server: the password is not stored in plaintext");

  // ---- 2. A second account sees nothing ----
  console.log("scenario 2: a second account");
  const c = await start("bob-c");
  await c.signIn(BOB, PASSWORD);
  await c.selectTypes(SYNC_TYPES);
  await c.eventually("transport active", async () => (await c.transportState()) === "Active");
  const bobProfiles = await queryRows(launcher.databaseUrl,
    `select p.profile_sync_id from account_profile p join "user" u on u.id = p.user_id where u.email = '${BOB}' and not p.deleted`);
  assert.equal(bobProfiles.length, 1, "the new install made and registered its own profile");
  const bobProfile = String(bobProfiles[0]!.profile_sync_id);
  assert.notEqual(bobProfile, aliceProfile);
  await c.addBookmark("Bookmark from C", "https://bookmark.example/from-c");
  await c.eventually("C's own data reaches the server", async () => (await storedText(bobProfile)).includes("bookmark.example/from-c"));
  // Give the first account's installs every chance to hear about it.
  for (const install of [a, b]) {
    await install.refresh();
    await Bun.sleep(3000);
    assert(!(await install.bookmarks()).some((entry) => entry.includes("from-c")), "account 1 never receives account 2's bookmark");
  }
  // And C has nothing of alice's.
  assert.deepEqual((await c.bookmarks()).filter((entry) => !entry.includes("from-c")), []);
  assert.deepEqual(await c.readingList(), []);
  assert.deepEqual(await c.foreignTabs(), []);
  assert((await c.history()).every((entry) => !entry.includes(".sync.test")), "no history from account 1");
  assert.equal(await c.homeButton(), homeBefore, "account 1's preference does not apply");
  assert.deepEqual(await c.passwords(), []);
  pass("a second account sees none of the first account's bookmarks, reading list, history, tabs, preferences or passwords");

  // Even with the first account's profile ID, the server refuses.
  const rowsBefore = await entityCount(aliceProfile);
  const thief = await start("bob-d", aliceProfile);
  // Its sync never starts, so the sync controls never appear: do not wait for them.
  await thief.signIn(BOB, PASSWORD, { expectSync: false });
  await Bun.sleep(8000);
  assert.deepEqual(await thief.bookmarks(), [], "a browser on another account gets none of the profile's data");
  assert.deepEqual(await thief.readingList(), []);
  assert.deepEqual(await thief.foreignTabs(), []);
  assert.equal(await entityCount(aliceProfile), rowsBefore, "it wrote nothing into the first account's profile");
  assert.notEqual(await thief.transportState(), "Active", "sync does not start for a profile the account does not own");
  const ownership = await queryRows(launcher.databaseUrl,
    `select u.email from account_profile p join "user" u on u.id = p.user_id where p.profile_sync_id = '${aliceProfile}'`);
  assert.deepEqual(ownership.map((row) => row.email), [ALICE], "the profile ID stays with its first account");
  pass("the first account's profile ID is useless to another account (not registered, nothing read or written)");
  await thief.stop();
  await c.stop();

  // ---- 3. A custom passphrase ----
  console.log("scenario 3: a custom passphrase");
  const carolProfile = crypto.randomUUID();
  const d = await start("carol-d", carolProfile);
  const e = await start("carol-e", carolProfile);
  await d.signIn(CAROL, PASSWORD);
  await e.signIn(CAROL, PASSWORD);
  await d.selectTypes(SYNC_TYPES);
  await e.selectTypes(SYNC_TYPES);
  await d.eventually("transport active", async () => (await d.transportState()) === "Active");
  await d.setPassphrase("a passphrase only carol knows");
  pass("custom passphrase set in D");
  await d.addBookmark("Carol bookmark", "https://carol.example/private-bookmark");
  await d.addReadingListEntry("Carol reading", "https://carol.example/private-reading");
  await d.addPassword("https://bank.example", "carol", "Carol-bank-password");
  const carolHistory = await d.openTab(page("carolhistory", "/carol-visited"));
  await Bun.sleep(1500);
  await d.browser.close(carolHistory);
  await d.openTab(page("caroltabs", "/carol-open-tab"));
  const carolHome = await d.homeButton();
  await d.setHomeButton(!carolHome);

  // E must ask for the passphrase and cannot read anything before it has it.
  await e.eventually("E asks for the passphrase", async () => (await e.syncPrefs()).passphraseRequired === true);
  assert.deepEqual((await e.bookmarks()).filter((entry) => entry.includes("carol.example")), []);
  assert.deepEqual(await e.passwords(), []);
  pass("a second install is asked for the passphrase and reads nothing before it");
  await e.enterPassphrase("not the passphrase");
  await Bun.sleep(3000);
  assert.equal((await e.syncPrefs()).passphraseRequired, true, "a wrong passphrase is refused");
  pass("a wrong passphrase is refused");
  await e.enterPassphrase("a passphrase only carol knows");
  await e.eventually("passphrase accepted", async () => (await e.syncPrefs()).passphraseRequired === false);
  await e.eventually("bookmark", async () => (await e.bookmarks()).includes("Carol bookmark | https://carol.example/private-bookmark"));
  pass("bookmarks: readable in E after the passphrase");
  await e.eventually("password", async () => (await e.passwords()).some((p) => p.label === "carol @ bank.example" && p.password === "Carol-bank-password"));
  pass("passwords (custom passphrase): saved in D, readable in E after the passphrase");
  await e.eventually("reading list", async () => (await e.readingList()).includes("Carol reading | https://carol.example/private-reading"));
  pass("reading list (custom passphrase): present in E");
  await e.eventually("open tab", async () => (await e.foreignTabs()).includes("Page /carol-open-tab | " + page("caroltabs", "/carol-open-tab")));
  pass("open tabs (custom passphrase): D's tab is under Tabs from other devices in E");
  await e.eventually("preference", async () => (await e.homeButton()) === !carolHome);
  pass("preferences (custom passphrase): present in E");

  // History: Chrome stops syncing it when the data is encrypted with a passphrase.
  const carolHistoryUrl = page("carolhistory", "/carol-visited");
  const historyRows = async () => Number((await queryRows(launcher!.databaseUrl,
    `select count(*)::int as n from sync_entity where profile_sync_id = '${carolProfile}' and data_type = 963985`))[0]?.n ?? 0);
  const historyBefore = await historyRows();
  await d.refresh();
  await e.refresh();
  await Bun.sleep(4_000);
  await e.refresh();
  await Bun.sleep(1_500);
  assert(!(await e.history()).some((entry) => entry.includes(carolHistoryUrl)),
    "history must not sync under a custom passphrase");
  assert.equal(await historyRows(), historyBefore, "no history rows are uploaded after the passphrase was set");
  pass("history stops syncing under a custom passphrase, as in Chrome (nothing in E, no new rows on the server)");

  const carolStored = await storedText(carolProfile);
  for (const secret of ["private-bookmark", "private-reading", "Carol-bank-password", "carol-open-tab", "carol-visited"]) {
    assert(!carolStored.includes(secret), `the server cannot read "${secret}" under a custom passphrase`);
  }
  assert((await entityCount(carolProfile)) > 0);
  pass("server: with a custom passphrase none of the data is stored readable");
  console.log(`\nverified ${verified.length} checks`);
}, { timeoutMs });
web.stop(true);
if (notVerified.length > 0) console.log("not verified:\n  " + notVerified.join("\n  "));
process.exit(exitCode);
