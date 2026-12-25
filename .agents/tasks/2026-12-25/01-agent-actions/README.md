# Agents that click and type (step 1a)

Status 2026-12-25: works on Linux. Not committed or released. The design is in [DESIGN.md](DESIGN.md), tool details in `apps/cli/docs/mcp.md`. Saved logins, the secure card, new tabs, answering dialogs and the activity list are later steps.

## What works now

- **Agents act in their own Space**: click, type, choose from a list, press keys, scroll. The Space is never shown for it, and you keep typing in your own window.
- **No questions.** An agent sends forms, orders and pays without asking you first.
- **A new switch for each profile.** A profile you allowed for reading is off again until you turn on the new switch in Settings > Labs and confirm. With none on, an agent gets an empty profile.
- **Take over, Stop and the switch** end typing in the middle of a word. Take over keeps the task; the agent has to look at the page again after Hand back.
- **Passwords you type in an agent's Space stay hidden from it**, also after "Show password", in the title, the address, links and copies. The agent sees `[hidden]`.
- **Closed to agents:** browser settings, password pages, the web store, the CloudChromium account page, files on disk, and links or redirects to them.
- **Told, not shown:** new tabs, pop-ups, pickers, downloads, files, `mailto:` links, sign-in boxes. An alert is closed, and a confirm gets "no". The agent is told of each.
- An old agent tool with a new browser, or the other way round, stops with a message about versions.

## Try it

1. Restart the browser on the new build, run `bun run build:mcp`, and restart the agent program.
2. In `chrome://settings/labs`, turn on "Let agents on this computer use the browser", then a profile, and confirm.
3. Ask in words, or use these calls. Refs such as `e12` come from `page_snapshot`.

| To see | Calls |
|---|---|
| A search | `task_create {"name":"Look up"}`, `page_open {"url":"https://en.wikipedia.org/"}`, `page_snapshot {}`, `type {"ref":"e12","text":"Tim Berners-Lee","submit":true}` |
| Your sign-ins | `task_create {"name":"Mail","profile":"Work"}`, then as above on a site where Work is signed in |
| Take over | Open the agent's Space from the Spaces button while it types, press Take over, then Hand back |

## Checked in the real browser

The final Linux build ran as `desktop` in a private Sway with a throwaway folder. A script called the tools of the real MCP file. Everything that sends something ran on local test pages; Wikipedia was only searched and read. Pictures are in [e2e/](e2e/).

| Check | Result | Pictures |
|---|---|---|
| Old reading permission | Work off, not offered, refused by name; on only after the confirmation | 01 to 03 |
| Space never shown: booking over three pages, shop with menu, basket and order, Wikipedia search | One booking, one order, article opened. Meanwhile 1814 of 1814 characters you typed arrived; no window change | 04 to 07 |
| The same after a visit to the Space | The same numbers | 08 to 12 |
| Take over at character 79 of 200 | Last page event 0.34 s after the press | 13 |
| You sign in to local mail and type a password; the agent clicks "Show password" and signs in | The password appears in no answer. The pictures show it, because you may see it | 14 to 18 |
| Mail on the site already signed in | Sent once, as you | 19 |
| Alert, confirm, prompt, date, list, colour, file, download, pop-ups, print, full screen | Nothing on your screen, date and list set, the others refused | 19, 20 |
| Form sent just before the agent finished | Arrived | 21, 22 |
| Stop at character 75 of 200 | Last page event 0.35 s after the press | 23, 24 |
| Switch off at character 76 of 200 | Last page event 0.36 s after the press; profile gone for the agent | 25 to 28 |

**Automatic tests.** Browser tests: agents 121, Spaces and cloud 199, dialogs, files, full screen, sign-in box, downloads, pickers and restore 683, with one failure that was there before (`DownloadTest.DownloadErrorReadonlyFolder`). The agent action tests also passed on Wayland (32). Unit tests: 479, and 73 for tooltips. TypeScript: 895 passed, 257 skipped, 1 failed: the site build does not find `@fontsource-variable/red-hat-display`, which is in `apps/site/package.json` but not installed here (`bun install`).

**Found and fixed in this check**

- On Wayland, the tooltip of a page element the agent's mouse passed brought the agent's Space in front of your window, and your typing went into the agent's page.
- A `mailto:` link replaced the agent's page with an error. Folder pickers and small video windows opened on your screen.
- A form sent just before the agent finished was cancelled.

## Not tested, or not good yet

- **Sites:** no real site with an account. The signed-in site, shop and booking were local pages. Pages with embedded frames from other sites (payment, sign-in) are out of reach.
- **Systems:** only Linux, in Sway. No macOS build, no GNOME or KDE. X11 only in automatic tests.
- **Old browser with the new tool:** tried against a stand-in, because no old build exists.
- **Screen sharing:** a page that asks for it opens the "Choose what to share" box inside the agent's Space. You see it only on a visit, and the page waits.
- **Hiding has limits:** a password shown changed, split or in a picture is not found, and nothing is remembered after the browser closes. History and tab sync are not cleaned yet (1b).
- The switch already says agents can use saved passwords. That comes with 1b.
- Without a display the browser crashes on start instead of ending with its message (`LocalAgentService::Shutdown`). It was so before this work.
- The picture of an agent's Space in the overview can be one page behind.

## For the next parts

- **Popups:** before anything opens a popup, dialog or bubble for an agent's window, check that its `views::Widget` is visible. `aura::Window::IsVisible()` says yes for a hidden Space. The secure card must hang on the person's window, never on the agent's.
- **Held tabs:** `SpaceBrowserService::IsAgentHeldContents` and `IsInUnseenAgentWindow` answer whether to refuse; `ReportAgentRefusal` tells the agent. A new reason needs a line in `apps/cli/src/mcp/errors.ts`.
- **Filling a secret:** `AgentActions::FillSecret` exists and is tested in a hidden window, but nothing calls it yet. Put the value into the `SecretHideList` (`local_agent/agent_secrets.h`) before the fill.
- **Hide list:** it belongs to the profile and outlives the session. When it is full, a look is refused (`too_many_passwords`); do not drop old values.
- **The switch key** is `cloud_chrome_local_agents_can_act`. Its text already covers saved passwords, so 1b needs no new question.
- **Ending:** `ReleaseTabs(session, stop_loads)`: only an agent that finishes by itself keeps its loads. Stop and the switch must also drop secrets.
- **The program id** of section 5 is not in the session request yet; it comes with 1c, and changes both sides.
- **Tools** are named in the texts for agents only once they work. Until 1b, a sign-in goes to `request_takeover`.
- **Test it in the real browser on Wayland, after a visit to the Space.** That state found every serious bug of this step.
