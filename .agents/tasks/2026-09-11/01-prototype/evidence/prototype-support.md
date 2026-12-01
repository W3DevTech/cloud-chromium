# Prototype support matrix

Verified baseline on December 1, 2026. Hosted Intel and Apple Silicon Macs each verified the private Go Dex issuer on a separate Ubuntu Actions runner. The end-to-end Apple Silicon application journey is pending. The table identifies the platform and runtime used for each observation.

| Surface | Observed behavior | Boundary or remaining check |
| --- | --- | --- |
| Local Spaces | Linux fork profiles isolate website storage across restart. Selecting a Space activates its own window. | Apple Silicon launch, saved sidebar presentation and activation require a passing native run. |
| SDK and Tasks | The same Task script ran against a local fork and a sandboxed Linux worker. It kept the selected Task page, removed an unkept Task page and preserved human tabs. | On restart, the caller needs current generation, lease and page bindings. Hosted Mac SDK-to-worker verification is pending. |
| Frame actions | Linux fork snapshots and actions follow a bounded path of up to three HTTP(S) iframe selectors, including mixed-origin frames. | Existing frame references expire after relevant document changes. The supported action set covers buttons, links and text fields. |
| Identity and control | Two real Go Dex users operated their own Spaces in one Linux service. Listing, observation, input, export, streaming and runtime attachment to a guessed foreign Space were denied. Scoped worker tokens and stream revocation on logout also passed. | Mac Keychain worked across processes. Native browser sign-in, revocation and reconnection on Mac still need runtime evidence. |
| Remote viewer | The Linux fork rendered the remote worker's frames. Click, text, wheel, resize and back/forward history synchronized. | The transport uses JPEG frames. One Linux input-to-pixel observation under concurrent compilation was 890.6 ms. Hosted latency, audio, camera and microphone have no demonstrated support here. |
| Clipboard and files | Explicit scoped clipboard copy/paste, bounded file selection, upload and save passed between Linux client and worker with byte comparisons. The test drove the Chromium chooser through automation. | Files are limited to 256 KiB. Downloads require a selected same-origin link. Visible macOS picker interaction and the hosted Mac file journey remain open. |
| Recovery | Linux fork checks recovered acknowledged tab URLs and IDs after a crash, retained profile data and rejected exchanged profile volumes. | Reopened pages use their persisted URLs. Live JavaScript state and unsaved form data can be lost. |
| Move to Cloud | The Linux CLI followed a browser-selected tab after an external tab switch. A separate native browser test rejected stale document identity and closed a matching source atomically. | Destination profiles supply website identity. Cross-host local Mac tab closure after the Linux destination becomes ready still requires acceptance. |
| Runner network | A GitHub-hosted Intel Mac in Azure westus verified the Ubuntu worker’s SSH host key and the TLS issuer through WireGuard. Ubuntu ran in eastus2. An Apple Silicon Mac in MacCloud westus repeated the journey against Azure westus3. | The network check covers connectivity and issuer discovery. Packaged Apple Silicon product acceptance remains open. |

## Reproducing the checks

Use the [repository build and release instructions](../../../../../README.md) to record the outer commit, native gitlink and patch SHA-256. The [SDK Task example](../../../../../tests/fixtures/a4-task.ts) is the script used in the worker CLI proof. The [Mac-to-Linux workflow](../../../../../.github/workflows/mac-linux-acceptance.yml) builds the fork, provisions a private worker and runs the hosted client. The [passing connectivity run](https://github.com/W3DevTech/cloud-chromium/actions/runs/46762123088) records the verified network path.

Use the [CLI guide](../../../../../apps/cli/README.md) for Task resumption, explicit file transfers, frame references and expected errors. The test issuer uses ephemeral accounts. Signing and notarization for public binary distribution remain open.
