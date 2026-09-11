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
