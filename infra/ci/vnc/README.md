# Linux VNC usability demo

Status: written and locally checked, NOT yet run on GitHub. See "What has and
has not been verified" below.

`.github/workflows/linux-vnc-demo.yml` runs the packaged Linux fork on
`ubuntu-24.04` inside a visible desktop (Xvfb plus openbox), records the screen,
drives it with real X input (xdotool), writes structured step events, and has a
separate analyzer job that decides pass or fail from the artifacts. An optional
`live` job exposes the same desktop over VNC on a Tailscale address only.

The workflow never builds Chromium. It reuses the `linux-fork-worker` artifact of
a previous "Mac and Linux fork acceptance" run.

## Running it

Dispatch (this is a manual step; nothing here dispatches it for you):

```sh
gh workflow run linux-vnc-demo.yml --ref <branch> \
  -f linux_build_run_id=<run id> -f tour=true -f live_session=false -f command_bar=false
```

Inputs:

| Input | Default | Meaning |
| --- | --- | --- |
| `linux_build_run_id` | empty | Run id of a successful Mac and Linux fork acceptance run whose `linux-fork-worker` artifact has not expired (7 days). Required: an empty value fails the first step with instructions, it never rebuilds. |
| `tour` | true | Run the scripted tour, recording, redaction and analysis. |
| `live_session` | false | Also run the `live` job (Tailscale-only VNC). |
| `session_minutes` | 30 | Live session length, clamped to 1..120. |
| `command_bar` | false | Pass `--enable-features=CloudChromeCommandBar` and run the command bar steps if the binary contains the feature. |

### Getting a `linux_build_run_id`

1. Dispatch "Mac and Linux fork acceptance" on `main` with `build_only=true`
   (and `linux_build_only=true` to skip the Mac build; both are inputs of that workflow).
2. Wait for its `linux` job to succeed.
3. Use that run's id (the number in its URL).

The first job step also prints a read-only list of recent unexpired
`linux-fork-worker` artifacts when the input is empty. Artifacts expire after
7 days; rebuild the same way when they do. If the package's recorded
inputs no longer match this checkout, `verify-build-inputs.sh` fails the run
before anything else happens.

## What the tour does

Steps are defined once in `lib/manifest.ts`; the driver emits them and the
analyzer requires every id, so a tour that stops early cannot pass.

Base: `desktop_ready`, `browser_launch`, `window_visible_nonblank`,
`sidebar_visible_default`, `space_create_local`, `space_selector_lists_created`,
`navigate_fixture_url`, `new_tab`, `tab_close_active_sane`,
`space_create_second`, `space_switch_focus_follows`, `keyboard_tab_order_sidebar`,
`no_crash_or_hang`.

Fixture (need the private Dex, gateway and control-plane fixture from
`infra/ci/start-native-login-fixture.sh`): `signin_dex`,
`control_indicator_human`, `control_delegate_agent_scoped`,
`control_takeover_scoped`. If the fixture fails to start these are recorded as
unexpected skips and the analyzer fails the run, while the video of the browser
is still produced.

Command bar (`command_bar_*`, eight steps): exercised only with `command_bar=true`
and a binary that contains the `CloudChromeCommandBar` string. With
`command_bar=false` each is recorded as skipped with reason `not_requested`; with
`command_bar=true` and a binary lacking the feature, `feature_absent`. The
analyzer accepts exactly these two skip reasons.

Each step takes a screenshot `screens/NN-<stepid>.png`. Verdicts come from
sources the driver does not control: X window queries (xwininfo, xprop,
xdotool), the AT-SPI accessibility tree, DevTools target lists, Chromium's own
`Local State` (`cloud_chrome.local_spaces`) and the product API. The Space UI
labels it looks for were derived from `scripts/chromium/macos-source.patch`
and have not been confirmed against the Linux build.

## Artifacts

`vnc-demo` (14 days), all redacted:

| File | Content |
| --- | --- |
| `session.mp4` | Screen recording (fragmented MP4, finalized with SIGINT; `video.json` records ffprobe duration and the start offset). |
| `screens/NN-<stepid>.png` | One screenshot per step. |
| `events.jsonl` | One JSON object per step event, with times and verdict reasons. |
| `control-plane.jsonl` | Control-plane log rows (lease epochs, runtime generations, commands). |
| `chrome.log` | Browser stderr with `--v=1` and cloud_chrome vmodule logging. |
| `system.tsv` | CPU and memory samples from `worker-resource-sample.sh`. |
| `summary.json` | Written by the analyzer; also uploaded alone as `vnc-summary`. |

Crash dumps, the throwaway browser profile, pid files and VNC password files are
never uploaded (the redactor excludes them). `live` uploads a `vnc-live` artifact
in the same form.

## How it decides pass or fail

