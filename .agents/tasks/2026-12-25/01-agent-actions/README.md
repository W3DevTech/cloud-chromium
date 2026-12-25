# Agents that work in your browser

Status 2026-12-26: works on Linux, tried on local test sites and eight public ones. Steps 0 to 1c are committed (92766f9, 2b67d72); steps 2, 3 and the final fixes are not. Nothing is released. The design is in [DESIGN.md](DESIGN.md), what differs from it in its section 12, and every tool in `apps/cli/docs/mcp.md`.

An agent program on your computer, such as Claude Code, gets a Space of its own in your running browser and does a whole job there: open pages, click, type, sign in, send. You keep working in your own window.

## Set it up

1. Restart the browser on the new build.
2. Build the agent tool: `bun run build:mcp` writes `dist/cloudchromium-mcp.mjs`. Always use the tool and the browser from the same build.
3. In `chrome://settings/labs`, turn on "Let agents on this computer use the browser". Then turn on the profile agents may use, and confirm. With no profile on, an agent gets an empty one without your sign-ins.
4. Add the tool to your agent program, as the same user the browser runs as:

   ```sh
   claude mcp add cloudchromium -- node /data/code/cloud-chromium/dist/cloudchromium-mcp.mjs mcp --local
   ```

   With more than one CloudChromium running, add `--browser <id>` at the end; without it the tool lists the ids. Codex and other programs are in `apps/cli/docs/mcp.md`.
   An agent program that runs as another user, such as root on the build machine, has to start the tool as the browser's user (1003 is the number of `desktop`):

   ```sh
   claude mcp add cloudchromium -- runuser -u desktop -- env HOME=/home/desktop XDG_RUNTIME_DIR=/run/user/1003 /usr/bin/node /data/code/cloud-chromium/dist/cloudchromium-mcp.mjs mcp --local
   ```
5. Restart the agent program and ask, for example: "Look up Ada Lovelace on Wikipedia in my browser and tell me when she was born."

What the calls look like. Refs such as `e12` come from `page_snapshot`.

| To see | Calls |
|---|---|
| A search | `task_create {"name":"Look up"}`, `page_open {"url":"https://en.wikipedia.org/"}`, `page_snapshot {}`, `type {"ref":"e12","text":"Tim Berners-Lee","submit":true}` |
| Your sign-ins | `task_create {"name":"Mail","profile":"Work"}`, then as above on a site where Work is signed in |
| Sign in with a saved login | `page_open` a sign-in page, `page_snapshot`, `sign_in {"usernameRef":"e5","passwordRef":"e7","reason":"To see the order"}`, then `click` the sign-in button |
| The card | The same on a site with nothing saved. Fill in the card, then `secret_status {"waitSeconds":60}`, `page_snapshot`, `sign_in` again |
| A code | `ask_secret {"codeRefs":["e9"],"reason":"The site sent a code"}`, `secret_status`, `fill_secret` with the reference |
| Take over | Open the agent's Space from the Spaces button while it types, press Take over, then Hand back |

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
- **New tabs and pop-ups** open as tabs in the agent's Space, at most 20, also a pop-up that signs in with another provider.
- **Alert, confirm and prompt** wait for the agent's answer, for 60 seconds.
- **Told, not shown:** pickers, screen sharing, payment sheets, your clipboard, device choosers, downloads, files, `mailto:` links, sign-in boxes. Also client certificates and installing web apps, and an installed app does not take a link of an agent's page. They are refused and the agent is told of each.
- **What agents did** is listed in Settings > Labs > Local agents: the last 500 lines, until the browser closes, with a button to delete it. Reading, scrolling and the text agents type are not listed. What was stopped half way reads "tried to". Pictures: `shots/activity-*.png`.
- **A visit to an agent's Space** does not make its pages yours: until you click or type in one, it opens, raises and asks nothing on your screen.
- **Pages keep their pace** in a Space nobody sees: an animation takes as long as in your own window, drawn with fewer pictures (about 15 a second).
- An old agent tool with a new browser, or the other way round, stops with a message about versions.

## Public sites, tried 2026-12-26

