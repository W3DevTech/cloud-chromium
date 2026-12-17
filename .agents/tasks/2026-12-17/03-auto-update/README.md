# Browser updates from GitHub Releases (2026-12-17)

Goal: an installed CloudChromium finds out about a newer release on its own,
downloads and installs it on macOS, and asks for a relaunch, like Chrome does.
On Linux it at least tells the user. The source of truth is GitHub Releases,
where releases are already published. No new server is needed.

The user asked for this plan on 2026-12-17 and asked for a new release once it
is done. That request covers tagging that release.

## Starting point (checked 2026-12-17)

- No updater exists:
  - `enable_updater = is_chrome_branded && ...`
    (`deps/chromium/chrome/browser/buildflags.gni:16`), and our build is not
    branded;
  - on macOS, `updater::CurrentlyInstalledVersion()` comes from
    `chrome/browser/updater/updater_no_updater.cc` and returns the running
    version, so Chromium's "Relaunch to update" never fires;
  - on Linux, `get_installed_version_linux.cc` runs the installed binary with
    `--product-version`.
- Every release reports the same version, `155.0.8052.0`
  (`deps/chromium/chrome/VERSION`). The tag (`vYYYY-MM-DD`, one a day,
  enforced in `infra/ci/publish-release-platform.sh`) is not in the app.
- Releases come from `release.yml` plus `infra/ci/publish-release-platform.sh`.
  Each platform attaches its own assets independently:
  - macOS: `cloud-chromium-<tag>-macos-arm64.zip` plus `SHA256SUMS-macos.txt`;
  - Linux: `cloud-chromium-<tag>-linux-x86_64.tar.gz` plus
    `SHA256SUMS-linux.txt`;
  - both: `BUILD-INFO.txt`.
- The macOS release **reuses main's package**, matched on native inputs.
  Changing `chrome/VERSION` per release would force a 5-hour rebuild for every
  release, so the release identity must be stamped at packaging time, not
  compile time.
- The repo is public:
  - `https://github.com/W3DevTech/cloud-chromium/releases/latest/download/<file>`
    returns 302 to the newest non-prerelease release's asset. That is GitHub's
    download CDN, with no API rate limit;
  - `api.github.com` without auth allows only 60 requests an hour per IP, so
    the browser must not use it.
- The Linux build (`linux-worker.tar.gz`) is also what cloud workers and test
  guests run:
  - `infra/ci/provision-linux-guest.sh`;
  - `infra/ci/vnc/install-fork.sh`;
  - `mac-linux-acceptance.yml`.

  **The updater must never run there.**

## Plan

### 1. Release identity, stamped at packaging

- In `publish-release-platform.sh`, write `cloudchromium-release.json` into the
  package:
  - contents: `{"tag":"v2026-12-17","commit":"<sha>","platform":"macos-arm64"}`;
  - macOS: `CloudChromium.app/Contents/Resources/`; Linux: next to the
    executable;
  - on macOS, unzip, add the file, re-sign ad hoc (same `codesign` and
    `--verify` lines as `build-macos-fork.sh`), then re-zip with `ditto`;
  - the checksums are computed after this step.
- Browser: `cloud_chrome::update::CurrentRelease()` reads that file once.
  - If it is missing (local and dev builds), there is no release identity and
    the updater stays off.
  - Tags compare as dates (`vYYYY-MM-DD`). Allow an optional `.N` suffix for a
    second release on the same day, but keep the publish regex strict until it
    is needed.
- Show the tag on "About CloudChromium", next to the Chromium version.

### 2. A signed update manifest per platform

- Each platform job also uploads `update-macos-arm64.json` or
  `update-linux-x86_64.json`. The names are stable so the `latest/download`
  URL works. Example:

  ```json
  {"schema":1,"tag":"v2026-12-17","platform":"macos-arm64",
   "url":"https://github.com/W3DevTech/cloud-chromium/releases/download/v2026-12-17/cloud-chromium-v2026-12-17-macos-arm64.zip",
   "size":233209001,"sha256":"…","minimumTag":null,"notes":"https://github.com/W3DevTech/cloud-chromium/releases/tag/v2026-12-17"}
  ```

