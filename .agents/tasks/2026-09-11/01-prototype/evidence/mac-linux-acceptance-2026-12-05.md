# Signed-in Mac-to-Linux acceptance, December 5, 2026

All six product journeys passed in the same GitHub Actions run. The signed-in
client ran on hosted Apple Silicon in MacCloud `westus` and the sandboxed worker
on Ubuntu 24.04 in Azure `westus3`. Both connected outbound over WireGuard
through the approved Linux machine. The Mac used its own Keychain and activated
the separate profile window for each selected local Space.
[Workflow](https://github.com/W3DevTech/cloud-chromium/actions/runs/47523699153) ·
[Mac journey log](https://github.com/W3DevTech/cloud-chromium/actions/runs/47523699153/job/145686838671) ·
[Worker checks](https://github.com/W3DevTech/cloud-chromium/actions/runs/47523699153/job/145686838618)

## Inputs and reproduction

| Input | Revision or verified identity |
| --- | --- |
| Acceptance checkout | `b50d4d7812aff4d09fc46af4f45b6292f754c74e` |
| Mac build | Run `47504981112`, outer `6364d5361f574721912aa51d9515cab3ed6d35b7`, app ZIP SHA-256 `03393166f5b5842e88a2a4d5f84a21b5127dca7d5b5e268dc719dd9d517089b2` |
| Linux build | Run `47478543313`, outer `3122c11cf850024a14a9fc9efab7744fd0dd9cd5`, worker executable SHA-256 `b4615a035266d36e9d973c9cb9358563fdb11a0bc4953168a6ade4745c0df17b` |
| Chromium fork and patch | `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1` and SHA-256 `8c204e534b98707c3d67e4708291bb104a4081b815bcc0988c99d186dc5fb2cf` |

Use the [repository instructions](../../../../../README.md#mac-to-linux-acceptance)
to provision the relay and build or select verified packages. The dispatched
command below is reproducible with the recorded packages while GitHub retains
them. After expiry, rebuild from the listed revisions and use the new producer
run IDs. Native dependency maps, compiler settings, signing status, clean
checkout checks and the Task CLI reproduction are in the [handoff record](V3-handoff-2026-12-05.md).

```sh
gh workflow run mac-linux-acceptance.yml --repo W3DevTech/cloud-chromium --ref main \
  -f mac_build_run_id=47504981112 -f linux_build_run_id=47478543313 \
  -f build_only=false -f worker_network=native-wireguard \
  -f network_change_check=true -f viewer_network_profile_check=true
```

## Expected and observed results

| Journey | UTC | Observed behavior | Exit |
| --- | --- | --- | ---: |
| Native viewer and worker restart | 13:20:17–13:26:26 | Viewer input, clipboard and file operations passed. The same Space recovered across a network route change and worker restart. | 0 |
| Atomic local-to-worker move | 13:26:33–13:26:56 | The Mac moved an ordinary source tab to the worker and replayed the receipt idempotently. | 0 |
| Product HTTPS acceptance | 13:26:56–13:28:25 | The same SDK/CLI Task ran over HTTPS and preserved human pages and the kept Task tab. A separate CLI process used the OS credential store and logout revoked its session. | 0 |
| Native cross-Space drag | 13:28:32–13:30:35 | Physical reorder and keyboard close preserved the other tab and window. Cancel kept the source in A with no copy in B. Confirm reopened the URL in B's isolated profile and retained A. | 0 |
| Two native Spaces and browser restart | 13:30:35–13:34:47 | A and B restored separate profiles and memberships. Trusted input followed the selected human-owned window. Old credentials and human-owned SDK commands were denied. Regrant in B allowed fresh observation and navigation. | 0 |
| Registered local-to-Cloud transfer | 13:34:47–13:36:12 | The ordinary tab moved through the native product surface, including the unsaved-changes choices and destination-account checks. | 0 |

The initial seven input-to-visible samples measured **508 ms median and 650 ms
p95**, within the 1,000 ms p95 target. With 1,024 kbit/s bandwidth, 50 ms
added delay and 0.5% configured loss, the measurements were **707 ms median
and 728 ms p95**. The shaped path carried 1,899 packets and dropped five.
The live viewer reconnected after the WireGuard route change in 2,842 ms,
and TLS checks succeeded on both routes. These are measurements from this run.

Both headless and Xvfb worker checks captured 12 distinct images in 12
packets. The renderer seccomp and no-new-privileges checks passed in both
modes. Both Spaces opened with their own named profile volumes, rejected
exchanged volumes before launch, and reopened after their original volumes
were restored. Across 111 worker samples, observed maxima were 32 Chromium
processes, 5,331,952 KiB summed RSS and 51.26 cumulative CPU seconds.

## Evidence integrity

The approved Linux machine compared GitHub's artifact digests with downloaded
bytes. It checked the six journey timestamps and exit statuses against the
tested revision, read the physical input assertions from the Mac job log,
recomputed the reported latency percentiles from the samples and cross-checked
the worker binary and profile-volume identity. The Mac build's 15 native
cases, including restart setup and post-restart execution, are documented
[separately](V3-handoff-2026-12-05.md#mac-native-suite-passes-on-the-drag-margin-revision).

| Artifact | ID | GitHub archive SHA-256 |
| --- | ---: | --- |
| Journey receipts, network, latency and resource data | 15934978618 | `63ad6847960cbbb808f46c54229fd7f42010b71719c6a85570ba4fa89e0703eb` |
| Host placement | 15935281236 | `406604a0add8db235df59dff1d97ed77fe0bf7e3ca897b4a7076f9590331550f` |
| Profile volumes | 15935053726 | `27b8ff7e31c5b721e48c0c334ccc11988411c697ceb3abff5e6a132cb802ff7d` |
| Worker rendering | 15934348825 | `97f615f08ce2f3d0462a17e1ee15d8419226032201facf9cd55ee8f0b234e338` |

After the workflow concluded, the approved Linux machine verified that the
relay container had been removed and the GitHub environment contained neither
per-run tunnel secret. Both counts were zero at 13:39 UTC.

## Evidence by prototype key result

| Result | Verified scope | Evidence |
| --- | --- | --- |
| F1 | Clean bootstrap, fork gitlink and pinned dependency maps | [Build checkpoints](native-build-checkpoints-2026-12-02.md), [handoff](V3-handoff-2026-12-05.md) |
| F2 | Apple Silicon development build, launch, visible fixture and native suite | [Mac package and tests](V3-handoff-2026-12-05.md#mac-package-from-the-checkpoint-continuation) |
| F3 | Linux fork, fixture capture and sandboxed rendering | [Hosted worker](https://github.com/W3DevTech/cloud-chromium/actions/runs/47523699153/job/145686838618) |
| S1 | Independent same-origin cookies, localStorage, IndexedDB and service-worker/cache state across local profile restart | [Mac profile restart suite](V3-handoff-2026-12-05.md#mac-native-suite-passes-on-the-drag-margin-revision) |
| S2 | Trusted input in A during SDK navigation in B, with focus and Space boundaries preserved | [Signed-in Mac log](https://github.com/W3DevTech/cloud-chromium/actions/runs/47523699153/job/145686838671) |
| S3 | Takeover fences queued and stale work, A remains usable, fresh observation permits regrant | [Mac journeys](#expected-and-observed-results), [Linux trusted input](S3-post-takeover-human-input-linux-2026-12-03.md) |
| S4 | Ownership-safe close, Task finish, drag, transfer and restart | [Close and finish checks](S4-S5-V1-crosswalk-2026-12-05.md), [Mac drag and restart](#expected-and-observed-results) |
| S5 | Primary vertical navigation, labels, keyboard, resize, collapse and per-Space restoration | [UI checks by platform](S4-S5-V1-crosswalk-2026-12-05.md), [Mac suite](V3-handoff-2026-12-05.md#mac-native-suite-passes-on-the-drag-margin-revision) |
| A1 | Separate CLI processes resume a Task and its pages, stale live references expire on restart | [Task CLI](V3-sdk-task-cli-linux-2026-12-05.md), [restart and recovery](V2-negative-and-recovery-2026-12-04.md) |
| A2 | DOM, frame and coordinate actions, waits, files, popups, dialogs and stale references on a real fork | [SDK fixture outcomes](A2-sdk-verified-2026-12-01.md) |
| A3 | Foreign-Space, stale lease and unauthorized raw/evaluate requests denied, native input scoped | [Negative suite](V2-negative-and-recovery-2026-12-04.md), [Mac journey log](https://github.com/W3DevTech/cloud-chromium/actions/runs/47523699153/job/145686838671) |
| A4 | Same Task script on local and worker runtimes, user and kept tabs survive finish | [Support matrix and CLI example](prototype-support.md), [product HTTPS journey](#expected-and-observed-results) |
| I1 | Project Go Dex public-client PKCE login, native credential storage, logout and revocation | [Operator issuer acceptance](I1-hosted-operator-dex-2026-12-05.md) |
| I2 | Team membership and explicit Space permission enforcement for guessed IDs, streaming, export and runtime attach | [Two-team tests](i2-v2-cross-team-linux-2026-12-01/README.md) |
| I3 | Scoped worker credentials, audience/expiry, membership and logout revocation | [Worker reattach](WP-05-WP-06-worker-reattach-2026-12-01.md), [negative checks](V2-negative-and-recovery-2026-12-04.md) |
| C1 | Distinct Space profiles, artifacts and authority, wrong volumes rejected | [Worker isolation](WP-06-product-worker-space-isolation-2026-12-01.md), [volume results](#expected-and-observed-results) |
| C2 | Persisted storage, interrupted Tasks, single writer and refreshed handles on worker recovery | [Linux restart](native-login-restart-linux-2026-12-02.md), [negative checks](V2-negative-and-recovery-2026-12-04.md) |
| C3 | Reconnect to surviving Space, obsolete epochs and replaced-runtime credentials rejected | [Reattach](WP-05-WP-06-worker-reattach-2026-12-01.md), [Mac journeys](#expected-and-observed-results) |
| C4 | Hosted identity, isolation and reconnect, with actual placement, rendering, persistence and resource measurements | [Worker and location results](#expected-and-observed-results) |
| R1 | Native viewer controls, input, reconnect, scoped takeover and measured latency | [Mac journeys and latency](#expected-and-observed-results), [transport limitations](R1-transport-decision.md) |
| R2 | Explicit clipboard and file operations, byte equality, per-Space routing, size limits and access denial | [Mac clipboard and file checks](prototype-support.md), [negative suite](V2-negative-and-recovery-2026-12-04.md) |
| R3 | Destination readiness, account preservation, conditional local close, cancellation and replay | [Atomic and native transfer journeys](#expected-and-observed-results) |
| V1 | Full signed-in Mac-to-Linux journey with local UI and team-isolation checks | [Six journeys](#expected-and-observed-results), [UI crosswalk](S4-S5-V1-crosswalk-2026-12-05.md), [operator issuer](I1-hosted-operator-dex-2026-12-05.md) |
| V2 | Negative and recovery suite, including stale credentials, runtime loss, duplicate writers, tab preservation and log review | [Negative suite](V2-negative-and-recovery-2026-12-04.md) |
| V3 | Identified packages, build/update/launch instructions, limits, Task CLI example and reproduced critical journey | [README](../../../../../README.md), [handoff](V3-handoff-2026-12-05.md), [CLI reproduction](V3-sdk-task-cli-linux-2026-12-05.md) |
