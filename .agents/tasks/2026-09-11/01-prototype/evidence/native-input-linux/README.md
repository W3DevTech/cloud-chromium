# Linux per-Space input verification

On December 1, 2026 on the approved Ubuntu x86_64 host, the XTest helper compiled with `cc -Wall -Wextra -Werror`, linking X11 and Xtst, exit 0. The fork at public native patch SHA-256 `a989fdf5a189f7f016faf27d69e34653d8eeee4c8a56303c5713197f33bd8bbe` defines a test for OS-dispatched pointer and keyboard events across human and agent Space windows.

The available older Linux `browser_tests` executable, SHA-256 `9ff5b76f124a2efe9eb672abf73a26d8c9cead7f1b9096d14ca3556d9b4e3deb`, listed five input-handler cases. It lacked the new OS-dispatched case. We ran this command using an isolated Xvfb display, Openbox and a compiled helper, and enabled Chromium's root-only no-sandbox option for this local run.

```sh
CLOUD_CHROME_XTEST_HELPER="$helper" timeout 360s testing/xvfb.py --use-xvfb "$output/browser_tests" --no-sandbox \
  '--gtest_filter=SpaceInputEventHandlerBrowserTest.*' --test-launcher-jobs=1 \
  --test-launcher-timeout=90 --test-launcher-retry-limit=0 --test-launcher-summary-output="$summary"
```

All five available cases crashed, exit 1. Chromium reported a missing localization placeholder during startup while the build directory's resources were being regenerated. The result cannot establish Space behavior. The verification script now requires all five cases expected in the current source, including the OS-dispatched case. A missing, crashed, or skipped result fails verification. A matching rebuilt binary and resources are required for the rerun. [Redacted launcher summary](prior-binary-results.json).
