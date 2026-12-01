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

## Mac-to-Linux acceptance

The [acceptance workflow](.github/workflows/mac-linux-acceptance.yml) builds
both fork binaries from the same native patch. Its final job runs the arm64
Mac app on a GitHub-hosted Mac and the x86-64 worker in a Debian VM on
that runner. The Mac reaches the guest's Dex issuer, TLS control gateway
and synthetic test page through loopback SSH forwards. The guest creates
its own test accounts for each run. The workflow saves guest memory and process
measurements in `mac-linux-guest-resources`. After the Mac job finishes,
`mac-linux-host-location` records its provider, region, revision and job URL
from GitHub’s setup log.

To start a complete run from the default branch:

```sh
gh workflow run mac-linux-acceptance.yml --repo W3DevTech/cloud-chromium --ref main
```

A successful macOS build from either the standalone build workflow or a
completed full acceptance workflow on this repository's main branch can be supplied
with `-f mac_build_run_id=RUN_ID` while its artifact is available. The job
checks the native gitlink and patch before using the binary. Supply a prior
full workflow's successful Linux job with `-f linux_build_run_id=RUN_ID`
to reuse its worker binary when the native source, build recipe and packaging
recipe match. Ubuntu verifies the artifact checksums and runs the current
Linux suite with a fresh Dex issuer before the Mac connects. The separate [connectivity check](.github/workflows/mac-linux-connectivity.yml)
tests the route with a response generated in the Linux guest.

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
