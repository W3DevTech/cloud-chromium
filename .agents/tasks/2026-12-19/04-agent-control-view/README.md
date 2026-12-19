# 04 Agent control view (phase 4 of the follow-up plan)

Status: **done on Linux (server side and browser side), not compiled or run on Mac.** The server side (contracts, control
plane, worker path) was finished first; the browser side (glow, agent cursor, control bar, Take over / Hand back / Stop,
the keyboard shortcut) is now built in `/data/chromium-160/src`, exported into `chromium/`, and recorded in a real browser
(screenshots in `evidence/`). Nothing is committed (the owner commits).

## What this step delivers

| Requirement (server part) | Where |
| --- | --- |
| Each agent action carries a task name, an action label and the click position | `ControlView.taskName`, `ControlView.action` (`label`, `kind`, `position`) |
| Lease state machine exposes agent / takeover requested / click in flight / person / handed back | `ControlView.phase` (`packages/contracts/src/control-view.ts`) |
| Takeover and hand back callable by the browser | `POST /product/control` operations `takeover`, `handback`, `stop`; `POST /product/control/view` |
| Agent refused with a clear error while the person is in control, and after hand back until it re-snapshots | `Receipt.refusal` (`person_in_control`, `takeover_pending`, `snapshot_required`) |
| Animation never delays an agent nobody watches | `watching` / `reducedMotion` / `presentedActionId` window reports; `awaitGlide` |
| No agent action lands while the person is in control | admission at the start of a command, plus the existing lease fences inside it |
| Additive and backwards compatible | see "Compatibility" |

## The state machine

Pure code in `packages/contracts/src/control-view.ts` (`reduceControlView`, `admitAgentAction`,
`describeAction`); the control plane keeps one view per Space in `ControlViewService`
(`services/control-plane/src/control-view.ts`).

| Phase | Meaning | Agent actions |
| --- | --- | --- |
| `none` | no agent session | not the view's business |
| `agent` | the agent is in control | admitted |
| `takeover_requested` | the person asked; the agent has stopped taking new actions; waiting for the browser to acknowledge the lease move | refused `takeover_pending` |
| `click_in_flight` | like the above, and an agent action with an effect (click, fill, key, goto ...) is still running | refused `takeover_pending` |
| `person` | the agent has really stopped and the person holds the lease. `clickWasInFlight` says a click was already under way | refused `person_in_control` |
| `handed_back` | the person handed back; `snapshotRequired` is true | only `page.snapshot`, `page.frame_snapshot`, `page.screenshot`, `pages.list`, `browser.events.read` and `task.*` pass; everything else is refused `snapshot_required` |

