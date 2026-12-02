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
