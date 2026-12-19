# 05 MCP server (Phase 5)

`bun apps/cli/src/entry.ts mcp` is a stdio MCP server (official
`@modelcontextprotocol/sdk` 1.32, zod 4) over the existing SDK and the CLI's
current sign-in. User docs, with Claude Code / Codex / Cursor snippets, are in
`apps/cli/docs/mcp.md` and the section in `apps/cli/README.md`.

## Design

Layers, all under `apps/cli/src/mcp/`:

- `run.ts` parses flags and env, builds the server, handles stdio, refreshes the
  credential per request (30 s cache), and routes hand-back questions through
  MCP elicitation. Setup errors exit with code 2 and a stderr message; stdout
  carries only MCP traffic.
- `server.ts` registers 19 tools with zod schemas and descriptions, and turns
  every thrown error into an MCP tool error.
- `session.ts` (`McpSession`) holds tasks, pages, refs and control state. One
  mutex per task serializes actions; every call runs under a deadline.
- `control-plane.ts` covers what the SDK does not: listing/creating Spaces,
  opening a runtime and fetching screenshots, for both the operator
  (`/commands`) and product (`/product/commands`) routes.
- `page-agent.ts`, `bridge.ts`, `snapshot.ts` implement refs and page helpers.
- `errors.ts` is the error vocabulary (`[CODE] message` + `Next step:`).
- `apps/cli/src/connection.ts` is the endpoint/credential code moved out of
  `entry.ts` unchanged.

SDK changes (all additive):

- `CommandDispatchOptions.timeoutMs`, passed through the page, task and space
  handles, so a tool deadline reaches the HTTP request.
- Phase 4 follow-up: the HTTP transport keeps `Receipt.refusal` (typed from
  `packages/contracts`, validated, dropped if malformed); `ReceiptFailureException`
  (a `ContractErrorException` with `.refusal`) is what `attachTask`,
  `browserEvents().replay` and `decodeInlineDownload` throw; `SpaceHandle.createTask({ name })`
  sends the Task name; `CommandDispatchOptions.actionLabel` is sent by click, fill and
  their frame variants as `params.presentation.targetName` (the server builds
  "Clicking Pay"; at most 60 characters, control characters removed); and
  `ControlViewClient` / `controlViewUrl` read `POST /product/control/view`. That route
  exists on the product gateway only: the operator endpoint has no control view,
  so the client reports `supported: false` there.

### How refs work without touching services/ or contracts/

The runtime has no `ref:` selectors and `page.evaluate` returns no value. So the
server injects a self-contained "page agent" with `page.evaluate`. It keeps a
registry of elements (WeakMap/WeakRef, ids per document, nonce) and console and
network hooks. To return data it writes deflated base64 chunks into transient
`role=note` nodes in an offscreen group, which the next `page.snapshot` returns
as accessibility nodes; `bridge.ts` decodes and removes them. To act on an
element it sets a short-lived `data-cc-t` attribute and uses the SDK's real
`click`/`fill` with the matching CSS selector, so the runtime's own input path is
what runs. AX interactive nodes are matched to elements by role, name and
ordinal, and a group gets refs only when the counts agree.

Failures are diagnosed over the same bridge (not found, gone, changed,
ambiguous, not visible, disabled, obscured, not editable, not a select, option
missing, invalid selector) and surface as precise `TARGET_*` / `REF_*` codes.

### The three Executor Browse bugs

- Issue 19 (refs unusable for click/type): refs resolve to elements and drive the
  real click/fill path; stale refs fail loudly instead of hitting another node.
- Issue 15 (labels missing): snapshots keep label text in field names, including
  `for=`, wrapping labels and `aria-labelledby`.
- Issue 14 (no change event): `type` leaves the field (blur) by default so
  `change` fires; `select_option` fires input and change.

Tests for them are in `tests/integration/mcp-executor-browse-issues.test.ts` and
run on a real browser page.

### Takeover and the control view (phase 4)

`request_takeover` flips local control to the person immediately, then calls
`task.interrupt` so the server also pauses, and reports the lease phase.
While a takeover the agent asked for is under way all page tools, snapshot and
screenshot included, fail with `TAKEOVER_ACTIVE`. `resume_control` needs the
person's confirmation through elicitation (`HANDBACK_REQUIRES_PERSON`
otherwise) unless `--allow-agent-resume` /
`CLOUD_CHROME_MCP_ALLOW_AGENT_RESUME=1`; if the control view says the person
pressed Hand back in the browser, that is the confirmation, and while the person
still has control it fails with `PERSON_IN_CONTROL`. Resuming calls
`task.resume` and drops all snapshots and refs.

