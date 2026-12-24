# Standalone control-plane fixture

The outer Bun/TypeScript scaffold includes a bounded, in-memory HTTP server for
remote smoke tests. It is not a production control plane or authentication
service. Commands use a fixed Bearer token configured when the process starts.

From the repository root on the Linux host:

```sh
CLOUD_CHROME_AUTH_TOKEN='replace-with-a-local-secret' \
CLOUD_CHROME_CONTROL_HOST=127.0.0.1 \
CLOUD_CHROME_CONTROL_PORT=8787 \
bun run control-plane:serve
```

The process prints JSON containing the command and health URLs plus the
deterministic fixture identifiers. Defaults are `manual-space`, `page-1`,
`manual-user`, and `manual-team`; they can be overridden with
`CLOUD_CHROME_SPACE_ID`, `CLOUD_CHROME_PAGE_ID`, `CLOUD_CHROME_PRINCIPAL_ID`,
and `CLOUD_CHROME_TEAM_ID`.

Optional paths are `CLOUD_CHROME_CONTROL_PATH` (default `/commands`) and
`CLOUD_CHROME_HEALTH_PATH` (default `/healthz`). The health endpoint is public;
the command endpoint requires `Authorization: Bearer <token>`.

The standalone server also serves the repository-root [SKILL.md](../../SKILL.md)
at `GET /SKILL.md`. It is public and contains the current runtime, profile,
command, screenshot, stream, recording, and remote-testing instructions.

## Durable local registry

Real-Chromium mode can persist its Space registry and control metadata across
server restarts by setting `CLOUD_CHROME_STATE_PATH` to an absolute JSON file
path. This is separate from `CLOUD_CHROME_USER_DATA_ROOT`, which stores the
actual per-Space Chromium profiles. The state file contains Space/profile
references, memberships, lease fences, runtime records, Tasks, and transfers;
it does not contain Chrome cookies or profile contents. The server creates the
file and sibling lock with owner-only permissions and atomically replaces the
snapshot. The parent directory must not be group- or world-writable. Only one
server may own a state path at a time.

For each Space, the server also writes an atomic `<statePath>.tabs.json`
checkpoint after acknowledged browser commands and before graceful runtime
stop. It stores open page IDs, URLs, titles, the active page ID, and the page-ID
high-water mark. Restart restores those URLs into the Space's existing profile
and rebinds the saved page IDs. Cookie and local storage data remains in the
profile volume. Runtime generation and lease epoch advance on recovery, so old
command envelopes and live page refs stay fenced; clients must list pages and
construct fresh handles. Unsupported or privileged URLs reopen as `about:blank`
under the same page ID, without persisting their titles. The tab checkpoint
shares the state file's single-writer lock and is serialized across Spaces.

After restoring a non-empty state file, startup increments each Space's
runtime generation and lease epoch, marks every runtime stopped, and changes
active Tasks to `interrupted`. Existing Spaces and profile references remain,
but the server does not automatically open restored runtimes. Inspect the
authenticated `GET /spaces` response, then explicitly open each needed runtime
with `POST /spaces/:spaceId/runtime` and `{"action":"open"}`. That ensures
clients refresh their lease/generation values before sending commands.
Graceful server shutdown stops open runtimes and persists the stopped state.
On Linux and macOS, the CLI profile guardian stops the Chromium process group if the
control plane is killed. A replacement waits until the old profile writer
releases its lock. Recovered profiles retain browser data already flushed to
disk. Live tab handles are replaced, and recent writes can be lost.
Acknowledged tab URLs and page IDs restore from the tab checkpoint. A restored
page needs a newly listed handle with the new runtime generation.

Current Linux state files use a kernel lock and a compatible `.lock` marker.
Startup can recover a verified stale marker after a forced kill. Leave the
`.flock` file and each profile's `.cloud-chromium-writer.lock` in place so new
processes lock the same files. For a legacy stale `.lock` or a stale lock on
another platform, confirm the recorded process and its Chromium children are
gone before removing only `<state-path>.lock`. Invalid snapshots and
unverifiable markers still stop startup.

