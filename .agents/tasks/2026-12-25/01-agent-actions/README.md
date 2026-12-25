# Agents that click, type and sign in (steps 1a, 1b, 1c)

Status 2026-12-25: works on Linux. Step 1a is committed (92766f9), signing in (1b and 1c) is not. Nothing is released. The design is in [DESIGN.md](DESIGN.md), what differs from it in its section 12, tool details in `apps/cli/docs/mcp.md`. New tabs, pop-up sign-in, answering dialogs and the activity list are later steps.

## What works now

- **Agents act in their own Space**: click, type, choose from a list, press keys, scroll. The Space is never shown for it, and you keep typing in your own window.
- **No questions.** An agent sends forms, orders and pays without asking you first.
- **A new switch for each profile.** A profile you allowed for reading is off again until you turn on the new switch in Settings > Labs and confirm. With none on, an agent gets an empty profile.
- **Take over, Stop and the switch** end typing in the middle of a word. Take over keeps the task; the agent has to look at the page again after Hand back.
- **Passwords you type in an agent's Space stay hidden from it**, also after "Show password", in the title, the address, links and copies. The agent sees `[hidden]`.
- **Agents sign in with the logins saved in the profile**, without a question. With several accounts the agent picks by your request, otherwise the one used last, and names it.
- **Nothing saved: a card in your window asks you.** It never takes the keyboard; click it or press F6. The agent gets a reference, not the password, and can fill it again on that site, in other tabs and in its later tasks, until it is finished, you press Stop, turn the switch off, close the browser, or 8 hours pass unused. Other agents cannot use it.
- **The save box on the card is not ticked.** Ticked, the password is saved in the profile once the sign-in worked.
- **Codes** are asked for the same way and work once. Old and new password are two questions.
- **Don't sign in** ends the matter for that task. **x** puts the card away and leaves a dot on the Spaces button; **Type it** in the Spaces overview brings it back.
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
| Sign in with a saved login | `page_open` a sign-in page, `page_snapshot`, `sign_in {"usernameRef":"e5","passwordRef":"e7","reason":"To see the order"}`, then `click` the sign-in button |
| The card | The same on a site with nothing saved. Fill in the card, then `secret_status {"waitSeconds":60}`, `page_snapshot`, `sign_in` again |
| A code | `ask_secret {"codeRefs":["e9"],"reason":"The site sent a code"}`, `secret_status`, `fill_secret` with the reference |
| Take over | Open the agent's Space from the Spaces button while it types, press Take over, then Hand back |

## Signing in, checked in the real browser

The final Linux build ran as `desktop` in a private Sway with a throwaway folder and made-up accounts on 13 local https sites under their own names. The tools of the real MCP file were called by a script; the person's part was done with real mouse and key events. Pictures are in [e2e-sign-in/](e2e-sign-in/).

| Check | Result | Pictures |
|---|---|---|
| You save logins the normal way | Offered, saved, filled in for you; the same after a restart | 01 to 03, 62 |
| Agent uses them, Space never shown | No card. Two accounts: a choice, then the named one. Also through login.hotel.example with the login of www.hotel.example | 10 |
| Nothing saved, while you type | Card shown; 528 of 528 characters arrived in your page, which never lost the keyboard | 11 |
| F6, type, Enter | The card is filled in by keyboard alone, nothing of it reaches the page, and the keyboard goes back to the page | 12, 13 |
| The same reference | Used after signing out, in a second tab and in the next task, no new card | |
| Second agent | Gets a card of its own; the first one's reference is `SECRET_GONE` for it | 14 |
| Wrong password | Asked again, the wrong one is not filled again, the right one signs in | 20 |
| Username first; one-time code; code in six boxes | Signed in. A used code is gone, and a page that repeats it shows the agent `[hidden]` | 21 to 23 |
| Old and new password | Two questions; password changed, the new one signs in | 24, 25 |
| Don't sign in; x and the dot | As described above | 30 to 33 |
| Save box not ticked, then ticked | Nothing saved; saved and filled in for you. No save bubble in either | 34 to 39 |
| Two questions, full screen | "1 more waiting"; words only in your own full screen, nothing in a page's | 40 to 45 |
| After a visit to the Space | Saved login, reference and card work, 264 of 264 characters arrived | 50 to 53, 64 |
| Stop; switch off; browser restart | Old reference gone, a new card each time | 54 to 61 |

**Search for the passwords.** The passwords of all 14 accounts, the wrong one, the new one and both codes were searched plain, encoded for addresses, HTML, JSON, base64, UTF-16 and reversed, in all agent answers, the MCP input, output and socket traffic, the browser log and every file of the profile. The encrypted session files were decrypted first. What was found:

- In answers and traffic: only the words "Address Bar" which the test itself sent as search text for `wait_for`.
- In the browser log, twice: the password of the GET form in its address, because the browser ran with `--v=1`. The same line is written for any page of yours.
- In the HTTP cache: the page that repeats the GET password, and the page that repeats the wrong code. Known, see below.
- In `Login Data`, encrypted, as it should be: the five logins you saved, the ticked one, and a second entry of the hotel login for login.hotel.example, which Chromium adds by itself. Not the unticked ones.
- Nothing in history, session, sync, top sites, favicon and shortcut files, or Local State.

