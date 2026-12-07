# CloudChromium executable rename on Linux

- Date: 2026-12-06
- Platform: Linux x86_64 (local development container), Chromium 155.0.8052.0
- Outer base: `ce7eb57` (the v2026-12-06 release commit) plus this change
- Fork revision: `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1` plus the native patch below
- Native source patch: `scripts/chromium/macos-source.patch`, SHA-256 `b965c9433fd4a36c647963faf61129086d6eb8c0ed58fc6256251f6a7bd8a882`
- Built executable SHA-256 `3e03daf1c9c87d04570a56f8f60fd8b535f4cfd485a7b3fe737db28864c8aaef`; staged bundle manifest SHA-256 `c83624be5cbeb76ca58ba8996ea3f40cfc95b0540629e57741f9d1814596fe25`

## Expected

The product executable built from the fork is named `CloudChromium` on both
platforms, with no space, including the macOS app bundle and Linux runtime
archive. Version output, the Linux process name, and the staged worker bundle
must use the new name.

## Change

- `chrome/app/theme/chromium/BRANDING`: `PRODUCT_FULLNAME` and
  `PRODUCT_SHORTNAME` set to `CloudChromium`. Drives the macOS
  `CloudChromium.app` bundle, its main executable, helpers, framework, and
  version strings.
- `chrome/BUILD.gn`: the non-Windows `chrome_initial` target uses
  `chrome_product_full_name` as its output name; the Linux/ChromeOS import
  block imports `//build/util/branding.gni`; the ChromeOS embedded-binary path
  follows the same output name.
- `chrome/common/chrome_constants.cc`: POSIX
  `kBrowserProcessExecutableName`/`Path`/`kHelperProcessExecutablePath` use
  `PRODUCT_FULLNAME_STRING` so process-singleton and integration lookups match
  the renamed binary.

## Commands and results

```
gn gen out/WP07-R1-Coherent                 # exit 0
autoninja -C out/WP07-R1-Coherent chrome    # exit 0, "Build Succeeded"
out/WP07-R1-Coherent/CloudChromium --version
# CloudChromium 155.0.8052.0
python3 infra/worker-image/stage-fork-browser.py <out> <bundle> --build-exit-file <0>
# exit 0; bundle contains CloudChromium, chrome_crashpad_handler,
# icudtl.dat, resources.pak, SHA256SUMS, build-provenance.json
(cd <bundle> && sha256sum --strict --check SHA256SUMS)   # exit 0
```

Outer checks against the renamed build:

```
bun run typecheck                                           # exit 0
bun test services/control-plane/test/standalone-server.test.ts
# 10 pass, 0 fail
CLOUD_CHROME_TEST_CHROME_BINARY=<bundle>/CloudChromium \
  bun test services/control-plane/test/linux-chromium-launcher.test.ts
# 2 pass, 0 fail (launches the renamed binary)
```

## Artifacts

- `staged-build-provenance.json` (fork head, original/staged browser hashes)
- `browser-version.txt`
- `headless-dump-dom.html`
- `siso-build-summary.log`

## Notes

- The local verification build is a developer (default GN args) build. The
  macOS arm64 archive and the release Linux archive are produced by the CI
  workflows with the release build arguments.
- The macOS app remains unsigned and not notarized; Gatekeeper approval may be
  required on first launch.