The final build ran as `desktop` in a private Sway with a throwaway profile. A script called the real MCP file. No account, nothing sent, nothing put in a basket. The Space was not shown while the agent worked. Pictures 36 to 43 in [e2e-real-sites/](e2e-real-sites/).

| Site | Job | Result |
|---|---|---|
| Wikipedia | Search four people, read a birth date, open an article and the menu | Works. At first two of three searches failed, because the page replaces its search box while you type; fixed, then four of four. The end of a very long article cannot be read |
| Hacker News | Open and read a discussion, search | Works. Paragraphs were cut at 160 characters; they are whole now |
| MDN | Search `requestAnimationFrame` and read the page | Works |
| GitHub | Look through the issues of a public project, search, read one | Works |
| Euronews | "Continue without agreeing" in the cookie notice, open and read an article | Works |
| Thomann (shop) | Reject cookies, search, sort by price, open a product, look at the empty basket | Works. The long result list needs `maxLines` 1000 |
| The Guardian | Read the front page and an article | Reading by address works, clicking does not: its "accept or pay" notice is a frame of another site, which agents can neither read nor click. The agent is told so |
| IKEA | Open the home page | Refused by the site's robot protection. Not worked around |

## Your window stays yours, checked on local https sites

The Space was never shown, then shown once by a visit; you typed in your own window all the time.

| Check | Result | Pictures |
|---|---|---|
| Link in a new tab, `window.open`, alert, confirm (no and yes), prompt, leaving a page, pop-up sign-in with another provider and a saved login | All done, the first page is signed in. 399 of 399 characters you typed arrived | 09, 10, 44, 45 |
| The same after a visit | 397 of 397 | 14 to 16, 47 to 49 |
| Pop-up sign-in with nothing saved | The card appears, you keep typing (248 of 248); F6, type, Enter signs in | 11, 11b, 11c, 26, 46 |
| A page that opens 40 windows and many dialogs | One tab opened, dialogs answered one after another, 148 of 148 characters | 12, 18, 50 |
| 21st tab | Refused with `TOO_MANY_TABS` | 27 |
| Take over while it types, with several tabs | Typing stops, other tabs are refused too, Hand back works | 19 to 21 |
| Take over with a confirm open | Answered "Cancel" | 22, 23 |
| Stop with 13 and 20 tabs, and with two dialogs open | Everything ends, dialogs answered "Cancel", the agent is told | 24, 27 to 29, 31, 32 |
| The list in Settings | 156 lines agree with what happened, with "tried to" for what was cut short. No password, no typed text. "Delete list" empties it | 34, 35, 51 |
| Both made-up passwords | In no answer to the agent and not in the browser log | |
| Start without a display | Ends in 0.2 s with exit code 1 and a message, no crash file; the same profile starts normally afterwards | |

**Found and fixed in this check:** pages nobody sees ran at one frame a second on Wayland, so a half-second animation took 26 seconds; the replaced search box; paragraphs cut short; the unclear message for a click covered by another site's frame. Details in DESIGN section 12.

## Automatic tests on the final source

| Suite | Result |
|---|---|
| Agent browser tests | 174 passed |
| Spaces, cloud, automation | 282 passed, 3 skipped |
| Unit tests | 487 passed |
| Link capturing | 153 passed, 4 skipped |
| Web app install, app banners, client certificates | 277 passed, 1 skipped |
| Dialogs and settings | 171 passed, 9 failed, all known: 8 `AccountSettingsPagePixelBrowserTest` wait for a page this fork replaces, and `ShowEditProfileBrowserTest.OpensDialogOrSettingsPage/SettingsPage`, which this work does not touch (not run on a build without it) |
| `bun test ./services ./packages ./apps/cli ./tests/integration` | 958 passed, 257 skipped, 1 failed: the site build, because a font package is not installed here |
| `tests/integration/local-agent-e2e.ts` on X11; `bun run typecheck` | Passed; clean |

The `CloudAccount*` tests can fail when another program holds port 49152, which the sign-in of the browser itself also needs. 16 did in one round and passed in the next.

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


