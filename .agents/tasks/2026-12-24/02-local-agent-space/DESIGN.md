# Local agent connection: an agent works in a new Space of the running browser

Status: design, 2026-12-24. Nothing here is built yet. Claims about existing code come from reading it; none was confirmed by a build or a browser run.

Paths under `chrome/`, `net/`, `ui/` are in `/data/chromium-160/src`. Paths under `apps/`, `packages/`, `tests/`, `services/` are in this repo. `cc/` is short for `chrome/browser/cloud_chrome/`.

## 0. Summary

- The browser serves HTTP/1.1 on a Unix socket, off by default. It speaks a small part of the existing **product** routes, so the MCP client keeps its command code.
- The MCP server opens a **session** with one request that stays open for as long as the agent runs. Closing it ends the session.
- One session gets one new Space (a new window, swapped in place), in a new hidden throwaway profile.
- Commands run through the existing `NativePageRuntime`, fenced by the existing `SpaceControlLeaseRegistry`.
- Take over, Hand back and Stop reuse the existing agent control bar, with a local backend in place of the control plane.
- Opening a page, reading it and waiting for text work. Clicking, typing and screenshots are refused.

```
agent -> MCP server (Node or Bun) -> Unix socket -> LocalAgentServer (IO thread)
      -> LocalAgentService (UI thread) -> NativePageRuntime -> agent Space
```

**Section 2 is the contract between the two implementers.** Neither side changes it alone. The MCP side builds against a fake server that follows section 2; the browser side tests with raw HTTP that follows section 2.

## 1. Transport

HTTP/1.1 over a Unix domain stream socket. No TCP port, on any platform.

- Browser: `net::HttpServer` (`net/server/http_server.h`) over `net::UnixDomainServerSocket` (`net/socket/unix_domain_server_socket_posix.h`), on its own `base::Thread` with an IO message pump, as `DevToolsHttpHandler` does. Work is posted to the UI thread.
- Linux and macOS. On Windows none of this is compiled and the setting is hidden.

### 1.1 Where the socket is

Socket name: `agent-<id>.sock`, where `<id>` is the first 12 lowercase hex characters of SHA-256 of the absolute user data directory path. Each running browser has its own user data directory, so each has its own socket.

The browser uses the first directory whose parent is usable:

| Platform | Candidates, in order |
|---|---|
| Linux | `$XDG_RUNTIME_DIR/cloudchromium`; `/run/user/<uid>/cloudchromium`; `/tmp/cloudchromium-<uid>` |
| macOS | `<DARWIN_USER_TEMP_DIR>/cloudchromium` (from `confstr(_CS_DARWIN_USER_TEMP_DIR)`) |

- For the two runtime candidates, the parent must be an absolute path, a real directory, owned by the effective uid and with no group or other access. `/tmp` is accepted as it is.
- Our own directory is created 0700. If it exists, `lstat` must show a real directory (not a link), owned by the effective uid, mode 0700. Otherwise that candidate is refused; permissions are never repaired silently.
- The socket is 0600: `chmod` straight after bind. The 0700 directory covers the moment in between.
- The full path must fit `sun_path` with its terminating NUL: 108 bytes on Linux, 104 on macOS. A longer candidate is skipped. If none is left, the service does not start and Settings says so.

### 1.2 Stale sockets

`UnixDomainServerSocket` does not remove an old file. Before binding:

1. `lstat` the path. Absent: bind. Not a socket, or not ours: do not start.
2. Connect to it. `ECONNREFUSED` means the owner crashed: unlink and bind.
3. If the connection succeeds, something is live there: do not start, do not unlink.

The profile singleton already stops two browsers from sharing one user data directory, so case 3 should not happen. On shutdown, unlink only if the inode is still the one we created.

### 1.3 Who can connect

- `AuthCallback` accepts only a peer whose uid equals the browser's effective uid. Root is refused too.
- The client checks the other way round: the directory and the socket must be owned by its own uid, and the directory must be 0700.
- Web pages: no web API can open a Unix socket, and there is no TCP port to reach. As a second layer the server answers 403 to any request that has an `Origin` header or any `Sec-Fetch-*` header, or whose `Host` is not exactly `localhost`. WebSocket upgrades are closed. No CORS header is ever sent.
- **Limit, stated in Settings:** any program running under the user's account can use the connection while it is on. The uid check cannot tell programs apart.

### 1.4 How the client finds the browser

1. Scan every candidate directory that exists. On Linux scan all three, because an agent's environment may lack `XDG_RUNTIME_DIR`. On macOS use `os.tmpdir()`, then `getconf DARWIN_USER_TEMP_DIR`.
2. For each `agent-<12 hex>.sock` that passes the owner checks, call `GET /local/v1/info` with a 2 s timeout. Ignore sockets that refuse. The client never deletes a socket.
3. One live browser: use it. None: `BROWSER_UNREACHABLE`. Several: use the one named by `--browser <id>` or `CLOUD_CHROME_LOCAL_BROWSER`; otherwise fail with `BROWSER_AMBIGUOUS` and list each id with its user data directory. Never guess.

## 2. Wire protocol, version 1

### 2.1 General rules

- JSON, UTF-8. Every POST has `content-type: application/json`, otherwise 415.
- `Host: localhost`. The client's command URL is `http://localhost/product/commands`, which makes `ControlPlane.product` true (`apps/cli/src/mcp/control-plane.ts`).
- Every route except the two `/local/v1/` ones needs `authorization: Bearer <token>`. Unknown or ended token: 401.
- Every response has `cache-control: no-store`.
- Errors outside a command receipt:

