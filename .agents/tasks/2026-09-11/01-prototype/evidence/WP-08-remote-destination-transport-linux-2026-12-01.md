# WP-08 remote destination transport slice

- Date: 2026-12-01 UTC
- Outer revision: `cbf3fb9667039843586f5af9e36d52fdf9644ebc` plus dirty worktree
- Selected dirty-diff SHA-256: `242f68ac769e9717839bc5d4d35207476f79a76351bc4a00e9e368613e58e4fb`
- Source SHA-256: `09edaf41c4cc5974e98a9fe18ecd95eff92e32b0a1ed9143ad810f3dde9c90d0` (`remote-transfer-runtime.ts`); `72c1609d661967bbf9c90d44b9aaec9ce5f51c75975af8462a51912d7da1b874` (`remote-transfer-runtime.test.ts`)
- Platform: Linux x86_64, Bun 1.4.2
- Commands:
  - `bun run typecheck`
  - `bun test ./services/control-plane/test/remote-transfer-runtime.test.ts`
  - `bun test ./packages/contracts/test ./services/control-plane/test/chromium-transfer.test.ts ./services/control-plane/test/transfers.test.ts ./services/control-plane/test/standalone-transfer-http.test.ts ./services/control-plane/test/remote-transfer-runtime.test.ts`
  - `CLOUD_CHROME_TEST_CHROME_BINARY=/root/.cache/ms-playwright/chromium-1223/chrome-linux64/chrome bun test ./services/control-plane/test/remote-transfer-runtime.test.ts ./services/control-plane/test/chromium-transfer-real.test.ts ./services/control-plane/test/standalone-transfer-http.test.ts`
- Expected: remote destination commands use authenticated HTTPS, stable IDs for effect retries, fresh authority/readiness checks before source close, and fail closed on lease/session loss, page replacement, or unknown effects. A lost create reply must not create a second tab on retry. Existing real-browser transfer and takeover cases must still preserve the source on unsupported atomic close.
- Actual: typecheck exited 0. Focused transport run: `7 pass`, `0 fail`, `27 expect() calls`. Contracts and control-plane regressions: `55 pass`, `1 skipped`, `0 fail`, `243 expect() calls` (real-browser test skipped because its binary was not set in that command). Combined real-browser integration run exited 0: `9 pass`, `0 fail`, `78 expect() calls`. It reported `atomic source close unavailable; source retained`; Account A/B isolation, retry, navigation and takeover checks passed. The transport test exercises an authenticated Bun HTTP command listener with a fake runtime, drops the allocation response after server apply, recreates the adapter and confirms the same single tab is recovered. It also checks session revocation, lease takeover, page replacement after readiness, endpoint validation, and a fresh verification read across adapter recreation.
- Earlier test iterations failed on missing source lifecycle state, stale per-instance verification IDs, and a test expecting the pre-mutation URL. These were fixed; the commands above are the final results.
- Limit: the HTTP listener test uses a fake runtime; the outer real-browser transfer uses upstream Chromium on this Linux host. No hosted Linux browser or Mac browser was involved. The remote helper is not wired into standalone server startup and is not exposed by a native selected-tab action. It proves a transport seam and recovery checks, not a local Mac-to-hosted-Linux URL move.
- Residual race: the remote lease/session/readiness check and local source close cannot be atomic across hosts. A remote destination can change in the interval between the final check and source close. The source close itself is atomically fenced to its captured browser document when the W3Dev Target extension is available.
- Artifacts: command output was returned directly; no separate log file was created.

## Follow-up: configured endpoints and existing-tab CLI move

- Additional sources: `apps/cli/src/main.ts` (`9224a9150518741000bdeb39cf921a06737efd34815b85fe11e07f3ab173c9ef`), `apps/cli/src/entry.ts` (`518f90f4606ad09308bc162f85bde6f7cb4e4454dba46b1efe434fcc0c3ff03c`), `services/control-plane/test/standalone-remote-move-real.test.ts` (`3c6e51cf3f0b9c56f18defaf62764a4362d0a768f710e42328aa5a0b7ceb0c53`).
- Validation commands:
  - `CLOUD_CHROME_TEST_CHROME_BINARY=deps/chromium/out/WP07-R1-Coherent/chrome bun test ./services/control-plane/test/standalone-remote-move-real.test.ts`
  - `bun run typecheck`
- Actual: the pinned HTTPS gateway verified against its generated CA and SAN with `rejectUnauthorized: true`; separate local and remote standalone processes each launched a real Chromium profile. CLI `move` selected the existing active source tab, created and navigated a destination tab through the remote authenticated command endpoint, and the destination was confirmed ready. The staged Linux binary was a compatibility build without the atomic close extension, so source retention was expected; test result: `1 pass`, `0 fail`, 7 assertions. Typecheck exited 0.
- Hosted Mac promotion path added but not executed here: `tests/integration/local-source-move-smoke.ts`, invoked by `infra/ci/run-macos-native-login.sh` before tunnel cleanup. It gets fresh guest scope and a Dex fixture owner session, seeds distinct C/D accounts, rejects stale destination epoch while retaining source, and requires completed native source close for a successful move. Hosted acceptance remains pending.
- The CLI's existing source tab is observed through `pages.list`; no browser is launched by the CLI. This remains a URL transfer. Across hosts, the remote readiness check and local close retain a check-to-close race.
