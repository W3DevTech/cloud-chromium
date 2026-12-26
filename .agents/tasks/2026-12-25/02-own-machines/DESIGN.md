# Use your own computers with a pairing link

Status: approved by the owner. Written 2026-12-25; the engineering part was checked against the code again on 2026-12-26 (section 8). M1, M2 and M3 are built. Clickable preview: https://claude.ai/artifact/Wv47sdHaY87EGcE8FQebBs

## For you to review

You can run tabs on any Linux computer you own. You pair it once with a link, as in T3 Code. No account is needed, and your pages never pass through our servers. You decided both on 2026-12-25: own computers first with our cloud and sign-in optional, and Tailscale only for now.

**CloudChromium runs on both computers.** The other computer also needs Tailscale and a fairly recent Linux with systemd. Setup checks this, names anything missing, and on some Ubuntu versions asks you to run one `sudo` command.

**What you do**

1. **On the other computer**, one of:
   - It has a screen: install CloudChromium as usual, then Settings > Machines > **Let my other browsers use this computer**. It shows a pairing link.
   - It has no screen, such as a server:

     ```
     $ curl -fsSL https://cloudchromium.w3dev.app/install.sh | sh
     ```

     **This address does not serve the script yet.** It is `infra/machine/install.sh` in the repository, and nothing publishes or links it before the security review (V).

     This installs CloudChromium, keeps it available after restarts and prints the link:

     ```
     Pairing with Studio Linux
     Link   cloudchromium-pair:100.101.102.103:7843#K7QM4XPD.9f3c…
     Code   K7QM-4XPD
     Works once. Expires in 5 minutes.
     ```

     For a second browser later: `cloudchromium pair`.
2. **In your browser**: Settings > Machines > **Add a machine**, paste the link.
3. **Check the name** and press **Pair**:

   > **Is this your computer?**
   > **Studio Linux** · 100.101.102.103
   > This browser will be able to open pages there, including sites only that computer can reach. Profiles you use there are copied with their sign-ins.
   > [x] Let agents use this computer too
   > [ Not mine ] [ Pair ]
4. **Right-click a tab > Move Tab to > Studio Linux.** It stays the same tab in your sidebar, in the same profile, and you are still signed in.

**The Machines page**

| Row | Shows | Buttons |
| --- | --- | --- |
| Each of your computers | Connected, Connecting, Asleep or offline, Needs an update, Removed there | Rename, Remove, switch "Let agents use this computer" |
| Cloud computer | "Optional. Hosted by us, needs approval", or its state once set up | Set up |

**When something is wrong**, it says what to do:

| Problem | Text |
| --- | --- |
| Code too old or used | This link has expired. Run `cloudchromium pair` on that computer to get a new one. |
| No answer | Studio Linux is not answering. Check that it is awake and that Tailscale is on, on both computers. |
| Older or newer program | Studio Linux needs an update. Run `cloudchromium update` there. (Or: Update this browser.) |
| A different computer answers at that address | This is not the computer you paired with, so this browser stopped using it. If you replaced that computer, remove it here and pair again. |

**What to know before saying yes**

- **A paired browser has your full trust.** It can use every page and sign-in on that computer's Cloud Chromium, and reach other devices on that computer's network. Pair only your own browsers.
- **All browsers paired with one computer can open its profiles.** They are not separate users.
- **Removing a browser ends its access at once**, but cannot undo what it already did. If your laptop is stolen, run `cloudchromium remove` on each paired computer.
- **If you sign in to CloudChromium and turn on "Sync open tabs"**, the titles and addresses of these tabs sync like your other tabs. Without that, we receive nothing about them.
- **A file that a page downloads there is not saved** on that computer, so a page cannot write into your folders.
- **Pages run in the background there**, without a window. They do not use the profiles of a CloudChromium window that is open on that computer.
- **Your sign-ins are stored on that computer too**, for each profile you use there. Someone who can open your account on it can use them.

**Your profile comes with the tab**

- A tab from **Work** opens in **Work** on the other computer, and a tab from **Personal** in **Personal**. The matching profile is made the first time you move a tab, with the same name and color. Profiles never mix.
- **You are signed in there as you are here.** Sign in to a site on either side, and the other side has it too, usually within seconds. A page that is already open may need a reload to notice.
- **Signing out counts only where you do it.** The browser cannot reliably tell a sign-out from a sign-in that got lost, and copying a lost one would sign you out everywhere.
- It goes straight from this browser to that computer, encrypted. Nothing passes through our servers.
- **With a second browser**, such as another laptop, you are asked once: "Is this the same as **Work** on Studio Linux?" If yes, both laptops and that computer share the sign-ins of that profile. Where both have a sign-in for the same site, the new laptop takes the one already there, tells you which sites changed, and keeps its own for 30 days.
- **Saved passwords stay in this browser.** It fills them in on the other computer when needed. Bookmarks and history are already here, because the tab is.
- **What cannot come along:** sites that tie a sign-in to one device ask you to sign in there once. Some sites also ask again because they see another computer or network. Extensions do not come along in this version. Incognito tabs stay here.
- **Removing a computer** offers to delete the profile copies on it.

**Agents on your other computers**

- You can say "do this on Studio Linux". The agent works in its own named Space **in your browser**, with the same quiet notice, Take over and Stop. Only the pages run on the other computer.
- It has the same full autonomy as on this computer, with no approval questions.
- It works only in profiles where you switched agents on, and has only that profile's sign-ins, also on the other computer. Each computer also has its own switch, on when you pair and easy to turn off.
- Agents can then also reach what that computer can reach, such as a development server or devices at home.

**Decided by the owner on 2026-12-25**

1. The other computer runs Linux. Today that means x64, the only Linux build we make. You can connect from a Mac.
2. It runs CloudChromium itself, not Google Chrome.
3. A browser that has not been used for 30 days must pair again. Each use starts the 30 days anew.
4. All paired browsers have full access to that computer.
5. Tailscale's IP addresses instead of its HTTPS names. This works, and is better: nothing about the computer becomes public, there is no HTTPS to turn on in Tailscale, and fewer steps can fail. The connection is still encrypted and tied to that one computer.
6. Agents can use these computers.

7. A tab opens in the same profile on the other computer, and the profile stays in sync.

8. On our hosted cloud computer, the browser asks once for each profile before its sign-ins go there:

   > **Use your Work sign-ins on the cloud computer?**
   > It is a computer we rent, not one of yours. While this is on, a copy is stored there and could be read, also when you are not using it.
   > [ Open signed out ] [ Use my sign-ins ]

   Either way the tab opens in a matching profile of its own. The answer can be changed in Settings > Machines, and switching it off deletes the copy there. Sign-ins made on the cloud computer come back to this browser too. Tabs you already have there stay in the old shared space until you close them; nothing is copied from it. This comes after your own computers work.

**Not in this version:** Mac, Windows or ARM as the other computer, SSH setup, scanning a QR code, phones, a list that follows your account, use without Tailscale.

---

# Engineering