```json
{"error":{"code":"SPACES_OFF","message":"Spaces are turned off."}}
```

| HTTP | code | When |
|---|---|---|
| 400 | `INVALID_ARGUMENT` | Bad JSON, a missing field, a wrong type |
| 401 | `SESSION_ENDED` | Unknown or ended token |
| 403 | `NOT_AUTHORIZED` | Forbidden header, wrong Host, or another session's Space |
| 404 | `NOT_FOUND` | Unknown route |
| 405 | `METHOD_NOT_ALLOWED` | |
| 409 | `SPACES_OFF` | Spaces are off, so no Space can open |
| 409 | `ONBOARDING_OPEN` | The welcome guide is open |
| 409 | `NO_WINDOW` | No normal browser window is open |
| 409 | `SHARED_PROFILE_MISSING` | The chosen profile no longer exists or cannot load |
| 409 | `SPACE_EXISTS` | This session already has a Space |
| 413 | `TOO_LARGE` | Body over the limit |
| 415 | `INVALID_ARGUMENT` | Wrong content type |
| 426 | `UNSUPPORTED_PROTOCOL` | The client asked for another protocol version |
| 429 | `TOO_MANY` | Session, connection or page limit |
| 500 | `INTERNAL` | Anything else, such as a Space that failed to open |

### 2.2 `GET /local/v1/info` (no token)

```json
{"service":"cloudchromium-local-agent","protocolVersions":[1],
 "browserId":"3fa91c0b77de","browserVersion":"160.0.8195.45",
 "userDataDir":"/home/sam/.config/cloudchromium"}
```

### 2.3 `POST /local/v1/session` (no token)

Request. `clientName` is 1 to 80 characters and shown to the user as given by the program, so it is a label and not proof of identity.

```json
{"protocolVersion":1,"clientName":"Claude Code","clientPid":4242}
```

Response: 200, `content-type: application/x-ndjson`, `transfer-encoding: chunked`, sent with `HttpServer::SendRaw`. **The response stays open for the life of the session.** One JSON object per line:

```json
{"type":"session","protocolVersion":1,"sessionId":"s-5b0c","token":"<43 base64url characters>","browserId":"3fa91c0b77de"}
{"type":"ping"}
{"type":"ended","reason":"stopped_by_user"}
```

- `session` is always the first line. `ping` comes every 15 s. `ended` is the last line; the server then ends the chunked body and closes.
- `reason`: `stopped_by_user`, `space_closed`, `task_finished`, `disabled`, `sharing_changed`, `browser_quit`.
- A stream that closes without `ended` is a lost connection (the browser crashed).
- The client ignores line types and fields that it does not know.
- When the client closes the connection, the server ends the session at once.
- A session on its own opens no window.
- The token is 32 random bytes from `crypto::RandBytes`. It is never logged, stored or shown.

### 2.4 `GET /product/spaces`

Returns an array with this session's Space only: `[]` or one item. The agent never sees the user's other Spaces.

```json
[{"spaceId":"window-6b1f...","runtimeState":"running","runtimeGeneration":1,
  "lease":{"holder":"agent","epoch":1,"runtimeGeneration":1}}]
```

`holder` is `agent` or `human`. `spaceId` is the local registry id.

### 2.5 `POST /product/spaces/create`

Body `{}`. Creates the profile, the window, the binding and the lease, then answers with one object of the shape in 2.4. Any other body field is rejected with 400, so an agent cannot name a profile. Timeout 30 s; on timeout or failure everything already created is closed.

### 2.6 `POST /product/runtime`

Body `{"spaceId":"...","action":"open"}`. Answers with the object in 2.4. The Space is always already running. Another action is 400.

### 2.7 `POST /product/control/view`

Request `{"spaceId":"...","sinceSequence":3,"waitMs":20000}`; the last two are optional. If `sinceSequence` equals the current sequence, hold the answer until a change or `waitMs` (at most 25000). At most 2 held calls per session; a third answers at once.

```json
{"controlView":{"spaceId":"window-6b1f...","phase":"agent","sequence":3,"leaseEpoch":1,
  "runtimeGeneration":1,"agentPrincipalId":"local-agent:s-5b0c","taskId":"task-1",
  "taskName":"Read Hacker News","inFlight":0,"clickWasInFlight":false,
  "snapshotRequired":false,"pausedTaskIds":[],"updatedAtMs":1798070400000},
 "watched":true}
```

Phases used locally: `none`, `agent`, `person`, `handed_back`. The types are in `packages/contracts/src/control-view.ts`.

### 2.8 `POST /product/commands`

The body is a normal `CommandEnvelope`, the answer a normal `Receipt` (`packages/contracts/src/receipt.ts`). A command that was understood always gets HTTP 200 with a receipt, also when it failed.

```json
{"protocolVersion":"v1","requestId":"r-17","spaceId":"window-6b1f...","taskId":"task-1",
 "pageId":"native-...","expectedEpoch":1,"expectedRuntimeGeneration":1,
 "expectedDocumentGeneration":2,"method":"page.goto",
 "params":{"url":"https://news.ycombinator.com/"},"deadlineMs":1798070440000}
```

