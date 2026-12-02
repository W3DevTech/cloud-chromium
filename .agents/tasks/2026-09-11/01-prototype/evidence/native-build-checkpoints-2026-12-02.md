# Hosted native build interruption and recovery

## Six-hour run at 9e4274d

On December 2, both jobs in the build-only paired workflow reached the hosted job deadline. The expected outputs were the packaged arm64 development app with native tests and the packaged Linux worker. Neither job produced a verified package. Both jobs were canceled at 08:05 UTC.

| Platform | Last reported native build step | Result |
| --- | --- | --- |
| GitHub-hosted arm64 macOS | 16,103 of 57,541, compiling a C++ object | Canceled during compilation |
| GitHub-hosted Ubuntu | 34,083 of 68,462, archiving a static library | Canceled during compilation |

The counts are the final progress lines from the build logs. They do not measure feature completion. The outer revision was `9e4274d044a3b4d20bf4474a460954eae6d485d4`. To inspect the terminal records, run `gh run view 46792334889 -R W3DevTech/cloud-chromium --json jobs,conclusion,headSha`. [Mac build log](https://github.com/W3DevTech/cloud-chromium/actions/runs/46792334889/job/143157643364) · [Linux build log](https://github.com/W3DevTech/cloud-chromium/actions/runs/46792334889/job/143157642984).

## Linux checkpoint replay

On the approved Linux machine, the recovery helper archived a real Siso output for native fork `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`. The outer manifest recorded `c47dc5b` plus the build recipe file digests. Source and output paths mirrored the hosted Linux job. The target was `obj/base/base/unsafe_shared_memory_region.o`.

| Operation | Expected and observed | Exit |
| --- | --- | ---: |
| GN generation and initial Siso target build | 37,201 GN targets generated. The build completed 816 steps in 4m08s. | 0 |
| Checkpoint create | 3,148,506,346 bytes of build output archived into 545,485,953 compressed bytes | 0 |
| Restore to absent output directory, run GN, then restore matching timestamps | 21,210 matches, 16,176 restored timestamps, zero missing entries | 0 |
| Resume the same Siso target | Four generated actions and 1,245 skips. The target C++ object was reused. | 0 |
| Restore after editing only the acceptance workflow | Compatible recipe accepted | 0 |
| Restore after editing the Linux build recipe | Incompatible recipe rejected before creating the output directory | 1 |

The command sequence was `gn gen`, Siso build, `chromium-build-checkpoint.py create`, `restore`, `gn gen`, `retime`, then the same Siso target again. The job-wide deadline supervisor also interrupted a controlled local build process group and wrote an incomplete marker. Detailed build, retime and rejection logs are retained under `/data/cc-final-public-siso/`. Hosted restore on Linux and macOS and completion of the full fork packages require separate workflow evidence.

The earlier six-hour build for both platforms ended on December 2 without producing packages. Linux reached 27,980 of 71,982 actions and macOS reached 16,404 of 66,746. GitHub recorded both jobs as cancelled. The subsequent checkpoint-enabled run started both native compilers. [Earlier build](https://github.com/W3DevTech/cloud-chromium/actions/runs/46801482533) · [Checkpoint-enabled build](https://github.com/W3DevTech/cloud-chromium/actions/runs/46842326419).

## Resolved Linux dependencies

On the approved x86_64 Linux machine, pinned depot_tools commit `55a39e603bee1ad299545508bc96e2a5d29d3cc4` ran `gclient revinfo --actual --output-json=dependency-revisions.json` against the populated checkout of fork revision `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`. The command exited 0 with 249 entries. A fresh public gclient configuration pointing to the same populated source returned the same entries after sorting both JSON objects with `jq -S .` and comparing them with `diff -u` (exit 0). This checked the public configuration against one populated checkout. The earlier `gclient revinfo --snapshot` attempt failed while resolving the conditional private dependency `src/agents/internal`. The public handoff uses the enabled dependency report. [Resolved dependencies](native-linux-deps-2026-12-02.json).


On December 2, a fresh GitHub-hosted Ubuntu 24.04 runner executed the native source and dependency setup block verbatim from the public README at `1e96a24`. It fetched the pinned fork and depot_tools, applied the published patch, completed the full public dependency sync and hooks, and exported its actual dependency map. The job exited 0. Comparing the downloaded JSON object against the approved Linux machine's committed map found 249 entries on both sides, zero additions or omissions, and zero differences in their values. The Ubuntu step ended before native compilation. [Independent Ubuntu reproduction](https://github.com/W3DevTech/cloud-chromium/actions/runs/46862088925/job/143393744064).

The Apple Silicon runner completed the same README block at 10:57 UTC, exit 0. It used Xcode 26.6 (17F113) with macOS SDK 26.5. Its public dependency map contains 240 enabled entries with the same pinned Chromium revision. Compared with Ubuntu, 37 keys are Mac-only, 46 are Linux-only and nine shared keys resolved to different values. Compare subsequent builds on the same host platform. These two clean syncs verify the published setup through hooks and dependency inventory. The separately running package jobs compile Chromium. [Apple Silicon reproduction](https://github.com/W3DevTech/cloud-chromium/actions/runs/46862088925/job/143393743721) · [Resolved Mac dependencies](native-macos-deps-2026-12-02.json).

## Hosted Linux continuation, 18:52 UTC

At outer revision `0766fb4157130779d9f55f9cabc585896caf44e0`, the Ubuntu 24.04 job resumed the earlier checkpoint and attempted to build the Linux fork package. At 18:48:51 UTC the job supervisor stopped compilation after its 17,932-second build budget and returned 124. Checkpoint creation and upload both succeeded. The job ended with a failure and produced no installable Linux package. The saved output belongs to the older native source revision. [Linux build log](https://github.com/W3DevTech/cloud-chromium/actions/runs/46895505562/job/143510683395).

The checkpoint contains 10,648,010,653 bytes of output in a 2,347,561,727-byte compressed archive. GitHub reports artifact ID `15640792552`, ZIP size 2,347,565,121 bytes, digest `sha256:4035c044592c88f907e51266c0a0fbe0ee80d4aa47a9e12492be47c2f330581c` and expiry 2026-12-03 at 18:50:56 UTC. These values come from the job log and the run's artifacts API. [Workflow run and artifact](https://github.com/W3DevTech/cloud-chromium/actions/runs/46895505562).
