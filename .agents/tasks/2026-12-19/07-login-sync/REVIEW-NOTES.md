# Review notes for DESIGN.md (second pass, 2026-12-19)

Notes only. No source code was written. Chromium 160 files were read in
`/data/chromium-160/src` (never run). Executor Browse was read through `gh api`
and downloaded files; it was not built or run.

## 1. Edits made to DESIGN.md (all marked **[2nd pass]**)

1. Header pointer to this file.
2. Section 3.3: Executor Browse weaknesses and the three closed bugs (#23, #24, #25).
3. Section 5: roster/rotation fork rule for P2P-only concurrency.
4. Section 8.3: service-worker interception risk in the hidden storage page, and
   the browser-side alternatives (`LocalStorageControl`, `IndexedDBControl::BindIndexedDB`).
5. Section 9.1: new table row, no capture while a newer head waits (bug #25).
6. Section 10.2: every vault request is signed by the device key; the server
   verifies version signatures over the cleartext header.
7. Section 11.1: iroh timeline corrected (1.0.0 on 2026-06-15, 1.7.0 on
   2026-12-10); prefer a `chrome-untrusted://` engine page with a minimal mojom.
8. Section 12.5: taint rule (descendants of a not-yet-acknowledged device's
   versions are held too).

## 2. Chromium 160 anchors that were checked and hold

- `StoragePartition`: `GetCookieManagerForBrowserProcess` (storage_partition.h:133),
  `GetLocalStorageControl` (154), `GetIndexedDBControl` (155),
  `GetDeviceBoundSessionManager` (173).
- `cookie_manager.mojom`: `GetAllCookies` 411, `SetCanonicalCookie` 449,
  `DeleteCanonicalCookie` 454, listeners 489/500, `FlushCookieStore` 510.
- `LocalStorageControl`/`StorageArea` have no compare-and-swap (hence deferral while tabs are open).
- IndexedDB SQLite rollout (`kIdbSqliteOnDiskRollout`, `bucket_context.cc:87-101`)
  makes file copying fragile.
- Cookie at-rest encryption via `os_crypt/async` only; old `os_crypt/sync` is gone.
  Linux `posix_key_provider` uses a fixed key; Windows has app-bound `v20`.
- DBSC feature `kDeviceBoundSessions` is on by default only on Windows and macOS
  (`net/base/features.cc:546-550`). `WebContentsObserver::OnDeviceBoundSessionAccessed`
  at `web_contents_observer.h:591-598`.
- BoringSSL has SPAKE2, HPKE (X25519, AES-256-GCM) and Ed25519; WebRTC is in
  `third_party/webrtc` (BSD-3-Clause). No iroh, quinn or tokio crates exist in `third_party/rust`.
- `ExecuteJavaScriptInIsolatedWorld` (`render_frame_host.h:644`) does not resolve promises.

## 3. Executor Browse fact sheet (repo https://github.com/UsefulSoftwareCo/executor-browse)

Basics: MIT, created 2026-12-17, 49 commits, 1 contributor, ~49 stars, no
releases or tags. Parts: Rust daemon `sq` 0.7.9, a Chromium fork pinned to
156.0.8078.159 with a `squishy_sync` client, a Chrome extension (manual unpacked
install, issue #30), an iPhone Swift app. Open: issue #30, PR #32 (per-partition
proxies and IndexedDB checkpoints).

- Pairing: ticket `sq-pair:` plus base64url JSON `{nodeId, name, EndpointAddr,
  secret, vaultIds}`. Secret is 32 random bytes, stored hashed (blake3
  derive_key "squishy v1 secret hash"), single use, TTL 15 minutes
  (`PAIR_TICKET_TTL_MS`). ALPN `squishy/sync/2`; `PairRequest`/`PairAccepted`
  inside iroh's authenticated QUIC stream (`src/p2p.rs`, `src/sync.rs`).
  No short code, no verification words, no QR (grep found none).
- Crypto (`src/crypto.rs`): per-vault AES-256-GCM key wrapped by a local master
  key (`master.key`, 0600, or `SQ_MASTER_KEY`); envelope `SQE1|key_id|nonce|ct`
  with AAD binding vault and row. The vault key is sent to the peer wrapped
  under a key derived (blake3) from the ticket secret. All paired peers share
  one key; no rotation on revoke was found.
- Libraries: iroh 1.7 with `presets::N0` (n0 public relays and discovery;
  `Minimal` only in loopback tests), rusqlite (bundled), aes-gcm 0.11, blake3,
  axum, tokio, reqwest (rustls).
- Captured: per-site bundles keyed (vault, eTLD+1): cookies, localStorage,
  IndexedDB, OPFS. No sessionStorage. Opt-out (everything syncs once on, minus
  exclusions). Native client uses `CookieManager`, `LocalStorageControl::BindStorageArea`
  and a Chromium patch adding `IndexedDBControl::SnapshotBucketFiles` /
  `ReplaceBucketFiles` (file copies). Native cookie sync skips CHIPS partitioned cookies.
- Conflicts: version `(epoch, node_id)` plus parent; higher epoch wins, ties by
  node id; the loser is stashed whole in encrypted `site_conflicts` with
  restore/dismiss; cooperative flush (2 s) before handoff; the extension applies
  only when no tab is active or typing.
- DBSC: device-local `squishy-local-sites.json`; protected sites never sync
  cookies out nor accept overwrites, peers share only the site key; detection by
  CDP/headers; `sq login` takeover. Design doc `browser/chromium/design/dbsc.md`
  notes Linux has no DBSC by default and software keys are stored in the clear.
- Known bugs (all closed): #23 large `site_bundle` frames hit a 15 s silence
  limit and looped (PR #26); #24 stuck "1 site needs attention" on an ephemeral
  127.0.0.1 port, no dismiss (PR #27); #25 background cookie rotation against a
  stale parentEpoch caused repeated conflicts even after Dismiss (PR #28). MCP
  issues #13 to #19 are irrelevant to sync.
- Admissions in README/privacy: "Some sites will still ask you to sign in
  again"; "Sync can replace local site data"; relays see IPs, timing, volume;
  revocation cannot erase copies, sign out at the sites; Windows beta unsigned;
  peers can pass data on to other authorized peers.
- Tests: `tests/sync_sim.rs` (simulation via anomalyco/tear), `tests/p2p_e2e.rs`,
  `tests/sync-lab/*`.

Links (all under https://github.com/UsefulSoftwareCo/executor-browse): `README.md`,
`docs/unification-contract.md`, `docs/companion.md`,
`browser/chromium/design/dbsc.md`, `browser/chromium/design/context-partitions.md`,
`site/pages/privacy.html`, `src/{crypto,p2p,sync,bundles,transfer}.rs`,
`extension/{capture,hydrate,site-policy,auto-restore}.js`,
`browser/chromium/src/chrome/browser/executor/squishy_sync/`, issues #23, #24, #25, #30, PR #26, #27, #28, #32.

## 4. Remaining concerns not edited into the design (owner or lead to weigh)

- **Session cookies restored as persistent with a 14-day cap** is a downgrade of
  a site's own choice. Alternative: keep them session cookies and re-apply from
  the local head on startup.
- **HTTPS mailbox as relay** bends "nothing is stored" (60 s retention), costs
  function time, and Vercel long-poll limits were not verified. TURN (coturn) is
  the alternative; its licence shows as NOASSERTION on GitHub (BSD-style, check).
- **mDNS off for the internal page** is claimed in section 11.1 and was not
  verified in `third_party/webrtc` or Blink settings.
- **Code strength.** The design's `NNNN-word-word` code needs the PAKE and
  burn-on-first-failure to be safe; a 10-character Crockford code (20-bit slot
  plus 30-bit secret) is a stronger alternative. Verification words must be
  derived from the PAKE output, not only public keys.
- **Estimate.** "18 to 22 agent-days" assumes every spike passes and Chromium
  builds are quick. 35 to 45 days is more realistic with Chromium build cycles and review.
- **Licences.** magic-wormhole.rs is EUPL-1.2 (avoid); libdatachannel MPL-2.0;
  iroh MIT or Apache-2.0 and a sound second choice if WebRTC fails the spike.

## 5. Not done

No tests, builds or Chromium runs. No commits, pushes or deploys.