```json
{"requestId":"r-17","status":"applied","runtimeGeneration":1,
 "result":{"pageId":"native-...","url":"https://news.ycombinator.com/","documentGeneration":3}}
```

The result of `page.goto` is the page summary itself, not `{page}`; the example is shortened. That is what `NativePageRuntime::OnGoto` returns today. The MCP side does not need it; it calls `pages.list` for the new state.

| Method | params | result | Handled by |
|---|---|---|---|
| `task.create` | `{name?}` | `{task}` | service |
| `task.get` | `{}` | `{task}` | service |
| `task.list` | `{}` | `{tasks}` | service |
| `task.interrupt` | `{}` | `{task}` | service, same as Take over |
| `task.resume` | `{}` | - | refused: only the person can hand back |
| `task.finish`, `task.cancel` | `{}` | `{task,closedPageIds:[],retainedTaskPageIds:[...]}` | service |
| `pages.list` | `{}` | `{pages}` | runtime, then filtered (section 6) |
| `pages.create` | `{url}` | `{page}` | service plus runtime |
| `page.goto` | `{url}` | page summary | runtime |
| `page.close` | `{}` | `{}` | service |
| `page.snapshot` | `{}` | `{page,snapshot}` | runtime |
| `page.wait_for` | `{condition:"text:...",timeoutMs}` | `{matched,text,page}` | runtime |
| `page.element_snapshot` | any | - | `failed`, `INVALID_ARGUMENT`, `failure.reason:"unsupported_runtime"` |
| anything else | any | - | `failed`, `INVALID_ARGUMENT` |

`page.element_snapshot` answers that way because `session.ts` then already falls back to a plain `page.snapshot` with no refs.

Task ids carry the session's random part (`task-<8 hex>-<n>`), so an id of an ended session never names a task of a new one.

Task shape: `{"id":"task-5b0c1a2f-1","spaceId":"...","createdBy":"local-agent:s-5b0c","state":"active","pages":{},"name":"Read Hacker News"}`. The name is cleaned with `SanitizeDisplayText` (`cc/agent_control/control_view.h`) and cut to 80 characters.

Snapshot shape. **The browser sends nodes in reading order with a depth**, so `formatSnapshot` works unchanged:

```json
{"page":{"pageId":"native-...","spaceId":"window-6b1f...","runtimeGeneration":1,"documentGeneration":3,
         "url":"https://news.ycombinator.com/","title":"Hacker News","active":true,"lifecycleState":"open"},
 "snapshot":{"truncated":false,"nodes":[
   {"role":"rootWebArea","name":"Hacker News","depth":0},
   {"role":"link","name":"Example story","depth":5}]}}
```

Extra runtime fields (`ref`, `childIds`, `rootId`) may be present; the client ignores them.

`pages.create` returns once the tab exists; the client polls `pages.list` for the address, as it does today. The first call reuses the Space's untouched first tab. Later calls add a tab inside the agent window with `TabListInterface::OpenTab(url, kNoTabIndex, /*foreground=*/true)` and never activate or show the window. The first tab's New Tab Page load is stopped first.

Until the address has committed, the tab is listed as `about:blank` with `loading:true`; this holds for the whole load, however long. If the load ends without a page (a download, a 204), the service loads `about:blank` there and the tab is listed without `loading`. `page.snapshot` of a tab that has nothing committed yet answers `DEADLINE_EXCEEDED`.

`page.snapshot` is not held to `expectedDocumentGeneration`: there are no refs to protect, and a page that changes its address while it loads would never be read.

#### Command errors

Only contract codes may appear, because the SDK rejects others.

| Case | Receipt |
|---|---|
| Person in control | `failed`, `LEASE_STALE`, `refusal.reason:"person_in_control"`, `retryable:false`, `currentEpoch` |
| Handed back, no look yet | `failed`, `LEASE_STALE`, `refusal.reason:"snapshot_required"`, `retryable:true`, `currentEpoch` |
| Command cut short by Take over | as "person in control" |
| Old epoch | `LEASE_STALE` with no refusal |
| Old document, or page gone | `REF_STALE` |
| Address not allowed | `INVALID_ARGUMENT` |
| Deadline passed | `DEADLINE_EXCEEDED` |
| Navigation did not commit, or became a download | `unknown`, `OUTCOME_UNKNOWN` |
| Repeated `requestId` with the same body | The first receipt again (last 64 are kept), except for `pages.list`, `page.snapshot` and `page.wait_for`, which run again; with another body, `INVALID_ARGUMENT` |

A refusal always has `reason`, `message`, `retryable` and `nextStep`. In phase `handed_back` only `pages.list`, `page.snapshot`, `task.interrupt` and the `task.*` reads and ends are allowed. An applied `page.snapshot` clears the phase to `agent`. In phase `person` only `task.get`, `task.list`, `task.finish` and `task.cancel` are allowed. This mirrors `admitAgentAction` in the control plane.

### 2.9 Limits

| Limit | Value |
|---|---|
| Live sessions | 4 |
| Connections per browser | 32 |
| Request body / header block | 64 KiB / 16 KiB |
| Time to send a complete request | 10 s |
| Commands running per session | 1; up to 8 wait in order, then 429 |
| Command deadline | 120 s from now (`NativePageRuntime`). The service also times the running command itself: a renderer showing a dialog or looping never answers, so 0.5 s after the deadline the runtime is replaced, the command answers `DEADLINE_EXCEEDED` and the next one runs |
| Tabs per agent Space | 20 |
| Active tasks per session | 8 |
| Snapshot nodes | 2048, then cut with `truncated:true` |
| Name or value of one node | 2,000 characters, then cut |
| Response size | 8 MiB |

