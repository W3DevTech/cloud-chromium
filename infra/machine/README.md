# The program of a paired computer

`cloudchromium` runs on a computer you own and lets your other browsers use it
(`.agents/tasks/2026-12-25/02-own-machines/DESIGN.md`). Its source is
`apps/machine`; the worker it runs is `services/control-plane` in paired mode.

## Build

    infra/machine/build.sh [output]     # default: dist/cloudchromium

One linux-x64 file. It belongs beside the `CloudChromium` binary of the same
build, which it uses; `CLOUD_CHROME_CHROME_BINARY` names another one. Build it
with this script: it keeps the compiled program from reading a `.env` or
`bunfig.toml` of the folder it is started in.

`install.sh`, `setup`, `update`, `uninstall` and putting the program into the
Linux package are not built yet.

## Run

As the user whose computer it is, never root. Tailscale must be on.

    cloudchromium serve        # in one terminal
    cloudchromium status
    cloudchromium pair         # in another; prints the link
    cloudchromium devices
    cloudchromium remove 1
    cloudchromium stop

State is in `~/.local/state/cloudchromium-machine/`. The control socket is in
`$XDG_RUNTIME_DIR/cloudchromium-machine/`, with a second one in the state
folder for when a logout has removed the first.

From source, for development:

    CLOUD_CHROME_CHROME_BINARY=/path/CloudChromium bun --no-env-file apps/machine/src/entry.ts serve

## Test

    bun --no-env-file test ./apps/machine
    CLOUD_CHROME_TEST_CHROME_BINARY=/path/CloudChromium bun --no-env-file test ./apps/machine

The tests listen on 127.0.0.1 only. Run them once as a user without rights: only
then does the shipped program run its commands (it refuses root) and the browser
keep its sandbox. Keep `TMPDIR` short: Chromium puts a socket there, and a long
path stops it from starting.
