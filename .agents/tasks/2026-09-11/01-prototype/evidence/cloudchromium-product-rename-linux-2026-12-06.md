
## Published release verification (2026-12-09)

Release [v2026-12-07](https://github.com/W3DevTech/cloud-chromium/releases/tag/v2026-12-07)
was published by the release workflow from outer commit `600b1ff` (Linux
run plus a retried warm-cache macOS run).

- `cloud-chromium-v2026-12-07-linux-x86_64.tar.gz`: SHA256SUMS-linux check
  passed; the archive contains `CloudChromium` (no `chrome`), and the
  staged binary reports `CloudChromium 155.0.8052.0` on Linux.
- `cloud-chromium-v2026-12-07-macos-arm64.zip`: SHA256SUMS-macos check
  passed; the archive contains
  `CloudChromium.app/Contents/MacOS/CloudChromium` with the
  `CloudChromium Framework` and helpers. The workflow log printed
  `CloudChromium 155.0.8052.0` from the packaged app during its smoke run.