`HttpServer` starts with a 1 MiB send buffer (`net/server/http_connection.h`), so call `SetSendBufferSize(8 MiB)` for each connection. A slow reader over that limit is closed.

If the connection of a command closes early, the command keeps running until its deadline and the answer is dropped.

### 2.10 Versions

`/local/v1/` and `protocolVersion` cover the whole protocol. New optional fields and new line types are allowed in version 1. Anything else needs version 2, which the browser lists in `protocolVersions`. No common version: the client stops with `BROWSER_VERSION`.

## 3. Life cycle

| Event | What happens |
|---|---|
| Turned on in Settings | Socket opens at once, no restart. If it cannot open, Settings shows why and the switch stays on, retried at next start. |
| Turned off | Reason `disabled`: every session ends, leases are cleared, listener and connections close, socket is removed. |
| Browser start | The service starts only if the setting is on, from `GlobalFeatures::PreMainMessageLoopRun()`. |
| Browser quit | Reason `browser_quit`; same clean-up, before `space_browser_service_` is reset in `GlobalFeatures::PostMainMessageLoopRun()`. |
| Agent disconnects | Session ends. |
| Last active task finishes or is cancelled | The receipt is sent, then the session ends with `task_finished`. |
| User presses Stop | Session ends with `stopped_by_user`. |
| User closes the agent Space | Session ends with `space_closed`. |
| User closes one tab of it | Nothing special; that page id becomes stale. |
| Browser crash | Stream drops. Section 1.2 clears the socket at next start. |

**"Session ends" always means:** cancel its commands, clear the lease and binding, set phase `none` (the bar and glow go away), drop the token, send `ended`, close the stream. **The Space stays open as an ordinary Space** so that the user can read the result.

**The last user window closes.** Without a rule, `SpaceWindowSwitcher::OnBrowserClosed` would reveal the agent Space and the browser would not quit. So when no window is left except Spaces of sessions in phase `agent` or `handed_back`, those sessions end and their Spaces close. A Space that the person holds, or whose session has ended, counts as the user's own window and stays.

**Restart.** A Space in the agent's own profile never comes back: the profile is ephemeral and is deleted. A Space in the shared profile comes back, if the user restores windows, as an ordinary Space with no lease, no marking and no link to the agent. No binding, lease or token is ever written to disk.

## 4. Profile and focus

### 4.1 Default: its own empty profile

- For each session: `ProfileManager::CreateMultiProfileAsync(u"Agent", 0, /*is_hidden=*/true, ...)`. That sets the *ephemeral* and *omitted* attributes before the profile is created.
- Omitted profiles are already skipped by the profile menu and picker. An ephemeral profile is deleted when its last window closes, and by `CleanUpEphemeralProfiles` at the next start after a crash. So **cookies, history and site data are gone when the Space closes.**
- Two agents never share a profile.
- Downloads are blocked: set `policy::policy_prefs::kDownloadRestrictions` to `ALL_FILES` in the new profile before the window opens.
- Spaces must be on: `CreateSpace` returns null unless `IsSpaceLayoutEnabled(profile)`. That is a profile preference, on by default (`prefs/browser_prefs.cc:2184`), so a new profile has it. If the user turned Spaces off in the profile of the visible window, answer `SPACES_OFF`.
- No onboarding: `OnboardingWindow::MaybeHoldBrowserLaunch` runs only for startup launches. A test pins this.

Three places need a small fix, because they do not look at the omitted attribute:

| File | Fix |
|---|---|
| `ui/views/cloud_chrome/space_overview_view.cc`, `GetProfilePaths()` | Skip omitted profiles as a place to put new Spaces. The open agent Space itself stays listed. |
| `cc/sync/cloud_tab_sync_service.cc`, `IsPublishableProfile` | False for omitted profiles, so its tabs are never published. |
| `cc/sync/cloud_sync_account_source.cc`, `CreateForProfile` | Return null for omitted profiles, so account sync never attaches. |

### 4.2 Sharing a profile

- In Settings the user picks one profile. The browser stores its directory base name in Local State. There is no way to ask for this over the socket.
- It does exactly this: **new agent Spaces open as a new window of that profile.** The agent browses with its cookies and sign-ins, and what it does lands in that profile's history. Sites see the user.
- The agent can reach only the tabs of its own Space, not the profile's other windows. It has no way to read cookies, passwords or bookmarks, but it can read any page the user is signed in to.
- The download block is not set, since it would affect the user's own windows. A link that downloads can therefore save a file in the user's Downloads folder.
- If the profile is gone or fails to load: `SHARED_PROFILE_MISSING`. Never fall back silently, in either direction.
- Changing or clearing the choice ends the sessions that use the old profile, with `sharing_changed`.
- Afterwards the data stays, like in any window of that profile.

### 4.3 Focus

- The Space is shown **once**, when it is created: `CreateSpace(profile, cb, show=true)` swaps it into the current window position.
- If the visible window is in fullscreen, use `show=false`. The Space then appears only in the sidebar.
- After that, no command shows, raises or activates a window. The user can switch away and the agent goes on. `ShouldKeepSpaceLive` already keeps a bound or agent-leased Space running while hidden.

## 5. Lease, take over, marking

### 5.1 Binding and lease without sign-in

