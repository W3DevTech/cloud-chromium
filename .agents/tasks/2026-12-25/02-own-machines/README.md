# Your own computers: the part that runs on them

Status 2026-12-26: work packages M1 and M2 are built and checked. The other computer can run the service, make pairing links, open pages for a paired browser and remove it. **You cannot use it from CloudChromium yet:** the browser side (B1 to B3) and the installer (M3) are not built. Only a test client has paired so far. Nothing is committed or released.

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
- A real logout, systemd, a reboot, and Ctrl+C typed in a terminal. The checks deleted the runtime folder and signalled the process group instead.
- `firewalld`.
- An ordinary second user on the same computer trying to get in. A process of another account (root) was refused by the rule for the computer's own addresses, on 127.0.0.1.
- A package downloaded from a release, other Linux versions, and Ubuntu's sandbox block.
- Sign-ins with real sites, and days of continuous use.
- What the person sees when a page's download is refused.

## Known limits

- **One slow page holds up the others in its Space.** Commands of one Space wait in one line. In the check, another browser waited 30 s for a page that never answered, even after the browser that opened it was removed. Design 4.5 plans one line per page, in package A. You would notice it earlier, with two tabs of one profile, so consider doing it with B2.
- If the browser itself is killed, sign-ins from about the last 30 seconds can be lost, as in any Chromium.
- Until package P, a profile there starts without your sign-ins.

## What M3 needs

- `install.sh`, `setup`, `update` and `uninstall`, and the program inside the Linux package, beside `CloudChromium`.
- A systemd user service with `KillMode=mixed`, restart on failure, and lingering. `serve` stops cleanly on SIGTERM.
- Checks for systemd, lingering, missing libraries by name and Ubuntu's sandbox rule. `status` already checks `flock`, the browser, Tailscale and the served address.
- A clear answer when the home folder's path is too long for a socket. The service now only logs `no_control_socket_in_state_folder`.
- Nothing may link to `install.sh` before the security review (V).

## What B1 needs

- **The wire format** is in `packages/contracts/src/machine.ts`. The C++ tests should read the same examples, `packages/contracts/vectors/machine-v1.json`.
- **Check the key first:** compare the SHA-256 of the certificate's public key with `machineId` on every connection, before sending anything. The viewer socket needs it too. Whether the network service's verifier covers both is still open and comes first.
- **Requests:** send `Host` as `address:port`, no `Origin` except `chrome-untrusted://cloud-tab` on `/viewer/ws`, and `Content-Type: application/json` on `/pair/*`.
- **Sessions:** renew within the hour with the current bearer, so that open pictures go on. On 403 `NOT_AUTHORIZED` from `/product/spaces`, sign in again once. On `DEVICE_REMOVED`, ask to pair again.
- **After a crash** a Space answers `RUNTIME_REPLACED` for about half a second. Try again for a few seconds, not once.
- **Clocks:** correct deadlines and lease times with the machine's `timeMs`. A deadline may be at most 60 seconds ahead.
- **Before a page opens:** `POST /product/profiles` with a lower-case UUID, then `/product/runtime` with `open`, then `/product/spaces` for the lease.
- The Chromium checkout must be free: the app icon work uses it now.
