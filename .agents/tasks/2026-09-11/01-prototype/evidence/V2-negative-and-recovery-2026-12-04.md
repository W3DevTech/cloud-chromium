# V2 negative and recovery checks, December 4, 2026

The public Mac-to-Linux workflow ran the packaged arm64 and x86-64 browsers at outer revision `75cc85001fec731e67a780512fccb696dd36e307`. The control and SDK assertions ran against the Go Dex product identity service and real Chromium profiles. The Mac job exited 1 in three subsequent UI checks. The independent atomic move, product HTTPS, registered native transfer and hosted team-isolation checks passed. [Journey exits and artifacts](hosted-mac-linux-2026-12-04.md#third-full-run).

| Requirement | Expected and observed result |
| --- | --- |
| Foreign Space and team IDs | The hosted worker tested two real users and two isolated Spaces, including foreign-page observation, commands and file download. All 75 assertions passed. The native SDK could read B while A was omitted and direct access denied. |
| Stale epochs and unauthorized raw commands | After B takeover, both a held navigation and a new command under the old lease failed. The agent's raw protocol and evaluate requests were rejected, and A continued accepting trusted input. |
| Expired, revoked and replaced-runtime credentials | The Mac client observed token expiry, then obtained a fresh credential with its still-live product session. Runtime replacement rejected the old worker token. Removing membership immediately closed the live stream, and restoring membership did not revive that token. |
| Logout during control | Immediately before logout the owner exercised a valid worker credential. Logout invalidated it, closed the live viewer, invalidated its unused ticket, and denied subsequent access with the revoked product session. |
| Transfer retry and tab preservation | The Mac CLI replayed completed and cancelled transfers without creating another destination tab. Cancelling preserved the source and its account. The Task CLI closed its unkept tab and preserved both a kept Task tab and human-created pages. |

[Hosted worker job](https://github.com/W3DevTech/cloud-chromium/actions/runs/47438129765/job/145410688811) · [Mac client job](https://github.com/W3DevTech/cloud-chromium/actions/runs/47438129765/job/145410688892).

On the approved x86-64 Linux machine, the checkout was `c6a9a69`, Bun was 1.4.2, and the worker executable matched the published Linux artifact SHA-256 `65538d1ec85307a8189252b354f0a9f7feee4141d835fe7315a991259cd5c6f2`.

| Command | Expected and observed result | Exit |
| --- | --- | ---: |
| `CLOUD_CHROME_TEST_CHROME_BINARY=<verified-fork> bun test ./services/control-plane/test/linux-chromium-launcher.test.ts ./services/control-plane/test/standalone-crash-recovery.test.ts` | Concurrent profile writers were refused. Killing the launcher allowed replacement, and standalone recovery reopened isolated profiles and fenced the old authority. All four tests ran and all 58 assertions passed. | 0 |
| `bun test ./services/control-plane/test/http-command-endpoint.test.ts -t 'rejects malformed HTTP requests'` | The endpoint rejected malformed requests before dispatch. One matching test and four assertions passed. | 0 |

At revision `12dc3fba1ffd24f20b94d3a15f33d066606f3278` on the same Linux machine, `CLOUD_CHROME_TEST_CHROME_BINARY=<verified-fork> CLOUD_CHROME_TEST_REQUIRE_ATOMIC_MOVE=1 bun test ./services/control-plane/test/chromium-transfer-real.test.ts` passed all three tests and 38 assertions (exit 0). After the HTTP server received an in-flight navigation, closing its browser target produced `REF_STALE`. A separate surviving tab then navigated successfully and remained listed. TypeScript checking (`bun run typecheck`) exited 0.

## Evidence review

The approved Linux machine downloaded the complete GitHub job-log archive for run 47438129765 and the checked Mac reports archive using `gh api`. Applying the repository's `CREDENTIAL_FORMAT` pattern to each decompressed file found zero matches across the 65 log files and five report files. The hosted report staging step also checked the fixture password, bridge token, operator token and private-key fingerprints before upload. The complete log archive SHA-256 was `dcf2be4eb05c7a8433ef8ce1adb0748976967d99147a6c6849840c75b976a776`; the report ZIP matched GitHub's `762952d333816acce4ff6760beabdbef910acfe52aff76e29f146fc142cc48cc`. The pattern check covers recognizable tokens and key formats. The fixture fingerprint comparison applies to published reports.

The tracked 800 × 600 Mac smoke screenshot, SHA-256 `bc088fcedbfe577457dd1e0c74289c7dba30b301fc06660db3d859c65f1096c9`, was inspected visually. It shows the smoke-check heading on a plain blue background. No account names, credential fields or tokens are visible. [Reviewed image](f2-mac-smoke-2026-12-03.png).
