# Cloud Chromium

Cloud Chromium is a browser prototype for isolated Spaces, per-Space human
and agent control, and browser sessions running on a Linux worker. Selecting
a local Space brings its own profile window to the front. Website sign-ins
stay inside that profile. A tab transfer reopens a URL in the destination
Space using the destination's session.

The [prototype support matrix](.agents/tasks/2026-09-11/01-prototype/evidence/prototype-support.md) records tested platforms and remaining acceptance checks.
The [V3 handoff record](.agents/tasks/2026-09-11/01-prototype/evidence/V3-handoff-2026-12-05.md)
pins this checkout, links the runnable SDK example and current package proof,
and lists the remaining source-provenance and hosted acceptance work.

## Try the SDK and control plane

Install Bun, then run these commands from the repository root.

```sh
bun install
bun run typecheck
bun test ./packages/contracts/test ./packages/sdk/test ./services/control-plane/test ./tests/integration
```

The [control plane](services/control-plane/README.md) provides the standalone
server and worker configuration. The [Task CLI](apps/cli/README.md) runs SDK
scripts against a Space. The [auth server setup](services/auth-server/README.md)
uses Go Dex and a public client with S256 PKCE. The prototype operator
mode keeps signing state in SQLite across restarts. The hosted test uses the
same configuration with two temporary accounts. Production issuer hosting
and account provisioning remain open under D1. The [Linux worker](infra/worker-image/README.md)
runs Chromium with a private profile volume.

## GitHub Releases

Pushing a valid `vYYYY-MM-DD` tag on a commit reachable from `main` starts the dated release workflow. It verifies the macOS and Linux packages before publishing downloadable Apple Silicon macOS and x86_64 Linux bundles, checksums and install notes to GitHub Releases. See [RELEASING.md](RELEASING.md). The macOS app is currently unsigned and not notarized.

**Linux requirement:** x86_64 with glibc 2.25 or newer (Ubuntu 18.04 or Debian 10 and later), plus the usual desktop libraries such as GTK 3 and NSS. The release workflow computes the highest `GLIBC_x.y` symbol version needed by every ELF file in the final archive, records it in `BUILD-INFO.txt` and the release notes, and fails if it rises above the limit committed in [`infra/ci/linux-glibc-limit.txt`](infra/ci/linux-glibc-limit.txt) (v2026-12-17 needed 2.25). Raising the limit is a deliberate change made together with this text. CI opens the archive on Ubuntu 24.04 only; older distributions are not tested.

## Native browser

The submodule pins a public W3Dev Chromium revision. The project-specific
native changes ship in this repository as the folder [`chromium/`](chromium):
our own files as ordinary source files in a directory that mirrors the Chromium
tree (`chromium/overlay/`), small patches by feature in a fixed order
(`chromium/patches/`), and the CloudChromium product-name changes as rules
(`chromium/branding/rules.json`). From the repository root, initialize the
source with these commands.

```sh
git submodule update --init --depth 1 deps/chromium
bash scripts/chromium/apply-source.sh
```

The apply tool is strict (no offsets, no fuzz, exact branding counts), safe to
run twice, and refuses a dirty or partly applied tree without changing it.
One fingerprint identifies the whole folder: `bash scripts/chromium/source-fingerprint.sh`
(paths, modes, contents and order; the same on every OS and locale). The
fingerprint is what the build workflows, the package and checkpoint matching and
`BUILD-INFO.txt` record. [The layout, the daily workflow and how to prove it equal
to the old single patch](.agents/tasks/2026-12-18/02-split-patch/README.md).

The [macOS build workflow](.github/workflows/macos-fork-build.yml) records
the depot_tools revision, dependency sync, SDK selection, GN arguments,
headless launch and sidebar browser tests. Native tests and signed
distribution have separate requirements. The prototype is under development.

The December 5 signed-in Mac-to-Linux acceptance run used these packages.

