# 02 Split the source patch (phase 2)

Status: done (steps 1 to 3). The layout and tools exist and are tested, every consumer reads the
folder and its fingerprint, and the old patch, its manifest and its generator are removed.
Not committed (the repository owner commits).

Done in the last step: all build, release and CI consumers moved (list below), the old
`scripts/chromium/macos-source.patch`, `macos-source.patch.manifest`, `macos-source-patch.sh` and
`apply-source-patch.sh` removed, the weekly trial reports per file, per feature patch and per
branding rule, and `infra/ci/test-chromium-build-checkpoint.py` fixed and wired into `ci.yml`.

## What changed

One 78,000-line `scripts/chromium/macos-source.patch` (220 new files plus edits to 161
Chromium files, built from a hand-kept path list) is now the folder `chromium/`:

```
chromium/
  layout.json            which patch each changed Chromium file belongs to, where new files
                         may live (overlay patterns), the explicit ignore list
  FINGERPRINT            one hash for the whole folder (written by export)
  overlay/<chromium path> 220 files that are entirely ours, as ordinary source files
  patches/series          patch order (generated)
  patches/NNNN-*.patch    edits to Chromium files, one patch per feature (10 patches)
  branding/rules.json     CloudChromium product-name changes, generated from rules
```

Result on the pinned base = base, then branding rules, then the patches in series order
(strict), then the overlay files. A Chromium file is edited by exactly one patch.

| Patch | Files |
| --- | --- |
| 0010-branding-build | executable name, bundle icon keys, installer paths, `app.icns` (binary patch) |
| 0100-devtools-page-capture | `content/browser/devtools`, DevTools protocol, thumbnail capturer |
| 0200-account-sync | `components/sync`, sync factory, people handler |
| 0300-profile-picker-accounts | profile picker resources, signin WebUI, strings |
| 0400-settings-account-labs | settings routes, menu, main view, strings |
| 0500-spaces-vertical-tabs | frame, tab strip, toolbar, drag, session restore |
| 0600-webui-command-bar-remote-status | binders, WebUI configs, paks, resource ids, histograms |
| 0700-update-app-menu | app menu icon controller |
| 0750-first-run-landing | startup tab provider |
| 0800-shared-wiring | files that serve several features (global features, prefs, switches, commands, app menu, BUILD.gn files). Named "shared" on purpose |

No file is split by hunk: where a file serves several features it sits whole in
`0800-shared-wiring`.

### Branding rules

17 files (`chromium_strings.grd`, the `*_chromium_strings` and other `.grdp` message files,
`BRANDING`) get their product name from `branding/rules.json`: 812 replacements, no hunks.
A rule is a regular expression per line, a `skip` list of lines to leave alone and an exact
`count`. Kept as `Chromium`: `desc="..."` attributes, comments, "The Chromium Authors",
`<ex>` examples in one file, ChromiumOS, URLs. Everything else that is not a string rule
(executable name, plists, installer paths, icon) is the small `0010-branding-build` patch.

If a string is missing or the count differs, `tree`, `apply` and `export` fail and print
every affected rule with the matching lines (file, rule id, expected vs found, line
numbers), so a Chromium upgrade shows exactly what changed. Update the `count` (or the rule)
after reading it.

## Daily workflow

Edit in `deps/chromium` as before (it holds the only copy of live edits), then:

```
scripts/chromium/export-source.sh            # regenerate chromium/ (read-only towards deps/chromium)
scripts/chromium/export-source.sh --check    # is chromium/ current? (exit 1 and a list if not)
git add chromium && git commit               # commit the folder
```

Export refuses (nothing is written) and lists the files when:

- a new untracked file matches no `overlay` pattern in `layout.json` and is not on the
  `ignore` list (a forgotten path is now an error, not a patch that cannot compile);
- a new file looks like litter (`*~`, `*.orig`, `*.rej`, `*.swp`, `.DS_Store`, `*.pyc`, `*.bak`)
  or would change this repository's tooling (`package.json`, `bunfig.toml`, `.gitignore`...);
- git ignores a file sitting next to exported files (it would silently not ship);
- a changed Chromium file is claimed by no patch in `layout.json`. Add it to a patch's
  `paths`, or run `export --unsorted` to park it in `9900-unsorted.patch` (`check` fails
  while that patch exists).

The ignore list holds two strays in the developer checkout, `testfile` and
`.cc-private-overlay-check` (not ours to ship or delete), each with a reason. Export
verifies itself: it builds the new folder on the base and requires the same git tree as the
working tree (minus the ignore list) before writing anything. Exporting twice gives
byte-identical output.

