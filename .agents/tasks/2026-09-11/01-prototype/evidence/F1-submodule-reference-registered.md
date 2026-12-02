# F1 submodule reference registered

- Date: 2026-09-11
- Platform: Linux dev container (Ubuntu 24.04.4 LTS)
- Outer repo revision at execution: `e3bc117d81ac73211fa48ca3a96f576c18994dd3`
- Target fork: `https://github.com/W3Dev/chromium.git`
- Resolved target commit: `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`

## Scope

Register Chromium as a git submodule pointer in this repository at `deps/chromium` with a reproducible gitlink reference to W3Dev/chromium.

## Commands

1. `git ls-remote https://github.com/W3Dev/chromium.git HEAD`
2. `mkdir -p deps`
3. Create `.gitmodules` with:
   - `path = deps/chromium`
   - `url = https://github.com/W3Dev/chromium.git`
4. `git update-index --add --cacheinfo 160000,f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1,deps/chromium`
5. `mkdir -p deps/chromium`
6. `git submodule status`
7. `git ls-files -s .gitmodules deps/chromium`
8. `git submodule update --init --depth 1 deps/chromium`
9. `git -C deps/chromium rev-parse HEAD`
10. `git -C deps/chromium remote -v | head -n 2`

## Expected

- `.gitmodules` defines `deps/chromium` with W3Dev/chromium URL.
- Index contains `deps/chromium` as gitlink mode `160000` at the resolved commit.

## Actual

- `git ls-remote` returned `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1` for HEAD.
- `.gitmodules` created with correct path and URL.
- `git submodule status` reported:
  - `-f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1 deps/chromium`
- `git ls-files -s` confirmed gitlink:
  - `160000 f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1 0 deps/chromium`
- Local submodule initialization completed:
  - `Submodule path 'deps/chromium': checked out 'f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1'`
- Local checkout verification:
  - `git -C deps/chromium rev-parse HEAD` returned `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`
  - `git -C deps/chromium remote -v` points to `https://github.com/W3Dev/chromium.git`

## Exit status

- All setup commands completed successfully.

## Notes

- This records submodule metadata and pinning only; full checkout/sync and native builds remain separate M01 tasks.
- The submodule is now initialized locally with a shallow clone at the pinned commit; Chromium dependency sync/build steps are still pending under M01.

### Public native patch round trip on December 2

On the approved x86_64 Linux host, the public checkout at `ef22391` contained a 711,756-byte native patch against `f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1`. Replaying it in a sparse checkout of all affected paths exposed a packaging defect. The original regeneration command produced only 711,111 bytes and `cmp` exited 1. Its tracked paths excluded the profile metrics enum that assigns `kCloudChromeSpace` its value.

The revised helper includes that enum. A separate full checkout of the exact pinned Chromium commit, using local Git objects and a clean working tree, ran the commands below. Both applications exited 0, regeneration and `cmp` exited 0, and the Chromium index tree was identical before and after the checks. The regenerated patch SHA-256 was `b0976a0b766670cc4a98d0aab5e40514def5fb7642145b68cdeff1234b5ef56b`. This check covered the source patch handoff without downloading dependencies or building a browser.

```sh
bash scripts/chromium/apply-source-patch.sh
bash scripts/chromium/apply-source-patch.sh
bash scripts/chromium/macos-source-patch.sh > "$candidate_patch"
cmp scripts/chromium/macos-source.patch "$candidate_patch"
git -C deps/chromium diff --check
```