Paths: `cc/` = `chrome/browser/cloud_chrome/`, kept in `chromium/overlay/`; `cp/` = `services/control-plane/src/`. **VERIFY** = not confirmed; the named work package settles it first.

## 1. What exists, and what blocks this

| Today | Consequence |
| --- | --- |
| The worker serves product requests on `127.0.0.1` behind a TLS gateway (`cp/serve.ts`, `cp/standalone-server.ts:277`) | Paired mode listens on the Tailscale address with its own TLS (3.1). `standalone-server.ts` and `BunCommandServer` have neither TLS nor a check before routing today; both are added for paired mode only, and every other mode keeps the `127.0.0.1` rule |
| The hosted worker runs Google Chrome (`infra/boat/build-golden.ts:62`) | Paired mode runs the installed CloudChromium, without a window (3.6) |
| Identity is a `LoginProvider` with `getSession` and `revokeSession`; the hosted one asks our launcher (`cp/auth/launcher-session-provider.ts`) | Add a provider that answers locally. The gateway, Spaces, leases and viewer stay |
| The same listener serves the operator API (`/commands`, `/spaces`, `/stream`, `/recording`, `/artifacts`) with one fixed token | Must not be reachable through Tailscale (3.1) |
| A viewer socket is checked about every 250 ms against its grant, lease and session (`cp/http-command-endpoint.ts:281`), but a removal made elsewhere never reaches that check | Removal must mark the session revoked there (3.5), and renewing must not end the session (3.4) |
| The worker always makes one default Space at start, opens a browser for it, and refuses saved state without it (`cp/standalone-server.ts:276, 550`) | Paired mode has none. This start path needs a paired branch (3.4) |
| The server closes a request after 10 seconds without a byte: Bun's default, lifted only for some routes. Tried on 2026-12-26 | Opening a slow page or starting a browser takes longer. Paired mode sets a longer limit on the `/product/*` routes (3.1) |
| A product session keeps every command and answer in memory until it ends (`cp/local-command-transport.ts:194, 336, 933`) | Paired sessions can live for weeks, and the copies hold typed text. They must be bounded (3.4) |
| Chrome is started with a DevTools port on `127.0.0.1` that has no password (`cp/chromium-runtime.ts:2809`) | Fine in a sandbox with one user. On a shared computer, any other account could take over the browser (3.7) |
| Local addresses are refused for cloud tabs, also when typed (`CanMove`, `TakeNavigation` in `cc/cloud_tabs/cloud_tab_helper.cc`) | "May be moved" and "may be opened there" must be split (4.3) |
| Chromium treats Tailscale addresses as local network, and blocks `chrome-untrusted://` pages from opening sockets to them without a permission | The browser process opens the viewer socket (4.4) |
| `CloudSession` is one browser-wide object that always starts at the launcher (`cc/cloud_tabs/cloud_session.cc:122`) | One per machine and profile (4.2) |
| All local profiles use the worker's one default Space (`cloud_session.cc:171`), so their sign-ins mix there | One Space per profile (4.6). The worker already gives each Space its own profile folder and browser process |
| Copying sign-ins is designed in `../../2026-12-19/07-login-sync/DESIGN.md` ("07") but not built | Build the part that is needed here first (4.6) |
| Saved bindings hold Space, page and address, no machine (`cc/cloud_tabs/cloud_tab_service.h`) | Add the machine (4.3) |
| Only `https://*.on.boat.dev` is accepted (`cc/launcher/cloud_launcher_client.cc:153`) | Paired origins have their own check (4.1). The hosted one stays |

Tried on 2026-12-25: `bun build --compile` of `cp/serve-entry.ts` gives one 84 MB Linux file. It does not start yet, because `SKILL.md` is read from disk. `posix-chromium-launcher.ts:16` starts a second script from disk with `process.execPath`, which in a compiled file is the program itself, so the guardian must become a hidden subcommand. Tried on 2026-12-26 with a small compiled program: `flock`, then that subcommand, then CloudChromium works (3.7).

## 2. Threats

| Who | Can | Stopped by |
| --- | --- | --- |
| Another device in the tailnet | Reach the address | Code and session needed; attempts limited (3.3) |
| Someone with an old or leaked link | Open it | One use, 5 minutes |
| Someone who gets a fresh link first | Pair as you | **Not prevented.** The terminal names each new browser, your own attempt then fails, and `remove` ends it |
| The home network or the public internet | At most open a connection | The service listens on the Tailscale address only. Linux can still accept a packet for that address on another network card, so the caller check matters: Tailscale must know the caller (3.1) |
| Another machine that gets the same address, or any network when Tailscale is off (100.x addresses are also used by some internet providers) | Answer in its place | Every connection is checked against the machine's own key before anything is sent (3.4). **Exception:** pairing with a typed address and code, without the link. The first answer is then trusted, unless the person compares the 8 characters (3.3) |
| Another user of the host computer | Reach the port from the computer itself | Calls from the computer's own address are refused, except the self-test. Everything still needs a code or session. Codes are made only through a private socket (3.2). Chrome has no open DevTools port (3.7) |
| A tailnet device that floods the machine | Send wrong codes or ask for challenges | Limits are per Tailscale login (3.3). The same login can block itself, and ten or more logins together can reach the total for codes and block **new** pairings; browsers already paired keep working |
| A paired browser or machine with a harmful name | Put control characters into the terminal or the page | Names are cut to 64 characters and lose control and direction characters, on both sides |
| A web page running on the machine | Send requests to the port | Same refusal; no cookies are used, no CORS is allowed, and a session is needed |
| Someone who copies the browser's data folder | Take the device key | Encrypted by the OS key store. On Linux without a keyring this is weak, as for passwords. `remove` ends it |
| Root, or the same user, on either computer | Everything | Not defended |

## 3. The machine

### 3.1 What it serves

- Paired mode is what `cloudchromium serve` runs; no setting of the ordinary worker turns it on. It refuses to start with launcher, account, OIDC, native bridge, remote destination, `--no-sandbox` or fixed operator token settings.
- **Address:** it listens on this computer's Tailscale IPv4 address (100.64.0.0/10) only, port 7843 or the next free one, never on `0.0.0.0` or the home network. The address may appear late after a restart, so it waits and follows changes: only the listener is closed and opened again, while Spaces, sessions and pages go on. The port is kept. Tailscale must run with its normal network interface; in its userspace mode there is no such address to listen on. For tests, the address, the caller lookup and the computer's own addresses are arguments of the constructor, never environment variables, so no setting can turn these checks off.
- **Encryption:** TLS with a certificate the machine makes itself from its own key. The browser checks that key and no authority (3.4). Tailscale already encrypts between the computers; this adds that only the paired computer can answer.
- **Caller:** for each request it asks the local Tailscale service who has that address, as `tailscale whois --json` does, and remembers the answer for up to 60 seconds. (Bun gives no hook per connection, so the encryption is set up first.) Unknown callers are refused, and so are all if Tailscale does not answer. The computer's own addresses need a check of their own, because `whois` knows them. The answer gives the login or tag for the device list and the limits. It is **not** proof of who may enter. Tagged computers work too.
- An allowlist decides **before** anything else is routed: `GET /machine`, `POST /pair/redeem`, `POST /pair/challenge`, `POST /pair/session`, `POST /pair/leave`, `POST /viewer/session`, `POST /viewer/command`, `GET /viewer/ws`, `POST /profile/link`, `POST /profile/unlink`, `POST /profile/put`, `POST /profile/get`, `GET /profile/changes` (4.6), and from `/product/*` only `profiles`, `spaces`, `runtime`, `control`, `control/view`, `commands`. All else is 404, the operator API included. The operator token is random, kept in memory and never printed; it cannot be left out, because without one the server asks for none (`http-command-endpoint.ts:801`). A request that carries it is refused here too. Bodies of `/pair/*` are at most 4 KB. The server's usual limit of 10 seconds is raised to 75 for `/product/*` and `/viewer/command`. Until package P, the other `/profile/*` routes answer 404.
- Requests carrying an `Origin` are refused, except `/viewer/ws` from `chrome-untrusted://cloud-tab`; `/profile/changes` is opened without one. `Host` must be the served address.

