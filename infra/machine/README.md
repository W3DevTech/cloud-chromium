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

## In a release

**Switched off.** `infra/machine/release-switch.txt` says `off` until the security
review (V) has passed. While it does, a release holds no `cloudchromium`, its
manifest offers none, `infra/ci/check-linux-package.sh` refuses a package that
has one, and `install.sh`, `update` and `system-install` accept no such release.
`release.yml` still builds the program, as a check of the build. Turning the
switch to `on` is a commit of its own.

When it says `on`, `infra/ci/publish-release-platform.sh package` puts the program from
that job beside `CloudChromium` in the Linux package and in its `SHA256SUMS`,
replacing any copy that came with the browser package. The signed update manifest
then says `"machineProgram": true`, and `check-linux-package.sh` runs
`cloudchromium version` and compares it with `cloudchromium-release.json`.

The program is compiled by the Bun archive whose SHA-256 is in
`bun-linux-x64.sha256`; change both together with the version in `release.yml`.
The release job installs no package for it: `link-workspace.sh` links this
repository's own, and the program holds no other.

A release that is not safe any more is named by `infra/ci/minimum-tag.txt`
(see `RELEASING.md`). Paired computers learn it from the next release's manifest:
the service reads it about once a day, and `status`, `pair`, `update` and the
browser's Settings > Machines say so. Nothing installs by itself.

## Install

`install.sh` is here and **not published**: nothing may link to it before the
security review (V). No release holds the program, so it refuses the latest one
and says why.

    sh infra/machine/install.sh [--tag v2027-01-31]

It installs into `~/.local/share/cloudchromium/releases/<tag>` with `current`
pointing to the release in use, links `~/.local/bin/cloudchromium` and runs
`setup`. It carries the release's public key, as the program does
(`apps/machine/src/release.ts`); a test compares both with
`infra/ci/update-signing-public.pem`.

## Run

As the user whose computer it is, never root. Tailscale must be on.

    cloudchromium setup        # checks, installs the systemd user service, pairs
    cloudchromium status
    cloudchromium pair         # prints a link
    cloudchromium devices
    cloudchromium remove 1
    cloudchromium stop
    cloudchromium disable      # stops and removes the service, deletes no file
    cloudchromium update       # or update --tag <release>
    cloudchromium uninstall    # --delete-data also deletes profiles, and asks first
    cloudchromium serve        # in the foreground, without systemd

`setup` and `update` need the compiled program. Where Ubuntu blocks the
browser's sandbox, `setup` names `sudo ... system-install`, which puts a copy in
`/opt/cloudchromium` with an AppArmor profile; its updates need `sudo`, and
`sudo ... system-uninstall` removes it.

`update` keeps the release before, and any release a process still runs. One
that was killed, or lost its computer, after it switched releases is finished or
undone by the next `update`. `system-install` only installs where `/opt` has no
copy; after that, `update` is what changes the release. `setup` and `uninstall`
leave a `cloudchromium.service` or a command link that they did not make.

State is in `~/.local/state/cloudchromium-machine/`. The control socket is in
`$XDG_RUNTIME_DIR/cloudchromium-machine/`, with a second one in the state
folder for when a logout has removed the first.

From source, for development:

    CLOUD_CHROME_CHROME_BINARY=/path/CloudChromium bun --no-env-file apps/machine/src/entry.ts serve

## Test

    bun --no-env-file test ./apps/machine
    CLOUD_CHROME_TEST_CHROME_BINARY=/path/CloudChromium bun --no-env-file test ./apps/machine

The tests of `setup`, `update`, `uninstall`, `system-install` and `install.sh`
use releases signed with a test key, served on 127.0.0.1, and stand-ins for
`systemctl`, `loginctl`, `apparmor_parser` and `runuser`
(`apps/machine/test/fixtures`).

The tests listen on 127.0.0.1 only. Run them once as a user without rights: only
then does the shipped program run its commands (it refuses root) and the browser
keep its sandbox. That user must own the checkout, or two tests fail that read
the signing key's public part and ask git for the commit. Keep `TMPDIR` short: Chromium puts a socket there, and a long
path stops it from starting.

Not tested: real Tailscale between two computers, a real reboot, Ubuntu's
AppArmor block, distributions other than Ubuntu 24.04, and a download from a
real release. What was checked is in
`.agents/tasks/2026-12-25/02-own-machines/README.md`.
