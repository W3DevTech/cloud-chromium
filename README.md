# Cloud Chromium

Cloud Chromium is a browser prototype for isolated Spaces, per-Space human
and agent control, and browser sessions running on a Linux worker. Selecting
a local Space brings its own profile window to the front. Website sign-ins
stay inside that profile. A tab transfer reopens a URL in the destination
Space using the destination's session.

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

## License

The project’s own code is licensed under the [BSD 3-Clause License](LICENSE).
Chromium and third-party components retain their respective licenses.
