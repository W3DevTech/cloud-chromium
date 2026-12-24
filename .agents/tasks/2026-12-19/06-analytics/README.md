# 06 Usage analytics (phase 6 of the follow-up plan)

Status: **done on Linux (server side, site and browser side); not compiled or run on Mac.** Step 1 built the launcher
ingest route, the shared allowlist, the privacy page and the site wording (reviewed once, review findings fixed below).
Step 2 built the browser side in `/data/chromium-160/src`, exported it into `chromium/`, and proved it in a real headed
browser with every outbound request recorded (see "Browser side"). Nothing is committed or released (the owner
commits). What is left is owner work on the hosting side (see "Not done").

**Deploy order.** `BROWSER_ANALYTICS_LIVE` in `apps/site/src/data/analytics-status.ts` is now **`true`** (step 2 flipped it
together with the sender): the privacy page, the footer and the FAQ describe what the browser does in the present tense.
A site deploy that goes out *before* a CloudChromium release that contains the sender would describe a prompt that no
installed browser shows yet. That is the harmless direction (it promises "off until you agree", which is also true of a
browser that cannot send at all), but if you want the site to match the releases exactly, deploy the site with or after the
release, or set the flag back to `false` for an earlier deploy. A test refuses `true` while `chromium/` has no sender for
the ingest path.

## Rules (from the plan)

Opt-in only; default off for everyone including existing profiles. Events go only to our launcher; the launcher forwards
to PostHog with no IP and no person profile. The browser holds no PostHog code or key. Cloud sandboxes and test runs
send nothing. Never sent: email, account, System ID, device name, addresses, page titles, searches, Space or tab names,
prompts, task names, page content, screenshots, free-text error messages.

## What this step delivers

| Requirement | Where |
| --- | --- |
| One allowlist, single source of truth | `packages/launcher/src/analytics-allowlist.ts` (no imports; also `@cloud-chrome/launcher/analytics-allowlist`) |
| Ingest route, validation, limits, forwarding | `packages/launcher/src/analytics.ts`, routed in `handler.ts` |
| PostHog settings from the environment | `POSTHOG_PROJECT_KEY` + `POSTHOG_HOST` in `config.ts`; unset means accept and drop |
| Privacy page generated from the allowlist | `apps/site/src/pages/privacy.astro`, tables from `apps/site/src/data/analytics-table.ts` |
| "no analytics" wording replaced | `SiteFooter.astro`, FAQ answer in `apps/site/src/data/capabilities.ts`; footer links to `/privacy/` |
| Deploy gate for the wording | `apps/site/src/data/analytics-status.ts` (`BROWSER_ANALYTICS_LIVE`, `false`) |
| The route as the site really serves it | `apps/site/src/server/launcher.ts` passes the statistics path through unrewritten |
| Tests | `packages/launcher/test/analytics.test.ts`, `analytics-site-wrapper.test.ts`, `analytics-privacy-page.test.ts` |

## The route

`POST /api/analytics/events/` (the launcher also takes it without the final slash or with several).
No account, bearer or cookie is read. JSON body, `application/json` only:

```json
{ "id": "<random uuid v4>", "context": "user", "events": [ { "event": "app_started", "properties": { "app_version": "160.0.8195.45", "os": "linux" } } ] }
```

- Top-level keys are exactly `id`, `events` and optionally `context`. Anything else: 400.
- `id` is the separate random analytics id (lowercase uuid v4). It becomes PostHog's `distinct_id`.
- Events: only the names in `ANALYTICS_EVENTS`, with exactly the listed properties, all required, all strings, enums from
  fixed lists, versions that are exactly four dot-separated numbers (see "The allowlist"). Unknown event, unknown or extra property (also on the event
  itself: no `timestamp`, `distinct_id`, `$set`), missing property, wrong type, over-long or off-list value: the **whole
  batch** is refused with `400 INVALID_EVENT` and a message of the form `events[2] was refused: unknown_property`. The
  message never repeats what was sent. Nothing is forwarded from a refused batch.
- Limits (`ANALYTICS_LIMITS`): 10 events per request (413 above), 8 KiB body (declared length checked, then the stream is
  cut at the cap; **this holds on the deployed path**, see "The site wrapper"), 30 requests per minute per id, 600 per minute per server instance in total. 429 with `retry-after`.
  Counters are per instance in memory, keyed by the random id and a global key; there is deliberately **no per-IP limit**
  because that would mean holding addresses. Rotating ids is stopped by the global limit.