Checked on 2026-12-25 on this machine: `whois` answers a user without rights, so no `sudo` is needed. It takes about 25 ms and says "peer not found" for home network, loopback and unknown addresses.

**Firewall, settled for `ufw`:** Tailscale puts its own rule, which accepts everything from its interface, before those of `ufw`. Seen on this machine on 2026-12-26 with `ufw` on. It does not hold when Tailscale's firewall handling is switched off, with "block incoming connections" (`ShieldsUp`), with tailnet access rules that forbid the port, or for certain with `firewalld`. The self-test in 3.6 runs inside the computer and cannot see any of these, so `setup` and `status` read the first two settings from Tailscale, and a browser that gets no answer names the others.

**Why not the alternatives:** Tailscale Serve needs HTTPS turned on for the tailnet, puts the computer's name in a public log, and may need `sudo`. Plain HTTP on the IP would do while Tailscale is on, but would send the session key to whoever answers when it is off.

### 3.2 The `cloudchromium` program

One file from `bun build --compile` for `linux-x64`, **shipped inside the CloudChromium package**, so browser and helper always match. `release.yml` builds it in a job of its own and `infra/ci/publish-release-platform.sh` puts it into the package and its `SHA256SUMS`, replacing any copy that is there, so a browser package that is used again never carries an old program. The release's manifest then says `"machineProgram": true`. **This is switched off until the security review (V):** `infra/machine/release-switch.txt` says `off`, so no release holds the program or offers it, and turning it on is a commit of its own. The worker is a mode of it; the guardian script becomes a hidden subcommand. Nothing else is read from disk: the paired mode serves no `SKILL.md`, so none is embedded (corrected in M2). It is compiled with `.env` and `bunfig.toml` loading off (`infra/machine/build.sh`), or a file in the folder it is started in could change its settings. The switch in Settings > Machines runs the same commands and shows their result.

| Command | Does |
| --- | --- |
| `setup` | Checks (3.6), installs the service, then `pair` |
| `pair` | Makes a code, prints the link, waits and says which browser paired. Ctrl+C cancels the code |
| `devices`, `remove <n>` | Lists browsers with name, Tailscale login, paired and last used; removes one, or `--all` |
| `status` | Service, address, version, and what to fix |
| `serve` | Runs in the foreground, for systems without systemd |
| `stop` | Stops the service |
| `disable` | Stops the service and removes its unit; no file of CloudChromium is removed. What Turn off in Settings > Machines runs |
| `update` | Installs the latest release, or `--tag <release>`, and goes back if it does not work (3.6) |
| `uninstall` | Removes the service, the command and the files; keeps profiles unless `--delete-data`, which asks first |
| `version` | The release the program belongs to |
| `system-install`, `system-uninstall` | With `sudo`, for Ubuntu's sandbox rule: put a copy in `/opt/cloudchromium` with its AppArmor profile, or remove it |

M2 built `pair`, `devices`, `remove`, `status`, `serve` and `stop`; M3 built the others. The program refuses root except for `system-install`, `system-uninstall` and the `update` of the `/opt` copy.

Commands talk to the service over `$XDG_RUNTIME_DIR/cloudchromium-machine/admin.sock` (directory 0700, socket 0600). If that variable is not set, as after `su`, both sides use `/run/user/<uid>` when it exists and belongs to the user, else the state folder. The directory is checked for owner and mode and is never a link. The service also listens on a second socket, `admin.sock` in the state folder: without lingering the runtime folder is deleted at logout while the service runs on, and a browser must still be removable. When no socket answers but the state lock is held, every command says so and gives the process id. No HTTP address can make a code or list devices. While the service is stopped, `devices` and `remove` work on the files directly, under the state folder's lock, so a lost laptop can be removed at any time.

State is in `~/.local/state/cloudchromium-machine/` (0700): `machine.json` (id, P-256 key, certificate, name, port), `devices.json`, `state.json`, `profiles/`, `log`. Files are written to a temporary name and renamed. The service user must not be root. Today only the two entry files check that (`infra/boat/worker-entry.ts:7`, `infra/worker-image/entry.ts:5`), not the worker, so the new program needs its own check, and sets `umask 077` as they do. The machine's name is the host name.

### 3.3 The code

- 8 characters from `ABCDEFGHJKMNPQRSTVWXYZ23456789`, about 39 bits, from the system random source. Shown as `XXXX-XXXX`; case and dashes are ignored on input.
- Kept in memory only, as a hash. At most 3 open codes. A service restart drops them.
- Redeemed once, atomically. Compared in constant time.
- **Limits:** 10 wrong codes a minute per Tailscale login or tag, and 100 a minute in total; then 429 until the minute ends. At most 600 guesses fit in a code's life (its 5 minutes can touch six counting minutes). With all three codes open that is about 1 chance in 360 million. Wrong tries do not burn a code. `/machine` and `/pair/challenge` allow 60 a minute per login; `/machine` from the computer's own address is not counted, because the service's health check comes from there and any local account could use up that allowance. A login may have 10 challenges open; a new one drops its oldest. There is no limit across logins, or two of them could stop everybody from signing in.
- The link is `cloudchromium-pair:<ip>:<port>#<code>.<machineId>`. It is text to paste, not a web address: a normal browser would only show a certificate warning. With a typed address and code there is no `machineId`; the browser then shows the first 8 characters of the id and the terminal prints the same, to compare if wanted. Without comparing, another computer answering at that address could take the code. The link has no such gap, so the page asks for the link first.

### 3.4 Pairing and sessions

The machine has one P-256 key. Its TLS certificate is made from it, and `machineId` is the base64url SHA-256 of its public key. **The browser compares that key on every connection, before it sends a request.** Each machine gets its own network context with our own certificate verifier (`CertVerifierService`, `services/network/public/mojom/network_context.mojom:163`). It accepts only the remembered key and nothing else, also not a certificate from an authority that this computer trusts. Doing this in the certificate error handler instead would be wrong: that runs only after a failure, so a trusted certificate would pass unchecked. So sessions and pages never reach a different machine, a relay in between cannot work, and with a link neither does the code.

