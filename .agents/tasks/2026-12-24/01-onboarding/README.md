# First-run onboarding

`mockup.dc.html` is the clickable mockup the owner approved on 2026-12-24 ("This looks perfect"). It is a
Design-canvas component: read its markup for layout and copy, and its script for behaviour. It is not
runtime code. Design and results are recorded next to it.

## Launch it on a fresh profile

```
/data/chromium-160/src/out/Release/CloudChromium --user-data-dir="$(mktemp -d)"
```

Add `--no-sandbox` when running as root. `--no-first-run` and `--force-first-run` both keep the window away.
Remote-debugging and automation switches hide only the statistics question.

## Own window, 2026-12-24

The review below ran with the page in a browser tab. The owner said that did not feel like onboarding, so it now
shows in a window of its own with no browser controls (`ui/views/cloud_chrome/onboarding_window.cc`), where
DESIGN.md still says "an ordinary tab".

- 1280x800, fixed, smaller on smaller screens. On a first run the browser opens after "Start browsing" or after
  the window is closed. Quitting instead brings it back at its step on the next start, at most three times.
- Sign-in and other links open in a small browser window. Spaces made during onboarding stay hidden until it closes.
- "Show the welcome guide" in `chrome://settings/labs` opens the same window.
- `--no-first-run`, `--force-first-run`, `--app`, `--app-id`, `--headless` and `--cloudchromium-first-run-url` keep it away.

Checked on a private headless Sway (1920x1080 and 1366x768). Not run: macOS, a real sign-in, the file dialog and a
default-browser change from this window.

## Review, 2026-12-24

The built Linux browser was driven with real mouse clicks and keys on fresh profiles in a private X display,
without access to our services. Pictures are in `screenshots/`: `01` to `26` have a 1280x809 page, `small-*`
the default first window (1050x880).

### Fixed

- Chromium's own first-run screen, with the default browser switched on beforehand, could come up first. It no longer does.
- With three Spaces made in one go, the first switch to the second one left it ignoring the keyboard. On X11 a window was not told that it lost activation when hidden (`0760-x11-hidden-window-activation.patch`).
- A double click could skip a step. It now moves one step; a triple click on Create makes one set of Spaces.
- Reloading or restarting went back to step 1. The page now returns to its step.
- Reloading during an import could import twice.
- The page could stay blank while the account was loading.
- A refused default-browser change went unreported.
- After a crash during creation, a new profile could be left without a record of its Space.
- After a restart another Space than the last one used could be in front.
- The preview was missing in the default window size. It is now under the step.
- The older "Welcome to Spaces" sidebar hint no longer appears next to the onboarding.
- The margin around the page was unpainted (black) in the Space layout.

### What each step does

| Step | Works in the real browser | Demonstration or not exercised |
| --- | --- | --- |
| Import | Firefox bookmarks and history; a bookmarks file through the file dialog | Passwords and form data were not checked. A default-browser change was refused in the test home and reported; a successful one was not seen |
| Spaces, Accounts | Real windows; "Its own sign-ins" makes one real profile; going back shows them as created | |
| Switch | Alt+S and the Spaces button work in the browser | The switching on the page is a labelled preview |
| Cloud | The switch turns Cloud browsing on at once; "Move tab to Cloud" is in the tab menu | The move on the page is a labelled preview. No real tab was moved |
| Sync | Offline, it says that sign-in did not start | Real sign-in and sync were not exercised, only tests with a fake service |
| Ready | Statistics: neither answer chosen beforehand, nothing stored until the click. "Share statistics" was clicked without a network; "No thanks" was not clicked | |

After a restart, Personal, Work and Study had their names, Work its own profile, the two pinned tabs were
pinned, the last used Space was in front, and the onboarding did not come up again after "Start browsing".

### Tests

246 browser tests ran on the final build: 241 passed, 5 did not.

- Four are Chromium's own first-run screen tests: `FirstRunServiceBrowserTest` `CloseProceeds`, `OpenFirstRunIfNeededCalledTwice`, `OpenFirstRunIfNeededOpensPicker`, and `FirstRunServicePolicyBrowserTest.OpenFirstRunIfNeeded/BrowserSignin_1`. Four in this group already failed before this review; the cause was not looked into.
- `CloudAccountBrowserTest.CancelSignInReportsFailure` is intermittent: it passed in the two earlier full runs and in 5 of 6 repeats. This review did not change the sign-in code.

No automated test covers the X11 keyboard fix; it was checked in the real browser.

### Remaining gaps

- The order of Spaces is not kept: Personal, Work, Study came back as Personal, Study, Work.
- The Spaces overview can show an old picture of a Space until it is refreshed.
- Chrome and Arc have no direct import on Linux; the page points to a bookmarks file.
- macOS, Windows and a Wayland session were not run.
