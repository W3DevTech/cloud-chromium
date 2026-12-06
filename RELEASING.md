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

The tag starts [the release workflow](.github/workflows/release.yml). It calls the existing build and verification workflow in build-only mode. The macOS arm64 app build and native tests must pass, and the Linux x86_64 Chromium runtime bundle must pass the Linux verification suite before the workflow publishes a GitHub Release.

Each release includes a macOS app archive, a Linux runtime archive, `SHA256SUMS.txt`, and `BUILD-INFO.txt`. The Linux archive can be extracted and run with `./chrome`. It is not a Debian or RPM package. The macOS app is currently unsigned and not notarized, so Gatekeeper may require explicit approval at first launch. Production signing and notarization remain unconfigured.

The workflow creates a draft while uploading assets, then publishes it after every asset is present. If an upload is interrupted, rerunning the workflow can finish the draft. A published release with the expected assets is left unchanged on a rerun.
