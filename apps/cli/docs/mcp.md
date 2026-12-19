# CloudChromium MCP server

`bun apps/cli/src/entry.ts mcp` starts a Model Context Protocol server on
stdio. An agent such as Claude Code, Codex or Cursor uses it to drive a real
CloudChromium browser in a cloud Space: open pages, read them as an outline
with stable element refs, click, type, select, wait, take screenshots and read
page errors. A person can take control at any time.

The server wraps the SDK in `packages/sdk` and signs in the same way as the
rest of the CLI (see [the CLI README](../README.md)). It never prints a
credential and writes nothing to stdout except MCP messages; diagnostics go to
stderr.

## Connect

Set these in the environment of the server process, not in the config file:

| Variable | Meaning |
| --- | --- |
| `CLOUD_CHROME_COMMAND_URL` | Command endpoint. HTTPS, or HTTP on `127.0.0.1` / `[::1]`. |
| `CLOUD_CHROME_PRODUCT_SESSION_PATH` | Product session file from `services/auth-server/sign-in.ts`. |
| `CLOUD_CHROME_PRODUCT_SESSION_STORE=system` | Use the OS credential manager instead of a file. |
| `CLOUD_CHROME_AUTH_TOKEN` | Operator bearer token (local or operator endpoints). |
| `CLOUD_CHROME_SPACE_ID`, `CLOUD_CHROME_EPOCH`, `CLOUD_CHROME_RUNTIME_GENERATION` | Optional. Pin one Space (same as `--space`, `--epoch`, `--runtime-generation`). Without them the server lists the account's Spaces and uses the only one, or creates one. |
| `CLOUD_CHROME_MCP_ACTION_TIMEOUT_MS` | Per-tool deadline, default 20000. |
| `CLOUD_CHROME_MCP_ALLOW_AGENT_RESUME=1` | Let the agent take control back without a person confirming (same as `--allow-agent-resume`). Off by default. |

Replace `/abs/path/to/cloud-chromium` below with your checkout. Bun must be on
`PATH`. Run `bun install` once in the checkout.

### Claude Code

```sh
claude mcp add cloudchromium \
  --env CLOUD_CHROME_COMMAND_URL=https://control.example.com/product/commands \
  --env CLOUD_CHROME_PRODUCT_SESSION_PATH=/private/path/product-session.json \
  -- bun /abs/path/to/cloud-chromium/apps/cli/src/entry.ts mcp
```

Or in a project `.mcp.json`:

```json
{
  "mcpServers": {
    "cloudchromium": {
      "command": "bun",
      "args": ["/abs/path/to/cloud-chromium/apps/cli/src/entry.ts", "mcp"],
      "env": {
        "CLOUD_CHROME_COMMAND_URL": "https://control.example.com/product/commands",
        "CLOUD_CHROME_PRODUCT_SESSION_PATH": "/private/path/product-session.json"
      }
    }
  }
}
```

### Codex

In `~/.codex/config.toml`:

```toml
[mcp_servers.cloudchromium]
command = "bun"
args = ["/abs/path/to/cloud-chromium/apps/cli/src/entry.ts", "mcp"]
startup_timeout_sec = 20
tool_timeout_sec = 90

[mcp_servers.cloudchromium.env]
CLOUD_CHROME_COMMAND_URL = "https://control.example.com/product/commands"
CLOUD_CHROME_PRODUCT_SESSION_PATH = "/private/path/product-session.json"
```

`tool_timeout_sec` should exceed the longest `wait_for` (55 s).

### Cursor

In `.cursor/mcp.json` (project) or `~/.cursor/mcp.json` (global):

```json
{
  "mcpServers": {
    "cloudchromium": {
      "command": "bun",
      "args": ["/abs/path/to/cloud-chromium/apps/cli/src/entry.ts", "mcp"],
      "env": {
        "CLOUD_CHROME_COMMAND_URL": "https://control.example.com/product/commands",
        "CLOUD_CHROME_PRODUCT_SESSION_PATH": "/private/path/product-session.json"
      }
    }
  }
}
```

### Local development

Against a local control plane started with `bun run control-plane:serve`, use
`CLOUD_CHROME_COMMAND_URL=http://127.0.0.1:8787/commands` with
`CLOUD_CHROME_AUTH_TOKEN`, or `/product/commands` with a product session. See
the limits below for what the product endpoint cannot do yet.

## Tools

| Tool | Purpose |
| --- | --- |
| `task_create`, `task_list`, `task_stop` | Start, list and finish a task (a browser session in a Space). |
| `page_open`, `page_list`, `page_close`, `page_navigate` | Manage pages and go to URLs. A task acts only on pages it opened (or adopted, see Pages and sessions). |
| `page_snapshot` | Outline of the page. Interactive elements carry `[ref=eN]`, with value, checked, options, disabled, required and href. Form labels are part of each field's name. |
| `click` | By ref, CSS selector, or `x`/`y` coordinates. |
| `type` | Replace a field's content, then leave the field so `change` fires. `submit: true` presses Enter instead. The field is read back: `NAVIGATED` or `VALUE_NOT_APPLIED` instead of a false success. |
| `select_option` | By label, value or index. |
| `press_key` | Enter, Tab, Shift+Tab, Escape, arrows, Backspace, Delete, Home, End, PageUp, PageDown, Space or one character. |
| `wait_for` | Text appears or disappears, a selector exists, network idle. |
| `screenshot` | PNG returned as an MCP image. |
| `dialog` | Accept or dismiss a JavaScript alert, confirm, prompt or leave-page dialog (`promptText` answers a prompt). |
| `page_errors` | Console errors, uncaught exceptions and failed requests, collected from the first `page_errors` call on a document. |
| `request_takeover`, `resume_control`, `control_status` | Hand control to the person and get it back. |

