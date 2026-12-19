# Independent check of DESIGN.md (2026-12-19, evening)

Notes only. No source code written, nothing committed. Chromium 160 was read in
`/data/chromium-160/src` with plain grep (never run, never built). GitHub facts
come from `gh api` on 2026-12-19.

## 0. Why this is a separate file

When I started the Phase 7 design step, `DESIGN.md` already existed in this folder
and other writers were editing it while I worked (its size and modification time
changed between my reads, and `REVIEW-NOTES.md` appeared at 20:13). Writing a third
version into the same file would have lost their edits, so I did my own research
first, compared it with their draft, and recorded only what is **new or corrected**
here. Merge the items in section 2 into `DESIGN.md` if you agree. Section 1 lists
claims in the draft that I re-checked and found correct.

## 1. Draft claims I re-checked and that hold

- `storage_partition.h`: `GetCookieManagerForBrowserProcess` (133),
  `GetLocalStorageControl` (154), `GetIndexedDBControl` (155),
  `GetDeviceBoundSessionManager` (172-173).
- `cookie_manager.mojom`: `GetAllCookies` (411), `SetCanonicalCookie` (449),
  `DeleteCanonicalCookie` (454), `AddCookieChangeListener` (489),
  `AddGlobalChangeListener` (500).
- `indexed_db_control.mojom`: `ForceClose` (50); it has no read API, only
  `DownloadBucketData`, `GetAllBucketsDetails`, `AddObserver`. So logical export
  needs a page (or `BindIndexedDB`), as the draft says.
- IndexedDB in 160 has a SQLite backend behind a rollout
  (`content/browser/indexed_db/instance/sqlite/`, `bucket_context.cc`), so copying
  backing-store files is fragile. The first thing I saw in `content/browser/indexed_db/`
  looked LevelDB-only; the SQLite directory is one level deeper. Draft is right.
- Cookie at-rest encryption: `posix_key_provider.cc` (fixed "peanuts" key, tag `v10`,
  AES-128-CBC), `freedesktop_secret_key_provider.cc` (tag `v11`), `keychain_key_provider.mm`
  (tag `v10`), `dpapi_key_provider.cc` (AES-256-GCM, tag `v10`); app-bound provider at
  precedence 15 above DPAPI 10 in `browser_process_impl.cc:1655-1667`.
- `ExecuteJavaScriptInIsolatedWorld` does not resolve promises: the only variants that
  pass `resolve_promises` are the `...ForTests` ones (`render_frame_host_impl.cc:3985-4015`).
- DBSC: `kDeviceBoundSessions` on by default on Windows and Mac only
  (`net/base/features.cc:546-550`); `DeviceBoundSessionManager` has `GetAllSessions`,
  `AddEventObserver`, `AddObserver(url)`, `CreateBoundSessions`, `PrewarmSessionsForUrl`
  (`device_bound_sessions.mojom:252-300`). `DeviceBoundSessionDisplay` carries
  `cookie_cravings` (name, domain, path), which is what the draft's per-cookie removal needs.
- No tokio, quinn or rustls among the 338 crates in
  `third_party/rust/chromium_crates_io/vendor`, so iroh really would vendor a large new
  dependency graph. WebRTC is `third_party/webrtc`, BSD-3-Clause.
