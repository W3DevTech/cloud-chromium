# Hosted native build interruption and recovery

## Six-hour run at 9e4274d

On December 2, both jobs in the build-only paired workflow reached the hosted job deadline. The expected outputs were the packaged arm64 development app with native tests and the packaged Linux worker. Neither job produced a verified package. Both jobs were canceled at 08:05 UTC.

| Platform | Last reported native build step | Result |
| --- | --- | --- |
| GitHub-hosted arm64 macOS | 16,103 of 57,541, compiling a C++ object | Canceled during compilation |
| GitHub-hosted Ubuntu | 34,083 of 68,462, archiving a static library | Canceled during compilation |

The counts are the final progress lines from the build logs. They do not measure feature completion. The outer revision was `9e4274d044a3b4d20bf4474a460954eae6d485d4`. To inspect the terminal records, run `gh run view 46792334889 -R W3DevTech/cloud-chromium --json jobs,conclusion,headSha`. [Mac build log](https://github.com/W3DevTech/cloud-chromium/actions/runs/46792334889/job/143157643364) · [Linux build log](https://github.com/W3DevTech/cloud-chromium/actions/runs/46792334889/job/143157642984).