- It is signed with Ed25519:
  - the detached signature `update-<platform>.json.sig` is base64 of the
    signature over the exact bytes;
  - the private key lives only in the GitHub secret
    `CLOUDCHROMIUM_UPDATE_SIGNING_KEY`, in a `release-signing` environment used
    by the publish jobs;
  - the public key is compiled into the browser.
- Never write the private key to a file in the repo or in logs. Generate it
  with `openssl genpkey -algorithm ed25519` in a temporary directory, store it
  with `gh secret set`, then delete the temporary file. Keep the public key in
  `deps/chromium/chrome/browser/cloud_chrome/update/update_public_key.h`.
- The browser refuses any manifest whose:
  - signature is wrong;
  - platform differs from its own;
  - URL is not under
    `https://github.com/W3DevTech/cloud-chromium/releases/download/`;
  - tag is not newer than its own.
- Controls come from GitHub itself:
  - a prerelease is invisible to `latest`, which allows test builds;
  - rollback means marking the previous release as latest;
  - `minimumTag` lets a later release mark older ones as must-update. It shows
    a stronger prompt but still doesn't force a relaunch.

### 3. `CloudUpdateService` in the browser (browser process, desktop only)

- New code in `deps/chromium/chrome/browser/cloud_chrome/update/`, created at
  startup from the browser main parts, desktop only.
- **Off** when any of these holds:
  - no release identity;
  - `--disable-background-networking`;
  - a new `--disable-cloudchromium-update` switch;
  - any cloud-worker or automation launch switch (the worker uses the same
    Linux build; check what `provision-linux-guest.sh` and the control plane
    pass, and key off those);
  - the user turned it off in settings (pref
    `cloud_chrome.update.auto_install`, default true; a Local State pref).
- **Check:**
  - 5 minutes after startup, then every 5 hours with jitter;
  - fetch the manifest and `.sig` from `releases/latest/download/` using
    `SimpleURLLoader`, with redirects allowed only to GitHub hosts;
  - no cookies;
  - a new traffic annotation, `cloudchromium_update_check`;
  - record `last_check`, `last_result` and `available_tag` in Local State.
- **macOS install:**
  - download the zip into a temporary directory under the user data
    directory, checking size and SHA-256 from the signed manifest;
  - unzip with `ditto -x -k`;
  - check the bundle: `codesign --verify --deep --strict`, the
    `CFBundleIdentifier` matches, and `cloudchromium-release.json` has the
    expected tag;
  - swap: move the new `.app` beside the running one, rename the old one to
    `*.old`, rename the new one into place, then delete the old one after the
    next successful launch;
  - if the app's folder isn't writable, fall back to notify-only.
  - The browser downloads with its own network stack, so expect no quarantine
    xattr and therefore no "damaged" prompt. **Verify this on a real Mac**
    (`xattr -l` on the installed app after an update).
- **Linux:**
  - if the install directory is writable by the user, do the same swap with
    the directory;
  - otherwise notify only;
  - the archive is not a package-managed install, so don't touch system paths.
- **Relaunch prompt:**
  - after a successful swap, raise Chromium's normal upgrade notification:
    the app-menu badge and "Relaunch to update";
  - the no-updater build never reports a newer installed version, so patch
    the macOS and Linux path. Either have `updater_no_updater.cc` return the
    installed bundle's version from `CloudUpdateService`, or add a small hook
    in `UpgradeDetectorImpl` that the service calls;
  - prefer the hook, because version numbers don't change between releases;
  - notify-only mode uses the same badge, with a menu item that opens the
    release page.

### 4. UI

- Settings → About CloudChromium:
  - release tag and last check;
  - "Check for updates" button;
  - states: up to date / downloading / ready to relaunch / update available
    (manual) / error;
  - an "Install updates automatically" toggle; add it to the `settingsPrivate`
    allowlist, the same way as the earlier toggle fix.
- chrome://cloud-chrome-status: an "Updates" row with the same state. That is a
  C++-only change in `cloud_status_model.cc`.

### 5. Site and release notes

