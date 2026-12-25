# Use your own computers with a pairing link

Status: design for the owner's review, 2026-12-25. Nothing is built. Clickable preview: https://claude.ai/artifact/Wv47sdHaY87EGcE8FQebBs

## For you to review

You can run tabs on any Linux computer you own. You pair it once with a link, as in T3 Code. No account is needed, and your pages never pass through our servers. You decided both on 2026-12-25: own computers first with our cloud and sign-in optional, and Tailscale only for now.

**What you do**

1. **On the other computer**, once:

   ```
   $ curl -fsSL https://cloudchromium.w3dev.app/install.sh | sh
   ```

   It installs one program, starts it, keeps it running after restarts and ends with a pairing link:

   ```
   Pairing with Studio Linux
   Link   https://studio-linux.example.ts.net:8443/pair#K7QM4XPD.9f3c…
   Code   K7QM-4XPD
   Works once. Expires in 5 minutes.
   ```

   For a second browser later: `cloudchromium pair`.
2. **In your browser**: Settings > Machines > **Add a machine**, paste the link.
3. **Check the name** and press **Pair**:

   > **Is this your computer?**
   > **Studio Linux** · studio-linux.example.ts.net
   > This browser will be able to open pages there, including sites only that computer can reach. Your sign-ins are not copied.
   > [ Not mine ] [ Pair ]
4. **Right-click a tab > Move Tab to > Studio Linux.** It stays the same tab in your sidebar, as cloud tabs do today.

**The Machines page**

| Row | Shows | Buttons |
| --- | --- | --- |
| Each of your computers | Connected, Connecting, Asleep or offline, Needs an update, Removed there | Rename, Remove |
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
- **All browsers paired with one computer share its tabs and sign-ins.** They are not separate users.
- **Removing a browser ends its access at once**, but cannot undo what it already did. If your laptop is stolen, run `cloudchromium remove` on each paired computer.
- **The computer's name becomes public.** Tailscale's HTTPS records it in a public certificate log. The setup says so and asks before turning it on.
- **If you sign in to CloudChromium and turn on "Sync open tabs"**, the titles and addresses of these tabs sync like your other tabs. Without that, we receive nothing about them.
- **Sign-ins are not copied.** You sign in again on that computer, as with cloud tabs today.

**My choices; change any of them**

1. **Linux first** (x64 and ARM). A Mac can use machines from day one, but cannot be one yet.
2. **Google Chrome or Chromium must already be installed there**, and the setup tells you the command if not. A downloaded browser may lose its security sandbox on recent Ubuntu, and we never run without one.
3. **Pairing lasts until you remove it**, or until a browser has not been used for 90 days. T3 Code uses 30.
4. **HTTPS only.** T3 Code also allows plain HTTP on a home network. We do not.
5. **Machines is its own page, not in Labs**, and works without turning on Cloud browsing.
6. **Agents cannot use your machines in this version**, and the browser enforces that. It fits better after agents can click and type, and will follow your "full autonomy" rule.

**Not in this version:** Mac or Windows as a machine, SSH setup, scanning a QR code, phones, a list that follows your account, use without Tailscale.

---

# Engineering

Paths: `cc/` = `chrome/browser/cloud_chrome/`, kept in `chromium/overlay/`; `cp/` = `services/control-plane/src/`. **VERIFY** = not confirmed; the named work package settles it first.

## 1. What exists, and what blocks this

