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

## The browser on this computer (`mcp --local`)

The server can drive the CloudChromium you are already running, with no control
plane and no sign-in. An agent works in a Space of its own that opens in the
background: it opens pages there, reads them, clicks, types, chooses, presses
keys, scrolls, opens and closes tabs and answers dialogs. Each credential fill needs your approval. The browser does not
switch to it; you do, when you want to look, and Take over or Stop work at once.
The browser and the MCP file speak protocol version 3 and ship together; a
mismatch is refused with `BROWSER_VERSION`, which says which of the two to
update. Linux and macOS only.

### Set it up without Bun

You need Node 20.13 or later. Someone with this checkout and Bun builds one
file:

```sh
bun run build:mcp    # writes dist/cloudchromium-mcp.mjs
```

Copy that file anywhere. Then, in the browser, open Settings > Labs and turn on
"Let agents on this computer use the browser", and register the file with your
agent:

```sh
claude mcp add cloudchromium -- node /abs/path/to/cloudchromium-mcp.mjs mcp --local
```

`.mcp.json` or `.cursor/mcp.json`:

```json
{
  "mcpServers": {
    "cloudchromium": {
      "command": "node",
      "args": ["/abs/path/to/cloudchromium-mcp.mjs", "mcp", "--local"]
    }
  }
}
```

Codex, `~/.codex/config.toml`:

```toml
[mcp_servers.cloudchromium]
command = "node"
args = ["/abs/path/to/cloudchromium-mcp.mjs", "mcp", "--local"]
tool_timeout_sec = 90
```

Run the agent as the same OS user as the browser.

### Which browser

