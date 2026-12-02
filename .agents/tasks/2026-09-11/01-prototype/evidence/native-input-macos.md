# Foreground keyboard input on the hosted Mac

The December 1, 2026 UTC run used a GitHub-hosted arm64 runner with macOS 26.7.2 and Google Chrome 158.0.8127.37. The installed browser used a fresh, isolated profile. Its foreground page and input field acknowledged focus before a separate compiled Swift process delivered Return. The fixture required a trusted Enter keydown on that input with the document still focused.

| Revision | Command | Expected and observed | Exit |
| --- | --- | --- | --- |
| `4b4bf43` | `bun tests/integration/macos-native-input-smoke.ts` | Posting directly to the Chrome PID succeeded at the sender. The page timed out waiting for the trusted Return. | 1 |
| `d899ce4` | `bun tests/integration/macos-native-input-smoke.ts` | The sender verified its event-posting permission and the foreground browser PID, then posted through the Quartz session. The page acknowledged the trusted Return. | 0 |

[First hosted run](https://github.com/W3DevTech/cloud-chromium/actions/runs/46774199143) · [Passing hosted run](https://github.com/W3DevTech/cloud-chromium/actions/runs/46774560479).

This establishes OS keyboard input on the hosted Mac. Per-Space input fencing and focus continuity still require the packaged fork with the native product lease integration.

On December 2, 2026 UTC, `7efdb5b` also passed the pointer and window-focus check using the same installed browser version on macOS 26.7.2 arm64. The Quartz process recorded the browser window ID, clicked within that window and posted Return. The focused input acknowledged both trusted events in order, and the same window ID was still frontmost afterward. The command above exited 0. The Mac-to-Linux workflow runs this check on its downloaded fork before testing sign-in and the worker connection. [Pointer, keyboard and focus result](https://github.com/W3DevTech/cloud-chromium/actions/runs/46775147390).

## Opening an ordinary local tab

The two-Space journey keeps the pairing tab alive while the SDK operates an ordinary website tab in the same profile window. The host check now opens a second tab using Command-T, types a unique loopback URL into the native address bar and presses Return. The destination document sends a message to the hidden original page. Both pages must acknowledge one another while the OS window ID stays the same.

At `5d632c5`, the native text input reached the ordinary fixture, but the tab-opening check timed out, exit 1. At `3b95a9b`, the original document confirmed it went into the background. The address bar still failed to navigate to the fixture with Unicode-only key events, exit 1. At `93704a3`, typing the same URL with US-layout virtual key codes and modifier flags reached the new document and completed the two-page exchange, exit 0. All runs used the hosted arm64 Mac with runner-installed Chrome and the command above. [Initial failure](https://github.com/W3DevTech/cloud-chromium/actions/runs/46775699170) · [Address-bar failure](https://github.com/W3DevTech/cloud-chromium/actions/runs/46776058010) · [Passing input and two-tab check](https://github.com/W3DevTech/cloud-chromium/actions/runs/46776348737).

On December 2, the hosted arm64 Mac at outer revision `4eb9d64` ran `bun tests/integration/macos-native-input-smoke.ts` against runner-installed Chrome. The helper inspected the focused browser window through macOS Accessibility, located its native New Tab button by name, and sent a Quartz click to the center of its bounds. The fixture's second document reported that it became hidden, and the foreground window ID stayed the same. The native shortcut, omnibox navigation and trusted input checks also passed. Exit 0. [Hosted result](https://github.com/W3DevTech/cloud-chromium/actions/runs/46804791991).

The first two attempts searched for a fixture HTML button in the browser accessibility tree. Both exited 1. The second reported 37 accessible elements and ten buttons with zero matching controls. The passing run exercised Chromium's own window controls, the layer used by Space sidebar buttons. The packaged fork still needs its own named Space selection and window activation check. [First attempt](https://github.com/W3DevTech/cloud-chromium/actions/runs/46804336081) · [Accessibility diagnostic](https://github.com/W3DevTech/cloud-chromium/actions/runs/46804522950).

### Visible Mac file panel

On December 2, the `macos-26` arm64 runner used installed Google Chrome and `bun tests/integration/macos-native-file-picker-smoke.ts`. The first run failed to locate the accessible trigger. With renderer accessibility enabled the second found the trigger, then timed out before confirming upload. [Initial run](https://github.com/W3DevTech/cloud-chromium/actions/runs/46811864620) · [Second run](https://github.com/W3DevTech/cloud-chromium/actions/runs/46812194598).

At public revision `0f3828a`, the test observed a trusted click with transient activation, Chromium's chooser-opened event and one native accessibility sheet with an Open button. The native keyboard operation selected the synthetic file. The fixture verified its name, size, five exact bytes and single upload. The second trigger also received a trusted click with activation and opened a second chooser. The post-Escape cancellation assertion timed out. Overall exit 1. The native fork-to-worker upload still requires its cross-host run. [Hosted probe and step logs](https://github.com/W3DevTech/cloud-chromium/actions/runs/46813228723).

The hosted retry at `e3074e7` ran on arm64 macOS 26.7.2 with installed Google Chrome 158.0.8127.37. The same probe waited for the second accessibility sheet and its Open button before sending Escape. Selection uploaded the five exact fixture bytes. The browser reported one trusted cancel event, returned focus, dismissed the second sheet, selected zero files, emitted zero changes on the cancellation field and made no additional upload. Exit 0. The fork acceptance harness in the same revision now drives the native file panel on Darwin, with byte verification at the remote worker. That path awaits the packaged cross-host run. [Hosted selection and cancellation](https://github.com/W3DevTech/cloud-chromium/actions/runs/46814289907).

### Apple Silicon executable selection

On December 2, the hosted `macos-26` arm64 runner at outer revision `f589e69` ran `bash infra/ci/macos-client-identity.sh "$browser" arm64` against its installed Google Chrome 158.0.8127.37. The helper verified the Mach-O arm64 slice with `lipo` and explicitly launched that slice with `arch -arm64`. It recorded executable SHA-256 `b87bcebb575e53b0f29a4eeeb6480ec9c9bc3537690cacd52d6c67c2c3e3908e`. A separately compiled Intel-only executable was rejected. The run also passed the profile lock, trusted foreground input, and native file panel selection and cancellation checks. [Hosted architecture and input results](https://github.com/W3DevTech/cloud-chromium/actions/runs/46829034385).

The full acceptance job applies the same check to the downloaded fork before opening the tunnel. It saves the selected architecture, slice list, executable version and SHA-256, archive SHA-256, build run ID, acceptance revision, fork revision and patch SHA-256 in `mac-tested-package.json`. The installed-browser result verifies the check itself. The fork needs its own successful package and run.

### Physical drag delivery

On December 2, the hosted arm64 Mac at revision `39e4f27` ran `bun tests/integration/macos-native-input-smoke.ts` with its runner-installed browser. The Quartz helper pressed the mouse over a draggable element, moved it in 24 steps and released it over a separate destination. The source set a per-run payload only on a trusted dragstart. The destination accepted only a trusted drop carrying that payload. Both conditions and unchanged foreground window identity passed, exit 0. This verifies the Mac input driver. Dropping a tab onto a Space button still requires the packaged fork. [Hosted run](https://github.com/W3DevTech/cloud-chromium/actions/runs/46832215489).

On the same hosted Mac configuration, the first native tab reorder check found two tab-role elements and failed to match both titles (exit 1). The corrected check waits for accessibility title updates and accepts a uniquely matching tab with a decorated title. At revision `d16a503`, the installed browser exposed both native tab chips. After a physical Quartz drag, their accessibility bounds reversed order on the tab strip axis and the same window stayed foreground (exit 0). [Initial failure](https://github.com/W3DevTech/cloud-chromium/actions/runs/46833771385) · [Passing Mac run](https://github.com/W3DevTech/cloud-chromium/actions/runs/46834411608).

The hosted Mac compiled the expanded Swift driver at `be86bda` and repeated the physical same-window reorder and native file-selection/cancellation checks, exit 0. That revision adds an independent packaged-fork journey for canceling and accepting a cross-Space drop. The installed-browser run exercises the driver. The new product dialog journey is pending. [Hosted driver verification](https://github.com/W3DevTech/cloud-chromium/actions/runs/46838314476).

## Selecting a Mac download destination

On December 2 at outer revision `ed5d87194144ea0d5232ba189c1dc270df5142b4`, a GitHub-hosted arm64 Mac ran `bun tests/integration/macos-native-file-picker-smoke.ts` with runner-installed Chrome. The disposable profile was configured to ask where to save downloads. After an exact-byte upload and a second file picker cancellation, the harness clicked the accessible download control, observed the native Save sheet, and used Quartz to choose a different folder. The selected folder contained exactly the five expected fixture bytes. The default folder contained no copy. The job exited 0 at 10:22 UTC. [Hosted Mac run](https://github.com/W3DevTech/cloud-chromium/actions/runs/46860234628).

The packaged viewer acceptance harness now exercises the same native folder selection on macOS, using the downloaded remote fixture bytes. That result awaits the fork package. Earlier Linux checks used an explicit Save click and a destination set by DevTools.

### Canceling and retrying a native Mac download

On December 2, GitHub-hosted macOS 26 on Apple Silicon ran revision `5055fe31af759283f3246de77493fb6de7eabbda` with Xcode 26.6 and runner-installed Google Chrome 158.0.8127.37. The command was `bun tests/integration/macos-native-file-picker-smoke.ts` with the installed browser selected. After a trusted click opened the Save panel, the driver pressed Escape. Accessibility confirmed the sheet closed and the browser regained foreground status. Neither the configured default folder nor the designated destination contained `fixture.bin`. On the next click the Save panel reopened; the driver chose the destination and compared all five saved bytes. The default folder still contained no fixture file. Upload selection and cancellation also passed. The job exited 0 at 12:56:14 UTC. [Workflow and job logs](https://github.com/W3DevTech/cloud-chromium/actions/runs/46885730310/job/143476278467).

The packaged fork's Mac-to-worker journey includes the same cancellation and retry and additionally asserts that the prepared remote download remains available after Cancel. That assertion requires the packaged product run.

### Finding tab controls outside web content

On December 2, the arm64 macOS 26 runner tested revision `4539299687c7e8836c6e3b09fac93e3605f58622` with Google Chrome 158.0.8127.37. The updated accessibility search stops at web areas. Running `bun tests/integration/macos-native-input-smoke.ts` located both titled browser tabs and used a physical Quartz drag to reverse their order. The original window kept focus. The file-picker check also passed Save cancellation and exact-byte retry. The job exited 0 at 13:25:31 UTC. The fork's vertical sidebar and its registered cloud tab still require the packaged Mac journey. [Hosted job log](https://github.com/W3DevTech/cloud-chromium/actions/runs/46889146804/job/143488210901).