- Marking: header `x-cloudchromium-analytics-context` or body field `context`. `sandbox` and `automation` are dropped
  (`202 {"status":"dropped","reason":"sandbox"}`). `user` or absent
  proceeds. Any other value is dropped with reason `context` (anything that is not clearly a person is not counted).
  The marker is checked before the body is read, on the real deployed path too (see "The site wrapper").
- Answers: `202 accepted`, `202 dropped` (marked, or PostHog not configured: `reason":"not_configured"`, events still
  validated), 400, 405, 413, 415, 429, 502 `ANALYTICS_UPSTREAM_FAILED` when PostHog fails or takes over 3 s. A failed batch
  is not queued or retried by the server; the sender decides.

### Forwarding

`POST <POSTHOG_HOST>/batch/?ip=0` with `{ api_key, batch: [{ event, distinct_id, timestamp, properties }] }`. Properties
are the validated ones plus `$process_person_profile: false`, `$ip: null`, `$geoip_disable: true`, `$lib`. Only
`content-type` and `user-agent: cloudchromium-launcher` are sent as headers: no forwarded-for, cookie, authorization,
origin or the caller's user agent. `redirect: "error"` so the key never follows a redirect. `POSTHOG_HOST` must be https
(plain http only for localhost, for tests), no credentials in it; only its origin is used. The server logs nothing for
normal requests; a forward failure logs `{analytics:"forward_failed", status}` and nothing else (no id, no address, no
key). The tests assert that nothing printed holds an id, an address or the key.

Residual points, said plainly:

- The server's own egress address is what PostHog sees on the connection; the caller's address never reaches it. Also
  switch on **Discard client IP data** in the PostHog project settings (a dashboard step I cannot do from here).
- The host (Vercel) necessarily handles the caller's connection; our code never reads, logs or forwards the address.
  **Not checked:** whether Vercel's own request logs or a log drain record the client address for
  `/api/analytics/events/`. I cannot see the project's Vercel settings from here. The privacy page therefore does not
  say that no log anywhere holds the address; it says our code does not use it and that the host "may keep its own
  request logs under its own policy". To say more, check the project's log drains and log retention in Vercel (and
  whether a drain forwards request logs) for this path, then tighten the sentence.
- I could not check PostHog's current capture API against its documentation from here (no outside requests were made).
  `?ip=0`, `$ip: null` and `$geoip_disable` are the documented knobs as I know them; confirm against the live project once
  with a test event that no address or location shows up.

## The allowlist (this is what the browser step must copy)

| Group | Event | Properties |
| --- | --- | --- |
| App | `app_started` | `app_version`, `os` |
| App | `app_updated` | `app_version`, `previous_version`, `os` |
| Features | `space_created`, `command_bar_used`, `tab_moved_to_cloud` | `app_version`, `os` |
| Agents | `agent_task_finished`, `agent_task_stopped`, `takeover_used` | `app_version`, `os` |
| Failures | `app_error` | `app_version`, `os`, `error_code` |

`os` is `linux|mac|windows|other`. `error_code` is one of `SYNC_FAILED, CLOUD_SANDBOX_UNAVAILABLE, CLOUD_TAB_MOVE_FAILED,
AGENT_CONTROL_FAILED, UPDATE_FAILED, GPU_PROCESS_CRASHED, RENDERER_CRASHED, UNKNOWN`. Versions are Chromium's four-part shape and nothing else: `^(0|[1-9][0-9]{0,2})\.(0|[1-9][0-9]{0,2})\.(0|[1-9][0-9]{0,4})\.(0|[1-9][0-9]{0,2})$`,
for example `160.0.8195.45`. No suffix, no leading zeros, at most 14 digits, so a name, a host, a UUID or a System ID
cannot be carried in it (the review sent `1.0-johnsmithgmail`, `1.0+my.bank.com` and a 36 digit number through the first
pattern; all three are now 400 and have tests).
`analyticsManifest()` returns the whole list as plain JSON (events, property specs, limits, path, header name) so the
browser step can embed or check its own copy against it. To add an event, change the allowlist only: the server, the
privacy page and the tests follow; then change the browser.

## The site wrapper (the deployed path)

