# Cloud Chromium

Cloud Chromium is a browser prototype for isolated Spaces, per-Space human
and agent control, and browser sessions running on a Linux worker. Selecting
a local Space brings its own profile window to the front. Website sign-ins
stay inside that profile. A tab transfer reopens a URL in the destination
Space using the destination's session.

The [prototype support matrix](.agents/tasks/2026-09-11/01-prototype/evidence/prototype-support.md) records tested platforms and remaining acceptance checks.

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
uses Dex and a public client with PKCE. The [Linux worker](infra/worker-image/README.md)
runs Chromium with a private profile volume.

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

### Launching an Apple Silicon development artifact

On an Apple Silicon Mac, set `BUILD_RUN_ID` to a completed run whose Mac build job passed. The development artifact is available for one day after upload. The following commands verify the archive, unpack it into a fresh directory, and open a fixture page using a separate Chromium profile.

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

Once both build jobs succeed, start a fresh relay using the setup above. Set `BUILD_RUN_ID` to that successful run and start the full product test while its artifacts are available.

```sh
gh workflow run mac-linux-acceptance.yml --repo W3DevTech/cloud-chromium --ref main \
  -f worker_network=native-wireguard -f mac_build_run_id="$BUILD_RUN_ID" -f linux_build_run_id="$BUILD_RUN_ID"
```

The workflow checks artifact provenance against the selected native source and build recipes, runs the Linux suite with a fresh Dex issuer, then connects the Mac. The `mac-linux-guest-resources` artifact records the tested arm64 executable and archive digests, the four journey outcomes, and worker CPU and memory samples. The `mac-linux-host-location` artifact records both hosts’ provider, region, revision and job URL. A standalone network probe verifies Dex discovery before the packaged client is available. The optional `runner-vm` route boots a Debian guest on the Mac. Software-emulated Linux timed out during fresh browser startup in preflight. [Native connectivity probe](.github/workflows/native-worker-network.yml) · [Guest preflight](.agents/tasks/2026-09-11/01-prototype/evidence/WP-06-private-worker-preflight-2026-12-01.md).

## Updating Chromium

Use a fresh checkout for a native upgrade. Commit the new public fork revision
as the `deps/chromium` gitlink and regenerate the native patch against that
revision. Resolve any changed Chromium APIs in the fork before generating the
patch. Include the project's new native files in the patch. From a separate
clean checkout of the candidate revision, run the two native setup commands
above, then run `git -C deps/chromium diff --check` and the outer tests.
The checkout helper and both native builds read the gitlink from the outer
commit. When reporting an acceptance result, identify both source inputs:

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
record. A successful build produces an unsigned development app for internal
testing. Signing and notarization for public binary distribution are pending.

## License

The project’s own code is licensed under the [BSD 3-Clause License](LICENSE).
Chromium and third-party components retain their respective licenses.