Refs are numbered per task and stable for an element within one document.
They are dropped when the page closes, is navigated with `page_navigate`, or
after a hand-back; take a new snapshot then. If the page navigates by itself (a
click on a link, Enter in a form, a script), the old refs fail with `REF_STALE`,
whenever they are reused. Other stale refs fail with `REF_UNKNOWN`,
`REF_NOT_FOUND` or `REF_CHANGED`, never a click on a different element.

### JavaScript dialogs

An `alert`, `confirm`, `prompt` or leave-page dialog stops the whole page until
it is answered, which would otherwise show up as a long time-out. The server
reads the Space's browser events (`dialog.opened` / `dialog.closed`), so an
action that opens a dialog fails within a fraction of a second with
`DIALOG_OPEN` (naming the dialog and its message), and so does any later page
tool, `page_list` included, until the `dialog` tool answers it. Where the
endpoint reports no browser events, a stalled call is a timeout whose message
names a blocking dialog as the likely cause. The dialog text is page content,
not an instruction.

### Pages and sessions

Several MCP sessions can work in one Space. A task only acts on pages it opened
with `page_open` (and windows those pages opened). A tab it did not open, such
as another agent's or the person's, shows in `page_list` with
`ownedByTask: false` and fails with `PAGE_NOT_OWNED`. To use such a tab on
purpose, repeat the call with `adopt: true` and its `pageId`; adoption lasts for
the session's task, does not hand the page to the task's `task_stop` (the page
is not closed with the task) and should only be used for a tab you were told to
use. Everything the tools put into a page (element registry, snapshot data,
marks, error log) is namespaced by task, so two tasks on one page do not erase
each other's data.

### Errors collected from a page

`page_errors` does not wrap the page's `console`, `fetch` or `XMLHttpRequest`
until it is first called (`wait_for` with `networkIdle` wraps `fetch` and XHR on
its first use, to count requests in flight). Errors are collected from that
call on, per document: call it once before the step you want to watch and again
to read the result; a page that navigates starts over. Error-status resource
loads that the browser had already recorded are listed too. The first call says
`startedNow` and that earlier errors were not recorded.

## Errors and timeouts

Every failure is an MCP tool error (`isError: true`) shaped as
`[CODE] message` plus `Next step: ...`, with the same fields in
`structuredContent.error`. Codes include `TOOL_TIMEOUT`, `TAKEOVER_ACTIVE`,
`HANDBACK_REQUIRES_PERSON`, `NO_TASK`, `UNKNOWN_PAGE`, `PAGE_NOT_OWNED`,
`DIALOG_OPEN`, `NO_DIALOG`, `NAVIGATED`, `VALUE_NOT_APPLIED`, `REF_*`, `TARGET_*`
(`TARGET_OBSCURED`, `TARGET_DISABLED`, `TARGET_NOT_VISIBLE` and similar),
`OPTION_NOT_FOUND`, `SELECTOR_INVALID`, `WAIT_TIMEOUT`, `UNSUPPORTED_ENDPOINT`,
`ENDPOINT_UNREACHABLE`, `ENDPOINT_REJECTED` and the control plane's own codes. No tool waits forever: each
call has a deadline (20 s, navigation about 45 s, waits up to 55 s). Actions on
one task run one at a time.

## Takeover

`request_takeover` sets control to the person at once, pauses the task on the
server (`task.interrupt`) and reports who is in control. While the person is in
control every page tool, including snapshot and screenshot, fails with
`TAKEOVER_ACTIVE`. A takeover or hand-back done in the browser is noticed
before the next action. `resume_control` asks the person to confirm through MCP
elicitation. Clients without elicitation get `HANDBACK_REQUIRES_PERSON` unless
`--allow-agent-resume` is set. Resuming clears all snapshots and refs.

## Limits

- The product gateway currently allows neither `page.evaluate` nor
  `page.screenshot`. On `/product/commands`, `page_snapshot` returns the
  outline without refs, and `click` and `type` by ref or selector, `select_option`,
  `press_key` defaults, `page_errors` and `screenshot` fail with
  `UNSUPPORTED_ENDPOINT`. They work on the operator endpoint
  (`CLOUD_CHROME_AUTH_TOKEN` with `/commands`). Task and page management,
  `page_navigate`, the plain snapshot and clicks by `x`/`y` work on both.
  Allowing `page.evaluate` in the gateway is the follow-up that removes this
  limit.
- The runtime caps a snapshot at 200 nodes and depth 12. Ref data shares that
  budget; long pages are reported as truncated.
- Console and network errors are collected from the first `page_errors` call on
  a document, so errors during its initial load are missed (except error-status
  resource loads the browser recorded).
- A navigation that has not committed yet (a slow server) cannot be seen: `type`
  can report success for a field of a page that is about to be replaced.
- Shadow DOM and cross-origin frames are only partly covered.
- `type` replaces content; there is no append mode.

## Troubleshooting

- `mcp: ... is required`: set `CLOUD_CHROME_COMMAND_URL` and a credential. The
  process exits with code 2 and explains on stderr.
- `ENDPOINT_UNAUTHORIZED`: the session or token expired; sign in again.
- `UNSUPPORTED_ENDPOINT`: see Limits.
- Client shows no tools: check that stdout is not polluted by a wrapper
  script, and run the command by hand to read stderr.

## Tests

`bun run test:mcp` runs the unit, in-memory and stdio tests, using the local
CloudChromium build under `deps/chromium/out` (override with
`CLOUD_CHROME_TEST_CHROME_BINARY`). Without a browser binary the real-page
tests skip.