- `PeerConnection` use outside Blink is only in `remoting/`, so a hidden page (the
  draft's choice) is the supported way to get a data channel in Chromium.

## 2. New findings to merge into DESIGN.md

### 2.1 BoringSSL in 160 also has CPace, which is the better PAKE for section 6

The draft uses `SPAKE2_*`. `third_party/boringssl/src/include/openssl/curve25519.h` has both:

- SPAKE2 (lines ~141-215), documented against `draft-irtf-cfrg-spake2-02` (not the
  later RFC 9382), and
- **CPace** (lines ~222-290): `CPACE_CTX_new(role, password, channel_id, assoc_data,
  session_id)`, `CPACE_generate_msg` (32-byte message), `CPACE_process_msg` (64-byte
  shared secret and a 64-byte session id). It implements CPACE-X25519-SHA512 per
  `draft-irtf-cfrg-cpace-21`.

Why prefer CPace: it was the CFRG's choice among balanced PAKEs; its API takes a
**channel id, session id and associated data** natively, which is where we want to
bind the nameplate (`NNNN`), both device ids and the protocol version; it lets one
side send associated data with its message. Status: a web search on 2026-12-19
found it still an Internet-Draft (version 21, awaiting the RFC Editor), so the
interface may still change; SPAKE2 in this tree is also an old draft, and
Chromium's only SPAKE2 user is Chrome Remote Desktop
(`remoting/protocol/spake2_authenticator.cc`). Neither is a published RFC in the
form BoringSSL implements, and both need an independent crypto review before
release. Suggest: put the PAKE behind a 40-line wrapper (`Start`, `Message`,
`Finish(peer) -> key`) so the choice can change, and make CPace the default.

Because BoringSSL is on both ends (browser and cloud device run our Chromium), no
JavaScript or Node PAKE is needed; section 13's cloud enrolment already avoids a PAKE
(the sandbox's keys are fetched over the authenticated worker channel).

### 2.2 Build cookies with `CreateSanitizedCookie`, not `FromStorage` (saves a net-layer patch)

Section 8.2 says `FromStorage` needs "one new enum value". The enum is
`CanonicalCookieFromStorageCallSite` in `net/cookies/canonical_cookie.h:50-60`
(`kCookieManager`, `kRestrictedCookieManager`, ... `kTests`), and it is mirrored by an
`<enum>` in `tools/metrics/histograms/metadata/cookie/histograms.xml:349-363` with a
`LINT.ThenChange`. Adding a value touches `net/` and the histograms file, which is a
needless conflict surface for every Chromium upgrade. `CanonicalCookie::CreateSanitizedCookie(url,
name, value, domain, path, creation, expiry, last_access, secure, http_only, same_site,
priority, partition_key, status)` (`canonical_cookie.h:193-206`) is public, validates
`__Host-`/`__Secure-` prefixes and domain rules, and needs no new enum. Use it, and
let `SetCanonicalCookie` reject what it rejects; record rejected cookies in the apply
report. (Not compiled; the exact trailing parameters should be read at build time.)

### 2.3 How to switch mDNS candidate hiding off for the engine page (section 11.1)

The draft says mDNS obfuscation is switched off "for this internal page only" without
a mechanism. In 160:

- `third_party/blink/common/features.cc:2386`: `kWebRtcHideLocalIpsWithMdns` is **enabled
  by default**.
- `content/renderer/renderer_blink_platform_impl.cc:~710-720` sets
  `allow_mdns_obfuscation = false` when the frame's security origin string matches an entry
  of `RendererPreferences::webrtc_local_ips_allowed_urls`
  (`third_party/blink/public/common/renderer_preferences/renderer_preferences.h:66`).
- `chrome/browser/renderer_preferences_util.cc:204` fills that list from the profile
  pref `kWebRtcLocalIpsAllowedUrls` (the enterprise policy). For one hidden
  `WebContents`, set it on `GetMutableRendererPrefs()` and call `SyncRendererPrefs()`
  with the engine page's origin pattern, instead of touching the profile pref.
- `peer_connection_dependency_factory.cc:1050-1130`: when the routing preferences are
  enforced, local IP gathering also depends on the frame's media permission. An engine
  page that never asks for camera or microphone will not get raw host candidates
  through that route, so the allowed-URLs list is the part to test. This is a spike
  item for step 14: check what two profiles on one LAN and on two LANs actually see.

### 2.4 A small Noise-style precedent exists, and it is not usable as-is

`device/fido/cable/noise.{h,cc}` implements a subset of Noise (KNpsk0, NKpsk0, NK, on
P-256 with AES-GCM) for the phone-as-security-key flow, with a tunnel server relaying
between the two sides, which is the same shape as our mailbox relay. Its patterns do not
include KK or XX and it lives in `//device/fido`, so we should not depend on it. If
DESIGN.md ever adds a Noise handshake inside the data channel (as an extra layer under
DTLS), write it to the Noise spec and test it with the published test vectors. The
draft currently relies on the PAKE key and the signed roster instead, which is simpler;
no change needed.

### 2.5 Executor Browse details worth adding to section 3.3

From `sync_cookies.cc` and `context_storage.cc` in their native client:

- Their cookie sync **skips partitioned (CHIPS) cookies**, names over 256 bytes and
  values over 8192 bytes (`IsSyncableCookie`). The draft includes partitioned cookies
  whose top-level site is the shared site; keep that, but add the same two size limits
  (Chromium itself caps a cookie at about 4096 bytes name plus value, so 8192 is never
  reached by cookies set from `Set-Cookie`; a bundle with a huge cookie is corrupt and
  should be rejected).
- localStorage values are Blink's own byte format: one format byte, then Latin-1 bytes
  or UTF-16 code units (`cached_storage_area.cc`; their `context_storage.cc:35-38`).
  If the draft's route ever uses `StorageArea` directly (the fallback in 8.3) it must
  carry those raw bytes (base64), not text, or lone surrogates break.
- They use `iroh` with `presets::N0`, which means n0's public relays and discovery:
  a third party sees device IPs. The design's own STUN/relay choice avoids that.

### 2.6 Word list licence

Section 6.2 uses the EFF short list (1296 words). The EFF announcement page states no
licence for the lists (its footer says "Copyright (CC BY)" for the site). Treat the
licence as **unconfirmed**: either ship an attribution line, or make our own 1296-word
list from a public-domain source. Add it to the licence questions.

### 2.7 Library facts for the section 11.1 table (GitHub API, 2026-12-19)

| Project | Licence (GitHub field) | Stars | Last push | Note |
|---|---|---|---|---|
| n0-computer/iroh | Apache-2.0 (README badges: MIT or Apache-2.0) | 13.4k | 2026-12-17 | v1.7.0 on 2026-12-10 |
| libp2p/rust-libp2p | MIT | 5.7k | 2026-12-18 | Rust |
| libp2p/cpp-libp2p | Apache-2.0 | 497 | 2026-07-21 | the only C++ libp2p; least active |
| paullouisageneau/libdatachannel | MPL-2.0 | 2.8k | 2026-12-12 | v0.25.0; pulls libjuice (MPL-2.0) and usrsctp (BSD-3) |
| webrtc-rs/webrtc | Apache-2.0 | 5.2k | 2026-12-14 | Rust |
| pion/webrtc | MIT | 17k | 2026-12-19 | Go; not embeddable in Chromium |
| magic-wormhole/magic-wormhole | MIT | 23k | 2026-12-10 | Python; its mailbox plus transit-relay shape is what our relay copies |

I did not check the libdatachannel and libjuice dependency tree against BoringSSL; the
draft rejects it anyway.

## 3. Things I would still treat as unproven (same as the draft's section 20)

- A data channel between two of our builds, and whether hole punching works on the
  networks our users have. No success-rate figure is claimed here; measure in step 14.
- Whether a `chrome-untrusted://` page can be created hidden, per profile, with the
  renderer preferences above, and survive profile shutdown cleanly.
- Everything about real sites (token rotation with reuse detection logging every
  device out, IP- or fingerprint-bound sessions). Only a manual matrix can tell.
