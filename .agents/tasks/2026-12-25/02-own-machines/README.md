# Your own computers: the part that runs on them

Status 2026-12-26: work packages M1 and M2 are built and checked. The other computer can run the service, make pairing links, open pages for a paired browser and remove it. **You cannot use it from CloudChromium yet:** the browser side (B1 to B3) is not built. The installer, `setup`, `update` and `uninstall` (M3) are built and checked, and not committed yet. Only test clients have paired so far. M1 and M2 are on `main`; nothing of this is released.

The design is in [DESIGN.md](DESIGN.md). How to build and test the program is in `infra/machine/README.md`.

## What works

- **Pairing.** `cloudchromium pair` prints a link that works once, for 5 minutes. A wrong, used, expired or withdrawn code is refused, and so is a request signed with another key.
- **The right computer only.** The service has its own key. A client that checks it, as the browser will, stops before sending anything when another computer answers at that address.
- **Pages.** Each browser profile gets a Space of its own with its own browser process. Commands, the live picture and clicks work. Several paired browsers can use the same Space.
- **Removing.** `cloudchromium remove` ends access at once: the live picture closed about 0.1 s after the command started, and a command under way gives no page content. It also works while the service is stopped or its runtime folder is gone.
- **Lapse.** A browser that was not used for 30 days must pair again. This was tested with a shifted clock.
- **Restarts and crashes.** Key, port, paired browsers, Spaces, tabs and sign-ins survive a stop, Ctrl+C and a killed service. Sessions and open codes end. If only the browser is killed, its Space opens again in under a second.
- **Closed to others.** The program refuses root. Calls from the computer itself may only ask `GET /machine`. All routes that are not listed answer 404. The browser has no DevTools port and runs with its sandbox on.
- **Downloads** that a page starts are not saved.
- **`serve` and `status`** say in plain words what is wrong, such as Tailscale being off, and which command to run.

## Run it

On a Linux x64 computer with Tailscale on, as your own user and not as root:

```sh
infra/machine/build.sh dist/cloudchromium
export CLOUD_CHROME_CHROME_BINARY=/path/to/CloudChromium   # not needed when the two files are in one folder
dist/cloudchromium serve      # keep this terminal open
dist/cloudchromium status     # in a second terminal, with the same setting
dist/cloudchromium pair
dist/cloudchromium devices
dist/cloudchromium remove 1
dist/cloudchromium stop
```

State and the log are in `~/.local/state/cloudchromium-machine/`.

## Checked on 2026-12-26

A separate client, written from the design and without the repository's signing code, ran 47 checks against the compiled program with the real CloudChromium 160.0.8195.45. Everything was on 127.0.0.1, as a user without rights, with the sandbox on. The code really waited its 5 minutes. All 47 passed after one fix:

- **Found and fixed:** when the service itself was killed, sign-ins made just before were lost (8 of 8 tries). The guardian signalled all browser processes together, which ended the one that writes cookies. It now asks the browser to close first (`services/control-plane/src/chromium-guardian.ts`). After the fix 8 of 8 were kept. A test in `apps/machine/test/loopback.test.ts` fails without the fix. The hosted worker is unchanged.

| Tests, with the real browser | Pass | Skip | Fail |
|---|---|---|---|
| `./services` | 318 | 1 | 0 |
| `./tests/integration` | 153 | 3 | 0 |
| `./packages ./apps` | 739 | 90 | 1 |
| `./apps/machine` and the four paired files, as a user without rights (after the fix) | 92 | 1 | 0 |
| `./services ./infra ./chromium/overlay` (after the fix) | 392 | 1 | 1 |

`bun run typecheck` is clean. The first three rows ran before the guardian fix; the integration tests were not run again after it, because that code runs only in paired mode.

The two failures are not from this work:

- `analytics-privacy-page`: the site build cannot find `@fontsource-variable/red-hat-display`, which is not installed.
- `chromium-transfer-real`, "closing a target during real Chromium navigation": the test reads a page title too early. On its own it fails now and then here, and it failed 12 of 12 times on the last commit without this work.

## Not tested

- Real Tailscale: listening on its address, a real caller lookup and pairing between two computers. This needs a second computer or a second Tailscale sign-in.
- A real computer's reboot (a container was restarted instead, see M3).
- `firewalld`.
- An ordinary second user on the same computer trying to get in. A process of another account (root) was refused by the rule for the computer's own addresses, on 127.0.0.1.
- A package downloaded from a real release, other Linux versions, and Ubuntu's sandbox block.
- Sign-ins with real sites, and days of continuous use.
- What the person sees when a page's download is refused.

## Known limits

- **One slow page holds up the others in its Space.** Commands of one Space wait in one line. In the check, another browser waited 30 s for a page that never answered, even after the browser that opened it was removed. Design 4.5 plans one line per page, in package A. You would notice it earlier, with two tabs of one profile, so consider doing it with B2.
- If the browser itself is killed, sign-ins from about the last 30 seconds can be lost, as in any Chromium.
- Until package P, a profile there starts without your sign-ins.