`analyze.ts` fails (exit 1) on: a required step that never ran, ran twice or
failed; a skip whose reason is not `feature_absent` or `not_requested`; a
missing or malformed `events.jsonl`; mismatches between events and screenshots;
a missing video (absent, zero length or zero size); a missing or empty
`control-plane.jsonl` or missing `chrome.log`; and Chromium ERROR/FATAL lines or
crash signatures (`Received signal`, `Check failed:`, segmentation fault) not
matched by `allowlist-chrome-errors.txt`. Blank-window and crash/hang checks
are tour steps (`window_visible_nonblank`, `no_crash_or_hang`), so they fail
through `step_failed`. Too few system samples and an unknown video start offset
are warnings only. The allowlist is a seed written from knowledge of common
Chromium-on-Linux noise and has not been checked against a real run; expect to
edit it after the first dispatch.

Run it by hand on any run directory:

```sh
bun infra/ci/vnc/analyze.ts <redacted-dir> --allowlist infra/ci/vnc/allowlist-chrome-errors.txt
```

## Redaction

`redact.sh` runs `redact.ts` on the raw directory and writes a new directory that
is the only thing uploaded. Text files get ordered pattern rules (bearer tokens,
JWTs, tskey, GitHub tokens, key=value secrets, URL queries and non-loopback
paths, long opaque blobs) plus literal secrets: `VNC_PASSWORD`, `TS_AUTHKEY`,
`GH_TOKEN`, `GITHUB_TOKEN` and the Dex fixture's emails and passwords. A leak
scan runs on the output; a file that still matches is removed and the step fails.
PNG and MP4 are copied unmodified: they show only synthetic fixture accounts and
loopback pages, and the password field renders as dots. Nothing raw is ever
printed to the job log.

## Live VNC (optional)

Requirements, all manual and one-time:

1. Create a repository environment named `vnc-live` (Settings, Environments)
   with required reviewers. The `live` job is gated by it, so nothing starts
   until someone approves.
2. In your Tailscale admin console, define a tag (for example `tag:ci-vnc`) and
   an ACL that lets only your own devices reach port 5900 on it. Create an
   ephemeral, pre-authorized auth key restricted to that tag.
3. Store the key as the `TS_AUTHKEY` secret, preferably as an environment secret
   of `vnc-live` so only approved runs can read it.
4. Dispatch with `live_session=true`.

Behaviour: the job joins the tailnet as an ephemeral node, starts x11vnc bound to
the Tailscale IPv4 address only (it verifies the listening socket and aborts if it
is wider), uses a fresh random 8-character password read from a 0600 file, masks
it with `::add-mask::` and prints it in the job summary, drops port 5900 on every
interface except `tailscale0` when iptables is available, and ends after
`session_minutes` (job timeout 150 minutes as a hard stop). The password is only
as private as your repository's Actions run visibility; treat the tailnet ACL as
the real access control.

Without `TS_AUTHKEY` the `live` job succeeds with a notice and starts nothing.
The `tailscale/github-action` reference is a version tag with a TODO to pin it by
commit SHA (look it up and pin before relying on this in anything sensitive).

## Local use

`bash infra/ci/vnc/test/smoke-local.sh` starts a desktop on display :187 (override
with `VNC_DISPLAY_NUMBER`), records, runs a reduced tour over an xmessage window
and runs redaction and the analyzer. It needs Xvfb, openbox, ffmpeg, xdotool and
x11-utils. It does not run the browser. The analyzer is expected to fail that run
(truncated tour), which is what the smoke script checks.

```sh
bun test ./infra/ci/vnc/test
bun run typecheck
```

## Files

- `start-desktop.sh`, `stop-desktop.sh`: Xvfb, openbox, process bookkeeping.
- `record.sh`: ffmpeg x11grab start and clean stop.
- `install-fork.sh`: verifies the downloaded package and installs it to `/opt/cloud-chromium`.
- `tour.ts`, `command-bar-steps.ts`, `lib/*`: tour driver and helpers.
- `assertions.ts`: pure verdict functions (unit-tested with negative cases).
- `analyze.ts`: pass/fail decision, `summary.json`, job summary table.
- `redact.sh`, `redact.ts`: redaction pipeline.
- `collect-failure.sh`: redaction-safe diagnostics after a failure.
- `live-vnc.sh`: Tailscale-only x11vnc.
- `allowlist-chrome-errors.txt`: benign Chromium error patterns.

## What has and has not been verified

Run locally: shell syntax, shellcheck, actionlint, the TypeScript typecheck,
the bun tests (including negative cases for assertions, analyzer and redactor),
and the local desktop, recording, redaction and analyzer smoke on a scratch X
display.

Never run: the workflow on GitHub Actions, the Linux fork binary under this
tour, the Dex fixture integration, the AT-SPI selectors and xdotool navigation
against the real browser UI, x11vnc binding and the firewall rule on a hosted
runner, Tailscale, and the command bar steps. The workflow is untested on GitHub
until it is dispatched. Expect fixes after the first run. The outcome of that
run, once someone does it, belongs in `evidence/` under the status protocol; this
directory deliberately contains no evidence file claiming a pass.