| Today | Consequence |
| --- | --- |
| The worker serves product requests on `127.0.0.1` behind a TLS gateway (`cp/serve.ts`, `cp/standalone-server.ts:277`) | Tailscale Serve is exactly such a gateway |
| Identity is a `LoginProvider` with `getSession` and `revokeSession`; the hosted one asks our launcher (`cp/auth/launcher-session-provider.ts`) | Add a provider that answers locally. The gateway, Spaces, leases and viewer stay |
| The same listener serves the operator API (`/commands`, `/spaces`, `/stream`, `/recording`, `/artifacts`) with one fixed token | Must not be reachable through Tailscale (3.1) |
| A viewer socket is checked about every 250 ms against its grant, lease and session (`cp/http-command-endpoint.ts:281`), but a removal made elsewhere never reaches that check | Removal must mark the session revoked there (3.5), and renewing must not end the session (3.4) |
| Chrome is started with a DevTools port on `127.0.0.1` that has no password (`cp/chromium-runtime.ts:2809`) | Fine in a sandbox with one user. On a shared computer, any other account could take over the browser (3.7) |
| Local addresses are refused for cloud tabs, also when typed (`CanMove`, `TakeNavigation` in `cc/cloud_tabs/cloud_tab_helper.cc`) | "May be moved" and "may be opened there" must be split (4.3) |
| Chromium treats Tailscale addresses as local network, and blocks `chrome-untrusted://` pages from opening sockets to them without a permission | The browser process opens the viewer socket (4.4) |
| `CloudSession` is one browser-wide object that always starts at the launcher (`cc/cloud_tabs/cloud_session.cc:122`) | One per machine (4.2) |
| Saved bindings hold Space, page and address, no machine (`cc/cloud_tabs/cloud_tab_service.h`) | Add the machine (4.3) |
| Only `https://*.on.boat.dev` is accepted (`cc/launcher/cloud_launcher_client.cc:153`) | Paired origins have their own check (4.1). The hosted one stays |

Tried on 2026-12-25: `bun build --compile` of `cp/serve-entry.ts` gives one 84 MB Linux file. It does not start yet, because `SKILL.md` is read from disk. `posix-chromium-launcher.ts:16` starts a second script from disk and will need the same treatment.

## 2. Threats

| Who | Can | Stopped by |
| --- | --- | --- |
| Another device in the tailnet | Reach the address | Code and session needed; attempts limited (3.3) |
| Someone with an old or leaked link | Open it | One use, 5 minutes |
| Someone who gets a fresh link first | Pair as you | **Not prevented.** The terminal names each new browser, your own attempt then fails, and `remove` ends it |
| The public internet, if Funnel is turned on for the port | Reach the address | Requests without Tailscale's identity header are refused (3.1) |
| Another machine that later gets the same name | Answer in its place | The machine's key is checked before every session and every renewal (3.4). **What remains:** if the name changes hands during a session, up to 10 minutes of requests could reach the wrong machine |
| Another user of the host computer | Reach the loopback port and forge the header | Still needs a code or session. Codes are made only through a private socket (3.2). Chrome has no open DevTools port (3.7) |
| A tailnet device that floods the machine | Send wrong codes or ask for challenges | Limits are per Tailscale login, so one login cannot block another (3.3). The same login still can block itself |
| A web page running on the machine | Send requests to the loopback port | No cookies are used, no CORS is allowed, and a session is needed |
| Someone who copies the browser's data folder | Take the device key | Encrypted by the OS key store. On Linux without a keyring this is weak, as for passwords. `remove` ends it |
| Root, or the same user, on either computer | Everything | Not defended |

## 3. The machine

### 3.1 What it serves

- New mode `CLOUD_CHROME_IDENTITY=paired`. It refuses to start with launcher, account or OIDC settings, or when not on `127.0.0.1`.
- An allowlist decides **before** anything else is routed: `GET /machine`, `GET /pair`, `POST /pair/redeem`, `POST /pair/challenge`, `POST /pair/session`, `POST /pair/leave`, `POST /viewer/session`, `POST /viewer/command`, `GET /viewer/ws`, and from `/product/*` only `spaces`, `runtime`, `control`, `control/view`, `commands`. All else is 404, the operator API included. The operator token is random, kept in memory and never printed.
- **Every request needs `Tailscale-User-Login`.** Serve adds it and removes any the client sends. It is absent for Funnel traffic and for tagged client devices, so a tagged device cannot use a machine in this version; the refusal says that. The header is a check on the route, **not** proof of who may enter.
- Requests carrying an `Origin` are refused, except `/viewer/ws` from `chrome-untrusted://cloud-tab`. `Host` must be the served name.
- `/pair` is a small static page for people who open the link in another browser: "Paste this link in CloudChromium, Settings > Machines". It has no scripts and sets `Referrer-Policy: no-referrer`. The part after `#` never reaches the server.

