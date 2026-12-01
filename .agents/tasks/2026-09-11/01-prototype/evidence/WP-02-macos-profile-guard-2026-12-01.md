# Per-profile writer exclusion and recovery on hosted macOS

On December 1, GitHub-hosted arm64 and Intel macOS executed the CLI launcher
at public revision f79a0016ddf80c8d536392767cc0997a5d8bd8d4. Both used the
browser installed in the runner image. The arm64 Mac ran Google Chrome
158.0.8127.37. The Intel Mac ran Google Chrome 151.0.7922.174.

The launcher acquired an exclusive kernel lock before removing the
DevTools discovery file or starting a browser. A competing launch for the
same profile failed while another profile's processes stayed alive. Killing
the control plane stopped the first process group. A replacement launched
in the first profile and published a new debugging endpoint.

```sh
export CLOUD_CHROME_TEST_CHROME_BINARY='/Applications/Google Chrome.app/Contents/MacOS/Google Chrome'
bun install --ignore-scripts
bun test ./services/control-plane/test/linux-chromium-launcher.test.ts
```

[Apple Silicon run](https://github.com/W3DevTech/cloud-chromium/actions/runs/46742702634) and
[Intel run](https://github.com/W3DevTech/cloud-chromium/actions/runs/46742386308)
each passed both tests and all 19 assertions, exit 0. The approved Linux
machine passed both tests against the prototype fork with the same assertion
count. An initial Linux run exceeded its eight-second test launch deadline.
The rerun used a thirty-second startup deadline and passed. The full hosted
fork acceptance runs the same tests against the packaged Apple Silicon app.