New feature or new overlay area: add a patch entry (name `NNNN-feature.patch`, ascending)
and/or an `overlay` pattern to `chromium/layout.json`, then export.

Apply to a fresh pinned checkout (never touches files outside the layout):

```
scripts/chromium/apply-source.sh             # strict: no offsets, no fuzz, no reduced context
scripts/chromium/apply-source.sh --dry-run
```

- Clean pinned tree: writes the files. Already applied: says so, exit 0, no change.
- Dirty, partly applied or wrong `HEAD`: exit 1, lists the files, changes nothing.
- It builds the result in a temporary index first, so what it writes is exactly the tree id
  that `tree` and `equal` report.

Other commands (`python3 scripts/chromium/source-layout.py --help`): `check` (static
consistency, needs no Chromium: series, one patch per file, overlay patterns, junk,
`.gitignore`, FINGERPRINT), `tree` (tree id the folder produces), `fingerprint`.

## The fingerprint

`scripts/chromium/source-fingerprint.sh` prints the SHA-256 over every file in `chromium/`
(except `FINGERPRINT`, `.DS_Store`): exec bit, size, content hash and path, sorted by path
bytes. Independent of locale, OS, mtimes and creation order; links are rejected, paths must
be ASCII. `--write` / `--check` use `chromium/FINGERPRINT` (export writes it).
`--rev REV` computes the same value from a commit without checkout and fails for a commit
that has no `chromium/` folder (every commit up to `21bc619`).
`.gitattributes` (`/chromium/** -text -whitespace`) keeps the bytes exact on every checkout.

It replaced the SHA-256 of the single patch everywhere:

| Consumer | What it does now |
| --- | --- |
| `macos-fork-build.yml`, `build-linux-fork.sh` | `source-fingerprint.sh --check` (a stale FINGERPRINT fails the build), then `source-layout.py apply`, then `git diff --check`; Linux writes `linux-worker-source.fingerprint` into the package artifact |
| `macos-cache-warmer.yml`, `run-macos-cache-warmer.py` | extracts `chromium/` of the requested commit, checks its fingerprint against `--rev`, applies it; the manifest records `source_fingerprint` |
| `mac-linux-acceptance.yml`, `provision-linux-guest.sh`, `vnc/install-fork.sh` | compare the package's `linux-worker-source.fingerprint` with `source-fingerprint.sh --rev <producer commit>`; the Mac client record carries `sourceFingerprint` |
| `verify-build-inputs.sh` | producer and current fingerprint must be equal; the old patch-digest exceptions are gone |
| `find-main-macos-package.sh`, `macos-build-resume.sh`, `sweep-rerun-unacquired.py` | native inputs = fork pin, `chromium/FINGERPRINT` read through `read-source-fingerprint.sh` / the contents API, recipe blobs |
| `chromium-build-checkpoint.py` | the checkpoint identity holds `layout_fingerprint`; a different fingerprint at the same pin is a "source transition" (see below) |
| `publish-release-platform.sh` | `BUILD-INFO.txt` line `Native source fingerprint: ...` (earlier releases say `Native source patch SHA-256`) |
| `macos-fork-build.yml` path filter, `find-main-macos-package.sh`, `verify-build-inputs.sh` | `chromium/**`, the pin, the recipe, the workflow and `scripts/chromium/source-layout.py`: the apply tool generates the branding edits and fixes the order, so it is a native input |
| `chromium-patch-check.yml` | on `chromium/**` and `scripts/chromium/**`: fixture tests, then `check-pinned-patch.sh` (strict, sparse clone of the pin) |
| `chromium-patch-trial.yml`, `trial-newer-chromium.sh`, `patch-check.py` | weekly trial, see below |

Old scheme never matches: a commit without `chromium/FINGERPRINT` reads as `no-source-layout`
(contents API 404), which equals nothing, not even another old commit; a failed lookup fails
the job and never reads as a match. Existing checkpoints and packages from the single-patch scheme
are discarded by design (their manifest has `patch_sha256` and no `layout_fingerprint`; their package has
`linux-worker-source.sha256`, not `.fingerprint`).

### Checkpoint across source changes