### 3.2 The `cloudchromium` program

One file from `bun build --compile`, for `linux-x64` and `linux-arm64`. The worker is a mode of it; the guardian script becomes a hidden subcommand and `SKILL.md` is embedded.

| Command | Does |
| --- | --- |
| `setup` | Checks (3.6), installs the service, sets up Serve, then `pair` |
| `pair` | Makes a code, prints the link, waits and says which browser paired. Ctrl+C cancels the code |
| `devices`, `remove <n>` | Lists browsers with name, Tailscale login, paired and last used; removes one, or `--all` |
| `status` | Service, address, Chrome, version, and what to fix |
| `serve` | Runs in the foreground, for systems without systemd |
| `update`, `stop`, `uninstall` | `uninstall` keeps profiles unless `--delete-data`, which asks first |

Commands talk to the service over `$XDG_RUNTIME_DIR/cloudchromium-machine/admin.sock` (directory 0700, socket 0600). No HTTP address can make a code or list devices.

State is in `~/.local/state/cloudchromium-machine/` (0700): `machine.json` (id, key pair, name), `devices.json`, `state.json`, `profiles/`, `log`. Files are written to a temporary name and renamed. The service user must not be root, as today.

### 3.3 The code

- 8 characters from `ABCDEFGHJKMNPQRSTVWXYZ23456789`, about 39 bits, from the system random source. Shown as `XXXX-XXXX`; case and dashes are ignored on input.
- Kept in memory only, as a hash. At most 3 open codes. A service restart drops them.
- Redeemed once, atomically. Compared in constant time.
- **Limits:** 10 wrong codes a minute per `Tailscale-User-Login`, and 100 a minute in total; then 429 until the minute ends. At most 500 guesses fit in a code's life, about 1 chance in a billion. Wrong tries do not burn a code. `/machine` and `/pair/challenge` allow 60 a minute per login, and at most 100 challenges are open at once.
- The link is `https://<name>.<tailnet>.ts.net:<port>/pair#<code>.<machineId>`. With a typed address and code there is no `machineId`; the browser then shows the first 8 characters of the id and the terminal prints the same, to compare if wanted.

### 3.4 Pairing and sessions

`machineId` is the base64url SHA-256 of the machine's public key. Both sides use Ed25519 (`crypto/keypair.h` in Chromium, WebCrypto in Bun). The machine reads its `origin` from Tailscale at start and every minute, never from a saved file, and signs nothing for another one. Otherwise whoever takes over an old name could relay the handshake. Signed text starts with a fixed label and holds every field below with its length, so no message can stand in for another.

1. `GET /machine?nonce=N` → name, public key, protocol version, program version, and a signature over `machine-v1 | origin | N`. The browser checks the signature, that the id matches the link, and the version. **Only then** does it show the name, and only after **Pair** does it send the code.
2. `POST /pair/redeem {code, devicePublicKey, deviceName, signature}`, signed over `redeem-v1 | origin | machineId | hash(code) | devicePublicKey | deviceName`. → `{deviceId}`. If the reply is lost, the same key and code within the code's life give the same `deviceId`.
3. `POST /pair/challenge {deviceId, nonce}` → `{challenge}`, one use, 30 seconds, with the machine's signature over `challenge-v1 | origin | nonce | challenge`. The browser checks it against the remembered key; a mismatch stops here with the "not the computer" text.
4. `POST /pair/session {deviceId, challenge, signature}`, signed over `session-v1 | origin | machineId | challenge`. → a random 256-bit bearer, valid for 10 minutes.