The server looks for the browser's socket (`agent-<id>.sock`) in
`$XDG_RUNTIME_DIR/cloudchromium`, `/run/user/<uid>/cloudchromium` and
`/tmp/cloudchromium-<uid>` (macOS: the user's temporary directory). With one
browser running it uses it. With several it stops and lists them; add
`--browser <id>` or set `CLOUD_CHROME_LOCAL_BROWSER`. It never starts a
browser: with none reachable it says so and exits with code 1.

`CLOUD_CHROME_MCP_LOCAL=1` is the same as `--local`. Local mode cannot be
combined with `CLOUD_CHROME_COMMAND_URL`, `--space`, `--epoch` or
`--runtime-generation`.

### What works

| Tool | On this connection |
| --- | --- |
| `profile_list` | Only on this connection. The profiles you let agents use, with their ids; `isDefault` marks what a task gets without a choice. Opens nothing. |
| `task_create` | `name` is required (1 to 80 characters). `profile` (name or id) or `emptyProfile: true`, not both. |
| `task_list`, `task_stop` | Work. `task_list` covers every name this server holds. `task_stop` leaves the Space open. |
| `page_open`, `page_list`, `page_navigate`, `page_close`, `page_snapshot` | Work. Every line of a snapshot that can be named carries a ref (`[ref=e3]`), kept for the same element while the page stays. A value the browser keeps from agents reads `[hidden]`. |
| `click`, `select_option` | By `ref` only: no CSS selector, no coordinates. A list is not opened on screen. |
| `type` | By `ref`. Replaces the content; line breaks never press Enter. A date or time field takes its HTML value. `submit: true` presses Enter as a second command. |
| `press_key` | `Enter`, `Tab`, `Shift+Tab`, `Space`, `Escape`, `Backspace`, `Delete`, the arrows, `Home`, `End`, `PageUp`, `PageDown`. Letters go through `type`. |
| `dialog` | Answers an `alert`, `confirm` or `prompt`: see Dialogs on this computer. |
| `scroll` | Only on this connection. `direction` (`up`, `down`, `left`, `right`) and optionally a `ref`, to scroll the box that holds it. |
| `sign_in`, `ask_secret`, `secret_status`, `fill_secret` | Only on this connection: see Signing in. |
| `request_takeover` | `reason` (at most 200 characters) is shown to you in a small notice. It returns at once. |
| `control_status` | With `waitSeconds` (0 to 25) it waits while you have control and answers when you hand back. |
| `wait_for` | `text` only. The text must be within one element: text split by a link is not found. |
| `resume_control` | Only reports. You give control back with Hand back in the browser. |
| `screenshot`, `page_errors`, `wait_for` with `textGone`, `selector` or `networkIdle` | Refused with `UNSUPPORTED_ENDPOINT`; nothing is sent to the browser. |

An action is never repeated by the server. `OUTCOME_UNKNOWN`, `TOOL_TIMEOUT` and
a `SESSION_ENDED` that says so mean that it may have happened: the agent has to
look with `page_snapshot` first. Element errors are those of the other endpoints
(`REF_UNKNOWN`, `REF_STALE`, `TARGET_DISABLED`, `TARGET_OBSCURED` and so on).
The browser on this computer also refuses with:

| Code | Meaning |
| --- | --- |
| `NOT_FOR_AGENTS` | An address or page closed to agents. |
| `FILE_NEEDED` | The page asks for a file. Agents cannot choose files yet. |
| `SECRET_IN_FORM` | A form never holds both a kept secret (filled, or typed by you) and agent text in password fields. |
| `WRONG_FIELD` | The field did not take the whole value and was emptied, or a secret or code was aimed at a field not meant for it. |
| `DIALOG_OPEN` | A dialog blocks the page. Nothing was done, or `something had already reached the page` is added. |
| `NO_DIALOG` | `dialog` with no dialog open. |
| `HTTP_SIGN_IN` | The browser's own sign-in box. The agent asks you to sign in. |
| `SITE_CHANGED` | The page is not on the site the secret or the question belongs to. |
| `SHOWN_AS_TEXT` | The password field was switched to show its text, so nothing is filled. |
| `NOT_SECURE` | Plain http (except this computer), a certificate error or a warned-about page: no fill and no card. |
| `SECRET_GONE` | The `secretRef` no longer works: a used or expired approval, another document or task, Stop, a switch off or a restart. |
| `TOO_MANY_TRIES` | The same password was filled 5 times in 10 minutes without a sign-in being seen to work. |
| `NO_QUESTION` | `secret_status` for a question the browser does not have. |
| `NEW_TAB` | A tab the browser does not open at all, such as one no click asked for. The address is given. |
| `TOO_MANY_TABS` | The Space has 20 tabs. Nothing opened, from a click (the address is given) or from `page_open`. |
| `POPUP_LIST` | The page wanted a list, picker or colour dropper of the browser's own. |
| `DIALOG_TIMEOUT` | A dialog was left for 60 seconds and dismissed, so a `confirm` got "no". |
| `SCREEN_SHARE_REFUSED` | The page asked to share the screen. |
| `PAYMENT_SHEET_REFUSED` | The page wanted the browser's payment sheet. |
| `CLIPBOARD_REFUSED` | The page wanted your clipboard. |
| `DEVICE_REFUSED` | The page asked for a USB, serial, HID or Bluetooth device. |
| `CLIENT_CERTIFICATE_REFUSED` | The site asked for a certificate that identifies you. None was sent. |
| `INSTALL_REFUSED` | The page wanted to install itself or another app on this computer. |
| `DOWNLOAD_REFUSED` | A download. Agents cannot download files yet. |
| `OTHER_PROGRAM` | A link that opens another program, such as `mailto:`. The page stays. |
| `TOO_MANY_PASSWORDS` | The site had more passwords typed into it than the browser can keep out of what the agent reads, so it is not read until a restart. |
| `FOCUS_ELSEWHERE` | A key or scroll without `ref`, while the focus is in a frame of another site. |

A passkey, a picture puzzle, a security question and a file are still yours: the
agent calls `request_takeover`.

A snapshot says which boxes are checked, what is selected, disabled, expanded,
required or invalid, and where each link leads. When a page is still loading
another one, the answer of an action or a look says so. What the browser refused
after an action was already answered is told with the next look.

Only `http`, `https` and `about:blank` addresses can be opened and read. A
snapshot is cut at 2048 nodes, and at `maxLines` lines (default 400, up to
1000) or 80,000 characters. A paragraph is shown up to 2,000 characters. What
lies after the 2048 nodes, the end of a long article for one, cannot be read.

A frame of another site is neither read nor clicked. Many cookie notices are one.
When it covers what the agent wants to click, `TARGET_OBSCURED` says so; reading
the page and opening other addresses still work.

`page_open` waits for the page to arrive. If it has not after about 35 seconds,
or the address gives no page (a download, an empty answer), it says so instead
of reporting success. A page that never stops running a script cannot be read:
the call fails with `DEADLINE_EXCEEDED`, other pages still work, and the agent can
close it with `page_close` and open the address again. A dialog is not such a
case: see Dialogs on this computer.

### Tabs

A link or `window.open` of a page the agent holds opens a tab in the same Space,
never a window (at most 20). The answer of the action names it (`opened`), it is
the task's, and page tools without `pageId` use it from then on; `pageId`
switches back. A tab a page of the task opened later is the task's too:
`page_list` shows each with `openerPageId`, and the next look says so. A tab that
closes itself, as a sign-in pop-up does, is reported (`closed`), and the agent
goes on in the page that opened it. After a pop-up closed without an action,
`page_snapshot` and `wait_for` without `pageId` move there by themselves; other
tools say `UNKNOWN_PAGE` once and name it. "Sign in with another provider" works
this way: the agent signs in inside the pop-up with `sign_in` and leaves the
opener alone until it is closed.

### Dialogs on this computer

The browser holds an `alert`, `confirm` or `prompt` open for the agent. The
answer of the action that caused it carries it (`dialog`: `pageId`, `kind`,
`message`, `defaultValue`), `page_list` shows it, and until `dialog` answers it
the page tools on that page, and on other tabs of the same site, fail with
`DIALOG_OPEN`. `action` is `accept` or `dismiss`; `promptText` answers a prompt,
without it the default is sent. Text typed with `submit` is not followed by Enter
when typing already opened a dialog. After 60 seconds, at Take over, at Stop and
when the task ends the browser dismisses it. "Leave this page?" is not asked: the
page is left. A kept secret reads `[hidden]` in a message. Right after Hand back
`dialog` and `page_list` work at once, because a page with a dialog cannot be
looked at; the next action still needs a `page_snapshot`.

### What you can see afterwards

Settings > Labs > Local agents lists what agents did: the last 500 steps, until
the browser closes. The same step again in a row is one line with a count. A step
that was cut short, or whose outcome is unknown, is listed as tried. Reading,
scrolling and the text agents type are not listed. Names that come from a page
stand in quotation marks. Agents have no tool that reads the list.

### Signing in

The order is: a password the browser has, then a secure card for you, then you
in the agent's Space (`request_takeover`). The agent never gets the text of a
password or code, and none of these tools has a parameter for one.

| Tool | Input | Answer (`status`) |
| --- | --- | --- |
| `sign_in` | `usernameRef`, `passwordRef` or both; `reason` (at most 200 characters, shown to you); `accountId`; `username` (the account you named, saved or not) | `filled` (with `fields`, the `username`, and `savedFor`, the host a saved login is for), `choose_account` (`accounts` with `accountId`, `username`, `savedFor`, `usedLast`), `waiting` (`askId`), `declined`, `no_saved_login` |
| `ask_secret` | `codeRefs`, or `passwordRefs` with an optional `usernameRef`; `reason`; `problem: "refused"`; `replaces` (a `secretRef`) | `waiting` (`askId`), `use_sign_in` (there is a password already), `declined`, `no_card` |
| `secret_status` | `askId` (default: the task's last), `waitSeconds` (0 to 25, default 25), `withdraw` | `waiting`, `given` (`secretRef`, `username`), `declined`, `cancelled` (you took over), `withdrawn` |
| `fill_secret` | `secretRef`; `codeRefs`, or `passwordRefs` and/or `usernameRef` | `filled` |

`sign_in` and `fill_secret` only fill: the agent presses the button. The browser asks you to **Allow once** for each saved login fill, even on a site
you approved before. An OS authentication prompt may follow. With none,
a card appears in the window you are using, and the agent waits with
`secret_status` without holding up its other work. With `username`, only that
account is filled: if it is not saved, the card asks for its password.

A password the agent says the site refused is never filled by `sign_in` again.
A saved password does not go into a field for a new password; use `ask_secret`
for it. Changing a password takes two approvals: `sign_in` for the current field, then
`ask_secret` for the new one and its repeat, and `fill_secret` with the answer.
There is one open question for each site: another one replaces it, and a
question ends when its page is reloaded (`withdrawn`).

Each approval is valid for one fill attempt within two minutes, for the same
agent session, task, tab, document, origin and field nodes. Reloading the page
or changing the fields requires a new request. An agent cannot redeem a
reference in another task. A code is never saved. A username can appear in
agent responses. Passwords and codes are filled by the browser. The receiving
site can read them, so only approve sites you trust.

Manage saved logins in Settings > Labs > Agent password vault. This opens the
profile’s Password Manager. A saved login can still be used by the person
browsing normally. Settings > Labs lists recent agent actions until exit.

### Sessions

Every agent Space has a name, given to `task_create`. The server holds one
session, one Space, per name, so one agent can work on several names at once.
Names match without regard to case and extra spaces. The same name goes on in
the same Space for as long as that Space is open, also for a later agent
program. Nothing is remembered across a browser restart.

What `task_create` does with a name that has an open Space:

| The Space | Result |
| --- | --- |
| Its agent finished or went away, and you did not use it since | Continues at once. The answer lists the open pages, which belong to the task. Take a `page_snapshot` first. |
| You used it (clicked, typed, loaded an address, added a tab), pressed Stop, had control when the agent left, or turned the connection off in between | The call succeeds with `control: "human"`. The agent sees nothing of the Space until you open it and press **Hand back**. |
| Another running agent holds it | `NAME_IN_USE` |
| It is in another profile than the one asked for | `NAME_IN_OTHER_PROFILE` |

After a wait for Hand back the tabs are not the task's: `page_snapshot` once,
then `page_list`, then `page_snapshot` with `pageId` and `adopt: true`.

A session ends when you press Stop, close the agent's Space, turn the setting or
the profile's switch off or quit the browser, when its last task finishes, or
when the agent program exits. Page tools then fail with `SESSION_ENDED` and the
reason. Other names go on.

When the agent needs you in the page it calls `request_takeover` with a reason; the browser
shows a notice and does not switch. Open the Space, do the step and press **Hand
back**. The agent waits with `control_status` and `waitSeconds`, or ends its
turn. If you press Take over yourself, page tools fail with `PERSON_IN_CONTROL`
until you press Hand back, and then the agent has to take a new snapshot first,
unless there is no page it could look at. Take over also stops a page the agent
was still loading.

### Profiles

Each of your profiles has a switch, "Agents can use this profile", off at first
(Settings > Labs, under Local agents). With it on, an agent can act as you in
that profile without asking: read, send, buy, delete and change settings on the
sites you are signed in to. A profile that was switched on before agents could
act does not get this by itself: you turn the new switch on. Agents see the names of switched-on
profiles only, through `profile_list` and in the answer of `task_create`.

| `task_create` | What the task gets |
| --- | --- |
| Name of an open agent Space, no profile | That Space, in its profile |
| `profile` | That profile, or `PROFILE_NOT_AVAILABLE`. Never another one instead. |
| `emptyProfile: true` | A new empty profile without sign-ins |
| Neither, no profile on | A new empty profile |
| Neither, one or more on | The only one, or the one you used last; the answer says which |

The empty profile is deleted when you close its Space. In one of your profiles
the agent is signed in as you: what it opens goes into that profile's history,
and a sign-in you make there stays in the profile. While an agent has control,
downloads and site permissions are refused, and a page cannot start another
program (also one you once allowed the site to open); they work once you take
over. The same holds in an agent Space you have never opened, also after the
agent has finished or left. Tasks
in one profile share its cookies and settings. An agent Space in your own
profile does not come back after a browser restart.

While the setting is on, any program running under your account can use the
connection.

macOS and a screen reader have not been tested.

## Connect

This and the sections below describe the cloud and operator endpoints.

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
the limits below for what the product endpoint does not do.

## Tools

| Tool | Purpose |
| --- | --- |
| `task_create`, `task_list`, `task_stop` | Start, list and finish a task (a browser session in a Space). `task_create` takes an optional `name` (at most 80 characters): the browser shows it to the person in its agent control bar while the agent works. |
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
| `request_takeover`, `resume_control`, `control_status` | Hand control to the person and get it back; report the control plane's lease phase (see Takeover). |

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
`DIALOG_OPEN` (naming the dialog and its message), and so does any later tool on
that page until the `dialog` tool answers it. `page_list` works. Where the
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
`PERSON_IN_CONTROL`, `TAKEOVER_PENDING`, `SNAPSHOT_REQUIRED`,
`HANDBACK_REQUIRES_PERSON`, `NO_TASK`, `UNKNOWN_PAGE`, `PAGE_NOT_OWNED`,
`DIALOG_OPEN`, `NO_DIALOG`, `NAVIGATED`, `VALUE_NOT_APPLIED`, `REF_*`, `TARGET_*`
(`TARGET_OBSCURED`, `TARGET_DISABLED`, `TARGET_NOT_VISIBLE` and similar),
`OPTION_NOT_FOUND`, `SELECTOR_INVALID`, `WAIT_TIMEOUT`, `UNSUPPORTED_ENDPOINT`,
`ENDPOINT_UNREACHABLE`, `ENDPOINT_REJECTED` and the control plane's own codes. No tool waits forever: each
call has a deadline (20 s, navigation about 45 s, waits up to 55 s). Actions on
one task run one at a time.

## Takeover and the control view

The person can take control of the browser at any time with **Take over** in
the browser's agent control bar, and give it back with **Hand back**. The
control plane's agent control view (`packages/contracts/src/control-view.ts`)
says who is in control; the server turns what it says into precise errors, so
an agent knows whether to wait, to look, or to carry on.

| Lease phase | Meaning | What a page tool does |
| --- | --- | --- |
| `agent` | The agent is in control. | Works. |
| `takeover_requested`, `click_in_flight` | The person pressed Take over; a click that was under way is still finishing. | `TAKEOVER_PENDING`: wait, then `control_status`. |
| `person` | The agent has really stopped and the person is in control. | `PERSON_IN_CONTROL`: do not act, do not poll in a loop; tell the user you are waiting. |
| `handed_back` | The person pressed Hand back; the page may have changed. | `SNAPSHOT_REQUIRED` (with the new lease epoch) until `page_snapshot` has been called. |

`SNAPSHOT_REQUIRED` means nothing was done. The session takes the new lease
epoch at once (the hand back gave the Space a new one, and `structuredContent.error.currentEpoch`
says which), refuses every page tool locally until `page_snapshot` has run, and
`page_snapshot` itself looks at the page first, which is the one thing the
control plane accepts after a hand back, then reads it. Earlier refs are void.
Nothing wedges: a person can take over again before the agent has looked, a
task without a page of its own is cleared by the same look, and a new
`task_create` after a hand back looks at an open page by itself because a
new task has seen nothing that could be out of date. `task_stop`, `task_list`
and `control_status` never need a snapshot.

`request_takeover` asks the person to take over: it sets control to the person
at once, pauses the task on the server (`task.interrupt`), and reports the lease
phase (usually still `agent` until the person presses Take over). While a
takeover that the agent asked for is under way every page tool, including
snapshot and screenshot, fails with `TAKEOVER_ACTIVE`. `control_status` returns
the phase (`phase`, `leaseEpoch`, `snapshotRequired`, `taskName`), also while
the person is in control, and notices a takeover or hand back done in the
browser. `resume_control` takes control back: if the person pressed Hand back in
the browser that is their confirmation; while they still have control it fails
with `PERSON_IN_CONTROL`; otherwise it asks the person to confirm through MCP
elicitation, and clients without elicitation get `HANDBACK_REQUIRES_PERSON`
unless `--allow-agent-resume` is set. Resuming clears all snapshots and refs.

The lease phase is only available on the product endpoint
(`.../product/commands`, which has `/product/control/view`). On the operator
endpoint (`/commands`) there is no control view: `phase` is absent, a
paused task or a lease epoch that moved is read as a takeover or hand back,
and the same errors apply, at worst with one more snapshot.

### What the person sees of the agent

The browser draws a glow, a cursor and a control bar from the control view. The
server gives it three things:

- The task `name` from `task_create` (cleaned to one line of at most 80
  characters).
- A label for each action on an element. Clicks and typing carry the
  element's own accessible name (what the snapshot shows as its name, cut to 60
  characters), which the control plane shows as "Clicking Pay" or "Typing in
  Email". Typed text is never part of it, and neither is any other page
  content. A page can echo typed text into a field's own name (a floating
  label or a live counter); such a name is not used at all, and the action is
  labelled "Typing" only. This holds for the field's value in the snapshot and
  for anything the task typed earlier, and it also holds when the snapshot cut a
  long echo (a name with only a piece of the text, or ending in its start, is
  not used either). The comparison also ignores case and separators: a name that
  reformats the text ("4111 1111 1111 1111" for "4111111111111111", "(555) 123-4567"
  for "555-123-4567") is dropped too, for typed text of at least 6 letters and digits.
  A target given as a CSS selector has no known accessible name, so
  its action is labelled "Clicking" or "Typing" only. Other actions get the
  control plane's own labels ("Reading the page", "Opening example.com").
