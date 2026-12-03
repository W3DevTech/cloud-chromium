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

### Why the Linux continuation repeated C++ actions

On the approved Linux machine, the manifests from runs `46842326419` and `46895505562` matched on every build identity field, including the native source, compiler tools and recipe. The saved output grew by 2,927,049,798 bytes. Comparing the object paths and command hashes in the two archived `.ninja_log` files found 17,092 repeated object outputs, all with the same command hash, and 11,806 newly logged object outputs. Across concurrent actions, the Ninja duration fields sum to 9,764 seconds for repeated objects and 59,495 seconds for the newly logged objects. These sums count overlapping execution time. The hosted compiler cache separately reported 16,918 hits and 11,834 misses. [Job log](https://github.com/W3DevTech/cloud-chromium/actions/runs/46895505562/job/143510683395).

Joining the resumed `siso_explain` entries to the repeated object paths identified 15,843 objects with a dirty dependency. Of these, 10,565 cited the generated `base/debug/debugging_buildflags.h` and 1,886 cited PartitionAlloc's generated `buildflags.h`. Siso reported that both headers were older than their respective Python generators in the new checkout by approximately five hours and nine minutes. The primary generator `build/write_buildflag_header.py` has no entry in the original exported Siso file state, so the existing timestamp restoration loop skipped it. Another 996 repeated objects cited V8's generated bytecode list. The original 40,959,344-byte Siso dependency log is an exact byte prefix of the resumed log. This identifies a cause of repeated compilation while preserving the original job failure and the remaining unexplained actions.

The comparison used a read-only archive extraction of `.ninja_log`, `.siso_deps`, `.siso_fs_state` and `siso_explain`, the pinned Siso filesystem export and path joins over the two Ninja logs. The archived dependencies were parsed as Ninja deps version 4, including verification of every path record's index checksum. All comparisons exited 0.

## Hosted Apple Silicon continuation, 19:32 UTC

On the GitHub-hosted arm64 Mac, outer revision `a0d342e775721a97863e8f452119046421cb269b` resumed the original checkpoint. The build supervisor interrupted Chromium compilation at 19:24:27 UTC to leave time for upload. It returned 124. GitHub recorded job failure after the checkpoint upload and no installable app was produced. The final compiler cache report listed 3,988 hits and 2,030 misses. [Mac build and checkpoint log](https://github.com/W3DevTech/cloud-chromium/actions/runs/46901208894/job/143531013097).

The approved Linux machine downloaded artifact `15644651439` (1,623,888,393 bytes, expires December 3 at 19:29:45 UTC), verified ZIP SHA-256 `637d9193ec272458d49601eec9f8f963049e4013495e9c20726bf324a80139ed` against GitHub and checked the inner archive against manifest SHA-256 `8f535af8cb053c640b02026877813e71108623f3923a1c32ac4329405ae45338`. The archive contains 7,232,578,547 bytes of build output. All digest and identity comparisons exited 0.

### Apple linker command changes across runner checkouts

The resumed browser invocation logged 6,017 distinct object outputs. Comparison with the first archive found 4,041 repeats with matching object command hashes and 1,976 new paths. Of the repeats, Siso identified 1,748 as older than Perfetto's generated track descriptor header and 1,012 as older than V8's generated bytecode list. Both headers had identical SHA-256 contents across the two Siso filesystem exports, with newer modification times on the second runner.

Six lines changed across the two archived `toolchain.ninja` files. In all six, Apple's integer `TOOL_VERSION` went from `1796200844` to `1796221599`. Replacing that field alone made the files byte-identical. The top-level GN graph, GN args and target-specific Perfetto generator graph also matched byte-for-byte. Siso explicitly reported a changed command for the Perfetto generator executable. The two states show its command hash changed while its edge hash and binary digest remained equal. Chromium's pinned Apple toolchain computes this version from the checkout mtime of its Python linker driver. [Pinned Apple toolchain](https://github.com/W3Dev/chromium/blob/f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1/build/toolchain/apple/toolchain.gni).

Candidate `907e58e` restores the verified driver version before GN runs. On Linux, Chromium's pinned `get_tool_mtime.py` reproduced the expected versions from both genuine Mac graphs. Four checkpoint regression tests passed, including leaving a changed driver fresh and declining an ambiguous graph. These checks cover checkpoint handling. A separate hosted arm64 run exercises a fresh Chromium GN graph with an unchanged driver, a retimestamped copy, and a changed driver. [Hosted GN regression](https://github.com/W3DevTech/cloud-chromium/actions/runs/46956451859).

### Verified checkpoint repairs on public main

On December 2, the arm64 macOS 26 job ran Chromium's real GN generator four times against the release source, with 37,141 targets from 5,000 files each time. The baseline command graph hash was `9a6bbcb6457045cfc10f66d5891697128b91698eccde7846c8945c80b3cf9fc4`. Retimestamping the driver changed the graph hash to `6b1e7759c80405bd4ef102f1461bd03baa8ef05b14b55c705e0842de31d199ae`. Restoring the version of the identical driver reproduced the complete baseline hash. After the driver contents changed, the repair left its newer timestamp in place and the graph retained the second hash. The job exited 0. [Hosted GN regression](https://github.com/W3DevTech/cloud-chromium/actions/runs/46956451859/job/143732048117).

The combined reader is on public main at `ffe438d`. Its checkpoint regression suite ran on the approved Linux machine against the pinned Siso installation, four tests passed in 7.392 s. The Linux tests exercised unchanged and changed generator content, an empty build input, GN subgraphs and fresh non-checkpoint use. The unchanged generator preserved the generated header bytes and timestamp. Changing the generator regenerated the header and changed the linked miniature program's result from 42 to 99. Reading the two actual Linux checkpoint graphs from runs `46842326419` and `46895505562` found both generated headers in their toolchain subgraphs; both archives had identical header digests. A completed Chromium package is still required to measure full-build savings.

The macOS and Linux build scripts, native patch, gitlink and package-verification helpers match those in the running release build at `41bc432`. The package provenance check permits that source revision across this exact checkpoint reader change. A local fixture using the real Git revisions accepted both platform recipes and rejected each of four mutations on both platforms: an unapproved reader, a changed native patch, a changed platform build recipe, and a different source revision. The fixture supplied synthetic successful job metadata; actual package acceptance still requires GitHub to report successful build jobs and supply matching packages. [Public reader and package verification](https://github.com/W3DevTech/cloud-chromium/commit/ffe438d).

### Release build budgets and continuation

On December 2, the paired build of `41bc432346f309a4a2e12201fe0343e4df4b8514` reached both time budgets. The Ubuntu build stopped at 46,955 actions complete, zero compiler failures and 3,751 actions remaining. The final Mac browser build reported 6,593 actions complete, zero compiler failures and 36,673 remaining after the earlier resource and targeted compilation stages. Both commands exited 124. GitHub stored Linux checkpoint artifact `15660592443` (2,541,404,166 bytes) and Mac checkpoint artifact `15659279223` (1,638,818,977 bytes). No packaged journey executed. [Paired build and artifacts](https://github.com/W3DevTech/cloud-chromium/actions/runs/46931809572).

The next paired workflow selected both checkpoints and the keyboard-focus correction at `4ac35b1f24eaa4e56619bae35876d8b8818ebc2c`. [Build continuation](https://github.com/W3DevTech/cloud-chromium/actions/runs/46984938979).

The approved Linux host downloaded both archives and recomputed their inner SHA-256 digests. Both manifests matched the expected platform, original run, outer revision, byte count and hash. Ubuntu contained 2,541,400,772 compressed bytes (`e7914887f90ff81ef46fd897bd1be08acb690bf4215868e05e73f3c3e9d0627a`), and macOS contained 1,638,815,832 (`2565df5fb0e6a9553be44046cf832b7a69ef971d0d335f0a5b2c292128178b6a`). Both manifests describe in-progress builds.

Comparing Mac archive members explains why the latest action count alone gives an incomplete picture. The archive from run `46901208894` contained 23,122 unique object-file paths. Its successor contained 23,376. Of those, 669 paths were new, and 415 earlier paths were absent. The successor's Ninja log listed 6,271 distinct object paths. On Linux, comparing the Ninja logs from runs `46895505562` and `46931809572` found 28,898 and 36,867 distinct object paths respectively, with all earlier paths present. These counts describe the archived work and do not estimate the time to link either browser.

The Linux continuation passed GitHub artifact provenance and download, then rejected the build identity before extraction. The manifest came from Ubuntu image `20261122.23.1`. The new job ran on `20261129.29.1`. Linux identity includes a hash of installed package versions, and the rejection message did not enumerate which fields differed. No replacement checkpoint was created by this failed attempt. [Failed Linux job](https://github.com/W3DevTech/cloud-chromium/actions/runs/46984938979/job/143835961474).

The follow-up workflow starts Linux separately while the Mac job continues. It restores only when the image version matches, subject to all existing identity checks. On a changed Ubuntu image it builds from clean source. The workflow passed actionlint, and shell checks with the actual prior manifest exercised both image branches and rejected conflicting dispatch inputs. [Independent Linux build](https://github.com/W3DevTech/cloud-chromium/actions/runs/46987461213).

Comparing the archived Siso state immediately before and after the `41bc432` build gives a second measure of repeated work. On Linux, 17,009 of 24,466 object entries common to both states changed modification time. All common entries retained their content, command and dependency hashes. The earlier dependency trace linked 10,565 objects to the debugging buildflags header and 1,886 to the PartitionAlloc buildflags header. That build predated the timestamp repair for the two generator scripts. Whether that repair also prevents the separate bytecode-generator relink is unverified.

On macOS, 3,947 of 21,144 common object entries changed modification time while retaining the same content, command and dependency hashes. Three SPIRV headers, two transport-security headers and one V8 generated source also retained their content after regeneration. Their inputs were already newer than the outputs in the predecessor checkpoint. The transport-security generator stayed unchanged, while V8 rebuilt its snapshot tool with identical content. The evidence supports completing those stale build steps. No additional timestamp override was applied.

## Hosted Ubuntu package built, browser verification failed

The Ubuntu 24.04 job in run 46987461213 finished the Linux fork build. Its packaged Chrome reported Chromium 155.0.8052.0, SHA-256 `ef2b1757b36b7c46cd8cafe269dcafefdddbcfc540753a047fb60a1d2b971743`. A fresh Go Dex issuer started. On December 3 at 02:48 UTC, `bash scripts/verify-linux.sh "$RUNNER_TEMP/verified-linux"` reported exit 0 for TypeScript, outer tests and identity, and exit 1 for the real-browser group. The public verification artifact contains the group status, revision and executable digest. The failing assertion was not retained, and this run did not publish its worker package. [Hosted Ubuntu job](https://github.com/W3DevTech/cloud-chromium/actions/runs/46987461213/job/143845009076).

Subsequent builds upload the completed package before running the browser suite. Acceptance still requires a successful verification job before reusing a package. On a failed test group the workflow now publishes the tracked test path and stack location. A local replay against a real failed Bun run recovered `services/control-plane/test/chromium-transfer-real.test.ts:113:44` without including assertion data or fixture contents.

## December 3 Apple Silicon checkpoint and paired continuation

The Apple Silicon package build at outer revision `4ac35b1f24eaa4e56619bae35876d8b8818ebc2c` stopped at its time reserve with exit 124. Siso recorded 1,344 completed actions and zero failed actions in the interrupted build. It saved and uploaded the checkpoint before the job ended. The run did not produce the Mac application. [Mac build job](https://github.com/W3DevTech/cloud-chromium/actions/runs/46984938979/job/143835961978).

On the approved x86-64 Linux host, `gh run download 46984938979 --repo W3DevTech/cloud-chromium --name chromium-build-checkpoint-macos` exited 0. The archive's SHA-256 `699204d4c0feef35e2156d72899f7f34d9b665a59c5082a0fc3740f313e78778` and size of 1,727,243,587 bytes matched the manifest. The manifest identified runner image `20261123.0526.1`, the expected outer revision and 7,656,968,337 bytes of output.

A streaming tar member comparison against checkpoint run `46931809572` found 24,588 object paths, including all 23,376 prior paths and 1,212 additions. Of the 46,527 objects in the earlier Mac application's Ninja dependency graph, 24,350 were present. Both existing 600-object compiler-cache shards still covered absent paths. These counts measure archived object paths. Relinking, browser-test dependencies and changes to individual compile commands also affect time to a verified package.

The paired workflow started at 03:36 UTC on December 3 at outer revision `65d71fdc58b9cd97e911c5080ca250e04047550a`. It selected Mac checkpoint `46984938979` and Linux checkpoint `46931809572`. Both build jobs acquired their own hosted runners. [Paired continuation](https://github.com/W3DevTech/cloud-chromium/actions/runs/47028945001).

### Crashpad compilation repeated across Mac checkpoints

The earlier job logged successful compilation of 91 Crashpad objects which the next job started again. All 91 paths were absent from both independently inspected checkpoint archives. The prior Siso state contained 94 Crashpad objects, 45 Ninja files, four libraries and 16 generated C sources and headers. The checkpoint writer excluded every path with a component named `crashpad`, including those compiler outputs. The two jobs used different source patches; the missing archive members can be determined directly from both tar listings. [Earlier build](https://github.com/W3DevTech/cloud-chromium/actions/runs/46931809572/job/143642228779) · [Subsequent build](https://github.com/W3DevTech/cloud-chromium/actions/runs/46984938979/job/143835961978).

At revision `064c87c` the writer keeps regular compiler and generator products under the exact Crashpad output directories. On the approved Linux x86-64 machine, `CLOUD_CHROME_TEST_CHROMIUM_SOURCE=/data/code/cloud-chromium/deps/chromium python3 infra/ci/test-chromium-build-checkpoint.py` passed all five tests (exit 0), including the GN/Siso miniature and a case that rejects runtime dumps and links. The updated checker accepted the recorded Mac and Linux checkpoint recipes. Package reuse controls using a simulated successful GitHub job and real Git revisions accepted both platforms at `65d71fd` and rejected the earlier Mac with a different source patch. The current paired workflow was already running when this change landed. Savings need measurement on a checkpoint produced with the updated writer.

### Ubuntu continuation rejected before compilation

On December 3 at 03:49 UTC, Ubuntu job `143988746011` on outer revision `65d71fd` completed dependency sync and then exited 1 during checkpoint restoration. The recorded error was `checkpoint differs from the verified source or build recipe`. The output directory did not exist for the subsequent checkpoint-save step. Compiler statistics recorded zero requests. The run did not reach browser verification, and the log did not identify which identity field differed. The earlier real-browser failure applies to a separate completed Linux build. [Ubuntu job](https://github.com/W3DevTech/cloud-chromium/actions/runs/47028945001/job/143988746011).

A fresh Ubuntu package build started on outer revision `7d137f0` using `build_only=true`, `linux_build_only=true` and no checkpoint input. Its native source matches the active Mac package job. The worker must still pass the real-browser and Dex checks before the two packages can run together. [Independent Linux build](https://github.com/W3DevTech/cloud-chromium/actions/runs/47030817815).

Comparing the dependency installation logs shows that the checkpoint producer installed `libsqlite3-dev` 3.45.1-1ubuntu2.11, `libssl-dev` 3.0.13-0ubuntu3.17 and `libasound2-dev` 1.2.11-1ubuntu0.5. The restoring job installed 3.45.1-1ubuntu2.12, 3.0.13-0ubuntu3.18 and 1.2.11-1ubuntu0.6 respectively. The reader hashes the full installed package inventory. Those observed development-package updates explain why using the old compiled objects would require additional verification. The failure log did not print a field-by-field comparison. The replacement build uses a fresh output directory and retains the original package-identity check. [Checkpoint producer](https://github.com/W3DevTech/cloud-chromium/actions/runs/46931809572) · [Restore attempt](https://github.com/W3DevTech/cloud-chromium/actions/runs/47028945001/job/143988746011).