Add to `SpaceBrowserService`:

```cpp
// NativeSpaceBinding: bool local_agent = false;  // never persisted
bool BindLocalAgentSpaceForWindow(BrowserWindowInterface* window,
                                  std::string channel_token);
void UnbindLocalAgentSpace(const std::string& local_space_id);
bool IsLocalAgentSpace(const std::string& local_space_id) const;
```

- The agent window always has a `window-` Space of its own. On a shared profile with a waiting `local-` Space the registry first takes the window out of that Space (`GiveWindowItsOwnSpace`). If the first lease is not applied, Space creation fails.
- `product_space_id` is the local `window-<uuid>` id; `runtime_generation` is 1; `channel_token` is random.
- `BindLocalAgentSpaceForWindow` fails if the Space already has a binding. `BindProductSpaceForWindow` fails for a local agent Space. So the signed-in path and the local path can never hold the same Space.
- `PersistNativeSpaceBindings` skips these bindings. `SaveSpaceName` and `SaveLastSpace` skip these Spaces.
- The service applies leases directly with `control_leases()->ApplyAuthoritativeLease`.

| Field | Agent holds | Person holds |
|---|---|---|
| `holder` | `kAgent` | `kHuman` |
| `principal_id` | `local-agent:<sessionId>` | `local-person` |
| `epoch` | starts at 1, +1 for every change | same counter |
| `expires_at` | now + 365 days | same |

The registry requires a finite expiry, and renewing needs a new epoch, which would make every running command stale. The held connection ends the session instead of a short expiry. Clear with `ClearForProfileShutdown(space_id)`, which keeps a tombstone, so an old lease cannot return.

One `NativePageRuntime` is made per session, with a new options struct:

```cpp
struct Options {
  bool truncate_large_snapshots = false;
  bool match_text_substring = false;
};
```

Both default to off, so the signed-in path behaves as before. The local service sets both:

- **Truncate.** Today a page over 2048 nodes fails, because `SnapshotBuilder` treats more nodes than asked as an error, while the renderer's limit is only approximate. With the option on, `SnapshotBuilder` keeps the first `max_nodes`, drops child ids that are missing, and sets `truncated`. It also asks for the tree without `ui::AXMode::kInlineTextBoxes`, which the client discards anyway and which roughly doubles text nodes. Hacker News must fit; check it in the end-to-end run.
- **Substring.** `page.wait_for` today matches only a node's whole name or value. With the option on it matches text contained in one node. Text split over several nodes (for example by a link) is not found; the tool text says so. A wait also sees only the first 2048 nodes.

Before a `page.snapshot` the local service waits up to 3 s for the tab to stop loading, because `page.goto` returns at commit. It then takes the snapshot either way.

### 5.2 Take over and hand back

New `LocalAgentControlBackend : AgentControlBackend` (`cc/agent_control/agent_control_client.h`), put into an `AgentControlSession` with `SetBackend`, registered with `AgentControlService::AdoptSession` and `AttachWindow`. It posts tasks to the service and never calls back in place.

| User action | Result |
|---|---|
| Take over | Human lease at epoch+1, phase `person` at once. Running commands fail. No `takeover_requested` step is needed, because no local command clicks. |
| Hand back | Agent lease at epoch+1, phase `handed_back`, `snapshotRequired:true` |
| Stop | Session ends, `stopped_by_user` |

Take over and the end of a session stop the navigations the agent started that are still going on. Hand back asks for a look only when there is a page to look at: with none listed (the untouched first tab, or only blocked addresses) the phase goes straight to `agent`, as it does when `pages.list` comes back empty in `handed_back`.

Each change raises `sequence`, is delivered with `ReceiveView(view, ViewSource::kRequest)`, is followed by `OnRequestFinished(kind, u"")`, and wakes held view calls. `ReportWindow` sets `watched`. `ReportPresented` does nothing.

The agent cannot hand control back to itself: `task.resume` is refused and `--allow-agent-resume` has no effect in local mode.

### 5.3 How the Space is marked

All of this exists and is reused as it is:

- the glow and the bar with "Agent is in control", Take over, Hand back and Stop (`ui/views/cloud_chrome/agent_control_window_controller.cc`, `agent_control_overlay_view.*`), and its keyboard shortcut;
- the "Agent control" line in the sidebar (`space_control_indicator.cc`), which reads the lease;
- the block on the person's page input while the agent holds the lease (`cc/spaces/space_input_event_handler*`).

New: the Space is named `Agent: <task name>`, or `Agent: <clientName>` before a task has a name. The name stays after the session ends.

## 6. Addresses

`LocalAgentUrlPolicy::IsAllowed(url)`: valid, scheme `http` or `https`, no user name or password. `about:blank` is also allowed. Everything else is refused: `chrome:`, `chrome-extension:`, `devtools:`, `file:`, `javascript:`, `data:`, `blob:`, `filesystem:`, `view-source:`, `about:` other than blank, and external schemes.

It is checked at four points:

1. `pages.create` and `page.goto`: the address given.
2. After commit: the final address. The network stack already blocks redirects from the web to local schemes; this catches the rest, such as extension pages. The command fails with `INVALID_ARGUMENT`. A redirect the network stack blocks commits its error page at the address that redirected, so `page.goto` answers `applied` with that address.
3. Before **and** after every `page.snapshot` and `page.wait_for`: the tab's committed address. This matters after a take over, when the person may have opened `chrome://settings` or a file in the agent Space.
4. `pages.list`: tabs with a disallowed address are left out. The untouched first tab (New Tab page) is also left out. Once `pages.create` has claimed that tab, it is listed with `url:"about:blank"` until its navigation commits; without this the client would report the page as closed while loading.