The server maps `Receipt.refusal.reason` to tool errors (`errors.ts`
`refusalError`): `person_in_control` to `PERSON_IN_CONTROL`, `takeover_pending`
to `TAKEOVER_PENDING`, `snapshot_required` to `SNAPSHOT_REQUIRED` (with
`currentEpoch` in `structuredContent.error` and a "Next step" that says to call
`page_snapshot`). The receipt's `errorCode` stays `LEASE_STALE`, which
older code already handled; a `LEASE_STALE` without a refusal (the epoch moved
and no action was admitted yet, for example `task.get` after a hand back) is
explained by reading the control view (`ControlPlane.controlView`, product
endpoint) or, without one, the Space listing (`McpSession.reconcile`):

- person or takeover phase: `PERSON_IN_CONTROL` / `TAKEOVER_PENDING`;
- hand back (phase `handed_back`, or, without a control view, an epoch that moved
  while the task is not paused): the session adopts the new epoch (task, space and
  page handles are rebuilt) and raises `SNAPSHOT_REQUIRED`;
- a task the control plane paused with a moved epoch, without a view: a takeover.

After a hand back the session sets `snapshotRequired` on the task. Every page tool
except `page_snapshot` is then refused locally with `SNAPSHOT_REQUIRED` (no
request is sent). `page_snapshot` first sends a plain `page.snapshot` (the one
command the control plane accepts, because the helper script's `page.evaluate` is
refused until a look has happened), clears the flag, then reads the page as
before. If the task has no open page of its own it still looks at the Space's
active page, so `page_open` is allowed afterwards (nothing wedges). `task_create`
after a hand back takes the epoch from the refusal and looks at an open page
by itself (a new task has seen nothing that could be stale). `task_stop`,
`request_takeover` and `resume_control` retry once with the new epoch.

Task name and action labels: `task_create` takes `name`, shown in the browser's
bar. Click and type pass the element's accessible name (from the ref's snapshot
entry) as `actionLabel`; a CSS selector gives no label rather than a guess.
The label is never the typed text: a name that contains the field's snapshot
value or any text this task typed (case and spacing ignored) is dropped, not
trimmed, because a page can echo typed text into the field's own name
(`aria-labelledby`, a span inside a wrapping label). The snapshot cuts long names
and values, so for a long text any 24 characters of it in the name, or a name
that ends in the start of it, count as the text (`echoes` in `session.ts`). Click positions are computed by the control
plane (the worker's `targetResolved`, or the native browser's reported target),
so the MCP sends none except the `x`/`y` of a coordinate click.

### Timeouts

Default 20 s per tool (`CLOUD_CHROME_MCP_ACTION_TIMEOUT_MS`), navigation 2.25x,
waits at most 55 s. A hung endpoint gives `TOOL_TIMEOUT`, not a hang.

## Tools

task_create (optional `name`), task_list, task_stop, page_open, page_list, page_close,
page_navigate, page_snapshot, click, type, select_option, press_key, wait_for,
screenshot, page_errors, dialog, request_takeover, resume_control, control_status.

## Running the tests

```sh
bun run typecheck
bun run test:mcp          # unit + in-memory + stdio + issue + review-defect tests, real browser
bun test ./apps ./packages ./services ./tests   # everything (what CI runs)
```

`test:mcp` defaults `CLOUD_CHROME_TEST_CHROME_BINARY` to
`deps/chromium/out/WP07-R1-Coherent/CloudChromium`. Without a binary the
real-page tests skip and the rest still run.

- `apps/cli/test/mcp/`: unit tests (labels, ref matching, bridge, errors) and
  session tests against an in-process fake control plane, including the MCP
  surface through an in-memory transport.
- `tests/integration/mcp-stdio.test.ts`: spawns the server as a child process
  over stdio against the local standalone control plane. Real-browser cases
  complete a form on a local page, take over partway (the person acts through
  the SDK, then hands back), and check precise errors, waits, keys, navigation
  and `page_errors`. Browser-free cases cover setup errors, lifecycle, takeover
  pausing, `--allow-agent-resume`, a hung endpoint and an unreachable/401
  endpoint.
