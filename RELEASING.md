# Dated GitHub releases

Release versions use the UTC date format `vYYYY-MM-DD`, such as `v2026-12-06`. A tag must point to a commit reachable from `main`. The workflow rejects malformed dates and tags on commits that have not reached `main`.

After the release changes have merged to `main`, create and push an annotated tag for the commit being released.

```sh
git switch main
git pull --ff-only origin main
VERSION="v$(date -u +%F)"
git tag -a "$VERSION" -m "Release $VERSION"
git push origin "$VERSION"
```

The tag starts [the release workflow](.github/workflows/release.yml). It builds the two platforms in separate jobs and publishes each one as soon as it passes. The Linux x86_64 runtime bundle must pass the Linux verification suite, and the macOS arm64 app must build and pass its packaged-app smoke test. A slow or failed macOS build does not hold back the Linux package.

If the macOS build fails or reaches the hosted runner's time limit, open the release run and choose **Re-run failed jobs**. The rebuilt macOS package is attached to the existing release, and its notes are updated. No new tag is needed. Build artifacts are kept for seven days, so re-run within that window; after it, push a new dated tag instead.

Each release includes a macOS app archive, a Linux runtime archive, one checksum file per platform (`SHA256SUMS-macos.txt` and `SHA256SUMS-linux.txt`), and `BUILD-INFO.txt`. Until the macOS package is attached, the release notes say it is pending. The Linux archive can be extracted and run with `./CloudChromium`. It is not a Debian or RPM package. The macOS app is currently unsigned and not notarized, so Gatekeeper may require explicit approval at first launch. Production signing and notarization remain unconfigured.

A platform's package is never replaced once it is published. Rerunning a publish job for a platform that is already attached leaves the release unchanged.

## Keeping the macOS build within the time limit

A tag build can only read the macOS compiler cache. Builds on `main` write it. [The macOS build workflow](.github/workflows/macos-fork-build.yml) runs in build-only mode on `main` whenever the Chromium pin, the native source patch or the build script changes, and weekly so the cache does not expire. A release tagged after one of those runs has finished mostly reuses cached compiles. For a new Chromium pin, wait for that `main` run to finish before tagging.