Local and private network addresses are allowed: a program on this machine can reach them anyway.

## 7. MCP side

### 7.1 Choosing local mode

- `mcp --local [--browser <id>]`, or `CLOUD_CHROME_MCP_LOCAL=1`. The flag wins.
- Together with `CLOUD_CHROME_COMMAND_URL`, `--space`, `--epoch` or `--runtime-generation`: a usage error. With neither local mode nor a URL the current error stays, plus "or use --local to connect to the browser on this computer".
- There is no fallback between the two modes, and **no code path that starts a browser.**

### 7.2 Connecting

- New `apps/cli/src/mcp/local-connection.ts`: discovery, session stream, and `authorizedFetch`.
- At start the MCP server checks that it can reach a browser with `/local/v1/info`. If not, it writes the error to stderr and exits 1.
- The session opens at the first `task_create`, not at start. Otherwise every start of an agent program would show a Space.
- After a session has ended, page tools fail with `SESSION_ENDED` and the reason. **Only `task_create` opens a new session**, with a new Space.
- `authorizedFetch` uses `node:http` with `socketPath`, which works in both Bun and Node (a held chunked response and its close were tested in both, Bun 1.4.2 and Node 20.13.1). It returns a standard `Response`, passes `signal` on, refuses redirects, and caps bodies at 8 MiB. Do not use Bun's `fetch({unix})`; Node lacks it.
- If no line arrives on the stream for 45 s, treat the connection as lost.

`ControlPlane` gets a `local: boolean` option. `session.ts` and `errors.ts` read it for the changes below. When it is false nothing changes.

### 7.3 Tools in local mode

| Tool | Behaviour |
|---|---|
| `task_create`, `task_list`, `task_stop` | Work. `task_stop` leaves the Space open. |
| `page_open`, `page_list`, `page_navigate`, `page_close`, `page_snapshot`, `control_status`, `request_takeover` | Work. Snapshots carry no refs and do not print the "elements have no refs" error; one line says "Reading only: elements cannot be clicked." |
| `wait_for` with `text` | Works through `page.wait_for` `text:`, in the existing 2.5 s slices, renewing the generation after `REF_STALE` |
| `resume_control` | Does not hand back. It reports the state and asks the user to press Hand back. |
| `click`, `type`, `select_option`, `press_key` | Refused with `UNSUPPORTED_ENDPOINT` |
| `screenshot`, `page_errors`, `dialog`, and `wait_for` with `textGone`, `selector` or `networkIdle` | Refused with `UNSUPPORTED_ENDPOINT` |

Refused tools stay listed, so an agent learns why, but their check runs first and sends nothing to the browser. In local mode `MCP_INSTRUCTIONS` has its own short text: open, read, wait; no clicking or typing; tell the user when a page needs that.

**Text:**

| Case | Text |
|---|---|
| Click and typing tools | `This connection can open and read pages, but cannot click or type yet. Ask the user to do this step in the browser: they press Take over, then Hand back.` |
| Other refused tools | `<Tool> is not available on the local connection yet. Use page_snapshot to read the page.` |
| Not reachable | `No running CloudChromium accepts local agents. Open CloudChromium, go to Settings > Labs, and turn on "Let agents on this computer use the browser". Run this as the same user account as the browser. This tool never starts a browser itself.` |
| Several browsers | `More than one CloudChromium is running. Choose one with --browser <id>:` and the list |
| `stopped_by_user` | `The user stopped the agent. Ask them before you start again.` |
| `space_closed` | `The user closed the agent's Space. Ask them before you start again.` |
| `disabled` | `The user turned off local agents in Settings.` |
| `browser_quit` or lost | `The browser was closed. Do not start another browser; ask the user to open CloudChromium.` |

