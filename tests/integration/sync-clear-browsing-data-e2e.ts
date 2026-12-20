// End to end: "Clear browsing data" with a time range deletes history on the sync server.
//
// Starts the launcher (the production handler) on loopback over a throwaway Postgres and launches the
// built CloudChromium as several installs of one account. History is created by visiting pages (one page
// is visited by a browser whose clock runs three days behind, so a range can tell old from new),
// then deleted through the real dialog, chrome://settings/clearBrowserData: time range chip, History only,
// "Delete data". That is BrowsingDataRemover with a time range, the path a person uses.
//
// Run (needs Docker for the database and a built browser):
//   docker run --rm -d --name cc-pg-wf -e POSTGRES_PASSWORD=test -p 127.0.0.1:55433:5432 postgres:16-alpine
//   CLOUD_CHROME_AUTH_TEST_DATABASE_URL=postgres://postgres:test@127.0.0.1:55433/postgres \
//   CLOUD_CHROME_TEST_CHROME_BINARY=/data/chromium-160/src/out/Release/CloudChromium \
//     bun tests/integration/sync-clear-browsing-data-e2e.ts
//
// Checks: the server has the history rows; "Last hour" removes the recent ones and keeps the three day old
// page; a second device drops them and does not get them back; a new install never receives them; "All time"
// removes the rest.
import assert from "node:assert/strict";
import { resolve } from "node:path";
import { queryRows } from "../../packages/auth/src/test-database";
import {
  createAccount, fakeClockEnvironment, Install, runWithCleanup, scratchDirectory, startLauncher, SYNC_TYPES, type TestLauncher,
} from "../fixtures/sync-e2e-harness";

const adminUrl = process.env.CLOUD_CHROME_AUTH_TEST_DATABASE_URL;
const binary = resolve(process.env.CLOUD_CHROME_TEST_CHROME_BINARY ?? "deps/chromium/out/WP07-R1-Coherent/CloudChromium");
const headless = process.env.CLOUD_CHROME_TEST_HEADFUL !== "1";
const timeoutMs = Number(process.env.CLOUD_CHROME_TEST_TIMEOUT_MS ?? 30 * 60_000);
assert(adminUrl, "Set CLOUD_CHROME_AUTH_TEST_DATABASE_URL to a throwaway Postgres (see the header of this file)");
assert(await Bun.file(binary).exists(), `No browser at ${binary}; build CloudChromium or set CLOUD_CHROME_TEST_CHROME_BINARY`);

const PASSWORD = "correct horse battery staple";
const ALICE = "alice@example.test";
const LAST_HOUR = 0;
const ALL_TIME = 4;

const web = Bun.serve({
  hostname: "127.0.0.1", port: 0,
  fetch: (request) => new Response(`<!doctype html><title>Page ${new URL(request.url).pathname}</title><p>x</p>`, { headers: { "content-type": "text/html" } }),
});
const page = (host: string, path: string) => `http://${host}.sync.test:${web.port}${path}`;
const OLD = page("histold", "/three-days-ago");
const RECENT_1 = page("histnew1", "/one");
const RECENT_2 = page("histnew2", "/two");
const RECENT_3 = page("histnew3", "/three");

const directory = await scratchDirectory();
let launcher: TestLauncher | undefined;
const profileId = crypto.randomUUID();

const start = (name: string, id?: string, env?: Record<string, string>) => Install.start({
  name, binary, directory, launcherOrigin: launcher!.origin, headless,
  ...(id === undefined ? {} : { profileSyncId: id }), ...(env === undefined ? {} : { env }),
});

/** Live (not deleted) history rows on the server whose text mentions `needle`. */
async function liveHistory(needle: string): Promise<number> {
  return Number((await queryRows(launcher!.databaseUrl,
    `select count(*)::int as n from sync_entity where profile_sync_id = '${profileId}' and data_type = 963985 and not deleted ` +
    `and position('${needle}' in encode(specifics, 'escape')) > 0`))[0]!.n);
}
const hostOf = (url: string) => new URL(url).hostname;

async function visit(install: Install, url: string): Promise<void> {
  const tab = await install.openTab(url);
  await Bun.sleep(1500);
  await install.browser.close(tab);
}

const verified: string[] = [];
const pass = (label: string) => { verified.push(label); console.log("  ok  " + label); };