**Found and fixed in this check**

- F6 went to the address bar and not to the card, although the card says "Press F6 to type it": the password was typed there and Enter searched the web for it. Now the first F6 goes to the card.
- After an old and a new password were refused as one question, a later card could say wrongly that the site did not accept the last password.

## Acting, checked in the real browser (step 1a)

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

**Automatic tests of 1b and 1c on the final build** (2026-12-25): agent browser tests 163, Spaces, cloud, command bar, find bar and full screen 313, keyboard and focus order 51, all passing; password manager, history, restore and autofill 742 of 748 (6 failures known from before: two `AppSessionRestoreTest`, four `HistorySyncOptinNotShownWhenSyncManaged`); unit tests 296 and 487. TypeScript: 931 passed, 257 skipped, 1 failed (the site build, as below); type check clean.

**Automatic tests of 1a.** Browser tests: agents 121, Spaces and cloud 199, dialogs, files, full screen, sign-in box, downloads, pickers and restore 683, with one failure that was there before (`DownloadTest.DownloadErrorReadonlyFolder`). The agent action tests also passed on Wayland (32). Unit tests: 479, and 73 for tooltips. TypeScript: 895 passed, 257 skipped, 1 failed: the site build does not find `@fontsource-variable/red-hat-display`, which is in `apps/site/package.json` but not installed here (`bun install`).

**Found and fixed in this check**

- On Wayland, the tooltip of a page element the agent's mouse passed brought the agent's Space in front of your window, and your typing went into the agent's page.
- A `mailto:` link replaced the agent's page with an error. Folder pickers and small video windows opened on your screen.
- A form sent just before the agent finished was cancelled.

## Not tested, or not good yet

- **Signing in on real sites:** none tried. Not tried in the real browser either: asking who is there before a saved password is used, "Use the password saved for other", the 8 hours, a certificate error, two profiles switched on, right-to-left and large text, a screen reader. There are no automatic tests either for right-to-left, large text, the screen reader and the button "Use the password saved for other".
- **Five fills of one password in 10 minutes** are the limit for all agents together, also when each one worked. Then the agent is told `TOO_MANY_TRIES`.
- **Sites:** no real site with an account. The signed-in site, shop and booking were local pages. Pages with embedded frames from other sites (payment, sign-in) are out of reach.
- **Systems:** only Linux, in Sway. No macOS build, no GNOME or KDE. X11 only in automatic tests.
- **Old browser with the new tool:** tried against a stand-in, because no old build exists.
- **Screen sharing:** a page that asks for it opens the "Choose what to share" box inside the agent's Space. You see it only on a visit, and the page waits.
- **Hiding has limits:** a password shown changed, split or in a picture is not found, and nothing is remembered after the browser closes. The favicon store, top sites, address bar shortcuts and the HTTP cache are not cleaned.
- Without a display the browser crashes on start instead of ending with its message (`LocalAgentService::Shutdown`). It was so before this work.
- The picture of an agent's Space in the overview can be one page behind.

## For the next parts

- **Popups:** before anything opens a popup, dialog or bubble for an agent's window, check that its `views::Widget` is visible. `aura::Window::IsVisible()` says yes for a hidden Space. The secure card must hang on the person's window, never on the agent's.
- **Held tabs:** `SpaceBrowserService::IsAgentHeldContents` and `IsInUnseenAgentWindow` answer whether to refuse; `ReportAgentRefusal` tells the agent. A new reason needs a line in `apps/cli/src/mcp/errors.ts`.
- **Hide list:** it belongs to the profile and outlives the session. When it is full, a look is refused (`too_many_passwords`); do not drop old values.
- **The switch key** is `cloud_chrome_local_agents_can_act`.
- **Ending:** `ReleaseTabs(session, stop_loads)`: only an agent that finishes by itself keeps its loads. Stop and the switch also drop secrets.
- **New tabs and pop-up sign-in:** a tab that opens must become a held tab (`IsAgentHeldContents`) before its first load, or it gets save bubbles, filling on load, and its address in history and session files. References and hiding go by profile and site, so they work there without more. A question belongs to page, frame and document: closing or reloading that page withdraws it, so do not reload the opener while the pop-up is open.
- **Dialogs:** text of `alert`, `confirm` and `prompt` can repeat a password; pass it through the hide list, as snapshots and answers do.
- **Activity list:** `AgentSignIn` is the one place that fills, asks and is refused. Record site, account and time there, never the value or the reference.
- **Another card or notice** that asks for a key needs its place in the F6 order (`BrowserView::RotatePaneFocusFromView`), with a test that counts the presses.
- **Test it in the real browser on Wayland, after a visit to the Space.** That state found every serious bug of this step.