The bearer lives in memory on both sides, hashed on the machine, and is what `getSession` checks. **Renewing extends the same session:** every 5 minutes the browser runs steps 3 and 4 again, sending its current bearer, and the machine moves the end time forward. The bearer stays the same, so open pictures and the records that prevent a command from running twice carry on. **VERIFY (M1):** the gateway and the live dispatch must use the new end time, not one saved at the start.

After sleep or a service restart the bearer is unknown. The worker answers that with 403 `NOT_AUTHORIZED`, not 401 (`cp/auth/product-gateway.ts:499`). On that answer from `/product/spaces` the browser drops the bearer and signs in again, once. A command whose answer was lost is not repeated under a new session, or a page could open twice.

An unknown and a removed device get the same `DEVICE_REMOVED` answer, signed over the challenge nonce. The browser shows "Removed there" only for a valid signature, and keeps the machine and its key until the person removes it.

`subjectId` is `own:<machineId>` for every device, and paired mode sets the worker's own principal to the same value; with today's default the list of Spaces would be empty. If `machine.json` is missing while `state.json` exists, the service refuses to start and says how to restore or reset, because a new key would lock out the saved state. With one shared subject, ownership and leases work as they do for several browsers of one hosted account. **VERIFY (M1):** two browsers using different tabs of the same Space at once.

New file `cp/auth/paired-session-provider.ts` implements `LoginProvider`; `beginLogin` and `completeLogin` throw, as in the launcher one. Storage and codes are in `cp/auth/pairing-store.ts`.

### 3.5 Removing a browser

`remove` (or `/pair/leave` with a valid session, when the browser removes the machine): write `devices.json` first, then drop its bearers, mark its dispatches revoked, and delete its unused viewer tickets. The existing check then closes its viewer sockets. Commands still queued fail; one already sent to the page may finish. Dispatches and tickets must therefore carry the device id. Target: within one second.

If the machine is offline when removed in the browser, the browser forgets the key and says: "Also run `cloudchromium remove` on that computer." Its pages there stay until closed.

### 3.6 Setup

`install.sh` picks the file for the processor, downloads it and its checksum from the GitHub release over HTTPS, compares them, puts it in `~/.local/bin` and runs `setup`. It never asks for root itself. The checksum catches a broken download, not a compromised release; say so in the docs. Signing is a separate decision.

`setup` checks in this order, fixes nothing silently, and can be run again safely:

1. Linux with systemd, `flock`, not root.
2. Chrome or Chromium that starts headless **with its sandbox**. Snap builds are refused, as they cannot use our profile folder. Otherwise it prints the install command.
3. Tailscale installed and signed in. Otherwise prints the command.
4. MagicDNS and HTTPS on. Otherwise explains the public log, asks, and shows Tailscale's own consent link.
5. A free port: 8443, then 8444 to 8450. It reads `tailscale serve status --json` and **never replaces an existing entry**, ours by exact target excepted.
6. `tailscale serve --bg --https=<port> http://127.0.0.1:<local port>`. If refused for lack of rights, it prints the one `sudo` command and waits. **VERIFY (M3):** which rights Linux needs; the docs say forwarding a port needs none.
7. A systemd user service with restart on failure, and `loginctl enable-linger` so that it runs before anyone signs in. If linger is refused, it prints the command.
8. A test through the real `https://` address, not loopback, before showing any link. On a tagged computer the test itself carries no Tailscale login, so there the "tagged device" refusal counts as success.

`status` runs the same checks. It also warns when Funnel is on for the port.

`update` downloads the newest release, checks it, swaps the file by rename, restarts, and puts the old file back if the health check fails. Nothing updates by itself in this version.

### 3.7 Chrome on a shared computer

