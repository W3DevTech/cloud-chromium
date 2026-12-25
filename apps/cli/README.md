# Attach to an existing Task

Run a local TypeScript or JavaScript script in a fresh Bun process. The control
plane owns the browser, lease, and Task. The runner fetches the active Task
from the command endpoint and uses its saved page labels.

Set `CLOUD_CHROME_COMMAND_URL` to the command endpoint and
`CLOUD_CHROME_AUTH_TOKEN` to its bearer token. Use HTTPS for remote endpoints
and an explicit loopback IP such as `127.0.0.1` for local HTTP. Keep the token
in the environment.

For a product user on the local control plane, run
`bun services/auth-server/sign-in.ts http://127.0.0.1:8787 /absolute/path/to/new-session.json`.
Open the printed authorization URL in a browser and complete sign-in. Set
`CLOUD_CHROME_PRODUCT_SESSION_PATH` to the file and
`CLOUD_CHROME_COMMAND_URL=http://127.0.0.1:8787/product/commands`, with no
operator token in the CLI environment. The file is private and tied to the
control plane that issued it. For a worker behind a TLS gateway, use its
HTTPS origin for sign-in and the same origin for the command endpoint. The
registered callback still opens on the client machine.

To store the session in the OS credential manager, use `--system-store` in
place of the file path at sign-in. Set `CLOUD_CHROME_PRODUCT_SESSION_STORE=system`
and unset `CLOUD_CHROME_PRODUCT_SESSION_PATH` and `CLOUD_CHROME_AUTH_TOKEN`
before running the CLI. This requires an accessible credential store for
the current user. The lookup key includes the control plane origin.

Use `SpaceHandle.createTask()` to provision a Task on the standalone server.
The applied receipt contains its ID in `result.task.id`. Then use
`space.task(id).bindPage("home", "page-1")` to bind an existing open page.
Both commands use the Space's current lease and runtime generation.

Run from the repository root with the Space ID, Task ID, and current lease
scope supplied by your control plane.

```sh
bun apps/cli/src/entry.ts run --space space-a --task task-a \
  --epoch 4 --runtime-generation 9 ./my-script.ts
```

The script default-exports a function that accepts a
`ResumedTaskHandle` from the SDK. It can use `task.pageByLabel("home", 0)`
to construct a page handle for the saved label, supplying the current document
generation if the page has navigated. Commands return receipts. Check the
receipt status and throw if the command must succeed for the script to complete.

The checked-in [page snapshot example](../../examples/sdk-page-snapshot.ts)
is an executable CLI script. It reads a page ID and document generation from
environment variables, sends `page.snapshot`, and returns the applied result.
The Task must already be active and have a current lease/runtime generation.
The selected page must be open in that Space.

```sh
export CLOUD_CHROME_COMMAND_URL=http://127.0.0.1:8787/product/commands
export CLOUD_CHROME_PRODUCT_SESSION_PATH=/private/path/product-session.json
export CLOUD_CHROME_EXAMPLE_PAGE_ID=page-1
export CLOUD_CHROME_EXAMPLE_DOCUMENT_GENERATION=0
bun apps/cli/src/entry.ts run --space space-a --task task-a \
  --epoch 4 --runtime-generation 9 examples/sdk-page-snapshot.ts
```

Use the actual Space, active Task, current epoch/runtime generation, page ID
and document generation from the authenticated control plane. For a development
operator-token endpoint, use the operator command URL printed by the server,
unset the product-session environment variables and set `CLOUD_CHROME_AUTH_TOKEN`. The CLI rejects non-loopback HTTP endpoints.

Use `task.createPage(url)` for a tab the Task should own. On
`task.finish()`, the server closes tabs created by the current Task unless
their bound label has `keepOnFinish` set or the Task has released the tab.
`task.finish([pageId])` supplies an explicit keep list for that call.
The server preserves existing tabs and retains the last open tab. If a restart
or an uncertain creation outcome leaves the server without proof that the
Task created a tab, it preserves that tab too.

Run the command again with the same IDs to reuse the Task and page labels.
Restarting the browser requires a new runtime generation, a current lease,
and current page bindings. If the control plane has interrupted the Task,
open the runtime and call `space.task(id).resume()` with current authority
before running again. Confirm that the saved page label resolves to the
intended tab after restart.

For a single explicit upload, pass bytes from a file you selected to
`page.uploadFile("css:#resume", "resume.pdf", bytes)`. The selector must
match one file input in the current document. The command accepts up to
256 KiB and uses a file basename. The remote runtime receives bytes rather
than a path on your machine.

For an explicit download, pass a CSS selector for a single same-origin
link with a `download` attribute to `page.downloadFile()`. Decode its
receipt using the SDK's `decodeInlineDownload()` helper. Save the bytes to
the local path you chose, for example with `Bun.write(chosenPath, bytes)`.
The worker reads up to 256 KiB in the current Space's browser session and
rejects redirects. It does not write a download file on the worker.