Transitions: `agent -> takeover_requested | click_in_flight` (takeover requested; click in flight when
`inFlight > 0`), `click_in_flight -> takeover_requested` (the click finished), `takeover_requested -> person`
(the lease is the person's and the browser acknowledged it, and nothing is in flight),
`person -> handed_back` (the lease went back to the same agent), `handed_back -> agent` (a successful look),
`takeover_requested | click_in_flight -> agent` (the takeover failed before the lease moved). A new runtime
generation resets the view to `none`.

Rules that matter:

- **The person is in control only once the agent has really stopped.** The takeover request first marks the
  view (new agent actions are refused at once), then waits for running effectful actions (`waitForDrain`),
  then moves the lease, then (for a paired browser) waits for the browser's acknowledgement. Only then the
  view says `person`. A click already under way finishes normally; the agent gets its `applied` receipt and
  the view keeps `clickWasInFlight: true` so the bar can say so.
- **Pending answer.** If an action does not finish within 8 s (`takeoverDrainWaitMs`), `POST /product/control`
  answers `202 { status: "pending", reason: "agent_action_in_flight", controlView }`. The browser repeats the
  same request (same `transitionId`) until it answers 200.
- **A click that is waiting for the cursor stops before it has any effect** when the person asks to take over
  meanwhile (the runtime's `targetResolved` hook re-admits after the glide wait).
- **After hand back** the lease epoch is new (it always rises); the agent's next action, with the old or the new
  epoch, gets `errorCode: LEASE_STALE` and `refusal: { reason: "snapshot_required", currentEpoch }`. A
  `page.snapshot` carrying `currentEpoch` clears it. Frame refs from before are also stale (REF_STALE; they were
  bound to the old epoch already).
- **Tasks.** A takeover interrupts the active Tasks and remembers them (`pausedTaskIds`); hand back resumes them
  (a Task the agent finished meanwhile stays as it is); Stop cancels them.
- **Typed values never reach the view.** Labels come from the target's accessible name (or `params.presentation.targetName`,
  or a remembered `page.frame_snapshot` label), are cleaned of control and bidi characters and cut to 60 characters;
  a fill says "Typing in Password", never the value. Page names are page-controlled text: the browser must draw them
  as plain text in native UI only (never in the page, never as HTML).

## Wire shapes (additive)

```ts
// packages/contracts/src/control-view.ts
ControlView { spaceId, phase, sequence, leaseEpoch, runtimeGeneration, agentPrincipalId?, taskId?, taskName?,
              action?: { actionId, kind, label, pageId?, position?: { x, y, viewportWidth?, viewportHeight? },
                         startedAtMs, finishedAtMs?, outcome? },
              inFlight, clickWasInFlight, snapshotRequired, pausedTaskIds, updatedAtMs }
Receipt.refusal?: { reason, message, retryable, nextStep, currentEpoch? }   // errorCode keeps its old value
Task.name?: string                                                           // task.create params { name }
```

Positions are CSS pixels in the page's viewport; `viewportWidth/Height` let a viewer scale them (a cloud
Space's picture is scaled). Frame (iframe) clicks have a label but **no position yet**.

Endpoints:

| Route | Change |
| --- | --- |
| `POST /product/control/view` (new) | `{ spaceId, sinceSequence?, waitMs?, watching?, reducedMotion?, presentedActionId?, viewerId? }` -> `{ controlView, watched }`. Any member who can observe reads it; long poll up to 25 s. Only a member who manages the Space can send the window reports (an agent cannot make itself look watched or unwatched) |
| `POST /product/control` | adds `handback` (to the agent taken over from, no `subjectId` needed) and `stop` (takeover, then the paused Tasks are cancelled and the session ends); `takeover` and `delegate` unchanged. Every 200 answer adds `controlView` |
| `POST /product/native-spaces/pending` | adds `controlView` (the browser needs no extra poll) |
| `GET /product/spaces` | `lease.controlPhase` |
| `POST /product/native-spaces/commands/result` | the result may carry `target: { x, y }` (where the browser clicked); anything but two finite numbers is dropped; never copied into the agent's receipt |

Browser call sequence (paired local Space, same for cloud Spaces without the acknowledgement):

1. Read `controlView` (`sinceSequence` long poll, or the `pending` poll). Report `watching` (window visible and
   not covered) and `reducedMotion` on every change and at least every 5 s while the glow is on; the control plane
   forgets a window after 6 s.
2. Take over: `POST /product/control { spaceId, operation: "takeover", expectedEpoch: view.leaseEpoch,
   expectedRuntimeGeneration: view.runtimeGeneration, transitionId }`. On 202 repeat. Then apply the lease
   transition that `pending` returns and acknowledge it as before. Show "you are in control" only when the view
   says `person`.
3. Hand back: the same with `operation: "handback"`. Stop: `operation: "stop"`.
4. Cursor: when `action.position` appears for an action that has not finished, glide there, then send
   `presentedActionId: action.actionId` (the agent waits for it for at most 450 ms, and not at all while nobody
   watches or reduced motion is on).

## Worker (cloud Space) path

`ChromiumRuntime` tells the control plane where a click or fill lands before it happens
(`ActionObserver.targetResolved`, the element's centre and the viewport size), through `SpaceRuntimeManager`.
A failure to resolve the point never fails the action. A takeover revokes the agent's worker tokens as before;
after hand back the agent gets a new token and must still look first (tested with `/product/worker-command`).
The launcher (`packages/launcher`) does not proxy `/product/*` and needed no change.

## Local (paired native browser) path

Commands travel through the native bridge as before; the control plane tracks the whole round trip as "in flight"
and fences results exactly as before. The native browser has no pre-click announcement from the server: it knows its
own click point and should animate before it dispatches (it may report `target` in the result).

## Compatibility

- Older **browsers** only know `pending`, `ack`, `commands/next`, `commands/result` and the `takeover`/`delegate`
  bodies; all unchanged in shape; extra JSON fields are ignored (the one existing test that compared the
  `pending` answer with `toEqual` now expects the additive `controlView`). An older browser's takeover behaves as
  before except that it may get 202 while a click is truly running.
- Older **agents/SDK** keep working: `Receipt.errorCode` is never a new value (`LEASE_STALE` or `NOT_AUTHORIZED` as
  before), the SDK's receipt parser drops the unknown `refusal` field. `packages/sdk` and `apps/cli` were not edited
  (phase 5): they should surface `receipt.refusal` (message and `nextStep`) so a person or agent sees the reason.
- Persisted state: `controlViews` is optional in the control-plane state file; files without it load; views of
  deleted Spaces are not written; a takeover that had not finished falls back to the lease holder after a restart.
- `Task.name` is optional; `task.create` accepts `params.name` (cleaned, at most 80 characters).

## Tests

| Test | What it proves |
| --- | --- |
| `packages/contracts/test/control-view.test.ts` (new, 15) | the state machine (all five phases, click in flight, cancel, new runtime), admission per phase, labels (no typed values, sanitising), additive wire shapes |
| `services/control-plane/test/control-view.test.ts` (new, 20) | the service with the real `LocalCommandTransport` and a fake runtime that can hold a click: labels and positions, takeover with a click running (agent still gets `applied`), refusal while pending, nothing lands while the person is in control at any epoch, hand back needs a look, failed look does not count, refusals are not remembered, glide never waits without a watching window / with reduced motion / after the window stops reporting, a takeover during the glide stops the click before its effect, long poll, restart |
| `services/control-plane/test/control-view-gateway.test.ts` (new, 15) | the whole journey through `ProductGateway` for **both** a paired native browser (fake browser process: queue, result, lease acknowledgement) and a cloud-style worker runtime: delegate, agent fills, click under way, 202 pending, click finishes, person only after the acknowledgement, refusals, hand back, snapshot required, snapshot, Stop, failed takeover, bad hand back, worker tokens, view endpoint, native `target` |
| `services/control-plane/test/persistence.test.ts`, `tasks.test.ts` | views and Task names persist additively; old state loads; corrupt views are refused |
| `tests/integration/agent-control-journey.test.ts` (new) | **real Chromium 160** (`out/Release/CloudChromium`, headless) behind the real standalone control plane over HTTP: agent fills a form, person takes over, finishes a step with their own commands, hands back, agent refused until `page.snapshot` (which shows the person's changes), then fills and clicks Pay with a real position. `AGENT_CONTROL_JOURNEY_EVIDENCE=<dir>` writes the control view after each step (`evidence/cloud-journey-control-views.json`) |

Results on 2026-12-19 (Linux, Bun 1.4.2):

- `bunx tsc -p tsconfig.json`: clean. There is no separate linter configured in the repository.
- `bun test ./packages ./services ./tests ./apps` (without a browser binary): 468 pass, 131 skip, 0 fail (before: 214 + the
  packages and tests suites, same 0 fail; one existing assertion adjusted, see Compatibility).
  Do not run plain `bun test` at the repository root: it walks `deps/chromium` and Bun crashes.
- With `CLOUD_CHROME_TEST_CHROME_BINARY=/data/chromium-160/src/out/Release/CloudChromium`: everything passes except two
  failures that are not caused by this step. `services/control-plane/test/chromium-transfer-real.test.ts` "closing a target
  during real Chromium navigation ..." is timing dependent on Chromium 160 (passes about two runs in three in the whole
  file, fails when run alone, and fails the same with the original `chromium-runtime.ts` put back). `tests/integration/mcp-executor-browse-issues.test.ts`
  belongs to phase 5 (untracked, in progress).
- Chromium: see "Browser side" and "Results" below.

## Browser side (Chromium 160)

All new code is platform neutral C++ except the aura key pre-handler (see "Not tested on Mac").

| Piece | Where (in `chromium/overlay/chrome/browser/...`) |
| --- | --- |
| Wire model: parse a control view (validated), clean display text (control, bidi, zero width, separators, tag characters out; cut with an ellipsis: task 80, label 60 code points) | `cloud_chrome/agent_control/control_view.{h,cc}` |
| What the bar says per phase, which button, the glide time | `control_presentation.{h,cc}` |
| Which view wins and when the cursor must go somewhere | `control_view_tracker.{h,cc}` |
| Network: long poll `/product/control/view`, window reports, takeover / hand back / stop requests (repeat on 202 with the same `transitionId`, Stop outranks a queued request), loopback or https only, one traffic annotation | `agent_control_client.{h,cc}` |
| The state the windows of one Space share, the person's three requests, window reports (every change, and every 4 s while watching) | `agent_control_session.{h,cc}` |
| Table of sessions and which window shows which; the test seam | `agent_control_service.{h,cc}` (owned by `SpaceBrowserService::agent_control()`) |
| Glow, cursor, click ring, label chip, control bar, overlay | `ui/views/cloud_chrome/agent_control_overlay_view.{h,cc}` |
| Per-window controller: builds and removes the overlay, "is anyone watching", the shortcut, geometry file for the harness | `ui/views/cloud_chrome/agent_control_window_controller.{h,cc}` |
| Hook: `BrowserView` owns one controller (created last in the constructor, reset first in the destructor) | `ui/views/frame/browser_view.{h,cc}` and `frame/BUILD.gn` (part of `0500-spaces-vertical-tabs.patch`) |
| Wiring of the two kinds of Spaces | `ui/webui/cloud_chrome_remote/cloud_chrome_login_handler.{h,cc}`: after a native pairing the handler starts following the paired product Space and attaches its window; a successful viewer open (`/viewer/session` with `spaceId`) does the same for a cloud Space; a takeover, hand back or person phase makes it poll the native lease at once instead of at the next 2 s tick; sign-out, unpair and page close stop it |

Behaviour, against the plan:

- **Glow**: a 3 px solid edge (`#1B6EF3`, the actor overlay's colour) plus a soft 24 px glow (`#4C8DF6`) around the whole window, only in the
  window of the Space that has an agent session; the soft part breathes, the edge does not. Other windows have no overlay at all
  (browser test: a second window is not touched and takes script and input).
- **Agent cursor**: a native pointer picture (shape from `magic_cursor.svg`) that glides to each target (1.5 DIP/ms, clamped to 50-300 ms,
  `EASE_IN_OUT_2` for the actor overlay's cubic-bezier(.6,0,.4,1); the first move starts at the top corner nearest the target), a click ring, and
  a chip with the label ("Clicking Pay", "Typing"; plain text, cut at 220 px, flips left or up at the window edge). The person's own pointer is
  never touched. The control plane's position (CSS pixels, with the viewport size it was measured in) is scaled to the page area of the window,
  so a zoomed page or a scaled cloud viewer lands on the right spot (checked on both runs to within 3 px).
- **Bar** (bottom centre): dot, status ("Agent is in control", "Taking over... waiting for the agent to stop", "Taking over... the agent's click is
  still finishing", "You are in control"), the task name, **Take over** (becomes **Hand back** while the person is in control) and **Stop**. "You are in
  control" is shown only when the control plane's view says `person`, i.e. the agent has really stopped; a click that was already under way is
  said so. After Hand back it says the agent will look at the page again before it acts. The status is announced to screen readers.
- **Take over is only the button or the shortcut** (Ctrl+Shift+. , Cmd+Shift+. on Mac), never a click on the page. The overlay takes events only on the bar
  (a `ViewTargeterDelegate` that hits the bar rectangle; every other child has `SetCanProcessEventsWithinSubtree(false)`). The shortcut is caught by an aura
  pre-target handler (handled and stopped, so a page cannot swallow it) and by a high-priority FocusManager accelerator. Browser test: a page that
  stops every key event in the capture phase still cannot stop it, and does not see it.
- **The page cannot see, fake or cover it**: it is a native view above the page, not DOM. `Page.captureScreenshot` reads the page's own surface, so it never
  holds the overlay (browser test: no blue pixel in a `CopyFromSurface` while the glow is on; real-browser run: the agent's DevTools screenshot has 0 pixels
  of the two blues while the screen capture shows the glow on all four edges).
- **Reduced motion and nobody watching**: a window counts as watching only when it is visible, not minimised and not occluded (re-read every second and on
  widget events). Not watching, or `gfx::Animation::PrefersReducedMotion()`: the cursor jumps (no glide), the glow is steady, the click ring is static,
  and the presented report goes out at once, so the control plane never waits for it (the server also ignores windows that stop reporting after 6 s).
- **No agent action while the person is in control**: unchanged server rule; the browser adds nothing that could bypass it. A second window of the same
  profile stays fully usable.

### Test seam

`--cloud-chrome-agent-control-test-config=<absolute file>` attaches the first normal window to a Space without the account and pairing flow (the Dex, Caddy
and Postgres path is not needed for this feature). The file is JSON `{origin, spaceId, bearer}`, must be a regular file owned by the user with mode
0600 (otherwise ignored), and the origin must be `http://127.0.0.1:PORT`: the bearer is never sent anywhere else. While it is in use the window writes
what it shows (bar and button rectangles in screen pixels, phase, status text, cursor tip) to `<file>.geometry.json` every 200 ms when that changes, so
the harness can click the real buttons. Production use is unaffected: the switch is absent.

### Browser tests and unit tests

| Test | Count | What it proves |
| --- | --- | --- |
| `cloud_chrome_agent_control_unittests` (`chrome/browser/cloud_chrome/agent_control/*_unittest.cc`) | 66 | view parsing and sanitising, presentation per phase (state machine), the tracker (which view wins, cursor targets, no replay of finished actions), the session (requests, pending, errors, window reports, keepalive, reduced motion), the client with `TestURLLoaderFactory` (long poll, 202 repeat, Stop outranks, 401/403/404 stop, loopback only) |
| `cloud_chrome_unit_tests` | 417 (363 + 54 from the files above that need no Mojo) | as above plus all earlier tests |
| `AgentControlBrowserTest.*` (`browser_tests`) | 9 | glow only in the Space's window and a second window usable; bar per phase incl. click in flight; buttons call the control plane; the shortcut toggles even when the page swallows keys; page clicks never take over (also while the person is in control); cursor glides then reports presented; the cursor maps the viewport corners to the page area; no overlay in the page DOM or in a surface capture; no glide wait and an immediate report when not watching |
| `tests/integration/agent-control-view-browser.test.ts` (2 runs, needs a display, `scrot`, `cc`, a browser binary) | 2 | the real-browser runs below |

### The recorded real-browser runs (`evidence/`)

`xvfb-run -a -s '-screen 0 1400x900x24' bun test tests/integration/agent-control-view-browser.test.ts` with
`CLOUD_CHROME_TEST_CHROME_BINARY=/data/chromium-160/src/out/Release/CloudChromium` and `AGENT_CONTROL_VIEW_EVIDENCE=<this folder>/evidence`.
The real standalone control plane (product gateway, `DeterministicTestProvider`) over loopback; a real headed `CloudChromium` 160; the person's input is real
XTest mouse and keyboard (`tests/fixtures/x11-input-driver.c`, now with `hotkey ctrl+shift+.`); screenshots are the X screen (`scrot`).

- **local Space** (`local-*.png`): the agent drives the same headed window. 1 agent fills the first field (glow, cursor on the field with "Typing", bar
  "Agent is in control / Book the 9am train"; the glow is checked pixel by pixel on all four edges; the agent's own screenshot has none of it);
  2 the person clicks the real **Take over** button (the bar says "You are in control" only after the phase is `person`; the agent's next fill is refused
  `person_in_control`); 3 the person types the email and clicks Continue on the page with the real keyboard and mouse; 4 the person presses the shortcut to
  hand back ("It will look at the page again before it acts"); the agent's fill is refused `snapshot_required`, it snapshots, fills the seat and clicks Pay
  (cursor and "Clicking Pay"); 6 the person clicks **Stop** and the glow and the bar are gone.
- **cloud-style Space** (`cloud-*.png`): the worker is a headless browser behind the control plane (`workerLocation: cloud`, viewport 1000x700); the person's
  window is a headed viewer-style page that shows a scaled replica of the worker's page (1200x800 window), so the cursor position has to be mapped through the
  viewport size the control plane sends. The same six steps, except that the person finishes the step with viewer commands.

Files: `local-01-agent-filling-the-form.png`, `-02-person-took-over`, `-03-person-finished-a-step`, `-04-handed-back`, `-05-agent-clicked-pay`, `-06-stopped`,
the same for `cloud-`, `*-agent-screenshot.png` (what the agent's DevTools screenshot holds), `*-run.json` (control view and window geometry at each step),
`cloud-journey-control-views.json` (server-side trace from the earlier step).

The Xvfb screen has no window manager and no compositor, so the area outside the rounded page frame is black in the captures, and the viewer window in the
cloud run shows the "unsupported command-line flag: --no-sandbox" infobar that the harness needs. Both are artefacts of the environment.

## Results on 2026-12-19 (Linux)

| Check | Result |
| --- | --- |
| `autoninja -C out/Release chrome browser_tests cloud_chrome_unit_tests cloud_chrome_agent_control_unittests cloud_chrome_status_unittests cloud_chrome_command_bar_unittests cloud_chrome_tab_sync_unittests` | builds (`out/Release/CloudChromium`, no DCHECKs, same `linux.gn` arguments as phase 3) |
| `cloud_chrome_agent_control_unittests` | 66 of 66 pass |
| `cloud_chrome_unit_tests` | 417 of 417 pass (363 in phase 3) |
| `cloud_chrome_status_unittests` / `command_bar` / `tab_sync` | all pass |
| Browser tests, the phase 3 filter plus `AgentControlBrowserTest*`, plain `xvfb-run`, `--test-launcher-jobs=1 --test-launcher-retry-limit=0` | 244 of 245 executed pass: the 236 of phase 3 (235 pass, the only failure is the known `AppMenuModelTest.ModelHasIcons`) plus the 9 new tests, all pass. Log `/data/chromium-160/logs/bt/ac_set1c.log` |
| Browser tests, second set (account, tab sync, devtools executor, snapshot refs, native page runtime, input events, vertical tab strip) | 87 of 87 pass (`ac_set2.log`) |
| `AgentControlBrowserTest.*` alone, three runs in a row | 9 of 9 each time |
| Real-browser runs (`agent-control-view-browser.test.ts`, local and cloud-style) | 2 of 2 pass (about 21 s each; 46 and 48 checks); screenshots in `evidence/` |
| `bunx tsc -p tsconfig.json` | clean (there is no separate linter in the repository) |
| `bun test ./packages ./services ./tests ./apps` (no browser binary) | 476 pass, 144 skip (the browser and display tests), 0 fail |
| `chromium/` | `source-layout.py check` OK; `export --check` "Up to date"; fingerprint `d75427700977e2c5e6492421a499c06e490005f2d2cf2d00316e4cfb1c877bfe`; tree `135964a8a79df63b1ab79bd385402fee1c9ae867` |
| Strict apply on a clean sparse checkout of the pinned base `c939902b6daf` (`CC_SKIP_PIN=1 CC_FORK_URL=/data/chromium-160/src bash scripts/chromium/check-pinned-patch.sh`; the base commit was fetched from the local 160 checkout, nothing went over the network) | OK: no offsets, no fuzz, exact branding counts, applies twice ("Already applied"); the tree it produces is `135964a8...`, the tree of the working tree that was built |

Two honest notes. First, one `AgentControlBrowserTest` (the two-window one) crashed once in a full filter run because it waited for a frame of a background
window under load; it now waits only for the window whose pixels it reads (the fix is in the tree above; the product code did not change). The final
`CloudChromium` binary is therefore built from the same tree except for that test file. Second, `CommandBarBrowserTest.AllSpacesNeverInsertsWebContentsAcrossProfiles`
timed out once in a run that shared the machine with a layout export and a pinned-patch check, and passes alone (3 of 3) and in the two quiet full runs; treat it as
load sensitive, not as related to this step.


## Not tested on Mac (nothing here could be compiled there)

- Nothing was built for macOS. The new C++ avoids platform APIs except one place: the pre-target key handler (`AgentControlWindowController::KeyHandler`) is aura-only
  (`USE_AURA`); on Mac the shortcut goes through the FocusManager accelerator only, which a page that has focus can in principle consume first. The Cmd+Shift+. text
  and modifier are in the code but unexercised. The Mac build is only the macOS CI run.
- The glow, bar and cursor are layered views, which are the same on Mac; their look (shadow, fonts, the window corner radius) was only seen on Linux.
- `IsWatching()` uses widget visibility and the minimised state everywhere, and the aura occlusion state only where aura exists (Linux). On Mac a covered (not
  minimised) window therefore still counts as watching, so the agent may wait for a glide there (at most 450 ms per action).

## Not done and limits

- The cloud viewer is the existing `chrome://cloud-chrome-remote` viewer page: the overlay maps the cursor position onto the whole page area of the window, which is
  right for a viewer that fills the window and approximate for one with its own margins. The harness's viewer is a replica page, not the product viewer UI.
- Hooking the product viewer to the window is done by the `/viewer/session` response (status 200 with a `spaceId`); no mojom change was needed. A window that reopens
  later keeps the session of the last Space it opened.
- The native pairing path (Dex, Caddy, Postgres: `tests/integration/native-login-smoke.ts`) was not run in this step; the pairing code gained only the start and
  stop of the control view and the earlier poll after a phase change. The local run above uses the test seam instead of the pairing page; the lease gate that blocks
  the person's input to a Space the agent holds is the existing `SpaceInputEventHandler` and is not active in the seam run (it needs a paired lease), it is covered by
  the existing `SpaceInputEventHandler*` browser tests.
- Frame (iframe) clicks have no position yet; a native browser has no server-side pre-click announcement (the cursor follows the position of the action in the view).
- `packages/sdk` / `apps/cli` should show `receipt.refusal` (phase 5 owns them); a `task.create` helper that sends `name` is theirs too.
- The product gateway has no screenshot route yet, so the real-browser runs take the agent's screenshot with the same DevTools call directly.
- The fixed-token development surface (`HttpCommandEndpoint` without a product gateway) has no control view.