In paired mode Chrome runs with `--remote-debugging-pipe`, never with a port. This touches `chromium-runtime.ts`, `posix-chromium-launcher.ts` and the guardian, which must pass two more file handles through. The hosted worker keeps its port for now. **This is a condition for shipping:** if it cannot be done, setup must refuse computers with other user accounts.

## 4. The browser

### 4.1 Machines

New `cc/machines/`:

| Object | Job |
|---|---|
| `MachineRegistry` (GlobalFeatures) | The list: id, name, origin, public key, device id, encrypted private key, last seen. In Local State, so all profiles of this browser share it. Observers |
| `MachinePairing` | Parses a link, runs section 3.4 steps 1 and 2. Cancellable |
| `PairedCredentials` | Steps 3 and 4; hands out origin and bearer |

Accepted origins: `https`, host ending in `.ts.net`, any port, no credentials or path. Pasted links with anything else are refused with "This is not a pairing link". Redirects are refused.

Requests use the system network context with `disable_secure_dns`, since a chosen DNS provider does not know `.ts.net` names. The viewer socket goes the same way (4.4).

### 4.2 One session per machine

- `CloudSession` takes a `CredentialSource` with one call, "give me origin and bearer, or an error text". `LauncherCredentials` wraps today's launcher path unchanged; `PairedCredentials` is the new one.
- `CloudSession::Get()` becomes `CloudSessions::Get(machine_id)`; the hosted computer has the id `hosted`. Every caller names a machine. There is no default, so a missed caller fails to compile.
- Texts such as "Could not reach your cloud browser." take the machine's name.
- **Own machines never touch our service.** Code in this path may not call `CloudLauncherClient`. A test runs the whole flow, signed out, and fails on any request from the browser to an address that is not the machine or the test site. Tab sync stays as the person set it: it uploads these tabs only with an account and "Sync open tabs" on.

### 4.3 Tabs

- `CloudTabBinding` gets `machine_id`. A saved entry without one means `hosted`, so existing cloud tabs keep working.
- An account change or turning off Cloud browsing disconnects only `hosted` tabs. Today it clears all bindings (`cloud_tab_service.cc:230`).
- Closing leftover pages compares machine **and** Space, since every worker uses the same Space name.
- **Menu:** with exactly one target, one item: "Move Tab to Studio Linux", or today's "Move tab to Cloud". With more, "Move Tab to" with a submenu; offline machines are greyed with the reason. Shown when a machine is paired or Cloud browsing is on.
- **The Cloud browsing switch** also gates the tab page (`cloud_tab_ui.cc:28`), `CanMove`, `Continue` and `Restore` (`cloud_tab_helper.cc:282, 1061, 1185`), pages opened by a page (`cloud_tab_service.cc:207`), the status page and the sidebar button. Each becomes "Cloud browsing is on, or this tab's machine is paired".
- **Agents:** no machine items in agent windows, and agent commands on a tab that shows a machine are refused with "This tab runs on another computer". Without this, an agent handed such a tab could steer it through `page.goto`.
- Tab chip and bubble name the machine: "This page is running on Studio Linux".
- Moving a `localhost` or private address stays disabled, because it means something else over there. Typing one in a tab that already runs on your own machine must open it **there**, which is useful for a development server. Today it silently opens here. Split `CanMove` into "may be moved" and "may be opened on this machine", and use the second in `TakeNavigation` and `CreateAgain`. The hosted computer keeps today's rule.
- Removing a machine turns its tabs into the existing card, with only "Open on this computer".

### 4.4 The live picture

For own machines the **browser process** opens `/viewer/ws` and passes frames and input between it and the page over Mojo. It sends `Origin: chrome-untrusted://cloud-tab` and turns secure DNS off, as in 4.1. The page's CSP and permissions stay as they are, and the page never learns the machine's address or ticket. Queues are bounded: when the page falls behind, old frames are dropped, never input. The hosted computer keeps its socket in the page.

