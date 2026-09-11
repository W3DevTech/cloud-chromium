# M01 — Reproducible Chromium foundation

Objective: build the exact chosen fork reproducibly on macOS and for a Linux cloud worker.

Scheduling: submodule setup/build execution is deferred by the user. Preserve this module for that later stage; do not make it a prerequisite for authoring shared contracts or service fixtures.

## Proposed files / source references

- Outer repo: `.gitmodules`, `deps/chromium` (gitlink), `scripts/chromium/{bootstrap,build,verify}.ts`, `config/chromium-builds.json`.
- Fork: `chrome/VERSION`, `DEPS`, `chrome/browser/`, `content/public/browser/`, `remoting/`.
- Verified revisions and fork ancestry: [repository research](../research/repos.md). Preserve upstream and third-party license notices.

## Work

1. Resolve `W3Dev/chromium` access, selected branch, revision, version, and upstream relationship. Inspect applicable fork instructions and existing custom code before choosing native seams.
2. In an isolated scratch workdir, prove the proposed gclient solution rooted at `deps/`, named `chromium`, with `managed = False` and the exact fork URL. Verify dependency paths, Git submodule compatibility and pinned-SHA preservation before syncing a working submodule. If unsupported, document a tested layout change rather than silently adding a second checkout.
3. Then register the pinned submodule: URL `https://github.com/W3Dev/chromium.git`, path `deps/chromium`, initial candidate SHA `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`. Revalidate the chosen baseline before implementation. Git recursive submodules do not replace Chromium's `DEPS`/gclient dependency resolver.
4. Ignore generated `.gclient*`, dependency checkouts, build outputs and caches at their actual locations without ignoring the gitlink. Ensure sync does not move the pinned source revision unexpectedly. Use an isolated build volume/workdir if necessary.
5. Keep Bun wrappers thin over `depot_tools`, GN and `autoninja`; record SDK/compiler versions and GN args separately for development and distributable builds.
6. Inventory disk/RAM/toolchain before download/build; do not assume a full Chromium checkout fits. Define a maintained release baseline/security-update process without silently changing the user-selected fork.

## Key results

- **F1:** clean bootstrap reproduces recorded fork SHA and dependency revisions; outer Git sees a gitlink, not vendored source/build outputs.
- **F2:** macOS Apple Silicon binary builds, launches, and loads a test page; log exact toolchain/GN args and visible evidence.
- **F3:** Linux worker binary builds and loads/captures a fixture in the selected rendering environment. Headless/display/GPU choice is recorded.

Track only in [status.md](../status.md). M01 is not complete merely because `git submodule add` succeeds.