Linux recovery requires glibc (`libc.so.6`) for the state lock, util-linux
`flock` at `/usr/bin/flock` or `/bin/flock` for the profile guardian, and
readable `/proc`. Use a private local filesystem that supports advisory locks
and hard links. On macOS, the profile guardian uses the developer tools Python
at `/usr/bin/python3` for the kernel file lock and `/bin/ps` to wait for the
browser process group to exit.

Example from another machine, replacing the host and values from startup:

```sh
curl http://linux-host:8787/healthz
deadline_ms=$(( $(date +%s%3N) + 30000 ))
curl -X POST http://linux-host:8787/commands \
  -H 'Authorization: Bearer replace-with-a-local-secret' \
  -H 'Content-Type: application/json' \
  --data '{
    "protocolVersion":"v1",
    "requestId":"manual-1",
    "spaceId":"manual-space",
    "pageId":"page-1",
    "expectedEpoch":1,
    "expectedRuntimeGeneration":1,
    "method":"page.goto",
    "params":{"url":"https://example.test"},
    "deadlineMs":'"$deadline_ms"'
  }'
```

Fixture mode owns deterministic in-memory state only. It supports fixture
command receipts and graceful SIGINT/SIGTERM shutdown; it does not launch
Chromium or provide durable storage.

## Linux real Chromium mode

For a Linux smoke runtime, set `CLOUD_CHROME_RUNTIME=chromium`. The server then
launches one owned Chrome child for its initial Space and keeps Chrome's
DevTools port on loopback. With `CLOUD_CHROME_USER_DATA_ROOT` configured, the
authenticated Space API can create additional Spaces, each with its own
server-generated profile directory and Chromium child. The REST listener, not
the client, owns the executable, profile path, CDP target, and process lifetime.
`CLOUD_CHROME_WORKER_LOCATION` sets the reported location for the initial
Space and Spaces created by the owner (`local` by default, or `cloud`). Existing
Spaces recovered from the state file keep their recorded location. The OCI
worker image and hosted Debian worker set this to `cloud`.

Using a managed profile root is preferred. Bind to loopback for local tests, or
to the machine's Tailscale address for remote testing; avoid `0.0.0.0` unless
exposure on all host interfaces is intentional.

```sh
CLOUD_CHROME_RUNTIME=chromium \
CLOUD_CHROME_AUTH_TOKEN='replace-with-a-local-secret' \
CLOUD_CHROME_CONTROL_HOST="$(tailscale ip -4)" \
CLOUD_CHROME_CONTROL_PORT=8787 \
CLOUD_CHROME_CHROME_BINARY=/data/code/cloud-chromium/deps/chromium/out/Default/CloudChromium \
CLOUD_CHROME_USER_DATA_ROOT=/tmp/cloud-chrome-users \
CLOUD_CHROME_WORKER_LOCATION=local \
CLOUD_CHROME_STATE_PATH=/tmp/cloud-chrome-state/control-plane.json \
CLOUD_CHROME_PROFILE_REF=alice \
CLOUD_CHROME_PROFILE_DIRECTORY=Default \
CLOUD_CHROME_HEADLESS=true \
CLOUD_CHROME_NO_SANDBOX=true \
bun run control-plane:serve
```

The initial Chrome data directory is
`<CLOUD_CHROME_USER_DATA_ROOT>/<profile-ref>`. Every Space gets a distinct
server-selected `profileRef`; directory paths are never accepted from HTTP
clients. Profile references are restricted to safe path characters. Per-Space
directories are created/tightened to owner-only permissions, and an existing
shared user-data root is rejected rather than having its permissions changed.
A stopped Space retains
its profile directory and reuses it when reopened. For local development,
`CLOUD_CHROME_USER_DATA_DIR` can name one explicit absolute directory, but that
single-directory mode does not allow creating more Spaces. Never point two live
Chrome processes at the same directory.

