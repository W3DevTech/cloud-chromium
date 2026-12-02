# Foreground keyboard input on the hosted Mac

The December 1, 2026 UTC run used a GitHub-hosted arm64 runner with macOS 26.7.2 and Google Chrome 158.0.8127.37. The installed browser used a fresh, isolated profile. Its foreground page and input field acknowledged focus before a separate compiled Swift process delivered Return. The fixture required a trusted Enter keydown on that input with the document still focused.

| Revision | Command | Expected and observed | Exit |
| --- | --- | --- | --- |
| `4b4bf43` | `bun tests/integration/macos-native-input-smoke.ts` | Posting directly to the Chrome PID succeeded at the sender. The page timed out waiting for the trusted Return. | 1 |
| `d899ce4` | `bun tests/integration/macos-native-input-smoke.ts` | The sender verified its event-posting permission and the foreground browser PID, then posted through the Quartz session. The page acknowledged the trusted Return. | 0 |

[First hosted run](https://github.com/W3DevTech/cloud-chromium/actions/runs/46774199143) · [Passing hosted run](https://github.com/W3DevTech/cloud-chromium/actions/runs/46774560479).

This establishes OS keyboard input on the hosted Mac. Per-Space input fencing and focus continuity still require the packaged fork with the native product lease integration.

On December 2, 2026 UTC, `7efdb5b` also passed the pointer and window-focus check using the same installed browser version on macOS 26.7.2 arm64. The Quartz process recorded the browser window ID, clicked within that window and posted Return. The focused input acknowledged both trusted events in order, and the same window ID was still frontmost afterward. The command above exited 0. The Mac-to-Linux workflow runs this check on its downloaded fork before testing sign-in and the worker connection. [Pointer, keyboard and focus result](https://github.com/W3DevTech/cloud-chromium/actions/runs/46775147390).