- In the release notes from `publish-release-platform.sh`, say that the app
  updates itself from this release onward. Releases before it still need one
  manual download.
- In the site's get-started step, add one line about automatic updates.

## Tests

- Unit:
  - manifest parsing and signature checking (good, bad signature, wrong
    platform, wrong host, older tag, `minimumTag`);
  - tag comparison;
  - the swap logic on a temporary directory, including rollback when the
    rename fails.
- Browser tests with an `EmbeddedTestServer` standing in for GitHub:
  - add a test-only switch for the manifest base URL and the public key;
  - cover check → download → verify → "ready to relaunch" badge;
  - notify-only fallback;
  - updater off with the worker switch and without a release identity.
- CI script tests:
  - `publish-release-platform.sh` produces a manifest whose signature verifies
    with the committed public key;
  - the stamped bundle still passes `codesign --verify`. This runs in the
    macOS job; there is no new macOS build.
- A real-update check:
  1. install release N;
  2. publish N+1 as a **prerelease**, then flip it to latest;
  3. confirm the installed browser updates and relaunches into N+1.

  The first time, this needs the user's Mac. Note in the hand-back what was and
  wasn't verified.

## Order of work

1. Generate the signing key and store the secret (only the public key goes in
   the repo).
2. Steps 1 and 2: packaging changes. They are CI-only, ship in the next
   release, and are harmless for old browsers.
3. Step 3 with notify-only on both platforms, plus step 4.
4. Automatic install on macOS, then on Linux.
5. Regenerate `scripts/chromium/macos-source.patch`, run the Linux build and
   tests, push to main, wait for the macOS build, then tag the new release (the
   user asked for one when this is done).

## Progress (2026-12-17)

- Done (order of work 1–2, commit 96642e8):
  - signing key: secret `CLOUDCHROMIUM_UPDATE_SIGNING_KEY` in the
    `release-signing` environment; public key in
    `infra/ci/update-signing-public.pem` and `update_public_key.h`;
  - `stamp-macos` job (`macos-15`) stamps and re-signs the reused macOS
    package (`infra/ci/stamp-macos-release.sh`). It replaces publishing on the
    Ubuntu runner because `codesign` exists only on macOS;
  - Linux stamping, the signed `update-<platform>.json(.sig)` and
    `infra/ci/test-publish-release-platform.sh`.
- Done in the browser (order of work 3, notify-only on both platforms):
  - `update/update_manifest.*` (tags, identity, signature and manifest
    checks), with `cloud_chrome_update_unittests`;
  - `update/cloud_update_service.*`, owned by `GlobalFeatures`;
  - the app menu badge and **Update available: vX** item
    (`IDC_CLOUDCHROMIUM_UPDATE`), which opens the release page;
  - the release tag and update state appended to the About version line;
  - browser tests (`cloud_update_browsertest.cc`).
  - The command is registered as an action (`kActionCloudChromiumUpdate`).
    This Chromium dispatches only commands that map to an action.
  - Verified on Linux:
    - `cloud_chrome_update_unittests`: 9 of 9 pass;
    - `CloudUpdate*` browser tests: 5 of 5 pass;
    - the CloudChromium, app menu and command suites otherwise pass.
      `AppMenuModelTest.ModelHasIcons` fails because the earlier "Create
      local Space" item has no icon; that predates this work. Two Spaces tests
      timed out with 4 parallel jobs and pass when run alone.
- Not done:
  - automatic install (order of work 4). Swapping the bundle while the browser
    runs is unsafe: helper apps launched later would come from the new bundle
    under the same version number. Do the swap at relaunch instead (a detached
    script waits for the browser to exit, swaps, then reopens), and verify it
    on the user's Mac;
  - the hook for an installed update: `UpgradeDetectorImpl` should observe
    `BuildState` when `enable_update_notifications` is off;
  - the "Check for updates" button, the auto-install toggle, and the
    cloud-status "Updates" row;
  - the site line.

## Hand-back

Report:

- what was verified on Linux, and what still needs the Mac check (quarantine,
  swap while running);
- the release tag;
- that users on v2026-12-17 or earlier must download the first updater release
  by hand. Every release after that arrives automatically.