- `tests/integration/mcp-executor-browse-issues.test.ts`: the three bugs.
- `tests/integration/mcp-dialogs-ownership-navigation.test.ts`: the review defects
  below, on a real page.
- Fixtures: `tests/fixtures/mcp-site.ts`, `tests/fixtures/mcp-harness.ts`.

There is no lint script or config in the repo; typecheck is the static check.

## Review fixes (2026-12-19)

The review found three real defects; each has tests that fail without the fix
(fake-plane tests in `apps/cli/test/mcp/session.test.ts`, real-page tests in
`tests/integration/mcp-dialogs-ownership-navigation.test.ts`).

1. **JavaScript dialogs.** `dialog` tool (accept/dismiss, `promptText`) over
   `page.dialog.accept` / `page.dialog.dismiss`. The session reads the Space's
   `browser.events.read` log (`dialog.opened`/`dialog.closed`, also `popup.opened`)
   before every action and every 250 ms while one runs, so an action that opens a
   dialog fails with `DIALOG_OPEN` within a fraction of a second (message and text of
   the dialog, `Next step: dialog`) instead of a 15 s `DEADLINE_EXCEEDED`. A page
   with an open dialog is refused before any command is sent (the browser cannot
   even list pages behind one, so `page_list` reports it too). Where events are not
   available (no Chromium runtime), a `TOOL_TIMEOUT`/`DEADLINE_EXCEEDED` names a
   blocking dialog as the likely cause. The old advice to raise `timeoutMs` is gone.
2. **Two sessions on one Space.** A task acts only on pages it opened, plus popups
   those pages opened (from `popup.opened`) and pages it adopted with `adopt: true`
   on a page tool. Anything else is `PAGE_NOT_OWNED` (the page must still exist,
   otherwise `UNKNOWN_PAGE`). `page_list` still lists every tab with `ownedByTask`.
   In the page, everything is namespaced by a per-task id: the element registry,
   log, key probe, the bridge box (`cc-bridge-<ns>`) and the mark attribute
   (`data-cc-<ns>`); a snapshot drops other tasks' bridge boxes. Adoption is local:
   the page is not bound to the task on the server, so `task_stop` does not close it.
3. **Navigation during an action.** `type` reads the field back (`verify`) before
   pressing Enter or leaving the field and fails with `NAVIGATED` (the page moved
   to another document, found from `REF_STALE` or the document generation) or
   `VALUE_NOT_APPLIED` (the field holds something else; the message says what).
   Refs are checked against the page's live document generation before use, so a
   ref from before any navigation (a click, Enter, a script) is `REF_STALE`;
   `diagnose()` now passes `REF_STALE` through (it used to turn into
   `INVALID_ARGUMENT` when the page moved between the failure and the question
   about it, e.g. a slow navigation started by a click). Enter that navigates is no
   longer an error in `press_key` / `type submit`; both report `navigated`.
4. **Page globals.** The page script no longer wraps `console`, `fetch` or XHR when
   it is first run. `page_errors` installs the wrappers on its first call for a
   document (`startedNow` says so, and the docs say errors are collected from
   then on); `wait_for` with `networkIdle` installs only the fetch/XHR in-flight
   counter on its first use. The wrappers are installed once per page and fan out
   to every task that asked.

## Not covered / known gaps

- The product gateway allows neither `page.evaluate` nor `page.screenshot`. On
  `/product/commands`, snapshots come without refs and ref/selector actions,
  `select_option`, key defaults, `page_errors` and `screenshot` return
  `UNSUPPORTED_ENDPOINT` with an explanation. They work on the operator endpoint.
  This is tested against the fake plane only, not a real product gateway.
- Snapshots are capped by the runtime at 200 nodes / depth 12, and ref data
  shares that budget.
- Console and network errors are captured only from the first `page_errors` call
  on a document (see "Review fixes").
- A navigation that has not committed yet cannot be seen, so `type` can still
  report success for a field of a page about to be replaced.
- Shadow DOM and cross-origin frames are partly covered; no append-typing mode.
- Takeover relies on elicitation or the flag; the browser UI side (Phase 4) is
  not wired. No launcher/boat integration was exercised, nothing remote was
  contacted.
- No real MCP client (Claude Code, Codex, Cursor) was run; the config snippets
  follow their documented formats but were not tried.

