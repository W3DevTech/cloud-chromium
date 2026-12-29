---
name: test-linux-sway
description: Test the CloudChromium Linux build in a private Sway desktop on this machine, with a local test cloud, instead of waiting for a Mac build. Use when asked to test, check, QA or screenshot a change in the real browser on Linux or Wayland.
---

# Test the Linux build in Sway

`sway.sh` (next to this file) starts a private Sway on a virtual X display, the
browser inside it, a local test cloud (`tests/fixtures/local-cloud.ts`) and a
test page. Nothing appears on the desktop user's screen and nothing reaches
boat.dev. Run it as root on the build machine.

## 1. Build

Another session may be building the same checkout. If `pgrep -af 'autoninja|siso'`
shows a build, wait for it.

```sh
export PATH=/data/tools/depot_tools:$PATH
test "$(git -C deps/chromium rev-parse HEAD)" = "$(git rev-parse HEAD:deps/chromium)" &&
  (cd deps/chromium && autoninja -C out/Release chrome)
```

Then confirm the checkout matches the repository, from the repository root:

```sh
python3 scripts/chromium/source-layout.py check --pin
python3 scripts/chromium/source-layout.py export --fork deps/chromium --check
```

If it differs, say which changes are in the build but not in `main` (or the
reverse) when you report results.

## 2. Start, drive, stop

```sh
K=.claude/skills/test-linux-sway/sway.sh
$K up                       # fresh profile, cloud browsing already on
$K ui key ctrl+l type 'http://127.0.0.1:8765/' key Return w 3 shot start
$K status
$K down /some/directory     # keeps screenshots and the event log there
```

- The screen is 1440x900. `shot NAME` writes `/tmp/cc-sway/shots/NAME.png`;
  read the image before choosing where to click.
- `ui` chains actions: `c x y` click, `dbl`, `tri`, `r` right click, `cm` middle,
  `cc` Ctrl+click, `mv`, `drag x1 y1 x2 y2`, `wheel x y 5 3` (5 down, 4 up),
  `cwheel` (zoom), `type 'text'`, `key ctrl+t`, `w seconds`, `shot NAME`.
- `$K restart` restarts the browser and restores the session.
- What the test page saw is in `/run/cc-sway/events.log`, one JSON line per
  event. `"agent": "A"` and `"ua": true` mean the cloud browser, not the local one.
  Check the log as well as the picture.
- To move a tab: right-click it in the sidebar, then "Move tab to Cloud". Allow
  about 15 seconds.
- For a second run beside another one, give all three variables on **every**
  call. A call without them acts on the first run, and `down` would delete it:
  `CC_SWAY_NAME=cc-sway-2 CC_SWAY_DISPLAY=78 CC_SWAY_PAGE_PORT=8766 $K down`
- `up` forces cloud browsing on with a switch, so the Labs setting does nothing.
  To test that setting, start with `CC_SWAY_FOLLOW_PREFS=1 $K up` and turn cloud
  browsing on at `chrome://settings/labs`.
- Downloads go to `/tmp/cc-sway/downloads`.

Make the cloud misbehave:

```sh
$K cloud switches '{"unreachable":true}'   # then false
$K cloud switches '{"fail":{"status":502,"count":3}}'
$K cloud switches '{"drop":2}'             # or "busy":2, "slowMs":2000, "asleepMs":40000
$K cloud sleep                             # sandbox stops, as after idling
$K cloud kill-worker
```

## 3. What to check

Check what the change touched first. For a full pass:

- **Move:** move a tab, then bring it back; cancel by clicking "Starting cloud…";
  move with unsaved text (warning); move while the cloud is unreachable (the tab
  stays local; the error takes about 3 minutes).
- **In a cloud tab:** typing and shortcuts, double-click, drag-select, scroll,
  zoom, window resize, right-click, Ctrl+F.
- **Page features:** alert, confirm, prompt, `window.open`, `_blank` link, file
  chooser (`/tmp/cc-sway/files/upload.txt`), download, the page's copy button.
- **Navigation and tabs:** address bar, back, forward, reload, `chrome://` page,
  middle and Ctrl+click, close and Ctrl+Shift+T.
- **Clipboard:** paste local to cloud, including 70,000 characters; copy cloud to local.
- **Recovery:** restart with a tab in the cloud (also with a dialog open), sleep,
  kill the worker, 502s and dropped connections, 10 minutes idle.
- **Settings:** dark mode (Appearance, Mode), cloud browsing off with a tab in the
  cloud (`chrome://settings/labs`, needs `CC_SWAY_FOLLOW_PREFS=1`).
- **Browser:** command bar (Ctrl+T) by keyboard and mouse, and closing it; sidebar
  with many tabs in a short window.

Known failures on 2026-12-25 (re-check, and update this list when one is fixed):

- Cloud tabs: no drag-select (`chromium/overlay/chrome/browser/resources/cloud_tab/input.ts`
  sends no button on move), no file chooser, no right-click menu, Find shows 0/0, the page's copy
  button does not reach the local clipboard, dark mode is not passed on, a paste
  over about 64 KB is dropped.
- The command bar can leave its picture on screen after closing.
- Once, a cloud tab stayed blank after a restart with a dialog open.
- The Settings, Labs text names command bar rows that do not show when signed out.

## Traps

- Use `ui` (xdotool) for input. `wtype` cannot type into browser popups such as
  the command bar and looks like a broken keyboard.
- After Escape the command bar may still be drawn although it is closed. Test by
  typing, not by looking.
- The local cloud runs the worker browser as root without the Chromium sandbox.
  In a cloud tab, open only the test page or sites you trust.
- If an analytics prompt appears, choose "No thanks".
- Stop only what `up` started (`down` does that). Other `cloudchromium-*`
  services belong to someone else.

## Not covered

Sign-in and a real boat.dev sandbox (a shared test account is described in
`.agents/testing/README.md`), agent control, input methods for non-Latin text,
X11, and anything specific to macOS. Using a real sandbox may cost money: ask first.