The browser has its own Ed25519 key per machine. What it signs starts with a fixed label and holds every field with its length. `hash(code)` is SHA-256 of the code in capitals without dashes.

1. `GET /machine` → name, protocol version, program version. The key must match the link. **Only then** does the browser show the name, and only after **Pair** does it send the code. With a typed address and code, this first key is shown as described in 3.3 and then remembered. For this the verifier starts without a key, keeps the first one it sees, and from then on accepts only that one, also for the redeem.
2. `POST /pair/redeem {code, devicePublicKey, deviceName, signature}`, signed over `redeem-v1 | machineId | hash(code) | devicePublicKey | deviceName`. → `{deviceId}`. If the reply is lost, the same key and code within the code's life give the same `deviceId`; for that the used code's hash is kept until it expires. A key that is already paired keeps its `deviceId` with a new code. A wrong signature does not use up the code.
3. `POST /pair/challenge {deviceId}` → `{challenge}`, one use, 30 seconds, valid for this `deviceId` only.
4. `POST /pair/session {deviceId, challenge, signature}`, signed over `session-v1 | machineId | challenge`. → a random 256-bit bearer, valid for 1 hour. A device has one session: signing in without a current bearer ends the one before.

**Clocks:** `/machine` and `/pair/session` also return the machine's time, and lifetimes are sent as durations. Every command carries an absolute deadline, often a few seconds ahead, which the worker compares with its own clock (`packages/contracts/src/command.ts:59`). On two personal computers whose clocks differ by some seconds, commands would fail. The browser therefore corrects deadlines and lease times by the difference (B1). It keeps the machine's time together with `base::LiveTicks`, which go on during sleep and do not follow changes of the clock; `base::TimeTicks` stop during sleep. The bearer's end is kept the same way and checked at each use, since a timer runs late after sleep. After `DEADLINE_EXCEEDED` the time is read again.

The bearer lives in memory on both sides, hashed on the machine, and is what `getSession` checks. **Renewing extends the same session:** before the hour ends the browser runs steps 3 and 4 again, sending its current bearer, and the machine moves the end time forward. The bearer must belong to the same device and still be valid; otherwise this is a new session. The bearer stays the same, so open pictures and the records that prevent a command from running twice carry on. **Settled by reading, and it needs a change:** the gateway keeps the session as first seen, removes it at the old end time, and running pictures check that old time (`cp/auth/product-gateway.ts:1101, 1220`). An extended session would lose its pictures and its records after the first hour. The renewal must therefore set the new end time in the gateway's own entry, through a new method that only the paired provider calls. Setting it at the next request is not enough: a running picture makes none.

**Memory:** in paired mode the gateway's transports do not keep copies of commands (`appliedCommands`, which only tests read), and drop a stored answer once the deadline of its command has passed. That is safe: the same command sent again later is refused for its deadline. A deadline is at most 60 seconds ahead.

After sleep or a service restart the bearer is unknown. The worker answers that with 403 `NOT_AUTHORIZED`, not 401 (`cp/auth/product-gateway.ts:499`). On that answer from `/product/profiles`, `/product/runtime` or `/product/spaces` the browser drops the bearer and signs in again, once. The first of these is `/product/profiles`, since a session starts there. Only the code `NOT_AUTHORIZED` counts: `CALLER_REFUSED`, also 403, means that Tailscale there does not know this computer, and a new sign-in would not help. The bearer is dropped only if it is still the current one, because the sessions of several profiles share it. A command whose answer was lost is not repeated under a new session, or a page could open twice. **Nor in a new envelope under the same session:** the machine forgets an answer once the command's deadline has passed, so the same request id with a later deadline runs again. Today's `CloudSession` does exactly that after a second lost answer (`cloud_session.cc`, `OnSent`). For own machines only the identical body may be sent again.

An unknown, removed or expired device gets `DEVICE_REMOVED`. The browser keeps the machine in its list until the person removes it. A device expires 30 days after it was last used. Every new session and every renewal counts as use. A last use that lies in the future, written by a clock that ran ahead, is set back to now.

**Settled on 2026-12-26:** the certificate can be made without `openssl`. A small compiled Bun program wrote a self-signed P-256 certificate with `node:crypto` alone, served TLS 1.3 with it, and a client read back the same key. Only the key matters to the browser; the certificate gets a long life so that a wrong clock does no harm.

**Settled in B1's check on 2026-12-26: the verifier covers both.** A trial inside the real browser made one network context with our own `CertVerifierService` in the browser process. A `GET`, a `POST` and a `wss` socket worked, and the verifier was asked for each new connection, also when the socket came first. With another key at the address, a `POST` and a socket both failed and that server received **no** request. The real program's `/machine` was read the same way, so its certificate, the `Host` header and the socket's `Origin` are as the machine expects.

**One hole, seen in the trial:** with `--ignore-certificate-errors` the network service overrules the verifier's refusal, and the other computer did receive the request. `--ignore-certificate-errors-spki-list` skips our verifier for the keys it lists (read in the code, not tried). A browser started with either switch therefore refuses to use own computers and says why.

`subjectId` is `own:<machineId>` for every device, and paired mode sets the worker's own principal to the same value; with today's default the list of Spaces would be empty. Paired mode makes no default Space; Spaces come only from profiles (4.6). So **M1 also builds `POST /product/profiles`** in its simple form: `{profileId, name, color}` gives `{spaceId}`, made on the first call. The Space's `profileRef` is `profile-<profileId>`, with `profileId` a random UUID, so the saved state needs no new field. Without this, no page could be opened before package P. Its Spaces have the location `cloud`, as on the hosted worker. If `machine.json` is missing while `state.json` exists, the service refuses to start and says how to restore or reset, because a new key would lock out the saved state. With one shared subject, ownership and leases work as they do for several browsers of one hosted account. **Settled by reading:** two browsers can use different tabs of one Space at once. Both are the same subject, so they share the lease and its number, and neither takes it from the other; the order of input is kept per page. When the number changes, after a restart or after 24 hours, each fetches it again (`cloud_session.cc`, `OnSent`). M1 tests this.

New file `cp/auth/paired-session-provider.ts` implements `LoginProvider`; `beginLogin` and `completeLogin` throw, as in the launcher one. Storage and codes are in `cp/auth/pairing-store.ts`.

### 3.5 Removing a browser

`remove` (or `/pair/leave` with a valid session, when the browser removes the machine): write `devices.json` first, then drop its bearer and mark the gateway's entry for it revoked. The gateway has no way to do this from outside today; it gets one, and the provider remembers which device a bearer belongs to. The existing checks then close its viewer sockets and refuse its unused viewer tickets, which are checked against the same entry when used. Commands still queued fail; one already sent to the page may finish. The shared lease is left alone, or the other browsers would lose control too. If writing the file fails, access ends anyway and the command reports that the removal will not survive a restart. Target: within one second.

