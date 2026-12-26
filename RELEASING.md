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

Each package is tested as shipped, after the release stamp is added. The Linux archive is unpacked into a new directory, checked against its `SHA256SUMS`, scanned for the highest glibc version it needs (it must stay at or below `infra/ci/linux-glibc-limit.txt`), then opened under xvfb with an empty profile; the check loads a page, confirms over DevTools that it rendered, quits and requires every process to exit ([`check-linux-package.sh`](infra/ci/check-linux-package.sh)). The macOS zip is unpacked, its signature verified, and the app opened windowed with the GPU enabled and an empty profile; that run blocks the release. Then, informationally, it is opened again and kept up for 15 seconds after its page rendered, from a mounted disk image under `/Volumes`, and from an emulated App Translocation mount ([`test-macos-package.sh`](infra/ci/test-macos-package.sh)). Crashes, leftover processes and GPU process restarts fail a run, but the stay-up, `/Volumes` and translocation runs currently only report (the v2026-12-17 helper crash is NOT fixed; a browser change for it is in the tree but UNVERIFIED ON MAC and may do nothing): set `DWELL_CHECK_BLOCKING=1`, `VOLUMES_CHECK_BLOCKING=1` and `TRANSLOCATION_CHECK_BLOCKING=1` at the top of that script once a Mac run has shown they pass. The macOS build workflow runs the same check informationally after the native verification (it cannot fail the job: it skips itself when too little of the 360 minute job limit is left, and its whole process group and mounts are cleaned up at its time limit). Hosted macOS runners are virtual machines, so their GPU is a paravirtualized one and a crash that needs real GPU hardware cannot be caught there. Reports and crash dumps are kept as the `linux-package-test-reports` and `macos-package-test-reports` artifacts. Test the checks locally with `bash infra/ci/test-package-smoke.sh` (set `CLOUDCHROMIUM_TEST_PACKAGE` to a release `linux-x86_64.tar.gz` to also run them against a real package).

## Who holds the signing key

A package holds code from many places, and a program that runs in a job can read
that job's secrets and write token. So nothing from a package runs where they are:

| Job | Has | Does |
|---|---|---|
| `package-linux` | a read-only token | adds the release identity (and `cloudchromium`), makes the final archive, reports its SHA-256. Runs nothing from it. |
| `check-linux`, `stamp-macos` | a read-only token | opens and runs the package. |
| `publish-linux`, `publish-macos` | `release-signing`, `contents: write` | requires the SHA-256 reported before the package ran, signs the manifest (key only), attaches the files (token only). Runs nothing from it. |

`infra/ci/test-release-workflow.py` and `infra/ci/test-publish-release-platform.sh`
hold this. Keep every action in these workflows named by its commit.

The workflow cannot protect the key from a change to the workflow itself. That
takes settings of the GitHub repository, which are **not** in place as of
2026-12-26: limit the `release-signing` environment to tags `v*` with a required
reviewer and no administrator bypass, add rulesets for `v*` tags and `main`,
turn on immutable releases and "require actions to be pinned to a full commit
SHA".

## When a release is not safe to use

Write the oldest safe release, such as `v2026-12-20`, into
`infra/ci/minimum-tag.txt` (`none` when every release is safe) and publish a new
release. Its signed manifests carry it as `minimumTag`: older browsers require
the update and paired computers say so. Keep the line in later releases.

## When a build fails

If the macOS build fails or reaches the hosted runner's time limit, open the release run and choose **Re-run failed jobs**. The rebuilt macOS package is attached to the existing release, and its notes are updated. No new tag is needed. Build artifacts are kept for seven days, so re-run within that window; after it, push a new dated tag instead.

Each release includes a macOS app archive, a Linux runtime archive, one checksum file per platform (`SHA256SUMS-macos.txt` and `SHA256SUMS-linux.txt`), and `BUILD-INFO.txt`. Until the macOS package is attached, the release notes say it is pending. The Linux archive can be extracted and run with `./CloudChromium`. It is not a Debian or RPM package. The macOS app is currently unsigned and not notarized, so Gatekeeper may require explicit approval at first launch. Production signing and notarization remain unconfigured.

A platform's package is never replaced once it is published. Rerunning a publish job for a platform that is already attached leaves the release unchanged.

## Keeping the macOS build within the time limit

A tag build can only read the macOS compiler cache. Builds on `main` write it. [The macOS build workflow](.github/workflows/macos-fork-build.yml) runs in build-only mode on `main` whenever the Chromium pin, the `chromium/` source folder or the build script changes, and weekly so the cache does not expire. A release tagged after one of those runs has finished mostly reuses cached compiles. For a new Chromium pin, wait for that `main` run to finish before tagging.