**Found and fixed in this check**

- On Wayland, the tooltip of a page element the agent's mouse passed brought the agent's Space in front of your window, and your typing went into the agent's page.
- A `mailto:` link replaced the agent's page with an error. Folder pickers and small video windows opened on your screen.
- A form sent just before the agent finished was cancelled.

## Not tested

- **Real sites with an account.** None: no sign-in, order or message on a real site.
- **Systems.** Only Linux in Sway by hand. X11 only by automatic tests. No macOS build, no GNOME or KDE.
- **Sign-in extras in the real browser:** asking who is there before a saved password is used, "Use the password saved for other", the 8 hours, a certificate error, two profiles switched on, right-to-left and large text, a screen reader. The last three and that button have no automatic test either.
- **An old browser with the new tool:** tried against a stand-in only.

## Known gaps

- **Frames of other sites** cannot be read or clicked: some cookie notices, payment and sign-in frames. The agent can open a page by address or ask you to take over.
- **Very long pages** are read only up to 2,048 elements.
- **Robot protection** refuses the browser on some sites. Agents do not get around it.
- **Finished agent Spaces stay open** until you close them, and there can be 12 Spaces in all.
- **"5 agents are connected" in Settings counts tasks.** One program with two open tasks counts as two.
- **When you visit a Space**, you see the tab opened last, not always the one the agent works in, and a dialog that waits for the agent is not shown to you. The picture in the overview can be one page behind.
- **Five fills of one password in 10 minutes** without a sign-in seen to work end with `TOO_MANY_TRIES`, so that the account is not locked.
- **Hiding passwords has limits:** one shown changed, split or in a picture is not found, and nothing is remembered after the browser closes. Favicon store, top sites, address bar shortcuts and the HTTP cache are not cleaned.
- **Work in the background costs power:** eight agent Spaces used about a quarter of one core without a graphics card, and a page that never stops moving adds about a tenth.

## What comes later

1. With the release: change the sentence on the home page that says agents cannot click or type (`apps/site/src/components/home/AgentDemo.astro`).
2. Step 4: payment, sign-in and cookie frames of other sites, then card numbers.
3. Step 5: uploading files, then downloads.
4. Each its own decision: screenshots, new passwords made by the browser, saved cards and addresses, a list kept on disk.

## For the next parts

- **Popups:** before anything opens a popup, dialog or bubble for an agent's window, check that its `views::Widget` is visible. `aura::Window::IsVisible()` says yes for a hidden Space. The secure card must hang on the person's window, never on the agent's.
- **Held tabs:** `SpaceBrowserService::IsAgentHeldContents` and `IsInUnseenAgentWindow` answer whether to refuse; `ReportAgentRefusal` tells the agent. A new reason needs a line in `apps/cli/src/mcp/errors.ts`.
- **Hide list:** it belongs to the profile and outlives the session. When it is full, a look is refused (`too_many_passwords`); do not drop old values.
- **The switch key** is `cloud_chrome_local_agents_can_act`.
- **Ending:** `ReleaseTabs(session, stop_loads)`: only an agent that finishes by itself keeps its loads. Stop and the switch also drop secrets.
- **New tabs and pop-up sign-in** (built): a tab that opens must become a held tab (`IsAgentHeldContents`) before its first load, or it gets save bubbles, filling on load, and its address in history and session files. References and hiding go by profile and site, so they work there without more. A question belongs to page, frame and document: closing or reloading that page withdraws it, so do not reload the opener while the pop-up is open.
- **Dialogs:** text of `alert`, `confirm` and `prompt` can repeat a password; pass it through the hide list, as snapshots and answers do.
- **Activity list:** `LocalAgentService::Record` is the one way in; a command that reached the page is listed by `FinishRunning`. A new command sets `RunningCommand::did` before it sends anything, never with a value, a reference or a page's message.
- **Another card or notice** that asks for a key needs its place in the F6 order (`BrowserView::RotatePaneFocusFromView`), with a test that counts the presses.
- **Test it in the real browser on Wayland, after a visit to the Space.** That state found every serious bug of this step.