Use `space.browserEvents()` with the SDK's `EventCursorConsumer` to read
popup and JavaScript dialog events. Start polling before an action that may
open a dialog, then run the action without awaiting it. A pending dialog
can block the action. Use the event's page ID, document generation, and
dialog ID to create a page handle and call `acceptDialog()` or
`dismissDialog()`, then await the action. Start with a fresh cursor after
runtime replacement.

Use `page.snapshotFrame("css:#frame")` to observe an exact iframe owned by the
top document. To cross a nested boundary, pass one selector per iframe, for
example `page.snapshotFrame("css:#outer >>> #inner")`. Paths support at most
three iframe selectors and can cross same-process and out-of-process frames.
The result includes opaque node refs for supported controls.
Pass one to `page.fillFrameRef(ref, value)` or `page.clickFrameRef(ref)`.
Take a new snapshot after any ancestor or target iframe navigation, element
replacement, or another snapshot of the same frame. The bridge supports HTTP(S)
iframes and a subset of buttons, links, and text fields.

For an endpoint without Task discovery, set `CLOUD_CHROME_TASK_STATE` to a
snapshot written by `JsonTaskStore.save(task)`. Refresh that snapshot after
the server resumes or updates the Task. The server checks command authority
regardless of where the runner read its page labels.

Trusted scripts run with the permissions of the Bun process, including its
environment. The CLI writes a JSON result to stdout for a script run and
reports setup errors on stderr. Exit codes are 0 for completion, 1 for a script
failure, and 2 for a setup error.

## Move an existing source tab to a configured remote Space

Start the local control plane with its actual profile and configure
`CLOUD_CHROME_REMOTE_DESTINATION_ENDPOINT`, `CLOUD_CHROME_REMOTE_DESTINATION_BEARER_TOKEN`,
`CLOUD_CHROME_REMOTE_DESTINATION_SPACE_ID`, `CLOUD_CHROME_REMOTE_DESTINATION_EPOCH`,
and `CLOUD_CHROME_REMOTE_DESTINATION_RUNTIME_GENERATION`. The endpoint must be
HTTPS except for an explicit loopback IP. The remote control plane authenticates
the bearer and checks its current lease and runtime when each command runs.

Then run `move` against the already-running local Space. Omitting `--page`
selects its active existing tab; it does not launch a new browser. Supply
`--transfer-id` to retry an uncertain request with the same idempotency key.

```sh
bun apps/cli/src/entry.ts move --source-space local-space --source-epoch 4 \
  --source-runtime-generation 9 --destination-space cloud-space \
  --destination-epoch 2 --destination-runtime-generation 6 --transfer-id move-123
```

To cancel while the destination is opening, run the same command in another
terminal with `--cancel` and the original transfer ID. A `cancelled` receipt
confirms the source stayed open. Once source closure starts, the CLI returns
a nonzero exit status for a cancellation request.

When moving the last tab, the patched browser opens a blank background tab so
the source Space stays open after the move.

The destination is rechecked immediately before the local source close. A
navigation or lease change detected during that check keeps the source open.
Because destination verification and local close happen on different hosts,
there remains a small check-to-close race; this is not a distributed atomic
transaction. The fork's conditional source close compares browser document
identity atomically when its native extension is available. On an unpatched
browser the source is preserved and the transfer reports partial completion.

# MCP server

`bun apps/cli/src/entry.ts mcp` serves the CloudChromium browser tools to MCP
clients (Claude Code, Codex, Cursor) over stdio. It uses the same endpoint and
sign-in variables as above. Example for Claude Code:

```sh
claude mcp add cloudchromium \
  --env CLOUD_CHROME_COMMAND_URL=http://127.0.0.1:8787/product/commands \
  --env CLOUD_CHROME_PRODUCT_SESSION_PATH=/private/path/product-session.json \
  -- bun /absolute/path/to/cloud-chromium/apps/cli/src/entry.ts mcp
```

Give `task_create` a short `name`: the browser shows it in its agent control
bar. When the person presses Take over in the browser, every page tool fails
with `PERSON_IN_CONTROL` (or `TAKEOVER_PENDING` while the takeover is still
being carried out); after they press Hand back, the first page tool fails with
`SNAPSHOT_REQUIRED` and the agent continues after `page_snapshot`.
`request_takeover` and `control_status` report the lease phase.

See [docs/mcp.md](docs/mcp.md) for Codex and Cursor configuration, the tool
list, takeover behaviour, error codes and limits.

To use the browser running on this computer instead, with no endpoint or
sign-in, turn on Settings > Labs > "Let agents on this computer use the
browser" and run `mcp --local`. Without Bun, build one Node file with
`bun run build:mcp` and register `node dist/cloudchromium-mcp.mjs mcp --local`.
Each named task gets a Space that opens in the background; the same name goes on
in it. The Space starts signed out unless you switched a profile on under
"Profiles agents can use". The agent opens, reads, clicks, types and signs in
there without asking you first. Checked on Linux only. See
[docs/mcp.md](docs/mcp.md#the-browser-on-this-computer-mcp---local).