CDP binds to an automatically selected loopback port for every Chrome child;
the port is discovered from that profile's `DevToolsActivePort` file. It is not
exposed to remote clients.

### Space and runtime endpoints

These routes require the same Bearer token as browser commands:

```text
GET  /spaces                         list Spaces visible to the local principal
POST /spaces                         create a stopped Space with a new profile
POST /spaces/:spaceId/runtime        {"action":"open"|"stop"}
```

`GET /spaces` and the create/open/stop responses include `spaceId`, `profileRef`,
`runtimeGeneration`, `runtimeState`, and the current lease identity (`epoch` and
lease runtime generation). They do not return filesystem paths. Opening a
Space starts its isolated Chrome process. Stopping it terminates that process,
increments the runtime generation and lease epoch, and keeps the profile data
for the next open. Use the latest lease and generation values for subsequent
commands; old command envelopes are rejected.

Example workflow (run on the Linux host or replace `127.0.0.1` with its
reachable Tailscale IP):

```sh
BASE=http://127.0.0.1:8787
TOKEN='replace-with-a-local-secret'

curl -sS "$BASE/spaces" -H "Authorization: Bearer $TOKEN"
curl -sS -X POST "$BASE/spaces" -H "Authorization: Bearer $TOKEN"
curl -sS -X POST "$BASE/spaces/space-id-from-response/runtime" \
  -H "Authorization: Bearer $TOKEN" -H 'Content-Type: application/json' \
  --data '{"action":"open"}'
```

Use the returned Space ID, lease epoch, and runtime generation in the usual
`POST /commands` or `/screenshot` envelope. Opening/stopping one Space does not
switch or close another Space's browser.

In real mode, the existing authenticated `POST /commands` route translates these
commands to the owned Chrome target:

```text
page.goto, page.click, page.fill, page.key_press, page.mouse_click,
page.evaluate, page.snapshot, page.screenshot
```

The product route (`POST /product/commands`) does not accept `page.evaluate`.
Its element refs and actions are typed commands instead, which also work on
`/commands`; each needs `pageId` and `expectedDocumentGeneration`:

```text
page.element_snapshot {max?}                          outline plus elements with refs
page.element_click    {target}
page.element_fill     {target, value, leaveField?}    fills and reads back
page.element_select   {target, value?|label?|index?}
page.element_press    {key}                           a listed key with its default action
```

`target` is `{ref}` or `{selector}` (CSS). The caller's input is validated,
bounded and passed to the worker's own script
(`packages/contracts/src/page-agent.ts`) as a data argument, in an isolated
world. `page.goto` and `pages.create` accept only `http(s)` addresses and
`about:blank` on the product route, because a `javascript:` address is a script
in the open page. A command that does nothing returns a failed receipt with `failure.reason`.
Paired native Spaces answer `unsupported_runtime`: the browser's dispatcher has
no element commands yet.

Screenshots can be downloaded as PNG bytes through `POST /screenshot` using the
same command envelope with `method: "page.screenshot"`. The command must pass
the Space lease and runtime-generation checks first.

The Linux prototype also exposes bounded capture routes:

```text
POST /stream          page.stream; multipart MJPEG response
POST /recording/start page.recording.start; MP4/WebM recording descriptor
POST /recording/stop  page.recording.stop; completed artifact descriptor
GET  /artifacts/:id   authenticated binary artifact download
```

The stream is a long-lived HTTP response, not an ordinary finite REST response;
production WebRTC/WebSocket signaling and native tab capture remain later
transport work. Recording uses the same CDP screencast frames and server-side
FFmpeg, with a 60-second maximum per recording.

### Local URL transfers (WP-08)