- Nothing about positions: the control plane works out where a click lands.
  `click` with `x` and `y` is the only call that names a point.

## Limits

- The product gateway never allows `page.evaluate` or any other script from a
  caller. On `/product/commands`, refs and element actions are the typed
  `page.element_*` commands (snapshot, click, fill, select, press): the caller
  sends a ref or CSS selector and a value as data, and the script that uses
  them is the worker's own, run in an isolated world that the page's scripts
  cannot change. They need a cloud Space on a worker that has these commands. A
  paired browser on the person's computer does not have them yet: there the
  snapshot is an outline without refs and element actions fail with
  `UNSUPPORTED_ENDPOINT` (as they do against an older worker).
- The product endpoint opens `http(s)` addresses and `about:blank` only. A
  `javascript:`, `data:`, `file:` or `chrome:` address is refused.
- On the product endpoint `page_errors`, `screenshot` and `wait_for` with
  `text`, `textGone` or `networkIdle` fail with `UNSUPPORTED_ENDPOINT`
  (`wait_for` with a selector works). They work on the operator endpoint
  (`CLOUD_CHROME_AUTH_TOKEN` with `/commands`).
- The runtime caps a snapshot at 200 nodes and depth 12. Ref data shares that
  budget; long pages are reported as truncated.
- Console and network errors are collected from the first `page_errors` call on
  a document, so errors during its initial load are missed (except error-status
  resource loads the browser recorded).