If the machine is offline when removed in the browser, the browser forgets the key and says: "Also run `cloudchromium remove` on that computer." Its pages there stay until closed.

### 3.6 Setup

`install.sh` is for computers without a screen. It lives at `infra/machine/install.sh`, not under `apps/site`, on purpose: a push deploys the site, and nothing may be published for this before the security review (V). It reads the release's signed update manifest, the one the browser's updater reads, and verifies its Ed25519 signature with the release key before it trusts any field; then the package must have the size and SHA-256 it names, and every file the sum in `SHA256SUMS`. So a changed release is refused, not only a broken download. What nothing checks is the script itself: it is as trustworthy as the place it was read from. It unpacks into `~/.local/share/cloudchromium/releases/<tag>`, points `current` there, links `~/.local/bin/cloudchromium` and runs `setup`. Run again, it keeps the installed copy and only sets it up. The package was 292 MB in v2026-12-17. A release from before the program was added, as the latest one is today, is refused with words that say so; `--tag` names another one.

`setup` checks in this order, fixes nothing silently, and can be run again safely:

1. Linux x64 with systemd, `flock`, not root.
2. CloudChromium starts without a window **with its sandbox on**. Missing system libraries (GTK 3, NSS) or a too old glibc are named, with the install command where there is one. Recent Ubuntu blocks the sandbox of browsers it does not know. There, setup shows one `sudo` command (`system-install`, which downloads the release again and verifies it, so that nothing root installs is copied from the home folder) that puts the program in `/opt/cloudchromium`, owned by root, with a small AppArmor profile for that path (compare `infra/ci/hosted-worker.apparmor`). In the home folder any program could replace the file and gain the right Ubuntu withholds. That command is still the program in the home folder, run with `sudo`: if a program of this user had replaced it beforehand, it would run as root. The download check does not guard against that; an installer that downloads straight into `/opt` would, and is not built. Updates then need `sudo` too, and say so. We never run without the sandbox.
3. Tailscale installed, signed in and on. Otherwise prints the command. "Block incoming connections" stops setup; switched-off firewall handling only warns, since a computer without a firewall of its own still works.
4. A free port, from 7843 up. A port the computer already used is kept, since paired browsers call it; if another program took it, setup says so.
5. A systemd user service with restart on failure and `KillMode=mixed`, so that a stop signals only the service and it can save the tabs before its browsers go, and `loginctl enable-linger` so that it runs before anyone signs in. If linger is refused, it prints the command.
6. A test through the real Tailscale address, limited to `GET /machine`, before showing any link. It proves the service runs, not that other computers get through (3.1).

**Tried in M3 on 2026-12-26** in throwaway Ubuntu 24.04 containers with real systemd, a fake `tailscale` and a package made by the release script: the install, the named missing libraries (the printed `apt-get` command was enough), the refused linger, a restart of the container, a taken port, both ways of `uninstall`, and the updates, rollbacks, interrupted updates and the `/opt` copy with real `sudo` and `runuser`. The final check used full-size packages for all of it. Real Tailscale, a real computer's reboot, Ubuntu's AppArmor block and other distributions were not tried.

**Tried in M2 on 2026-12-26: it works.** The worker's tests and the integration tests pass with the packaged files of CloudChromium 160.0.8195.45. As a user without rights, sandbox on, the compiled program ran CloudChromium with `--headless=new`: tabs, the live picture, a click through the viewer's input, and the same profile's Space again after a restart. The package was copied from the local build's runtime files, not downloaded from a release.

The background copy uses its own profiles, so it cannot join a window that is open on that computer. **Checked in M2:** a fresh background profile has no cloud setting switched on, and a browser with the worker's switches, left idle for six minutes with all names blocked and recorded, tried nothing of ours. It does try Google's services as the browser itself does (component updates, safe browsing, time, a dictionary, a check for google.com); nothing here turns those off. No change in the browser is needed.

The worker refuses every download a page starts (`Browser.setDownloadBehavior` with `deny`, before any page opens); the hosted worker's browser lives in a throwaway computer and is unchanged. `page.file_download` reads in the page and still works. A stop of the service does not wait for commands under way, and gives the last save of each Space's tabs 3 seconds. If the service dies without closing its browsers, the guardian asks each browser alone to close first and signals the whole group after at most 2 seconds. Signalling the group at once lost every sign-in of the last seconds (found in the final check).

It always starts with `--password-store=basic`, from the first profile on (4.6). Before a start, and only while holding the guardian's lock, the worker removes left-over `Singleton*` links: they hold the host name, and after a crash and a rename the profile would not open (M2 tried it: without this it does not). The hosted worker avoids this with a fixed host name.

**What sites see, compared in M2.** Without a window the browser calls itself `HeadlessChrome`; the worker passes the normal name with `--user-agent`, taken from the browser's version. That has one cost: with this switch Chromium leaves the detailed client hints empty (architecture, bitness, full version list), which a browser with a window fills. The brands, platform and languages are the same. `navigator.webdriver` is true both with and without a window, because of the DevTools pipe, so it is true here and on the hosted worker. `--disable-blink-features=AutomationControlled` makes it false; it is not set, and the trial in 4.6 shows whether sites need it or the hints.

`status` checks `flock`, that the browser starts with its sandbox on, Tailscale (on, incoming connections, firewall handling) and that the service answers at its address. Missing libraries are named there too, and once `setup` has installed the service, whether it starts after a restart.

`update` verifies the manifest and the package as `install.sh` does, unpacks beside the release in use and checks that the new program and browser start. Only then it points `current` to the new release and restarts the service, so the unit never changes. If the service does not run with the new release, answer at its address and stay up for a moment, `current` goes back, the service starts again and the new release is deleted. Ctrl+C or a dropped connection does not stop it during that check, and an update that is killed there is finished or undone by the next one. It keeps the release before, and any that a process still runs. It never goes to an older release unless `--tag` names one. The service also reads the signed manifest about once a day. A newer release, and above all one that says this release is no longer safe (`minimumTag`), shows in `status`, after `pair`, and in Settings > Machines; installing stays a command of the person's. A manifest has a date in its tag and no expiry, so `install.sh` and `update` say so when the newest release offered is more than 90 days old. The `/opt` copy needs `sudo`; root only changes the files, and the person's service and browser are started as that person. Only `update` changes the release there: run again, `system-install` renews the AppArmor profile and nothing else. Nothing updates by itself in this version.

### 3.7 Chrome on a shared computer

In paired mode Chrome runs with `--remote-debugging-pipe`, never with a port. This touches `chromium-runtime.ts`, `posix-chromium-launcher.ts` and the guardian, which must pass two more file handles through. The hosted worker keeps its port for now. **This is a condition for shipping:** if it cannot be done, setup must refuse computers with other user accounts.

