# Agent Spaces: named, reused, in profiles you allow, with quiet notices

Status 2026-12-25: works on Linux. Not committed or released. The design is in [DESIGN.md](DESIGN.md); tool details are in `apps/cli/docs/mcp.md`. It builds on [../02-local-agent-space](../02-local-agent-space/README.md).

## What it does

- **One Space per task name.** A new name opens a new Space. The same name (upper and lower case and extra spaces do not matter) continues in the Space that is already open, also from another agent program once the first one has left.
- **The browser never switches to it.** You keep typing where you are. A small line under the Spaces button says `Agent started "Book the 9am train" · Work` and goes away after 4 seconds.
- **Profiles you allow.** Settings > Labs > Local agents has a switch for each profile, all off at first. Turning one on asks for confirmation. Agents see the names of those that are on, and use them with your sign-ins. If none is on, an agent gets an empty profile that is deleted with its Space.
- **An agent that names a profile that is off** gets the same answer as for a name that does not exist.
- **Turning a switch off** ends the agents in that profile at once, even in the middle of a wait.
- **Needs you.** Only when an agent asks for you, a card appears beside the Spaces button, with its reason and Open Space. Dismiss it and a dot stays on the button. Several agents share one card. In the Space, press Hand back when you are done.
- **Your Space stays yours.** If you used an agent's Space after it finished, or pressed Stop, an agent with that name has to wait until you press Hand back.
- **Nothing pops up from a hidden agent page:** no alert, permission question, sign-in box, download, popup or default-browser bar.
- Clicking, typing and screenshots by local agents are still refused.

## Try it

1. Restart the browser on the new build, and run `bun run build:mcp`. Restart the agent program too. An old browser with the new MCP file, or the other way round, gives a message about versions.
2. Open `chrome://settings/labs`, turn on "Let agents on this computer use the browser", and then a profile if you want.
3. Give the agent these calls, or ask for them in words:

| To see | Calls |
|---|---|
| Start, not shown | `task_create {"name":"Book the 9am train"}`, `page_open {"url":"https://news.ycombinator.com/"}`, `page_snapshot {}` |
| Same Space again | `task_stop {}`, `task_create {"name":"book the 9am train"}`, `page_snapshot {}` |
| Profiles | `profile_list {}`, `task_create {"name":"Compare prices","profile":"Work"}`, `task_create {"name":"Look around","emptyProfile":true}` |
| Needs you | `request_takeover {"reason":"Please sign in to the train site, then press Hand back"}`, `control_status {"waitSeconds":25}`, then `page_snapshot {}` |

Without `profile`, the agent gets the profile that is on and that you used last. A name keeps the profile it began in.

## Checked in the real browser

The Linux build ran as `desktop` in a private Sway with a throwaway folder and three profiles: Personal, Work and Shop. A script called the tools of the real MCP file under Node 20. Pictures are in [e2e/](e2e/). Pictures 13 and 37 to 45 are from the final build. The others are from the build before the two last fixes (password dots, "Empty profile" cut off).

| Check | Pictures |
|---|---|
| Everything off at first; the agent gets an empty profile | 01 to 05 |
| Work turned on with its confirmation; the agent has its cookie | 06 to 09 |
| Start line while typing: 193 of 193 characters arrived, no switch, no window event; the line goes away | 10, 11 |
| Hacker News read without being shown: 30 stories | `e2e/hn-snapshot.txt` |
| Card, two agents, dismissed with the dot left, overview | 12 to 15 |
| Opened, handed back, asked again, you sign in, the agent goes on | 16 to 19, 21 |
| You used the Space: the next agent waits for you | 20, 44 |
| Several profiles on; one turned off during a wait | 22 to 26 |
| Hidden page asks for permissions, HTTP sign-in, download, alert | 27 to 29 |
| Restart: your tabs are back, the agents' Spaces are gone | 30 |
| An agent used a closed profile; its three tabs are there after a restart | 31 to 36 |
| Dark: line, card, overview, profile menu, settings, bar | 37 to 39, 41 to 44 |
| Narrow window (700 px, the smallest with the sidebar open) | 40 |
| A link from another program opens in your window, not in the agent's | 45 |

One main browser process ran at every count.

## Tests

All on the final build.

| Suite | Result |
|---|---|
| `cloud_chrome_unit_tests` | 468 passed |
| `browser_tests`: `LocalAgent*`, `AgentNotice*`, `SessionRestoreTest` | 132 passed |
| `browser_tests`: Spaces, command bar, agent control, cloud tabs and launcher, onboarding, settings, Labs, find bar, external links (420) | 416 passed, 4 failed. Those 4 passed alone, but one of them, `CloudLauncherBrowserTest.TheDeadlineNamesTheCause`, failed 1 of 5 and then passed 20 of 20. An earlier full run failed 2 other tests, which also passed alone. Unstable under load. |
| `browser_tests`: page runtime, snapshot, page actions, Cloud* | 25 passed |
| `browser_tests`: `ProfileMenu*`, `DownloadTest`, settings (340) | 247 passed, 89 failed, 4 crashed; see below |
| `bun test ./services ./packages ./apps/cli ./tests/integration` | 877 passed, 257 skipped, 0 failed |
| `bun tests/integration/local-agent-e2e.ts` | passed |
| `bun run typecheck`, layout check | clean |

The profile menu failures: 92 are `ProfileMenu*` tests, mostly counts of the Google sign-in items that this product leaves out, and one is `DownloadErrorReadonlyFolder`, which needs a folder root cannot write to. The new menu line is not added while local agents are off, as in those tests. So they look older than this work, but this was not compared with a build without it.

## Not tested

- macOS. It was not built.
- Your own running browsers and profiles.
- A real agent program such as Claude Code. A script called the tools.
- A real screen reader, F6, reduced motion and right-to-left names, by hand.
- Camera and microphone questions: this machine has neither.
- Deleting, renaming or locking a profile while an agent works in it, by hand.
- Popup, app and minimised windows, by hand.
- That the default-browser bar shows in your own windows but not in the agent's: neither showed it in this run, so only a browser test covers it.

## Known gaps

- While a profile's switch is on, any program under your account can read pages as you in that profile. There is no question for each program.
- A page in an agent's Space keeps running after the agent has finished, until the Space is closed.
- Agents' Spaces do not come back after a restart, also those in your own profiles. The pages stay in that profile's history.
- After an agent's Space was shown and hidden again, animations on its page pause on Wayland. Loading and reading go on.
- After SIGTERM or a crash, the empty profiles of agents stay on disk until the next start.
- A long task name is cut on the card and in the overview; the tooltip has the full name.
- Settings search does not find the Labs page.
