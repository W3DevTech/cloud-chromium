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
native changes ship in this repository as a patch against that revision.
From the repository root, initialize the source with these commands.

```sh
git submodule update --init --depth 1 deps/chromium
bash scripts/chromium/apply-source-patch.sh
```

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
To verify the checkout for either build, run these commands from its outer commit.

```sh
git rev-parse HEAD HEAD:deps/chromium
shasum -a 256 scripts/chromium/macos-source.patch
```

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
git -C chromium apply "$repo/scripts/chromium/macos-source.patch"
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

The acceptance workflow builds both fork binaries from the same native patch. By default the packaged arm64 app runs on a GitHub-hosted Mac and its x86-64 worker runs on a separate Ubuntu Actions runner. Both runners connect outbound through a time-limited WireGuard relay on the approved Linux host. The Mac reaches the worker’s test issuer, product service and website through pinned SSH and loopback forwards. [Acceptance workflow](.github/workflows/mac-linux-acceptance.yml) · [Relay setup and cleanup](infra/ci/README.md#native-actions-worker-over-wireguard).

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

## Updating Chromium

Use a fresh update branch and update the fork pin, patch and dependency record
together. The patch-generation helper reads the fork gitlink from the current
outer `HEAD`, so update it before regenerating the patch. Keep the temporary
gitlink-only commit private until the patch is regenerated, then amend it so
the published commit contains a matching fork pin and patch.

```sh
new_fork_sha=FULL_40_CHARACTER_W3DEV_CHROMIUM_SHA
git -C deps/chromium fetch origin "$new_fork_sha"
git -C deps/chromium checkout --detach "$new_fork_sha"
git add deps/chromium
git commit -m "Pin Chromium fork at $new_fork_sha"
```

Port the native changes from the previous patch onto the new fork revision.
If the old base object is available, try a three-way apply; resolve conflicts
in the Chromium working tree and review each changed API. Regenerate and
validate the patch, then amend the gitlink commit. If the old base is missing,
fetch it before the three-way apply or port the changes manually; do not keep
partial `.rej` files or publish a patch that has not been applied to a clean
checkout of the new base.

```sh
git -C deps/chromium apply --3way "$PWD/scripts/chromium/macos-source.patch"
git -C deps/chromium diff --check
candidate_patch="$(mktemp)"
bash scripts/chromium/macos-source-patch.sh > "$candidate_patch"
mv "$candidate_patch" scripts/chromium/macos-source.patch
git add scripts/chromium/macos-source.patch
git commit --amend --no-edit
```

From a clean checkout of the candidate outer commit, run the native setup and
dependency comparison above, then check the source patch and run the outer
tests. The checkout helper and both native builds read the gitlink from the
outer commit. When reporting an acceptance result, identify both source inputs:

```sh
git rev-parse HEAD HEAD:deps/chromium
shasum -a 256 scripts/chromium/macos-source.patch
```

After applying a published patch to a clean fork checkout, regenerate it
with the same helper used for development and compare the bytes:

```sh
candidate_patch="$(mktemp)"
bash scripts/chromium/macos-source-patch.sh > "$candidate_patch"
cmp scripts/chromium/macos-source.patch "$candidate_patch"
```

Run the full Actions workflow for the candidate, including the sidebar
browser tests and the Mac client journey. Keep failed runs with the upgrade
record. The development app is for internal testing. Developer ID distribution signing
and notarization remain open. The [December 5 acceptance record](.agents/tasks/2026-09-11/01-prototype/evidence/mac-linux-acceptance-2026-12-05.md) lists all six passing Mac-to-Linux journeys and their package identities.

## License

The project’s own code is licensed under the [BSD 3-Clause License](LICENSE).
Chromium and third-party components retain their respective licenses.
