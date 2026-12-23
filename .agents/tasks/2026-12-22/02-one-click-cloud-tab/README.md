# One-click "Move Tab to Cloud": Linux end-to-end check (WP7)

2026-12-22. The real Linux build, driven with real X11 mouse and key events, against
`tests/fixtures/local-cloud.ts` (the real launcher code and a real local worker). Everything ran in a
network namespace with no route out, so boat.dev and production could not be reached. Nothing was
deployed. Design: `DESIGN.md`. Pictures and a 107 s recording: `e2e/`.

The sites are local fixtures over plain `http`, hence "Not secure" in every picture.

## Seen working in the real browser

| Step | Picture |
|---|---|
| Move from the tab menu; the local page stays usable while the cloud starts (7 s start) | 01 to 04 |
| Click links, type in a field | 05 |
| Back, scroll, forward, reload | 06, 07 |
| Type an address: it stays in the cloud. Sign in on the cloud page | 08, 09 |
| A link that opens a new tab opens a cloud tab | 10 |
| Bring back from the chip, and from the tab menu | 11, 12, 17, 18 |
| Typed text: the question, Stay (text kept), Move anyway (text gone) | 13, 14, 16 |
| Cancel while starting: the tab and its text stay, no cloud page is left | 15 |
| Launcher unreachable: after 3 minutes "Try again" with the reason; the retry works | 19, 20 |
| Worker killed: "Reconnecting", then the same page again after about 85 s | 21, 22 |
| Quit and restart: the tab asks first, then continues | 23, 24 |

`journey.mp4` covers pictures 01 to 18. Pictures 17 and 18 are frames from it. Also seen, without a kept
picture: double-click, copy and paste within a cloud page, middle click, zoom, the download message, and
a cloud tab hidden for 33 s and shown again.

## Defects found and fixed

1. **No cloud page was ever closed.** The browser sent `pages.close`; the worker's command is `page.close`
   and it answered 400. Every cancelled, closed or brought-back tab left its page running. The fake server
   in the browser tests had the same wrong name; it now refuses unknown commands as the worker does.
   Closing also no longer wakes a sleeping sandbox: the page is closed at the next connection.
2. **Scrolling did nothing after a click on Back or Forward**, until the page was clicked. Scrolling and
   hovering no longer need the focus.
3. **A lost worker looked alive.** The last picture stayed with no message for up to 3 minutes. It now says
   "Reconnecting to the cloud…", and input made meanwhile is dropped instead of being held for later.
4. **Blurred picture after a worker restart:** the tab size was not sent again.
5. **A restarted browser showed the previous page's address**, so "Open on This Computer" would have
   opened the wrong page.
6. **"Not secure" was missing** on an `http` tab opened by a cloud page, until the next change.
7. Test tool: `local-cloud.ts` never restarted a worker killed by a signal.

New browser tests: `ScrollsWithoutTheFocus`, `ClosingATabDoesNotWakeTheSandbox`, `SaysThatItIsReconnecting`,
`AnOpenedHttpTabIsNotSecure`; `ComesBackAskingFirst` now also checks the address.

## Tests

- Sidebar, cloud, tab menu, tab strip, address bar and page action suites, once, 4 at a time on one display:
  1316 run, 1305 passed, 11 did not (9 failed, 2 crashed). Those 11 passed 3 of 3 when run one at a time, so
  running in parallel is the likely cause: one crash was a fixed test port already in use, the other a
  timeout while waiting for a window. The 9 failures were not each traced.
- `CloudTabLocalCloudTest` against the real local worker: 2 of 2. It skips itself in the run above.
- `tests/integration/local-cloud.test.ts`: passes. `tsc`: clean. Full `bun test` was not run.
- Export and `check`: OK, fingerprint `b1ec61a7efe913071e8747c66aed0c174684db7dde677b7118f0019aab7234fd`.

## Not verified

- macOS and Windows: not built. Cmd keys, Retina, trackpad and input methods are untested.
- A real boat.dev sandbox: start times, picture speed and network delay. Key-to-picture time was not measured.
- `https` sites, real websites, dark mode, and the 10-minute idle pause in the real browser.
- An agent holding control, an account switch, the Labs switch, and the 24 h lease: browser tests at most.
- The local network permission prompt was turned off (`LocalNetworkAccessChecks`), as the worker is on loopback.

## Known, not changed

- An unreachable launcher takes the full 3 minutes to report, as designed. The chip says "Starting cloud…" all
  that time and can be clicked to cancel. This feels long.
- A killed worker is only restarted 90 s after its last start (`WORKER_RESTART_AFTER_MS` in the launcher).
- The chip can stay slightly darker after it was clicked.
- The journey was driven by throwaway scripts. `tests/integration/cloud-tab-e2e.ts` from the design does not exist.
