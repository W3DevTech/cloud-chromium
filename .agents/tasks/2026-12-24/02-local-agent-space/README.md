# Local agents: an agent works in a new Space of the running browser

Status 2026-12-24: works on Linux. Not committed or released. The design and the wire protocol are in [DESIGN.md](DESIGN.md); tool details are in `apps/cli/docs/mcp.md`.

## What works

- **Off by default.** Turn it on in Settings > Labs > Local agents. Only programs of the same OS account can connect, over a Unix socket. There is no TCP port.
- **A new Space in the current window.** It has a blue glow, a bar with Take over and Stop, and the name `Agent: <task>`. The agent keeps working when you switch to another Space, and does not bring its own to the front.
- **Open, read, wait.** `page_open`, `page_navigate`, `page_snapshot`, `page_list`, `page_close`, and `wait_for` with text. Clicking, typing, screenshots and dialogs are refused with a clear message.
- **Take over and Hand back.** While you are in control, the agent's page tools are refused. After Hand back it must read the page again first.
- **An empty profile for each agent,** deleted when its Space closes. You can share one of your profiles in Settings instead, after a confirmation. An agent cannot choose this.
- **Never a second browser.** If the MCP server finds no browser it says so and stops.

## Use it

1. Restart the browser on the new build. A browser that was already running still has the old code.
2. Open `chrome://settings/labs` and turn on "Let agents on this computer use the browser".
3. Build the MCP server once: `bun run build:mcp` writes `dist/cloudchromium-mcp.mjs`. It needs Node 20.13 or later, not Bun.
4. Register it with the agent program, running as the account that runs the browser:

```sh
claude mcp add cloudchromium -- /usr/bin/node /data/code/cloud-chromium/dist/cloudchromium-mcp.mjs mcp --local
```

On this machine the browser runs as `desktop`. For an agent that runs as root, put `sudo -u desktop` in front of `/usr/bin/node`.

With several browsers switched on, add `--browser <id>`. The error message lists the ids.

Then ask the agent to open https://news.ycombinator.com and read it. It calls `task_create`, `page_open`, `page_snapshot`, and `task_stop` when done.

## What was checked in the real browser

The release build ran as `desktop` in a private Sway on Xvfb with a throwaway profile. The bundle ran under `/usr/bin/node` (20.13.1), driven by a script that uses the MCP client library. Pictures are in [e2e/](e2e/).

| Check | Result | Picture |
|---|---|---|
| Off by default | No socket; the MCP server exits with 1 | 02 |
| Turned on in Settings | Socket is 0600 in a 0700 folder; no TCP listener | 03 |
| Agent Space, fixture page | Same window, marked, all 30 links read | 04, 08 |
| Hacker News | All 30 stories in one default snapshot (`hn-snapshot.txt`) | 05 |
| Take over, Hand back | Refused, then a new snapshot is required | 06, 07 |
| Unsupported tools | 11 calls refused; `file:` and `chrome:` addresses too | - |
| Another OS account | `nobody` cannot open the socket; root can, and the browser drops it | - |
| Agent works in the background | Your Space stays on screen | 09 |
| Turned off during a wait | The agent is cut off at once; the socket is gone | 10 |
| Agent Space closed, Stop | The agent is told which; the profile folder is deleted on close | 11, 12 |
| Browser restart | The agent's Space does not come back; a new task works | 13 |
| Sharing a profile | The agent gets its cookies; after switching back it gets none | 14, 14b, 15, 17 |
| Page with an alert | The snapshot fails after 16 s; other pages still work | 18 |
| Task finished | The Space stays open, without marking | 19 |

One browser process ran on the profile at each count, and none was left or started after it was closed. The cookie set in the user's profile was not in the agent's profile, on disk or in requests.

Pictures 14b, 17 and 19 are from the final build. The others are from the build before the last fix, so the menu text in them is the old, cut-off one.

**Fixed during this check:** after sharing a profile, the menu still said "New empty profile", and choosing that entry did nothing, so sharing could not be undone. The browser test `SettingsPage` now covers it.

## Tests

| Suite | Result |
|---|---|
| `cloud_chrome_unit_tests` | 454 passed |
| `browser_tests`: local agent, Spaces, page runtime, agent control, command bar, sync, account, onboarding, Labs | 270 passed |
| `bun test ./services ./packages ./apps/cli ./tests/integration` | 837 passed, 257 skipped, 0 failed |
| `bun tests/integration/local-agent-e2e.ts` | passed |
| `bun run typecheck`, layout check | clean |

The skipped tests were not looked into one by one.

## Not tested

- macOS. It was not built.
- The user's own browsers and profiles.
- An ASan build. `ClientGoneBeforeTheStream` runs the path of the fixed use-after-free but cannot detect it by itself.
- The full `browser_tests` suite.
- A real agent program such as Claude Code. A script called the tools.
- Several agents or several browsers at once by hand.

## Known gaps

- Any program under your account can connect while the switch is on. There is no question for each new agent.
- The agent's profile starts empty but is an ordinary profile, so Google's background cookies appear in it.
- When the browser is ended with SIGTERM (`systemctl stop`) or crashes, the agent's profile and socket stay on disk until the next start, which removes them. Closing the window removes them at once.
- In a shared profile, a link that downloads can save a file in Downloads.
- `wait_for` finds text only within one element, and only in the first 2048 nodes.
- A page with a dialog open cannot be read until you press Take over and close the dialog.
