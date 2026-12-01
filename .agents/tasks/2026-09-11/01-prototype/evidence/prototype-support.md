# Prototype support matrix

Verified baseline on December 1, 2026. A hosted Mac connectivity check passed against Debian 13.8. The end-to-end Apple Silicon application journey is pending. The table identifies the platform and runtime used for each observation.

| Surface | Observed behavior | Boundary or remaining check |
| --- | --- | --- |
| Local Spaces | Linux fork profiles isolate website storage across restart. Selecting a Space activates its own window. | Apple Silicon launch, saved sidebar presentation and activation require a passing native run. |
| SDK and Tasks | The same Task script ran against a local fork and a sandboxed Linux worker. It kept the selected Task page, removed an unkept Task page and preserved human tabs. | On restart, the caller needs current generation, lease and page bindings. Hosted Mac SDK-to-worker verification is pending. |
| Frame actions | Linux fork snapshots and actions follow a bounded path of up to three HTTP(S) iframe selectors, including mixed-origin frames. | Existing frame references expire after relevant document changes. The supported action set covers buttons, links and text fields. |
| Identity and control | Go Dex public-client PKCE, owner/guest Space access, scoped worker tokens and stream revocation on logout passed on Linux. | Mac Keychain worked across processes. Native browser sign-in, revocation and reconnection on Mac still need runtime evidence. |
| Remote viewer | The Linux fork rendered the remote worker's frames. Click, text, wheel, resize and back/forward history synchronized. | The transport uses JPEG frames. One Linux input-to-pixel observation under concurrent compilation was 890.6 ms. Hosted latency, audio, camera and microphone have no demonstrated support here. |
| Clipboard and files | Explicit scoped clipboard copy/paste, bounded file selection, upload and save passed between Linux client and worker with byte comparisons. The test drove the Chromium chooser through automation. | Files are limited to 256 KiB. Downloads require a selected same-origin link. Visible macOS picker interaction and the hosted Mac file journey remain open. |
| Recovery | Linux fork checks recovered acknowledged tab URLs and IDs after a crash, retained profile data and rejected exchanged profile volumes. | Reopened pages use their persisted URLs. Live JavaScript state and unsaved form data can be lost. |
| Move to Cloud | Linux control-plane-driven transfer tests exercise destination URL reopening and preserving the source on partial failure. | Destination profiles supply website identity. Cross-host local Mac tab closure after the Linux destination becomes ready still requires acceptance. |
| Runner network | GitHub-hosted Intel macOS reached a private Debian VM over SSH. The forwarded HTTP response matched that VM's boot ID. | The two operating systems shared a physical runner. This check covers private connectivity. |

## Reproducing the checks

Use the [repository build and release instructions](../../../../../README.md) to record the outer commit, native gitlink and patch SHA-256. The [SDK Task example](../../../../../tests/fixtures/a4-task.ts) is the script used in the worker CLI proof. The [Mac-to-Linux workflow](../../../../../.github/workflows/mac-linux-acceptance.yml) builds the fork, provisions a private worker and runs the hosted client. The [passing connectivity run](https://github.com/W3DevTech/cloud-chromium/actions/runs/46726709949) records the verified network path.

Use the [CLI guide](../../../../../apps/cli/README.md) for Task resumption, explicit file transfers, frame references and expected errors. The test issuer uses ephemeral accounts. Signing and notarization for public binary distribution remain open.
