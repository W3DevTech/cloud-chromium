# 07 Login sharing between devices (Phase 7): design

Status: DESIGN ONLY, 2026-12-19. No code written, nothing committed or deployed. For the
owner to review before any build starts. The first page is the summary; the rest is detail.
How the document changed over its review rounds (the 7th pass rewrote the lost-device rules of
5.4) is in section 21.

Contents

1. Summary for the owner (plain language, one page)
1.1 Decisions I made for you (overrule any of them)
1.2 The screens in detail
2. Decisions already taken, and the technical decisions behind them
3. Research: what exists in our code, and what Executor Browse does
4. Threat model
5. Key hierarchy and rotation, and who may change the device list
6. Pairing protocol
7. Data format and versioning
8. What is captured and restored in Chromium 160 (and in the cloud's stock Chrome)
9. Conflicts and restore
10. Server side (tables, endpoints, quotas, deletion, migrations)
11. The direct route and the relay; the peer-to-peer library
12. Signing in and out: the switching state machine
13. The cloud Space as a device
14. Device-bound sessions (DBSC)
15. Privacy page and analytics
16. Testing plan and the simulator
17. Work breakdown
18. Deliberately NOT included
19. OPEN QUESTIONS for the owner
20. What I could not verify
21. How this document changed (review rounds)

---

## 1. Summary for the owner (plain language, one page)

**What it is.** Today "Move tab to Cloud Space" reopens a page in the cloud and the site asks
you to sign in again. This feature copies the sign-in of the sites **you pick** from one of
your devices to your others, and to your cloud computer if you also pick that. It is **off**
until you turn it on (Settings > Share sign-ins), needs **no account**, and only your own
devices ever hold the keys: **we cannot read what is copied and cannot get it back for you.**

**How it works**

1. **Turn it on, pick sites.** Nothing is shared until you tick a site. Banking, government,
   health and password-manager sites are greyed out and need an extra confirmation.
2. **Pair two devices, not signed in.** Laptop A shows a one-time code (15 minutes). You type
   it on laptop B. **B shows three words; A shows a list and you pick the three that B shows.**
   Only then does A say what it would hand over, and you press Join on B. The devices talk
   directly; if a network blocks that, a relay passes scrambled data and keeps it in our
   database for up to a minute. The other device must be on.
3. **Pair when signed in.** Sign in on the new device, choose "Join my other devices"; a device
   you already use shows who is asking and what they would get, you approve (computer password
   on Mac and Windows), then the same three-word check. **Signing in alone never unlocks your
   logins.** Our server then keeps **scrambled copies** it cannot read, so a device that was
   off catches up.
4. **Switching** between the two ways changes only the route; nothing is lost or copied twice.
   If only one of two paired devices signs in, the other is asked once before anything is stored
   on our server.
5. **Cloud computer.** A device too, but each site needs its own switch, and while it is on the
   cloud computer can read that sign-in. It runs ordinary Google Chrome, not our browser (1.1).
6. **Disagreements.** The newer sign-in wins as a whole, the other is kept 30 days; every
   replacement is listed with Undo.

**Losing a device.** Devices > the lost one > **Remove**. Sharing with it stops **at once**; the
removal is final after 24 hours and the keys then change.
- **The screen tells you, before you press it, whether the person holding the lost device could
  undo your Remove.** They can only if none of your *other* devices could cancel it (not the
  one in your hand; a device counts if you are not removing it and it has been in the group more
  than a day). If one counts,
  they **cannot**, whichever of your devices created the group or added the others. If none counts
  (two devices, other devices brand new, or you are removing them too), the screen says so and
  offers **Start over**, which nobody can cancel.
- If the lost device added your other devices, the screen asks, device by device, which are yours.
  It never offers to remove the device in your hand.
- **Start over changes only the device you press it on.** Then, on **every other device of yours**,
  choose Leave and pair it again with that one (a checklist lists them). Until you do, it still
  shares new sign-ins with the old group, which includes the lost device.
- If a thief asks to remove your devices **before** you do, they are frozen and Remove is closed to
  you: use Start over.
- Do this first, **then** sign out at the sites, so new sign-ins are not copied to the thief. Lose
  every device and nothing can be recovered: sign in to the sites again.

**Two rules for you.** (1) Only type a code you made yourself, on your own other device; never
read it out. (2) Only pick words that your own other device is showing you, in your hand.
**Never pick words anyone tells you, even "support".** If a scammer has your code and you pick
the words they dictate, the check is defeated and they receive what you share. No software can
prevent that; the screens say so.

**What it cannot do.** Removing a device cannot erase what it already copied (sign out at the
sites). Sites that tie a sign-in to one device are not shared. **Not verified:** nothing was built
or run; real sites and networks are untested until the two spikes of section 17 report.

**What I need from you.** Overrule any line of section 1.1 (what I decided for you) and answer
section 19; the biggest questions are Linux without a keyring, the lost-device rules (Remove or Start over),
an outside cryptography review (required? what budget?) and the relay keeping data for a minute.

---

## 1.1 Decisions I made for you (overrule any of them)

One line each; the number in brackets points to the detail (D = section 2.2, Q = section 19).

1. **Remove freezes the device at once**: nothing new is sent to it or taken from it and our
   server stops answering it; it becomes final after **24 hours** and nothing can hurry that
   (5.4; D10, Q17).
2. **A device added less than 24 hours ago ("on probation") cannot approve devices, propose
   removals or cancel them** (5.4; D10, Q17). *(The earlier extra rule that a device added by the
   person who proposed a removal cannot cancel it is gone: it made the next line false whenever
   one device had added all the others.)*
3. **Before you press Remove, the screen works out and tells you who could cancel it.** A device
   that is being removed may cancel only if no other trusted device could (one that is not being
   removed, not the one you press it on, and in the group for more than a day). So if you have
   such a device, the person holding the lost one cannot undo your Remove, **whichever of your
   devices created the group or added the others**; if you have none, the screen says the holder
   could undo it and offers Start over (5.4, 5.4.1; D21, D26; Q23).
4. **When the lost device added your other devices, Remove asks which of them are yours**, device
   by device, with no answer chosen for you; the device you press Remove on, and anything it added,
   can never be in the list (5.4.1; D26; Q26).
5. **Overlapping removals are all kept**: one device can be named by several; cancelling or
   withdrawing one never changes another; a thief's earlier request cannot change your list or who
   may cancel yours; a frozen device cannot make new requests but may withdraw its own (5.4.2;
   D25).
6. **Start over changes only the device it is pressed on**: your other devices must each Leave and
   pair again (the screen lists them and pauses their sharing with the old group); the old server
   copy can be deleted even from a device a thief has frozen, as the last step of Start over (5.4.3,
   10.2; D27).
7. **Two-device owners are told to use "Start over", not "Remove"**, and Remove warns them (6.7;
   Q23).
8. **There is no "second device confirms, remove now" shortcut**; it would let a thief with two
   devices remove yours at once (5.4).
9. **The cloud Space is ordinary Google Chrome, not our Chromium.** Updating it pauses a running
   agent task, asks from one of your devices, has weaker protection against a page writing
   mid-update, needs a minimum browser version, and starts with device-bound sessions switched
   off (8.7, 13, 14; Q24).
10. **The cloud never talks to our server**; its sign-ins pass through one of your devices. It can
    write back to a site only if you switched that on, and even then you are asked each time (D11; Q25).
11. **The verification words show only on the new device; the old device only picks**, and sends
    nothing about itself or its sites until the pick is right (D19, D20; 6.3).
12. **Session cookies stay session cookies** on the receiving device, unless you tick "Keep this
    sign-in after restart" for a site (14 days) (D6; Q5).
13. **Sites with a device-bound session are not shared at all** by default (D13; Q14).
14. **A sign-in that looks signed out is never copied on its own**; you are asked. A site that
    does this twice in a day is paused (D15; Q19).
15. **The first time a site arrives from a device you are asked**; every replacement shows a
    notice (once per site per day) with Undo (D16; Q20).
16. **An update stamped more than 10 minutes in the future is held**, not applied (D14).
17. **The relay and the pairing mailbox keep scrambled data in our database** for up to a minute
    (up to 15 minutes for pairing messages). This bends your "nothing stored" (D12; Q13).
18. **Joining another group needs "Leave" first**; two groups never merge (D17).
19. **On Linux without a keyring the feature is not offered** (recommendation, not built in
    yet) (5.6; Q21).
20. **Windows is left out of version 1**; a QR code can be shown but not scanned (Q12, Q18).
21. **Unused vaults are deleted after 180 days**; revoked device rows are kept 90 days (10.4;
    Q15).
22. **Chromium's own WebRTC is the peer-to-peer library**, not iroh (D3; 11.1).
23. **No new analytics events** (15; Q10).

---

## 1.2 The screens in detail (the long version of section 1)

This part is for review of wording and behaviour; the technical design starts at section 2.

*Turning it on.* Settings > Share sign-ins > "Share sign-ins between my devices" (off). Turning
it on shows: "Chosen sites' sign-ins will be copied to devices you pair. Only your devices can
read them." No site is chosen, so nothing is shared.

*Choosing sites.* "Add a site" lists sites on this device that **look** signed in. That is a
guess from the cookies on this device (it can be wrong, and the list never leaves the device);
you can also type a site's name. You tick the ones to share; next to every tick it says which
devices will get that sign-in. Each row shows a status ("Shared with 2 devices", "Waiting for
another device", "Needs sign-in again here", "Paused", "Tied to this device") and "Stop sharing".
Sites that look like banking, payments, government, health or password managers are greyed out
("Not shared by default") and need an extra confirmation (OPEN QUESTION 3).

*Pairing, not signed in (laptop A shows the code, laptop B types it).*
1. A: Add a device > Show a code. Text: "Only type this code on your own other device. Never
   read it out, send it, or type a code that someone else gave you. Nobody from CloudChromium
   will ever ask for it."
2. B: Add a device > Enter a code. Text: "Only type a code you made yourself, on your other
   device. If someone sent you this code, read it to you or showed it to you, stop: it is a
   scam." B sends nothing about itself except what A's person needs to see in step 3.
3. **B shows three verification words** (for example "river tulip copper") with: "Pick these
   three words on your other device. Never read them to anyone." **A never shows the words.**
   A shows a picker (three slots, eight choices each, one of them right) and the line "Your
   other device is showing three words. Pick them. If your other device showed an error or no
   words, or if anyone is telling you which words to pick, press Cancel." A also shows what it
   will hand over ("Ashu's Windows PC (it says this about itself) would receive: github.com,
   notion.so"). A wrong pick, or Cancel on either side, burns the code.
4. Only after a correct pick does A send anything about itself or its group. B then shows:
   "You are joining 'Work' on 'Ashu's MacBook' (a Mac). It shares: github.com, notion.so. Only
   continue if this is your own device." B presses Join.
5. If B's Space already shares sign-ins with other devices, B has to leave that group first as
   a separate, clearly worded step. Nothing is merged silently.
6. After pairing, the new device is on probation for 24 hours (it cannot approve devices or
   propose removals), and every other device shows "X was added by Y. Not you? [Remove X]".
   The first time a site's sign-in arrives from another device, the receiver asks "Use it here?".
7. The two devices connect straight to each other when both are open; a relay passes the
   encrypted data if the network blocks that. It sees IP addresses, sizes and timing, never
   content. It keeps encrypted pieces in our database for up to a minute, so "nothing is
   stored on our servers" is not literally true (OPEN QUESTION 13).

*Pairing when you ARE signed in.* On the new device, sign in, then Settings > Share sign-ins
> "Join my other devices". Your other device shows: "A new device wants to join. Name: 'Ashu's
new laptop' (the device says this about itself, so it can be wrong). A Mac, CloudChromium 1.2,
asked 2 minutes ago, from roughly Germany. It would receive: github.com, notion.so." On Mac and
Windows Approve also asks for your computer's own unlock. Approve shows two words: "Never read
these two words to anyone. Support staff never need them." You type them on the new device.
Then the three-word check of step 3 runs the same way (new device shows, approving device
picks). Our server stores only scrambled data; it can see how many devices and sites there are,
roughly how big each is, and when things change.

*Signing in or out later.* Signing in keeps the same devices and logins and adds the "works
while the other device is off" ability, after one question: "Also keep these sign-ins on
CloudChromium servers, encrypted?". Signing out stops using the server on that device, keeps
everything on the device, and asks whether to delete your encrypted copies from the server. If
only one of two paired devices is signed in, the signed-in one uses the server and keeps talking
directly to the other. The other device is asked once, when both are on: "OK to also keep these
sign-ins on CloudChromium servers, encrypted?" Until it says OK, anything that came through it
is held back from the server. If it says "Stop sharing with that device", the pairing ends.

*Cloud Space.* The cloud shows up as a device. Sharing a login with it is a separate switch
per site: "Also let my Cloud Space use this sign-in. While your Cloud Space uses this sign-in,
the cloud computer can read it." The cloud can only receive unless you also switch on "Let the
cloud update this sign-in" for a site; even then a change from the cloud is never applied
silently. The cloud computer runs ordinary Google Chrome, not our browser; an update that
arrives while an agent is working in that site pauses the agent task, asks from one of your
devices, and is checked and rolled back if the site writes during the update (8.7).

*When two devices disagree.* The newer one wins as a whole; the other is kept 30 days:
Settings > the site > "Other version from Ashu's laptop, 3 Dec: Use this one instead". Every
replacement is listed under "Recent changes" with Undo; one notice per site per day.

*Sites that sign you out when they see two places.* A device that finds itself signed out
never signs your other devices out by itself; they ask first. A site that does this twice in a
day is paused: "github.com signs you out when it sees the same sign-in on two devices. Sharing
for this site is paused." We cannot always tell: a site that quietly swaps your sign-in for a
signed-out one can slip through. Undo works for 30 days.

*Sites that won't travel (device-bound sessions).* Detected from the browser itself. Copying
part of such a sign-in can look to the site like a stolen session and the site may end it on
the original device too, so by default these sites are **not shared** ("Tied to this device.
Not shared."). The alternative is your decision (OPEN QUESTION 14). On Mac and Windows only;
on other systems the browser does not use this feature by default.

*Losing a device.* Settings > Share sign-ins > Devices > the lost device (on the device you are
holding; its own row offers only Leave and Start over).
- **Remove.** (1) If the lost device added other devices (not counting the one in your hand and
  what that one added), a list appears: "Ashu's tablet, added by <lost device> on 3 Mar. Is it
  yours?" with "Mine, keep it" and "Not mine, remove it", **neither chosen for you; Remove stays
  disabled until each row is answered**; "I am not sure" counts as "Not mine". A device you keep
  can cancel the removal. If the device in your hand was itself added by the lost one (the lost
  laptop created your group), it says "This device was added by <lost device>. It stays." and you
  say "Mine" for each of your other devices. (2) A line says **who could cancel**: "Ashu's second
  laptop could cancel this. Nobody holding <lost device> can." or, if nobody could, "Nobody except
  the devices you are removing could cancel this. Whoever holds <lost device> could undo it" with
  the reason and [Start over] (recommended) [Remove anyway]. (3) Mac and Windows ask for your
  computer's unlock. Then the device is cut off **at once** (nothing more is sent to it; our server
  stops answering it), the other devices show "Removal pending, effective 20 Dec 14:02 [Cancel]",
  and after 24 hours it is removed and the keys change. A device of yours that counts can cancel
  it during the day; a device added less than 24 hours ago cannot.
- **If someone asked first.** If a thief proposes removing your devices before you press Remove,
  they are frozen at once and Remove is closed to them ("Nothing new is sent here until this is
  settled"). Cancel works only if no device the thief kept could; the safe answer is Start over.
- **Start over** (the right choice with two devices, or when the screen says nobody else could
  cancel): this device makes a new group from its own data and leaves the old one; the lost device
  keeps only the old group and what it already had. **It changes only this device.** A checklist
  lists your other devices that are still in the old group: on each, Settings > Share sign-ins >
  Leave, then Add a device and pair it with this one. Until a device has done that it keeps
  sharing new sign-ins with the old group, **which includes the lost device**; each such device
  also shows "<this device> started a new group. Sharing with the old group is paused. [Leave and
  join the new group]". If you are signed in you are offered to delete the old server copy; that
  works even when a thief has already frozen this device. Nobody can cancel Start over.
- **Then sign out at the sites** (change the password or "sign out of all devices"), after
  Remove or Start over, not before. Removal changes the keys and stops future sharing; it
  cannot take back what the lost device already has.
- If you lose *every* device, there is no recovery: you sign in to those sites again. We
  cannot help, by design.

---

## 2. Decisions

### 2.1 Taken by the owner (this design follows them)

- Off by default; on in Settings; the person chooses sites; no account needed.
- Not signed in: one-time pairing code, 15 minutes, device-to-device, relay only
  passes encrypted data (sees IPs, sizes, timing), other device must be online,
  nothing stored. (**Deviation to confirm, D12:** the HTTPS relay and the pairing
  mailbox hold ciphertext in Postgres for up to 60 s and 15 min.)
- Signed in: through our server, unreadable by it; new device approved from a
  device already in use; offline devices catch up.
- Only the person's devices hold keys, in both modes. Signing in alone never
  unlocks logins. Lose every device: sign in to the sites again.
- Same encryption, site choices and conflict handling in both modes; only the
  route differs. One peer-to-peer library, chosen and justified (section 11).
- Switching route loses and duplicates nothing; the one-device-signs-in case is
  settled (section 12).
- A cloud Space is a device; sharing with it is a separate explicit per-site choice.
- A site's cookies and storage move together as one unit; on disagreement one whole
  version wins and the other is kept.
- DBSC sites are detected and shown. Unpairing cannot erase copies.

### 2.2 Made by me while designing (tell me if you disagree)

| # | Decision | Why |
|---|---|---|
| D1 | The sharing unit is a **vault = one Chromium profile = one Space**. Pairing links a Space on device A to a Space on device B. | Cookies and storage live per profile, and each Space already is a profile (`SpaceProfileManager`). |
| D2 | The core (format, encryption, versions, conflicts, pairing state machine) is **TypeScript in one shared package** (`packages/login-sync`). The browser runs it in a hidden internal page; the cloud worker and the tests run the same code. Chromium C++ is a thin layer: capture/apply, sealed storage, one PAKE call, Settings UI. | One implementation for browser, cloud and simulator; no drift. |
| D3 | Peer-to-peer: **WebRTC data channels using Chromium's own libwebrtc**. Not iroh. | Section 11. |
| D4 | The "relay" is first a plain **HTTPS mailbox on our launcher** (ciphertext, deleted on delivery or after 60 s). A TURN server is optional later. | No new infrastructure or bill; Vercel functions cannot hold UDP or WebSockets. |
| D5 | Both modes use the **same pairing protocol** (a short secret and a PAKE, then verification words). Signed in only changes *who carries the messages* (our account mailbox instead of an anonymous one). | One protocol to build and test. |
| D6 | **[5th pass, changed]** A **session cookie** (one with no expiry) stays a **session cookie** on the receiving device, as the site intended. Optional per-site switch "Keep this sign-in after the browser restarts" turns it into a persistent cookie capped at 14 days on that device. | In Chromium 160 session cookies are always written to disk (`ProfileImpl::ShouldPersistSessionCookies()` returns true) and are read back at startup **only** when `ShouldRestoreOldSessionCookies()` is true: after a crash, or when the startup setting is "Continue where you left off" (8.2). So for people with that setting a restored session cookie already survives a restart, exactly as on the device it came from; for everyone else it ends at browser exit, also exactly as on the source device. Persisting by default would lengthen logins beyond what the site chose. The earlier draft (persistent by default) is now the per-site option; owner decision in question 5. |
| D7 | Not signed in and not paired: **no network traffic at all** for this feature. | Privacy. |
| D8 | The server route is **per vault and opt-in** at sign-in ("keep these on CloudChromium servers?"), default **Yes** when the person is already sharing. | Section 12. |
| D9 | Login sharing does **not** ride Chromium's own sync engine (the one in `packages/launcher/src/sync-engine.ts`). | Section 3.2: that engine's default keystore keys are known to our server. |
| D10 | **Roster governance** (5.4): two roles, `full` and `cloud`; the cloud never signs roster changes and has no server access; removing a device is **propose, freeze at once, effective after 24 h**; **no early confirmation exists**; a device on probation (added less than 24 h ago) cannot propose or cancel (**7th pass:** the earlier "a device added by the proposer cannot cancel" is gone, D26); re-authentication with the OS on Mac and Windows; "Start over" as the unilateral escape that nobody can cancel. | A stolen unlocked device (alone or with a device it added itself) must not be able to lock the owner out within a day, and a lost device must stop receiving sign-ins the moment the owner asks, not 24 hours later. |
| D11 | A version written by a `cloud` device is **rejected** (by devices and by the server) unless a signed per-site "cloud may write" flag is set, and even then is never applied silently (5.5, 8.4, 13). The cloud device **never calls the server's vault routes**: its grants, wraps and versions travel over the worker channel through a local device (13, 10.2). | Write-back is off by default only if something checks it, and a sandbox we run must not be able to list or delete server copies of sites it was never granted. |
| D12 | The HTTPS relay and the pairing mailbox **store ciphertext in Postgres briefly** (60 s for relay frames, 15 min for pairing messages). This bends the owner's "nothing stored". | Vercel functions cannot hold connections or memory. Put to the owner as OPEN QUESTION 13 with the alternatives. |
| D13 | Sites with an active device-bound session (DBSC) are **not shared at all** by default; "share without the bound cookies" is a per-site option the owner may enable later (14, OPEN QUESTION 14). | Sharing the unbound part can look like theft and end the original session. |
| D14 | **Clock-skew bound** of 10 minutes: versions stamped further ahead than that are held, not applied (9.1). | Otherwise a wrong or hostile clock wins every conflict. |
| D15 | A version that **looks signed out** is never published or applied automatically; the receiver asks, and a site that does it twice in 24 h is paused (9.4). | One stale copy must not log the person out everywhere. |
| D16 | The first time a site arrives from a device, the receiver **asks**; versions from a cloud device always ask; every replacement of an existing sign-in shows a notice (once per site per day) and can be undone (8.4). | Session fixation and planted storage must not be silent. |
| D17 | Joining another group **replaces** the Space's own group only after an explicit "Leave" step; nothing merges silently, and the old sites are not shared again until ticked (6.6). | Closes the "type this code" scam and gives a defined fate to the joiner's vault. |
| D18 | Version envelopes are **padded to size classes** and the relay channel id changes daily (7.1, 6.3). | Reduces what the server and relay can infer from sizes and linkability. |
| D19 | **[5th pass]** The three verification words are **displayed only on the joining device**; the already-trusted device shows only a picker (eight choices per slot) and never the words. It sends nothing about itself or its group until the pick is correct (6.3). | If both screens showed the words, the pick could be passed by reading the screen being picked on, which removes the only defence against someone who learned the code. |
| D20 | **[5th pass]** The shared-site list, the Space name and device names are not sent to a claimant before the human pick; a joining device receives nothing until its person presses Join *after* the pick (6.3). | Otherwise an attacker holding a code learns what the group shares, even if the person then cancels. |
| D21 | **[6th pass, restated in the 7th]** A **target** of a removal may cancel it only if **no eligible device exists** (the last resort), where eligible means `full`, not on probation, not the proposer, not a target and not frozen by someone else's removal (5.4). **Which devices a removal names is decided on the Remove screen (5.4.1, D26)**, not by a default list. | A thief holding the owner's lost device must not be able to undo the owner's Remove when other devices exist; but if nobody else could object, the honest targets must still be able to stop a thief's removal of all of them. |
| D22 | **[6th pass]** A joiner becomes a **member on the server only when an accepted roster contains it**; the first tap of Approve gives it only its pairing mailbox (6.5, 10.2). | An approved-looking joiner could otherwise upload junk that wins the compare-and-set. |
| D23 | **[6th pass]** Cookie names and values are **encoded in C++** (plain or base64) before they reach the engine page, and what a CDP hop cannot carry is skipped and counted (7.1). | A JavaScript string cannot hold invalid UTF-8, and Mojo does not validate it for us. |
| D24 | **[6th pass]** The **cloud Space is treated as stock Chrome** of unknown version: a minimum version at enrolment, no reliance on 160 defaults, a weaker apply that is said to be weaker (8.7, 13, 14). | It is stock Google Chrome, not our build. |
| D25 | **[7th pass]** **Overlapping removals are a union**: a device can be named by several, each removal has its own clock, withdrawing or cancelling one changes nothing about another, a thief's freezes do not change who may cancel yours, a frozen device cannot propose but may withdraw, and a removal whose proposer becomes frozen or removed is void; no vault-wide cap on pending removals (5.4.2). | The two earlier rules ("at most one pending removal per device", "union of proposals") disagreed, and a thief could otherwise shape the owner's target list, the set of devices that may cancel, or fill a quota. |
| D26 | **[7th pass]** **"Added by the proposer cannot cancel" is removed**, and a Remove names **the lost device plus only those devices it added that the person says are not theirs**, one forced answer per device, never the proposer or what the proposer added; before sending, the screen computes who could cancel and says so (5.4, 5.4.1). **I put "a Remove the thief cannot undo" ahead of "a removal of yours that a thief's accomplice cannot block"**: the first stops new sign-ins reaching the thief; the second costs a re-pair. | In the commonest setup (one device created the group and added the rest) the earlier rule left no device able to cancel, so the thief could, and the promise "three or more devices are safe" was false; and "everything it added" would have swept in the owner's own devices, even the one in their hand. |
| D27 | **[7th pass]** **Start over is a procedure on every device**: it signs a Leave of the old group, shows a checklist of the other devices, pauses their sharing with the old group until each person answers, and may delete the old server copy even from a frozen device, as its last step and only with proof of the Start over (5.4.3, 10.2). | Start over changed one device only, so the others kept sharing new sign-ins with the old group and the lost device; and a frozen device (the thief asked first) was refused the very delete the advice told it to do. |

---

## 3. Research

### 3.1 Our code, and what can be reused

Server (`packages/launcher`, `packages/auth`)

| What | Where | Reuse |
|---|---|---|
| Router, bearer parsing, `readJson` with size limit, `LauncherError`, `syncCaller` (install token or account session resolves to a user) | `packages/launcher/src/handler.ts` | New routes `/api/login-sync/*` follow the same shape and auth. |
| Install registry, `installs.resolve(token)` returns `installId` and linked `userId` | `packages/launcher/src/installs.ts` | The signed-in route authenticates with the install token like tab sync does. |
| Store pattern with Memory and Drizzle implementations, quotas, `claimProfile`, reaper | `packages/launcher/src/sync.ts`, `sync-backend.ts` | Same pattern for the login store. Tests run against Memory and Postgres. |
| Reaper endpoint `/api/cron/reap` | `handler.ts` | Add login-sync cleanups. |
| Additive migrations `0003` to `0008`, schema in `packages/auth/src/schema.ts`, drizzle journal | `packages/auth/drizzle/` | Next migration is `0009`. |
| `account_profile` (profiles on the account), `device_space_snapshot` (tabs per install) | schema.ts | Device naming and ownership checks; not reused for vault data. |
| Keystore sealer (AES-GCM under `CLOUD_CHROME_SYNC_KEYSTORE_SECRET`) | `sync-keystore.ts` | **Not reused** for login data (see 3.2). The coding style is reusable. |
| Analytics allowlist | `packages/launcher/src/analytics-allowlist.ts` | Read-only constraint (section 15). |

Browser (`chromium/overlay/chrome/browser/...`)

| What | Where | Reuse |
|---|---|---|
| Install id and install token, token kept OSCrypt-encrypted in Local State; `EnsureRegistered()` | `cloud_chrome/launcher/cloud_launcher_client.{h,cc}` | Credentials for the server route; the encrypted-pref pattern for the device key. |
| Browser-wide account service: `signed_in()`, `linked()`, observers (`OnCloudAccountChanged`) | `cloud_chrome/account/cloud_account_service.{h,cc}` | The sign-in/sign-out trigger of the state machine. |
| Tab sync service: timers, device name, "only when changed" upload | `cloud_chrome/sync/cloud_tab_sync_service.{h,cc}` | Pattern for the poller and the device name. |
| Settings page "CloudChromium account": handler, browser proxy, toggles via `settings-toggle-button pref-key=`, `cr-input` | `ui/webui/settings/cloud_account_handler.{h,cc}`, `resources/settings/cloud_account_page/*` | A sibling page "Share sign-ins" built the same way. Settings route wiring lives in patch `chromium/patches/0400-settings-account-labs.patch`. |
| In-process DevTools client for a tab (`Runtime.evaluate`, Fetch domain) | `cloud_chrome/automation/devtools_client_adapter.{h,cc}` | The capture/apply driver for a hidden page (section 8). |
| Spaces = profiles | `cloud_chrome/spaces/space_profile_manager.{h,cc}`, `space_browser_service.cc` (`cloud_chrome.local_spaces`) | Vault = Space. |
| Move-tab UI and flow (`?move=<url>`, `local_moves.ts`, `NativeTabTransfers`) | `resources/cloud_chrome_remote/`, `services/control-plane/src/native-tab-transfers.ts` | Hook point: push the login before the destination tab opens (section 13). |

Cloud (`services/control-plane`, `infra`)

- A cloud Space is a **stock Google Chrome** (or `chromium`) process started with
  `--user-data-dir` and `--remote-debugging-port` (`chromium-runtime.ts:2405-2425`;
  `infra/boat/build-golden.ts` installs google-chrome-stable and
  `infra/boat/start-worker.sh:79` picks `google-chrome` or `chromium`). **[3rd pass]**
  It is not our fork, so it cannot run our C++ and has no `IndexedDBControl` patch:
  everything on the cloud side goes through CDP and logical (JavaScript) export and
  import, and the same scripts must work in both places, one profile per
  Space (`profile-binding.ts`). The worker already speaks CDP to it. A tab move
  carries only the URL (`TransferRecord.url`, `packages/contracts/src/transfer.ts`).
  That is the gap this phase closes.
- The launcher starts the worker per account or install (`launcher.ts`), passes
  `CLOUD_CHROME_PRINCIPAL_ID`, and the worker validates every request with
  `/api/sessions/introspect`. The worker origin is `https://*.on.boat.dev`.

### 3.2 What the existing account sync does NOT give us

`packages/launcher/src/sync-engine.ts` speaks Chromium's own sync protocol. In its
default mode the server creates and holds the Nigori **keystore keys** (sealed with
a server secret in `sync_profile_state.keystore_keys`), so the server *can*
decrypt that data. The custom-passphrase mode makes the server blind but stops
history and needs the person to remember a passphrase. Login sharing needs
"server cannot read" with no passphrase, so it gets its own channel and its own
keys. (Adjacent finding for the owner: saved passwords synced through the existing
engine in the default mode are readable by our server. Separate from this phase,
but the privacy page should not claim otherwise.)

### 3.3 Executor Browse (MIT), read through `gh api`, not run

Repo `UsefulSoftwareCo/executor-browse`, MIT, Rust daemon `sq` plus a Chromium fork
plus a Chrome extension, active (last push 2026-12-18), 49 stars, uses `iroh 1.7`.

What we take as design input (we write our own code; if any file is copied, the MIT
notice goes in a `NOTICE` file):

- **Unit of consistency = one site's cookies + localStorage + IndexedDB (+OPFS)**,
  versioned together, never item-merged (`src/bundles.rs`, `docs/unification-contract.md`).
- **Versions are stamped `(epoch, node_id)` with a parent stamp**; a descendant of
  the head applies whole, an ancestor is ignored, a divergent version loses to the
  higher stamp and the loser is **stashed intact, encrypted, with restore/dismiss**
  (`site_conflicts`).
- **Cooperative flush**: before handing a site to another device, ask the holder to
  flush (2 s timeout).
- **Ticket**: `sq-pair:<base64 JSON>` with node id, address and a secret, expiring in
  15 minutes (`PAIR_TICKET_TTL_MS`), single use, carrying an explicit vault list; the
  inviter sends the vault keys inside the authenticated QUIC stream, wrapped again
  with a key from the ticket secret (`src/p2p.rs`).
- **Per-site exclusions** and **"bound" sites** (DBSC): the extension watches for
  `Secure-Session-Challenge` response headers and protects those sites
  (`extension/site-policy.js`). Their Chromium design notes (`browser/chromium/design/dbsc.md`)
  show DBSC private keys are never meant to leave the device.
- Encryption at rest per vault with a local master key; ciphertexts bound to their
  row by associated data.
- Honest copy in their README: "Pairing lets the other computer receive shared data
  and control a browser signed in to those accounts", "Earlier copies remain on
  other devices", "For a lost device, sign out of its sessions at the affected
  sites", and relays "can forward encrypted traffic and see connection metadata
  such as IP addresses and timing". Our owner's wording matches this.

**[2nd pass] Executor Browse weaknesses and bugs this design avoids on purpose**
(details and links in `REVIEW-NOTES.md`, section 3):

- It shares **everything** once sync is on (the person excludes sites); we share
  nothing until a site is ticked.
- One random key per Identity is shared by every peer for good, and no key
  rotation was found in its source when a peer is revoked; we rotate (section 5).
- No verification words or QR step; the ticket's secret travels in one long
  string; we add a PAKE and a human check (section 6).
- It copies IndexedDB **backing-store files** with a Chromium patch. In 160 the
  default rollout stage is `kUseLevelDbForNewStores` (SQLite only by field trial or
  flag, `content/browser/indexed_db/instance/bucket_context.cc`), so that approach
  is **fragile**, not broken: the on-disk format depends on the profile and can change
  at any upgrade (section 8.3). We copy logically.
- Issue #23 (closed): a 5 to 7 MB frame on a ~158 KB/s link tripped a 15 s
  silence limit and looped forever. We chunk and count any received chunk as
  liveness (steps C22 and V9 in section 17).
- Issue #24 (closed): a warning stuck on an ephemeral `127.0.0.1:<port>` origin
  with no dismiss. We key by registrable domain, skip localhost and IP literals,
  and every warning is per site and dismissable.
- Issue #25 (closed): background cookie rotation on a device with a stale
  baseline created a new conflict on every write, even after "Dismiss". We never
  capture a new version for a site while a newer version waits to be applied
  (section 9.1, last row, added in this pass).

What we do differently, and why

| Executor Browse | Ours | Reason |
|---|---|---|
| Long ticket containing the secret in the clear; no human check of the other device | Short code through a PAKE, then verification words or a QR code | A stolen or guessed code alone cannot join; the other side is checked by a person. |
| iroh (Rust sidecar `sq`) | WebRTC in Chromium (D3) | Rust crates and a sidecar are a large new build and signing surface in our fork. |
| No central server | Optional account route (our server stores ciphertext) | Owner decision: offline devices must catch up when signed in. |
| Loser kept, no cloud device concept | Per-site cloud grants with their own site keys | Owner decision. |
| Extension watches headers for DBSC | Chromium's DBSC manager API gives the bound cookie names exactly (section 14) | We are the browser. |

---

## 4. Threat model

Assets: (a) the plaintext sign-in state of shared sites (cookies are bearer tokens: whoever has them is the person for that site), (b) the vault key and device keys, (c) *which* sites are shared, (d) device list and IP addresses.

| Adversary | Can do | Cannot do (by design) | Residual risk, said plainly |
|---|---|---|---|
| **Malicious server** (our launcher or database, or an intruder or insider) | Read every table; withhold, delay, reorder or replay messages; delete data; lie about which devices exist; try to insert its own device or a fake join request (an attacker with the account password files one that looks like any other); run code in the cloud sandbox; **substitute the cloud device's key at enrolment** (we run the worker too, section 13). | Read any sign-in or site name (all inside ciphertext; site names appear only as keyed tags); forge a version (devices check a signature of a roster device and the role rules of 5.4); add a device without a person approving it with the word pick; learn the vault key; make a `cloud` device write a site that has no signed write flag (devices and the server both reject it, 5.5). | It sees counts, **bucketed sizes** (versions are padded to size classes, 7.1), timing, which tags change together, IP addresses, the account's number of devices and when each is active, and **device names only while a join request is open** (cleartext, self-asserted, short-lived; after approval names are stored encrypted under K_roster, 10.1). On the relay it also sees a channel id that is stable for one day for the same two devices (6.3), which with IPs lets it tell that two devices talk repeatedly. It can **roll back** to an older version or **withhold** updates (nothing detects withholding; rollback to an older lineage is ignored by devices). A server operator can **always read anything sent to a cloud Space**, because we run that computer, and can read what the person grants to a "cloud" key it substituted (the person sees a key fingerprint but cannot tell a substituted key from ours; OPEN QUESTION 16). |
| **Malicious network** (Wi-Fi owner, ISP, anyone on the path, a malicious relay, a rogue STUN server) | See and alter traffic; block direct connections; see IPs and timing; make **one blind guess** at the pairing code. | Read or alter content (end-to-end AEAD, DTLS fingerprints authenticated through the PAKE channel); join a pairing without the code (one guess per code, then burned). | Denial of service and forcing the relay path. Metadata exposure. Burning someone's code (they just make a new one). A **blind** guess (an attacker who does not know the code) succeeds with probability about 1 in 1.68 million per code, and even then still has to get past the human word pick (1 in 512 if the person clicks blindly; 6.4). This row is about guessing only; an attacker who **knows** the code is the separate row below. |
| **Stolen device** (powered off) | Read what is on disk. | Read sealed stores without the OS keychain/login (OSCrypt: macOS Keychain, Windows DPAPI, Linux libsecret). | On Linux without a keyring Chromium falls back to a fixed key (tag `v10`, `posix_key_provider.cc`), which is obfuscation only: whoever reads the profile folder gets the vault key, the device keys and the install token. The cookies on that disk are protected no better, so the feature adds exposure of the *other* devices' state through the server copy and the pairing keys. Disk encryption is the real defence. Whether to allow the feature there at all is OPEN QUESTION 21. |
| **Stolen device** (unlocked, or malware as the same user) | Everything on that device, including the vault key and the right of a `full` device to sign roster changes: add attacker devices (which it can add itself, passing the word check on its own two screens), propose removing the owner's devices, grant sites to the cloud, push versions (4.2). | **Make a removal of the owner's devices effective sooner than 24 hours, alone or with devices it added itself** (there is no early confirmation, and devices on probation cannot propose or cancel, 5.4); keep receiving *new* sign-ins after the owner proposes its removal (the target is frozen at once, 5.4); approve a join, a removal or a cloud grant on Mac and Windows without the OS unlock (re-authentication); wipe honest devices or their cookies (a removed device keeps its data and can "Start over"); read what honest devices share after a removal is effective (keys rotate). | Cookies already on the device are the thief's. The devices the thief added stay until someone removes them (the Remove screen lists what the lost device added and asks which are yours, 24 hours, frozen at once). **A thief can freeze honest devices** by proposing their removal; an honest device that is not a target cancels it (or, if none exists, the honest targets themselves, last resort of 5.4). **A thief that asks first** (before the owner presses Remove) freezes the devices it names: they cannot propose, so Remove is closed to them; and **if the thief keeps one device of its own that it did not name, the honest targets cannot cancel either** and are removed after 24 hours unless the owner presses Start over; the thief gets no new sign-ins from this (frozen devices send it nothing), nothing is wiped, and the cost is a re-pair (5.4.2, 5.4.3). **With three or more devices, one of which (besides the one the Remove is pressed on) is not being removed and is more than a day old, the thief holding the owner's lost device cannot cancel the owner's Remove, whoever created the group or added whom** (a target may cancel only if no eligible device exists; the Remove screen computes this before it sends, 5.4.1). **With exactly two devices, when every other device is on probation, or when the owner removes all other devices too, the thief can cancel the owner's Remove of the thief's own device**: the screen says so and "Start over" is the way. A thief can also **delete the server copy of the vault** (any `full` device not on probation may, 10.2); local copies stay and devices offer to re-create it (12.3). **Linux has no OS re-authentication prompt**, so there the hold, the freeze and the notices are the only barrier. The person must in any case sign out at the sites, after Remove or Start over. |
| **Malicious website** | Run script on its own origin; set cookies; try to read other sites' data; guess that sharing is on. | Read the vault, other sites' data, the share list or the engine page; trigger a share (only Settings can change the list); make another device write cookies for **another** site (every bundle is scope-checked on apply: a `github.com` bundle may only contain `github.com` cookies and origins, 8.4). | A site that shares cookies across a registrable domain (e.g. `*.github.io`, `*.vercel.app`) could be pulled into a bundle: the site key uses the **registrable domain from the Public Suffix List including private registries**, so `a.github.io` and `b.github.io` are different sites. A site can plant junk in its own storage that other devices then import: bounded by size limits and by the fact that it is the same site's own data. Imported values are only written into the same origin, never executed by us. |
| **Malicious cloud sandbox** (or code inside it, or an operator acting as it) | Read every sign-in granted to it (cookies and storage, plaintext in the browser it runs); read the cloud device's private keys; use those logins; ask for more; **if the person switched on "Let the cloud update this sign-in" for a site, push a version for that site** through a local device (session fixation or planted storage, 4.2). | Obtain the vault key or any site not granted to it (it holds per-site keys only); **call any server vault route** (the cloud device has no server access, so it cannot list tags or delete or overwrite anything on the server, 10.2); write versions for sites without the signed write flag (rejected by devices and server); sign roster changes (role `cloud` never may, 5.4); write wraps for other devices; have a write applied silently (always asks, 8.4). | If a sandbox is compromised, granted sites are compromised. That is why the grant is per site, off by default, and revocation rotates that site's key. We, as operator, can see inside it. After a vault key rotation the cloud loses access until an honest device re-issues its grants (5.5). The sandbox is stock Chrome, not our build, so its protections are weaker than a local device's (13). |
| **Someone who guesses the pairing code blind** | Claim a code they have not seen and guess its two words in the single try. | Anything beyond that: a wrong guess burns the code. | 1 in 1.68 million per code (1296 x 1296), then the human pick below (1 in 512 if the person clicks without looking). The words do not add to the first figure (6.4). |
| **Someone who learns the pairing code** (shoulder-surfing, a photographed screen, a "support" scam where the person reads it out, a code typed into a phishing page) | **Claim the code before the person does. They know the words, so they need no guess: they win the race with probability about 1** (the real second device, if the person types the code at all, is told "That code is not valid"). They complete the key exchange and reach A's pick screen. They learn nothing from A: A sends no name, no site list and no key until its person picks the words (6.3). | Get A to release anything **unless A's person picks the three words that the attacker's device shows**: A never displays the words, so the pick cannot be passed by reading A's own screen. | **The only barrier is the human word check, and it can be defeated by talking.** The check works only if the person looks at their *own* other device, which (if the code was stolen) shows an error and no words, so they press Cancel. A scammer on the phone who says "pick river, tulip, copper" defeats it: the person has picked words they were told. If that happens the attacker joins, and receives the vault key, the roster and **every site currently shared in that group** and every one shared later, until noticed. After a pass the damage is bounded by: A's pick screen lists what is about to be handed over; a 24-hour probation for the new device; a notice on every other device with "Remove X" (the Remove screen lists what X added, 5.4.1); freeze at once on removal. A blind click on the picker passes 1 time in 512. **The screens therefore carry two warnings: never read your code out, and never pick words that someone tells you** (6.7). This is a human step and cannot be made certain by software. |
| **A tricked person** (support scam, phishing) | See 4.1. | | |
| **A hostile paired device, a cloud Space with write-back, a substituted cloud key** | See 4.2 (injection, session fixation). | | |
| **A site's own security** (token rotation, reuse detection, IP or fingerprint binding) | Not an attacker, but it can sign the person out everywhere. See 9.4. | | |
| **Another person on the same computer / other OS account** | Normal OS protections apply. | n/a | Out of scope. |

Properties we rely on and test (section 16): no plaintext canary string ever appears in any server table or on any network path; unshared sites produce no bytes; a revoked device cannot read versions written after rotation.

### 4.1 Tricking the person (phishing and "support" scams)

Two attacks, both human, both real. The software cannot make a deceived person safe;
it can make the deception harder, make the damage smaller and make the screens say
what is happening.

**(a) The attacker's code.** The attacker shows their own code (or QR code) and talks
the victim into typing it on the victim's device ("to verify your account"). Without a
defence, the victim's Space would join the attacker's group, and every site the victim
then ticked would flow to the attacker. Defences, in order of effect:
1. **Wording on every code screen** (6.7): "Only type a code you made yourself, on
   your other device. Never type a code someone sent, read out or showed you."
2. **The joining device shows who and what before it joins**: the other device's name
   (self-asserted), its kind, a short fingerprint of its key, the Space name, and the
   **names of the sites already in that group**. A group that is empty, or that has
   sites the person never chose, is a visible red flag. The person must press "Join"
   after reading that screen, after the word pick (6.3 rows 4 to 8).
3. **Joining replaces the Space's own group only through an explicit "Leave" step** and
   the old sites are not shared again until the person ticks them (6.6). A single code
   cannot silently swap the victim's group for the attacker's.
4. **Joining shares nothing.** After pairing, no site is shared until the person ticks
   it, and each tick shows the device names that will receive it. The first tick that
   involves a newly paired device asks for the OS unlock (Mac, Windows).
5. A banner for 24 hours after joining: "This Space now shares with: Ashu's MacBook.
   Not right? [Leave]".
6. Everything that arrives from a device is subject to the first-arrival question
   (8.4), so a malicious device cannot sign the person in to an attacker's account
   without a visible question.
7. **[5th pass] The verification words are shown only on the joining device and picked on
   the trusted one** (6.3). In this attack (the victim is on B, the attacker shows the code on
   A) the victim's B shows words, and the scam is to read them out to the attacker, who picks
   them on A: hence "Never read these words to anyone" on B. In the reverse attack (the
   attacker learned or was given the victim's code) the scam is to dictate words to the
   victim's A: hence "Never pick words that anyone tells you" on A. Neither is solved by
   software; both are the person's check, said plainly on the screens.

**(b) The signed-in attacker.** Someone who has the account password files a join
request from their own device. The person is then talked into tapping Approve and into
reading the two words aloud ("support needs them"). Defences:
1. **The approval prompt shows the new device's details** (6.5): its name (labelled as
   self-asserted), kind and CloudChromium version, how long ago it asked, a rough place
   taken from the request's network address when the platform provides one, and the
   **names of the sites it would receive**. "If you did not just set up this device
   yourself, press Reject."
2. **OS re-authentication** to approve, on Mac and Windows.
3. **The words screen says**: "Never read these two words to anyone. Support staff never
   need them. Only type them on the device you are setting up."
4. Rate limits: one open request per device id, five per group, each valid 15 minutes;
   "Reject and block this device" keeps that device id and key out for 24 hours; all
   other devices show the request too, so an unexpected one is noticed.
5. Signing in alone gives nothing (the owner's rule); the attacker needs the person.

Residual: a person who is fully deceived and approves still loses the sites of that
group. A joining device sees the sites of the whole group (not a subset), which is why
the prompt lists them.

### 4.2 Injection and session fixation

A compromised paired device, a device added through 4.1, a cloud Space with write-back,
or a substituted cloud key can push a version that (i) signs the person's other devices
in to an **attacker-controlled account** (the person then types private data into the
attacker's account) or (ii) plants localStorage or IndexedDB values that the site's own
script might trust. Controls, all in 8.4 and 9.4:
- **Scope check**: a version may only contain cookies and origins of its own site.
- **Not silent, ever, in these cases**: the first arrival of a site from a device; any
  version from a `cloud` device; any version that looks signed out.
- **A visible notice whenever a sign-in is replaced** on a device that already had one
  (one notice per site per 24 hours, so token refreshes do not nag), with Undo from the
  pre-apply snapshot (kept 30 days) and a "Recent changes" list that records every apply.
- Cloud write-back off by default and enforced (5.5).
Residual: after the person says "Use it", a hostile version from a device in their own
group is applied. The group is exactly as trustworthy as its least safe device, which
is why removing a device rotates keys and why joining shows what is shared.

### 4.3 A site's own security is also a threat to the person's logins

Not an attacker, but it matters as much: sites that rotate tokens, detect reuse or bind a
session to an address or computer can sign the person out everywhere when a copy is
used. Section 9.4.

---

## 5. Key hierarchy and rotation

All primitives exist in Chromium 160's WebCrypto and in Bun: AES-256-GCM, HKDF-SHA-256, HMAC-SHA-256, ECDH P-256, ECDSA P-256 (Ed25519 and ML-KEM are present in `components/webcrypto/algorithms` too; unneeded for v1). One PAKE call goes to BoringSSL in C++ (section 6).

```
Device (per install, created when the feature is first turned on)
  DK_kex   ECDH P-256 key pair      \  private halves stored sealed by OSCrypt
  DK_sig   ECDSA P-256 key pair     /  (Local State), never leave the device
  deviceId = random 128-bit id; deviceName = from the tab-sync device name

Vault (per Space/profile, created on the first device)
  VK       32 random bytes, "vault key". Never sent to the server. Never sent to the cloud.
  vkGen    integer, starts at 1, +1 at every rotation
  vaultId  random UUID (public)

Derived (HKDF-SHA-256, salt = vaultId, info = label)
  K_roster     "cc-login/v1/roster/<vkGen>"     encrypts device names (in the roster and in the server's device table)
  K_tag        "cc-login/v1/tag/<vkGen>"        keys the site tags (HMAC)
  K_list       "cc-login/v1/list/<vkGen>"       encrypts the shared-site list (name, flags)
  SK(site)     "cc-login/v1/site/<siteKey>/<siteGen>"   encrypts that site's versions
  siteTag      = base64url(HMAC(K_tag, siteKey))[0..22]      what the server sees as the site's name
```

- Every ciphertext is `v1 | keyId | nonce(12) | AES-GCM(ciphertext+tag)` with
  **associated data** that binds `vaultId`, `siteTag`, `versionId`, `parentId`,
  `siteGen`, `bundleFormat` so the server cannot swap one ciphertext for another.
- Every version is also **signed** (ECDSA by the writing device over the AD plus the
  ciphertext hash). Devices accept a version only from a device in their current
  signed roster.
- **Roster**: the list of devices {deviceId, sig/kex public keys, **role (`full` or
  `cloud`)**, addedBy, addedAt, `serverAck`, `nameEnc`}, `vkGen`, `rosterVersion`, the
  pending removals (5.4), signed by the device that made each change (and countersigned
  by the new device on addition). A device only trusts a roster change that is signed by
  a device already in the roster it trusts **and allowed by the table in 5.4** (a
  `cloud` device's roster signature is never valid). The very first trust comes from
  the human comparison of verification words (section 6). The public keys are not
  secret, so the roster is stored in the clear apart from device names (under
  `K_roster`; the server's table holds `name_enc`, never the name, 10.1).
- **Per-site grants (cloud)**: the cloud device holds `{siteKey, siteGen, SK(site),
  siteTag}` only, wrapped to its `DK_kex` (ECDH + HKDF + AES-GCM, "HPKE-style").
- **Per-site write flag**: `cloudWrite` (default false) is part of the signed site
  list and is mirrored as a signed `login_site_policy` row (siteTag and flag only,
  10.1). Rule in 5.5.

**Rotation**

| Event | What rotates | How |
|---|---|---|
| A device is removed or declared lost | `vkGen+1`: new VK, new `K_*`, new `SK(site)` for every site (new `siteGen` effectively through the new VK) | A reachable honest device generates VK', writes roster v+1 (removing the device), wraps VK' to every remaining device (over the server route as wraps; over P2P in the next contact), **re-issues the cloud grants (5.5)**, re-uploads every head under the new keys. Old versions are deleted from the live database; copies in database backups live until their window ends (10.4). The removal itself follows the rules in 5.4 (freeze at once, effective after 24 hours, no early confirmation). The removed device keeps what it already had. |
| A site stops being shared with the cloud | `siteGen+1` for that site | New `SK(site)` from VK; cloud's grant is revoked; cloud keeps what it already saw. |
| "Stop sharing" for a site | None needed. The site's versions are deleted from the server and tombstoned locally, and the site leaves the list. | |
| Any other time | **No scheduled rotation.** | Rotating on a timer gains nothing here: the secrets are the cookies, which the sites rotate themselves. |
| Device key compromised | Treat as "device lost". | |

**[2nd pass] Forks of the roster when only P2P is available.** Two devices can
remove different devices, or rotate, at the same time while offline from each
other. Rules so they converge without a server: (1) removals are monotonic; the
merged roster is the union of all removals seen. (2) If two rosters have the same
`rosterVersion` but different content, the one with the lower hash of its signed
body is the "base"; the other device's removals are re-applied on top of it by
the next honest device that sees both, which signs a merge entry
(`rosterVersion+1`, lists both parents). (3) Pending removals merge as a union (5.4.2: never refused, trimmed or reshaped), each with its own
hold clock; a cancel or a withdrawal applies to the removal it names; two removals that name each
other's proposers are void. (4) If both branches rotated the vault
key (`vkGen` the same, different VK), new versions are written under the base
branch's VK; the device on the other branch re-wraps to it when the merge entry
arrives, and its own newer versions are re-encrypted and re-signed as new
versions on top of the merged head. (5) Wraps bind `vaultId`, `vkGen`,
`toDeviceId` and the roster hash in their associated data, so a wrap cannot be
replayed against another roster. Tests: simulator scenario "two removals, then
meet" (section 16.2).

P2P detail: with three or more devices, an offline third device keeps the old VK
until it meets an updated device. Every message carries `vkGen` and the roster
version; once the third device learns roster v+1 it refuses the removed device. In
the window between, the removed device could still push versions to it. We state
this limit in the Settings text for "Remove".

### 5.4 Who may change the roster

Roles: `full` is a computer of the person that went through pairing; `cloud` is the cloud
Space's device. There is no third role. Words used below (**[5th pass]**, rewritten in the
6th and **7th pass**):

- **On probation**: a `full` device less than 24 hours after its `addedAt`, measured by each
  receiver's own clock from the moment it first saw the add (and by the server's clock on the
  server route), never by a timestamp the adder wrote.
- **Added by X**: follows the signed `addedBy` field of the roster, **transitively** (a device
  added by a device that X added is also "added by X"). **[7th pass] It is used for one thing
  only: to work out which devices a removal names (5.4.1). It gives no right and takes none
  away: nothing about who may cancel a removal depends on who added whom.** (The 6th pass barred
  every device "added by the proposer" from cancelling; in the commonest setup, one device that
  created the group and added all the others, that barred every honest device and broke the
  three-device promise. It is gone; see "Why a target may cancel only as a last resort".)
- **Targets of a removal R**: the devices R names, computed by the rule of 5.4.1 from the
  signed roster and R's own signed `roots` and `keep`. **The proposer is never a target.**
- **Live removal**: a pending removal whose proposer is neither frozen nor removed (5.4.2).
- **Frozen**: a device that is a target of at least one **live** removal.
- **Eligible to cancel a removal R proposed by P** (**7th pass**, rewritten): a device with role
  `full`, **not on probation**, **not P**, **not a target of R**, and **not frozen by a live
  removal whose proposer is not itself a target of R** (so a thief cannot make your other
  devices ineligible by asking to remove them first, 5.4.2 rule 4). A **target** of R is *not*
  eligible, with one exception: **a target may cancel only when no device at all is eligible**
  (the "last resort", see "Why a target may cancel"). Whether an eligible device exists is
  computed from the signed roster and each receiver's own clock (devices) or the server's clock
  (server), so the rule cannot be bent by a claim in the request. **Before it sends a Remove, the
  proposing device computes this same function and tells the person which case applies (5.4.1).**

Roster operations and who may sign them:

| Operation | Who may sign it | Conditions |
|---|---|---|
| Add a `full` device | any `full` device that is not on probation and not frozen (the approver), countersigned by the new device | The human check of the verification words (6); OS re-authentication of the approver on Mac and Windows; a notice on every other device: "X was added by Y. Not you? [Remove X]" (opens the Remove screen of 5.4.1, which lists what X added); the new device is on **probation for 24 hours**: it **cannot approve devices, propose removals or cancel removals**, and receives no cloud grants |
| Add the `cloud` device | any `full` device not on probation | Section 13; the cloud may never sign anything in the roster |
| A device leaves ("Leave this group") | that device, frozen or not | immediate |
| Remove a device within its 24 h probation (undo a mistaken add) | the device that added it | immediate (it only reduces access) |
| Propose a removal (**7th pass**: the signed op carries `roots` and `keep`, 5.4.1; it also lists the resulting targets by name for display) | any `full` device that is not on probation and **not frozen** | **The targets are frozen at once** (below). The removal is **effective 24 hours** after the first sighting. **There is no way to make it effective sooner.** The proposer is never a target. It is never refused, trimmed or reshaped because a device is already named by another removal (5.4.2). At most one proposal per proposer per hour; at most 3 pending per proposer. OS re-authentication to propose (Mac, Windows) |
| Withdraw one's own removal | the proposer, **frozen or not** | immediate; releases only that removal (5.4.2 rule 3) |
| Cancel a pending removal | any device **eligible** for that removal (above); a target only under the last-resort rule | Unfreezes the targets unless another live removal still names them. Every `full` device shows the pending removal as a notice. A cancel signed by a device on probation, by the proposer (it withdraws instead), or by a target while an eligible device exists, is ignored |
| Remove the `cloud` device, or stop a site's cloud grant | any `full` device not on probation | immediate (it only reduces access) |
| Grant a site to the cloud, or set the cloud write flag | any `full` device not on probation | OS re-authentication; the flag change is signed and mirrored to the server (5.5) |
| Rotate the vault key | the first honest device that sees a removal become effective | New VK wrapped to every remaining device; the server accepts these wraps only from that device and only once each (10.2) |
| Delete the vault on the server | any `full` device not on probation and not frozen; **a frozen device only as the last step of its own Start over** (5.4.3, 10.2) | Never deletes any device's local data; devices notice the vault is gone and offer to re-create it from their local stores (12.3) |
| "Start over" | any device, alone, frozen or not | New `vaultId` and VK from its own local data, **and a signed Leave of the old group** (5.4.3); nobody can cancel it; the old group stays as it was for the devices that have not left |

**Why there is no early confirmation (5th pass).** The first draft let "a second full device"
make a removal effective at once. A thief with one unlocked device T adds a second device X it
controls (no OS unlock on Linux; on Mac and Windows only the OS password, which a thief with an
unlocked session may have), waits out X's probation or not, and then T proposes removing every
honest device and X confirms. Banning confirmation by devices on probation or added by the
proposer is not enough either: X can propose and T confirm. Since the software cannot tell
two devices of one thief from two devices of one owner, **confirmation is removed**: the
24-hour delay always applies and the hold is made safe by freezing (next).

**What freezing does.** From the moment a removal is first seen, for every target:
1. every honest device stops sending it versions, wraps and cloud grants (queued ones are not
   delivered), and closes its data link to it (the link may carry a "frozen" notice only);
2. versions written by the target after that moment are **held** in `pending` with "held while
   its removal is pending" and are applied only if the removal is cancelled;
3. the server answers every request of the target with `423 LOCKED_PENDING_REMOVAL`, apart from
   reading the roster and the removals, cancelling (if eligible), **withdrawing its own removals**,
   leaving, creating a new vault, and **deleting the old vault as the last step of its own Start
   over** (10.2); it serves it no site versions;
4. the target's own roster signatures are ignored while it is frozen, except Cancel, Withdraw and
   Leave; **it cannot sign a new removal** (5.4.2 rule 5).
This is what makes the lost-device advice safe: the moment the owner presses Remove, the lost
device gets **nothing new**, so a sign-in the owner renews at the site during the 24 hours is not
copied to it. Freezing is symmetrical, so a thief can freeze honest devices; they are not harmed
(their local data is untouched, nothing is wiped) and an eligible device can cancel (the targets
themselves when nobody else can).

**Why a target may cancel only as a last resort, and why "added by the proposer" no longer
matters (6th pass; corrected in the 7th).** A removal can be proposed by a thief against honest
devices (the honest ones must be able to stop it) or by an honest owner against a stolen device
(whose holder must *not* be able to stop it). The software cannot tell these apart, so the rule is
built from what it can see. (1) **Devices that are not targets decide.** If any device that is not
a target, not the proposer and not on probation exists, only such devices may cancel. With the
owner on a laptop L1 (proposer), a second laptop L2 and a lost phone (target), L2 can cancel and
the thief holding the phone cannot: **this holds whichever of the three created the group and
whoever added whom**. So **with three or more devices, at least one of which (besides the one
the Remove is pressed on) is not being removed and is more than 24 hours old, the thief cannot
undo the owner's Remove**; and a thief proposing
against one honest device is stopped by any other honest device. (2) **Last resort.** If *no*
such device exists, the targets may cancel, because otherwise a thief could remove every honest
device with nobody able to object. The cost, stated plainly: **with two devices (proposer plus
one target), when every other device is on probation, or when the owner is removing every other
device too, a thief holding a target can cancel the owner's Remove.** The owner's unilateral tool
is "Start over" (5.4.3). The Remove screen tells the person which case they are in **before**
sending (5.4.1), so this is never a surprise. (3) **What was dropped and what it cost.** The 6th
pass also barred devices "added by the proposer" from cancelling, to stop a thief proposer's own
accomplice (a device the thief added and did not name) from counting as "another device" and so
switching the last resort off for the honest targets. But a thief proposer and an honest
proposer look identical to the software (a proposer with children that it did not name), and the
bar made the last-resort cancel available to the thief in the most common honest setup: one
laptop creates the group and adds everything else. The bar is removed. **What this costs, stated
plainly:** a thief that proposes removing all of your devices and keeps one device of its own
that it did not name stops your devices from cancelling (they are not last resort any more); they
are frozen and are removed after 24 hours unless you press **Start over** on one of them (5.4.3).
The thief receives no new sign-ins from this (frozen devices send it nothing), nothing is wiped,
and the cost is a re-pair, never a login. My priority (D26, question 23): a Remove that a thief cannot undo matters more than a thief's removal that an honest device cannot stop, because the first stops new sign-ins reaching the thief and the second costs only a re-pair.

#### 5.4.1 What a Remove names, and the Remove screen (7th pass, new)

The signed removal carries `roots` (the devices the person named; never the proposer) and
`keep` (devices the person said are theirs), and, for display only, the resulting list of targets
by name. **The targets are a function of the signed roster and of those two lists, computed the
same way by every device and by the server:**

```
targets(R) = the smallest set T such that
    every device in R.roots is in T                          (the proposer P is never a root)
    a device Z added by a device in T is in T,               (signed addedBy, transitively)
        unless Z is in R.keep or Z is P
```

Consequences, each a test (I10, 16.2):
- **The proposer is never a target, and nothing that is reachable only through the proposer is
  swept in.** If the lost device L created the group and added P (the device in the person's
  hand), P stays and so does everything P added, because they are reached only through P. (A root
  that is itself something P added, such as the lost phone that this laptop added, takes what it
  added with it as usual.) An op whose roots include P is ignored by devices and server.
- A device the person keeps stays out together with everything it added, unless one of those is
  named in `roots` itself (a stranger hidden under a kept device is named by the person's "Not
  mine" answer).
- A device added under a target **after** the op was signed (the thief adds one before it hears
  of the freeze) is a target too; a device added under P or under a kept device is not.
- Nothing about the target set depends on any other removal (5.4.2).

**The Remove screen** (U6b; texts in 6.7). The person opens the lost device on **the device they
are holding (P)**; the row for P itself offers only Leave and Start over, never Remove.
1. **Candidates.** `C` = the targets that a Remove naming only L would have, minus L itself: what
   L added (directly or through others) **other than P and what is reachable only through P**.
   If `C` is empty (a lost phone that added nothing, a lost device that added only things P
   added), go to step 3.
2. **"Which of these are yours?"** One row per device in `C`: name (as the device says it), kind,
   "added by <adder> on <date>", last seen. Two choices, **neither pre-selected; the Remove button
   stays disabled until every row has an answer**: "Mine, keep it" or "Not mine, remove it".
   "I am not sure" is a third button and counts as "Not mine" (a removed device costs one re-pair;
   a kept stranger keeps receiving your logins and can cancel your Remove). A line above the list
   says: "A device you keep stays in your group and can cancel this removal." If P was itself added
   by L or by something L added, the screen says "This device was added by <L>. It stays." Where
   that makes `C` list **all** of the person's other devices (the lost one created the group and
   added the rest), the person has to say "Mine" for each of them: there is no "remove everything
   it added" shortcut that a non-expert could accept by accident, and the button states the count
   ("Remove 1 device, keep 2"). "Mine" answers go into `keep`, "Not mine" answers into
   `roots` (next to L).
3. **"Who could cancel this?"** The screen runs the eligibility function of 5.4 on the draft
   (targets as chosen, P, the roster it holds) and shows the result:
   - at least one eligible device: "<names> could cancel this. Nobody holding <L> can." (This is
     the three-device promise, now checked rather than assumed.)
   - none, and the reason: "Nobody except the devices you are removing could cancel this. Whoever
     holds <L> could undo it. [reason: you have two devices / your other devices were added less
     than 24 hours ago and can count from <time> / you are removing all your other devices]
     [Start over] (recommended) [Remove anyway]".
   The computation is the one the devices and the server will run, so what the screen predicts is
   what happens (invariant I10(g)). It is repeated when the person presses Remove, against the
   newest roster; if a device appeared in between ("<X> was added by <L> a minute ago"), the
   person is taken back to step 2 for it.
4. OS re-authentication (Mac, Windows), then the proposal is signed and sent.

Worked cases (all are scenarios of the simulator; tree shapes are *added by* edges):

| Setup | Pressed on | Candidates `C` | Targets | Who could cancel |
|---|---|---|---|---|
| L1 created the group and added L2 and the phone; **phone** lost | L1 | none | phone | L2 (the reviewer's case; the 6th pass said nobody) |
| same, L1 lost | L2 | the phone (L1 added it) | L1, plus the phone if the person says "Not mine" | the phone if kept; nobody if removed too (warning, offer Start over) |
| L1 added L2, L2 added the phone, L1 lost | L2 | none (the phone is P's) | L1 | the phone |
| L1 added L2 and the phone; the phone added a tablet; phone lost | L1 | the tablet | phone, plus the tablet if "Not mine" | L2 |
| two devices, one lost | the other | none | the lost one | nobody: warning, Start over |

#### 5.4.2 Removals that overlap (7th pass, new)

The earlier text said both "a device is the target of at most one pending removal" (10.3) and
"pending removals merge as a union of proposals, each with its own clock" (5, rule 3). These
disagreed. The single rule set is:

1. **Union, never a refusal and never a silent drop.** Any number of removals may be pending. A
   device may be a target of several. Each removal's targets come from 5.4.1 alone; a removal is
   not refused, trimmed or reshaped because a device is already named by another one.
2. **Each removal has its own 24-hour clock** (from its own first sighting, never extended). A
   device is frozen while it is a target of at least one live removal and is removed when the first
   removal that names it becomes effective; any others that name it end as `moot`.
3. **Withdrawing or cancelling one removal changes nothing about any other**: not its target set,
   not who may cancel it. (Example: a thief proposes to remove X, a device it added; you then
   Remove the lost phone, and X is in your list because the phone added it. The thief withdraws its
   own proposal: X is still a target of yours, still frozen and still unable to cancel it.)
4. **Eligibility is not shaped by someone else's freezes.** For the cancel of R, a device that is
   frozen only by live removals whose proposers are targets of R **is still eligible** (the thief's
   earlier request to remove your second laptop does not stop the second laptop cancelling your
   Remove of the thief's device). A device frozen by any other live removal, for instance your own
   earlier Remove of a different lost device, is not eligible for R.
5. **A frozen device cannot propose a removal**, not even against the device that froze it
   (allowing that would let two devices freeze each other back and forth without end). It may
   **withdraw its own removals**, cancel (if eligible), Leave and Start over. **So a frozen proposer
   may withdraw; this is harmless by rule 3**, because a withdrawal only releases people.
6. **A removal is live only while its proposer is neither frozen nor removed.** When a live
   removal freezes the proposer of another, that other removal is `void`: it freezes nobody (the
   thief's earlier request against your second laptop dies the moment you freeze the thief). If two
   removals name each other's proposers (signed before either device saw the other, possible only
   without the server), both are `void`, nobody is frozen, and each side is told "these two
   requests crossed; nothing was removed" and may propose again. On the server route the second is
   refused with `423` (rule 5), so the race cannot happen there. When a removal becomes effective,
   every removal proposed by the removed device is void. *Evaluation (step S7c):* a pending
   removal is `live` when every pending removal that names its proposer is already `void` (so one
   whose proposer nobody names is live at once), and `void` when a `live` one names its proposer;
   repeat until nothing changes; what is left (removals that name each other's proposers, in a
   cycle) is `void`. **A removal that was `void` and becomes `live` again (the removal that voided
   it was cancelled) starts a fresh 24 hours and is announced again**, so a thief's old proposal
   cannot come back already due.
7. **Limits** (10.3): one proposal per proposer per hour, at most 3 pending per proposer, and **no
   vault-wide cap** (a thief could fill a vault-wide cap and keep yours out).

Cases the simulator replays (I10(f)): (a) the thief proposes against your second laptop, then you
Remove the thief's device: the thief is frozen, its proposal is void, the second laptop is free
and can cancel, the thief cannot. (b) The thief proposes against X, you name X too, the thief
withdraws: X stays a target of yours. (c) **The thief proposes first against all of your devices:**
they are frozen, cannot propose (so Remove is closed to them) and can cancel only by last resort,
which works only if the thief has no unnamed device; otherwise press Start over (5.4.3). The
screens of a frozen device say exactly this. (d) Two crossed proposals without the server. (e) A
withdrawal by a frozen proposer.

#### 5.4.3 Start over, and what it leaves behind (7th pass, new)

"Start over" is the unilateral escape: it works on any device, frozen or not, and nobody can
cancel it. **It changes only the device it is pressed on.** The other devices of the old group
are still in it, still share new sign-ins with it, and so still send them to the lost device,
until each of them also leaves. So Start over is a procedure, not a button:
1. The device S creates a new `vaultId` and VK from its own local data (as before), and **signs a
   Leave of the old group (reason `started_over`)**, sent by every route it has: the server if
   signed in (a frozen S may do so), direct links, and the next contact for devices that are
   offline. S keeps its old sealed store 30 days.
2. S shows a **checklist**: "Your new group has this device only. Your other devices are still
   in the old group, which includes <lost device>, and still share new sign-ins with it. On each
   of them: Settings > Share sign-ins > Leave, then Add a device and pair it with this one."
   Each device the old roster knew (other than S and the lost one) is listed and ticked off when
   its own signed Leave arrives or it appears in the new group. (A device the thief added that S
   never saw is not listed; the person cannot tick what the software cannot name, so the
   sentence about the old group still says "may include other devices you do not know".)
3. A device still in the old group that receives S's signed Leave shows: "<S> started a new group
   because a device was lost. You are still sharing with the old group. Sharing with it is
   **paused** until you choose. [Leave and join the new group] [Keep sharing with the old group]".
   Paused means it sends no new versions to that group; receiving goes on. (A thief can send a
   signed Leave of its own and so pause honest devices' sharing; the cost is one tap.)
4. **Signed in, the old server copy.** After S has created the new vault, it deletes the old
   server vault. **While S is frozen (the thief asked to remove it first), `DELETE /vaults/:v` is
   refused with 423 for every other purpose; the one exception is this request when it carries the
   proof of 10.2 (the new vault exists, was created by the same device key within the last hour and
   names the old one as `startedOver`).** A frozen thief can do the same and delete the server
   copy; the damage is that honest devices are offered "recreate it" (12.3), which loses nothing
   because local stores are the source of truth. If the delete is refused or the device is
   offline, S says "The old server copy is still there. It no longer receives anything from this
   device. Delete it from another device after that device has left." The important step is Leave
   on every device, not the deletion.
5. A device that finds the old server copy gone after a started-over Leave has been seen says "The
   old group was deleted because <S> started a new group. [Join the new group] [Recreate the old
   group]" and never defaults to recreating.
6. If the person first pressed Remove (so the lost device is frozen and receives nothing from
   honest devices) and then Start over, the interim is covered; if the lost device cancelled the
   Remove by last resort, it is not (the case Start over is for).

**What this bounds, against a thief with one unlocked device T and any number of devices it
added.** (invariant I10) (1) The thief cannot make any removal of a device it did not add
effective in less than 24 hours: there is no confirm path, and devices on probation cannot
cancel; a target cannot cancel while an eligible non-target exists, which is what stops a thief
holding the owner's lost device from undoing the owner's Remove, **in every shape of the add
tree**. (2) During those hours every honest device that is not a target sees the notice and can
cancel; the targets can too if no other device could. (3) The thief cannot approve a new device
or grant a site to the cloud on Mac or Windows without the computer's unlock. (4) A removed
device **wipes nothing**: when a removal becomes effective, the removed device stops syncing and
shows "This device was removed by X", keeps its sealed local store for 30 days, and offers "Start
a new group with the sites on this device" or "Dismiss". A hostile removal costs a re-pair, never
a login. (5) A thief's earlier or overlapping proposals cannot change the owner's target list, who
may cancel the owner's Remove, or whether the owner's Remove goes ahead (5.4.2).

**What it does not bound.** (a) **Two devices, or any group in which no other device exists that
is not a target and more than a day old** (every other device is on probation, or the owner is
removing them all): a target may cancel the other's removal (the last-resort rule above). The
Remove screen says so before it is sent. The owner's way out is "Start over" (5.4.3); if the owner
is signed in, the old server copy is deleted by it, so the thief can no longer reach the ciphertext
through our server. (b) Everything the thief's device already has. (c) On Linux there is no OS
re-authentication, so there the delay, the freeze and the notices are the only barrier. (d) A
removal never takes back what a device already received. (e) A device that is offline (or
unreachable directly) when the proposal is made does not know about the freeze until it next
connects; until then it may still send to the target over a direct link. The server route has no
such window, because the server enforces the freeze. (f) **The thief that asks first** (5.4.2
case c) can freeze all of the owner's devices, close Remove to them, and, if it keeps a device of
its own that it did not name, stop them cancelling; the owner's answer is Start over on one
device and Leave on the others. (g) **Start over on one device does not remove the others from
the old group**; each must leave (5.4.3). All of this is a delay and a notice, not a way to tell
an honest device from a stolen unlocked one.

### 5.5 The cloud device: write flag, rejection and grants after a rotation

- **Writes by the cloud are rejected unless allowed.** A version whose writing device
  has role `cloud` is valid only if, at that version's `siteGen`, the site's signed
  `cloudWrite` flag is true. **Devices check this when a version arrives and refuse it**
  (reported as "Your Cloud Space tried to change github.com without permission"). **The
  server checks it too**, from the `login_site_policy` row for that `siteTag` (it cannot
  read the site name, only the tag and the flag), and refuses the upload with
  `403 CLOUD_WRITE_NOT_ALLOWED`. (The upload is made by a local `full` device on the cloud's
  behalf: the cloud device has no server access of its own, 10.2, 13. The server learns the
  writer from the version's signed header, not from the caller.) The flag is signed by a `full` device, so the cloud
  cannot set it. Even when the flag is set, versions from the cloud are never applied
  silently (8.4).
- **Re-issue after a vault key rotation.** `SK(site)` is derived from the VK, so a
  rotation changes every site key. The cloud holds only per-site keys, so after any
  rotation it cannot read or write new versions until an honest `full` device sends it a
  fresh grant for each site still switched on (`{siteKey, siteGen', SK'}` wrapped to the
  cloud's `DK_kex`, over the worker channel of section 13). The device does this
  automatically (the choice was already made), queues it as a `pendingGrant` in its
  outbox if the sandbox is stopped, and delivers it when the sandbox next runs. If the
  cloud device was the one removed, there is no re-grant. Nothing the cloud already saw
  is recalled.

### 5.6 Recovery, and keys at rest

**Recovery**: none (owner decision). Losing every device = signing in to those sites
again. There is no recovery code, no server escrow. (OPEN QUESTIONS lists "optional
recovery code" only to record that I deliberately left it out.)

**At rest on a device**: the cached head and alternate versions, the outbox, and the
VK are in a profile-directory store sealed with OSCrypt (`os_crypt_async::Encryptor`;
macOS Keychain, Windows DPAPI, Linux Secret Service/portal, else the fixed `v10` key
as noted). In Chromium 160 the old sync `OSCrypt` is gone; only the async API exists
(`components/os_crypt/async/browser/`), and `CloudAccountService` already uses it.

**Linux without a keyring (5th pass; OPEN QUESTION 21).** There the active key provider is
`posix_key_provider` (tag `v10`, the fixed key "peanuts", PBKDF2 with one iteration), which is
obfuscation, not protection; the same tag `v10` on Linux therefore means "no real protection"
(`Encryptor::provider_for_encryption()` returns the tag, `components/os_crypt/async/common/encryptor.h:173`;
that this tag is unique to the fixed-key provider on Linux was read in the two provider files,
not run). Everything sealed under it (the vault key, `DK_kex`, `DK_sig`, the install token, the
cached heads) can be read by anyone who can read the profile folder, and there is no OS
re-authentication to protect approvals (5.4). Options: (a) **do not offer the feature** when the
tag is `v10` on Linux, with a sentence that says why; (b) offer it with a prominent warning; (c)
offer it and add a passphrase of the person's own that wraps the device keys (a new feature, not
designed here). **Recommendation: (a)** for the first release, because the cost of being wrong
is a stolen disk image giving access to every shared sign-in and, if signed in, to the server copy.
The cookies on that disk are protected no better, so this is a choice about how much extra to
expose, and the owner decides.

---

## 6. Pairing protocol

### 6.1 Goals

One-time use, 15 minutes, short enough to type, an attacker with the network and our
server still gets **one** guess, and a person can verify the other side by words or
a QR code.

### 6.2 The code

```
code = NNNN-word-word            e.g. 4821-maple-orbit
 NNNN   "nameplate": 4 digits, handed out by the rendezvous server, unique among active codes. PUBLIC.
 word   two words from a 1296-word list: about 20.7 bits of SECRET. [3rd pass] The EFF short list has no licence stated on its announcement page (footer says only "Copyright (CC BY)"): confirm it or make our own list (open question 11).
password = "cc-login-pair/v1/" + NNNN + "/" + word + "-" + word
```

QR code variant: carries `NNNN` plus a **128-bit random secret** instead of the
words, so a camera pairing has no guessable part (the verification words are still
shown on the joining device and picked on the other, optionally skipped by the person because
the secret is strong; skipping removes the human check against a leaked QR image, so the screens
default to doing the pick).

**The QR path needs a scanner, which does not exist in our browser today (4th pass).**
Chromium 160 desktop has a QR *generator* (`components/qr_code_generator`) but no scan
flow. The Shape Detection `BarcodeDetector` is implemented for macOS (Vision) and
Windows in `services/shape_detection`, and the provider is a stub that logs "Platform
not supported" elsewhere (`barcode_detection_provider_impl.cc`), so on Linux there is
none. Scanning one laptop's screen with another laptop's webcam therefore needs: a
`getUserMedia` page in a `chrome-untrusted://` surface, camera permission granted for
that page only and the camera released the moment a code is read or the dialog closes,
and a bundled JavaScript QR decoder (candidate: an Apache-2.0 or MIT library; licence to
be checked when chosen; not chosen here). It is also awkward in practice (screen glare,
laptop webcam resolution, no phone app). **Recommendation: v1 ships typed codes and a
QR *display* only; the scanner is an optional extra (not in the table of section 17) that can be cut
without changing anything else** (OPEN QUESTION 18).

### 6.3 Messages

Transport for these messages is a **mailbox** (two queues per rendezvous, one per
side), carried by our launcher (`/api/login-sync/rendezvous/...`, section 10).
Signed out: anonymous mailbox. Signed in: the mailbox is the pending join request of
the account (section 6.5). The protocol is identical. "A" is the device that already has
the group; "B" is the one joining.

| # | From | Message | Content |
|---|---|---|---|
| 0 | A (shows code) | `open` | Server returns `nameplate`, `rendezvousId`, expiry (15 min). A picks the secret words locally. |
| 1 | B (enters code) | `claim` | `nameplate`. Server marks it claimed (a second claim is refused as "not valid") and returns `rendezvousId`. |
| 2 | A, B | `pake1` | **[3rd pass]** Prefer **CPace** (BoringSSL `CPACE_CTX_new` at line 253, `CPACE_generate_msg` at 274, `CPACE_process_msg` at 286, `third_party/boringssl/src/include/openssl/curve25519.h:236-290`, CPACE-X25519-SHA512 per draft-irtf-cfrg-cpace; it takes a channel id, session id and associated data) behind a small wrapper, so the primitive can change; SPAKE2 (documented against draft-irtf-cfrg-spake2-02, precedent `remoting/protocol/spake2_authenticator.cc`) is the fallback. CPace is still an Internet-Draft; either needs an independent crypto review. Messages, in SPAKE2 terms (BoringSSL `SPAKE2_generate_msg`, role A and B, identity strings `cc-login-A` and `cc-login-B`, password above). Result: shared key `K`. |
| 3 | A, B | `confirm` | `HMAC(K, "confirm/A or B" + transcript hash)`. A wrong password means a mismatch here: **the code is burned**; the server never learns whether the password was close. |
| 4 | derived on both | verification words | `HKDF(K, "sas" + transcript hash)` mapped to 3 words from the same list (about 31 bits). **[5th pass] Only B renders them** ("Pick these three words on your other device. Never read them to anyone."). **A never displays them**; A renders a **picker**: for each of the 3 slots, 8 choices (the right word and 7 distinct random decoys from the list, in random order). The engine's view-model for A holds only the shuffled choices and a `checkPick()` result, never a field that marks the right words, and A's page process never receives the words (a unit test asserts this, 16.1). The person on A picks one word per slot and presses "Send". A wrong pick, Cancel on either side, or no pick within 60 seconds aborts and burns the code. A blind pick passes with probability (1/8)^3 = **1 in 512**; that is not a barrier against a careless person, only against a random click. A's picker screen also shows B's self-described name and kind (from message 5) and the list of what A would hand over, and the line "If your other device showed an error or no words, or if anyone is telling you which words to pick, press Cancel." **What the words prove, exactly:** that the device the person is holding as "my other device" has the same key K as the device running this session. They do not protect against an attacker who knows the code (6.4): that attacker's own device shows words that nobody else sees. QR path: optional (6.2). |
| 5 | B | `hello` (AEAD under `K_enc = HKDF(K,"enc")`) | B's `deviceId`, `deviceName`, platform, `DK_kex.pub`, `DK_sig.pub`, key fingerprint, capabilities. Sent right after `confirm`, because A's person needs to see who is asking. It reveals nothing about A. It is self-described: A shows it as "(it says this about itself)". |
| 6 | A | `offer` and `hello` (AEAD under `K_enc`), **sent only after a correct pick** | **[5th pass]** Nothing about A or its group is sent before this point: not A's device name, not its keys, not the Space name, not the names or number of shared sites. After a correct pick: A's `hello` (same fields as message 5), A's Space name, and **the number and names of the sites already in the group** (the encrypted site list, opened with a key derived from K, not from VK). B's "You are joining ..." screen is built from this (4.1, 6.7). If the pick was wrong or cancelled, the code is burned and B learns nothing. This closes a leak in the earlier draft, where a code-holder obtained A's name and site list (asset (c), section 4) even if the person then cancelled. |
| 7 | B | `join` | Sent when B's person has read the offer and pressed "Join". "Cancel" burns the code. |
| 8 | A | `grant` (AEAD), **only after** message 7 | Depends on B's own group (6.6). For the chosen Space: `vaultId`, `VK`, `vkGen`, roster v (A and B, countersigned by B), the encrypted site list (`K_list`), and if there was prior history the head versions are *not* sent here; they flow by sync after pairing, and the new device is on probation for 24 hours (5.4). Also `pairSecret PS` (32 random bytes). |
| 9 | A, B | `sdp` (AEAD) | WebRTC offer and answer, with ICE candidates. Because they travel under `K_enc` the server sees neither IPs nor DTLS fingerprints, and the fingerprints are thereby authenticated. |
| 10 | B | `done` | The rendezvous is deleted. |

Later reconnections (no code needed). Two values are derived from `PS` and the UTC day
(`dayIndex`; a device tries today's and yesterday's):
`chanId = base64url(HKDF(PS, "chan-id/" || dayIndex))` (256 bits, sent in the URL path) and
`chanToken = base64url(HKDF(PS, "chan-token/" || dayIndex))` (256 bits, sent in the header
`X-Channel-Token`, never in the URL). **[5th pass] What the server verifies, and what it
stores.** The server never has `PS` and cannot compute any HMAC of it, so it does **not**
check a proof of knowledge in the HMAC sense (the earlier draft said it did; that was
unimplementable). It does exactly this: on the first request for a `chanId` it stores
`SHA-256(chanToken)` in `login_channel` (10.1) together with an expiry 25 hours after the last
request; on every later request it compares `SHA-256` of the presented header with the stored
hash in constant time and answers `404` otherwise. So the channel is a **capability**: whoever
knows both values can post and read frames; nobody else can, and the values are 256-bit,
unguessable and rotate daily. The path (which hosting logs record) therefore does not suffice to
read or post; the header does. The server itself sees both values on every request, so it can
post, read, drop, delay or replay frames; frames are AEAD-protected and signed under keys
derived from `PS`, and carry sequence numbers, so it can disturb but not read or forge them. A
stranger who learns a `chanId` before the first honest request could register their own token and
lock the pair out for that day (denial of service only; devices fall back to the next day's
channel, the signed-in route or a new pairing). **What the server stores about pairs:** per
channel, a random-looking id, a token hash and an expiry (at most 25 hours after last use), plus
frames for at most 60 seconds; no `PS`, no device ids, no vault ids. A channel id that never
changed would let the relay and the launcher link the same two devices across sessions and
networks, which goes beyond the owner's "IP addresses, sizes and timing"; changing it daily limits
that to one day at a time. IP addresses and timing still link two devices that talk often from the
same networks, and the signed-in route links all of an account's devices by design. The privacy
page says exactly this (section 15).

### 6.4 Brute-force and abuse limits

| Limit | Value |
|---|---|
| Guesses per code | **1**. Any failed `confirm`, a wrong pick, or "Cancel" burns the code. |
| Code lifetime | 15 minutes from `open`, enforced by the server and by A's own timer. |
| Single use | After message 10 the rendezvous is deleted; replay gives "That code is not valid". |
| Same error for unknown, expired, burned, claimed | "That code is not valid." (no oracle for the nameplate or the state). |
| Nameplate guessing | 10 claims per minute per IP and 50 per 10 minutes, then 429 with growing delay. |
| Creating codes | 5 per 10 minutes per IP, 30 per hour per install (when it has one), 500 active globally. |
| **Blind guess** (attacker who has not seen the code) | Must claim the code before the person does and guess the two code words in the one allowed try: about **1 in 1.68 million** (1296 x 1296) per code. Then the attacker would also need the person to pick the attacker's three words on A (below). A QR code carries 128 secret bits, so a blind guess is hopeless there. |
| **Learned code** (attacker who has seen or been told the code) | **This is not a guessing problem and the 1 in 1.68 million does not apply.** The attacker knows the words and wins the race to claim with probability about 1. The *only* barrier is the human word pick on A. |
| **Blind pick** (a person who clicks without looking) | 1 in 512. |
| **Dictated pick** (a person told which words to pick, for example by a "support" caller) | No barrier at all. Only the warning on the screen (6.7) and the person's habits stand in the way. |
| Message size and count | 64 KiB per message, 40 messages per rendezvous. |
| What the server stores | Nameplate, state, expiry, a hash of the requester IP for limits (deleted with the row), opaque ciphertext messages. |

**What the verification words are for.** With a PAKE, an attacker who does not know the code
cannot end up with the same K as A, so the `confirm` step fails and the code is burned. The
words therefore add nothing against that attacker. Their one job is to tie the human to the key:
the person looks at the screen of "my other device" and picks what it shows, and only a device
that really holds the same K as A can show the words that make the pick correct. **Direction
matters (5th pass).** If A also displayed the words and asked the person to pick them, the pick
could be passed by reading A's own screen, and the check would protect against nothing. So:
B shows, A only picks (4 in the table above). If an attacker who knows the code claimed first,
the real B is refused ("That code is not valid") and shows **no words**, so the person has
nothing to pick and must press Cancel. The design says so on the screens:
- A's picker screen says, always: "Your other device is showing three words. Pick them. If your
  other device showed an error or no words, or if anyone is telling you which words to pick,
  press Cancel."
- B's error text for any failed claim is the same for every cause (no oracle) and says: "That
  code is not valid. If you just made it yourself, someone else may have used it: press Cancel
  on your other device and make a new code."
- A cancels itself 60 seconds after showing the picker if the person has not chosen, and the
  code stays burned.

**The honest residual risk.** A person who is persuaded to read out their code and then to
pick words they are told (a "support" call, a phishing page that asks for both) is joined to
the attacker's device. The software cannot prevent that. It limits the damage (A's picker lists
what will be handed over; probation; notices on every other device; freeze on removal, 5.4) and
it repeats the two warnings of 6.7. An attacker can also annoy by burning codes; that costs the
person a new code, nothing more.

### 6.5 Signed-in join (same protocol, account mailbox)

1. New device N (signed in to the account, install linked) posts a **join request**
   to `/api/login-sync/vaults/<vaultId>/join` with its deviceId, public keys and
   name. (N finds vault ids through `GET /api/login-sync/vaults`, which lists vault
   ids and creation times only.)
2. Devices already in the vault see "N wants to join" (they poll or open Settings).
   The prompt shows the new device's details (**4.1(b)**): its self-asserted name,
   platform and CloudChromium version, `created_at` as "asked 2 minutes ago", a rough
   place derived by the server from the request's network address when the hosting
   platform provides it (country only; **not verified that it does**), the key
   fingerprint, and **the names of the sites it would receive** (the approver's device
   opens the encrypted list; the server does not). One tap on **Approve** (with the OS
   unlock on Mac and Windows) generates the two secret words (20.7 bits) and shows them
   under the text "Never read these two words to anyone. Support staff never need them."
   **Reject** deletes the request; **Reject and block this device** also bars that
   device id and key for 24 hours. Every other device shows the request too.
3. The person types the two words on N. Messages 2 to 10 of 6.3 run over the request's
   mailbox, with the **same direction as for a typed code: N shows the three verification
   words, the approving device only shows a picker** and sends `offer`, its own `hello` and
   then `grant` only after a correct pick and N's `join`. (An attacker with the account
   password who talks the person into approving and reading out the two words still needs the
   person to pick the attacker's three words; the screens warn about both, 6.7.) VK arrives
   wrapped under `K_enc` (never in the clear, never visible to the server). The roster v+1 is signed by the approver and countersigned by N. N is
   on probation for 24 hours (5.4). If N already has its own group, 6.6 applies.
4. **(6th pass) Approval on the server is in two stages.** Pressing Approve marks the request
   `approved_for_pairing`: N may then use the request's mailbox and read its own request, **and
   nothing else**. N becomes a vault member (`status = approved`, able to call any vault route,
   download heads, upload versions) **only when the server accepts the roster v+1 that contains
   N**, which the approving device uploads *after* the word pick and N's `join` (6.3 rows 4 to 8),
   with the approver's signature and N's countersignature. The earlier draft marked N approved at
   the first tap, before the person had picked anything: an attacker with the account password
   and a stolen "approve" tap could then upload junk versions (the server checks only a signature
   by a key registered for the writer) that win the compare-and-set on `expectedParent`, leave
   the heads of honest devices unable to upload (every upload meets `409`) and burn the quota,
   although N was never in the roster and devices would ignore its versions. A request that is
   approved and then abandoned never reaches the second stage and expires in 15 minutes. Message
   6 (`offer`) is still sent only after the pick, so it also reveals nothing about the group.

Why not just show the verification words from N's public keys? A malicious server
could grind keys until the short words collide. The PAKE binds the words to a secret
only the two people hold.

### 6.6 What happens to the joining device's own group (direct pairing and join)

A Space has at most one group (D1). When B enters A's code (or N joins), B chooses a
Space. What happens depends on that Space:

| B's chosen Space | What happens |
|---|---|
| Has no group | It joins A's group. For every site A shares that B already has cookies for, the first contact is a normal comparison (9.1): one whole version wins, the other is kept as an alternate. |
| Has an empty group (nothing shared) | The empty group is dropped; then as above. |
| Has a group with shared sites (alone, or with other devices) | **Refused by default**: "This Space already shares sign-ins for 3 sites with 1 other device. To join another group it must leave this one first." A second, separately worded step "Leave and join" (OS unlock on Mac and Windows) signs B's self-removal from its old group (immediate, 5.4; the other devices of the old group carry on), keeps B's old sealed store for 30 days with an "Undo: go back to the old group", and then joins. **Nothing is merged**: B's old shared sites are *not* uploaded to A's group and are listed as "Previously shared" for the person to tick again if they want. B's cookies and storage stay in B's browser. |

Why it is built this way: the alternative (merge or silently replace) lets one typed
code swap a person's group for an attacker's (4.1(a)), and would give B's pending
versions no defined destination. Merging two groups that both have sites is **not in v1**
(section 18): the person leaves, joins and re-ticks; the sites' data in both browsers
meets the normal conflict rule (9.1) at first contact. The signed-in variant (account
already has a group with a different `vaultId`) follows the same rule, with the explicit
"Merge into account group" offer of 12.3.

### 6.7 Warning texts (exact wording for the owner to review)

| Screen | Text |
|---|---|
| Show a code (A) | "Only type this code on your own other device. Never read it out, send it, or type a code that someone else gave you. Nobody from CloudChromium will ever ask for it. Later you will pick three words that your other device shows: never pick words that anyone tells you." |
| Enter a code (B) | "Only type a code you made yourself, on your other device. If someone sent you this code, read it to you or showed it to you, stop: it is a scam." |
| Joining (B) | "You are joining 'Work' on 'Ashu's MacBook' (a Mac, key 4F2A-91C7). It shares: github.com, notion.so. Only continue if this is your own device." (A group that is empty or that shows sites you never chose is a warning sign.) |
| Words (A, picker only; A never shows the words) | "Your other device is showing three words. Pick them here, in the same order. Only pick words that your own other device is showing you, in your hand. **Never pick words that anyone tells you, even support.** If your other device showed an error or no words, press Cancel." Below it: "If you pick correctly, 'Ashu's Windows PC' (it says this about itself) will receive: github.com, notion.so." |
| Words (B, shows the words; does not ask for a match) | "Pick these three words on your other device: **river  tulip  copper**. Do not read them to anyone and do not type them anywhere. Waiting for your other device." [Cancel] |
| Approval (signed in) | "A new device wants to join. Name: 'Ashu's new laptop' (the device says this itself). A Mac, CloudChromium 1.2, asked 2 minutes ago, from roughly Germany. It would receive: github.com, notion.so. If you did not just set up this device yourself, press Reject." |
| Two words (signed in) | "Never read these two words to anyone. Support staff never need them. Only type them on the device you are setting up. Next, that device will show three words; you pick them here. Never pick words that anyone tells you." |
| Removal pending (on a device that is not a target) | "Ashu's MacBook asked to remove your Linux laptop. Sharing with it has stopped. It is removed on 20 Dec, 14:02 unless you cancel. [Cancel the removal]" |
| Removal pending (on a target) | "Ashu's MacBook asked to remove this device. Nothing new will be sent here or from here until this is settled. If you did not expect this, choose Start over. [Cancel the removal] (shown only if no other trusted device can cancel it) [Start over] [Leave]" |
| Frozen, so Remove is closed (a thief or anyone asked first) | "Ashu's phone asked to remove this device. Until that is settled you cannot ask to remove other devices. If you did not expect this, choose Start over on this device, then Leave on your other devices. [Cancel the removal] (shown only if no other device could cancel it) [Start over] [Leave]" |
| Remove, which are yours (5.4.1) | "<Lost device> added these devices. Is each one yours? A device you keep stays in your group and can cancel this removal. A device you remove is cut off like <lost device>. [for each: Mine, keep it / Not mine, remove it / I am not sure (counts as Not mine)]" and, when the device in the person's hand was added by the lost one: "This device was added by <lost device>. It stays." Button: "Remove 1 device, keep 2" (disabled until every row is answered) |
| Remove, who could cancel | "Ashu's second laptop could cancel this. Nobody holding <lost device> can." |
| Remove, nobody else could cancel | "Nobody except the devices you are removing could cancel this. Whoever holds <lost device> could undo it. Why: [you have two devices / your other devices were added less than 24 hours ago and count from 20 Dec 14:02 / you are removing all of your other devices]. To cut it off for certain, choose Start over instead. [Start over] [Remove anyway]" |
| Start over, checklist | "Your new group has this device only. Your other devices are still in the old group, which includes <lost device>, and still share new sign-ins with it. On each of them: Settings > Share sign-ins > Leave, then Add a device and pair it with this one. Still in the old group: Ashu's iPad, Work laptop. The list may be missing devices you do not know." |
| Old group, someone started over | "Ashu's MacBook started a new group because a device was lost. You are still sharing with the old group. Sharing with it is paused until you choose. [Leave and join the new group] [Keep sharing with the old group]" |
| Old server copy deleted after a Start over | "The old group was deleted because Ashu's MacBook started a new group. [Join the new group] [Recreate the old group]" |
| Start over, old server copy not deleted | "The old server copy is still there. It no longer receives anything from this device. Delete it from another device after that device has left." |

---

## 7. Data format and versioning

### 7.1 One site, one bundle, one version

`siteKey` = registrable domain by the Public Suffix List with private registries,
lowercase, e.g. `github.com`, `mysite.github.io`. A site row in Settings = one
`siteKey`.

```
Bundle (plaintext before encryption), format "ccls-bundle/1"
{
  format: "ccls-bundle/1",
  siteKey, siteGen,
  capturedAtMs, capturedBy: deviceId,
  producer: { product: "cloudchromium"|"chrome", major: 160 },   // diagnostics only, never a compatibility gate (7.2)
  requires: [ "str/1", "idb-tagged/1", "cookie-bytes/1" ],          // capability tags the importer must support (7.2)
  cookies: [ { name, value,           // S-encoded byte/UTF-16 strings, see "Strings and bytes" below
               domain, hostOnly, path, expiresMs|null, isSession,
               secure, httpOnly, sameSite, priority, sourceScheme, sourcePort,
               partitionKey: { topLevelSite, hasCrossSiteAncestor } | null,
               createdMs, lastUpdatedMs } ],
  origins: [ { origin,                      // https origin on the site, first-party only
               localStorage: [ [key, value], ... ],      // key and value are S-encoded strings
               indexedDb: [ { name, version,
                              stores: [ { name, keyPath, autoIncrement,
                                          indexes: [ {name, keyPath, unique, multiEntry} ],
                                          records: [ { key, value } ... ] } ] } ],
               skipped: { localStorage: n, indexedDbRecords: n } } ],   // counted, never silently dropped
  dbsc: { present: bool, boundCookies: [ {name, domain, path} ] },      // what was removed, for display
  limits: { truncated: bool, reason?: "size"|"count" }
}
```

**Strings and bytes (5th pass; this closes a silent-corruption bug in the earlier draft).**
Every string that comes from a page (localStorage keys and values, IndexedDB string keys and
values, object property names, Blob and File names and types) is a JavaScript string, which can
hold **lone UTF-16 surrogates**. Carrying it as a plain JSON string, then gzip over UTF-8, would
replace each lone surrogate with U+FFFD and change the stored state without any error; CDP's
JSON and Chromium's C++ JSON reader would do the same. Rule: the codec `S` carries a string as
a plain JSON string only if it is well-formed UTF-16 (`String.prototype.isWellFormed()`, Chrome
111 and later; the script falls back to a code-unit loop), and otherwise as
`{"$u16": "<base64 of the UTF-16LE code units>"}`. **Encoding and decoding happen inside the
page, in the export and import scripts, so a lone surrogate never crosses CDP or reaches C++.**
For the same reason localStorage is read and written by script and **not** through the DevTools
`DOMStorage` domain, whose values pass through C++ JSON (8.3).

**Surrogate pairs, exactly (6th pass).** A *valid* pair (an emoji, a character above U+FFFF) is
ordinary well-formed text: it travels as a plain JSON string, becomes one 4-byte UTF-8 sequence
and comes back as the same two code units. Only a **lone** half (a high surrogate not followed by
a low one, or a low one not preceded by a high one, including a pair written in the wrong order)
needs `$u16`, and a string with even one lone half is carried **entirely** as `$u16`, never
partly. Rules that go with it: (1) no step ever truncates, splits or re-chunks a string by code
unit or by byte (a size limit rejects or skips a whole value, never cuts it, so a pair is never
cut in half); (2) lengths are counted where they are enforced: cookies in **UTF-8 bytes** (below),
localStorage in Chromium's own unit, **UTF-16 bytes** (two per code unit, an upper bound; the
per-area quota is `kPerStorageAreaQuota` = 10 MiB in
`components/services/storage/dom_storage/dom_storage_constants.h:14`, plus a 100 KiB over-quota
allowance at line 20), and a `$u16` string is counted by its decoded length, not its base64
length; (3) the canonical JSON that is hashed sorts object keys by **UTF-16 code unit order**
(RFC 8785), which differs from UTF-8 byte order for characters above U+FFFF; only the fixed field
names of the bundle are sorted keys (page data is in arrays, `$obj` lists and tagged values, never
in JSON object keys), so the rule matters for a second implementation, not for the first; (4) the
`$u16` form is base64 of **little-endian** code units, fixed so that two implementations agree.
Test (16.1, step S2): random strings from the alphabet {ASCII, NUL, U+FEFF, U+FFFD, valid pair,
lone high, lone low, low-then-high, high-then-high} must survive the engine, a fake CDP JSON hop
and gzip with identical code units.

**Cookie bytes (6th pass, corrected).** A cookie's name and value are byte strings on the wire.
Chromium 160 does **not** require ASCII (`kDisallowNonAsciiCookies` is **disabled** by default,
`net/base/features.cc:513`, so a cookie like `a=é` or one with a raw non-UTF-8 byte is stored)
and **Mojo does not validate UTF-8 for a C++ `std::string`** (`mojo/public/cpp/bindings/string_traits_stl.h:16`
returns the bytes as they are; the Mojo README says only that strings are "supposed to be
UTF-8"). The earlier text said the opposite and was wrong. Consequences: (1) in the browser, the
cookie bytes stay in C++ until encoded: **C++ encodes every cookie name and value** before it
crosses to the engine page (a JavaScript string cannot hold invalid UTF-8): as a plain string if
the bytes are valid UTF-8, otherwise as `{"$b64": "<bytes>"}`, and the reverse on write; (2) over
**CDP in the cloud** (`Storage.getCookies`, `Network.setCookie`) values travel as JSON text, so
non-UTF-8 bytes are replaced by U+FFFD on the way out and cannot be written back: a cookie whose
value contains U+FFFD after a CDP read is treated as **not losslessly readable**, skipped and
counted; and a `$b64` cookie that arrives at the cloud is **skipped and counted** (a stated
limit of the CDP importer, which still supports the tag `cookie-bytes/1` for everything it can
write, so the rest of the bundle applies), never altered; (3) a cookie that cannot be carried
losslessly is therefore never carried in a changed form, and the row says "1 cookie could not be
shared". Spike C5 measures both paths with a real non-UTF-8 cookie; this paragraph is read, not
run.

IndexedDB values and keys are written with a tagged encoding (number, string via `S`, date,
array with its holes listed, ArrayBuffer/typed array as base64, Blob/File as base64 with type and
name, Map/Set/BigInt/RegExp tagged; plain objects as `{"$obj": [[name, value], ...]}` in
insertion order, which also avoids `__proto__` surprises; the importer uses
`Object.defineProperty`; anything else, such as a function or a DOM node, counts as skipped). The
importer reconstructs the same JS values.

**Cookie limits (the numbers are Chromium's own, read in 160).** Name plus value at most **4096
bytes** (`ParsedCookie::kMaxCookieNamePlusValueSize`, `net/cookies/parsed_cookie.h:27`), counted
in raw bytes after C++ decoding (so a `$b64` cookie is counted by its bytes); the Path and Domain
attributes at most **1024 bytes** each (`kMaxCookieAttributeValueSize`, line 30). Count: Chromium
keeps at most **180** unpartitioned cookies per registrable domain and purges down when more
arrive (`CookieMonster::kDomainMaxCookies` = 180, `cookie_monster.cc:224`; eviction code at
lines 2120-2139), and for **partitioned** (CHIPS) cookies at most 180 and at most **10240
bytes** per partition and domain (`kPerPartitionDomainMaxCookies`, `kPerPartitionDomainMaxCookieBytes`,
`cookie_monster.cc:231-232`). **The importer enforces the same numbers**, because a bundle with
more would be evicted by Chromium on its own and the verify of 8.4 Step 7 (which compares the jar
with the bundle) would then fail and roll back forever: more than 180 unpartitioned cookies, or
more than 180 or 10240 bytes in one partition, makes the **whole bundle corrupt** ("Hostile or
damaged version rejected", 8.4), like any cookie over the size limits (a site cannot have set
one). On **capture** the same rule applies in reverse: an over-limit cookie cannot exist in a
jar, so it is skipped and counted in `skipped` only as a defence. An absolute cap of 1000 cookies
per bundle remains as a second bound. (Executor Browse skips names over 256 and values over 8192
bytes; ours follow Chromium instead.) Origins are at most 64 per bundle; localStorage per origin
at most the browser's own 10 MiB (above). **Limits (the one
list; 10.3 and 11.3 use the same numbers):** a raw bundle over 32 MiB or a compressed
bundle over 8 MiB is not shared whole; the site is then shared as **cookies and
localStorage only** and the row says so.

Envelope (what is encrypted, signed and sent):

```
Version {
  versionId  random 128-bit,
  parentId   versionId of the head this was built on (or null for the first),
  hlc        hybrid logical clock { wallMs, counter, deviceId } (see 9.1),
  deviceId, siteTag, siteGen, vkGen,
  origins    deviceIds that contributed to this version's ancestry (parent's origins
             plus the writer); signed; used by the taint rule (12.5),
  bundleHash SHA-256 of the canonical bundle (for "same content" detection),
  sizeClass  one of the padded sizes below,
  ciphertext AES-GCM(SK(site), pad(gzip(canonicalJson(bundle)))), AD as in section 5,
  signature  ECDSA(DK_sig, AD || SHA-256(ciphertext))
}
```

Canonical JSON = sorted keys, no whitespace, so equal content hashes equal.

**Padding (4th pass).** Envelope sizes would otherwise let the server guess which site a
version belongs to (a few KiB of cookies versus a large IndexedDB). The compressed bundle is
framed as `length | gzip bytes | zero padding` and padded to the next of 16 KiB, 32 KiB,
64 KiB, 128 KiB, 256 KiB, 512 KiB, 1, 2, 4 or 8 MiB before encryption. This costs on
average about a third more storage (quotas count the padded size, 10.3). What the server
can still see: the size class, the number of sites, and when each changes.

### 7.2 Versioning of the format and of the protocol

- `format` strings are **additive**: readers ignore unknown fields; a version that
  needs a newer reader sets `minReader` and older clients show "Update CloudChromium
  to receive this sign-in" and leave their copy alone.
- The wire envelope has a `proto` integer (1). The server stores and routes
  versions without parsing the bundle, so server and client upgrade independently.
- **No browser-major gate (5th pass).** The earlier rule "refuse a bundle from a *newer*
  Chromium major than the importer, for IndexedDB" would have stopped the cloud sandbox from
  importing bundles made by our 160 builds whenever the sandbox runs an older stock Chrome
  (and stock Chrome's major is whatever `google-chrome-stable` is on the golden image, 3.1). It
  is dropped, because it protects nothing here: IndexedDB is exported and imported through the
  JavaScript API, not through backing-store files, so the data is independent of the on-disk
  format and of the major. What a bundle carries instead is `producer` (diagnostics only) and
  `requires`, a list of capability tags (`str/1`, `idb-tagged/1`, `cookie-bytes/1`, ...) that
  the importer must support. An importer that lacks a required tag says "Update CloudChromium
  (or the cloud computer's browser) to receive this sign-in" and leaves its copy alone. Within a
  supported tag, a cookie attribute or an IndexedDB value type that the receiving browser does
  not know is dropped and counted in the apply report, never silently changed.
- **A floor for the cloud's browser.** At enrolment the worker reports `Browser.getVersion`
  (product and major) and which CDP methods it supports; the local device refuses to enrol a
  cloud whose browser is below a floor set by the tests (the floor is a number to be measured in
  the cloud steps of 17, not guessed here), with "The cloud computer's browser is too old for
  sign-in sharing".
- Chromium 160 can store IndexedDB in LevelDB or SQLite
  (`content/browser/indexed_db/instance/bucket_context.cc`, rollout stage
  `kUseLevelDbForNewStores` by default, others selectable by field trial). **We never
  copy backing-store files**; we read and write logically through the IndexedDB API
  (section 8). Executor Browse copies files; in 160 that is fragile (the default rollout
  stage is `kUseLevelDbForNewStores`, SQLite only by field trial or flag), not broken.

### 7.3 Local store (per vault, sealed by OSCrypt)

`head[siteKey]` (current Version + bundle), `alternates[siteKey]` (up to 3, 30 days),
`candidate[siteKey]` (at most one unpublished local capture, 9.1), `pending[siteKey]`
(a received version waiting for the person, the gate or the in-use check),
`futureQueue` (versions held for clock skew, 9.1), `outbox` (versions not yet delivered,
with the transport that still owes them, and `pendingGrant`s for the cloud, 5.5), `seen`
(last 200 `versionId` per site, makes delivery idempotent), `lineage` (versionId,
parentId, deviceId and origins of retained versions), `roster` with pending removals,
`peers[]`, `serverBinding`, `preApplySnapshots` (per site, up to 2, kept 30 days, used
by Undo and by apply rollback), `activity` (the "Recent changes" log, including pruned
alternates and their reason), `leftGroup` (the old group's sealed store for 30 days,
6.6).

---

## 8. What is captured and restored in Chromium 160

Source tree for every path below: `/data/chromium-160/src`.

### 8.1 Which data, and which we leave out

| Data | Shared? | Notes |
|---|---|---|
| Cookies, including HttpOnly, Secure, session cookies, partitioned (CHIPS) cookies whose top-level site is the shared site | **Yes** | Section 8.2. |
| localStorage of first-party origins on the site | **Yes** | Section 8.3. |
| IndexedDB of first-party origins on the site | **Yes** (size capped, logical copy) | Section 8.3. |
| sessionStorage | **Not in background sharing** (it dies with the tab). **Only for an explicit "Move tab to Cloud Space"** of that tab (step K6 in section 17), read and written through the DevTools `DOMStorage` domain with `isLocalStorage:false`. | "Where sensible". |
| Cache Storage, service workers, OPFS, WebSQL, file system, notifications, push, permissions | No (v1) | Rarely hold the session; large; riskier to replay. Sites rebuild them. |
| Third-party-embedded storage (partitioned storage keys with a different top-level site) | No | A site's embed in someone else's page is not "its login". |
| Saved passwords, autofill | No | Chromium sync's job (with the caveat in 3.2). |
| Passkeys and WebAuthn credentials | No | Platform-bound. |
| HTTP auth cache, client certificates, Private State Tokens | No | |
| Extensions' storage | No | |
| **Sites with a DBSC bound session** | **Not shared by default**; only if the owner allows "share without the bound cookies" (OPEN QUESTION 14) are the bound cookies removed from the bundle and listed in `dbsc` | Section 14. |

### 8.2 Cookies

- **Read**: `StoragePartition::GetCookieManagerForBrowserProcess()`
  (`content/public/browser/storage_partition.h:133`) then
  `network::mojom::CookieManager::GetAllCookies()` (`services/network/public/mojom/cookie_manager.mojom:411`). Filter by registrable domain of `DomainWithoutDot()`
  and by partition key. The browser process gets plaintext `CanonicalCookie`
  objects; **we never touch the encrypted cookie database file**. The cookie's name and value
  are byte strings: C++ encodes them (plain text if valid UTF-8, otherwise base64) before they
  reach the engine page, and applies the limits of 7.1.
- **Change detection**: `AddGlobalChangeListener` (same interface) while sharing is on
  and at least one site is chosen; debounce 30 s per site, plus on closing the last
  tab of the site and at browser shutdown ("flush", see 8.6).
- **Write**: **[3rd pass]** build each cookie with the public
  `net::CanonicalCookie::CreateSanitizedCookie(...)` (`net/cookies/canonical_cookie.h:193`),
  which validates and canonicalises, then
  `SetCanonicalCookie(cookie, source_url, CookieOptions::MakeAllInclusive())`
  (`cookie_manager.mojom:449`). Do **not** use `FromStorage`: it needs a
  `CanonicalCookieFromStorageCallSite` value (a new enum value would touch
  `net/cookies/canonical_cookie.h` and `tools/metrics/histograms/metadata/cookie/histograms.xml`
  and add an upgrade conflict), whereas `CreateSanitizedCookie` needs no Chromium edit.
  Pitfalls to design for: `SetCanonicalCookie` does not consult the person's content
  settings, so **we** must skip sites where the person blocks cookies; with DCHECKs on,
  a non-canonical cookie hits a DCHECK, so validate before writing (sizes and counts as in 7.1);
  our own writes fire the change listener, so keep an echo guard.
  **Session cookies, corrected in the 5th pass.** The earlier text named the wrong function.
  In Chromium 160 `ProfileImpl::ShouldPersistSessionCookies()` **always returns true**
  (`chrome/browser/profiles/profile_impl.cc:1309-1311`), so a session cookie that we set is
  written to the cookie database like any other. Whether it is **read back** at the next browser
  start is decided by `ProfileImpl::ShouldRestoreOldSessionCookies()` (`profile_impl.cc:1296-1306`):
  true when the last session ended in a crash, or when the startup setting is "Continue where
  you left off" (`SessionStartupPref::ShouldRestoreLastSession()`). The result goes to the
  network context as `restore_old_session_cookies` for the **main partition only**
  (`chrome/browser/net/profile_network_context_service.cc:1450-1453`; other partitions get
  false, which matters if a Space ever uses a non-default partition). Consequence: for a person
  who uses "Continue where you left off", a restored session cookie already survives a browser
  restart, exactly like the original on the source device; for anyone else it ends when the
  browser exits, also exactly like the original. D6 and OPEN QUESTION 5 are restated on that
  basis.
  Cookies in the old head but absent in the new bundle are removed with
  `DeleteCanonicalCookie`. Chromium clamps expiry to its maximum (400 days) on its
  own.
- **Prefixes**: `__Host-` and `__Secure-` cookies require `Secure` and an https
  source URL; the source URL is built from `sourceScheme` and the domain.
- **Session cookies stay session cookies (D6, 5th pass).** The bundle records `isSession:true`
  and no expiry; the receiving device writes them without an expiry. Per site there is an
  optional switch "Keep this sign-in after the browser restarts": for that site the receiving
  device writes such a cookie as persistent with an expiry of now plus 14 days, and keeps the
  list of cookies it promoted in its local store, so that its own next capture still reports
  them as `isSession:true` (otherwise the promotion would flow back and become the site's
  semantics everywhere). Not a security feature: it lengthens a login beyond what the site chose,
  which is why it is off.
- **Encryption of the cookie store, per OS** (this is *at rest on that device*, it
  does not affect what we send, because we use the in-memory API):

| OS | Cookie database encryption in 160 | Provider |
|---|---|---|
| macOS | AES-128-CBC, tag `v10`, key from the Keychain item "<product> Safe Storage" through PBKDF2 | `components/os_crypt/async/browser/keychain_key_provider.mm` |
| Windows | AES-256-GCM, tag `v10`, key wrapped by DPAPI; **app-bound** key (higher precedence) exists only if the app-bound provider is active | `dpapi_key_provider.cc`, `AppBoundEncryptionProviderWin` registered in `chrome/browser/browser_process_impl.cc:1658-1667` |
| Linux desktop | tag `v11`, AES-128-CBC with a key from the Secret Service (libsecret/portal); AES-256-GCM through the portal provider if enabled | `freedesktop_secret_key_provider.cc`, `secret_portal_key_provider.cc` |
| Linux without a keyring (our headless cloud sandbox) | tag `v10`, AES-128-CBC with the **fixed key "peanuts"** (PBKDF2 1 iteration, salt "saltysalt") | `posix_key_provider.cc` |

  Consequence: cookies restored in the cloud sandbox sit on its disk effectively
  unprotected. The sandbox disk's own protection is boat.dev's; **not verified** (OPEN
  QUESTIONS, section 19).
- **No file copying between OSes, ever.** That is the reason the design uses the
  cookie API.

### 8.3 localStorage and IndexedDB: the hidden "storage page"

A site's storage is reachable only from a document of that origin. We do not load
the site's own page (its scripts would run and may rewrite tokens). We create a
**hidden `WebContents`** in the Space's profile and navigate it to
`https://<origin>/__cloudchromium_login_sync__`, answering that navigation
ourselves with a minimal empty HTML document: a navigation-time URL loader factory
override (`ContentBrowserClient::WillCreateURLLoaderFactory` for navigations of this
`WebContents`, in `chrome/browser/chrome_content_browser_client.cc`), or equivalently
DevTools `Fetch.enable` + `Fetch.fulfillRequest` on that tab, which our
`DevToolsClientAdapter::CreateForTab()` (`cloud_chrome/automation/devtools_client_adapter.h`) already
supports. The page has the origin's real storage key but runs none of the site's
code. Then:

- **localStorage** (5th pass, changed): by the same export and import scripts, run in the
  storage page through `Runtime.evaluate` (`localStorage.key(i)` and `getItem` to read; on
  restore `clear()` then `setItem` in one synchronous pass, with a `QuotaExceededError` making
  the whole apply fail and roll back). **Not** through the DevTools `DOMStorage` domain: its
  values travel as JSON through C++, which would replace lone surrogates (7.1). A pure
  browser-side route also exists (`StoragePartition::GetLocalStorageControl()` then
  `BindStorageArea`), whose values are Blink's own byte format (one format byte, then Latin-1
  bytes or UTF-16 code units); if it is ever used it must carry those raw bytes as base64. Not
  chosen, because the page route covers both stores with one driver.
- **IndexedDB**: `Runtime.evaluate` with `awaitPromise:true, returnByValue:true`
  runs our bundled **export script** (`indexedDB.databases()`, one read-only
  transaction over all stores per database, tagged encoding in 7.1) and, for
  restore, the **import script** (delete the database, `open` with version, create
  stores and indexes, add records in batches of 500, wait for completion). The same
  scripts are used by the cloud worker over its CDP connection, so there is one
  driver. `RenderFrameHost::ExecuteJavaScriptInIsolatedWorld` is **not** used: in
  160 it does not resolve promises (`render_frame_host_impl.cc:3990-4012`; only the
  tests variant has `resolve_promises`).
- **Reading while a real tab is open** is safe: IndexedDB read transactions are
  isolated; cookies are read atomically per call. To catch cross-store drift the
  capture reads cookies, then storage, then cookies again; if the cookie set changed,
  retry up to 3 times, then keep the latest and mark `unstable` for display.
- **[2nd pass] Service workers can run site code in the synthetic document.** A
  service worker registered for that origin whose scope covers
  `/__cloudchromium_login_sync__` intercepts the navigation before our `Fetch`
  fulfilment, and its script is the site's code (it can read or rewrite storage
  and talk to the site). The spike must test this with a worker whose scope is
  `/`, and the page must be opened with service workers bypassed
  (`Network.setBypassServiceWorker`, or `ServiceWorkerContext` bypass in the
  browser-side override) and a path outside any common scope if bypass proves
  insufficient. If bypass cannot be proven, fall back to the browser-side route:
  `LocalStorageControl::BindStorageArea` for localStorage (it needs no page), and
  evaluate `IndexedDBControl::BindIndexedDB` for reading and writing records
  directly. Neither alternative has been prototyped.
- Chromium browser tests must prove (spike 2, steps C4 to C6): origin storage access from
  the synthetic document, `indexedDB.databases()` coverage, blob round trip, and no
  site script executing.

### 8.4 Applying a version without racing running pages ("apply transaction")

Rules: never write storage under a live page without telling it; never leave a
half-applied site or a mixed old and new cookie jar; always be able to go back; never
let a version change what it has no business changing.

**Step 0. Policy: may this version apply at all, and what does it ask?**
- It must pass: signature by a roster device; the role rules of 5.4 and 5.5 (a `cloud`
  writer needs the signed write flag); AEAD; `bundleHash`; newer by lineage (9.1); the
  clock bound (9.1); not excluded; the DBSC policy (14).
- **Scope check (new).** Every cookie's domain must belong to the version's `siteKey`
  (same registrable domain by the Public Suffix List with private registries); every
  origin must be an `https` origin of that site (no `localhost`, no IP literals); every
  partition key's top-level site must be the site. One violation rejects the **whole**
  version ("Hostile or damaged version rejected"), logged in "Recent changes"; nothing is
  applied in part. This keeps a `github.com` bundle from setting cookies for another site.
- What it asks the person:

| Version | What happens |
|---|---|
| First arrival of this site on this device (no local sign-in for the site), from any device | Asks once: "Ashu's MacBook shared its github.com sign-in. Use it here? [Use] [Not now] [Never for this site]" |
| From a `cloud` device, any time | Always asks, every version (even with the write flag) |
| Looks signed out compared with the local head (9.4) | Asks: "Sign out here too?" (default keep) |
| Any other update from a `full` device for a site already accepted | Applies. Silently if the site is not in use; with the infobar below if it is. Always written to "Recent changes". **If it replaces an existing local sign-in, one notice per site per 24 hours** ("Ashu's MacBook updated your github.com sign-in on this device. [Undo] [Details]") |

**Step 1. Close the request gate first, before looking at anything.** For the site's
registrable domain, install (a) a `NavigationThrottle` for main-frame and subframe
navigations, and (b) a `blink::URLLoaderThrottle` from
`ContentBrowserClient::CreateURLLoaderThrottles` (and the keep-alive variant) for every
other request whose URL is on the site: subresources of any page, workers' fetches and
redirects. While the gate is closed, `WillStartRequest` sets `*defer = true` and
`WillRedirectRequest` does the same; deferred requests are resumed when the gate opens
(at most 10 s in all, then they proceed and Step 7 verifies). WebSocket handshakes go
through `WillCreateWebSocket`. The throttle also counts requests that started but whose
response has not yet been processed (`WillProcessResponse`): the **in-flight set**.

**Exemptions (5th pass; without them the transaction blocked itself).** Steps 4 and 7 need a
hidden `WebContents` (the storage page, 8.3) to navigate to
`https://<origin>/__cloudchromium_login_sync__`, which is a navigation on the very site whose gate
is closed. Both throttles therefore check, **first**, whether the request or navigation belongs
to an exempt owner, and do nothing for it: (a) **the transaction's own storage page**, which
`LoginSyncService` registers when it creates it (a `WebContentsUserData` marker; the throttle
looks the initiating `WebContents` up by identity); (b) the **parking navigation** of Step 3
(a `NavigationHandle` user-data flag that only our code sets). The exemption is by
browser-side identity and **never by URL**: an ordinary tab that navigates to the same path is
deferred like any other request. The cookie API calls of Steps 4 to 7 are not requests and are
never gated. The storage page itself is also left out of the in-use check of Step 3.

**Step 2. Drain.** Wait up to 3 s until the in-flight set is empty, so a response that
sets cookies for the site cannot land in the middle of the write.

**Step 3. In-use check, after the gate is closed (this removes the check-then-write race
of the first draft: a tab that opens after Step 1 meets a deferred request and waits).**
The site is in use if any of these exists in this profile:
- a `WebContents` with **any frame**, not only the main frame, whose last committed
  origin is on the site (`WebContents::ForEachRenderFrameHost`), which includes the site
  **embedded as an iframe inside other sites' tabs** (unpartitioned third-party cookies
  are, as far as I know, still allowed by default in 160, so such an embed uses the same
  cookie jar; not re-verified, the design does not depend on the answer);
- a **shared worker** of the site (`SharedWorkerService::EnumerateSharedWorkers`);
- a running **service worker** for the storage key
  (`ServiceWorkerContext::GetRunningServiceWorkerInfos`).

Not in use: continue at Step 4, gate still closed. **In use, no consent yet** (the
transaction was started by an arriving version or by the last-tab-closed trigger): release the
gate, keep the version as `pending` and show the infobar in the page (for iframes: in the tab
that holds them) and a row status in Settings: "New sign-in from Ashu's laptop is ready.
Update and reload this tab. Text you have typed in these tabs may be lost." [Update] [Not now].
"Not now" keeps the version as `pending`; a later version replaces it **only if it is a
descendant** (the older one is then an ancestor, so nothing is lost); a divergent later version
goes through 9.1 at once, and its loser becomes an alternate.

**The [Update] path (5th pass; the earlier text restarted at Step 1, Step 3 found the tab still
open and showed the infobar again, a loop).** The transaction carries a state `consent:
none | updateNow`. [Update] (or the "close the last frame" trigger finding no frame) starts a
new run at Step 1 with `consent = updateNow`. In that run, **Step 3 does not refuse; it parks**:
every tab whose main frame is on the site, and every tab that embeds the site in a frame, has its
main frame navigated (an exempt navigation) to a static parking page
`chrome-untrusted://login-sync-park/?return=<the tab's own URL>` ("Updating your sign-in for
github.com. This tab comes back in a moment."), which runs no site code and ends that tab's use of
the site. Then it waits up to 5 seconds for the in-use set to become empty (frames gone; shared
and service workers of the site stop when they have no clients). If the set is not empty after 5
seconds the run **aborts**: it unparks (navigates back), releases the gate and shows "Could not
update because github.com is still open in: [tab list]. Close those tabs and press Update
again." `consent` lasts for this one run only, so there is no loop and no silent retry. After
Step 9 (Commit) parked tabs are navigated back to their return URLs.

**What a person loses by Update.** The state of those tabs' pages that is not in the site's
storage (text typed into a form, scroll position, a video's position). The infobar says so. A
tab whose only link to the site is an iframe is parked too (a limit of this design: it cannot
reload just the frame from the browser side without site cooperation).

**Step 4. Snapshot.** A normal capture of the site on this device, stored in
`preApplySnapshots` (also used by Undo for 30 days). If it differs from the head, it also
goes through 9.1 (candidate, then conflict with an alternate), so a local change is
**never overwritten and saved only as a snapshot**.

**Step 5. Marker.** Write `applying: {site, versionId, step}` to the sealed store.

**Step 6. Stop and close.** Stop the site's service workers; force-close its IndexedDB
connections (`IndexedDBControl::ForceClose`,
`components/services/storage/privileged/mojom/indexed_db_control.mojom:50`).

**Step 7. Write and verify.** Delete cookies of the site that are not in the new bundle
(`DeleteCanonicalCookie` one at a time; never a bulk clear, which would kill a device-bound
session, section 14); set the new cookies; through the storage page replace localStorage
and IndexedDB (delete then import); then **read the jar and the storage back and compare**
with the bundle (counts and hashes; cookie names, values and attributes), excluding exactly the
items the importer itself reported as skipped (a cookie the cloud's CDP path cannot write, a
value type the browser does not know; 7.1, 7.2), which are listed in the apply report.

**Step 8. Late-writer check.** If anything differs (a request that was already in flight,
a WebSocket, a page that wrote), repeat Step 7 once with the gate still closed; if it still
differs, **roll back** to the Step 4 snapshot and report "This site kept changing while
its sign-in was being updated; try again when it is closed". A mixed jar is never left.

**Step 9. Commit.** Clear the marker; open the gate (deferred requests resume); navigate
parked tabs back to their return URLs (a tab that was not parked and shows the site gets a
reload prompt, not a forced reload). Echo guard: our own writes fire cookie-change events, so a counter of expected
changes per site keeps an apply from producing a new version.

- **Any failure** at Step 7 or 8 restores from the snapshot through the same code:
  "Could not update the sign-in for example.com; your current one was kept".
- **Crash or restart in the middle**: on startup a leftover `applying` marker triggers
  the same restore, once.
- **Residual risks, said plainly.** A page that is already loaded can still write to
  localStorage between Steps 7 and 9 (the reload overwrites it; the snapshot keeps it).
  A request sent before Step 1 whose response arrives after Step 9 can set an old-session
  cookie; the drain and the verify make that rare, not impossible, and the next capture
  turns whatever the jar then holds into an ordinary newer version. The gate covers
  requests that pass through browser-process throttles; requests created by code that
  bypasses them (for example some network-service-internal fetches) are not covered and
  are caught only by Step 8. None of this was run.

### 8.5 Capture triggers and rate limits

Debounced 30 s after the last cookie/localStorage change of a shared site; at most
one new version per site per 60 s; IndexedDB is rescanned only when the DevTools
`IndexedDB`/`Storage` content-change observation reports it (or by
`IndexedDBControl::AddObserver` (`OnIndexedDBContentChanged`) in C++), and not more
often than every 5 minutes; unchanged `bundleHash` creates no version. Captures wait
while the request gate of 8.4 is closed for that site. A capture that **looks signed out**
(9.4) is never published.

### 8.6 Flush before handing over

When the person moves a tab to the cloud, or a device is about to be used (peer
asks "flush `site`" with 2 s timeout, as Executor does), the holder captures the
site immediately and returns the new version id. Used only on demand.


### 8.7 The same transaction in the cloud sandbox (stock Chrome, driven over CDP)

**Why it needs its own text (5th pass).** Section 8.4 uses our own C++: a `NavigationThrottle`,
a `URLLoaderThrottle`, `IndexedDBControl::ForceClose`, an in-process crash marker and the
`LoginSyncService`. **None of these exist in the cloud.** A cloud Space is stock
`google-chrome` (installed at golden-image build time, `infra/boat/build-golden.ts:62`; of
whatever major that was) started with `--user-data-dir` and `--remote-debugging-port`
(`services/control-plane/src/chromium-runtime.ts:2405-2420`), and the only things that run in it
are the worker's CDP scripts. The earlier draft said only "the same TypeScript scripts over CDP",
which left an apply while an agent tab is open undefined. This is the procedure, with the weaker
guarantees said plainly. The shared TypeScript engine does Step 0 (policy, scope check, asking)
and the verify and rollback logic; the worker supplies the browser-specific parts.

| 8.4 step | In the cloud |
|---|---|
| 0 Policy | Same code. Versions that arrive at the cloud come from a local device over the worker channel (13). |
| 1 Gate | **A worker-side `applyLock` per Space and site.** The agent runtime and the move-tab code in `chromium-runtime.ts` take the same lock before any navigation or `Target.createTarget` to that registrable domain; while it is held they wait up to 15 s and then fail the step with a retryable `SIGNIN_UPDATING` error. This covers everything *our code* starts; it does **not** cover a request a page, worker or push event starts by itself. `Fetch.enable` is not used as a gate: it is per target and does not reach workers. |
| 2 Drain | Wait up to 3 s after the lock for no `Network.requestWillBeSent` without a `loadingFinished` on the site's targets (the worker already listens to these events for the agent). |
| 3 In-use check | `Target.getTargets` (pages, `service_worker`, `shared_worker`), then `Page.getFrameTree` on every page target to find same-site frames inside other sites' pages (same-site iframes are not separate targets). Not in use: continue. In use, no consent: the local device shows "Your Cloud Space has github.com open. Update will reload it. [Update] [Not now]". With consent (`updateNow`, as 8.4) the worker **parks** those pages (`Page.navigate` to a static local page that stores the return URL) and, if an agent task is running in one of them, **pauses the task** ("Agent paused to update the sign-in") and resumes it after commit. If a service worker of the site is still running after 60 s with no clients, the run aborts and the old sign-in is kept. |
| 4 Snapshot | Capture through CDP (`Storage.getCookies` for the Space's browser context; the storage page for localStorage and IndexedDB) into the worker's state directory. |
| 5 Marker | A file in the worker's state directory; the worker's start-up checks it and rolls back once (same rule as the browser). |
| 6 Stop and close | There is no `ForceClose`. With every document of the site parked and no worker running, nothing holds an IndexedDB connection, so `deleteDatabase` in the storage page is not blocked. (Not run; a blocked delete makes the apply abort and roll back.) |
| 7 Write, verify | Cookies one at a time with `Network.setCookie`/`Network.deleteCookies` (never a bulk clear); localStorage and IndexedDB through the storage page, a synthetic document answered with `Fetch.fulfillRequest` on a dedicated target; read back and compare. |
| 8 Late writers | Same repeat-once-then-roll-back rule. This is the real backstop in the cloud, since the gate is weaker. |
| 9 Commit | Unpark pages, resume the agent task, clear the marker, release the lock. |

**What is weaker than on a local device, said plainly.** A page or worker that the *site*
starts (a push-triggered service worker, a background sync, a long-lived WebSocket from another
site's page) can write during Step 7; only Step 8's verify and the rollback catch it. A page
opened by something other than our code (a link inside a page that opens a window) could
navigate to the site during the lock; the in-use check at Step 3 and the verify at Step 8 catch it
after the fact. None of this was run. The cloud Space has no person at its keyboard, which is why
consent always comes from a local device, and why an agent task is paused rather than asked.

---

## 9. Conflicts and restore

### 9.1 Lineage and the winner

Per site, each device's sealed store keeps: the head `H` (the last version applied or
published), at most one unpublished **candidate** `C` (a local capture waiting for a
decision), at most one `pending` received version (waiting for the person, the gate or
the in-use check), the `alternates` (losers, kept), and the `futureQueue` (held for clock
skew, below).

**Hybrid logical clock.** `hlc = {wallMs, counter, deviceId}` orders versions; total order
`(wallMs, counter, deviceId)`. On sending, `wall = max(local now, last hlc.wall)`, the
counter increments on ties.

**Clock-skew bound (4th pass).** `MAX_AHEAD = 10 minutes`.
1. A device **never adopts** a received `wallMs` greater than its own `now + MAX_AHEAD`
   (so a wrong or hostile clock cannot drag everyone's clock forward, which the plain
   rule "local = max(local, received)" would allow).
2. A received version with `wallMs > receiver's now + MAX_AHEAD` is **held**: it goes to
   `futureQueue`, takes no part in any conflict and is not applied. It is re-examined when
   the receiver's own clock passes `wallMs - MAX_AHEAD`. Settings says "Ashu's laptop's
   clock is about 3 days ahead. Its updates are on hold. [Use anyway] [Discard]", and the
   receipt sent back carries `clockAhead:true`, so the sender shows "Your computer's
   clock looks wrong".
3. The server refuses such a version with `422 CLOCK_AHEAD` (it can read the clear
   header), so the server route behaves the same.
4. Being behind is never held (an old clock only loses conflicts it might have won; the
   loser is kept).
Why hold instead of clamp: clamping to the receiver's clock would make two receivers
disagree about the winner. Holding changes only *when* a version is considered, never the
order, because the order always uses the stamps themselves. Result: a device with a
fast clock cannot win any conflict with a stamp in the future, and a version stamped a
year ahead sits in the queue with a visible notice instead of winning for a year.

**One decision procedure for a version `V` that arrives for a site** (this replaces the
two rules that disagreed in earlier drafts):

0. **(5th pass)** A version whose writer is a **frozen target** of a pending removal (5.4) is parked in `pending` as "held while its removal is pending" and takes no part in anything below until the removal is cancelled (then it enters at step 1) or becomes effective (then it is dropped with a record in `activity`, reason `removed`; a removed device's data is not applied, and its alternates are not created).
1. `V.id` already seen: ignore. `V` is an ancestor of `H`: ignore. `V.bundleHash ==
   H.bundleHash`: same content, adopt the later `hlc` as head metadata, no conflict.
2. Parent unknown (a gap): ask the same source for missing ancestors (server: by id; P2P:
   `want`); if they do not arrive within 10 s, treat `V` as divergent.
3. **Read the local state now** (a capture into memory, not published) and compare its hash
   with `H`. Local state unchanged since `H`, and `C` empty or equal to `H`: the local side is `H`.
   Otherwise the local changes become a local version `L` with parent `H` (this includes `C`).
4. `V.parentId == H.id` and the local side is `H` (descendant, nothing local changed):
   **apply `V` whole** (through 8.4); `H := V`.
5. Anything else: **divergent**: `V` against `L` (or against `H` if only the parent differs).
   **Winner = higher `hlc`.** Apply the winner whole (if the winner is `L`, publish `L`
   and keep `V` as an alternate; if it is `V`, apply `V`). The loser is kept intact and
   encrypted in `alternates` with the other device's name and date. Only the winner is ever
   active: cookies are never merged per name across devices; mixing tokens from two
   logins can invalidate both at the site.

**Captures while a newer remote version is waiting** (this replaces the old last row,
which said "do not capture" and conflicted with the descendant rule): a background capture
is **allowed**, but it is not published and not stored as a version. It replaces the single
candidate `C` (coalesced; the newest capture wins). When the pending version is resolved,
`C` is compared with `H` in step 3: equal content means there was no real change and `C` is
dropped; different content means exactly **one** divergence and one alternate. So token
rotation on a stale baseline (Executor Browse issue #25) cannot create a new version per
write, and a real local change is never overwritten without being kept. The pre-apply
snapshot of 8.4 is an extra rollback aid, not a substitute for the alternate.

**What "no loss" means, exactly (4th pass).** Retention is bounded, so the guarantee is:
every version that was ever a head anywhere is, on every device that held it, either in
the lineage of the final head, or in that device's `alternates`, or was dropped for a
reason recorded in `activity`: `age` (an alternate older than 30 days), `cap` (a fourth
alternate pushed out the oldest of three), `person` (the person discarded it) or `removed` (a
version held from a device whose removal then became effective; it still exists on that device,
which keeps its store for 30 days, 5.4). The server
keeps a head and two older versions per site as a transport cache; **it is not part of the
guarantee**: a device that was offline longer than that sees a gap, treats the newer
version as divergent (step 2) and loses nothing. A "Not now" version stays `pending` until
the person decides, a newer version replaces it only along lineage (above), and a "Never
for this site" pauses the site instead of dropping versions. The simulator checks this
exact statement (invariant I1 in 16.2).

### 9.2 What the person can do

Settings > the site > "Other versions": each alternate with date and device name,
"Use this one" and "Discard". "Use this one" creates a **new version** whose bundle
equals the alternate and whose parent is the current head (so it flows to all
devices normally, and the replaced head becomes an alternate). Alternates are kept 30
days, at most three per site per device (a pruned one is logged in "Recent changes" with its reason); only the person sees them; they are never sent
anywhere.

### 9.3 Deletions

"Stop sharing" a site on any device removes the site from the vault's list (the list
is itself a versioned, encrypted document with last-writer-wins by HLC plus
tombstones). Other devices drop the site from the list and **keep the cookies and
storage they already have**; they stop syncing it. Nothing erases site data on
another device. (Matches "Unpairing cannot erase copies.")

### 9.4 Sites that rotate tokens, detect reuse or bind a session (4th pass)

**The problem.** Many sites rotate session or refresh tokens and, when an old token is used
again, end the whole session family: every copy is logged out. Some bind a session to an
address or a browser fingerprint and reject copies. Sharing a login creates exactly the
second use these sites punish. Worse, a device whose copy goes stale gets signed-out
cookies from the site; thirty seconds later it captures them; under the plain "newer wins"
rule that version would be applied everywhere and one invalid copy would log out all
devices. I could not test this against real sites; what follows is a set of rules that
limit the damage, not a cure.

**Rules**
1. **Signed-out-looking.** Let `auth(P)` be the unexpired cookies of the parent version
   `P` that are `HttpOnly`, or whose name matches `sess|sid|auth|token|jwt|login|sso|remember`
   (case-insensitive), with a non-empty value. A bundle `B` **looks signed out** if
   `auth(P)` is not empty and fewer than half of its names are present in `B` with
   non-empty, unexpired values. (A heuristic. A false alarm costs one tap; a miss is
   described below.)
2. **A device never publishes a signed-out-looking capture.** It marks the site "Needs
   sign-in again here", keeps the capture locally (not uploaded, not sent) and does not
   touch the head. When the person signs in again, the next capture is an ordinary version
   (a descendant of `H` if `H` has not moved, a conflict under 9.1 if it has).
3. **A device never applies a signed-out-looking version on its own** while its own state
   looks signed in. It asks: "Ashu's laptop is signed out of github.com. Sign out here too?
   [Keep me signed in] [Sign out here]", default keep. This is also why a **deliberate
   sign-out is not propagated automatically**: signing out of a site on one device does not
   sign you out on the others (the site itself decides about its other sessions).
4. **Auto-pause.** If a site produces two signed-out events within 24 hours (rule 2 or 3, or
   the site deleting its cookies within 10 minutes after one of our applies, seen through
   the cookie-change cause), sharing for that site is **paused** on all devices (a flag in
   the signed site list, last writer wins) with the text: "github.com signs you out when it
   sees the same sign-in on two devices. Sharing for this site is paused. [Resume] [Stop
   sharing]". Address- or fingerprint-bound sessions end the same way; we cannot tell why.
5. **Undo.** Every apply keeps its pre-apply snapshot 30 days. If a bad version slipped
   through, "Recent changes" > Undo restores the previous sign-in (it works only if the site
   still accepts it).
6. **What we cannot catch.** A site that keeps the cookie names but quietly replaces the
   value with an anonymous session produces a bundle that is *not* signed-out-looking; it
   propagates like any update. Rotation itself is the same shape: B uses token `t1`, the site
   issues `t2` and kills `t1`; B's version with `t2` **must** reach A, or A's `t1` is dead.
   We cannot tell that from a bad overwrite. The auto-pause, the notice and Undo are the
   defence.
7. **Honest summary text** is in section 1.2 ("Sites that sign you out when they see two
   places").

**Simulator scenarios** (16.2): a `SimSite` with refresh rotation and reuse detection; one
with an address-bound session; one where a stale copy gets anonymous cookies; one deliberate
sign-out. Assertions: a signed-out device never causes another to sign out without a
question; the pause triggers after the second event; Undo restores the previous head; no
version is lost (I1) and nothing is applied silently for a signed-out-looking bundle
(I13).

---

## 10. Server side

New code in `packages/launcher/src/login-sync*.ts`, routes registered in
`handler.ts`, tables in `packages/auth/src/schema.ts`. Gated by
`CLOUD_CHROME_LOGIN_SYNC=1`; without it every route answers `503 LOGIN_SYNC_UNAVAILABLE`,
so code can deploy before the migration (the pattern the sync work used). No server
secret is involved in confidentiality: the server has nothing it can decrypt.

### 10.1 Tables (migration `0009_login_sync`, additive only: new tables, no changes to existing ones)

```sql
login_vault        (vault_id uuid PK, user_id text NOT NULL REFERENCES "user" ON DELETE CASCADE,
                    roster_version int NOT NULL, roster bytea NOT NULL,        -- signed op chain, public keys; no names
                    vk_gen int NOT NULL, bytes_used bigint NOT NULL DEFAULT 0,
                    created_at timestamptz NOT NULL DEFAULT now(), updated_at timestamptz NOT NULL DEFAULT now())
login_device       (vault_id uuid REFERENCES login_vault ON DELETE CASCADE, device_id text,
                    install_id text,                      -- the install that registered it, if any
                    name_enc bytea,                       -- device name sealed under K_roster; NULL until approved. The server cannot read it.
                    sign_pub bytea NOT NULL, kex_pub bytea NOT NULL,
                    status text NOT NULL,                 -- pending | approved_for_pairing | approved | revoked. Only `approved` may call a vault route
                                          -- (6.5 step 4: the server accepts a roster that contains the device)
                    role text NOT NULL DEFAULT 'full' CHECK (role IN ('full','cloud')),
                    -- A 'cloud' row exists only so that the server can look up the writer's role when it checks
                    -- a version header (CLOUD_WRITE_NOT_ALLOWED) and count devices. It has no install_id and no
                    -- bearer: the cloud device never calls a vault route (10.2).
                    frozen boolean NOT NULL DEFAULT false,   -- true while this device is a target of a LIVE pending removal (5.4.2); recomputed by the server on every change
                    added_by text, created_at, approved_at, last_seen_at, PRIMARY KEY (vault_id, device_id))
login_removal      (vault_id, request_id uuid PK, proposed_by text NOT NULL,
                    roots text[] NOT NULL, keep text[] NOT NULL,   -- from the signed op (5.4.1); the proposer is never a root
                    target_device_ids text[] NOT NULL,    -- the targets as the server computed them from the roster at its last evaluation (5.4.1); display and index only
                    op bytea NOT NULL,                    -- the signed removal; the server checks signature, role and the target rule
                    effective_at timestamptz NOT NULL,    -- server receipt time + 24 h. Never earlier: there is no confirmation (5.4)
                    state text NOT NULL,                  -- pending | cancelled | withdrawn | effective | void | moot (5.4.2)
                    cancelled_by text, created_at)        -- several rows may name the same device (5.4.2 rule 1)
login_rotation     (vault_id, vk_gen int, rotator_device_id text NOT NULL, created_at,
                    PRIMARY KEY (vault_id, vk_gen))       -- first insert wins: only this device may write the wraps for vk_gen
login_wrap         (vault_id, device_id, vk_gen int, wrapped bytea, written_by text NOT NULL, created_at,
                    PRIMARY KEY (vault_id, device_id, vk_gen))       -- VK wrapped to one device. INSERT only: a second write is 409, never an overwrite
login_channel      (channel_id text PRIMARY KEY, token_hash bytea NOT NULL,   -- SHA-256 of X-Channel-Token, stored on first use (6.3)
                    created_at, expires_at)               -- last request + 25 h; the reaper deletes expired rows
login_site_policy  (vault_id, site_tag text, cloud_write boolean NOT NULL DEFAULT false,
                    policy bytea NOT NULL,                -- signed by a full device; the server sees only the tag and the flag
                    updated_at, PRIMARY KEY (vault_id, site_tag))
login_site_head    (vault_id, site_tag text, head_version_id uuid, hlc_wall bigint, hlc_counter int,
                    site_gen int, size_class int, deleted boolean DEFAULT false, updated_at,
                    PRIMARY KEY (vault_id, site_tag))
login_site_version (vault_id, site_tag, version_id uuid, parent_id uuid, device_id text,
                    hlc_wall bigint, hlc_counter int, vk_gen int, site_gen int,
                    envelope bytea NOT NULL,              -- padded ciphertext + signature, opaque
                    size_class int, created_at, PRIMARY KEY (vault_id, site_tag, version_id))
login_join_request (vault_id, request_id uuid PK, device_id, sign_pub, kex_pub,
                    name text,                            -- CLEARTEXT, at most 40 chars, self-asserted, shown to the approver, deleted with the row
                    platform text, app_version text,
                    ip_country text,                      -- only if the hosting platform supplies it; not verified that it does
                    state text, -- open|approved|rejected|done|blocked
                    created_at, expires_at)
login_mailbox      (channel_id text, seq bigserial, side smallint, body bytea, created_at, expires_at,
                    PRIMARY KEY (channel_id, seq))                    -- rendezvous and relay frames, ciphertext only, 60 s (relay) or 15 min (pairing)
login_rendezvous   (nameplate text PK, rendezvous_id uuid UNIQUE, state text,  -- open|claimed|burned|done
                    ip_hash text, created_at, expires_at)
```

What the server can see: user id, vault ids, device ids, public keys, roles, counts,
**size classes** (not exact sizes), timestamps, the `site_tag` (keyed hash; unrelated tags
are unlinkable without `K_tag`) and its cloud-write flag, IP addresses of requests, **the
cleartext name, platform and country of a join request while it is open**, and the
account's pattern of activity. **For relay channels (6.3):** a random-looking channel id, a
hash of its token, and request timing, for at most 25 hours after the last request. It cannot
see device names after approval, site names,
cookie names, or content. The server's own clock decides hold times and expiry.

### 10.2 Endpoints (bearer = install token linked to an account, same as `/api/sync/*`; rendezvous also anonymous)

Three authentication classes (4th pass; the first draft required a member signature on
every `/vaults/:v` request, which a device that is not approved yet cannot give):

- **M** = bearer **and** a signature (headers `X-Device-Id`, timestamp, ECDSA over method,
  path, body hash and timestamp with `DK_sig`) from a device in status `approved`;
  replays rejected (2 minute window plus a nonce cache). Revoking a device in the roster
  therefore stops its server access at once.
- **B** = bearer only, plus a self-signature by the key the caller presents (proof it
  holds that key, not a proof of trust). For callers that are not approved yet or whose
  vault does not exist yet. Rate limited. Returns or accepts nothing sensitive.
- **A** = anonymous (rendezvous and mailbox), with the tokens listed.

**Per-role and per-writer rules (5th pass).** Class M alone was too broad: the cloud device
is an approved `login_device` row and could list every tag, delete server copies of sites it was
never granted, and any approved device could overwrite another device's wraps after a rotation.
The rules below are checked on every M route, from the roster the server holds and its own clock:

- **`cloud` role: no vault route at all.** A `cloud` row exists for role lookup (10.1). The
  cloud device has no install, no bearer and no `X-Device-Id` that the server accepts: every M
  request whose signer has role `cloud` is refused with `403 ROLE_CLOUD_NO_SERVER_ACCESS`,
  including `GET /sites`, `GET roster` and every `DELETE`. Its grants, wraps and versions travel
  over the worker channel through a local `full` device (13), which uploads the cloud's versions
  (the server reads the writer from the version's signed header, so it can still apply
  `CLOUD_WRITE_NOT_ALLOWED`).
- **`M(full)`** = signer has role `full`, status `approved` and is **not frozen** (a target of
  a live pending removal, 5.4.2). **`M(full, !probation)`** also requires `approved_at + 24 h` to have
  passed by the server's clock.
- **A frozen device** gets `423 LOCKED_PENDING_REMOVAL` on every route except `GET roster`,
  `GET removals`, `POST removals/:id/cancel` (if eligible), `POST removals/:id/withdraw` (its own),
  leaving, creating a new vault (`POST /vaults`), and **`DELETE /vaults/:v` when it is the last
  step of its own Start over** (7th pass, 5.4.3): the request carries header
  `X-Started-Over: <newVaultId>`, and the server checks that the new vault belongs to the same
  account, was created by the same device key within the last hour and names this vault as
  `startedOver` in its signed roster v1. It never receives a version, a head list or a wrap. (A
  frozen thief can use the same exception and delete the server copy; the damage is bounded, 12.3.)

| Route | Auth and rule | Purpose |
|---|---|---|
| `POST /api/login-sync/vaults` | B (the key in roster v1) | Create the vault for this account (roster v1 with this device). 409 if the id exists. Limit 20 vaults per account. |
| `GET /api/login-sync/vaults` | B (bearer; no key yet) | The account's vaults: `{vaultId, createdAt}` only (no roster, no sizes), so a new device can find what to join. |
| `GET /api/login-sync/vaults/:v/roster` | M(full) or frozen (read only) | Read. |
| `PUT /api/login-sync/vaults/:v/roster` | M(full, !probation) | Replace with compare-and-set on `rosterVersion`. The server **verifies the signature chain and the operation table of 5.4** (cloud never signs; a removal cannot be effective earlier than 24 h; no confirmation exists; devices on probation sign nothing but their own countersignature); a device that the roster adds must have a join request in `approved_for_pairing` (or be the creator), and **only when the roster is accepted does its row become `approved`** (6.5 step 4); devices do the real check again. |
| `POST /api/login-sync/vaults/:v/join` | B (self-signature by the pending key) | Create a join request (6.5): one open request per device id, 5 open per vault. |
| `GET /api/login-sync/vaults/:v/join` | M(full) | List open requests (members only), with name, platform, version, country. |
| `POST /api/login-sync/vaults/:v/join/:r/{approve,reject,block}` | M(full, !probation) | `approve` marks the request `approved_for_pairing` only (the joiner gets its mailbox, nothing else; it becomes a member when `PUT roster` accepts a roster that contains it, 6.5); attaches nothing secret. `block` bars the device id and key for 24 h. |
| `POST /api/login-sync/vaults/:v/removals` | M(full, !probation); a frozen caller gets `423` (5.4.2 rule 5) | Propose a removal: the signed op carries `roots` and `keep`; **the server computes the targets itself by the rule of 5.4.1** and refuses an op whose roots include the proposer (`400 BAD_TARGETS`). At most one per proposer per hour and 3 pending per proposer. **Never refused or trimmed because a device is already named by another removal** (5.4.2). The server sets `effective_at = now + 24 h`, recomputes which removals are live and marks every target of a live removal `frozen`. |
| `POST /api/login-sync/vaults/:v/removals/:id/cancel` | M(full) or a frozen target under the last resort; **eligible** (`full`, not the proposer, not on probation by the server's clock, not a target of this removal, not frozen by a live removal whose proposer is not a target of this one; **a target of this removal only if no eligible device exists in the roster the server holds**; 5.4; there is no "added by" test; the request names the `rosterVersion` it saw and a mismatch is `409`) | Cancels this removal only; unfreezes the targets that no other live removal names. |
| `POST /api/login-sync/vaults/:v/removals/:id/withdraw` | M(full) **or frozen**, the proposer only | Releases this removal only (5.4.2 rule 3). |
| *(no `confirm` route)* | | Removed in the 5th pass (5.4). |
| `GET /api/login-sync/vaults/:v/removals` | M(full) or frozen | Pending removals, so every device can show the notice. |
| `GET /api/login-sync/vaults/:v/wraps/:deviceId` | M(full), and `:deviceId` must be the caller's own id | A device reads **only its own** wraps. |
| `PUT /api/login-sync/vaults/:v/wraps/:deviceId?vkGen=n` | M(full), caller must be the `rotator_device_id` recorded for `vkGen = n` in `login_rotation` (the first honest device to post the roster that makes a removal effective; first insert wins); `:deviceId` must be in the new roster; **insert only** | One wrap per (device, `vkGen`). A second write is `409 WRAP_EXISTS`, never an overwrite, so another approved device (including a stolen one during its hold) cannot replace honest devices' wraps and lock them out. The wrap's associated data binds `vaultId`, `vkGen`, `toDeviceId` and the roster hash (5), so a bad wrap fails on the receiving device and the person is told "Lost access to the group: Start over". |
| `PUT /api/login-sync/vaults/:v/sites/:tag/policy` | M(full, !probation) | Set the signed `cloud_write` flag for a site tag. |
| `GET /api/login-sync/vaults/:v/sites?since=<cursor>` | M(full) | Heads changed after the cursor: `{siteTag, versionId, hlc, siteGen, vkGen, sizeClass, deleted}`. Never answered to a frozen device or a `cloud` signer. |
| `PUT /api/login-sync/vaults/:v/sites/:tag/versions/:id` | M(full) (the caller uploads; the **writer** is the signer of the version header and may be another device, for a cloud version) | Upload one version. `expectedParent` compare-and-set against the head. 200 if already stored (idempotent); 409 with the current head if the parent differs, so the device resolves (9.1) and retries; 413 over quota; **422 `CLOCK_AHEAD`** (hlc more than 10 minutes ahead of server time); **403 `CLOUD_WRITE_NOT_ALLOWED`** (writer has role `cloud` and the tag's flag is false); 403 if the writer is not approved, is frozen, or `vkGen` is not current. The server verifies the version's signature over the clear header (the same bytes that are the AEAD associated data) against the writer's public key. |
| `GET /api/login-sync/vaults/:v/sites/:tag/versions/:id` | M(full) | Download one version (binary). |
| `DELETE /api/login-sync/vaults/:v/sites/:tag` | M(full, !probation), body carries the caller's signed tombstone op for that tag; never from a `cloud` signer | Stop sharing (tombstone head, delete versions). Other devices see "The server copy of a site was deleted by Ashu's MacBook" and keep their local data. |
| `DELETE /api/login-sync/vaults/:v` | M(full, !probation), or **a frozen device with the Start-over proof** (above) | Delete the vault and everything under it (never the devices' local data). |
| `POST /api/login-sync/rendezvous` | A | Open a code (nameplate, expiry). The server returns a **rendezvous token** to A. |
| `POST /api/login-sync/rendezvous/:nameplate/claim` | A | Claim; returns a rendezvous token to B. |
| `POST/GET /api/login-sync/mailbox/:channel` | A: the rendezvous token (issued by the server at open and claim, so the server can really verify it) | Append/read pairing frames (`?after=<seq>&wait=20`). |
| `POST/GET /api/login-sync/relay/:channel` | A: `channel` is `chanId`; header `X-Channel-Token`, first use stores its SHA-256 in `login_channel`, later requests must match (6.3). **This is a capability check, not a proof of identity**: the server cannot know that a caller is one of the two devices | Reconnection mailbox and encrypted data relay (11.3). |

The bearer alone is never enough for anything under `/vaults/:v` except what class B
allows: the install token is only "some install linked to this account", and anyone with
the account password, or a revoked or stolen device whose install is still linked, could
otherwise delete a vault, upload junk that wins the `expectedParent` compare-and-set, or
burn the quota. The server still cannot read contents; the checks only keep strangers,
revoked and frozen devices and the cloud from writing or deleting.

Bodies are binary (or base64 JSON for small control messages). Vercel's request limit
(4.5 MB) bounds one request. **Upload parts:** a version of at most 2 MiB goes in one
request; a larger one (at most 8 MiB, the padded size class) is split by the client into
**at most 4 parts of 2 MiB** with `?part=n/m`; the version becomes visible when all parts
are stored.

### 10.3 Quotas and limits

| What | Limit |
|---|---|
| Vaults per account | 20 |
| Shared sites per vault | 200 |
| Versions kept per site | 3 (head + 2); older pruned on write |
| Size per version | 8 MiB after compression, counted as the padded size class (7.1); a raw bundle over 32 MiB is not shared whole; uploads over 2 MiB go in up to 4 parts of 2 MiB (10.2) |
| Server bytes per vault | 64 MiB; per account 256 MiB. At the limit the client shows "Server storage is full for sign-ins; remove sites". |
| Uploads | 6 per minute per site, 60 per minute per vault, 300 per minute per account |
| Pairing mailbox (control messages) | 64 KiB per message, at most 40 per rendezvous, life 15 min |
| Relay channel (11.3, version data) | frames of up to 256 KiB (an 8 MiB version is about 33 frames), at most 48 queued frames (12 MiB) per channel, 16 MiB per channel per minute, 128 MiB per channel per day, frame life 60 s |
| Removals | one proposal per proposer per hour; at most 3 pending per proposer; **a device may be the target of several removals (union, 5.4.2); no vault-wide cap** |
| Relay channel records | 200 per IP per day; a record lives 25 h after its last request |
| Clock | a version whose hlc is more than 10 minutes ahead of server time is refused (9.1) |
| Devices per vault | 10 (including cloud devices) |
| Join requests | 5 open per vault; expire in 15 min |

### 10.4 Deletion and retention

- Account deletion: `ON DELETE CASCADE` from `user` clears vaults and everything under them.
- "Delete my sign-ins from the server" (Settings and sign-out dialog): `DELETE /vaults/:v`
  for each vault. It removes the rows from the **live database** at once and never touches
  any device's local data.
- **Backups and history (4th pass; the earlier promise left this out).** The database is
  Neon Postgres, which keeps history so it can restore to an earlier moment. Rows deleted
  today are still recoverable inside that window. Neon's documentation (read on
  2026-12-19) gives these windows: Free 6 hours; Launch default 1 day, up to 7 days; Scale
  default 1 day, up to 30 days. **Which plan and which window we use is not verified**
  (OPEN QUESTION 15). What is kept is ciphertext, and its keys never reached the server,
  so we cannot read it either; but the honest promise is "deleted from our live database
  at once, and from our backups when the history window of N days ends", with the real N
  on the privacy page. The same applies to old versions pruned after a key rotation. Vercel
  request logs can hold IP addresses and request paths (vault ids, site tags and nameplates,
  none of them secret); their retention is the hosting plan's and is not verified.
- Revoked device: its rows stay `revoked` (so rosters make sense) for 90 days (proposal,
  OPEN QUESTION 15).
- Reaper (`/api/cron/reap`): expired mailbox, rendezvous, join and `login_channel` rows immediately due;
  removals past `effective_at` become `effective` (and removals proposed by the removed device become `void`; `frozen` is recomputed, 5.4.2); vaults with no device seen for 180 days
  are deleted (proposal, OPEN QUESTION 15; the privacy page says so); superseded versions
  beyond three.
- Unlinking an install (existing `/api/installs/unlink`) does **not** delete vaults:
  the account may have other devices. Sign-out asks explicitly.

### 10.5 Migrations that stay additive

`0009_login_sync` creates only new tables and indexes. Later steps may only add
nullable columns or new tables (the same rule as `0003` to `0008`). The Drizzle journal
and snapshot are regenerated with the repo's existing tooling. **Production
migration**: pre-approved in principle; the Neon URL comes through `request_secret`
when it is time. Deployment order: apply migration, deploy code with the gate off,
turn the gate on.

---

## 11. The direct route, the relay, and the peer-to-peer library

### 11.1 Choice: WebRTC data channels with Chromium's own libwebrtc

| Option | Licence | Maturity | Fit | Verdict |
|---|---|---|---|---|
| **libwebrtc (already in Chromium)**, used from a hidden internal page with `RTCPeerConnection` and a reliable ordered data channel | BSD-3-Clause (`third_party/webrtc/README.chromium`) | Used by billions of sessions daily; part of every Chromium release; security-critical and maintained by upstream | Zero new code to ship or vendor; no new binary to sign; same TypeScript engine runs in the page; ICE does hole punching; DTLS encrypts; STUN/TURN standard | **Chosen** |
| iroh (Rust, QUIC, relays) | MIT or Apache-2.0 (crates.io `iroh` 1.7.0, GitHub says Apache-2.0 with MIT also offered) | 1.0.0 on 2026-06-15 and 1.7.0 on 2026-12-10 (so the 1.x line is about six months old), 13.4k stars, 3.5M recent downloads, release every 1 to 3 weeks (checked on crates.io and GitHub on 2026-12-19). Executor Browse uses it. | Rust dependency graph into a Chromium fork (gnrt vendoring) or an extra signed sidecar process per OS; relay server is theirs or self-hosted | Rejected for now: too much build surface for us; keep as the fallback if WebRTC's NAT results disappoint |
| libdatachannel | MPL-2.0 | 2.8k stars, active | New third-party C++ in `third_party` for what Chromium already has | Rejected |
| libp2p | MIT/Apache | Large, JS and Rust forks vary | Heavy, many moving parts | Rejected |
| Chromium `net/quic` | BSD | Mature | No ICE, no hole punching | Rejected |

Fine print on the choice

- **"Our build still has WebRTC"** is probable (our GN args only change dcheck and
  codecs: `infra/ci/gn-args/*.gn`) but **not verified by running**. The first
  spike 1 (steps C1 to C3 in section 17) proves two real builds connect through a data channel.
- WebRTC in a *page* means the secrets pass through a renderer. The page is an
  internal WebUI in its own process, no remote content, strict CSP, and
  secrets at rest are sealed by C++. **[2nd pass]** Prefer a `chrome-untrusted://`
  page with a minimal mojom (sign, derive, seal, open) over a privileged
  `chrome://` page: site-controlled data (cookie values, storage) flows through it and it
  holds key material in renderer memory, so it should have no other browser
  powers. Data on the wire is already end-to-end
  encrypted *before* DTLS (belt and braces), so the relay, STUN, and anyone in
  between see ciphertext either way.
- ICE host candidates reveal local IP addresses to the peer; inside the encrypted `sdp`
  messages they are invisible to our server. We switch mDNS candidate obfuscation off for
  this internal page only (they are meant for web pages; the peer is already trusted).
  **[3rd pass] Mechanism**: in 160 obfuscation is on by default
  (`third_party/blink/common/features.cc:2386`) and is bypassed per page when the
  frame's origin matches `RendererPreferences::webrtc_local_ips_allowed_urls`
  (`renderer_blink_platform_impl.cc:~710-720`); set it on the hidden WebContents through
  `GetMutableRendererPrefs()` and `SyncRendererPrefs()`. Media permission also affects
  local IP gathering. Part of spike 1 (step C2); not run.

### 11.2 STUN

STUN tells a device its public address so direct connections work. A public STUN
server sees the device's IP. Options: Google's (no, we avoid third parties we
don't need), **Cloudflare's `stun.cloudflare.com:3478`** (listed on
developers.cloudflare.com/realtime/turn/; whether it is free for this use is **not
stated** on that page), or our own tiny STUN daemon (cost: a small VM). OPEN QUESTION.
The privacy page names whichever is used.

### 11.3 The relay (when a direct connection is impossible)

First version: **an HTTPS mailbox on the launcher** (`/api/login-sync/relay/:channel`).
The two devices exchange the same already-encrypted frames the data channel would
carry: one side `POST`s, the other long-polls (`wait=20`). **What the server checks (5th
pass):** only that the request carries the channel's id and the matching `X-Channel-Token` (a
capability, 6.3). It cannot check that a caller is one of the two devices, because it never holds
`PS`. The "both sides polled" rule below uses a `side` field that the caller declares; it limits
queueing and costs, not who may call. The server:

- accepts frames only while **both sides have polled in the last 30 seconds**
  (so it never queues for an offline peer),
- keeps each frame at most 60 seconds, deleting on read acknowledgement,
- frames up to **256 KiB** (the client packs data-channel-sized messages into them), at
  most 48 queued per channel, **16 MiB per channel per minute and 128 MiB per day** (an
  8 MiB version is about 33 frames; the earlier 4 MiB per minute and 40 frames of 64 KiB
  could not carry one),
- sees: both IPs (as normal HTTPS clients), frame sizes, timing, the channel id (changes
  daily, 6.3),
- stores ciphertext only, **in Postgres, for up to a minute**. This is a deviation from
  "nothing stored" and is put to the owner as D12 and OPEN QUESTION 13; the privacy page
  says it in those words. Alternatives if the owner refuses it: a small always-on relay
  process that holds frames in memory only (needs a VM, a cost), or a TURN server (below),
  both of which honour "nothing stored" literally. The pairing mailbox (15 minutes) has the
  same property.

Pros: free of new infrastructure; works from Vercel. Cons: higher latency, more
function invocations (cost, OPEN QUESTION). A **TURN server** (coturn, or Cloudflare
TURN at $0.05/GB egress per their page, free only together with their SFU) is an
optional later replacement with the same property (ciphertext only, IP/size/timing).

### 11.4 Polling cost control

Devices poll the rendezvous only (a) at start, (b) when something local changed,
(c) every 5 minutes with jitter while a peer is not connected, (d) when the
network changes. An established data channel stays up and needs no polling.

### 11.5 What the server and relay can learn: the complete list (4th pass)

| Observer | Learns | Does not learn |
|---|---|---|
| Our launcher and database, signed out (pairing) | IP addresses of both devices, that a pairing happened and when, the nameplate (public), message sizes and timing | Words, keys, device names, sites |
| Our launcher, relay in use | Both IPs, frame sizes and timing, a channel id that is stable for one day, so **that the same two devices talk repeatedly** (also visible from IPs and timing alone) | Content; what sites; how many sites |
| Our launcher and database, signed in | The account, its vault ids, device ids and public keys, roles, when each device is active, number of sites (tags), **size class** of each version (not exact size), when each changes, cloud-write flags per tag; during a join request only: the device's cleartext name, platform and rough country | Site names, cookie names, content, device names after approval |
| A STUN server (OPEN QUESTION 4) | Each device's public IP and that it asked | Anything else |
| A network observer | IPs, timing, TLS/DTLS metadata | Content |

---

## 12. Signing in and out: the switching state machine

### 12.1 Principles

1. Keys and data never change when the route changes: same VK, same versions, same ids.
2. A version has exactly one identity (`versionId`). Every route delivers
   idempotently; each device keeps `seen`. Nothing is duplicated because the same
   version arriving twice is applied once.
3. The **local sealed store is the source of truth**. Routes are transports
   draining an `outbox`. Losing a route loses nothing.
4. Routes are chosen **per device pair and per vault** by rules, not by a global switch.

### 12.2 States of one vault on one device

```
OFF            feature off or no vault
LOCAL          vault exists, no peers, no server binding (only captures locally)
DIRECT         has peers (P2P links), no server binding
SERVER         bound to the server, no peers
BOTH           bound to the server AND has peers (the "one device signed in" case lives here)
FROZEN         (5th pass) this device is a target of a live pending removal (5.4, 5.4.2): nothing is sent to it or applied
               from it until every live removal that names it is cancelled (back to the previous state) or one becomes
               effective (REMOVED). It cannot propose a removal (5.4.2 rule 5). It may still Cancel (if eligible), Withdraw
               its own removals, Leave, or Start over. Other devices see their own state unchanged.
REMOVED        this device was removed from the group (5.4); stops syncing, keeps its sealed store 30 days
```

Server binding is `serverBinding = {accountSubject, vaultId, boundAt}`. A device is
signed in iff `CloudAccountService::signed_in() && linked()`.

### 12.3 Events and transitions

| Event on device D | From | Action | To |
|---|---|---|---|
| Person enables sharing | OFF | Create keys and vault (nothing leaves) | LOCAL |
| Pairing completes (6) | LOCAL / DIRECT / SERVER | Add peer link, roster v+1 | DIRECT or BOTH |
| D signs in (account linked) and D has a vault | LOCAL / DIRECT | Ask once: "Also keep these sign-ins on CloudChromium servers, encrypted?" Yes: create server vault (or attach, see below), upload heads from the outbox, roster v+1 with `serverRoute:true`. No: stay. | SERVER / BOTH (Yes), unchanged (No) |
| D signs in, account already has a vault with the same `vaultId` (D was paired with a signed-in device earlier) | DIRECT | Attach: D is already in the signed roster, so the server creates its `login_device` row after D proves a key in the roster; no human approval needed, because a trusted device approved it at pairing. | BOTH |
| D signs in, account has other vaults, D has no vault | OFF | "Join my other devices" (6.5) | SERVER |
| D signs in, account has a vault with a different `vaultId` than D's local one | LOCAL / DIRECT | The rule of 6.6 applies: no silent merge. Offer "Merge into account group" (D leaves its own group, 5.4; joins the account's as a new device with approval, 6.5; D's local heads are then compared as normal versions: winner whole, loser kept as alternate) or keep separate. Default: keep separate, ask. | per choice |
| D signs out | SERVER | Ask: "Delete my encrypted sign-ins from the server?" (default No when other devices use it; Yes is offered). Unbind. Keep local store and keys. | LOCAL (or DIRECT if peers) |
| D signs out | BOTH | Same; peer links continue. | DIRECT |
| D's removal becomes effective (5.4: 24 hours after the proposal; there is no earlier path) | FROZEN | Stop syncing and unbind. Shows "This device was removed by X". **Nothing is wiped**: the sealed store stays 30 days with "Start a new group with the sites on this device" or "Dismiss"; cookies stay. | REMOVED |
| A peer's removal becomes effective | DIRECT / BOTH | Rotate VK, re-issue cloud grants (5, 5.5) | LOCAL/DIRECT/SERVER/BOTH as before |
| A removal is proposed against D | any | D becomes **FROZEN** at once: no versions, wraps or grants in or out, server answers 423 (5.4, 10.2). Notice with Cancel and, for D, "Start over" (6.7: "Frozen, so Remove is closed") | FROZEN |
| A removal is proposed against another device T | any | Stop sending anything to T (queued items for T wait in the outbox), hold versions from T, show the notice with Cancel (5.4). Nothing else changes during the hold | unchanged |
| A second removal names a device that is already named (5.4.2) | any | Nothing is refused or trimmed; the device stays frozen until **every** live removal that names it has ended; a cancel or withdrawal of one does not unfreeze it while another names it | unchanged |
| A removal is proposed by a device that is then frozen or removed (5.4.2 rule 6) | any | That removal becomes `void`: it freezes nobody; devices it froze are released unless another live removal names them. Crossed removals: both void | previous |
| A pending removal is cancelled, withdrawn or void | FROZEN / any | Unfreeze (only if no other live removal names the device); deliver what waited in the outbox; apply what was held, through 9.1 | previous |
| Person presses "Start over" (or accepts it after a removal) | any, including FROZEN | 5.4.3: new `vaultId` and VK from this device's local data and a **signed Leave of the old group**; show the checklist of the other devices still in the old group (**each must Leave and pair again; Start over changes this device only**); if signed in, delete the old server vault (a frozen device may, with the proof of 10.2) | LOCAL |
| A signed Leave with reason `started_over` arrives from a device of my group | DIRECT / SERVER / BOTH | Pause sending to that group and ask "Leave and join the new group / Keep sharing with the old group" (6.7). Receiving continues | per choice |
| Server answers "vault not found" (another device deleted it) | SERVER / BOTH | Ask: "The server copy was deleted. Recreate it from this device?" Local stores are the source of truth; nothing is lost either way. **If a started-over Leave was seen**, the text says the old group was deleted because that device started a new group and offers "Join the new group" first, never "Recreate" as the default (6.7) | per choice |

### 12.4 Route choice per pair

For a version to travel from device X to device Y in vault V:

| X in server roster | Y in server roster | Route |
|---|---|---|
| yes | yes | Server (Y fetches when online). Direct link not used for data if the server is reachable; kept only for pairing refresh. If the server is unreachable, use direct. |
| yes | no | **Direct only**, when both are online. X is the bridge (12.5). |
| no | no | Direct only. |
| yes | yes (cloud device) | Section 13. |

### 12.5 "Only one of two paired devices signs in" (settled)

Setup: A and B paired directly (DIRECT). A signs in and answers Yes to "keep on
servers". Now A is BOTH, B stays DIRECT.

- **A keeps its link to B.** Pairing does not depend on sign-in.
- **A to server**: A uploads versions whose ancestry never touched B at once, and any version with B in its `origins` **only after B has acknowledged** server storage (or B has left the group). Until then those versions are held in A's outbox (not lost). The exact rule is the next bullet.
- **Taint rule (rewritten in the 4th pass; the earlier escape hatch did not work).**
  After A applies B's head, A's next capture is a *descendant* of a B version and contains
  B's cookies and storage. Every version therefore carries a signed `origins` list (its
  parent's origins plus the writer, 7.1). **A uploads a version to the server only if every
  device in its `origins` has acknowledged the server route (`serverAck`) or has been
  removed from the group.** A version with an unacknowledged origin is **held** in A's
  outbox (not lost; it is still sent to B and other peers directly). **There is no
  "re-capture only what this device made" escape**: once B's data is applied in A's
  browser, any capture of that site contains it, and no honest way exists to separate the
  two. The ways out are: B comes online and presses OK; or the person removes B from the
  group (5.4), which ends B's say over its data; or the person stops sharing the site. Sites
  that A captured before it received anything from B, and sites B never shared, are
  untainted and upload at once. The Settings row says: "Waiting for your other device to
  agree to the server copy".
- **B's acknowledgement**: on the next connection A tells B (signed roster entry `serverRoute:true`); B shows once: "Ashu's MacBook now also keeps these sign-ins on CloudChromium servers, encrypted. [OK] [Stop sharing with that device]". OK writes `serverAck` into the roster (countersigned by B). Stop = B leaves the group (an immediate self-removal, 5.4) and A rotates the keys. This is the only moment where a device that is not signed in gets a new storage location for its data, so it is explicit.
- **B receives** from A over the direct link only, when both are online. B cannot reach the server. The Settings row for B says "Direct only. Sign in to get sign-ins while the other device is off."
- **Both devices offline-and-back**: B on return reconnects directly with A when A is online; versions accumulated in A's outbox for B are delivered then; nothing is lost on either side because every version is in both stores.
- **When B later signs in to the same account**: B attaches (table above), becomes server-route, and the direct link drops to "refresh only".
- **When B signs in to a different account** than A's: B cannot attach (the vault belongs to A's account). B stays DIRECT for that vault (Settings says why). No second server copy is made. (Supporting two accounts for one vault: not in v1.)
- **A signs out**: A returns to DIRECT; B unaffected; the server copy remains unless A deleted it; other signed-in devices keep working through the server.
- **Both signed in, same account**: both SERVER-route; if the server is down the direct link carries data.

### 12.6 No loss, no duplicates (what the tests assert)

- Every version leaves the outbox only after **each transport that owes it** acked
  (server 200 or peer "stored" receipt), so a crash or a route switch re-sends,
  and idempotency absorbs the repeat.
- The server accepts `versionId` twice with the same hash as a no-op; a different
  hash under the same id is rejected (and the device logs a tamper alert).
- Applying a version already in `seen` does nothing; a version equal in content to the
  head changes nothing.

---

## 13. The cloud Space as a device

- **Enrollment** (per vault, from a local device, once): the cloud sandbox runs a
  small `login-sync` module in the worker (`services/control-plane`, new file), holding
  its own `DK_kex` / `DK_sig` in its state directory. A local device asks the
  worker (`POST /product/login-sync/device`, authenticated like every other product
  call by install token or session) for the public keys, **pins them** (trust on first
  use; the Settings row shows the key's short fingerprint, and a changed key needs a
  new explicit approval). The launcher introduces the sandbox but is not trusted
  to vouch beyond that; because we operate the sandbox, a malicious operator could
  substitute a key (section 4). **[5th pass] The sandbox is stock Chrome, not our build.** At
  enrolment the worker also reports `Browser.getVersion` (product, major) and the CDP methods it
  supports; the local device records them and refuses to enrol a cloud browser below the floor of
  7.2. Nothing in this section may assume Chromium 160: the browser is whatever
  `google-chrome-stable` was installed at golden-image build time (`infra/boat/build-golden.ts:62`)
  or `chromium` (`infra/boat/start-worker.sh:79`), with that build's own field trials.
- **Per-site grant**: switching on "Also let my Cloud Space use this sign-in" for a
  site makes the local device send `{siteKey, siteGen, SK(site), siteTag}` wrapped to
  the cloud device key, plus the current head. **The cloud never receives VK.** It
  can read and write only granted sites.
- **Route** to the cloud, in both modes: **only between a local `full` device and the worker,
  over the worker's HTTPS channel** (`https://*.on.boat.dev`, already authenticated by the
  launcher's introspection). **[5th pass] The cloud device never calls the server's vault
  routes** (10.2): its grants, wraps, versions and receipts go through whichever local device is
  online with the sandbox running, and that device uploads the cloud's versions to the server
  when the cloud's write flag allows. Payloads are end-to-end encrypted *inside* that TLS,
  because boat.dev terminates TLS (**not verified**; assume so). No WebRTC is needed in the
  sandbox. The cloud is a roster member with role `cloud`. Consequence: the cloud is only as
  fresh as the last moment a local device reached it; if no local device is online it keeps its
  last state, and says so in the Space ("Sign-ins last updated 2 days ago").
- **Apply in the cloud**: the procedure of **8.7** (a worker-side apply lock instead of the
  request gate, target enumeration over CDP for the in-use check, parking and agent pause with
  consent from a local device, snapshot, marker, verify and rollback). The scripts are the
  shared TypeScript ones; the guarantees are weaker than on a local device (8.7 says how).
- **Browser version and DBSC in the sandbox (5th pass).** Section 14's "Linux does not register
  device-bound sessions" is a fact about *Chromium 160's default* (`kDeviceBoundSessions`,
  `net/base/features.cc:546-550`). Stock Chrome takes Google's field trials and has another
  major, so the sandbox cannot be assumed to behave like 160. Two controls: (1) the worker
  starts the sandbox's browser with `--disable-features=DeviceBoundSessions` (added to the
  argument list built at `chromium-runtime.ts:2405-2420`; the feature's name is the one declared
  with `BASE_FEATURE(kDeviceBoundSessions, ...)` in 160; whether the flag name is the same in the
  installed major is **not verified**), so a site that offers binding falls back to ordinary
  cookies in the sandbox, which are shareable; (2) the worker also listens for
  `Network.deviceBoundSessionsAdded` and `deviceBoundSessionEventOccurred` (experimental CDP
  events present in 160, `third_party/blink/public/devtools_protocol/domains/Network.pdl:2199-2224`)
  and, if a session appears anyway or those events are unknown to the installed major, falls back
  to watching `Secure-Session-Registration` response headers (the header name read in
  `net/device_bound_sessions/registration_fetcher_param.cc:21`) with
  `Network.responseReceivedExtraInfo`; on any sign of binding the site is marked
  `bound` for the cloud, its cloud write flag is ignored and a local notice says "This site tied its
  sign-in to the cloud computer." Neither control was run.
- **The cloud sandbox may be stopped**: the sandbox idles out and is reaped
  (`launcher.ts` heartbeat). Grants are pushed when the sandbox is running: on **Move
  tab to Cloud Space** the flow first starts it, pushes the site's head, waits for the
  cloud's `applied` receipt (10 s), and only then opens the tab. If the push fails the
  tab still opens, with a notice "This site will ask you to sign in".
- **Cloud writes back? Off, and enforced (4th pass).** The default is that the cloud only
  receives (`cloudWrite` false). A version written by a device whose role is `cloud` is
  **rejected by every device and by the server unless the site's signed flag is true**
  (5.5). With the flag on ("Let the cloud update this sign-in", for sites where an agent
  signs in), cloud versions arrive but are never applied silently (8.4): "Your Cloud Space
  signed in to github.com. Use it on this device? [Use] [Ignore]". The clock bound (9.1)
  and the scope check (8.4) apply to cloud versions like any other.
- **Trust in the cloud's key (decision for the owner).** The local device pins the cloud
  device's keys at enrolment (trust on first use) and shows a short fingerprint. A
  malicious operator (us, someone inside boat.dev, or an intruder in our launcher) can
  substitute the key at that moment, receive the grants and read the granted sign-ins; the
  person cannot detect it. That risk equals the one already accepted for a cloud Space (the
  operator runs that computer), but it is stated because the grants are where a key of ours
  replaces a key of the person's. The Space's own page shows the fingerprint the sandbox
  reports so the person can compare; that does not stop an operator who controls both
  (OPEN QUESTION 16).
- **Revocation**: switching the site off, or removing the cloud device, deletes the
  sandbox's copy (the worker clears that site's cookies and storage in the Space
  profile, best effort) and rotates `siteGen` (section 5). Sign-ins already seen by
  the sandbox cannot be recalled. After any **vault key rotation** (a device removed), the
  device re-issues grants for every site still switched on (5.5); a stopped sandbox gets
  them when it next starts.
- **Visible text**: "While your Cloud Space uses this sign-in, the cloud computer can
  read it. Only turn this on for sites you want an agent or a cloud tab to use."
- **Native bridge dependency**: the Move flow itself needs the working native bridge
  (account-sync notes: `MOVE_UNAVAILABLE` / `DisabledMoveTabSource` in production at
  the time of that note). Re-check before step K6.

---

## 14. Device-bound sessions (DBSC)

**[3rd pass] Three more facts from reading Chromium 160 (not run).**
(1) `StoragePartition::ClearData(...)` with the cookie mask also deletes device-bound
sessions (`storage_partition.h`, comment says they are filtered like cookies), so a
"wipe the jar, then restore" implementation would kill the local bound session. Restore
deletes cookies one at a time with `DeleteCanonicalCookie` and skips bound names.
(2) On macOS the key provider `GetUnexportableKeyProviderApple`
(`crypto/apple/unexportable_key_apple.mm:813-829`) needs a keychain-access-group
entitlement tied to the team identifier; our Mac builds are not Apple-signed, so DBSC is
probably inert there. This was not confirmed (nor that an empty team identifier avoids a
CHECK): the detection code must tolerate DBSC never registering. In practice DBSC
matters on Windows and on signed Macs.
(3) `StoragePartition::DeleteStaleSessionData()` and the session-cookie rule in section 8.2
apply to restored cookies too.

**How it is detected** (Chromium 160, no header sniffing needed):

- `StoragePartition::GetDeviceBoundSessionManager()`
  (`content/public/browser/storage_partition.h:173`) returns
  `network::mojom::DeviceBoundSessionManager`
  (`services/network/public/mojom/device_bound_sessions.mojom:252`).
- `GetAllSessions()` gives each session's `{site, id}`. `AddEventObserver()` then
  calls `AddDeviceBoundSessionDisplays()` with, for every session, its **cookie
  names, domains and paths** (`cookie_cravings`), `refresh_url` and scope. Later events
  report creation, refresh and termination. `AddObserver(url, ...)` reports use.
- We keep a per-profile map `siteKey -> bound cookies`. A site with a bound session is
  **not shared by default** (policy `exclude`, below). Only if the owner allows the policy
  `shareWithout` does capture remove exactly those cookies from the bundle and record them
  in `bundle.dbsc`. A site that starts using DBSC *after* sharing began is switched to
  `exclude` at once ("Tied to this device. Sharing stopped to protect your sign-in
  here."); the person can still choose "Stop sharing" to remove the server copy.

**The theft-detection risk and the default (4th pass).** A DBSC site issues short-lived
cookies that only the device holding the private key can renew. If another device
presents the *unbound* cookies (the long-lived part) without the key, the site sees a
session used by something that cannot prove the key, which is exactly how it recognises a
stolen cookie, and it may end that session. Ending it ends it on the **original device
too**. I do not know how any particular site reacts and no real DBSC site was tested (none
identified). So the design has two policies per site and a default:

| Policy | What it does | Risk |
|---|---|---|
| `exclude` (**default**) | The site is not shared at all. The row says "Tied to this device. Not shared." and the tick is disabled with the reason. | None for the original session. The person signs in on the other device by hand. |
| `shareWithout` (only if the owner allows it, OPEN QUESTION 14) | Share everything except the bound cookies; the other device asks to sign in once. | The site may treat the copy as theft and end the original session. |

**What the person sees**

| Where | Text |
|---|---|
| Sharing device, site row (default `exclude`) | "Tied to this device. Not shared." with: "This site ties your sign-in to this computer. Copying part of it can make the site end your sign-in here." |
| Sharing device (`shareWithout`) | "Tied to this device. Other devices will ask you to sign in again." plus the warning above |
| Receiving device after apply (`shareWithout`) | The same badge, plus "Signed in on Ashu's MacBook; this device may ask you to sign in once." |
| After sign-in on the receiving device | Badge disappears for this device, shown instead as "Tied to this device" for its own session. |
| When a site's refresh fails on the receiver | We can see the event stream (`succeeded:false`) for that site: row text "This site needed a new sign-in here." |

**Platform reality**: in 160 `net::features::kDeviceBoundSessions` is enabled by default
on Windows and macOS and **disabled by default elsewhere**
(`net/base/features.cc:546-550`). That is a statement about **our Linux build of Chromium
160** only. **[5th pass] It does not carry over to the cloud sandbox**, which is stock Google
Chrome of some other major with Google's own field trials (13): there the feature may be on or
off, and the earlier sentence "a site will not register DBSC in our cloud sandbox" was a claim
nobody had checked. Section 13 therefore does not rely on it: the sandbox's browser is started
with `--disable-features=DeviceBoundSessions` so sites fall back to ordinary cookies, and the
worker watches the experimental `Network.deviceBoundSessions*` CDP events and the
`Secure-Session-Registration` header as a second line; a site that binds anyway is marked
`bound` for the cloud (no write-back). On our own Linux desktop builds the 160 default applies,
so a site will not register there unless a flag turns it on.
Executor's phase notes show Linux software keys are insecure and not worth enabling
for this.

**We do not transport or recreate DBSC sessions or keys.** Their purpose is that
the key stays on the device. `DeviceBoundSessionManager::CreateBoundSessions` exists
in the interface (it is for Chrome's own Google sign-in) and is not used.

---

## 15. Privacy page and analytics

**Analytics.** The Phase 6 allowlist (`packages/launcher/src/analytics-allowlist.ts`,
currently uncommitted in the working tree, so re-read it before building) has these
events: `app_started`, `app_updated`, `space_created`, `command_bar_used`,
`tab_moved_to_cloud`, `agent_task_finished`, `agent_task_stopped`, `takeover_used`,
`app_error` (with a fixed `error_code` list that already contains `SYNC_FAILED`).
**This feature adds no events and no properties.** Not even "login sharing turned on",
because that would reveal a security-relevant setting. `app_error` with
`SYNC_FAILED` is *not* to be emitted for login sharing failures without the owner's
word (it would give a count that mixes two features; harmless but a change in what
the event means). The relay and server routes must never write `analytics` rows. The new warnings and
notices (clock ahead, signed-out pause, pending removal, first arrival, scope rejection)
are local interface only and send nothing.

**Privacy page** (`apps/site/src/pages/privacy.astro`; the table of analytics is
generated from the allowlist, so a new section is hand-written text, not a table):

New section "Sharing sign-ins between your devices" must say, in plain words:

- Off by default; what is shared is only the sites you choose; a site's sign-in includes its cookies and saved site data, and it can let someone *be you on that site*.
- Not signed in: devices connect to each other; our servers help them find each
  other and, if a network blocks direct connections, **relay encrypted data and hold it
  in our database for up to a minute** (the pairing messages for up to 15 minutes); the
  relay sees IP addresses, sizes and timing, **and can tell that the same two devices keep
  talking** (a channel id that changes daily; IP addresses and timing link them anyway),
  never content. For reconnection the server also keeps, for up to 25 hours after the last
  request, a random-looking channel id and a hash of a channel token (6.3). Public STUN server
  named (OPEN QUESTION which).
- Signed in: **encrypted copies are stored on our servers** and we cannot read
  them; we can see how many sites and devices and how big.
- The cloud Space paragraph (section 13 wording).
- Keys only on your devices; if you lose all of them, we cannot recover anything.
- Unpairing and removal cannot erase copies already sent; sign out at the site.
- What we keep and for how long (section 10.4), **including database backups**: "deleted
  from our live database at once and from our backups after N days" with the real N.
- What our server sees when you are signed in (the list in 11.5): how many sites and
  devices, size classes, timing, IP addresses; device names only while a join request is
  open.
- Sites tied to one device (DBSC) and sites that sign you out when they see a copy (9.4):
  one plain sentence each.
- **A warning about scams**: never type a code someone gave you, never read out your code or the words, and **never pick words that someone tells you**.
- **Lost devices**: what Remove does (stops sharing at once, final after 24 hours), that the screen says whether the holder of the lost device could undo it, when to use Start over instead (two devices, or nobody else could cancel, or someone asked first), that Start over must be followed by Leave on every other device, and that signing out at the sites comes after.
- Correct the existing account-sync paragraph if it implies that all synced data is
  unreadable to us (3.2).
- The "Not sent" list on the page includes "Your IP address" for analytics; the login
  relay is a different system that does see IPs, so the page must not blur the two.

---

## 16. Testing plan

### 16.1 Layers

| Layer | Where | What |
|---|---|---|
| Unit, TypeScript | `packages/login-sync/test/` (Bun) | **Roster tables: target computation (5.4.1) and eligibility to cancel for every add-tree shape of 2 to 6 devices (a chain, a star where one device created the group and added all the others, the lost device as root, as leaf and in the middle) x every choice of proposer and lost device x probation x `keep` answers, with the last-resort rule (a target cancels only if no eligible device exists), the proposer never a target, overlapping, crossed and void removals (5.4.2), and the screen's prediction "who could cancel" equal to the rule's outcome**; **cookie limits: 180 unpartitioned, 180 and 10240 bytes per partition, 4096 name plus value, 1024 attribute, each at the limit, one over, and as a whole bundle**; Crypto vectors, bundle encode/decode round trip (cookies, localStorage, IndexedDB tagged values incl. Blob, Date, Map), **the `S` string codec with lone surrogates in every position (value, key, object property name, Blob name), non-UTF-8 cookie bytes, cookie size and count limits**, **pairing: A's view-model never contains the three words except as unlabelled picker options, the picker has 8 choices per slot, a wrong pick or timeout burns the code, and no byte about A or its group is emitted before a correct pick (message 6 of 6.3)**, HLC, lineage and conflict table in 9.1 (every row), sealed-store format, pairing state machine with a fake PAKE, SAS word derivation, limits. |
| Server | `packages/launcher/test/login-sync*.test.ts` | Memory and Postgres stores like the existing sync tests; **a table-driven authorization test over every route of 10.2 x every caller state (approved `full`, on probation, frozen, `cloud` role, revoked, `pending`, **`approved_for_pairing` (may reach only its mailbox and its own request: a version upload, a head list and a roster read must all be refused)**, other account) x writer rules (wraps only by the recorded rotator and only once; versions by a frozen or `cloud` writer; deletes by `cloud`) with the expected status for each cell**; channel token first-use binding and mismatch; CAS, idempotency, quotas, rate limits, mailbox lifetime, rendezvous burn on mismatch, cascade deletion, additive migration applies on a copy of the 0008 schema. |
| **Simulator** | `packages/login-sync/src/sim/` + `tests/integration/login-sync-sim.ts` | Section 16.2. |
| Browser unit | `cloud_chrome_login_sync_unittests` | Cookie to JSON to cookie round trip including prefixes, partition keys, session to persistent, sealed store with a fake `Encryptor`, DBSC map from fake observer events, apply-transaction state machine with fakes. |
| Browser tests | `browser_tests` filter `*CloudLoginSync*` | Two profiles in one test browser stand in for two devices through a fake rendezvous server: pairing with verification words; real cookies and localStorage and IndexedDB on an https test server; apply with an open tab (infobar path) and without; crash during apply (kill the engine mid-step) restores; apply while a second tab embeds the site in an iframe, while a shared worker holds it, and while a cross-site page keeps firing subresource requests at it (request gate, drain, late-writer verify, 8.4); a hostile bundle with another site's cookie is rejected whole; DBSC fake server (existing DBSC browser tests show how: `chrome/browser/net/device_bound_sessions_browsertest.cc`); synthetic-document page runs no site script; a lone-surrogate round trip (localStorage key and value, IndexedDB string key and value, object property name, cookie value with a non-UTF-8 byte); the storage page is exempt from the gate and an ordinary tab on the same path is not; "Update" with a tab open parks it, applies and returns without a loop; hidden `WebContents` leaves no tab or window. Run with `--test-launcher-jobs=1` like the account tests. |
| Cloud | `services/control-plane/test/login-sync*.test.ts` | Worker module with a fake CDP: grant, apply, revoke, never receiving VK, key pin change blocked; **apply with a tab open (park, apply, unpark), with an agent task running (pause and resume), with a running service worker (abort after 60 s), with a late writer (rollback), and with a browser that reports an older major and lacks `Network.deviceBoundSessions*` events**. A real headless CloudChromium run in CI if one exists for the control plane. |
| End to end | `tests/integration/login-sync-e2e.ts` (modelled on `tests/integration/sync-e2e.ts`) | Two real CloudChromium installs, real launcher handler on a throwaway Postgres, a local https site with login; all four "done when" lines. |

### 16.2 The simulator

A deterministic, seeded model with a **virtual clock** and no real network or browser:

- `SimDevice`: runs the real TypeScript engine; a fake browser (cookie jar,
  localStorage, IndexedDB as Maps, DBSC set) with scripted "user actions" (sign in to
  site S, a page rotates a token, user logs out); a sealed store that **survives
  restart** (persisted bytes, new engine instance); an `online` flag; a `crash()` that
  drops in-memory state at a chosen step (including mid-apply).
- `SimDirectNetwork`: delivers frames between devices with seeded delay, loss,
  duplication, reordering, partition, and "NAT blocks direct" (forces the relay).
- `SimRelay`: the real mailbox rules (both sides polled in 30 s, 60 s life, 256 KiB frames,
  the rate caps of 11.3).
- `SimSite` (4th pass): a fake site with scripted behaviour: refresh-token rotation with
  reuse detection that ends the whole family, an address-bound session, a stale copy that
  receives anonymous cookies, a deliberate sign-out, and a DBSC mode that ends the session
  when unbound cookies appear from another device.
- `SimServer`: the **real launcher handler** with the Memory store (and, in the
  integration run, Postgres), plus a hostile mode that replays, withholds, reorders,
  rolls back, substitutes keys and logs every byte it sees.
- `SimPerson` (5th pass): the human at A and B, with three models: **careful** (presses Cancel when its own other device showed no words), **careless** (picks without looking, passes with probability 1/512 per attempt) and **dictated** (picks whatever a scripted attacker says). Pairing scenarios run each model against an attacker who knows the code.
- `Scenario` generator: random sequences of actions (pair, approve, capture, edit
  concurrently, go offline, restart, crash mid-apply, sign in, sign out, switch
  accounts, remove device, propose and cancel a removal, stolen-device attacker actions
  (add a device, propose removing others **first or second, withdraw, overlap with the owner's Remove**, push versions), start over **(and Leave on each other device)**, share with cloud and
  toggle its write flag, stop sharing, skew a clock by days, site-side logout events), plus
  fixed scenarios for
  each "done when" line.

**Invariants checked after every run and after random prefixes**

| ID | Invariant | Maps to "done when" |
|---|---|---|
| I1 No loss | Every version that was ever a head anywhere is, on each device that held it, an ancestor of that device's final head, or in its `alternates`, or has a recorded drop in `activity` with reason `age` (over 30 days on the virtual clock), `cap` (a fourth alternate), `person` or `removed` (held from a device whose removal became effective). Server pruning is not counted (a gap is treated as divergent, 9.1). A "Not now" pending version is dropped only along lineage. | "simulated devices that go offline, restart and conflict lose nothing"; "switching loses nothing" |
| I2 Convergence | After all devices are online and quiet, every device in the same route group holds the same head for each shared site. | both signed out and signed in share a site |
| I3 No duplication | The number of versions stored (server and each device) for a site equals the number of distinct captures; re-delivering any message changes nothing. | "switching loses nothing, duplicates nothing" |
| I4 Unshared stay local | A canary cookie value and site name for an *unshared* site never appears in any frame, server row, relay body or log of any simulated component. | "other sites never leave the device" |
| I5 Server blind | Across the hostile server's whole storage and all bytes it received, no canary plaintext, no VK, no `SK(site)`, no private key appears; and no ciphertext the server holds decrypts with anything the server holds. | "our server can't read what it stores" |
| I6 Cloud scoping | The cloud device never holds VK; it can decrypt only granted sites; after revocation it cannot decrypt versions with the new `siteGen`. | cloud rule |
| I7 Pairing safety | A pairing with the wrong code, a replayed code, an expired code (clock jumped 15 min), or an attacker in the middle never yields VK on the wrong party; exactly one guess is possible. **[5th pass]** With an attacker who *knows* the code and claims first: A emits no byte about itself or its group (no name, key, Space name, site list) unless its simulated person picks the attacker's words; a simulated person who cancels, times out or picks wrongly leaks nothing and burns the code; the pick passes only when the words shown on the claimant's side are picked (the scenario with a "dictating scammer" person model **does** pass, and the test asserts the documented consequences: probation, notices, A's pick screen listed the sites). | pairing |
| I8 Route switching | Any random sequence of sign in, sign out, one-device-signs-in, account switch keeps I1 to I5. | switching |
| I9 Apply atomicity | A crash at every step of the apply transaction leaves the site in either the old or the new state, never mixed. | restore |
| I10 Roster governance | **Attacker model: one stolen unlocked `full` device T, plus any number of devices T adds, plus the cloud device acting as T asks.** The scenario generator builds **every add-tree shape of 3 to 6 devices** (including "one device created the group and added all the others", "the lost device is the root", "the lost device added the owner's other devices") and every choice of the owner's pressing device. (a) T and its devices cannot make any removal of a device they did not add effective in less than 24 virtual hours; no confirm route exists (the request is refused by devices and server); (b) devices on probation cannot propose or cancel (**there is no "added by the proposer" test; nothing about cancelling depends on who added whom**); (c) the moment a removal is first seen, its targets receive no versions, wraps or grants from any honest device and the server answers them 423; versions they write are held; (d) an honest eligible device (not a target, not the proposer, not on probation) can cancel within the day, and the targets can cancel only when no such device exists (a target cancelling while an eligible device exists is refused by devices and server), and everything held is then applied through 9.1; **(d2) whenever at least one device exists that is not a target, not the proposer and more than a day old, a thief holding any target cannot cancel the owner's Remove, in every tree shape above**; **(d3) the proposer is never a target, and the targets of a Remove are exactly the named devices plus what they added (transitively) minus the kept devices and everything reachable only through the proposer** (5.4.1); (e) T cannot add a device without a notice reaching all others; a `cloud` device's roster signature is never accepted; a removed device wipes no cookie anywhere; "Start over" always works, frozen or not; **(f) overlap (5.4.2): a device named by two removals is frozen until both end; withdrawing or cancelling one never changes another's targets or who may cancel it; a thief's earlier proposal against an honest device does not make that device ineligible to cancel the owner's Remove of the thief's device; a frozen device cannot propose but can withdraw; a removal whose proposer is frozen or removed is void; two crossed removals are both void; there is no vault-wide cap a thief can fill; the owner's target list is identical with and without the thief's proposals and withdrawals**; **(g) the Remove screen's prediction of who could cancel equals what the devices and the server do, and when it predicts nobody, the last resort is the case the simulator then exercises**; **(h) Start over: after it, and Leave on each other device, no honest device sends a new version to the old group; until a device has left, it is paused as soon as S's signed Leave reaches it; a frozen S can still create the new vault, leave, and delete the old server vault with the proof of 10.2**. Known and asserted limits: with exactly two devices, when every other device is on probation, or when the owner removes all others, the target can cancel; a thief that asks first and keeps an unnamed device stops the honest targets cancelling (they Start over); the scenarios pass only with these documented outcomes. | 5.4 |
| I11 Cloud write | A version by a `cloud` writer is rejected by devices and server unless the signed flag is set; after a VK rotation the cloud reads new versions only after a re-grant; its versions are never applied silently. | 5.5 |
| I12 Clock bound | A device whose clock is days ahead wins no conflict and no stamp beyond now + 10 min is adopted; its versions apply only when real time catches up or the person says "Use anyway"; convergence still holds. | 9.1 |
| I13 Logouts do not spread | In the `SimSite` scenarios, no signed-out-looking bundle is published, and none is applied without a question; the second event in 24 h pauses the site; Undo restores the previous head. Known limit (9.4 rule 6): an anonymous-session overwrite is not detected; the test documents this. | 9.4 |
| I14 Scope and gating | A hostile version containing another site's cookie or origin is rejected whole; an apply with a late write from an in-flight request, an embed in another tab or a shared worker leaves the old jar or the new one, never a mix; first-arrival and cloud versions never apply without a question. | 8.4 |
| I15 Taint | No version with an unacknowledged device in its `origins` reaches the server; once that device acknowledges or is removed, it is released exactly once. | 12.5 |
| I16 The joiner's own group | Pairing a Space that has shared sites is refused until "Leave"; nothing from its old group is uploaded to the new group; Undo within 30 days brings the old group back. | 6.6 |
| I17 Cloud has no server | A `cloud` signer is refused on every vault route including list, roster and delete; the cloud's versions reach the server only through a local device and are checked against the write flag; a cloud that was granted site A cannot learn the tags, sizes or existence of site B from any response. | 10.2, 4 |
| I18 Text integrity | Every string value that goes through the engine and a fake CDP/JSON hop comes back identical, including lone surrogates and non-UTF-8 cookie bytes. | 7.1 |

CI runs 200 seeded scenarios per commit and 5,000 nightly; any failure prints its
seed.

### 16.3 Manual and release checks

Two real Macs and one cloud Space on a throwaway account: both signed out, both
signed in, one signed in; DBSC site on macOS (a real DBSC test site is required;
**none identified yet**); Linux without keyring; a corporate-style network that
blocks UDP to force the relay. Not part of CI.

---

## 17. Work breakdown (for Sonnet agents; Opus reviews each step)

**How to read the sizes (5th pass, rewritten).** The earlier table used bundles of two to six
agent-days (one step was 5 days, two were 6 with reserve), which are not reviewable as one unit.
**Every step below is sized to one agent-day**: one working day of a Sonnet agent, including the
Opus review of its result and the fixes from that review. A step that cannot be reviewed in a
day is split. Chromium steps include their own build and test cycles (a cold build takes about
45 minutes on 48 cores, incremental builds seconds to minutes, as measured in
`.agents/tasks/2026-12-19/03-chromium-160`; `browser_tests` and the macOS CI build take longer and are
the real clock). A **spike** is three one-day steps ending in a written go / no-go note; if the
note says no-go, the fallback steps (F1 to F3, not counted in the total) replace it. These are
estimates, not promises, and nothing here has been run.

Lanes: **S** shared TypeScript package `packages/login-sync`; **M** simulator; **V** launcher
and database; **C** Chromium C++ and WebUI plumbing; **U** Settings UI; **K** cloud worker;
**D** site, tests and release; **X** review and reserve.

| # | Step (one day each) | Needs |
|---|---|---|
| S1 | Package skeleton, test runner, canonical JSON (RFC 8785 style), vector-file loader | |
| S2 | `S` string codec (plain / `$u16` / `$b64`), tagged IndexedDB value codec, property tests with lone surrogates (7.1) | S1 |
| S3 | Bundle format and validation: scope check, size and count limits, gzip, padding, `bundleHash`, `requires` tags (7.1, 7.2, 8.4 step 0) | S2 |
| S4 | Crypto I: key hierarchy and HKDF labels, AES-GCM envelope with associated data, site tags; JSON test vectors for the C++ side | S1 |
| S5 | Crypto II: ECDSA version signing and verification, wraps (ECDH + HKDF + AES-GCM), per-site cloud grants | S4 |
| S6 | Roster I: data model, signed operations, add and leave, probation and the `addedBy` tree helpers (`subtree`, 5.4.1) | S5 |
| S7a | Roster II: removal proposal with `roots` and `keep` and the **target function of 5.4.1** (proposer never a target, `expand`, later adds), freeze, withdraw (also when frozen), no confirmation, 24 h effect; tests for I10 (a), (c) and (d3) | S6 |
| S7b | Roster III: eligibility to cancel including the **last-resort rule for targets** (5.4) and **no "added by" test**; the "who could cancel" prediction function the Remove screen uses; table-driven tests over every add-tree shape for I10 (b), (d), (d2) and (g) | S7a |
| S7c | Roster IIIb: **overlapping removals** (5.4.2): union, liveness, void and crossed removals, frozen proposer, per-proposer limits; tests for I10 (f) | S7b |
| S8a | Roster IV: fork and merge rules (5), union of removals, same-version tie-break | S7c |
| S8b | Roster V: rotation by the first honest device, write-once wraps logic, **Start over with its signed Leave and the pause rule** (5.4.3), `cloud` role rules; tests for I10 (h) | S8a |
| S9 | Versions I: hybrid logical clock with the 10-minute bound, `futureQueue`, lineage store interface (9.1) | S4 |
| S10 | Versions II: the single decision procedure of 9.1, candidate coalescing, alternates, prune log | S9, S3 |
| S11 | Versions III: signed-out-looking test, auto-pause, taint and `serverAck` (9.4, 12.5) | S10 |
| S12 | Sealed local store format with crash points, `seen`, outbox, pre-apply snapshots (7.3) | S10 |
| S13 | Pairing I: message codecs of 6.3, state machines for A and B with a fake PAKE, mailbox transport interface | S5 |
| S14 | Pairing II: verification words and the **picker** (8 choices per slot, A's view-model never holds the words), burn rules, `offer` gating, limits (6.3, 6.4) | S13 |
| S15 | Pairing III: leave-and-join (6.6), signed-in join variant (6.5, two-stage approval), approval payloads | S14, S8b |
| S16 | Route and switching state machine (12): outbox with per-transport acks, per-pair route choice, one-device-signs-in rules, `FROZEN` | S11, S12 |
| M1 | Simulator core: virtual clock, `SimDevice`, fake browser (cookies, localStorage, IndexedDB), restart and crash points | S12 |
| M2 | `SimDirectNetwork` (delay, loss, duplicate, reorder, partition) and `SimRelay` with the real mailbox rules | M1 |
| M3 | `SimSite` behaviours: rotation with reuse detection, address-bound, stale anonymous copy, deliberate sign-out, DBSC mode | M1 |
| M4a | `SimPerson` (careful, careless, dictated), attacker models (including the thief with added devices), scenario generator | M2, S16 |
| M4b | Invariants I1 to I5 | M4a |
| M5a | Invariants I6 to I9 (cloud scoping, pairing, route switching, apply atomicity) | M4b, S15 |
| M5b | Invariants I10 to I12 (roster governance, cloud write, clock) | M5a, S8b |
| M6a | Invariants I13 to I15 (logouts, scope and gating, taint) | M5b, M3 |
| M6b | Invariants I16 to I18 (joiner's group, cloud has no server, text integrity); seed runner in CI (200 per commit, 5,000 nightly, failing seed printed) | M6a, V10 |
| V1 | Migration `0009_login_sync`, schema, Drizzle journal and snapshot, Memory store skeleton, feature gate `CLOUD_CHROME_LOGIN_SYNC` | S4 |
| V2a | Auth classes M, B, A: device signatures, replay window and nonce cache, roles, probation and frozen checks, the `approved_for_pairing` state | V1, S7a |
| V2b | Vault, device and roster routes with the 5.4 table; a device becomes `approved` only when an accepted roster contains it (6.5) | V2a |
| V3a | Join requests and their two-stage approval | V2b |
| V3b | Removal routes (propose with the server-side target computation, cancel with the eligibility and last-resort rule and no "added by" test, withdraw also when frozen, freeze, `423` with its exceptions including the frozen Start-over delete of 10.2); overlap and void handling; reaper for effective removals | V3a, S7c |
| V4 | Wraps (`login_rotation`, write-once, own-wraps read), policy route | V3b |
| V5 | Site heads and versions: compare-and-set, idempotency, upload parts, clock and write-flag checks, signature check on the header | V2b |
| V6 | Quotas, rate limits, site and vault deletion, retention, account cascade | V5 |
| V7 | **Authorization matrix test**: every route x caller state x writer rule (16.1), on Memory and Postgres | V4, V6 |
| V8 | Rendezvous and pairing mailbox: server-issued tokens, burn rules, nameplate limits | V1 |
| V9 | Relay and `login_channel` capability (6.3, 11.3): first-use token hash, long poll, frame rules | V8 |
| V10 | Wire everything into `handler.ts`, `503` gate, reaper hooks, deployment notes (no production deploy) | V7, V9 |
| C1 | **Spike 1, day 1**: hidden `chrome-untrusted://` engine page per profile; `RTCPeerConnection` loopback between two profiles of one build; build-config check that WebRTC is present | |
| C2 | **Spike 1, day 2**: two builds on one LAN; mDNS candidate switch via renderer prefs (11.1); record candidate types | C1 |
| C3 | **Spike 1, day 3**: two networks and a UDP-blocked network (relay fallback); STUN choice measured; written go / no-go | C2 |
| C4 | **Spike 2, day 1**: synthetic https document through `WillCreateURLLoaderFactory` or `Fetch.fulfillRequest`; real storage key; no site script runs | |
| C5 | **Spike 2, day 2**: service-worker bypass; localStorage and IndexedDB export and import with Blob and lone surrogates; a non-UTF-8 cookie through the network stack | C4 |
| C6 | **Spike 2, day 3**: fallback assessment (`BindStorageArea`, `BindIndexedDB`); prototype of the in-use enumeration (frames, shared workers, service workers); written go / no-go | C5 |
| C7 | `LoginSyncService` (GlobalFeatures), prefs, device keys sealed with OSCrypt, Linux `v10` provider check (5.6) | S4 |
| C8 | Settings handler, browser proxy and empty "Share sign-ins" page behind the toggle (patch file) | C7 |
| C9 | OS re-authentication wrapper (`components/device_reauth`) and the Linux behaviour decided by OPEN QUESTION 21 | C7 |
| C10 | Engine host I: `chrome-untrusted://` page running the TS engine and the small mojom (sign, derive, seal, open) | C1, S5 |
| C11 | Engine host II: per-profile lifetime, restart, crash recovery, browser tests | C10 |
| C12 | PAKE wrapper over BoringSSL CPace (`Start`, `Message`, `Finish`), mojom, known-answer tests | C10 |
| C13 | SPAKE2 fallback hook, and TS-side known-answer vectors shared with C++ | C12 |
| C14 | Cookies I: capture (`GetAllCookies`, domain filter, partition keys), change listener, echo guard | C7 |
| C15 | Cookies II: write (`CreateSanitizedCookie`, one-at-a-time delete, prefixes, content-settings skip, the size and count limits of 7.1) and the **C++ encoding of cookie bytes** (plain or `$b64`) with a non-UTF-8 test | C14, S3 |
| C16 | DBSC map from `GetDeviceBoundSessionManager`, exclude policy, per-site status | C14 |
| C17 | Storage page in production form from spike 2: export and import scripts, caps, skipped counts, lone-surrogate test | C6, S2 |
| C18a | Apply I: `NavigationThrottle` gate and the exemptions by browser-side identity (storage page, parking navigation); a test that an ordinary tab on the same path is deferred | C15 |
| C18b | Apply II: `URLLoaderThrottle` for subresources, workers and redirects, the in-flight set and the drain | C18a |
| C19 | Apply III: in-use check (frames, shared workers, service workers), infobar, consent state (`none`/`updateNow`), parking page (8.4) | C18b |
| C20a | Apply IV: snapshot, marker, stop and close, crash recovery | C19, C17 |
| C20b | Apply V: write, verify (excluding reported skips), late-writer check, rollback | C20a |
| C21 | Apply VI: browser tests: iframes, shared worker, cross-site subresources, late writer, hostile bundle, "Update" without a loop, the storage page not blocked by its own gate | C20b |
| C22 | Direct route I: WebRTC data-channel transport in the engine host, framing, chunking, liveness on any chunk | C3, C12 |
| C23 | Direct route II: relay fallback, daily channel id and token derivation, reconnect and backoff | C22, V9 |
| C24 | Capture triggers and rate limits (8.5), flush before handover (8.6), the "looks signed in" candidate list | C16, C17 |
| C25a | Signed-in integration I: observer on `CloudAccountService`, server client with M signatures | C23, V10 |
| C25b | Signed-in integration II: route choice per pair, outbox draining per transport | C25a |
| C26 | Signed-in integration III: join and approve plumbing, sign-out dialog, taint acknowledgement | C25b, S15 |
| C27 | Removal plumbing: freeze behaviour in the browser, notices, overlap and void states, Start over (signed Leave, pause, checklist data), Leave | C25b, S8b |
| U1 | Settings: master switch, site picker, status rows | C8 |
| U2 | Settings: devices list, "Recent changes" and Undo | U1 |
| U3 | Settings: alternates, conflict UI, DBSC rows, pause states, size and clock notices | U2, S10 |
| U4 | Pairing dialogs I: show a code, **the picker on A**, the words screen on B (6.3, 6.7) | C12, S14 |
| U5 | Pairing dialogs II: offer and joining screen, leave-and-join, all warning texts of 6.7 | U4, S15 |
| U6a | Approval prompt and two-words screen | U5 |
| U6b | Removal notices; the **Remove screen of 5.4.1** (which of these are yours, no preselection, "who could cancel" line, nobody-else warning with Start over) and the frozen-so-Remove-is-closed screen; Start over with its checklist and the old-group notice; the Cancel button hidden for a target unless it is the last resort; texts of 6.7 | U6a, C27, S7b |
| U7 | Onboarding sentence, Linux-without-keyring gating text, excluded-category confirmations | U1, C9 |
| U8 | QR display (the scanner is optional and not counted) | U5 |
| K1 | Worker `login-sync` module: keys in the state directory, enrolment endpoint, key pin and fingerprint, browser-version and CDP-method probe (13) | S5 |
| K2 | Worker channel: grants, wraps, versions and receipts through a local device; outbox; "last updated" display | K1, C25b |
| K3 | CDP apply I: `applyLock` in `chromium-runtime.ts`, target enumeration, park and unpark, agent pause and resume (8.7) | K1 |
| K4a | CDP apply II: snapshot, marker, storage page through `Fetch.fulfillRequest` | K3, C5 |
| K4b | CDP apply III: write (`Network.setCookie`, one at a time), verify, rollback, the `$b64` and U+FFFD skips of 7.1 | K4a |
| K5 | DBSC controls for the sandbox (`--disable-features=DeviceBoundSessions`, CDP events, header fallback), write-flag enforcement, revoke and clear | K4b |
| K6 | Move-tab hook (flush, push head, wait for `applied`, open the tab) and sessionStorage for moves | K4b, C24 |
| K7 | Cloud test matrix: an older Chrome major, a browser without the DBSC events, a running service worker, an agent task open | K5 |
| D1 | Privacy page text, retention and backup wording, excluded-sites defaults (15) | U7 |
| D2 | End-to-end test with two real installs and a throwaway Postgres (all four "done when" lines) | C26, K6, U6b |
| D3 | Manual run sheet, release checklist, check that no analytics event or property was added (15) | D1, D2 |
| X1 | Prepare the **outside cryptography review package**: protocol text of 5 and 6, the CPace usage, test vectors, threat model, questions for the reviewer | S15, C13 |
| X2 | **Outside cryptography review** (not agent work; calendar time of a few weeks; **cost not known, quotes needed**: OPEN QUESTION 22) | X1 |
| X3a | Fix the outside review's findings, first day (reserve: the real number of days depends on the findings) | X2 |
| X3b | Fix the review's findings, second day (reserve) | X3a |
| X3c | Fix the review's findings, third day (reserve), and re-run the vectors with the reviewer | X3b |

**Count (6th pass: the largest steps were split again, so each has one deliverable and one test
file).** S 19 + M 9 + V 12 + C 30 + U 9 + K 8 + D 3 = **90 one-day steps**, plus X1 (one day) and
X3a to X3c (a reserve of three days for the review's findings; their real number is unknowable
until the findings exist) = **94 agent-days**. **X2, the outside review, is calendar time and
money, not agent time.** Adding about 20 percent for integration and rework gives roughly **113
agent-days**; the optional QR scanner (not in the table) would add about two. The two spikes (C1 to C6) come first and decide whether the C-lane after them is as written.
**Fallbacks (not counted):** F1 if Spike 1 fails: evaluate iroh behind the same transport
interface (a vendored Rust dependency graph; one day to measure the build cost, one to prototype
the transport, one for the go / no-go); F2 if Spike 2's page route fails: the browser-side route
(`BindStorageArea`, `BindIndexedDB`), three days; F3 if CPace is unusable: SPAKE2 behind the same
wrapper, one day.

**Calendar.** With three parallel lanes (S, M and V about 40 days; C and K about 38 days; U, D
and the integration steps about 12 days, partly waiting on the other two) a realistic calendar is
**9 to 11 weeks of agent work**, plus the outside review (its start can overlap U and D, but the
release cannot happen before X3c). Opus review is a serial bottleneck: reviewing about four steps
a day is a plausible limit, so the lanes will not run at full parallelism.

**The "looks signed in" list in step C24.** Cookies do not say whether the person is signed
in. The picker offers candidates from the cookies of this profile: registrable domains with
at least one unexpired `HttpOnly` cookie, or a cookie whose name matches the auth-like
pattern of 9.4, ordered by last access time, with everything else under "Other sites
with cookies", plus a field to type a site. It is labelled "may be wrong", runs only in the
browser process, and shares nothing until a tick.

---

## 18. Deliberately NOT included

- Recovery of logins after losing every device; any server-held key or escrow.
- Syncing saved passwords, passkeys, autofill (Chromium sync does passwords).
- Copying DBSC sessions or keys; any attempt to defeat device binding.
- Cache Storage, service workers, OPFS, sessionStorage in background sharing.
- Third-party-partitioned storage of embeds.
- Copying Chromium backing-store files (LevelDB/SQLite) between devices.
- Real-time push from the server (polling only, like the existing sync).
- Two accounts sharing one vault; sharing with other people; team vaults.
- Windows support: left out of v1 on purpose (code paths are portable but untested),
  **although DBSC and app-bound encryption matter most on Windows**; a Windows build needs
  the DBSC default, the OS unlock prompts and cookie handling tested there (OPEN QUESTION 12).
- iOS/Android.
- Erasing data already sent to a device; remote wipe.
- Per-cookie conflict merging.
- Merging two groups that both have shared sites (the person leaves, joins and ticks again, 6.6).
- Carrying a sign-out from one device to the others automatically (9.4).
- Knowing which cookie is "the login" (only the heuristic of 9.4 and the picker's guess).
- A QR *scanner* (a QR display is step U8; the scanner is optional and not in the table of 17).
- Hiding the *number* of shared sites from the server.
- Any new analytics event or property (15).
- **[5th pass]** Early confirmation of a removal by a second device (5.4: it was the hole), and any way for software to tell an honest device from a stolen unlocked one.
- **[5th pass]** Server access for the cloud device, in any form (10.2); and a passphrase or hardware key for the device keys on Linux without a keyring (OPEN QUESTION 21 proposes only to refuse the feature there).
- **[5th pass]** Applying a version in the cloud with the same guarantees as on a local device (8.7 says what is weaker).
- Hybrid post-quantum key wrapping (WebCrypto in 160 has the algorithms; v1 does not use them).
- **[7th pass]** A counter-removal by a device that is already frozen (it would let two devices freeze each other without end, 5.4.2 rule 5); a "remove everything it added" default (5.4.1, question 26); Start over pulling the other devices out of the old group on its own (each device must leave itself, 5.4.3: a device that could be pulled out by one signed message could be pulled out by a thief's message).

---

## 19. OPEN QUESTIONS (only the owner can decide)

1. **Legal and licence.**
   - (a) Is it acceptable to store *encrypted* copies of session cookies on our servers, for our privacy policy and for GDPR-type rules (we are then holding personal data we cannot read)? Needs a lawyer.
   - (b) Some sites' terms forbid sharing credentials or automating sessions. Moving your own session between your own devices is usually fine; moving it into a *cloud computer used by an agent* is the riskier use. Do we show a warning at the cloud switch?
   - (c) Encryption export rules for shipping strong crypto in a product (usually covered by open-source/mass-market exceptions, but someone should confirm).
   - (d) Executor Browse is MIT: OK to read it for ideas as I did? We copy no code; if any file is ever copied the NOTICE must name it.
2. **Storage and relay costs.** Server rows are 3 versions per site, up to 8 MiB each; typical sites are far smaller, but IndexedDB-heavy apps are not. Proposed limits are 64 MiB per vault and 256 MiB per account (section 10.3). Also function invocations from polling and the HTTPS relay on Vercel, and whether we pay for our own STUN/TURN. What monthly ceiling do you accept?
3. **Which sites are excluded by default.** My proposal: banking and payments, tax and government, health, insurance, crypto exchanges and wallets, password managers, and the identity providers of Google, Apple and Microsoft. They show as "Not shared by default" and need an extra confirmation, plus an "I understand this lets another device act as me" checkbox. Should some be **blocked entirely** (no override)? Should we ship the list as a built-in or as a server-updated list (the second contacts our servers)?
4. **STUN server.** Cloudflare's public STUN (free status not confirmed on their page), our own small STUN, or none (relay always).
5. **Session cookies** (D6, restated in the 5th pass). In Chromium 160 session cookies are always saved to disk, and are read back at the next start only after a crash or when the startup setting is "Continue where you left off" (8.2). So a shared session cookie behaves on the receiving device exactly as it does on the sending one. Proposed: **keep it a session cookie** (faithful to the site), with an optional per-site "Keep this sign-in after the browser restarts" (persistent, 14 days). The alternative is persistent by default, which makes sharing look sturdier but lengthens every login beyond what its site chose. Which?
6. **Should the cloud be allowed to write back** to a shared site (for agent sign-ins)? Default off.
7. **Default for "keep on servers"** when signing in with sharing already on: Yes (my default) or ask without a preselected answer.
8. **Optional recovery code** (a code you print and keep): deliberately left out. Confirm it stays out.
9. **Relay now or TURN later**: ship with the HTTPS mailbox relay, or require a TURN server before release. (See also question 13: the HTTPS relay stores ciphertext briefly.)
10. **Analytics**: confirm no events, and that login-sharing failures do not use `app_error` / `SYNC_FAILED`.
11. **Word list licence** [3rd pass]: confirm the EFF short list may be used (its page states only "Copyright (CC BY)") with attribution, or approve that we write our own 1296-word list.
12. **Windows.** Out of v1 by default (section 18). DBSC and app-bound cookie encryption matter most there. Include Windows in the first release (more testing, the DBSC and unlock checks on Windows), or leave it out and say so on the site?
13. **"Nothing stored" versus the relay.** You decided that, signed out, "nothing is stored". The HTTPS relay holds encrypted frames in Postgres for up to 60 seconds, the pairing mailbox for up to 15 minutes, plus a short-lived row per code. Do you accept that as meeting your decision, stated in plain words on the privacy page? If not: a small always-on relay that keeps frames in memory only (needs a VM and a monthly cost), or a TURN server, before release.
14. **Device-bound (DBSC) sites.** Proposed: **excluded entirely** by default, because copying only the unbound part can look like cookie theft and the site may end the session on the original device too. Alternative: share without the bound cookies and let the other device ask to sign in (risk: the same). Which? Unknown which real sites would be affected; none identified.
15. **Retention.** Proposals: inactive vaults deleted after 180 days; revoked-device rows kept 90 days; deleted data stays recoverable in Neon's history for the window of our plan (per its docs read on 2026-12-19: Free 6 hours, Launch 1 day up to 7, Scale 1 day up to 30; which plan we use and the window we set are not verified). Which numbers do you accept, and may the privacy page promise "gone from backups within N days"?
16. **Trust on first use of the cloud device's key.** We operate the cloud computer, so we can substitute that key and read what is granted to the cloud. Accept (same exposure as the cloud computer itself) or require something stronger?
17. **Roster rules (5.4, changed in the 5th, 6th and 7th passes).** Removing a device freezes it at once (nothing new is sent to or taken from it, the server stops answering it) and takes effect after 24 hours; **there is no way to make it sooner**; a new device is on probation for 24 hours (it cannot approve devices, propose removals or cancel them); **a device being removed can cancel only when no other trusted device could** (not being removed, not the one you press Remove on, in the group for more than a day), and **the Remove screen tells you which case you are in before it sends**. So with three or more devices, at least one of which (besides the one you press Remove on) is not being removed and is more than a day old, a thief holding the lost one cannot undo your Remove, **whichever of your devices created the group or added the others** (the 6th pass promised this but broke it for exactly that setup, through a rule that a device added by the proposer cannot cancel; that rule is gone). The Remove screen asks which devices the lost one added are yours (Q26); several removals can overlap and none changes another (5.4.2); OS unlock on Mac and Windows (nothing on Linux); "Start over" as the unilateral escape (5.4.3). Too strict, too weak, or right? Is 24 hours the right length (shorter means a thief has less time to cancel but an owner who is away has less time to notice a hostile removal)?
18. **QR scanning in v1?** It needs a camera page and a bundled decoder (about 2 agent-days, not in the table of 17) and is awkward laptop to laptop. Proposed: typed code plus a QR display only; scanner later.
19. **Sign-outs do not spread, and sites get paused (9.4).** Confirm that signing out on one device does not sign out the others automatically, and that a site is paused after two signed-out events in 24 hours.
20. **First arrival asks (8.4).** Confirm one tap per site for each new sending device is acceptable friction in exchange for no silent session fixation.
21. **Linux without a keyring (new, 5th pass).** On such a machine Chromium seals secrets with a fixed key ("peanuts"), so the vault key, the device keys and the install token are readable by anyone who can read the profile folder, and there is no computer-password prompt to protect approvals. The cookies on that disk are protected no better, but the feature would add the other devices' sign-ins (through the server copy) and the pairing keys. Options: (a) **do not offer the feature there** (my recommendation for the first release); (b) offer it with a prominent warning; (c) later, add a passphrase of the person's own that wraps the device keys (not designed). Which? (The cloud sandbox is a separate case, 13.)
22. **Outside cryptography review (new, 5th pass).** The pairing uses CPace, which is still an Internet-Draft, through a BoringSSL interface that may change, plus our own key hierarchy, roster rules and envelope format. I recommend an independent review of sections 5 and 6 and the test vectors **before the first public release** (steps X1 to X3 in 17), and I recommend making release depend on it. I do not know what it costs or how long a reviewer would take; typical quotes for a small protocol of this kind need to be obtained (two, from different firms or independent reviewers) before you decide. Do you want it required, do you have a budget ceiling, and are you willing to release to a small closed group first if the review is late?
23. **Two devices and a lost one (5th pass; restated in the 7th).** With two devices, when your other devices are all less than 24 hours old, or when you remove all your other devices too, a thief holding the lost one can cancel your "Remove", because it is the only device that could (the last-resort rule of 5.4). With another device (besides the one you press Remove on) that is not being removed and is more than a day old it cannot, **whoever created the group or added whom**, and the Remove screen says which case you are in before you press it. The 24-hour delay is not a protection in the first case; what protects you is "Start over", which nobody can cancel, but it costs a re-pair of your other devices (each must Leave, 5.4.3) and makes the old group a dead end. I also made a choice (D26): **a Remove the thief cannot undo ranks above stopping a thief from blocking your own cancel**; the price is that a thief who asks first and keeps a device it did not name can freeze all your devices until you press Start over (5.4.2, 5.4.3). I made Remove freeze the target at once, and put Start over first in the summary for two-device owners. Is that the right balance, or do you want Remove to be disabled for two-device groups (only Start over), or a different rule (for example, a recovery code, which you ruled out)?
24. **The cloud Space is stock Google Chrome, not our Chromium (new, 6th pass).** So on the cloud computer: no request gate or forced close of storage (a weaker apply, 8.7, that pauses a running agent task and asks from one of your devices); no promise about its Chrome version or its field trials (a minimum version is checked at enrolment, 7.2, and device-bound sessions are switched off by a start-up flag whose effect in the installed version is unverified, 13); non-UTF-8 cookie bytes cannot be written there (7.1). Options: (a) **accept this** (my assumption); (b) later run our own Chromium build in the cloud so one code path serves both (a large piece of work, not designed here, and a cost for the cloud image); (c) do not offer "Also let my Cloud Space use this sign-in" until (b). Which?
25. **Where the worker lives when no device of yours is on (new, 6th pass).** The cloud computer gets its sign-ins only through one of your devices (it never talks to our server, 13). So a cloud computer used by an agent while all your devices are off keeps what it last received, which can be stale or expired. Accept, or allow the signed-in cloud route to reach it through our server (it would then hold a key for the server route, which widens what a hacked sandbox can do, 4)?
26. **When the lost device added your other devices (new, 7th pass).** If the lost laptop created the group and added your phone and second laptop, Remove has to know which of those are yours, because a device the thief added through the lost one looks the same as yours. I made the screen ask for every device, one answer each, nothing pre-selected, "not sure" counts as "remove", and the device in your hand is never in the list (5.4.1). The alternatives: (a) default to **removing** everything the lost device added except the one in your hand (fewer questions; a non-expert who accepts the default freezes and after 24 hours removes their own other devices, which costs a re-pair of each); (b) default to **keeping** them (a stranger device the thief added stays, can cancel your Remove and keeps receiving your sign-ins). Is the forced question acceptable friction for a rare event?

---

## 20. What I could not verify

- That our built browser runs `RTCPeerConnection` in an internal page and connects two real devices (WebRTC is in the tree; nothing was run).
- That a hidden `WebContents` answered with a synthetic document gives a real storage key for IndexedDB and localStorage with no site script running; that `Fetch.fulfillRequest` or `WillCreateURLLoaderFactory` is enough for navigation to a *https* origin without certificate or HSTS trouble.
- That `GetAllCookies()` returns partitioned cookies with their keys in every case, and that `CanonicalCookie::CreateSanitizedCookie` accepts every cookie we read back (the trailing parameters were read in the header, not compiled; no `FromStorage` call site is needed, 8.2).
- [3rd pass] CPace (`CPACE_*`) versus SPAKE2 in BoringSSL: both exist in the tree, neither was run; CPace is still an Internet-Draft. Whether an empty `MAC_TEAM_IDENTIFIER_STRING` in our Mac builds is safe for the DBSC key provider. How the mDNS switch works in practice (section 11.1). The EFF word list licence.
- Fallback only: BoringSSL `SPAKE2_*` details for our use (role names, key confirmation, whether the symmetric password mode is appropriate versus a PAKE with a stronger proof); an independent crypto review is advised before release.
- That DBSC `AddEventObserver` displays carry every bound cookie name for sessions created *before* the observer attached (the docs say it replays existing sessions; not run). No real DBSC site was exercised, and Linux/cloud has DBSC off by default.
- boat.dev: whether it terminates TLS (assumed yes), and how the sandbox disk is protected.
- Vercel limits for long polls and the cost of the polling plan; the 4.5 MB body limit is from the account-sync notes.
- Cloudflare STUN terms; the iroh figures come from crates.io and GitHub APIs on the day, and the iroh relay docs page was not fetchable.
- Executor Browse was read, never built or run; its claims about itself are from its README, design docs and source comments.
- Windows behaviour, including whether app-bound encryption is active in our branded builds.
- That the Move-to-Cloud flow works end to end in production today (the account-sync notes recorded `MOVE_UNAVAILABLE`).
- Phase 6 analytics is uncommitted work in the tree; its list may change before this is built.
- **[5th pass] Read in the 160 source and trusted for this pass, not run:** `ProfileImpl::ShouldPersistSessionCookies()` returns true and `ShouldRestoreOldSessionCookies()` is true after a crash or with "Continue where you left off" (`profile_impl.cc:1296-1311`), passed as `restore_old_session_cookies` for the main partition only (`profile_network_context_service.cc:1450-1453`); cookie limits (`parsed_cookie.h:27-30`, `cookie_monster.cc:224`); the experimental `Network.deviceBoundSessionsAdded`, `deviceBoundSessionEventOccurred`, `enableDeviceBoundSessions` CDP items (`Network.pdl:2199-2224`); `Encryptor::provider_for_encryption()` (`encryptor.h:173`).
- **[5th pass] Not verified:** whether a cookie whose bytes are not UTF-8 really comes back unchanged from `GetAllCookies` (read: Mojo does not validate a C++ `std::string`, 7.1; not run; spike C5 measures it), and what the stock Chrome's `Storage.getCookies` returns for one; that `--disable-features=DeviceBoundSessions` has the same name and effect in the stock Chrome major installed in the sandbox; which CDP methods the installed Chrome supports (`Network.deviceBoundSessions*`, `ServiceWorker.stopAllWorkers`); whether `String.prototype.isWellFormed` exists in the floor major (it exists from Chrome 111; the code falls back to a loop); that a request header such as `X-Channel-Token` is absent from hosting-platform logs by default (path and query are logged by many platforms, headers usually are not; not checked for ours); that `provider_for_encryption()` tag `v10` identifies the fixed-key provider on every Linux configuration; the per-origin localStorage quota figure; how the sandbox's browser reacts when its tabs are parked and unparked mid-agent-task; that the server's `423` for a frozen device is respected by every client path (a test, V7, covers it).
- **[6th pass] Read in the 160 source, not run:** `kDisallowNonAsciiCookies` is disabled by default (`net/base/features.cc:513`); `StringTraits<std::string>::GetUTF8` returns the bytes unchanged (`string_traits_stl.h:16`); per-partition cookie limits (`cookie_monster.cc:231-232`); the localStorage area quota of 10 MiB (`dom_storage_constants.h:14`). **Not verified:** that the stock Chrome in the sandbox enforces the same cookie limits and the same quota (Chrome has used 4096 and 180 for years; not checked for the installed major); that the server can compute "no non-target eligible device exists" identically to the devices when rosters are momentarily different (the rule uses the roster version named in the request; a mismatch makes the request fail with `409` and retry, tested in V7); that a joiner stuck in `approved_for_pairing` can do nothing else (a test, V7).
- **[7th pass] Not verified:** the target function of 5.4.1, the liveness rule and the crossed-removal rule of 5.4.2 were reasoned on paper and are not model-checked (the simulator of 16.2 is where they are tested, over every add-tree shape of 3 to 6 devices; a counter-example there changes the rule); whether a person can tell their own devices from a stranger's by name, kind and date (the screen depends on it, 5.4.1; question 26); that the server and the devices compute "who could cancel" identically when rosters differ for a moment (the rule uses the roster version named in the request, a mismatch is `409`; test V7); that the `startedOver` proof of 10.2 is enough to stop a frozen device from deleting a vault for any purpose other than its own Start over (a thief can still use it, which is accepted, 5.4.3); whether a pause of sharing triggered by a signed Leave (5.4.3) annoys more than it protects.
- I did not run any existing test suites; all file and line references were read, not executed.
- [4th pass] Whether a `URLLoaderThrottle` created through `CreateURLLoaderThrottles` sees every request that can set cookies for the site (service-worker-initiated fetches, WebSockets, keep-alive requests, network-service-internal fetches); the in-flight drain and the verify step are the backstop, not a proof. Whether `WebContents::ForEachRenderFrameHost`, `SharedWorkerService::EnumerateSharedWorkers` and `ServiceWorkerContext::GetRunningServiceWorkerInfos` together find every user of the cookie jar. The names exist in the 160 headers; none was run.
- [4th pass] Whether unpartitioned third-party cookies are still allowed by default in 160 (stated by a reviewer, not re-verified; the design does not depend on it).
- [4th pass] Whether `components/device_reauth` (`DeviceAuthenticator`, used for showing saved passwords) can be called from our Settings handler on Mac and Windows with a custom reason string; that Linux has no equivalent was assumed from the directory listing (`mac`, `win`, `android`, `chromeos` only).
- [4th pass] Whether the hosting platform gives a country for a request (used only to show the approver a rough place), and whether Vercel passes `wait=20` long polls and 256 KiB bodies at acceptable cost.
- [4th pass] Which Neon plan and history window we actually use; Vercel log retention.
- [4th pass] How real sites react to a copied session: rotation with reuse detection, address or fingerprint binding, DBSC theft handling. The rules in 9.4 and 14 are reasoning, not measurement; the manual test matrix in 16.3 is where this is learned.
- [4th pass] That the heuristics (signed-out-looking, "looks signed in") have acceptable false-alarm and miss rates; they are chosen to be cheap to be wrong about, not measured.
- [4th pass] No QR decoder library was chosen or its licence checked; BarcodeDetector exists only for macOS and Windows in this tree.

---

## 21. How this document changed (review rounds)

The text below is kept so the owner can see what each review round changed. Section numbers
refer to the current document.

Second pass (2026-12-19, independent reviewer): the Chromium 160 file references
were re-checked against `/data/chromium-160/src` and the Executor Browse facts
against its repository. Corrections and additions are marked **[2nd pass]** in
the text; [3rd pass] A third check (see `INDEPENDENT-CHECK.md`) corrected the cloud-device description (stock Chrome), the cookie write API, the pairing primitive (CPace preferred) and added DBSC and mDNS details. The list of changes, extra findings and the full Executor Browse
fact sheet with links are in `REVIEW-NOTES.md` next to this file.

**[4th pass] Fixes after an owner-side review.** What changed and where: the pairing
odds and what the verification words really prove (6.3, 6.4, section 4 code-leak row);
phishing and "support" scams, with exact warning texts (4.1, 6.5, 6.7); what happens to
the joining device's own vault (6.6); who may change the roster, holds, a second
device, re-authentication, "remove it and everything it added", "Start over" (5.4,
12.3); cloud write-back enforced by a signed per-site flag and cloud grants re-issued
after a key rotation (5.5, 13); injection and session fixation (4.2, 8.4); sites that
rotate tokens or log everything out, and a rule that a signed-out state never spreads on
its own (9.4); the broken taint escape hatch (12.5); one conflict rule instead of two,
and an honest "no loss" invariant (9.1, 16.2); a clock-skew bound (9.1); apply races:
request gate, iframes, shared workers, cross-site subresources (8.4); one set of size
limits (7.1, 10.3, 11.3); what the server and relay can see, with padding and daily
channel ids (4, 6.3, 10.1, 11.5); backups in the deletion promise (10.4); the brief
relay storage put to the owner (D12, open question 13); QR scanning and the "looks
signed in" list (6.2, step C24 in 17); a realistic work breakdown (17); DBSC
theft-detection risk and default (14); more open questions (19).

**[5th pass] Fixes after a second owner-side review** (the 5th pass; the summary in section 1 was
cut back to one page and the long version moved to 1.2): the verification words are shown only
on the joining device and the other device only *picks* (6.3, 6.4, 6.7); a learned code is
separated from a guessed one, with an honest residual risk (4, 6.4); `offer` is sent only after
the word pick (6.3); no early confirmation of removals, devices on probation or added by the
proposer cannot cancel (the "added by the proposer" part was removed in the 7th pass), targets are frozen at once, and I10 is stated against a thief with two
devices (5.4, 10.2, 12.3, 16.2); peer-channel and relay "proof of knowledge" replaced by what the
server can really check (6.3, 10.1, 11.3); per-role and per-writer rules for every server route,
and the cloud device gets no server access (10.2, 13); the cloud sandbox is stock Chrome, so its
own apply procedure, its version rule and its DBSC rule are written out (7.2, 8.7, 13, 14);
session cookies re-based on `ShouldRestoreOldSessionCookies()` (8.2, D6, question 5); the apply
transaction exempts its own page and no longer loops on "Update" (8.4); lone surrogates and cookie
size limits in the data format (7.1, 8.2, 8.3); a work breakdown in steps of about one day,
including the outside crypto review (17); three new open questions (19).

**[6th pass] Fixes after a third owner-side review (a hostile check of the 5th pass).** The
summary was cut to one page and a "Decisions I made for you" section added near the top (1,
1.1); the change history moved here from the top of the file. Each reviewer finding was
re-checked against the text and the Chromium 160 source rather than assumed fixed: the
verification-word direction and the "1 in 512" figure (6.3, 6.4, 6.7); the learned-code case
(4, 6.4); `offer` only after the pick (6.3); roster governance against a thief with devices of its
own (5.4), where a hole was found and closed: **a target of a removal could cancel its own
removal, which would let a thief holding the lost device undo the owner's Remove with three or
more devices; a target may now cancel only when no other eligible device exists** (5.4, 10.2,
12.3, 16.2; **the promise this was meant to give was still false for a group in which one device had added all the others, and was corrected in the 7th pass**); freeze of a pending-removal target (5.4, 10.2); relay capability check (6.3, 11.3);
per-route authorization (10.2), where a second hole was found and closed: **a joiner marked
"approved" on the server before its person had picked the words could upload junk versions that
win the compare-and-set and block honest uploads; a joiner now becomes a vault member on the
server only when the roster that contains it is accepted** (6.5, 10.1, 10.2); the cloud as stock
Chrome (8.7, 13, 14); session cookies (8.2); the apply transaction's exemptions (8.4); surrogate
pairs and cookie limits (7.1), where the earlier claim that Mojo validates UTF-8 for cookie
strings was **wrong** (Mojo does not validate `std::string`, and Chromium 160 allows non-ASCII
cookie bytes by default; `net/base/features.cc:513`, `mojo/public/cpp/bindings/string_traits_stl.h:16`),
so the rule is now to encode non-UTF-8 cookie bytes in C++ before they reach a page, and to skip
and count what a CDP hop cannot carry; the 180-cookie limit that would have made the apply
verify fail and roll back (7.1); steps of one day (17); open questions 21 to 25 (19).

**[7th pass] Fixes after a fourth owner-side review (lost-device rules).** Each finding was
re-checked against the text, and the main one was confirmed: the 6th-pass rule "a device added by
the proposer cannot cancel" (5.4) emptied the set of devices that could cancel in the commonest
setup (one laptop created the group and added all the others), so the last resort let the thief
cancel, and the promise "with three or more devices a thief holding the lost one cannot undo your
Remove" (summary, 1.1 item 3, 1.2, the stolen-device row of section 4, I10(d2), open questions 17
and 23) was false. **What changed:** (1) the "added by the proposer" bar is removed and the
promise restated against a rule the software can check (5.4); the Remove screen computes "who
could cancel" before it sends and says so (5.4.1, 6.7); the cost of removing the bar (a thief
that asks first and keeps an unnamed device blocks your devices' cancel; they Start over) is
written down (5.4, D26). (2) A Remove names the lost device and only those devices it added that
the person says are not theirs; the proposer and what it added are never targets, so a non-expert
cannot freeze and remove their own devices by accepting a default (5.4.1, D26, question 26).
(3) Overlapping removals now follow one rule set: union, independent clocks and target lists,
withdrawal that changes nothing else, no shaping of the eligible set by a thief's freezes, frozen
devices cannot propose but may withdraw, void and crossed removals, no vault-wide cap (5.4.2, 10.1
to 10.3, 12.3, D25). (4) Start over is written as a procedure: a signed Leave, a checklist, a
pause in the other devices, and a delete of the old server copy that a frozen device may make as
its last step (5.4.3, 10.2, 12.3, 6.7, D27); the summary and 1.2 now say that every other device
must Leave. (5) The summary's "Losing a device" paragraph and 1.1 item 3 were corrected, and the
sections were renumbered 1, 1.1 (decisions), 1.2 (screens) so they read in order. I10, the unit
tests of 16.1 and the work breakdown (new step S7c, 90 steps) follow.