`ChromiumTransferCoordinator` connects `TransferService.executeAsync()` to the
already-running `ChromiumSpaceRuntimeManager`. Create a transfer with the source
snapshot returned by `ChromiumRuntime.transferSourceTab()` (its `tabGeneration`
includes same-document navigation), then call `execute(transferId, authority)`.
Authority supplies the actor, both captured lease epochs, the destination runtime
generation and a deadline. The coordinator checks both Spaces, ACLs, leases and
runtime generations again at each effect boundary, including after async work.
The standalone Chromium server also accepts authenticated `POST /transfers`.
Choose two running Spaces from `GET /spaces`. Send their IDs, lease epochs
(`sourceEpoch` and `destinationEpoch`), and generations
(`sourceRuntimeGeneration` and `destinationRuntimeGeneration`). Use
`pages.list` on the source for `sourcePageId`, `url` and
`transferGeneration` (sent as `sourceTabGeneration`). Include a unique
`transferId` (up to 128 ASCII letters, digits, underscores or hyphens) and
`deadlineMs` up to one minute in the future. For a retry,
send the same transfer ID and source snapshot. The response includes the
destination tab and the completed, partial or retryable outcome.

Only HTTP(S) URLs without embedded username/password are accepted. Each
transfer allocates one blank destination tab in the destination's existing
profile, navigates it, and waits for the committed loader and complete document
before attempting source close. Cookies, credentials and profile files are
never read or copied. A last remaining source tab is retained and reported as a
partial move. Retries reuse the transfer and destination; an allocation with a
lost CDP reply stays uncertain rather than risking a second tab. When
`CLOUD_CHROME_STATE_PATH` is set, the server checkpoints the transfer before
browser effects, including its destination tab ID before source close, and
saves the final result before reporting success. Restart replaces the runtime
generations. The old tab handles and in-progress moves cannot be resumed across
that boundary. Use authenticated `GET /transfers/:transferId` to inspect the
last recorded outcome, including after a restart.

Source generation and URL are checked immediately before issuing CDP close.
The local manager serializes control-plane operations per Space, but CDP cannot
atomically compare a browser document generation and close its target. Native
integration must supply that atomic guard for arbitrary concurrent browser/UI
navigation. This Linux adapter does not establish native or hosted acceptance.

Run the opt-in smoke with an existing executable:

```sh
CLOUD_CHROME_TEST_CHROME_BINARY=/absolute/path/to/chrome bun test ./services/control-plane/test/chromium-transfer-real.test.ts
```

A managed Chromium profile directory retains a private Space binding across
worker restarts. On first open, including the first open of an older profile,
the worker records the configured Space, team, owner and profile reference.
Subsequent opens check this binding before launching Chromium. When upgrading,
keep each existing volume mounted under its original Space configuration.

## Agent control view

While an agent works in a Space a person can watch it, take over, and hand
control back. The lease still decides who may send commands; the control view
(`packages/contracts/src/control-view.ts`, `src/control-view.ts`) adds what the
person sees and the refusals an agent needs.

Phases: `none` (no agent session), `agent`, `takeover_requested`,
`click_in_flight` (takeover requested while an agent action with an effect was
still running), `person`, `handed_back` (the agent must look at the page again).
`POST /product/control/view` `{ spaceId, sinceSequence?, waitMs? }` returns
`{ controlView, watched }` and long-polls up to 25 s for a change. A window that
manages the Space may also send `watching`, `reducedMotion` and
`presentedActionId`; while no window watches (hidden, covered, not reporting for
6 s) or the window asks for reduced motion, an agent click never waits for the
cursor. `POST /product/control` accepts `takeover`, `handback` (to the agent that
was taken over from) and `stop` besides `delegate`; each answers with the lease and the
view. A takeover answers `202 { status: "pending" }` while an action is still
running; the browser repeats the same request until it answers 200.
`POST /product/native-spaces/pending` and `GET /product/spaces` carry the phase
as additive fields. A refused agent action returns its usual `errorCode` and a
`refusal` with the reason; refusals are not remembered, so the same request id
works once the agent may act again.