**VERIFY (B1), first:** a socket from the browser process passes the local network check, and speed is close to the direct one (compare time from input to picture over the same link).

### 4.5 Settings page

`chrome://settings/machines`, top level, in every normal profile; not in Incognito or Guest. New `cloud_machines_handler.{h,cc}` and `machines_page/`, built like the Labs page. Pages held by an agent get no answer, as in the local agent handler. The input is `type=text`, not saved by autofill. The code is dropped from memory after use and never logged.

Labs keeps its Cloud browsing switch for the hosted computer; "Set up" links to it. The status page lists each machine's state with addresses shortened as today.

## 5. Versions

`/machine` returns `protocol: 1` and `viewerProtocol`. The browser knows a lowest and highest it can use, and says which side to update. New optional fields are ignored by the older side.

## 6. Tests

- **Machine, unit:** code life, single use under 50 parallel tries, limits, lost reply, every signature with one field changed, replayed challenge, restart, 90 days, damaged `devices.json` (refuses to start, does not start empty).
- **Shared computer:** as a second user, no listening port of the service or Chrome gives anything without a session.
- **Exposure:** walk **every** path the server knows, with and without the operator token and the Tailscale header; only the allowlist answers.
- **Removal:** with a live picture and a running command; socket closed and next command refused within a second.
- **Browser:** link parsing, wrong key, wrong version, expired, offline, two machines at once, old bindings, account change leaving own tabs alone, Cloud browsing off, a typed `localhost` opening there, agent refused, no request to us. Two flows run **without** `--disable-features=LocalNetworkAccessChecks`, which the Sway test script sets and which would hide a blocked socket.
- **Setup:** in throwaway containers with a fake `tailscale` for each failing check and an occupied port; run twice; uninstall.
- **End to end on this Linux machine:** real Tailscale and a throwaway user or state folder; the real browser in a private Sway; pair, move a tab, type, restart the service, remove. Existing Serve entries must be identical before and after (port 7443 is in use here). Then a second computer, if the owner offers one.

## 7. Work packages

Run as Claude workflows on `main`: Sonnet builds, Opus reviews and checks fixes. No branches or worktrees.

| | Package | Owns | After |
|---|---|---|---|
| M1 | Pairing store, provider, allowlist, removal, DevTools pipe | `services/control-plane` | |
| M2 | The `cloudchromium` program, one-file build, admin socket | new `apps/machine`, `infra/machine` | M1 |
| M3 | `install.sh`, `setup`, `update`, release files | `apps/machine`, `apps/site`, `release.yml` | M2 |
| B1 | Registry, pairing, credentials, `CloudSessions`, viewer socket | `cc/machines`, `cc/cloud_tabs/cloud_session*` | M1 wire format |
| B2 | Bindings, menu, chip, switch, local addresses, agent refusal | `cc/cloud_tabs`, patches | B1 |
| B3 | Machines page, status, texts | settings, `cc/status` | B1 |
| V | Security review, then the real run of section 6 | | all |

- M1 fixes the wire format first, with test vectors in `packages/contracts` that both the TypeScript and the C++ tests read.
- M and B run side by side. **B must not run beside other Chromium work** (one checkout, one build), so it waits for the click-and-type build.
- Each package is committed and pushed when its tests pass. Nothing links to `install.sh` until V passes.
- Creating the release that carries the program follows the owner's existing release rules.

## 8. Sources

T3 Code: DeepWiki on `pingdotgg/t3code`, an AI-written summary, not checked against its source. Tailscale: the pages on Serve and enabling HTTPS, read 2026-12-25. Tailscale's pages do not mention WebSockets; **VERIFY (M1)**, before other work depends on them: the viewer socket through Serve, and that Serve sets the login header and removes a forged one.

Reviewed on 2026-12-25 by a separate agent against the code; its 12 findings are worked in.