Same fork pin, different fingerprint: the reader exports the old and the current `chromium/` from
git, builds both Chromium trees with `source-layout.py tree --object-dir` (private objects, the fork's
index untouched), reverses the difference on the checkout to verify the old identity, and restores the
current source. `source-layout.py` options (`--layout --fork --base --object-dir`) work before and after
the subcommand. `test_only_exact_macos_smoke_pythonpath_addition_is_compatible` failed because it compared
the live `build-macos-fork.sh` with digests recorded for one old commit. It now (a) checks the recorded
digest pair against the commit that made the change (skipped when that history is absent) and (b) tests the
mechanism, exactly the recorded pair accepted and anything else refused, on a synthetic recipe.

### Weekly trial

`trial-newer-chromium.sh` fetches the files the layout touches (`patch-check.py sparse`: patch targets,
branding files, overlay paths) from the pin (control, must show 0 failed edits, 0 unmatched rules), the newest
stable and the newest dev Chromium, and reports in the job summary: edits failing per file, per feature patch
(also with one line of context), shifted edits, changed binary blobs, our new files that now exist upstream,
and every branding rule whose count no longer matches (file, rule, expected, found). The patches are placed
against the branded content, as `tree` does.

## How to prove equality

```
scripts/chromium/prove-source-equality.sh                        # against the old patch in history (commit 21bc619)
scripts/chromium/prove-source-equality.sh --reference-rev REV[:PATH]   # a patch from this repository's history
scripts/chromium/prove-source-equality.sh --reference-patch OTHER.patch
scripts/chromium/prove-source-equality.sh --reference-tree <any tree-ish in deps/chromium>
```

It applies the reference (patch via `git apply --cached`, or a tree) and the layout to the
pinned base in a temporary index and temporary object directory, and compares `write-tree`
ids (modes and the binary file included). Exit 0 prints `EQUAL`; otherwise it lists every
path that differs. Result now (base `f1f1c8be96a1`, base tree `1690d4f5e6c0`):

```
reference: 8188d33cdfebff3227ff262fc319d55b095bb35d  (patch 21bc6193264f:scripts/chromium/macos-source.patch)
layout:    8188d33cdfebff3227ff262fc319d55b095bb35d  (fingerprint 6c05731875771bae95bfd1a74ed1c1c308a8f8af4e989dc1be131eb188206276...)
EQUAL
```

## Tests

```
python3 scripts/chromium/test-source-layout.py          # fixtures + consumers + real base (skips the real part without deps/chromium or history)
python3 scripts/chromium/test-source-layout.py RealBaseTests
python3 scripts/chromium/test-patch-check.py            # upgrade trial (per patch, per file, branding), sparse patterns, fetch-sparse
python3 infra/ci/test-chromium-build-checkpoint.py      # checkpoint transitions across source layouts, old scheme refused
bash infra/ci/test-find-main-macos-package.sh           # package lookup by fingerprint, fake gh
bash infra/ci/test-macos-build-resume.sh                # resume decision, fake gh
python3 -m unittest infra/ci/test-sweep-rerun-unacquired.py infra/ci/test-decide-rerun-unacquired.py
bash infra/ci/test-publish-release-platform.sh          # BUILD-INFO records the fingerprint
```

`ci.yml` (job `ci-scripts`) runs `source-layout.py check`, the layout and trial tests, the checkpoint tests
and the package lookup test; `chromium-patch-check.yml` runs the layout tests and `check-pinned-patch.sh`.
The checkpoint test with a real Siso miniature (`CLOUD_CHROME_TEST_CHROMIUM_SOURCE`) is skipped without a Chromium
toolchain; it was updated to layouts but could not run here.

Fixtures (small git repos): fingerprint (known answer, locale, mtimes, order, modes, rename,
`--rev` with autocrlf), branding rules (what is kept, count mismatch, missing string),
export (layout content, twice identical, read-only towards the fork: index, refs, objects
unchanged, every refusal above writes nothing), export then apply reproduces the tree,
apply repeat/dirty/partial/wrong revision/dry run, offsets and changed context rejected,
Chromium upgrade failure listing, `check` findings, equality (patch, history revision, tree, content and mode
differences), options before and after the subcommand, repo tooling (nothing in `chromium/` is git-ignored,
attributes, tsconfig and bun globs), consumers (nothing reads the old patch or a patch digest, path filters
cover `chromium/**`, builds use the tool and `--check`, CI wiring, no bash 4 features in scripts that run on
macOS). Real base: `check`, `equal`, and apply to a sparse shared clone of the pinned revision giving tree
`8188d33c...`, applied twice. Python 3.7+, git only, no GNU options.

## Earlier releases

Every tag up to `v2026-12-17` carries the single patch and its own README with the matching rebuild
steps; the root README says so and shows the digest check for them. Nothing in the new tools reads those tags.