`page_open` waits for the commit within its own limit (about 35 s of the tool's 45 s by default). It does not report success for a page that is still loading (`TOOL_TIMEOUT`) or that did not open (`OUTCOME_UNKNOWN`). `TOO_MANY` advises by what was limited: `page_close` for tabs, `task_stop` for tasks, waiting for the rest.

`errors.ts` texts that name the control plane, sign-in or `CLOUD_CHROME_COMMAND_URL` need local wording.

### 7.4 Running it without Bun

The desktop user has `/usr/bin/node` v20.13.1 and no Bun. Ship **one Node file**:

```
bun build apps/cli/src/entry.ts --target=node --format=esm --outfile=<out>/cloudchromium-mcp.mjs
node <out>/cloudchromium-mcp.mjs mcp --local
```

Add it as a root script `build:mcp`. The build was tried and gives a file of about 1 MB that starts under Node 20.13.1. A compiled binary was not chosen: it is larger and needs one build per platform.

Two code facts to handle:

- **`URL.parse` does not exist in Node 20.13.1**, and `session.ts:1283` (`requireWebAddress`) calls it, so every `page_open` and `page_navigate` would crash. Replace it with `new URL` in a `try`.
- `Bun.secrets` in `product-session.ts` is used only for signed-in sessions. Local mode must not reach it.

MCP over stdio has **not** been tried with the bundle under Node; test it first.

## 8. Settings

On the Labs page (`chrome://settings/labs`), a new section below Cloud browsing. Labs is an overlay page that already exists, and this is a first version.

| Element | Text |
|---|---|
| Section title | Local agents |
| Switch | Let agents on this computer use the browser |
| Below it | Agents can open a new Space, load web pages in it and read them. They cannot click or type. You can take over or stop them at any time. |
| Warning, always visible | While this is on, any program running under your account on this computer can use this connection. |
| Menu label | Profile for agents |
| Menu | "New empty profile", then the names of the user's profiles |
| Below the menu, default | Each agent starts with no sign-ins. Its data is deleted when you close its Space. |
| Below the menu, shared | Agents can open and read any site you are signed in to in this profile. |
| Confirm dialog when choosing a profile | Title: Share "NAME" with agents? Body: Any program that uses this connection can read pages as you, on every site you are signed in to in this profile. Buttons: Cancel, Share profile |
| Status, on | On. No agent is connected. / On. 1 agent is connected. / On. N agents are connected. |
| Status, error | The connection could not start. REASON |
| Spaces off | Turn on Spaces in Appearance to use this. |

Preferences, in Local State because the connection belongs to the browser and not to one profile:

- `cloud_chrome.local_agent_enabled`, boolean, default false. Bound with `pref-key`; needs an entry in the `prefs_util.cc` allowlist, which already finds Local State preferences.
- `cloud_chrome.local_agent_shared_profile`, string, default empty (own profile). Not in the allowlist: written only by the new settings handler, which checks that the name is a real, non-omitted profile.

New `ui/webui/settings/cloud_local_agent_handler.*`, modelled on `cloud_account_handler.*`: `cloudLocalAgentGetState`, `cloudLocalAgentSetSharedProfile`, and the `cloud-local-agent-changed` event. The section is hidden on Windows.

## 9. Files and owners

The two sides touch no file in common.

### Browser implementer

New, in the overlay under `cc/local_agent/`:

| File | Content |
|---|---|
| `local_agent_socket_path.{h,cc}` | Section 1.1 and 1.2 |
| `local_agent_server.{h,cc}` | HTTP, IO thread, limits, header checks, held streams. Knows no browser types. |
| `local_agent_protocol.{h,cc}` | Pure: parse envelopes, build receipts, refusals and node depth |
| `local_agent_url_policy.{h,cc}` | Section 6 |
| `local_agent_service.{h,cc}` | UI thread: sessions, tasks, life cycle, prefs |
| `local_agent_control_backend.{h,cc}` | Section 5.2 |
| `local_agent_profile.{h,cc}` | Section 4 |
| `*_unittest.cc`, `local_agent_browsertest.cc` | Section 10 |

Also new: `ui/webui/settings/cloud_local_agent_handler.{h,cc}`.

Edited:

- `cc/BUILD.gn`; `cc/spaces/space_browser_service.{h,cc}`; `cc/automation/native_page_runtime.{h,cc}`; `cc/automation/snapshot_builder.{h,cc}`
- `cc/sync/cloud_tab_sync_service.cc`; `cc/sync/cloud_sync_account_source.cc`; `ui/views/cloud_chrome/space_overview_view.cc`
- `resources/settings/labs_page/labs_page.{html.ts,ts}`
- Upstream files, exported as patches: `global_features.{h,cc}`, `prefs/browser_prefs.cc`, `chrome/common/pref_names.h`, `chrome/browser/BUILD.gn`, `extensions/api/settings_private/prefs_util.cc`, `chrome/app/settings_strings.grdp`, `settings_localized_strings_provider.cc`, the settings UI handler registration

Then export: `python3 scripts/chromium/source-layout.py --fork /data/chromium-160/src export`, then `check`. Only this side writes to `chromium/`. `cloud_chrome_login_handler.cc` is not changed.

Build order that gives something testable early: socket path, server and protocol with unit tests; then service with own profile; then control; then Settings.

### MCP implementer

- New: `apps/cli/src/mcp/local-connection.ts`, `apps/cli/test/mcp/local-*.test.ts`, `apps/cli/test/mcp/fake-local-browser.ts` (a real Unix socket server following section 2), `tests/integration/local-agent-e2e.ts`
- Edited: `apps/cli/src/mcp/{run,session,control-plane,errors,server,snapshot}.ts`, `apps/cli/src/entry.ts` if needed, `apps/cli/docs/mcp.md`, `apps/cli/README.md`, root `package.json` (`build:mcp`)
- `packages/contracts` and `packages/sdk` need no change.

### Corrections from building the browser side

- The server knows no sessions, so the token is checked by the service. "Another session's token" is covered by the browser test, not by the server unit test.
- The server is two GN targets: `local_agent_transport` (socket path, server, protocol, URL rules; unit tested) and `local_agent` (service, profile, control backend).
- `net::HttpServer` closes a connection that sends more than its receive buffer (128 KiB) without an answer. `413` is sent only for requests between the limit and that size. The header limit is counted from the parsed request, so it is approximate.
- A reader too slow for the send buffer loses the data; the connection is not closed for it.
- The agent's Space is created hidden, bound and named, and then switched to, so that it is never remembered as the last Space.
- "Only the tabs of its own Space" is enforced as the tabs of the agent's window.
- `CreateMultiProfileAsync` takes `profiles::GetPlaceholderAvatarIndex()`; index 0 fails a check.
- `chromium/layout.json` needed an overlay entry for `cloud_local_agent_handler.*`.

## 10. Tests

### Browser

Unit (add to `cloud_chrome_unit_tests`):

- socket path: every candidate rule, wrong owner or mode, link, too long, stale socket removed, live socket kept
- protocol: each error in section 2, depth and order of nodes, repeated `requestId`
- URL policy: every scheme in section 6
- server over a real socket in a temporary directory: `Origin`, `Sec-Fetch-Site`, wrong `Host`, WebSocket upgrade, no token, another session's token, oversized body, slow request, peer uid refused (by injecting the expected uid)

Browser tests (`local_agent_browsertest.cc`, Linux and macOS), with the embedded test server:

1. Off by default: no socket. On: socket with 0600 in a 0700 directory. Off again: stream gets `disabled`, socket gone, lease gone.
2. Create Space, open page, snapshot, wait for text; a page over 2048 nodes gives `truncated:true`.
3. The Space is shown once; after switching back, ten more commands do not change the visible window.
4. Own profile: hidden, ephemeral, no sync account, no onboarding window, not in the overview's list, deleted after its window closes. A cookie set in the user's profile is not sent.
5. Shared profile: the cookie is sent; other windows' tabs are not listed; a missing profile gives an error; changing it ends the session.
6. Take over fails a running wait; commands are refused; hand back needs a snapshot first.
7. Person opens `chrome://version`, hands back: it is not listed and cannot be read.
8. Redirect to a blocked address fails. `chrome:`, `file:`, `data:` and `javascript:` fail.
9. Stop, closing the Space, client disconnect, task finish: right reason, and the Space stays or goes as section 3 says.
10. The last user window closes: the browser quits.
11. After a restart no agent binding or name is in Local State.

Run again and keep passing: the existing agent control, native page runtime, Space restore, tab sync, account sync and Labs tests. `AppMenuModelTest.ModelHasIcons` and `HorizontalTabViewTest.HitTest` already fail.

### MCP

- `fake-local-browser.ts` runs in the test over a real Unix socket.
- Argument rules; discovery with none, one, several and stale sockets; wrong owner or mode.
- Every tool in 7.3; for refused tools, assert that **no** request reached the fake.
- Each `ended` reason, a lost stream, and that only `task_create` opens a new session.
- No browser is started: the local path contains no `child_process` use except `getconf` on macOS.
- The bundle under Node 20: start, `initialize`, `tools/list`, `task_create`, `page_open`, `page_snapshot`, over stdio.
- `bun test`, `bun run typecheck`, and all existing MCP tests stay green.

### End to end: `tests/integration/local-agent-e2e.ts`

Run by the main thread after both sides are done.

1. Make a temporary directory for the user data directory and for `XDG_RUNTIME_DIR` (0700).
2. Start a private Xvfb, then `out/Release/CloudChromium` with that profile and Local State already set to `local_agent_enabled: true`, Spaces on and onboarding done. Remember the process ids.
3. Serve a fixture page on loopback: a heading, 30 links and a line that appears after 1 s.
4. Start the bundle with `node` and the same `XDG_RUNTIME_DIR`. Pass `--browser <id>` computed from the temporary profile path. **Required:** discovery also scans `/run/user/<uid>`, so without the flag a real browser of the same account could be picked.
5. `task_create`, `page_open`, `page_snapshot` (heading and links are there), `wait_for` the late line, `click` (refused), `page_navigate` to `file:///etc/passwd` (refused).
6. Take a picture of the Xvfb display that shows the bar and the glow.
7. `task_stop`: the browser and the Space are still there.
8. Stop the browser, run `page_open`: the error says the browser was closed, and no new browser process exists.
9. Stop only the remembered process ids.

Never use the desktop user's running browsers, session or profiles. Reading the real Hacker News is a separate manual check, since it needs the network.

## 11. For the user to decide

Defaults are chosen; work can start without an answer.

| Question | Default |
|---|---|
| Delete the agent's own profile when its Space closes? | Yes. Each run starts signed out. |
| Leave the Space open when the agent finishes? | Yes, so that the result can be read |
| Put the setting under Labs? | Yes, for the first version |
| Ask the user to approve each new agent? | No. The switch is the approval, and the Space is shown when it opens. A prompt would be the one real protection against other programs on the account; it can be added later without a protocol change to existing fields. |

## 12. Side finding: "chrome_crashpad_handler: --database is required"

Probable cause, from reading the code; not reproduced.

- `components/crash/core/app/crashpad_linux.cc:171` calls `GetCrashDumpLocation(database_path)` and ignores the result. When the call fails the path stays empty, and the handler is started without a database, which gives this message.
- `ChromeCrashReporterClient::GetCrashDumpLocation` reads `chrome::DIR_CRASH_DUMPS`. That comes from the **default** user data directory (`CHROME_CONFIG_HOME`, `XDG_CONFIG_HOME` or `~/.config`), not from `--user-data-dir` (`chrome/common/chrome_paths.cc:219`).
- So it fails when the server's account has no home or config directory that can be created or written, even with a valid `--user-data-dir`. `BREAKPAD_DUMP_LOCATION` replaces that path, which is why setting it helped.

Suggested later fix, outside this task: have the control plane's launcher (`services/control-plane/src/posix-chromium-launcher.ts`) set `BREAKPAD_DUMP_LOCATION` to a directory inside the user data directory it creates. The environment that launcher really passes was not checked.