Tried on 2026-12-26, all from one compiled program run as a user without rights: handles 3 and 4 pass through `flock` and the guardian, the browser answers on them, writes no `DevToolsActivePort` and listens on no TCP port. Its only socket is Chromium's own, in a private folder. Messages end with a zero byte and can arrive in pieces. The worker reads the browser's address over HTTP today (`waitForDevToolsEndpoint`); with the pipe, a first answer to `Browser.getVersion` takes its place, and `cdpPort` has no value.

## 4. The browser

### 4.1 Machines

New `cc/machines/`:

| Object | Job |
|---|---|
| `MachineRegistry` (GlobalFeatures) | The list: id, name, origin, public key, device id, encrypted private key, last seen. In Local State, so all profiles of this browser share it. Observers |
| `MachinePairing` | Parses a link, runs section 3.4 steps 1 and 2. Cancellable |
| `PairedCredentials` | Steps 3 and 4; hands out origin and bearer |

The private key is written only encrypted; if the OS key store gives no key, pairing fails. If a saved key can no longer be read, the machine asks to be paired again.

Accepted addresses: an IPv4 address in 100.64.0.0/10 with a port. Anything else is refused with "This is not a pairing link". If Tailscale is off on this computer, the browser says so instead of trying.

Requests use the machine's own network context, thrown away when its key or address changes: no cookies, no disk cache, no proxy, no redirects, and the key check from 3.4 on every connection. The context is created again after a crash of the network service. The viewer socket goes the same way (4.4). An IP address needs no name lookup, so secure DNS plays no part.

If a machine's Tailscale address changes, the person pastes a new link; the browser recognizes the key and updates the entry instead of adding a second one.

### 4.2 One session per machine

- `CloudSession` takes a `CredentialSource`. It gives the origin, the bearer, the URL loader factory to use and the machine's clock, or an error text; a second call reports a refused bearer. The factory is part of it because own machines must not use the browser's shared one. `LauncherCredentials` wraps today's launcher path unchanged; `PairedCredentials` is the new one.
- `CloudSession::Get()` becomes `CloudSessions::Get(machine_id, profile)`; the hosted computer has the id `hosted`. **Until package H, `hosted` gives the same one session for every profile**, as today: they share one Space, one lease and one list of pages to close. Pairing and the bearer are shared by the machine's sessions; Space and lease are not. Every caller names both. There is no default, so a missed caller fails to compile. It gives null for an unknown machine, and for own machines in Incognito and Guest. An own machine's session never looks for a default Space: it asks `/product/profiles` for its own and picks that id. After `RUNTIME_REPLACED` it tries again for up to 5 seconds, because a crashed browser there needs about half a second; the hosted session keeps its single try.
- The build itself keeps the paths apart: `cc/machines` does not depend on the launcher's target.
- Texts such as "Could not reach your cloud browser." take the machine's name.
- **Own machines never touch our service.** Code in this path may not call `CloudLauncherClient`. A test runs the whole flow, signed out, and fails on any request from the browser to an address that is not the machine or the test site. The usage event `tab_moved_to_cloud` is not sent for own machines. Tab sync stays as the person set it: it uploads these tabs only with an account and "Sync open tabs" on.

### 4.3 Tabs

- `CloudTabBinding` gets `machine_id`. A saved entry without one means `hosted`, so existing cloud tabs keep working.
- An account change or turning off Cloud browsing disconnects only `hosted` tabs. Today it clears all bindings (`cloud_tab_service.cc:230`).
- Closing leftover pages compares machine **and** Space, since every worker uses the same Space name.
- **Menu:** with exactly one target, one item: "Move Tab to Studio Linux", or today's "Move tab to Cloud". With more, "Move Tab to" with a submenu; offline machines are greyed with the reason. Shown when a machine is paired or Cloud browsing is on.
- **The Cloud browsing switch** also gates the tab page (`cloud_tab_ui.cc:28`), `CanMove`, `Continue` and `Restore` (`cloud_tab_helper.cc:282, 1061, 1185`), pages opened by a page (`cloud_tab_service.cc:207`), the status page and the sidebar button. Each becomes "Cloud browsing is on, or this tab's machine is paired".
- Tab chip and bubble name the machine: "This page is running on Studio Linux".
- Moving a `localhost` or private address stays disabled, because it means something else over there. Typing one in a tab that already runs on your own machine must open it **there**, which is useful for a development server. Today it silently opens here. Split `CanMove` into "may be moved" and "may be opened on this machine", and use the second in `TakeNavigation` and `CreateAgain`. The hosted computer keeps today's rule.
- Removing a machine turns its tabs into the existing card, with only "Open on this computer".
- **What a computer says is checked and limited** (added after the security review). A tab's state: at most 100 history entries, 4096 characters of a title, 16 KB of an address, and at least 100 ms between two readings. A tab keeps at most 50 entries. A click or key opens at most 3 tabs, one computer at most 30 a minute, and one state answer lists at most 32.
- **History** gets a visit from such a tab only after something the person did in it: the next move of the page to a new entry or to another one the tab has, or up to 10 within 15 seconds. Otherwise the current entry is updated in place.

### 4.4 The live picture

For own machines the **browser process** opens `/viewer/ws` and passes frames to the page over Mojo. Input does not use this socket: it already goes from the browser process as requests (`cloud_tab_helper.cc:1852`). It sends `Origin: chrome-untrusted://cloud-tab` and checks the machine's key, as in 4.1. The page's CSP and permissions stay as they are, and the page never learns the machine's address or ticket. Queues are bounded: one frame is on its way to the page, at most one newer one waits, and older ones are dropped. The page confirms each frame. The browser process always reads the socket to its end, so the delay does not grow in the network. It also renews the ticket, and keeps the old socket until the new one brings a picture, as the page does today. The hosted computer keeps its socket in the page.

**Settled in B1's check on 2026-12-26: the socket passes.** Chromium counts 100.64.0.0/10 as "local" (`services/network/public/cpp/ip_address_space_util.cc:289`). The check looks at who asks: a request without a client security state is allowed, and the socket call, where one must be given, is allowed with the default one (`LocalNetworkAccessRequestPolicy::kAllow`). Tried with the check on, and the test server on 127.0.0.1 marked as "local": the browser's own socket opened, and the same socket with a public page's state was blocked. A connection to a real Tailscale address was not tried. On a Mac, macOS has its own local network permission; whether it counts Tailscale is not known, and needs a Mac.

**Speed, settled in B1 (2026-12-26): the browser-process socket adds no delay that can be told from noise.** In the check, 80 pictures of 200 KB at 30 a second reached the browser process 1.5 ms after sending on average, 8 ms at worst. Built, all on one computer under Xvfb with software drawing, 802 × 825 pictures of about 200 KB, 80 clicks a run, timed from the pointer press in the tab's page to the drawn picture that shows its effect:

| Server | Socket opened by | Median per run | 90th percentile per run |
| --- | --- | --- | --- |
| Local test cloud | the page (today) | 300, 296, 290 ms | 312, 311, 311 ms |
| Local test cloud | the browser process (forced in a temporary build) | 293, 306, 306 ms | 314, 321, 321 ms |
| Real machine program | the browser process | 205, 186 ms | 224, 221 ms |