| Platform | Outer commit | Build |
| --- | --- | --- |
| Linux worker | `3122c11cf850024a14a9fc9efab7744fd0dd9cd5` | [Verified package](https://github.com/W3DevTech/cloud-chromium/actions/runs/47478543313/job/145543698501) |
| macOS arm64 | `6364d5361f574721912aa51d9515cab3ed6d35b7` | [Verified development package and native test job](https://github.com/W3DevTech/cloud-chromium/actions/runs/47504981112/job/145627115108) |

Both use Chromium fork commit `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1` and
source patch SHA-256 `8c204e534b98707c3d67e4708291bb104a4081b815bcc0988c99d186dc5fb2cf`.
Those commits, and every release tag up to `v2026-12-17`, are from before the
`chromium/` folder: they carry the single patch `scripts/chromium/macos-source.patch`
and the helper `scripts/chromium/apply-source-patch.sh`. To verify or rebuild one of
them, check out that commit or tag and follow the steps of that revision's README
(`git show TAG:README.md`); its `BUILD-INFO.txt` line "Native source patch SHA-256"
is `shasum -a 256 scripts/chromium/macos-source.patch` at that revision. For example,
from the outer commit of the macOS build above:

```sh
git rev-parse HEAD HEAD:deps/chromium
shasum -a 256 scripts/chromium/macos-source.patch
```

Releases built from the `chromium/` folder record `Native source fingerprint` instead.
The folder gives the same Chromium tree as the old patch for the same pin (the same git
tree object id, modes and the binary icon included), proven by
`bash scripts/chromium/prove-source-equality.sh`, which reads the old patch from commit
`21bc619` and the 155 layout from commit `a92b45a` of this repository's history. Build artifacts and checkpoints from the single
patch scheme are never matched with newer ones.

The build workflows pin depot_tools to commit
`55a39e603bee1ad299545508bc96e2a5d29d3cc4`. Chromium's `DEPS` file resolves
the additional source repositories; Git submodule initialization alone does
not fetch them. This reproduces the workflow's source and dependency setup in
a disposable workspace (the `gclient sync` step downloads the full DEPS tree):

```sh
repo="$(git rev-parse --show-toplevel)"
fork_sha="$(git rev-parse HEAD:deps/chromium)"
work="$(mktemp -d)"
mkdir -p "$work/chromium-workspace"
git init -q "$work/depot_tools"
git -C "$work/depot_tools" fetch --depth 1 \
  https://chromium.googlesource.com/chromium/tools/depot_tools.git \
  55a39e603bee1ad299545508bc96e2a5d29d3cc4
git -C "$work/depot_tools" checkout --detach FETCH_HEAD
DEPOT_TOOLS_UPDATE=0 "$work/depot_tools/ensure_bootstrap"
export PATH="$work/depot_tools:$PATH" DEPOT_TOOLS_UPDATE=0
cd "$work/chromium-workspace"
git init -q chromium
git -C chromium remote add origin https://github.com/W3Dev/chromium.git
git -C chromium fetch --depth 1 origin "$fork_sha"
git -C chromium checkout --detach FETCH_HEAD
test "$(git -C chromium rev-parse HEAD)" = "$fork_sha"
python3 "$repo/scripts/chromium/source-layout.py" apply --fork "$PWD/chromium" --base "$fork_sha"
git -C chromium diff --check
ln -s chromium src
gclient config --spec 'solutions = [{"name": "chromium", "url": "https://github.com/W3Dev/chromium.git", "managed": False}]'
gclient sync --no-history --nohooks
gclient runhooks
gclient revinfo --actual --output-json=dependency-revisions.json
```

The pinned fork's `DEPS` file and hooks select dependencies for the host.
Keep `dependency-revisions.json` with the build record. To compare a second
checkout, repeat the setup on the same platform, sort the two JSON objects
with `jq -S .`, and compare them with `diff -u`. Git dependencies have commit
IDs. Other entries can identify a package or versioned object through its URL.
Also record the Xcode/SDK version, GN arguments and build logs. [Resolved Linux dependencies](.agents/tasks/2026-09-11/01-prototype/evidence/native-linux-deps-2026-12-02.json) · [Resolved Apple Silicon dependencies](.agents/tasks/2026-09-11/01-prototype/evidence/native-macos-deps-2026-12-02.json).

On an Apple Silicon Mac, select the Xcode SDK as described in the build
workflow and put `sccache` 0.20.1 on `PATH`. From the workspace prepared above,
run the same build, packaging and native test commands that the hosted job uses:

```sh
export GITHUB_WORKSPACE="$repo" RUNNER_TEMP="$work" DEPOT_TOOLS="$work/depot_tools"
bash "$repo/infra/ci/build-macos-fork.sh"
bash "$repo/infra/ci/verify-macos-fork.sh"
```

The packaged app and native test summary are in `$work`.

### Launching an Apple Silicon development artifact

For the December 5 Apple Silicon development package, use `export BUILD_RUN_ID=47504981112`. Its build, headless smoke check and native test suite passed. For a later build, use its original package-producing run ID. The development artifact is available for seven days after upload. The following commands verify the archive, unpack it into a fresh directory, and open a fixture page using a separate Chromium profile.

```sh
(
  set -eu
  mac_test_dir="$(mktemp -d)"
  cd "$mac_test_dir"
  gh run download "$BUILD_RUN_ID" --repo W3DevTech/cloud-chromium --name chromium-arm64-development
  shasum -a 256 -c Chromium-macOS-arm64.sha256
  ditto -x -k Chromium-macOS-arm64.zip .
  printf '%s\n' '<title>Cloud Chromium launch check</title><p>Cloud Chromium is running.</p>' > launch.html
  open -n "$mac_test_dir/Chromium.app" --args --user-data-dir="$mac_test_dir/profile" \
    --no-first-run --no-default-browser-check "file://$mac_test_dir/launch.html"
  printf 'Development app and isolated profile: %s\n' "$mac_test_dir"
)
```

The expected page title is **Cloud Chromium launch check**. After quitting the app, the printed directory contains the development bundle, archive and disposable test profile. The signed distribution status is documented below.

## Mac-to-Linux acceptance

The acceptance workflow builds both fork binaries from the same `chromium/` source layout. By default the packaged arm64 app runs on a GitHub-hosted Mac and its x86-64 worker runs on a separate Ubuntu Actions runner. Both runners connect outbound through a time-limited WireGuard relay on the approved Linux host. The Mac reaches the worker’s test issuer, product service and website through pinned SSH and loopback forwards. [Acceptance workflow](.github/workflows/mac-linux-acceptance.yml) · [Relay setup and cleanup](infra/ci/README.md#native-actions-worker-over-wireguard).

For a cold build, start the package and verification jobs first.

```sh
gh workflow run mac-linux-acceptance.yml --repo W3DevTech/cloud-chromium --ref main -f build_only=true
```

If a build reaches its time limit, check which artifacts its completed run actually uploaded:

```sh
gh api "repos/W3DevTech/cloud-chromium/actions/runs/$RUN_ID/artifacts" \
  --jq '.artifacts[] | [.name, .expired, .expires_at] | @tsv'
```

Continue each unfinished platform from its latest unexpired checkpoint. The two checkpoints can come from different runs. For example, to resume both:

```sh
gh workflow run mac-linux-acceptance.yml --repo W3DevTech/cloud-chromium --ref main \
  -f build_only=true -f mac_checkpoint_run_id="$MAC_CHECKPOINT_RUN_ID" \
  -f linux_checkpoint_run_id="$LINUX_CHECKPOINT_RUN_ID"
```

If Linux needs another build while the Mac job is still running, start Linux independently. The runner restores the checkpoint on a matching Ubuntu image and starts from clean source after an image change.

```sh
gh workflow run mac-linux-acceptance.yml --repo W3DevTech/cloud-chromium --ref main \
  -f build_only=true -f linux_build_only=true -f linux_checkpoint_run_id="$LINUX_CHECKPOINT_RUN_ID"
```

A matching Ubuntu image can acquire newer system packages. If the checkpoint verifier rejects the installed build dependencies, repeat the Linux-only command with `linux_checkpoint_run_id` omitted to build from clean output. [Observed package drift](.agents/tasks/2026-09-11/01-prototype/evidence/native-build-checkpoints-2026-12-02.md).

If one platform already passed and uploaded its package, supply its `mac_build_run_id` or `linux_build_run_id` in place of its checkpoint input. Keep the **original package-producing run ID** for each platform. A continuation that reuses a package does not upload a fresh copy or extend its expiry. The Linux worker package is retained for seven days, the Mac development package for seven days, and intermediate build checkpoints for one day. Check the original artifact’s expiry before provisioning the relay.

Once both packages are available, start a fresh relay using the setup above. Set `MAC_BUILD_RUN_ID` to the completed run that uploaded `chromium-arm64-development` and passed its Mac build job. Set `LINUX_BUILD_RUN_ID` to the completed run that uploaded `linux-fork-worker` and passed its Linux job. These IDs can be the same.

```sh
gh workflow run mac-linux-acceptance.yml --repo W3DevTech/cloud-chromium --ref main \
  -f build_only=false -f worker_network=native-wireguard -f network_change_check=true -f viewer_network_profile_check=true \
  -f mac_build_run_id="$MAC_BUILD_RUN_ID" -f linux_build_run_id="$LINUX_BUILD_RUN_ID"
```

The workflow checks artifact provenance against the selected native source and build recipes, runs the Linux suite with a fresh Dex issuer, then connects the Mac. The `mac-linux-guest-resources` artifact records the tested arm64 executable and archive digests, the six journey outcomes, and worker CPU and memory samples. The `mac-linux-host-location` artifact records both hosts’ provider, region, revision and job URL. A standalone network probe verifies Dex discovery and cross-host PKCE sign-in before the packaged client is available. The optional `runner-vm` route boots a Debian guest on the Mac. Software-emulated Linux timed out during fresh browser startup in preflight. [Native connectivity probe](.github/workflows/native-worker-network.yml) · [Guest preflight](.agents/tasks/2026-09-11/01-prototype/evidence/WP-06-private-worker-preflight-2026-12-01.md).

The ordinary-tab move journey starts in a signed-in, paired local Space with human control. In its registered viewer page, expand **Move a local tab to a Cloud Space**, choose the website tab and an active Cloud Space under your control, then select **Move tab**. The destination opens the URL using its own website account. If the source website asks about unsaved changes, **Leave** allows the move to close the original tab. **Cancel** keeps the original tab and its draft. The panel reports the outcome, including a partial move if the destination has already opened the URL. The hosted journey checks both choices with separate source URLs and verifies the preexisting destination tab survives.

D2 remains open for production provider, region and budget. Cloud acceptance requires the operator-owned
GitHub environment and temporary relay described in [CI setup](infra/ci/README.md);
secret values are provisioned at run time and must not be copied into this
repository.

## Local Linux browser path

The Sway launcher and local agent integration runner expect
`deps/chromium/out/Release/CloudChromium` under the repository root.
Before building, compare `git -C deps/chromium rev-parse HEAD` with
`git rev-parse HEAD:deps/chromium`. If they differ, preserve any local
changes and check for a mounted checkout before switching versions.

To test a separate existing binary, set `CC_CHROME` for Sway,
`CLOUD_CHROME_TEST_CHROME_BINARY` for integration tests, or
`CLOUD_CHROME_CHROME_BINARY` for the standalone control plane.
Use absolute paths so child processes can change working directories.

## Publishing the complete Chromium source

[W3Dev/chromium](https://github.com/W3Dev/chromium) has two branches per published version.
`cloudchromium/<version>` is the unchanged upstream commit pinned by
`deps/chromium`. CI checks out that commit and applies the layout once.
`cloudchromium/<version>-patched` is a public snapshot of the resulting source
tree. Never use the snapshot as the gitlink or apply the layout to it again.

Keep changes in this repository's `chromium/` patches, overlay and branding
rules. After pushing reviewed changes to main, use a Chromium checkout with
the base object available, `origin` set to `https://github.com/W3Dev/chromium.git`
and Google Chromium as `upstream`. Keep the gclient solution URL aligned with
origin. Preview first, then publish with an account that can push to the fork.

```sh
scripts/chromium/publish-source.sh /path/to/chromium
scripts/chromium/publish-source.sh /path/to/chromium --publish
```

The publisher reads the committed layout at HEAD and uses a temporary index.
It checks the fingerprint, pin and clean remote branch, screens the generated
diff for common credential and artifact patterns, and never stages local files.
Review the source for sensitive data before publishing. The screen cannot
identify every secret. Publication requires main to match origin/main. It
creates a child of the previous snapshot, skips identical trees and verifies
the pushed tree and clean branch. Each new commit records the CloudChromium
revision and layout fingerprint. Do not edit the generated branch directly.

## Updating Chromium

Update the fork pin, the `chromium/` folder (with its `FINGERPRINT`) and the
dependency record together, so the published commit has a matching pin and
source layout. The folder names its own base: `chromium/layout.json` holds a `base`
record (commit, version, release tag, upstream URL), the tools default to it and
refuse any other commit, and `python3 scripts/chromium/source-layout.py check --pin`
fails while the `deps/chromium` gitlink is not that commit. Change the record to
the new base in the same commit as the gitlink. Use `scripts/chromium/export-source.sh`
to regenerate `chromium/` from the edited fork, then
`scripts/chromium/source-fingerprint.sh --check`. The Chromium 160 upgrade is written
up in [.agents/tasks/2026-12-19/03-chromium-160](.agents/tasks/2026-12-19/03-chromium-160/README.md).
To check the previous layout, read it from git history, never from the working tree:
`python3 scripts/chromium/source-layout.py --layout-rev REV check` (and `tree`, `equal`;
`bash scripts/chromium/prove-source-equality.sh` does this for the 155 layout).

```sh
new_fork_sha=FULL_40_CHARACTER_W3DEV_CHROMIUM_SHA
git -C deps/chromium fetch origin "$new_fork_sha"
git -C deps/chromium checkout --detach "$new_fork_sha"
git add deps/chromium
git commit -m "Pin Chromium fork at $new_fork_sha"
```

Port the native changes onto the new fork revision. Apply the folder to the old
base first (a clean working tree of the old pin; `apply-source.sh`), then bring the
tree to the new revision in `deps/chromium`, resolve conflicts in the Chromium
working tree and review each changed API. If the old base object is missing, fetch
it first or port the changes manually. To see what an upgrade breaks before porting,
run `scripts/chromium/trial-newer-chromium.sh` (it is also the weekly
[trial workflow](.github/workflows/chromium-patch-trial.yml)): it lists the failing
edits per file and per feature patch and every branding rule that no longer matches
its exact count. Branding rules fail loudly on purpose: read the listed lines, then
update the rule (or the count) in `chromium/branding/rules.json`.

```sh
scripts/chromium/export-source.sh        # regenerate chromium/ from the deps/chromium working tree
scripts/chromium/export-source.sh --check
git add chromium
git commit --amend --no-edit
```

Export fails, and writes nothing, when a changed or untracked file in `deps/chromium`
is neither exported nor on the small ignore list in `chromium/layout.json`.

From a clean checkout of the candidate outer commit, run the native setup and
dependency comparison above, then check the source layout and run the outer
tests. The checkout helper and both native builds read the gitlink from the
outer commit. When reporting an acceptance result, identify both source inputs:

```sh
git rev-parse HEAD HEAD:deps/chromium
bash scripts/chromium/source-fingerprint.sh
```

Apply the folder to a clean checkout of the new base, and prove that the same
tree comes out as from the developer working tree:

```sh
bash scripts/chromium/check-pinned-patch.sh                       # sparse, strict, against the pin
bash scripts/chromium/prove-source-equality.sh --reference-tree <tree-ish in deps/chromium>
```

Run the full Actions workflow for the candidate, including the sidebar
browser tests and the Mac client journey. Keep failed runs with the upgrade
record. The development app is for internal testing. Developer ID distribution signing
and notarization remain open. The [December 5 acceptance record](.agents/tasks/2026-09-11/01-prototype/evidence/mac-linux-acceptance-2026-12-05.md) lists all six passing Mac-to-Linux journeys and their package identities.

## License

The project’s own code is licensed under the [BSD 3-Clause License](LICENSE).
Chromium and third-party components retain their respective licenses.
