# Linux VNC usability demo: design note

Status: implemented as CI tooling and checked locally. It has NOT been run on
GitHub Actions, against the Linux fork binary, the Dex fixture, Tailscale or
x11vnc. This note is not evidence and no file under `evidence/` claims a pass.
Per `status.md`, an acceptance result needs a dispatched run recorded with date,
revision, platform, commands, expected and actual results, exit status and
artifacts. Until then the demo moves no status entry.

Operator guide: `infra/ci/vnc/README.md`. Workflow:
`.github/workflows/linux-vnc-demo.yml`.

## Purpose

Give people (and later agents) a repeatable way to see the Linux fork work in a
visible desktop, with a video and structured events, and to catch basic
usability regressions: window shows up, sidebar and vertical tabs are visible,
Spaces can be created and switched, control indicators change per Space,
tabs behave, nothing crashes or hangs. Optionally a human can attach over VNC
through Tailscale.

## Decisions

- No browser build in this workflow. It consumes the `linux-fork-worker`
  artifact of a previous acceptance run, verified with the existing
  `verify-build-inputs.sh` and the acceptance workflow's provenance checks
  (consolidated in `install-fork.sh`). An empty `linux_build_run_id` fails with
  instructions rather than rebuilding.
- Visible desktop is Xvfb plus openbox, recorded with ffmpeg x11grab. Input is
  xdotool so the browser sees trusted OS events, not CDP-synthesized ones.
- Verdicts come from sources the driver does not own: X queries, the AT-SPI
  tree, DevTools target lists, Chromium `Local State` (`cloud_chrome.local_spaces`)
  and the product API. The driver's own log is never the proof.
- The tour reuses existing fixtures (Dex, gateway, control plane,
  `signInAndPairNativeProfile`) instead of adding a second login path.
- The analyzer is a separate job over the redacted artifact and requires every
  step id in `lib/manifest.ts`, so a truncated run cannot pass.
- Command bar steps are skipped (`not_requested` or `feature_absent`) unless
  requested and the binary embeds `CloudChromeCommandBar`; this follows the open
  command-bar work (WP-11) without assuming it exists in the checked-out fork.
- Redaction is a raw directory to redacted directory copy with a leak scan;
  only the redacted directory is uploaded. Crash dumps, profile and pid files are
  excluded. Screenshots and video are not scrubbed (synthetic accounts only).
- Live VNC is a separate job behind the `vnc-live` environment: x11vnc bound to
  the Tailscale IPv4 address only, per-run random password (masked, shown in the
  job summary), firewall rule as defence in depth, hard time limits. It degrades
  to a notice when `TS_AUTHKEY` is absent. `tailscale/github-action` is pinned by
  version tag with a TODO to pin by SHA.

## Assumptions to verify on the first run

- Space UI labels used for AT-SPI lookups come from
  `scripts/chromium/macos-source.patch`; the Linux build may differ.
- `--force-renderer-accessibility` exposes the browser UI through AT-SPI under
  `dbus-run-session` on a hosted runner.
- The Chromium log allowlist is a seed written from general knowledge, not from
  a real log of this fork.
- `x11vnc` binds as configured and the iptables rule can be installed with sudo.
- The fixture scripts' behaviour when run beside an X session (ports, TLS trust
  through `NODE_EXTRA_CA_CERTS`).
- `ffmpeg` start offset against `events.jsonl` times is accurate to about a second.

## Checked locally (not on GitHub)

Shell syntax, shellcheck, actionlint, the TypeScript typecheck, bun tests with
negative cases (assertions, analyzer, redactor, runner), and a smoke of
desktop, recording, a reduced tour over an xmessage window, redaction and the
analyzer on a scratch X display. The smoke run does not exercise the browser.

## Follow-ups after a first dispatched run

Record the result under `evidence/` following the protocol, tune the allowlist
and selectors from real output, pin `tailscale/github-action` by SHA, and
decide whether this should run from `mac-linux-acceptance.yml` or stay manual.