From a picture arriving in the browser process to the page confirming it was drawn: 52 ms at the median, 55 ms at the 90th percentile, including decoding, software drawing and the measurement's own read-back of the canvas. The absolute times are those of software drawing and say little about a real computer; the first two rows are the comparison. Not measured: over Tailscale, or with a graphics card.

**For tests:** browser tests mark 127.0.0.1 as public by themselves (`content/public/test/browser_test_base.cc:360`), which hides a blocked socket. A test of this check must pass `--ip-address-space-overrides=127.0.0.1:<port>=local`.

### 4.5 Agents on a machine

- **Path:** agent program → this browser → machine, never directly. The agent gets no address, code or session. The machine sees only the paired browser.
- **Choosing:** a new tool lists the computers an agent may use, by name and state. The request that makes the task's Space takes an optional `computer`, because that request comes before `task.create` (`local_agent_protocol.cc:155`). The task's Space is made in this browser as today, and its tabs are tabs on that machine. One Space uses one computer.
- **Commands:** the local agent service sends the task's commands through that machine's `CloudSession` instead of the page runtime, and gives results in the same form. The paired route already accepts opening, listing, snapshot, click, fill and keys (`cp/auth/product-gateway.ts:41`). It does **not** accept `page.evaluate` or `page.screenshot`; package A adds what the click-and-type build ends up offering, with pictures returned in the answer and not from the operator paths. **VERIFY (A):** a table of every local agent command against the worker's, with differences in element references and errors.
- **Queues:** built before this package, after the security review: one line per page (`cp/space-runtime-manager.ts`), so an agent waiting for a page does not hold up the person's other tabs. Closing the page ends what waits for it to answer. A page that hangs from its first script on is attached without its answer after 3 seconds, so it can be closed and a restart does not fail on it. Removing a browser does not: what that browser still has in line is refused when its turn comes, and a command already sent may finish (3.5).
- **Rules:** the same as on this computer, decided in this browser before anything is sent: full autonomy, only the task's own tabs, Take over, Stop, quiet notices. Stop also cancels commands on the machine. That is new: a cancel per task, checked when a command leaves the line and between typing steps. What this browser's own code checks in a local page must be checked on the result from the machine; where that is not possible, the build says so before it ships.
- **Passwords:** as in the click-and-type design, from this browser's password manager first, else a field the agent never sees. The secret goes to the machine in a separate command, only for the site it belongs to, and is left out of results, logs and pictures given to the agent. The worker must check the site itself at the moment of filling, and must not keep the command: today it stores a full copy of each one (`cp/local-command-transport.ts:336`).
- **Handing over:** a person can also give an agent a tab that already runs on a machine. Today such a tab would half work: `page.goto` reaches the machine while clicks would land on our own page. Until this part is built, agent commands on such tabs are refused.
- **Switches:** the profile's agent switch and the machine's switch must both be on. Turning either off stops the running tasks there.
- **Empty profiles:** a task in an empty profile gets a throwaway Space there, deleted when the task ends.
- **Sign-ins:** a task runs in the machine's copy of its own profile (4.6), so an agent has the same sign-ins there as here, and no other profile's.

This follows the click-and-type build (`../01-agent-actions/DESIGN.md`) and its final rules.

### 4.6 The same profile on both sides

**Matching.** Each local profile gets a random `profileId`, kept in its preferences, the first time it uses a machine. `POST /product/profiles {profileId, name, color}` returns its Space, making it on the first call; asking again gives the same one. Each Space has its own folder and its own browser process, so profiles are separated as strongly as on one computer. A process without tabs stops after 30 minutes, after a last copy of its state (see below). When a second browser uses a machine that already has profiles, the person links or keeps apart, once per profile. Links are never guessed from a name. Linked profiles carry one shared group id everywhere. A link that would put two profiles of one browser into the same group, on any machine, is refused; otherwise two laptops linking differently on two machines could mix Work and Personal. Incognito and Guest get no Space.

**What is copied:** cookies, `localStorage` and IndexedDB, as 07 section 8.1 lists; `sessionStorage` of the moved tab only; language and light or dark mode. **Not copied:** saved passwords and passkeys, extensions, caches, permissions, open tabs.

**When**

1. **Moving or opening a site there:** this browser first sends the cookies of the profile that changed since last time, and the storage of that site. Then the page opens. Cookies go for all sites, because signing in often passes through another one, such as a company login. Storage goes site by site, because it can be large.
2. **While connected, cookies:** changes are gathered for 2 seconds, then sent. All cookies of one site are applied together. Open pages are not reloaded.
3. **While connected, storage:** only when no tab of that site is open on the receiving side; else at its next opening. A few sites keep their sign-in only in storage, so there it arrives later. The strict method of 07 section 8.4 closes and reloads open tabs, which does not fit here: a moved tab is always open.
4. **After being apart:** both sides exchange what changed before the first page opens.

If copying takes longer than 5 seconds the page waits with "Bringing your Work profile"; if it fails, the person can open the page without it.

**When both sides changed the same site,** the newer sign-in wins for all its cookies together, and the other is kept 30 days with Undo (07 section 9). Cookies and storage can come from different moments for a short time; this is accepted.

**Sign-outs are never copied.** A site whose sign-in cookies disappeared is marked "signed out here" and is neither sent nor overwritten by an older state; a new sign-in on either side is copied again. Three causes of false sign-outs are closed off: 
- Chrome drops session cookies when it starts, so before every stop the worker saves the state and puts these cookies back after the start.
- Cookies missing after a start never count as a change.
- The background copy uses one fixed password store, or cookies written before and after a login to the computer could not be read by each other.

**First link of a second browser:** where both have a sign-in for a site, the joining browser takes the machine's. It keeps its own for 30 days and lists the sites that changed. The other linked browsers get a notice that it joined.

**The real risk is sites that renew a sign-in and refuse the old one.** Two live copies can then sign each other out. Therefore the side where the site's tab was last active owns the renewals; the other side takes them before its next request where possible. 07 section 9.4 has the cases. **VERIFY (P), as a trial before the rest of P:** Google, GitHub, Microsoft and three sites the owner names, for a day, in use on both sides, with a stop and restart in between.

**The path for the data**

- Browser and machine: `/profile/put` and `/profile/get` in parts of at most 1 MiB, at most 50 MB for one site; `/profile/changes` is a socket on which the machine says that something changed, without the content. All of it is bound to a linked profile and never logged.
- Worker and its own CloudChromium: a private socket (0600) in the state folder, offered only by the background copy. The worker controls that browser through DevTools today, which has no command for this.
- Both go into the wire format that M1 fixes, and into the exposure test.

**How it is built.** The capture code of 07 sections 8.2 and 8.3 is used on both sides, with the simpler rules above instead of 07 section 8.4. 07 refuses sites without `https` and local addresses; own computers allow them, for development servers and devices at home. It runs here in the browser process, there in the same CloudChromium build. 07 assumed Google Chrome in the cloud and had to go through DevTools; with our own browser on own computers that detour is not needed. The data travels in the paired connection (3.4). 07's own pairing, keys, server copies and relay are **not** needed for this, and stay for laptop-to-laptop sharing without a machine between them.

