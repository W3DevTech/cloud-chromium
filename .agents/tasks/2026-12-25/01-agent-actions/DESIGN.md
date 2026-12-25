# Agents that can click and type

Status: design for approval, 2026-12-25, revised after two reviews. Nothing is built. Builds on `../../2026-12-24/03-agent-space-notices/DESIGN.md` (commit a3f6bd4), called "03" below; what is not mentioned here stays as it is there.

## For you to decide

Today an agent can open and read pages in its own background Space. This lets it also press buttons and fill in fields, but only where you say so. The browser still never switches to the agent's Space, and no other browser opens.

**What you will see**

1. **A second switch for each profile** in Settings > Labs > Local agents, off at first, separate from reading. Empty profiles have their own.

   > **Let agents click and type in "Work"?**
   > Any program on this computer can then use the sites you allow as if it were you. The browser asks you about each site, and before steps it recognizes as serious. It cannot recognize all of them.
   > [ Cancel ] [ Let agents click and type ]

2. **One question for each site in each task**, on the small card beside the Spaces button.

   > **An agent wants to click and type on trains.example**
   > It calls its task "Book the 9am train" · Work
   > Say no if you did not just ask an agent for this.
   > [ Don't allow ] [ Allow for this task ]

3. **A question before a serious step.** The card says what and where: "press "Send" on mail.example", with **Don't allow** and **Open Space**. **Allow once** is only in the agent's Space, with the page in front of you, next to what will be sent. It counts for that one step.

4. **Take over and Stop**: the browser sends no further click or key. The page may still finish what an earlier click started.

| On its own, on a site you allowed | Only after your yes | Never; you do it |
| --- | --- | --- |
| Follow links, open menus, fill in fields, choose dates and options, search, add to basket, refuse cookies | Steps recognized as paying, sending, posting, sharing, deleting, agreeing, signing in through another site, or changing account settings; most other forms that send data | Passwords, card numbers, one-time codes, passkeys, files, downloads, camera or location, this browser's settings |

**How often it asks** (our estimate, not measured; goal: at most three in a normal task)

| Search | Put in basket | Send a mail | Fill in a form | Change a booking |
| --- | --- | --- | --- | --- |
| 1 to 2 | 1 to 2 | 2 | 2 to 4 | 2 to 3, and 1 more if you must sign in |

**What the browser cannot protect you from**

- **It can miss a serious step.** It goes by the words on a button and by how a page sends data. A picture button or an unusual word can send, buy or delete without a question.
- **It can change your settings** on a site you allowed, such as mail forwarding or who can see a file, sometimes without a question.
- **Opening a page can itself do something**, also on sites you did not allow, and can carry away what the agent read. A no does not prevent every other way.
- **A page can trick the agent**, and many sites save or send text while it is typed.
- **It may not see who a message goes to**, or all of what is sent. Check the page before you say yes.
- **An agent that can read your mail** in one profile can use a login link from it to sign in as you in an empty profile.
- **Another program can pretend to be your agent**, copy its task name, or press the buttons for you.

Good advice: use a separate profile for agents, without your bank or main mail.

**Your decisions**

1. Who types passwords, card numbers and codes? **Recommended: only you.** Stricter than "the agent asks first".
2. May an agent press the final pay button after your yes, with the page open? **Recommended: yes.** Otherwise you always press it.
3. One question for each site and task? **Recommended: yes.** It is the strongest protection here.
4. What does the first release cover? **Recommended: your own and empty profiles together**, in English plus the languages you name. Empty profiles alone could do little more than search and fill in public forms. Not in it: screenshots, file upload, card forms from another company, menus that open only while the pointer rests on them.

Unless you say otherwise: when unsure about a form, it asks; "What agents pressed, filled in and opened" is a list kept only until the browser closes.

---

# Engineering

Paths: `cc/` = `chrome/browser/cloud_chrome/`, `views/` = `chrome/browser/ui/views/cloud_chrome/`, both in `/data/chromium-160/src`; other `chrome/`, `content/`, `components/`, `services/`, `third_party/` paths are there too. `mcp/` = `apps/cli/src/mcp/` in this repo. Claims come from reading, not running. **VERIFY** means not confirmed.

## 1. What we defend, and against whom

- **Assume the agent has been talked into something** by a page on an honest site. This is the main case. Its own statements can only make the browser stricter, never looser.
- **A hostile page** can already use the person's cookies on its own site without any agent. What it gains from an agent is a real user gesture (section 6) and the agent's text. On a hostile site the site question is the defence; button names there prove nothing.
- **Another program of the account** can use the connection (02 DESIGN, section 1.3), copy a task name and, on X11, may click our own buttons. Not defended, and said to the person. 02 DESIGN line 611 calls a question for each agent the one real protection. We leave it out: the program behind the socket is usually a shared runtime such as `node`, so its path says little, and `clientPid` is sent by the client itself (`cc/local_agent/local_agent_protocol.cc:121`). The site question now applies to every session and profile, so an unknown program cannot act without one yes. A path taken from the socket peer can be added later as a hint.
- **A taken-over renderer** can lie about its own page. Therefore permission, site and approval live in the browser process.

## 2. Permission

- New `ProfileAttributesEntry` boolean `cloud_chrome_local_agents_can_act`, default false, beside `kLocalAgentsAllowedKey` (`chrome/browser/profiles/profile_attributes_entry.cc:64`, `:464`, `:781`), with its own observer call. Same reasons as 03 section 2A.1.
- Empty profiles: Local State preference `cloud_chrome.local_agent_empty_can_act`, default false, shown as a row "Empty profiles". Its confirmation: "Let agents click and type in empty profiles? Any program on this computer can then act on sites you allow there. These profiles start without your sign-ins. But an agent that can read your mail in another profile can use a login link from it to sign in here as you."
- `MayAct(profile)` = `IsAvailable(profile)` (`cc/local_agent/local_agent_profile.cc:60`) and the new value. Checked at admission **and** immediately before input is sent. Turning reading off turns acting off too; turning it on again does not bring acting back.
- Only the Settings handler writes it, with the same refusal of agent-held pages (`chrome/browser/ui/webui/settings/cloud_local_agent_handler.cc:109-137`).
- **Turning off** cancels the running action and any open question and forgets the allowed sites. The session goes on reading; `RevokeProfile` (`cc/local_agent/local_agent_service.cc:648`) is not used, as it ends sessions.
- **Migration:** none. Nobody gets the new permission from an old one.

## 3. Protocol 3 and tools

`kProtocolVersion` (`cc/local_agent/local_agent_protocol.h:23`) and `LOCAL_PROTOCOL_VERSION` (`mcp/local-connection.ts:17`) become 3. Mismatch works as today.

Commands use the names in `packages/contracts/src/element.ts`: `page.element_snapshot`, `_click`, `_fill`, `_select`, `_press`. Locally, targets are refs only; selectors and coordinates are refused.

| Addition | Meaning |
| --- | --- |
| `canAct` in the create answer, profile list and control view | Whether the switch is on |
| `purpose` on click and press: `pay`, `send`, `delete`, `sign_in`, `settings`, `other_lasting` | The agent's own warning. Forces a question |
| Receipt refusal `approval_needed` with `askId`, `kind` | Nothing was done; the person is being asked |
| `action.get {askId, waitMs}` (at most 25 s), `action.withdraw {askId}` | `waiting`, `done` with receipt, `denied`, `page_changed`, `expired`, `withdrawn` or `unknown` |
| New errors | `ACTING_NOT_ALLOWED`, `SITE_NOT_ALLOWED`, `PERSON_ONLY`, `ASK_OPEN`, `ADDRESS_REFUSED`, `RELOAD_FIRST`, `TOO_FAST`, `TOO_MANY_QUESTIONS` |

Tools: `click`, `type`, `select_option` and `press_key` work locally (lift `localRefusal`, `mcp/session.ts:204`). `page_snapshot` returns refs. One new local tool, `action_status {askId, waitSeconds, withdraw}`. No tool call stays open while the person thinks. `type` with `submit` stays two commands, so Take over can fall between them. A key command has no target today (`mcp/session.ts:1992`); section 4 says which element it is judged by.

`Admit()` (`cc/local_agent/local_agent_protocol.cc:273`) checks phase and epoch, not which method. The service's method list (`local_agent_service.cc:2196-2213`) stays closed by default; new methods go through one `CheckAct()`. `ReceiptCache` compares whole request bodies (`:1973`); for fill, keep a digest so typed text does not linger.

**Instructions** (guidance only): act only for what the user asked; set `purpose` when a step commits the user, whatever the button says; refuse cookies rather than accept them; after a "no", do not look for another way; after `unknown`, look before repeating; wait for the page's answer before finishing; call `request_takeover` for `PERSON_ONLY`.

## 4. First set of actions

| Allowed | Refused in the first version |
| --- | --- |
| Left click on a ref | Coordinates, double or right click, drag, hover alone |
| Fill a text field or editable area, replacing its content, at most 20,000 characters | Password, card and code fields |
| Set a date, time, month or `<select>` value without opening it, with input and change events | Home-made calendars and lists, except through ordinary clicks |
| Tab, Shift+Tab, Escape. Backspace only with a text field focused. Arrows only in lists, menus and options | Letters and Delete as keys: sites use them as shortcuts. Backspace elsewhere can delete a selected item |
| Enter and Space, judged as below | Screenshots, page scripts, page dialogs, file choice, downloads |

**Enter and Space** act on whatever has focus. `Describe` returns that element; on a button, link, checkbox or option the key is judged as a click on it. `Act` sends nothing if focus has moved.

**Frames.** Actions reach only the main frame and frames with the same origin, which is all the snapshot shows (`cc/automation/native_page_runtime.cc:1000`). Before each key and after each Tab, check that the focused frame's origin is the approved one. If not, send nothing more, put focus back and answer `PERSON_ONLY`. This matters because frames of one site but different origins can share a process and widget. A target in another site's frame, typically a card form, is `PERSON_ONLY` too.

## 5. How an action runs in a window nobody sees

**Choice: a small renderer class of our own**, `chrome/renderer/cloud_chrome/agent_actions.{h,cc}`, with a Mojo interface `Describe`, `Act`, `Cancel`. It sends real events through `WebWidget::HandleInputEvent`, as upstream's actor tools do (`chrome/renderer/actor/click_dispatcher.cc`).

| Alternative | Why not |
| --- | --- |
| The unwired DevTools and AX executors in `cc/automation/` | The check and the input would be in different processes, with a gap between them |
| Upstream's `ToolExecutor` as it is | It logs typed text and keys (`chrome/renderer/actor/type_tool.cc:366-368`, `:610-612`); no password check; tied to actor tasks and a feature flag |

Order for each action:

1. **Browser:** switch on, phase and epoch right, address allowed, site allowed, no question in the way (section 8), rate limit.
2. **Renderer, `Describe`:** finds the node and returns facts: role, name, tag, input type, `autocomplete`, link target, the form's default button, which kinds of field the form holds, the page's heading, and a digest of the form: field values, hidden fields, action address, method and button overrides.
3. **Browser:** decides `go`, `ask` or `person only` (section 7).
4. **Browser:** repeats step 1, then sends `Act` with the expected facts.
5. **Renderer, `Act`:** for a click, sends a mouse move first and waits 5 ms. Then, in one task, it compares the facts, checks that the node is connected, enabled and really hit at that point, and sends mouse down. Any difference: nothing pressed, `changed`. Mouse up follows after 5 ms.

These are upstream's delays (`chrome/common/chrome_features.cc:511-513`, `components/actor/core/actor_features.cc:272`). Comparing after the move also covers a page that changes itself when the pointer arrives. `Cancel` and every other end between down and up sends the release, as upstream does, so no press is left hanging.

Refs are the DOM node id plus the document token. Accessibility ids equal DOM node ids for nodes in the DOM (`third_party/blink/renderer/modules/accessibility/ax_object_cache_impl.cc:1559`); generated ones get no ref. Fill inserts the text as one edit, so line breaks never press Enter, and reads the field back.

**Focus.** In a page without focus, Blink moves the focused element but sends no focus or blur event (`third_party/blink/renderer/core/dom/document.cc:6077`, `:6195`), so checks on blur and lists that open on focus do not work. We use Blink's focus emulation (`FocusController::SetFocusEmulationEnabled`, `third_party/blink/renderer/core/page/focus_controller.cc:2075`), today reached only through DevTools (`content/browser/devtools/protocol/emulation_handler.cc:1054`), by a small route of our own. It changes only the page's idea of focus, never the window's or the person's (**VERIFY**, with the person typing elsewhere). It is held from the first action until the agent stops holding the tab, **not only during each action**: switching it off sends blur to the element and window (`focus_controller.cc:2034`, `:1146`), which would close a list between two actions. It ends before Take over is shown; the blur this causes runs while the guards of section 6 still hold.

**User gestures.** Chromium has a feature, `TrustedUserActivationTriggers`, that accepts a gesture only if the browser itself sent the input (`content/browser/renderer_host/frame_tree_node.cc:913`). It is only "experimental" now (`third_party/blink/renderer/platform/runtime_enabled_features.json5:7615`). Once on, our clicks would lose their gesture in the browser process, and input would have to go through the browser or be announced by it (`render_widget_host_impl.cc:4846`). Check at every Chromium update.

**VERIFY first, before anything else is built** (step 0), on X11 and Wayland, in two equal cases: a window **never shown**, and one **shown and then hidden again**. The second is the normal state after every approval, and pages are known to pause there on Wayland (03 README, "Known gaps"); patch 0870 covers only windows never shown and probably has to be extended first. Check: events arrive; hit testing works without frames being drawn; a field that validates on blur and a list that opens on focus; menus, hover menus and script-heavy pages; `<select>` and dates; gestures with the feature above on and off. If either case fails, stop and redesign.

## 6. Closing what a real click opens

While the agent holds the tab, `IsAgentHeldContents` (`cc/spaces/space_browser_service.cc:801`) must also stop these:

| What | Today | Change |
| --- | --- | --- |
| Permission questions, downloads, external programs | Refused (`chrome_permissions_client.cc:1171`, `chrome_download_manager_delegate.cc:2568`, `chrome_content_browser_client.cc:7798`) | None |
| Pop-ups | Refused only while unseen (`chrome_content_browser_client.cc:4623`) | Refuse; the result says so |
| File chooser | Only upstream actor tasks are blocked (`MaybeInterceptFileChooser`, called in `chrome/browser/file_select_helper.cc`) | Same block for our tabs; also `IsFileSystemAccessApiFilePickerAllowed` |
| Passkeys | Same: `ShouldDisallowCredentialRequest` (`chrome_content_browser_client.cc:10159`), also behind a flag | Add our tabs without the flag |
| Sign-in through the browser (FedCM) | The hook above covers only passkeys. Automatic sign-in is stopped for actor tasks only (`chrome/browser/webid/federated_identity_auto_reauthn_permission_context.cc:56`) | Add our tabs there. Refuse its dialog too, at `CreateIdentityRequestDialogController` (`chrome_content_browser_client.cc:9073`). **VERIFY** that this ends the request |
| "Leave this page?" | App-wide dialog. `ShouldSkipBeforeUnloadDialog` (`:10179`) covers actor tasks, behind a flag | Add our tabs without the flag. Unsaved text in the agent's page is lost |
| Saved passwords | A gesture releases a prefilled password to the page (`components/autofill/content/renderer/password_autofill_agent.cc:742`) | `IsActorTaskActive()` (`chrome_password_manager_client.cc:1961`) also true for our tabs, which stops filling on load (`password_form_filling.cc:273`) |
| Payment sheet | Refused in an inactive window (`components/payments/content/payment_request.cc:469`), not when the person is watching | Refuse |
| Autofill lists, clipboard, full screen, printing, picture in picture, extension installs | No guard found | **VERIFY** each with a test page; refuse at its delegate |

**After the agent.** `IsHeldByLocalAgent` turns false when the session ends in a Space the person has seen (`space_browser_service.cc:767-790`), yet page timers go on. So each tab the agent acted in carries a mark. While it is there, these guards and the POST hold stay, however the session ended. It goes when the person has control and interacts with that page, or reloads or leaves it. At that moment, clear the page's user gesture before the guards lift (`kClearActivation`, `third_party/blink/public/mojom/frame/user_activation_update_types.mojom`; **VERIFY** it is reachable from here).

## 7. When the browser asks

### 7.1 Enforced by the browser

| Rule | Certain? |
| --- | --- |
| Switch off: no input at all | Yes |
| First action on a site in this task: ask for the site | Yes |
| Password, card or code field: never filled. Tests: `type=password`, a field that ever was one, `autocomplete` values, autofill's card guess | Good for ordinary fields. A home-made masked field gets through |
| Press in a form that already holds a password or card number: ask | As good as the line above |
| **A tab the agent acted in sends a POST navigation**: held until answered | Yes for navigations. **Not** for data sent by scripts, nor for GET |
| **Sign-in through another site** (below): ask | Known providers and usual addresses only |
| A listed word on the pressed element, a link, a checkbox, switch or select, its chosen option, or the form's default button on Enter: ask | **A guess** |
| Enter in any editable field: ask, unless it is `type=search`, `role=searchbox`, or its form's default button is a listed search word | The key is certain, the meaning is a guess |
| The agent set `purpose`: ask | Only as honest as the agent |

**The POST rule.** From the first agent action in a tab, every POST navigation in it is held: all frames, later documents, redirects, whichever document starts it. This ends only as in section 6. We follow the tab and not the starting document because a click in one document can make another one post. It is registered like `cc/cloud_tabs/cloud_tab_navigation_throttle.cc`, but that throttle only cancels or proceeds; holding needs `DEFER` and a later `Resume` (`content/public/browser/navigation_throttle.h:53`, `:242`). **VERIFY** holds of minutes, a second submit meanwhile, and what the page shows.

A POST passes without a (further) question only in these cases, each used once and gone after 5 seconds:

- **The approved step.** It is the submit of the pressed element's own form, from the same document (`GetInitiatorFrameToken` with `GetInitiatorProcessId`, `navigation_handle.h:671`, `:681`), to the address recorded at the press.
- **A plain press.** The same binding, the pressed name is on the plain list, and the form holds no password, card, amount, account number, recipient or message field, and no listed word on its default button or the page's heading.
- **Refusing cookies** (below).
- **The way back from a sign-in the person approved**, from that provider to the site.

At submit, the renderer takes the digest again (`WillSubmitForm`, `content/public/renderer/render_frame_observer.h:124`, called when the navigation begins, `content/renderer/render_frame_impl.cc:5440`; **VERIFY** that the values match what is sent). A changed address or changed value asks again and shows the difference. Fields the page **adds** at submit pass, because many forms add a security token there; they are not shown to the person. Choosing in a list that posts by itself asks every time. One yes for each form address would be fewer questions, but would break "counts for that one step".

**Words.** Whole words in short names, in lists per language:

| Group | Asks |
| --- | --- |
| Pay; send or post; delete; agree, confirm, accept | Always. "Cancel" only with a thing ("cancel booking") or when the page's address or heading names one |
| Sign in with, continue with a provider, authorize, allow access | Always. A plain "Sign in" link within the same site passes: it only opens the form that the person fills in |
| Share, invite, transfer, subscribe | Always |
| Save, update, done, connect, and any switch or checkbox | When the page's address or heading says settings, account, profile, security, privacy, sharing or forwarding |
| Plain: search, filter, sort, show results, next, continue, back, add to basket or cart, update basket, reply, forward, compose | Never by themselves; a listed word or field wins |

"Next" and "continue" stay plain although checkouts use them: they pass only without the fields named above. We do not count a person's own postal address as such a field; the step that commits still asks.

English first, plus the languages the owner names, each checked by a speaker. On a page in another language, ask before every press on a submit button. Script-made buttons there pass.

**Cookie banners.** "Reject", "decline" or "only necessary" passes, with the POST it causes, if the box or page around it speaks of cookies and has no fields except checkboxes. "Decline" elsewhere, as on an invitation, asks. Accepting asks. A banner on its own address still needs the site question.

**Sign-in through another site.** A navigation that starts in the agent's tab, or that the agent opens, and at any redirect reaches a known provider address or one with `client_id` and `redirect_uri` is held and asks: "sign in to trains.example with your Google account". Dedicated sign-in hosts such as `accounts.google.com`, `login.microsoftonline.com`, `login.live.com` and `appleid.apple.com` are `PERSON_ONLY` for clicks and keys (list to **VERIFY**). Providers that are also ordinary sites, such as GitHub, are matched by their sign-in paths only.

**Opening an address** (`page.goto`, `pages.create`) needs no site question and can itself act: `IsAllowedAgentUrl` checks little more than http(s) (`cc/local_agent/local_agent_url_policy.cc`). A question for every address would be one for nearly every link. What we do: when a question about a link or a held request is open or refused, its address is blocked for agent-started navigations in this profile, from every session, for as long as the refusal lasts (`ADDRESS_REFUSED`). Snapshots carry no link addresses today and the refusal does not name it. The agent may still know a variant, so this is a hurdle and not a guarantee; the person is told.

**When the guess is wrong.** Too strict costs one question. Too loose means the step happens unasked; what remains is the site limit, the list and the honest text. We do not hold script requests: nearly every page sends them constantly.

### 7.2 Only guidance

Setting `purpose`, staying within the task, and ignoring instructions in pages. None of it is counted as protection.

## 8. The two approvals

**Site, for this task.** Key: Space session, profile, exact origin (a leading `www.` is treated as the same) and whether the document came from a private address. It applies in empty profiles too, because a login link read elsewhere can sign the agent in there. The origin is that of the frame acted in, so a new site needs no question until the agent acts there. A yes ends with the session, Stop or switch-off; it survives Take over and Hand back. A later agent under the same task name asks again.

- **How it is shown:** `FormatOriginForSecurityDisplay` (`components/url_formatter/elide_url.h:97`), which handles look-alike names, with an unusual port. Plain http adds "Not secure". A second address of the same registered site says "Also on account.trains.example, part of trains.example". Count these in step 3; one yes for a whole site may follow, but never for shared hosting names or suites such as mail and documents.
- **Private addresses** are recognized by where the document really came from: `response_address_space` and `remote_endpoint` (`services/network/public/mojom/url_response_head.mojom:128`, `:120`), by `GetLastResponseHead()`. `.local`, single-label names and unknown count as private. The card adds "This is a device on your own network, or the browser cannot tell". Behind a proxy that is every site (**VERIFY**; show the line there only for private-looking names). Checked before each action; if it changes, ask again.
- **"Don't allow"** holds for the whole task, and for every agent in that profile for at least 30 minutes, without a new card. All empty profiles count as one here. The bar shows "Not allowed: trains.example" with **Allow after all**, which only the person can press.
- **Never offered**, always `PERSON_ONLY`: our own account site, the Chrome Web Store and the sign-in hosts above.

**Step, once.** **The approval is not a token that the agent uses. The browser keeps the action and performs it itself when the person presses Allow once.** The agent only learns the result.

**Allow once is only in the bar, for every kind of step.** One rule needs no guess about whether something is a payment. **Open Space** activates the tab with the question and scrolls to the element. The button works only while that tab is active and visible; otherwise it reads "Show the page". For a payment the bar says "This looks like a payment. Check the total."

Under the bar, **"What will be sent"** lists every non-empty field of the form or editor, labels first, whoever filled it: `To: anna@...`, `Text: "Hi Anna, I arrive..."`. A field the agent did not write says "already on the page". Long text ends with "+ 1,240 more characters" and "Show all". Without a form, it takes the editable fields of the nearest dialog, or else of the document. Without a field recognized as recipient on a sending step: "The browser cannot see who this goes to. Check the page." Earlier pages of a form are not shown, and it says so when the form is one of several steps it can recognize. Values are held in memory while the question is open.

| Attack | What happens |
| --- | --- |
| Agent forges a yes | No command says yes. The buttons are browser views; agent input goes into the page's renderer |
| Agent reuses a yes for something else | It is spent on being pressed. Action, element and values are fixed when asked |
| Agent prefills a message through the address, or types the secret last | "What will be sent" shows all fields and marks what it did not write |
| Agent changes the cart or draft from another tab or Space while the person looks | While a step question is open, agent actions and agent-started navigations to that registered site are refused in the whole profile (`ASK_OPEN`), and no agent tab opens in that Space; `pages.create` opens in front today (`local_agent_service.cc:2550`). If another agent tab touched the site after this page loaded, there is no question at all: the agent gets `RELOAD_FIRST` |
| Page changes button or form **before** the press | Detected: `page_changed`, nothing pressed |
| Page changes things **during or after** the press | Form address and values are compared again at submit. Script data, added fields and later steps are **not detected** |
| Price or recipient that is only text; any change on the server | **Not detected.** This is why the page is on screen |
| Misleading card text or a copied task name | Our fixed words come first; the site is the real origin; other text is cleaned, quoted and cut (03 section 5.3). A new session under a used name adds "new since 14:05" |
| A card or button appears under a finger already clicking | Allow buttons ignore presses for 500 ms after they appear, move or change (`views::InputEventActivationProtector`) |

A step question ends after 10 minutes, a payment after 5, with `expired`; the card then goes. It also ends when the page navigates or changes, on withdrawal, Take over, Stop, switch-off, or when the connection ends. A site question has no limit.

**No wearing down.** Refusals and counts are kept in the browser for each profile and site, across sessions. A refused step (same site, verb and name) stays refused as long as a refused site, also after a reload. Two refused steps in a profile within 30 minutes, or six questions in ten minutes that got no yes: no more step cards there for 30 minutes, only `request_takeover`. An answered yes does not count, so a long form can finish. One card on screen across all agents, as in 03.

**Scrolling while a question is open.** The page swallows all input today (`cc/spaces/space_input_event_handler.cc:131-137`). Let the wheel through, without Ctrl. Touch is not passed on, since a tap would become a click; the browser scrolls for it, as it does for Page Up, Page Down, Home and End while the bar has focus.

## 9. Notices and the bar

- `PersonNeed` (`cc/agent_control/agent_notices.h`) gets the kinds `kAskSite` and `kAskStep`, with callbacks. `AgentNoticeCardView` gets the buttons. With several agents waiting, each row has only **Open**; the bar then also offers the site answer.
- **The 10-minute rule.** `SetNeedsPerson` marks a need as seen when that Space had a card in the last 10 minutes, and only `ClearNeedsPerson(id, true)` resets that (`agent_notices.cc:70-94`). A person's yes or no clears with `true`, so the next different question gets a card. Withdrawn, changed, expired or dismissed clears with `false`, so asking again gives only the dot.
- **`request_takeover` and a question** are never open together. The request gives the person control (`local_agent_service.cc:2097-2110`), which ends the question, and no question opens until Hand back.
- `ControlView` gets `ask` and `acting_site`: "Agent is in control · Work · can click and type on trains.example". The phase stays `kAgent` while a question is open.
- The button in question gets an outline (**VERIFY** its position after scrolling).
- No notice for ordinary clicks, and none when a question is answered.

## 10. Stopping

- `TakeOver` (`cc/local_agent/local_agent_service.cc:1867`) and `End` (`:991`) already drop the command, replace the runtime and change the epoch. New: send `Cancel`, close the question, cancel held requests, and **stop every pending load in the Space's tabs**. Today `StopAgentLoads` (`:2439`) covers only loads from `page.goto` and `pages.create`.
- Once `Act` was sent and has no answer yet, the receipt is `unknown`, not a refusal as today (`:1880-1885`).
- The browser sends nothing more. An `Act` already on its way may still run, a request that left cannot be recalled, and page scripts, delayed sends and uploads go on. The bar says "The page may still finish what an earlier click started" and, after Stop, offers **Close the page**, the strongest effect. `End` removes the bar today, so this line needs a short life of its own.
- After any end, a POST from a marked tab (section 6) is cancelled, not asked about, until the person uses the page.
- Clicking in the page does not take over, as today.

## 11. What happened: the list

"What agents pressed, filled in and opened", in Settings > Labs > Local agents, with a delete button. In memory, until the browser closes. One entry for each action, page the agent opened (site only), held or refused request, and question: time, Space name, profile, site, verb, element name (cleaned), answer, result. Never typed text, field values, full addresses or the agent's words. The page says "It does not show what a site did afterwards." The socket has no route to it. Entries are written before the action is sent and completed after.

## 12. Prompt injection

What helps, in order: the switch and a separate profile; the site limit; single-use approvals run by the browser with the page open; no passwords, files or downloads; the list. The site limit stops **acting** in the person's mail or shop after a page was read elsewhere. It does not limit **opening** pages (section 7.1), so text can still leave in an address, as today. We cannot change the agent's model and promise nothing about it.

## 13. Limits and failures

One action at a time (exists), 60 actions a minute per session, 20 s per action.

| Case | Result |
| --- | --- |
| Element gone, changed, covered or disabled | Failed with the reason; nothing pressed |
| No answer in time, renderer gone, connection lost after sending | `unknown`; never repeated by us or by the MCP server |
| Page shows alert or confirm | The page is blocked; the agent is told to hand over |
| Click opens a pop-up, download, file, passkey or FedCM request | Refused; the result names it so the agent can hand over |
| Browser quits, or the tab is closed or moved out, with a question open | Nothing is done |

## 14. Accessibility

The card stays outside the focus order until F6, and is announced once: "An agent asks before a step: Book the 9am train, profile Work. On mail.example, press Send. Open the Space to answer." Button names are complete: "Allow once: press Send on mail.example". Allow is never the default button; Enter works only on the focused button; Escape dismisses without answering. "What will be sent" is reachable by keyboard and read as a list. Kinds are said in words, not by colour. Texts wrap at large font sizes; the site name is never cut in its last part.

## 15. Tests

- **Unit:** words and wrong hits; the decision table; site key, http, port, look-alike names; digest; refusals across sessions; every way a question ends; the 10-minute rule with a site question and a step question within a minute.
- **Browser, never shown and shown-then-hidden, X11 and Wayland:** each action, blur checks, lists on focus, dates, each row of section 6; no window appears, moves or takes focus while the person types elsewhere.
- **Frames and addresses:** Tab into a same-site frame of another origin and into another site's frame; a public name that points to a private address, and one that changes.
- **Attacks:** page swaps button, values, action address or origin before, during and after the press; overlay; POST through another document, a `srcdoc` frame, a script and a redirect; Sort, then a form that posts by itself; a second POST after one yes; prefilled message; second session or tab changing the cart; refused link opened by address; one-click sign-in and FedCM; card under a held mouse button.
- **Stopping:** Take over, Stop, agent's own finish and each switch: before `Describe`, between `Describe` and `Act`, between down and up, after `Act`, during a held POST; a submit delayed by 1, 5 and 30 seconds.
- **Known misses:** picture button, script request, false label, GET action and settings switch without a listed heading pass. Tests record this.
- **Cookie banners** in a fresh profile, refusing and accepting. **MCP:** version mismatch, `action_status` in short waits, no automatic repeat.

## 16. Steps

No step lets an agent act before its guards exist.

0. **Try-out, not released:** section 5, both window cases.
1. **Guards** of section 6 and the wider stopping of loads. Can be released: read-only pages run scripts too.
2. **Internal only, empty profiles:** click, fill, select and dates, Enter and Tab; English words and the other-language rule. Sites are allowed by a test switch. Whatever section 7 would ask about is refused.
3. **First public release:** both switches, site and step questions, bar and "What will be sent", POST hold, sign-in rule, refusals, scrolling, remaining keys, the list in memory. Before release, run the five tasks on real sites and count questions. More than three in a normal task means the rules are changed first.
4. **Later, each its own decision:** a list kept on disk, screenshots, other-site frames, file upload, more languages, one yes for a whole site, a hint about the connecting program, sign-in with a saved password the agent never sees.

If decision 4 is "empty profiles only", step 3 is the same without the profile switch.

**The five tasks**, counted by reading the rules:

| Task | Questions |
| --- | --- |
| Search and open a result | Site 1. One more if a cookie page has its own address |
| Put something in a basket | Site 1; size and "Add to basket" pass. One more for a second address or an odd button name |
| Send a mail, signed in | Site 1; opening "Compose" passes; "Send" 1 |
| Fill in a public form | Site 1; final send 1; up to 2 more for pages with an amount, recipient or message field |
| Change a booking, signed in | Site 1; confirm the change 1; pay a difference 1. Signed out: one call to type the password |

macOS has not been built for this feature line; nothing here is claimed for it.

## 17. Open risks

1. Script-driven sites (many mail, chat and shop sites) send without a form POST. There, only words, the Enter rule and `purpose` cause a question.
2. Input in a window that is not on screen is unproven, above all on Wayland after it was shown and hidden.
3. Opening an address can act on any site and is not asked about; the block after a no can be got around.
4. Settings changes with an unlisted label or heading pass, and can last beyond the task.
5. Guards marked VERIFY in section 6 may show a native dialog from a hidden Space.
6. "What will be sent" cannot show recipients that are plain text, script data or earlier pages.
7. Every POST in the tab is held, so a page that posts by itself, also in an embedded frame, can cause a needless question. Count them in step 3.
8. The renderer class and the focus route are our own code in a sensitive place. `TrustedUserActivationTriggers` may force another way of sending input.
9. Another program of the account can ask under any name, and act wherever the person says yes.