- A navigation that has not committed yet (a slow server) cannot be seen: `type`
  can report success for a field of a page that is about to be replaced.
- Shadow DOM and cross-origin frames are only partly covered.
- `type` replaces content; there is no append mode.
- The browser's control bar shows the key of a `press_key` ("Pressing Enter"),
  so a single character given to `press_key` is visible there. Use `type` for
  text; it never appears in the bar.
- The control view and the lease phase exist on the product endpoint only
  (see Takeover and the control view).

## Troubleshooting

- `No running CloudChromium accepts local agents`: open the browser, turn the
  setting on, and run the agent as the same user.
- `BROWSER_VERSION`: update the browser and the MCP file so that they match.
- `NAME_IN_USE`: another running agent holds the name. Use another one, or wait
  until it has finished.
- `NAME_IN_OTHER_PROFILE`: the name is open in another profile. Leave `profile`
  and `emptyProfile` out, or use another name.
- `NAME_NOT_AVAILABLE`: the Space of the name is in a profile whose switch is
  off. Use another name, or turn the switch on and press Hand back.
- `PROFILE_NOT_AVAILABLE`: call `profile_list`; only you can turn a profile on,
  in Settings > Labs. `PROFILE_AMBIGUOUS`: two have that name, use the id.
- `TOO_MANY_SPACES`: 12 agent Spaces are open. Close some.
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
tests skip. The control view has its own files:

