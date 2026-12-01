# A2 SDK acceptance on the Linux fork

On December 1, 2026 the approved Linux x86_64 machine ran the public checkout at 96f7d4a plus the SDK runtime changes in this commit. The tested Chromium 155.0.8052.0 executable had SHA-256 `fb9972ec183a1bb58380872861857a59ae42b1420a0d90b2ceeae39f3bbbd9a2`.

```sh
export CLOUD_CHROME_TEST_CHROME_BINARY=/data/code/cloud-chromium/deps/chromium/out/WP07-R1-Coherent/chrome
bun test ./tests/integration/task-tabs-keep.test.ts ./tests/integration/chromium-frame-refs.test.ts ./tests/integration/chromium-file-upload.test.ts ./tests/integration/chromium-file-download.test.ts ./tests/integration/chromium-popup-dialogs.test.ts
bun run typecheck
```

Expected and observed: SDK actions updated the target document, captured a PNG and hit the intended button by viewport coordinates. Navigation waited for a delayed document load. Selector waits accepted text, CSS and named roles. A missing element reached its deadline, and a document change invalidated a pending wait. Frame references reached the intended same-origin or cross-origin document and became stale on replacement. The fork uploaded and downloaded the fixture bytes using the selected Space. Popup and dialog handling stayed scoped and the dialog response released the triggering action. Browser-dispatched coordinate input and chooser automation cover the SDK. Physical input routing has separate native acceptance tests.

Nine tests passed with 184 assertions. Both commands exited 0. [Test output](a2-sdk-verified/linux-fork.log).