## Recommended follow-ups

1. Return the value from `page.evaluate` in the runtime and allow it, and
   `page.screenshot`, through the product gateway. This removes the data bridge
   and the product limits.
2. Support `ref:` selectors natively in the runtime and add label text and
   state to `page.snapshot` nodes.
3. Report takeover state from the browser UI into `task.interrupt` / `task.resume`
   so elicitation is not the only confirmation path.

## Review of the fixes (2026-12-19, second pass)

Checked by an independent reviewer; no source files changed.

- `bun run typecheck` clean; `bun run test:mcp` 65 pass, 0 fail.
- Full suite: one `bun test ./apps ./packages ./services ./tests` run now takes
  longer than 10 minutes on this machine (services ~284 s + tests ~334 s), so it was
  run as four parallel directory runs: apps 43 pass/1 skip, packages 197/85,
  services 223/1, tests 61/5. That is 524 pass, 92 skip, 0 fail.
- First-hand on the real browser (scratch scripts, not committed): an alert gives
  `DIALOG_OPEN` in ~0.26 s and `dialog` answers it; a second session (in-process
  and as two stdio MCP processes) gets `PAGE_NOT_OWNED` for snapshot, click, type,
  navigate, close and dialog on the first session's page; an input that navigates
  on focus gives `NAVIGATED` for ref, selector and `submit`; reusing refs after a
  navigating click gives `REF_STALE`. Stdout of a raw stdio session holds only
  JSON-RPC lines. A dialog on any page blocks `listPages` and snapshots of other
  pages for the whole Space (confirmed directly with the SDK), which is why a
  dialog on another task's page also returns `DIALOG_OPEN`.
- With the fixes disabled in a scratch copy, the same script showed the original
  defects: `DEADLINE_EXCEEDED` after an alert, the second session snapshotting,
  typing into and navigating the first session's page, and `type` reporting
  success for the navigate-on-focus input.
- Disabling one fix at a time in that copy makes the tests fail: browser events
  off (3 real-page + 5 fake-plane tests), dialog tool removed, auto-adopt, shared
  namespace, shared bridge id, read-back off, diagnose pass-through off, and eager
  hooks. The exception is the generation check in `locate()`. Without it the
  tests still pass, because the runtime's `expectedDocumentGeneration` and
  `diagnose()` already return `REF_STALE`. It is an extra safeguard with no test
  of its own.

## Fixed on the way (found by the phase 4 end-to-end tests)

- Against the real product gateway `page_open` failed: the gateway answers a command it
  does not allow with a bare HTTP 400 (no message), and the "page.evaluate is not
  allowed" detection looked for the message. A 400 on the product endpoint to the
  helper script now means that.
- The first `page_open` on a fresh browser returned while the page was still the
  initial about:blank (the wait for `readyState` ran in the old document), so the
  next snapshot was empty (flaky `mcp-executor-browse-issues` and
  `mcp-dialogs-ownership-navigation` tests). The wait now also requires the document not
  to be about:blank unless the URL is.

## Phase 4 follow-up: tests

| Test | What it proves |
| --- | --- |
| `packages/sdk/test/control-view.test.ts` | refusal parsing and exceptions, task name, action label on click/fill (never the value), `ControlViewClient` |
| `apps/cli/test/mcp/control-view.test.ts` (fake plane running the real state machine) | the three refusals, the snapshot gate with the epoch, the first call being `page_snapshot`, repeated takeover/hand back cycles, no-page task, new task after hand back, operator fallback, status and takeover phase, MCP surface |
| `tests/integration/mcp-control-view.test.ts` | stdio against the fake plane over HTTP; with `CLOUD_CHROME_TEST_CHROME_BINARY`: stdio MCP against the real product gateway and Chromium 160 (agent fills, person takes over and acts, hand back, `SNAPSHOT_REQUIRED`, snapshot, agent pays), real control view with task name and "Clicking Pay", the operator endpoint with real refs and typing, `presentation.targetName` equal to the accessible name and never the typed text |

Limit found: the product gateway has no `page.evaluate`, so over `/product/commands` the
MCP tools that need refs cannot run; the product-gateway end-to-end test therefore
clicks at fixed coordinates and uses the plain outline. `bun run test:mcp` (root
`package.json`, not edited here) does not list `tests/integration/mcp-control-view.test.ts`;
run it directly.
