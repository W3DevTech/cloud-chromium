# Hosted native package build with sccache

On December 2, 2026 UTC, GitHub Actions built revision `45a3cea1ca7110d61fc9d09b6e3b526e70830d80` on Ubuntu x86_64 and macOS arm64. The workflow invoked `bash infra/ci/build-linux-fork.sh` and `bash infra/ci/build-macos-fork.sh`, respectively. Each job was expected to build Chromium and publish its verified package. Both reached the six-hour execution limit during `autoninja ... chrome`. GitHub recorded each job as cancelled and skipped the hosted worker and acceptance jobs. The run produced zero artifacts. [Run and timeout annotations](https://github.com/W3DevTech/cloud-chromium/actions/runs/46823921549).

| Final logged observation | Linux | macOS |
| --- | ---: | ---: |
| Job started, UTC | 06:20:58 | 06:20:57 |
| Job marked complete, UTC | 12:23:40 | 12:24:56 |
| Last Siso build line | 27,679/72,918 | 17,034/67,300 |
| Compiler requests | 22,826 | 20,634 |
| Cache hits | 2,416 | 1,819 |
| Cache hit rate | 10.59% | 8.82% |
| Cache misses | 20,406 | 18,811 |
| Successful cache writes | 16,692 | 15,680 |
| Cache write errors | 3,714 | 3,131 |
| Cache read errors | 0 | 0 |

The counters come from the final sccache report on each runner. Siso updates its build graph as it runs, so the final action counters do not measure project completion. The Mac compiler completed the sidebar browser-test object at 07:25:56 UTC before starting the full browser target. The run did not link or execute that test. [Linux job log](https://github.com/W3DevTech/cloud-chromium/actions/runs/46823921549/job/143264182617) · [Mac job log](https://github.com/W3DevTech/cloud-chromium/actions/runs/46823921549/job/143264183195).

Run `46842326419` separately builds the same native patch with a five-hour budget for build work and an hour reserved for a resumable checkpoint. A successful restore and a verified package each require their own job evidence. [Checkpoint-enabled run](https://github.com/W3DevTech/cloud-chromium/actions/runs/46842326419).

## First hosted checkpoints

On December 2 both jobs at `d689123a87b0e8f16b6f2af3b9b83400511805a3` interrupted native compilation at the configured five-hour deadline. Each build wrapper recorded `job_deadline_checkpoint_reserve` and exited 124. Both checkpoint creation and artifact upload steps then succeeded. These artifacts contain partial Siso build outputs.

| Observed result | Ubuntu x86_64 | Apple Silicon macOS |
| --- | ---: | ---: |
| Last logged Siso action counter | 29,695/71,537 | 17,667/66,989 |
| Compiler cache hits / misses | 15,983 / 8,297 | 15,417 / 5,823 |
| Checkpoint output bytes | 7,720,960,855 | 6,943,421,870 |
| Uploaded artifact bytes | 1,595,606,369 | 1,553,442,529 |
| Artifact ID | 15610526511 | 15611621582 |
| Upload completed, UTC | 13:35:41 | 13:44:16 |

The jobs invoked `infra/ci/chromium-build-checkpoint.py create` separately for Linux and macOS. A restore must verify the producing main-branch run, native source, toolchain, and build recipe before Siso continues. [Linux build log](https://github.com/W3DevTech/cloud-chromium/actions/runs/46842326419/job/143325808112) · [Mac build log](https://github.com/W3DevTech/cloud-chromium/actions/runs/46842326419/job/143325808597).

Both artifact provenance checks passed after the source run concluded. The next paired build requested these two checkpoints at revision `0766fb4`. [Restore and continuation run](https://github.com/W3DevTech/cloud-chromium/actions/runs/46895505562).

### Restoring the first checkpoints

On December 2, the Ubuntu job in `46895505562` verified and extracted its checkpoint, regenerated GN output, and resumed native compilation. Siso matched 167,902 file timestamps and restored 167,410. Its resumed log also recompiles at least one object already present in the archive. The timestamp counts do not measure how much compilation was reused. [Ubuntu continuation log](https://github.com/W3DevTech/cloud-chromium/actions/runs/46895505562/job/143510683395).

The same run's Mac job passed provenance and build-identity checks, then exited 1 during archive validation on `sdk/xcode_links/MacOSX.platform`. The real archive contained three absolute links under that generated directory for the platform, SDK and Xcode toolchain. Chromium's pinned `mac_sdk.gni` invokes `sdk_info.py` during GN generation to recreate them from the locally selected Xcode installation.

Revision `a0d342e` omits those generated Mac links when extracting, while retaining path, size, link, checksum and source/toolchain checks. An extraction rehearsal on Linux used the actual 1,553,439,384-byte Mac archive (SHA-256 `e9723447c13fae298542da6ed111eee3c1fb2df820f04f60570cc55b7688e0b5`). It substituted the recorded Mac build identity for the unavailable local toolchain. All seven required build metadata files were recovered and the Xcode link directory was empty. Separate controls rejected link descendants, other external links, the same links in a Linux archive, and a mismatched native patch or helper digest. The new hosted run repeats the real Apple Silicon toolchain and source checks. [Mac failure](https://github.com/W3DevTech/cloud-chromium/actions/runs/46895505562/job/143510683760) · [Mac retry](https://github.com/W3DevTech/cloud-chromium/actions/runs/46901208894).

On December 2 the Apple Silicon retry at `a0d342e775721a97863e8f452119046421cb269b` ran the build wrapper against the checkpoint from run `46842326419`. The expected milestone was verified extraction followed by Siso build actions. At 14:42:01 UTC the helper reported successful restoration on the Mac. At 14:44:38 Siso matched 203,664 files and restored 203,124 timestamps, with 6,874 skipped and 114 missing. The live log recorded further native actions at 15:19:55. The job was in progress at inspection. Package creation, launch and native tests have separate result gates. [Hosted retry log](https://github.com/W3DevTech/cloud-chromium/actions/runs/46901208894/job/143531013097).

### Restoring across the sidebar patch change

On December 2 the approved Linux machine tested checkpoint reader `f9471e4` against the pinned Chromium checkout. The command below ran three tests in 6.926 seconds and exited 0.

```sh
CLOUD_CHROME_TEST_CHROMIUM_SOURCE=/data/code/cloud-chromium/deps/chromium \
CLOUD_CHROME_TEST_TMPDIR=/data \
python3 infra/ci/test-chromium-build-checkpoint.py
```

A pinned Siso, clang++ and lld build changed a header while preserving its byte length. After restoration, Siso rebuilt its dependent object and the linked executable printed `new 7`. The unrelated object retained its digest and modification time. The suite also exercised same-patch restoration with an older helper and rejected unexpected source and build-recipe changes.

A separate disposable checkout used the original helper at `d689123` to create a Linux-format checkpoint for a miniature Siso target. The reader from `f9471e4` reported the old patch SHA-256 `b0976a0b766670cc4a98d0aab5e40514def5fb7642145b68cdeff1234b5ef56b` and restored the checkout at the sidebar candidate SHA-256 `2e3e8c35dd0d29a96d7d9f0736efba1cb7d4171f40461688d81e283e132e25a7`. All seven required build metadata files were present. Siso restored three timestamps, ran zero build steps for the unaffected miniature target, and the executable printed `saved`. The source fingerprint matched before and after the operation. This exercise used the full native patch and a miniature build graph. The hosted Chromium packages and browser journeys require separate runs.

The same reader also extracted both complete original archives from trusted main run `46842326419` into separate temporary directories on the approved Linux machine. The harness compared each file's byte count and SHA-256 with the hosted manifest, ran `extract_checkpoint` with that manifest's platform and GN arguments, and required the seven build metadata files. The generated Xcode links directory was empty after extraction. The first low-priority disk extraction was interrupted while sharing the volume with the native compiler. The rerun used tmpfs for staging and exited 0.

| Original archive | Rehearsal time | Archive SHA-256 | Extracted Siso state SHA-256 |
| --- | ---: | --- | --- |
| Ubuntu x86_64 | 423 s | `c0720f0b268b3ecc52a9603fe0b88b57a1a97a02f40e56104eeb4213bcdf22e1` | `36368f6f4896556599843af8838ece63a4462f0c3ff1c1f092ea8aff611466c0` |
| macOS arm64 | 309 s | `e9723447c13fae298542da6ed111eee3c1fb2df820f04f60570cc55b7688e0b5` | `112641ef99d1839d650ffcc22389e0dc10e1326bbd1cec3225611d8fb48703c6` |

### Hosted restoration onto the release patch

On December 2 the x86_64 Ubuntu build of `41bc432` fetched checkpoint `15610526511` from trusted main run `46842326419`. At 17:20:33 UTC the reader verified the old patch `b0976a0b766670cc4a98d0aab5e40514def5fb7642145b68cdeff1234b5ef56b`, restored the checkout at `2e3e8c35dd0d29a96d7d9f0736efba1cb7d4171f40461688d81e283e132e25a7`, and extracted the checkpoint. GN regenerated the build graph. At 17:22:04 Siso reported 167,898 matching files, 167,406 restored timestamps, 4,650 skipped entries and 87 missing entries. The runner proceeded to C++ compilation. The package step was still running at inspection. [Ubuntu package job](https://github.com/W3DevTech/cloud-chromium/actions/runs/46931809572/job/143642228303).

The hosted Apple Silicon job at the same revision verified both patch digests and restored its Mac checkpoint at 17:37:53 UTC. At 17:39:46, Siso matched 203,655 files and restored 203,115 timestamps, with 6,883 skipped and 114 missing. The runner continued building native target dependencies at 18:09:44. The app launch and browser tests still require separate results. [Mac package job](https://github.com/W3DevTech/cloud-chromium/actions/runs/46931809572/job/143642228779).

The approved Linux machine also inspected the archived `.siso_fs_state` from each platform using the pinned `siso fs export`. Of 172,143 Ubuntu entries, 3,507 had the SHA-256 of an empty file with the byte-count field omitted. The Mac state had 6,208 such entries out of 210,112. The reader at `41bc432` skips those timestamps. In a separate two-object Siso build, refreshing an unchanged empty header's timestamp caused its dependent object to compile again. A candidate reader treated a missing protobuf byte count as zero and still required the file to have the recorded SHA-256 before restoring its timestamp. In the full checkpoint regression, the original reader failed the assertion that the unrelated object must stay untouched. With the candidate reader the three tests passed in 6.322 s, exit 0. The genuinely changed header still rebuilt its dependent object. Savings for a full Chromium build have not been measured.