In production every `/api` request goes through `apps/site/src/server/launcher.ts`. The site uses `trailingSlash:
"always"`, so the canonical statistics path ends in a slash, and the wrapper rewrites such paths by reading the whole
body (`request.arrayBuffer()`, no limit) before the launcher sees the request. That made "the header is checked before
the body is read" and "a streamed body is cut at the cap" false in production (the first step's tests called the route
directly and never saw it). Fixed: the wrapper leaves the statistics path (with any number of final slashes) untouched, so
the route sees the original, unread request. `analytics-site-wrapper.test.ts` runs the real wrapper with a 50 MiB body
that counts what is pulled from it: a sandbox or automation request is dropped with at most 64 KiB read ahead; an
unmarked oversized body is cut at 8 KiB plus the read-ahead; a declared length over the cap is refused without reading; a
real `Bun.serve` upload is refused or dropped the same way. With the fix removed, 6 of those 10 tests fail. Other routes
keep the rewrite (and its unlimited `arrayBuffer()`; only Vercel's 4.5 MB request limit applies to them, as before).

## The privacy page and wording

`/privacy/` lists every event and property, what is never collected, how to turn it off, how the id is handled, how the
data travels, and where nothing is sent. The tables are produced by `renderEventsTable`, `renderPropertiesTable` and
`renderNeverList` from the allowlist; the `.astro` file contains no event or property name (a test checks that). The
footer's "no analytics, no trackers" became "Static site, no trackers, browser statistics are opt-in and off by default"
with a Privacy link, and the FAQ answer now explains the opt-in. The README had no such line.

**The page used to describe the browser as if it existed.** It no longer does while `BROWSER_ANALYTICS_LIVE` is `false`
(the state of this step): a "Not collecting yet" notice at the top, the prompt, the Settings switch, existing-profiles-off,
the id's storage and deletion, the sandbox and automation gating, "the browser contains no analytics code" and "the
browser code is open source" are all in the future tense ("will"), the footer says "no usage statistics are collected
yet; any that come will be opt-in", and the FAQ says the same. Tests check the built pages in both states' terms: no
present-tense claim from the list of claims the browser cannot back yet, the future forms present, and a flip to `true`
refused while `chromium/` has no sender. I built the site once with the flag `true` to check the live wording renders
(only the sender guard failed, as intended), then set it back.

**The IP sentence** no longer says the launcher "does not log it for this route" without qualification. It says the
launcher does not read, store, log or forward the address and asks PostHog not to record one, and that the host (Vercel)
can see the connecting address while serving and may keep its own request logs under its own policy.

## Tests and how to run them

```sh
PYTHONDONTWRITEBYTECODE=1 bun test packages/launcher/test/analytics.test.ts packages/launcher/test/analytics-privacy-page.test.ts
bunx tsc -p tsconfig.json            # root typecheck
cd apps/site && bun run typecheck && bun run build
```

`analytics.test.ts` runs against a **fake PostHog on a real local port** that records method, URL, headers and body of
every request:

- every allowed event is accepted, forwarded, and has exactly the expected forwarded shape; a full batch of all events;
- 60+ bad shapes (table-driven, each run both through the validator and through the route with a good event in front, to
  prove the whole batch is refused and nothing reaches PostHog); body and id errors; size limits including a streamed body
  that is cut early;
- IP: `x-forwarded-for`, `x-real-ip`, `forwarded`, `cf-connecting-ip`, cookie, authorization, referer, origin and the
  caller's user agent never appear anywhere in what PostHog received, `ip=0`, `$ip` null, `$geoip_disable`,
  `$process_person_profile` false; nothing printed holds an id, address or the key;
- unset or unusable settings: accepted and dropped with `not_configured`, key never printed;
- sandbox/automation by header and field, unknown markers, marked-and-invalid batches;
- per-id, global and window-reset rate limits; PostHog 5xx, unreachable, slow (timeout) and redirecting;
- the route through `createLauncherHandler` (both path spellings, no auth, no cookie).

`analytics-privacy-page.test.ts` renders the tables from the allowlist module, parses them back and compares, then builds
the site (when the built page is missing or older than its sources) and checks the built `/privacy/` page against the same
generated HTML and the allowlist, the changed wording on every page, the footer link and the sitemap.

`analytics-site-wrapper.test.ts` runs the real site wrapper (`serveLauncherRequest`, `withoutTrailingSlash`) against the real
route with bodies that count what was read, and through a real `Bun.serve` (see "The site wrapper"). The privacy-page tests
also cover the not-live wording, the flip guard and the version and IP sentences.

Results (final run after the review fixes): launcher 358 pass / 81 skip (existing Postgres cases) / 0 fail; `./apps ./packages
./services ./examples ./infra ./scripts` 759 pass / 98 skip / 0 fail; `./tests` 26 pass / 46 skip / 0 fail (the skipped cases
need a browser binary or credentials, as before); root `tsc` clean; `astro check` 0 errors, 0 warnings; `astro build`
completes with `/privacy/`.
Plain `bun test` at the repository root also crawls `deps/chromium` (thousands of foreign test files) and fails there with
or without this change; use the directory list above.

## Chromium checks run in step 1 (nothing under `chromium/` changed then)

Step 1 touched no browser source, so these proved the tree was as the earlier steps left it. Run on the committed layout
(`export --check` "Up to date", fingerprint `d75427700977e2c5e6492421a499c06e490005f2d2cf2d00316e4cfb1c877bfe`):

- `bash scripts/chromium/check-pinned-patch.sh` (fetched the base from `https://github.com/W3Dev/chromium.git`, read only): strict
  apply on a clean sparse checkout of `c939902b6daf`, twice, no offsets, no fuzz; tree `135964a8a79df63b1ab79bd385402fee1c9ae867`,
  the same as the working tree that was built and as the Phase 4 README. `deps/chromium` was not touched.
- `autoninja -C out/Release chrome browser_tests cloud_chrome_*unit*` in `/data/chromium-160/src`: nothing to rebuild, succeeds.
- Unit tests: `cloud_chrome_unit_tests` 417/417, status 22/22, command bar 290/290, tab sync 18/18, update 9/9, agent control 66/66.
- `browser_tests`, the Phase 3 filter plus `AgentControlBrowserTest*` (plain `xvfb-run`, `--test-launcher-jobs=1`
  `--test-launcher-retry-limit=0`): 244 of 245 pass, the one failure is the known `AppMenuModelTest.ModelHasIcons`: the same as
  the Phase 4 README (236 of Phase 3 with 235 passing, plus 9). Second set (account, tab sync, devtools executor, snapshot refs,
  native page runtime, input events, vertical tab strip): 87 of 87.

## Browser side (step 2)

Built in `/data/chromium-160/src`, exported with `scripts/chromium/source-layout.py export`. All new code is
platform-neutral C++; the only platform conditional is `CurrentOs()` (`analytics_batch.cc`), which maps the build flags to
`linux`, `mac`, `windows` or `other`. The views dialog is Views code that builds on every desktop platform but has only been
run on Linux, and its browser test is listed for Linux only (see "Untested on Mac").

### Where the code is

| What | Where (under `chromium/overlay/chrome/browser/`) |
| --- | --- |
| The allowlist, **generated** from `packages/launcher/src/analytics-allowlist.ts` | `cloud_chrome/analytics/analytics_allowlist.{h,cc}`; regenerate with `bun scripts/chromium/generate-analytics-allowlist.ts --write <dir>`, check with `--check <dir>` |
| Building a request body only from the allowlist; the one allowed URL | `analytics_batch.{h,cc}` (`BuildRequestBody`, `IsAllowedIngestUrl`) |
| The call sites' API: `Record(Event)`, `RecordError(ErrorCode)`; data events do not exist in it | `analytics_recorder.{h,cc}` |
| Who may send: automation, sandbox, test, CI, opt-out | `analytics_eligibility.{h,cc}` |
| The answer and the random id in Local State | `analytics_consent.{h,cc}` |
| One POST to the launcher's ingest path, nothing else | `analytics_sender.{h,cc}` |
| Queue, batching, spacing, pauses, error de-duplication, observers | `analytics_service.{h,cc}` |
| Browser-process glue (Local State, network context, launcher origin, version, OS) and crash observers | `analytics_browser.{h,cc}`, `analytics_crash_observer.{h,cc}` |
| The question (tab dialog) | `ui/views/cloud_chrome/analytics_prompt.{h,cc}`, started from `AgentControlWindowController` |
| The Settings switch | `ui/webui/settings/cloud_account_handler.{h,cc}`, `resources/settings/cloud_account_page/*` (section "Usage statistics" of the CloudChromium account page) |
| Wiring | patch `0800-shared-wiring.patch` (`GlobalFeatures`, `browser_prefs.cc`, BUILD files); strings and the settings BUILD dep in `0400-settings-account-labs.patch` |

`layout.json` needed no change: everything new is under overlay directories that were already listed.

### The browser contains no PostHog code or key

The sender (`AnalyticsSender`) posts to `<launcher origin>/api/analytics/events/` and refuses any other URL
(`IsAllowedIngestUrl`: exactly that path, `https` or loopback `http`, no credentials, query or fragment). The launcher origin
is the one the sandbox requests use (`CloudLauncherClient`). The request is `POST`, credentials omitted (no cookie, no
bearer), redirects are an error, no referrer, no cache, one header (`x-cloudchromium-analytics-context: user`), 15 s timeout,
at most 1 KiB of response read, **no retry** (a failed batch is dropped, three failures or a 429 pause sending for 10 or 5
minutes), traffic annotation filled in. The body is built from the allowlist's own enums, so an off-list event or property
cannot be expressed; the builder also re-checks the id, the version and the OS shape and returns nothing on any violation.

### The question

**Since 2026-12-24 this dialog is not shown.** It is behind the `CloudChromeAnalyticsPrompt` feature, which is disabled
by default (its browser tests enable it). Statistics stay off unless the person turns them on in Settings or chooses to
share on the first-run page. What follows describes the dialog with the feature enabled.

One tab dialog (`AnalyticsPromptController`, owned by the service as its `PromptHost`), shown over the active page of the
active normal window of a regular (not incognito or guest) profile about 3 s after a window appears:

> **Share anonymous usage statistics?** CloudChromium can count which features are used, and a fixed error code when
> something fails, together with this version and your operating system. It uses a random number that is not linked to your
> account or System ID. / It never sends web addresses, page titles, searches, names of Spaces or tabs, prompts, page
> content, screenshots, your email or your System ID. / Nothing is sent unless you choose Share statistics. You can change
> this at any time in Settings, under CloudChromium account. [What is collected and how it is handled] **No thanks** /
> **Share statistics**

No button is the default, nothing is pre-ticked, and the focus starts on "No thanks". The link opens `<launcher
origin>/privacy/` in a new foreground tab (reading it is not an answer). "Share statistics" turns it on; "No thanks", Esc
and the close button turn it off. Either answer is stored, and the question is never shown again. If the dialog goes away
without an answer (the tab was closed) the question stays open and is asked again 45 s later. It is not shown at all when
`AnalyticsService::ShouldAsk()` is false: already answered, or this launch may never send. A dialog was chosen over an
infobar because desktop infobars need an upstream allowlist entry (`ConfirmInfoBarCreationAllowlist`), and a tab dialog
keeps the privacy link usable.

### The Settings switch

Settings, CloudChromium account, "Usage statistics": a switch "Share anonymous usage statistics", a one-line description of
what is and is never counted, and the privacy link. Off until turned on (existing profiles and installs are off until they
answer). Turning it off deletes the id at once. In a launch that may never send it is shown but disabled, with the reason
("Usage statistics are never sent from automated or test launches, so they cannot be turned on in this one."), and the
handler refuses `cloudAnalyticsSetEnabled(true)` anyway: the refusal is in `AnalyticsService::SetEnabled`, not in the page.
The page state never contains the id.

### The random id

`cloud_chrome.analytics.*` in **Local State** (per install, not per profile): `answered`, `enabled`, `id` (lowercase UUID
v4 from `base::Uuid::GenerateRandomV4`), `last_version`. Made on consent only; never derived from, stored with or sent
alongside the System ID, account, email or device name. Opt-out clears `id` and `last_version`, sets `answered`, and commits
the write at once. A new yes makes a different id. At every start a yes without a valid id becomes a no, and an id without a
yes is deleted. The id is kept in memory only while the answer is yes.

### Who may send (enforced in the browser)

`EvaluateEligibility` runs once at start; a blocked launch never asks, never queues, cannot be switched on, and an opt-out
also holds. Reasons, strongest first:

| Reason | What counts |
| --- | --- |
| Automation / sandbox switch | `headless`, `remote-debugging-port`, `remote-debugging-pipe`, `remote-debugging-address`, `remote-allow-origins`, `enable-automation`, `cloud-chrome-native-bridge-token-file`, `cloud-chrome-frame`, `disable-background-networking`, `use-mock-keychain` (every harness, `smoke-packaged-browser.py` and the sandbox runtime pass at least one) |
| Test switch | `test-type` (every in-process browser test), `enable-cloud-browsing`, `disable-spaces`, `spaces-follow-pref-for-testing`, and any switch ending in `for-testing` |
| Opt-out for this launch | switch `disable-cloudchromium-analytics`, or environment `CLOUDCHROMIUM_NO_ANALYTICS` (not empty, not `0`) |
| CI | environment `CI`, `GITHUB_ACTIONS`, `CHROME_HEADLESS` (not empty, not `0` or `false`) |

The block carries a reason name for the Settings text, never the value of a variable or switch. The server marks
(`x-cloudchromium-analytics-context`, body `context`) are the second layer. There is **no switch or variable that turns
analytics on in a test**: the browser tests use the C++ seam `AnalyticsService::SetEligibilityForTesting`, and the
real-browser test passes no automation or test flag at all. `packages/launcher/test/analytics-browser-allowlist.test.ts`
checks that the lists in the exported source still name every switch the repository's launchers pass.

### What is counted, and where

| Event | Where it is recorded |
| --- | --- |
| `app_started` | `AnalyticsService::Start` / on a yes (once per run, with the answer) |
| `app_updated` (with `previous_version`) | at start, when `last_version` differs from this version (never on a first yes) |
| `space_created` | `SpaceBrowserService::CreateLocalSpace` (window created) and `SpaceWindowSwitcher::CreateSpace` |
| `command_bar_used` | `CommandBarService::Execute` when the result is ok |
| `tab_moved_to_cloud` | `CommandBarService::OnMoveProgress` when the move reaches ready |
| `agent_task_finished`, `agent_task_stopped` | `AgentControlSession::ReceiveView` when the agent's control ends (stopped when a stop was pending) |
| `takeover_used` | the same place, when the person takes over |
| `app_error` + fixed code | `SYNC_FAILED` (tab sync response), `CLOUD_SANDBOX_UNAVAILABLE` (launcher client error), `CLOUD_TAB_MOVE_FAILED`, `AGENT_CONTROL_FAILED` (request error or lost connection), `UPDATE_FAILED`, `GPU_PROCESS_CRASHED`, `RENDERER_CRASHED` (crash observers; abnormal exits only) |

`Record()` takes an event with no data and refuses `app_started`, `app_updated` and `app_error` (those are made by the
service itself); `RecordError` takes only an `ErrorCode`. There is no overload that takes a string. The same error code is
reported at most once per 30 minutes; the queue holds 40 events and is never written to disk; a batch has at most 10 events;
requests are at least 8 s apart (the first one 20 s after the start): far under the server's 30 requests a minute per id.

### Tests (all run here, all pass)

- `cloud_chrome_analytics_unittests` (new): **60 of 60**. Allowlist (generated lists and limits), batch builder (every event,
  every error code, a full batch and one over, 40+ bad shapes refused, only the ingest path is a destination), consent (the
  four prefs, random id, delete on no, new id on yes, heal of bad state), eligibility (every switch and variable), sender
  (exactly one anonymous POST, outcomes by status, one at a time, over-size refused, cancel), service (nothing before yes,
  nothing after no, id and queue dropped at opt-out also while a request is in flight, new id after no, blocked launches,
  flood limits, backoff, `app_updated` once).
- `AnalyticsBrowserTest` (new, `browser_tests`, Linux): **9 of 9**, in a real browser process against a fake launcher on an
  `EmbeddedTestServer` that records every request: test runs are never asked and never send, the prompt is shown and sends
  nothing while open, yes makes an id and sends only to the ingest path with exactly the listed shape and no cookie or
  bearer, no sends nothing and is remembered, Esc is no, a closed tab leaves the question open, the link opens the privacy
  page in a new tab without answering, the Settings switch (clicked in the real page) deletes the id and a second yes makes
  a different one, the switch is disabled in a test run and a page message cannot turn it on, a real feature (Space
  creation) is counted while on and not after off.
- `packages/launcher/test/analytics-browser-allowlist.test.ts` (new bun test): the exported `analytics_allowlist.{h,cc}`
  equal what the generator writes from the server's list; the gate lists name every switch the repo's launchers pass; and
  with `CLOUDCHROMIUM_ANALYTICS_DUMP_DIR` set, the 20 request bodies the C++ builder makes (one per event, per error code, per
  OS) are accepted and forwarded by the **real** ingest route. Run once here: 20 of 20 accepted.
- `tests/integration/analytics-browser-capture.test.ts` (new): **the real-browser network capture**, 5 of 5. See below.

### The real-browser network capture

(Since 2026-12-24 the runs also pass `--enable-features=CloudChromeAnalyticsPrompt`, because the question is off by default.)

A person's launch of the real build under `xvfb-run` and `openbox`: no automation flag, no test flag, nothing set except
where the launcher is. The product's real default launcher origin (`https://cloudchromium.w3dev.app`) is pointed at a local
HTTPS server with `--host-resolver-rules` (every other name resolves to nothing) and an SPKI-pinned self-signed certificate,
so the product code needs no test exception. The local server is the **real `createLauncherHandler`** with a **fake PostHog**
on a real local port behind it. Recorded: the browser's own net log (`--log-net-log`), `strace -f -e trace=socket,connect`
of the whole process tree, every request the launcher and the fake PostHog received, and Local State.

`consent` (one browser, about 2 minutes): the prompt is shown (screenshot `evidence/01-prompt-shown.png`) and nothing is
sent for the 33 seconds it stays open, past the 20 s send delay; Local State has no answer and no id. A real click on
"Share statistics" stores a yes and a valid id. Five seconds later, with the first events still waiting, the Settings switch
is clicked off (`evidence/03-settings-on.png`, `04-settings-off.png`): Local State has `enabled` false, `answered` true,
**no id, no last version**, and for 45 seconds nothing reaches the launcher or the fake PostHog (what was waiting was
dropped). Switching on again makes **a different id**; `app_started` arrives at the fake PostHog with that id and
`$process_person_profile` false, `$ip` null, `$geoip_disable` true, `?ip=0`, and **no** `x-forwarded-for`, `forwarded`,
`x-real-ip`, `cookie`, `authorization`, `origin` or `referer` header; the first id appears nowhere in anything PostHog saw.
Switching off again deletes the id and nothing more is sent for 30 s. Everything that reached the launcher was a `POST` to the
ingest path with the user marker, no cookie, no bearer, no query, exactly `{id, context, events}`. In the browser's net log
every statistics request is to the launcher's origin and path, and their number equals what the launcher received; no URL
anywhere names PostHog or contains an id. At the socket level the process tree connected only to local sockets, except one
UDP `connect()` to `2001:4860:4860::8888` that every Chromium launch makes (an IPv6 reachability probe: a UDP connect sends
no packet), which the test allows by name and socket type.

Four more launches, each told by its flags or environment that it is not a person's: `CI=true`; `--remote-debugging-port=0`;
the sandbox set (`--remote-debugging-port`, `--remote-debugging-address`, `--remote-allow-origins`,
`--disable-background-networking`); `CLOUDCHROMIUM_NO_ANALYTICS=1`. In each, no prompt appears (page not dimmed), a click is
made where "Share statistics" would be, the Settings switch is opened (shown disabled, `evidence/blocked-*-02-settings.png`)
and clicked, 25 s pass: the launcher received nothing, the fake PostHog received nothing, Local State holds no id, the net
log has no statistics URL, and no outside socket was opened.

Run (about 5 minutes, in the background): see the header of `tests/integration/analytics-browser-capture.test.ts`. It skips
itself without a display, `CLOUD_CHROME_TEST_CHROME_BINARY`, `scrot`, `cc`, `openssl` or `openbox`. The window is fixed at
1200x800 at 0,0, so the click places are fixed numbers read off the screenshots; if a font or size change moves the prompt,
the first assertion (prompt shown) fails and the numbers are updated from `evidence/`. `strace` is optional (set
`ANALYTICS_NO_STRACE=1` if the machine does not let it attach).

### Results for step 2

Run in `/data/chromium-160/src` (`out/Release` built with `infra/ci/gn-args/linux.gn`: no DCHECKs):

- `autoninja -C out/Release chrome browser_tests cloud_chrome_*unit*`: succeeds.
- Unit tests: analytics 60/60 (new); `cloud_chrome_unit_tests` 417/417, command bar 290/290, agent control 66/66, status 22/22,
  tab sync 18/18, update 9/9: the same counts as before.
- `browser_tests`, the Phase 3 filter plus `AgentControlBrowserTest*` plus `AnalyticsBrowserTest*`: **254 executed, 253 pass**; the only failure is the known `AppMenuModelTest.ModelHasIcons` (Phase 3: 236 executed, 235 pass; +9 agent control in Phase 4; +9 `AnalyticsBrowserTest`). The existing tests did not change in outcome.
- Second set (account, tab sync, devtools executor, snapshot refs, native page runtime, input events, vertical tab strip): **87 of 87**.
- Site: `bun run typecheck` 0 errors, `bun run build` completes with `/privacy/`; launcher tests, `./apps ./packages ./services
  ./examples ./infra ./scripts` and `./tests`, root `tsc`: `./apps ./packages ./services ./examples ./infra ./scripts` 766 pass / 99 skip / 0 fail; `./tests` 26 pass / 51 skip / 0 fail (the five new capture tests skip without a browser binary and display, like the other browser-driven cases); root `tsc` clean. Plain `bun test` at the repository root still crawls `deps/chromium`; use the directory list.

### The layout

`source-layout.py export` from `/data/chromium-160/src`: 268 overlay files and the 10 patches (the analytics sources are
overlay; `0400` and `0800` carry the strings and wiring). New fingerprint `f2a1f0340c1493e07cb263c23a53476cf893e6cc68e545d550d5638e66e6333b`, tree `6e2f9588f8eebddc108222243ed3bc85d2c8856b` (the Phase 3/4 tree
was `135964a8a79df63b1ab79bd385402fee1c9ae867`, fingerprint `d75427700977e2c5e6492421a499c06e490005f2d2cf2d00316e4cfb1c877bfe`).
Re-proved: `export --check` "Up to date"; `source-layout.py check` "Layout OK (10 patch(es), 268 overlay file(s))"; `bash
scripts/chromium/check-pinned-patch.sh` fetched the base (`c939902b6daf`, read only, from `https://github.com/W3Dev/chromium.git`) and applied the
layout to a clean sparse checkout strictly (no offsets, no fuzz, exact branding counts), tree **`6e2f9588f8eebddc108222243ed3bc85d2c8856b`**: the same
tree id the export computed from the working tree that was built and tested. `deps/chromium` was not touched and nothing was pushed.

### Untested on Mac

Nothing was compiled or run on Mac. The new code avoids platform conditionals, and `CurrentOs()` maps the build flags to
`mac`, but these are untested there: the whole browser build with the new files; the tab dialog (Views-on-Mac tab-modal
dialog and focus); the Settings page; the XTest-driven capture test and the `AnalyticsBrowserTest` file (both listed for Linux
only, `browser_tests` sources under `is_linux`); crash observers; and that no Mac harness flag was missed in the gate lists
(the lists were built from the harnesses and the sandbox runtime, which are the same on both systems). Windows is not built.

### Known limits, said plainly

- The crash observers (`GPU_PROCESS_CRASHED`, `RENDERER_CRASHED`) are compiled and run in every browser test but have no test
  that crashes a process.
- A person who answers the question in one profile answers it for the whole install (Local State), including other
  profiles. "Existing profiles are off until they answer" holds because the answer is per install.
- Blocked launches say "automated or test launches" in Settings, also for `CLOUDCHROMIUM_NO_ANALYTICS`/the opt-out switch.
- The Linux dialog was checked by screenshot; wording is English only (like the other CloudChromium views).

## Not done (owner work; no deploys, secrets or hosting settings were touched)

- Deploy order of the site against a release (see "Deploy order" at the top).
- Check Vercel's own request logs and log drains for `/api/analytics/events/` (see "Residual points"), then tighten or keep the sentence.
- Turn on "Discard client IP data" in the PostHog project and confirm with one test event that no address or location shows.
- Set `POSTHOG_PROJECT_KEY` and `POSTHOG_HOST` in Vercel (they already exist in production per the plan; not read or changed here).
  Without them the route accepts and drops, which is what the real-browser test shows is safe.
- Confirm PostHog's current capture API (`/batch/?ip=0`, `$ip`, `$geoip_disable`) once against the live project; no outside request was made here.
- Mac: build the new files and run the dialog, Settings and capture checks there (see "Untested on Mac").

## Note after review (flag)

`BROWSER_ANALYTICS_LIVE` is set back to `false` in the repository: the site and server part ships before the browser part (the browser build needs a Mac compile first). Set it to `true` in the commit that goes out with the release containing the sender, and re-read /privacy/ then. The privacy page now also says the random id is sent with every event and that events already sent keep the old id at PostHog, and the rate limit is described as best effort. The content-type check is exact (application/json only).
