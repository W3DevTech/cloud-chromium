# boat.dev spike (December 10)

- Revision: `c19fb83` (cloned from GitHub inside the sandbox).
- Platform: boat.dev `small` sandbox (2 vCPU, 3.9 GB RAM, 2 GB swap, 79 GB disk),
  Ubuntu 24.04.4, kernel 6.8, Bun, Docker 29.7, stock Google Chrome 151 (not the
  W3Dev fork). Created with `noEnv: true` and a 1-hour auto-stop.
- Client: this Linux host over the public internet. API key with the
  `full-sandbox` preset (kept out of the repo and the sandbox).
- Worker: `serve-entry.ts` in Chromium mode, headless, sandbox on, listening on
  `127.0.0.1:8787`, hosted with `{"public":true,"localhost":true}`. Operator
  bearer only; product accounts were not configured in the sandbox.
- All spike sandboxes and the saved snapshot were deleted afterwards.

| Check | Expected | Actual | Result |
| --- | --- | --- | --- |
| Create a sandbox | Seconds | `idle` 2.6 s after `POST /sandboxes` | Pass |
| Chromium sandbox | User namespaces allowed | `unshare -Ur` works; AppArmor userns restriction 0; Chrome runs without `--no-sandbox` with a zygote | Pass |
| Clone and install | Fast | 4 s | Pass |
| Public URL | Stable HTTPS URL | `https://box-node-<id>-8787.on.boat.dev`; `/healthz` 200 in 0.3 s; unauthenticated `/commands` 401 | Pass |
| Forwarded client IP | Available for rate limits | `X-Forwarded-For: <client>, 127.0.0.1`, `CF-Connecting-IP`, `X-Forwarded-Proto: https` (Cloudflare then Caddy) | Pass |
| WebSocket | Upgrade passes | Echo round trip through `wss://…on.boat.dev` | Pass |
| Long response | 10 minutes | 640 s of one tick per second, no break; ended at the client's own time limit | Pass |
| Real browsing | Navigate, screenshot, stream | `page.goto` 200 ms; 76 KB PNG; MJPEG `/stream` first bytes 116 ms | Pass |
| Memory per Space | Measure | 6 Spaces with real sites: 2.8 GB used, 1.0 GB available, about 250 MB per open Space | 6–8 Spaces per small sandbox |
| Fork | Fast copy | `idle` in 4.8 s; new subdomain and hostname; disk (repo, profiles) copied; no processes | Pass |
| Saved snapshot | Golden image | Saved in 9.1 s; new sandbox `from` it ready in 3.1 s; worker reachable publicly 9.8 s after create | Pass |
| First browser after snapshot | Opens | **Failed**: `RUNTIME_UNAVAILABLE`. Chrome's `SingletonLock` holds `<hostname>-<pid>`; the new machine has a new hostname, so Chrome treats the profile as in use elsewhere | Fixed below |
| Fixed hostname | Locks portable | `sudo hostname cloudchromium-worker` before start; locks then read `cloudchromium-worker-<pid>` | Pass |
| Stop | Saves disk | `archived` in 11.7 s | Pass |
| URL while stopped | Known behaviour | No response (request hung 20 s); the request does not wake the sandbox | Launcher required |
| Resume after 11 minutes | New machine | `idle` in 7.0 s; new hostname (boat resets it); no processes; disk, state file and 6 profiles intact; stale lock present | Pass |
| Worker after cold resume | Starts | Set fixed hostname, start detached: reachable 4.2 s later; old public URL works without re-hosting (though `hostedPorts` lists none) | Pass |
| Spaces after unclean stop | Restore | All 6 Spaces opened in 0.9–3.6 s with their last tab URL; epoch and runtime generation advanced to 4 | Pass |
| Quick stop and resume | Same machine | `ready` in 4.5 s; same machine; worker and Chrome still running; no restart needed | Pass |

Not covered: the W3Dev fork build in a sandbox (stock Chrome was used), product
accounts inside a sandbox, the native macOS app against the boat URL, the `ci`
key preset's permissions, `exact` snapshots, and repeated unclean stops under load.