## M3: install, setup, update, uninstall

Built on 2026-12-26, not committed yet. How it works is in DESIGN.md 3.2 and 3.6 and in `infra/machine/README.md`.

- `infra/machine/install.sh` installs a release after checking the signature of its update manifest. It is **not** under `apps/site` and nothing may link to it before the security review (V).
- `setup`, `update`, `uninstall`, `version`, `system-install` and `system-uninstall` are in the program.
- Releases do **not** carry the program yet: `infra/machine/release-switch.txt` says `off`. After the security review (V), a commit turns it `on`; `release.yml` then puts the program into the Linux package.
- No published release holds the program, and none has a signed Linux manifest (checked on GitHub on 2026-12-26), so `install.sh` and `update` refuse the latest one and say why.

### Use it

Only once a release holds the program. On the other computer, as your own user, with Tailscale on:

```sh
sh infra/machine/install.sh       # installs, sets up and prints the pairing link
cloudchromium status              # what runs and what to fix
cloudchromium pair                # a link for one more browser
cloudchromium devices             # then: cloudchromium remove <number>
cloudchromium update
cloudchromium uninstall           # keeps your profiles; --delete-data deletes them too
```

### The whole journey, checked on 2026-12-26

In a throwaway Ubuntu 24.04 container without any network, with real systemd, `sudo` and login sessions. The packages were made by the release script from the real CloudChromium 160 and signed with a throwaway key; that key was the only change to the program and to `install.sh`. A stand-in for GitHub served them over HTTPS, `tailscale` was a stand-in, and the paired browser was a test client on another address.

- **Install and setup.** A release without the program, as today's, is refused. On a bare system `setup` named the missing libraries, and its `apt-get` command was enough. The service listened on the Tailscale address only.
- **Pair, use, remove.** The client opened a page and got the live picture. After `remove` the picture closed in about 0.2 s and everything else was refused.
- **Restart of the container.** The service came back without a sign-in, waited for the Tailscale address and kept the pairing and the site's sign-in.
- **Update** to a newer release kept both too.
- **Broken update.** A release whose service dies was undone after about a minute, and the old one ran again. The same held with Ctrl+C typed during the check (`/opt` copy) and with the terminal gone (home copy). After `kill -9` the next `update` undid it, or finished it when the release was good.
- **The copy in `/opt`:** install, setup, updates with `sudo` and removal.
- **Uninstall** kept the data, and after a new install the client went on without pairing again. `--delete-data` deleted it, only after `delete` was typed.

| Tests, with the real browser | Pass | Skip | Fail |
|---|---|---|---|
| `./apps/machine`, as root | 70 | 1 | 0 |
| `./services` | 318 | 1 | 0 |
| `./infra` | 75 | 0 | 0 |

`bun run typecheck` is clean. As a user without rights, with the sandbox on, `./apps/machine` gave 68 pass, 1 skip and 2 fail. Both failures come from the checkout belonging to root here: that user may not read `update-signing-public.pem`, and git refuses the folder. Both tests pass as root.

### Not tested

- Real Tailscale and two computers, and a real computer's reboot.
- Ubuntu's AppArmor block: the profile was only written, `apparmor_parser` was a stand-in.
- Distributions other than Ubuntu 24.04.
- A real download from GitHub, and the changed workflows there.

### Known limits

- The release job checks the program and the browser without its secrets in their environment, but in the same job. Hostile code in either could still read them from the parent process. Splitting that job would close it; decide this in the security review (V).
- While the switch is off, `release.yml` still keeps the built program for 7 days as a file of the workflow run, which people who can see the repository's runs can download.

## What B1 needs

- **The wire format** is in `packages/contracts/src/machine.ts`. The C++ tests should read the same examples, `packages/contracts/vectors/machine-v1.json`.
- **Check the key first:** compare the SHA-256 of the certificate's public key with `machineId` on every connection, before sending anything. The viewer socket needs it too. Whether the network service's verifier covers both is still open and comes first.
- **Requests:** send `Host` as `address:port`, no `Origin` except `chrome-untrusted://cloud-tab` on `/viewer/ws`, and `Content-Type: application/json` on `/pair/*`.
- **Sessions:** renew within the hour with the current bearer, so that open pictures go on. On 403 `NOT_AUTHORIZED` from `/product/spaces`, sign in again once. On `DEVICE_REMOVED`, ask to pair again.
- **After a crash** a Space answers `RUNTIME_REPLACED` for about half a second. Try again for a few seconds, not once.
- **Clocks:** correct deadlines and lease times with the machine's `timeMs`. A deadline may be at most 60 seconds ahead.
- **Before a page opens:** `POST /product/profiles` with a lower-case UUID, then `/product/runtime` with `open`, then `/product/spaces` for the lease.
- The Chromium checkout must be free: the app icon work uses it now.