const exitCode = await runWithCleanup(async () => {
  launcher = await startLauncher(adminUrl, [ALICE]);
  console.log(`launcher ${launcher.origin}, browser ${binary}`);
  await createAccount(launcher.origin, ALICE, PASSWORD);

  // The old page: visited by a browser whose clock runs three days behind, through the browser's own history
  // and sync code, so the server holds a history row with a visit time three days in the past.
  let a = await start("clear-a", profileId, fakeClockEnvironment(directory, -3 * 24 * 3600));
  await a.signIn(ALICE, PASSWORD);
  await a.selectTypes(SYNC_TYPES);
  await a.eventually("transport active", async () => (await a.transportState()) === "Active");
  await visit(a, OLD);
  await a.eventually("the old page on the server", async () => (await liveHistory(hostOf(OLD))) > 0, 120_000);
  assert((await a.history()).some((entry) => entry.endsWith(OLD)), "the old page is in A's history");
  // The history database commits to disk every ten seconds; the browser is stopped right after.
  await Bun.sleep(12_000);
  await a.stop();
  // Back to the real clock, same profile, still signed in.
  a = await start("clear-a");
  await a.eventually("transport active", async () => (await a.transportState()) === "Active");
  const b = await start("clear-b", profileId);
  await b.signIn(ALICE, PASSWORD);
  await b.selectTypes(SYNC_TYPES);
  assert((await a.history()).some((entry) => entry.endsWith(OLD)), "A kept the old page across the restart");

  for (const url of [RECENT_1, RECENT_2]) await visit(a, url);
  for (const url of [RECENT_1, RECENT_2]) {
    await a.eventually(`${hostOf(url)} on the server`, async () => (await liveHistory(hostOf(url))) > 0, 120_000);
  }
  await b.eventually("B has all three pages", async () => {
    const history = await b.history();
    return [OLD, RECENT_1, RECENT_2].every((url) => history.some((entry) => entry.endsWith(url)));
  });
  pass("the server and the second device have the three day old page and the two recent pages");

  // ---- "Last hour", History only ----
  await a.clearBrowsingData({ timePeriod: LAST_HOUR, history: true });
  const afterA = await a.history();
  assert(!afterA.some((entry) => entry.endsWith(RECENT_1) || entry.endsWith(RECENT_2)), "A no longer has the recent pages");
  assert(afterA.some((entry) => entry.endsWith(OLD)), "A keeps the page from three days ago");
  pass("Last hour: the browser deleted the recent pages and kept the old one");
  await a.eventually("the server forgets the recent pages", async () =>
    (await liveHistory(hostOf(RECENT_1))) === 0 && (await liveHistory(hostOf(RECENT_2))) === 0, 180_000);
  assert((await liveHistory(hostOf(OLD))) > 0, "the three day old page is still on the server");
  pass("Last hour: the server has no live history row for the recent pages and still has the three day old one");
  await b.eventually("B drops the recent pages", async () => {
    const history = await b.history();
    return !history.some((entry) => entry.endsWith(RECENT_1) || entry.endsWith(RECENT_2)) && history.some((entry) => entry.endsWith(OLD));
  });
  pass("Last hour: the second device dropped the recent pages and kept the old one");
  // They do not come back: another round of sync in both directions, then a brand new install.
  await a.refresh();
  await b.refresh();
  await Bun.sleep(3000);
  assert.equal(await liveHistory(hostOf(RECENT_1)), 0);
  assert.equal(await liveHistory(hostOf(RECENT_2)), 0);
  const c = await start("clear-c", profileId);
  await c.signIn(ALICE, PASSWORD);
  await c.selectTypes(SYNC_TYPES);
  await c.eventually("the old page arrives in a new install", async () => (await c.history()).some((entry) => entry.endsWith(OLD)));
  await Bun.sleep(3000);
  const received = await c.history();
  assert(!received.some((entry) => entry.endsWith(RECENT_1) || entry.endsWith(RECENT_2)), "a new install never receives the cleared pages");
  assert(!(await b.history()).some((entry) => entry.endsWith(RECENT_1) || entry.endsWith(RECENT_2)), "the second device does not get them back");
  pass("Last hour: the cleared pages do not come back on the second device or on a new install");
  await c.stop();

  // ---- "All time", History only ----
  await visit(a, RECENT_3);
  await a.eventually("the new page on the server", async () => (await liveHistory(hostOf(RECENT_3))) > 0, 120_000);
  await a.clearBrowsingData({ timePeriod: ALL_TIME, history: true });
  assert.equal((await a.history()).filter((entry) => entry.includes(".sync.test")).length, 0, "A has no history left");
  await a.eventually("the server has no live history left", async () => (await liveHistory(".sync.test")) === 0, 180_000);
  await b.eventually("B has no history left", async () => (await b.history()).every((entry) => !entry.includes(".sync.test")));
  const d = await start("clear-d", profileId);
  await d.signIn(ALICE, PASSWORD);
  await d.selectTypes(SYNC_TYPES);
  await d.refresh();
  await Bun.sleep(4000);
  assert((await d.history()).every((entry) => !entry.includes(".sync.test")), "a new install gets no history after All time");
  pass("All time: the server holds no live history, and neither the second device nor a new install has any");
  await d.stop();
  console.log(`\nverified ${verified.length} checks`);
}, { timeoutMs });
web.stop(true);
process.exit(exitCode);