**Changes to 07 that the owner's answer implies:** 07 shares only sites that are ticked one by one, with everything off at first. For own computers, pairing and moving a tab is the choice, and the whole profile goes. For the hosted computer there is one question per profile (decision 8), asked by the browser and not by the worker. The hosted computer runs Google Chrome today; it moves to CloudChromium first, so that one capture and apply path serves both.

**Protection:** the copies lie in the machine's state folder (0700), readable by that account and by root there. Nothing about them is logged. The machine takes sign-ins only from a paired browser and gives a profile's sign-ins only to browsers that linked it. That keeps profiles from mixing. It is not a barrier: every paired browser has full access and can open pages in any profile there. Sites with a device-bound sign-in are left out (07 section 14).

**Removing:** "Also delete Work and Personal on Studio Linux" is ticked if no other paired browser linked them. If the machine is offline, the text says that the copies remain and how to delete them there.

### 4.7 Settings page

`chrome://settings/machines`, top level, in every normal profile; not in Incognito or Guest. New `cloud_machines_handler.{h,cc}` and `machines_page/`, built like the Labs page. It has two parts: computers this browser uses, and, on Linux, **Let my other browsers use this computer** with the link, the paired browsers and Remove. Pages held by an agent get no answer, as in the local agent handler. The input is `type=text`, not saved by autofill. The code is dropped from memory after use and never logged.

Labs keeps its Cloud browsing switch for the hosted computer; "Set up" links to it. The status page lists each machine's state with addresses shortened as today.

## 5. Versions

`/machine` returns `machineId`, name, program version, the machine's time, `protocol: 1` and `viewerProtocol`. The browser knows a lowest and highest it can use, and says which side to update. New optional fields are ignored by the older side.

## 6. Tests

- **Machine, unit:** code life, single use under 50 parallel tries, limits, lost reply, every signature with one field changed, replayed challenge, a challenge of another device, restart, 30 days, damaged `devices.json` (refuses to start, does not start empty).
- **Shared computer:** as a second user, no listening port of the service or Chrome gives anything without a session.
- **Exposure:** walk **every** path the server knows, with and without the operator token and the Tailscale header; only the allowlist answers, and `/viewer/*` and `/product/*` only with a device's session. Listeners in tests bind to `127.0.0.1`, with the address and caller lookup passed in (3.1).
- **Long sessions:** a picture and a repeated command across a renewal and past the first hour; memory does not grow with commands; a command of 30 seconds is not cut off; clocks 60 seconds apart.
- **Removal:** with a live picture and a running command; socket closed and next command refused within a second.
- **Browser:** link parsing, wrong key, wrong key with each of the two switches of 3.4, wrong key with a certificate from a trusted authority, wrong version, expired, offline, two machines at once, old bindings, account change leaving own tabs alone, Cloud browsing off, a typed `localhost` opening there, no request to us, Tailscale off with another server at the same address. Two flows run **without** `--disable-features=LocalNetworkAccessChecks`, which the Sway test script sets and which would hide a blocked socket.
- **Profiles:** two profiles signed in to the same site as different people never mix; sign in on each side; a sign-out stays on its side; an idle stop and a restart lose nothing; crossed links refused; both sides changed while apart; a renewed sign-in; a lost connection halfway leaves the old state whole; a second browser linking and not linking; removal deletes the copies.
- **Agents:** a whole task on a machine, Take over, Stop during a command, both switches, a secret that appears in no result or log, two tasks on two computers.
- **Setup:** in throwaway containers with a fake `tailscale` for each failing check and an occupied port; run twice; uninstall.
- **End to end on this Linux machine:** real Tailscale and a throwaway user or state folder; the real browser in a private Sway; pair, move a tab, type, restart the service, remove. The refusal of its own address and unknown callers can be tested on one computer; a real pairing cannot. The machine refuses calls from its own address, so this run needs a second Tailscale address: a container with its own Tailscale sign-in, or a second computer. The owner must provide either. Tailscale's settings here must be identical before and after.

## 7. Work packages

Run as Claude workflows on `main`: Sonnet builds, Opus reviews and checks fixes. No branches or worktrees.

| | Package | Owns | After |
|---|---|---|---|
| M1 | Wire format and test vectors, pairing store, provider, own TLS listener, allowlist, renewal and removal in the gateway, start without a default Space, simple `/product/profiles`, bounded memory, DevTools pipe and a replaceable guardian command | `services/control-plane`, `packages/contracts` | |
| M2 | CloudChromium as the worker's browser, the `cloudchromium` program without `setup`, `update` and `uninstall`, admin socket | new `apps/machine` (also in the root `package.json` workspaces and `bun.lock`), `infra/machine` | M1 |
| M3 | `install.sh`, `setup`, `update`, `uninstall`, program inside the Linux package | `apps/machine`, `infra/machine` (not `apps/site` before V), `infra/ci`, `release.yml` | M2 |
| B1 | Registry, pairing, credentials, `CloudSessions`, viewer socket | `cc/machines`, `cc/cloud_tabs/cloud_session*` | M1 wire format |
| B2 | Bindings, menu, chip, switch, local addresses, refusing agents until A | `cc/cloud_tabs`, patches | B1 |
| B3 | Machines page, status, texts | settings, `cc/status` | B1 |
| P | The same profile on both sides (4.6), trial first | new `cc/profile_copy`, `cp/profiles`, `packages/contracts` | B2, M2 |
| A | Agents on a machine (4.5) | `cc/local_agent`, `apps/cli/src/mcp` | P, click-and-type build |
| H | Matching profiles on the hosted computer: CloudChromium there, one Space per profile, the question, deletion | `infra/boat`, `cc/cloud_tabs`, settings | P |
| V | Security review, then the real run of section 6 | | all |

- M1 fixes the wire format first, with test vectors in `packages/contracts` that both the TypeScript and the C++ tests read.
- M and B run side by side. **B must not run beside other Chromium work** (one checkout, one build). The click-and-type build is done; the app icon is being changed now, so B waits for that. M1 and M2 change nothing in the browser.
- Each package is committed and pushed when its tests pass. Nothing links to `install.sh` until V passes.
- Creating the release that carries the program follows the owner's existing release rules.

## 8. Sources

T3 Code: DeepWiki on `pingdotgg/t3code`, an AI-written summary, not checked against its source. Tailscale: its pages on Serve and HTTPS, read 2026-12-25, and `tailscale whois` run on this machine.

Reviewed twice on 2026-12-25 by separate agents against the code; their 12 and 15 findings are worked in. On 2026-12-26 the fixes from the second review were checked against the code, together with everything M1 and M2 rest on. Corrected then: renewal and removal in the gateway, the missing Space before P, the limits, the typed-address case, clocks, request time limits and memory. Sections 4.2 to 4.7 were checked only where they touch the worker or name a line of code.