- `apps/cli/test/mcp/control-view.test.ts`: refusals, hand back, snapshot
  gate, phases, task name; the fake plane
  (`apps/cli/test/mcp/fake-plane.ts`) runs the real state machine of
  `packages/contracts`.
- `apps/cli/test/mcp/local-*.test.ts`: the local connection against a fake
  browser on a real Unix socket (`fake-local-browser.ts`), from source under Bun
  and as the bundle under Node.
- `tests/integration/local-agent-e2e.ts` (not part of `bun test`): the bundle
  against a real browser. Run it without arguments to start a throwaway browser
  on a private Xvfb, or with `--browser <id>` for one that is already running.
- `tests/integration/mcp-product-elements.test.ts`: refs and element actions
  on the real product gateway, their refusals, and a page that rewrites its own
  scripting (needs a browser).
- `tests/integration/mcp-control-view.test.ts` (not in the `test:mcp` list,
  run it directly): stdio against the fake plane over HTTP; with a browser
  (`CLOUD_CHROME_TEST_CHROME_BINARY=/data/chromium-160/src/out/Release/CloudChromium`)
  stdio against the real product gateway (fill, takeover, person acts, hand
  back, `SNAPSHOT_REQUIRED`, snapshot, continue), the task name and action
  label in the real control view, and the operator endpoint.
