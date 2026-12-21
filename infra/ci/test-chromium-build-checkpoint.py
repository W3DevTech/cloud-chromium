#!/usr/bin/env python3
"""Focused tests for source-layout-aware checkpoint restoration."""

from __future__ import annotations

import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from unittest import mock
import unittest

HERE = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("checkpoint", HERE / "chromium-build-checkpoint.py")
assert SPEC and SPEC.loader
MODULE = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = MODULE
SPEC.loader.exec_module(MODULE)


def git(root: Path, *args: str) -> str:
    return subprocess.check_output(["git", *args], cwd=root, text=True, stderr=subprocess.STDOUT).strip()


def init_repo(path: Path) -> None:
    path.mkdir(parents=True, exist_ok=True)
    git(path, "init", "-q")
    git(path, "config", "user.name", "checkpoint test")
    git(path, "config", "user.email", "checkpoint-test@localhost")


def commit(path: Path, message: str, fork: str | None = None) -> str:
    git(path, "add", "-A")
    if fork:
        git(path, "update-index", "--add", "--cacheinfo", f"160000,{fork},deps/chromium")
    git(path, "commit", "-qm", message)
    return git(path, "rev-parse", "HEAD")


REPO = HERE.parents[1]
LAYOUT_TOOL = REPO / "scripts" / "chromium" / "source-layout.py"


def edit_patch(source: Path, base: str, relative: str, text: str) -> bytes:
    """A git patch that rewrites one tracked file of the fork fixture, leaving the checkout as it was."""
    (source / relative).write_text(text)
    patch = subprocess.check_output(["git", "diff", "--binary", "HEAD", "--", relative], cwd=source)
    git(source, "checkout", "-q", "--", relative)
    return patch


def write_layout(outer: Path, patch: bytes, overlay: dict[str, str], base: str) -> None:
    """Replace outer/chromium/ with a one-patch layout: the patch edits tracked files, overlay adds new ones.

    Like the real layout it carries a base record (the fork commit it is made for); the layout tool
    refuses any other --base, so the fixture must exercise that check too."""
    folder = outer / MODULE.LAYOUT
    if folder.exists():
        shutil.rmtree(folder)
    (folder / "patches").mkdir(parents=True)
    (folder / "branding").mkdir()
    (folder / "layout.json").write_text(json.dumps({
        "format": 1,
        "base": {"commit": base, "version": "1.0.0.0", "tag": "1.0.0.0", "upstream": "https://example.invalid/chromium/src"},
        "unsorted_patch": "9900-unsorted.patch", "ignore": [], "overlay": ["*.txt"],
        "patches": [{"name": "0100-fixture.patch", "description": "Fixture edit.", "paths": ["header.h", "base.txt"]}]}))
    (folder / "branding" / "rules.json").write_text(json.dumps({"format": 1, "files": []}))
    (folder / "patches" / "series").write_text("0100-fixture.patch\n")
    (folder / "patches" / "0100-fixture.patch").write_bytes(b"# 0100-fixture.patch\n\n" + patch)
    for name, text in overlay.items():
        (folder / "overlay" / name).parent.mkdir(parents=True, exist_ok=True)
        (folder / "overlay" / name).write_text(text)


def apply_layout(outer: Path, source: Path, base: str) -> None:
    """Put the fork checkout at the layout, with the same tool the build uses."""
    subprocess.run([sys.executable, str(LAYOUT_TOOL), "--layout", str(outer / MODULE.LAYOUT), "--fork", str(source),
                    "--base", base, "apply"], check=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)


def command(args: list[str], *, cwd: Path, env: dict[str, str]) -> subprocess.CompletedProcess:
    return subprocess.run(args, cwd=cwd, env=env, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT)


class IdentityDriftTest(unittest.TestCase):
    """A resume must not fail because the runner image moved the host Python to a new patch release."""

    def test_differing_fields_are_named_without_values(self) -> None:
        old = {"a": 1, "toolchain": {"python": "Python 3.15", "xcode": "26.6"}, "only_old": 1}
        new = {"a": 1, "toolchain": {"python": "Python 3.16", "xcode": "26.6"}, "only_new": 2}
        self.assertEqual(
            MODULE.differing_identity_fields(old, new),
            ["only_new", "only_old", "toolchain.python"],
        )
        self.assertEqual(MODULE.differing_identity_fields(old, old), [])

    def test_identity_records_only_major_and_minor_of_the_host_python(self) -> None:
        source = Path(MODULE.__file__).read_text()
        self.assertNotIn('run(sys.executable, "--version")', source)
        self.assertIn('"Python %d.%d" % sys.version_info[:2]', source)


class UnhashedInputRetimeTest(unittest.TestCase):
    """Files Siso knows only by size and time must get their recorded time back on a plain resume."""

    def entry(self, path: Path, mod_time: int, **fields) -> dict:
        return {"name": str(path), "id": {"mod_time": mod_time}, "kind": 1,
                "size": path.stat().st_size, **fields}

    def test_only_older_regular_files_of_the_recorded_size_inside_the_checkout_move(self) -> None:
        with tempfile.TemporaryDirectory(prefix="checkpoint-unhashed-") as temp:
            root = Path(temp).resolve()
            source, output, elsewhere = root / "src", root / "src/out/Release", root / "elsewhere"
            for directory in (source / "build", output, elsewhere):
                directory.mkdir(parents=True, exist_ok=True)
            tool = source / "build/tool.py"
            tool.write_text("print(1)\n")
            changed = source / "build/changed.py"
            changed.write_text("print(2)\n")
            hashed = source / "build/hashed.py"
            hashed.write_text("print(3)\n")
            generated = output / "generated.txt"
            generated.write_text("generated\n")
            outside = elsewhere / "outside.txt"
            outside.write_text("outside\n")
            newer = source / "build/newer.py"
            newer.write_text("print(4)\n")
            link = source / "build/link.py"
            link.symlink_to(tool)
            recorded = 1_700_000_000_000_000_123
            current = recorded + 7 * 3600 * 1_000_000_000
            for path in (tool, changed, hashed, generated, outside):
                os.utime(path, ns=(current, current))
            os.utime(newer, ns=(recorded - 1000, recorded - 1000))
            entries = [
                self.entry(tool, recorded),
                self.entry(changed, recorded) | {"size": changed.stat().st_size + 1},
                self.entry(hashed, recorded, digest={"hash": "x", "size_bytes": 9}),
                self.entry(generated, recorded),
                self.entry(outside, recorded),
                self.entry(newer, recorded),
                self.entry(tool, recorded) | {"name": str(link)},
                self.entry(tool, recorded) | {"name": "relative/path.py"},
                self.entry(tool, recorded) | {"name": str(source / "gone.py")},
                self.entry(tool, recorded) | {"cmd_hash": "output"},
            ]
            restored, skipped = MODULE.retime_unhashed_inputs(source, output, entries)
            self.assertEqual(tool.stat().st_mtime_ns, recorded)
            self.assertEqual(changed.stat().st_mtime_ns, current, "a different size means different bytes")
            self.assertEqual(hashed.stat().st_mtime_ns, current, "hashed files are handled by their hash")
            self.assertEqual(generated.stat().st_mtime_ns, current, "build output is never retimed here")
            self.assertEqual(outside.stat().st_mtime_ns, current, "only the checkout is retimed")
            self.assertEqual(newer.stat().st_mtime_ns, recorded - 1000, "a time is never moved forward")
            self.assertEqual((restored, skipped), (1, 6))

    def test_a_plain_resume_is_required(self) -> None:
        with tempfile.TemporaryDirectory(prefix="checkpoint-unhashed-gate-") as temp:
            checkpoint = Path(temp)
            manifest = {"version": MODULE.VERSION, "state": "in_progress", "run_id": 7, "outer_head": "o" * 40,
                        "identity": {"fork_head": "f" * 40, "layout_fingerprint": "layout-a"}}
            (checkpoint / "checkpoint-manifest.json").write_text(json.dumps(manifest))
            fingerprints = {None: "layout-a", "old": "layout-a", "new": "layout-a"}
            outer = Path("/outer")

            def gate(fork_head: str, layouts: dict, state: str = "in_progress") -> bool:
                (checkpoint / "checkpoint-manifest.json").write_text(
                    json.dumps(manifest | {"state": state}))
                with mock.patch.object(MODULE, "run", return_value=fork_head), \
                        mock.patch.object(MODULE, "verified_transition_heads",
                                          return_value=(outer, "old", "new")), \
                        mock.patch.object(MODULE, "layout_fingerprint",
                                          side_effect=lambda _outer, revision=None: layouts[revision]):
                    return MODULE.checkpoint_matches_current_source(Path("/src"), str(checkpoint))

            self.assertTrue(gate("f" * 40, fingerprints))
            self.assertFalse(gate("e" * 40, fingerprints), "another fork commit")
            self.assertFalse(gate("f" * 40, fingerprints | {"new": "layout-b"}), "a source transition")
            self.assertFalse(gate("f" * 40, fingerprints | {"old": "layout-b"}), "a tampered manifest")
            self.assertFalse(gate("f" * 40, fingerprints | {None: "layout-b"}), "a dirty layout folder")
            self.assertFalse(gate("f" * 40, fingerprints, state="complete"))
            self.assertFalse(MODULE.checkpoint_matches_current_source(Path("/src"), None))


class CheckpointPatchTransitionTest(unittest.TestCase):
    def test_checkpoint_retains_crashpad_build_products_only(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            produced = ["obj/third_party/crashpad/crashpad/util/mig_output/notifyUser.o",
                        "obj/third_party/crashpad/crashpad/util.ninja",
                        "obj/third_party/crashpad/crashpad/libutil.a",
                        "gen/third_party/crashpad/crashpad/util/notifyUser.c",
                        "gen/third_party/crashpad/crashpad/util/notify.h"]
            excluded = ["crashpad/pending/report.dmp", "Crash Reports/completed/report.dmp",
                        "obj/third_party/crashpad/test.dmp", "Profile/crashpad/test.o"]
            for name in produced + excluded:
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"test")
            (root / "obj/third_party/crashpad/symlink.o").symlink_to(root / excluded[0])
            actual = {p.relative_to(root).as_posix() for p in MODULE.checkpoint_files(root) if p.is_file()}
            self.assertEqual(actual, set(produced))

    def test_public_restore_rebuilds_real_siso_target_and_fails_closed(self) -> None:
        chromium_root = os.environ.get("CLOUD_CHROME_TEST_CHROMIUM_SOURCE")
        if not chromium_root:
            self.skipTest("set CLOUD_CHROME_TEST_CHROMIUM_SOURCE to a pinned Chromium checkout")
        chromium = Path(chromium_root).resolve()
        required_tools = {
            "buildtools/linux64/gn": chromium / "buildtools/linux64/gn",
            "third_party/siso/cipd/siso": chromium / "third_party/siso/cipd/siso",
            "third_party/llvm-build/Release+Asserts/bin/clang": chromium / "third_party/llvm-build/Release+Asserts/bin/clang",
            "third_party/llvm-build/Release+Asserts/bin/clang++": chromium / "third_party/llvm-build/Release+Asserts/bin/clang++",
            "third_party/llvm-build/Release+Asserts/bin/ld.lld": chromium / "third_party/llvm-build/Release+Asserts/bin/ld.lld",
            "third_party/llvm-build/Release+Asserts/bin/llvm-ar": chromium / "third_party/llvm-build/Release+Asserts/bin/llvm-ar",
            "third_party/rust-toolchain/bin/rustc": chromium / "third_party/rust-toolchain/bin/rustc",
        }
        if any(not path.is_file() for path in required_tools.values()):
            self.skipTest("pinned Chromium toolchain is unavailable for the real Siso miniature")

        with tempfile.TemporaryDirectory(prefix="checkpoint-siso-restore-",
                                         dir=os.environ.get("CLOUD_CHROME_TEST_TMPDIR")) as temp:
            root = Path(temp)
            source, outer = root / "chromium", root / "outer"
            output = source / "out" / "CloudChromeMini"
            init_repo(source)
            (source / "build").mkdir()
            buildflag_generator = source / "build/write_buildflag_header.py"
            buildflag_generator.write_text(
                "#!/usr/bin/env python3\n"
                "from pathlib import Path\n"
                "import sys\n"
                "output = Path(sys.argv[1])\n"
                "output.parent.mkdir(parents=True, exist_ok=True)\n"
                "output.write_text('#define GENERATED_VALUE 42\\n')\n"
            )
            (source / "header.h").write_text('#define VALUE "base"\n')
            (source / "gclient-managed.txt").write_text("checkout baseline\n")
            (source / "main.cc").write_text(
                '#include "header.h"\n#include "gen/debugging_buildflags.h"\n#include <cstdio>\n'
                'int unrelated();\n'
                'int main() { std::printf("%s %d %d\\n", VALUE, GENERATED_VALUE, unrelated()); }\n')
            (source / "empty.h").touch()
            (source / "unrelated.cc").write_text('#include "empty.h"\nint unrelated() { return 7; }\n')
            (source / ".gitignore").write_text("/out/\n")
            for relative, target in required_tools.items():
                destination = source / relative
                destination.parent.mkdir(parents=True, exist_ok=True)
                destination.symlink_to(target)
            git(source, "add", "-A")
            git(source, "commit", "-qm", "miniature pinned fork")
            fork = git(source, "rev-parse", "HEAD")
            patches = {}
            for name, value in (("old", '#define VALUE "old"'),
                                ("current", '#define VALUE "new"')):
                (source / "header.h").write_text(value + "\n")
                patches[name] = subprocess.check_output(
                    ["git", "diff", "--binary", "HEAD", "--", "header.h"], cwd=source)
                git(source, "reset", "--hard", fork)
            old_patch, current_patch = patches["old"], patches["current"]
            self.assertEqual(len('#define VALUE "old"\n'), len('#define VALUE "new"\n'))
            (source / "gclient-managed.txt").write_text("runner generated tracked state\n")
            (source / "gclient-untracked.txt").write_text("runner generated untracked state\n")

            init_repo(outer)
            (outer / "deps").mkdir()
            write_layout(outer, old_patch, {}, fork)
            # The real recipe list of the platform (the GN arguments file and its reader included).
            for relative in MODULE.recipe_files("linux"):
                target = outer / relative
                target.parent.mkdir(parents=True, exist_ok=True)
                if relative == MODULE.CHECKPOINT_READER:
                    target.write_bytes((HERE / "chromium-build-checkpoint.py").read_bytes())
                elif relative.startswith("infra/ci/gn-args"):
                    target.write_bytes((REPO / relative).read_bytes())
                else:
                    target.write_text("fixed recipe fixture\n")
            old_head = commit(outer, "previous main", fork)

            depot = root / "depot_tools"
            init_repo(depot)
            (depot / "README").write_text("depot fixture\n")
            git(depot, "add", "README")
            git(depot, "commit", "-qm", "depot fixture")
            env = dict(os.environ)
            env.update({"GITHUB_WORKSPACE": str(outer), "DEPOT_TOOLS": str(depot),
                        "GITHUB_RUN_ID": "789456123", "GITHUB_RUN_ATTEMPT": "1"})

            subprocess.run(["git", "apply", "--binary"], cwd=source, input=old_patch, check=True)
            output.mkdir(parents=True)
            (output / "args.gn").write_text("is_debug = false\n")
            (output / "toolchain.ninja").write_text(
                "rule generate_header\n"
                "  command = python3 ../../build/write_buildflag_header.py $out\n"
                "  description = GEN $out\n"
                "build gen/debugging_buildflags.h: generate_header ../../build/write_buildflag_header.py\n")
            (output / "build.ninja").write_text(
                f"clang = {source / 'third_party/llvm-build/Release+Asserts/bin/clang++'}\n"
                "subninja toolchain.ninja\n"
                "rule cxx\n"
                "  command = $clang -I. -std=c++17 -c $in -o $out -MD -MF $out.d -MT $out\n"
                "  depfile = $out.d\n"
                "  deps = gcc\n"
                "  description = CXX $out\n"
                "rule link\n"
                "  command = $clang $in -fuse-ld=lld -o $out\n"
                "  description = LINK $out\n"
                "build main.o: cxx ../../main.cc | gen/debugging_buildflags.h\n"
                "build unrelated.o: cxx ../../unrelated.cc\n"
                "build mini-browser: link main.o unrelated.o\n")
            siso = str(source / "third_party/siso/cipd/siso")
            first_build = command([siso, "ninja", "-C", str(output), "mini-browser"],
                                  cwd=source, env=env)
            self.assertEqual(first_build.returncode, 0, first_build.stdout)
            self.assertIn("GEN gen/debugging_buildflags.h", first_build.stdout)
            initial_run = subprocess.check_output([str(output / "mini-browser")], text=True).strip()
            self.assertEqual(initial_run, "old 42 7")
            generated_header = output / "gen/debugging_buildflags.h"
            generated_header_bytes = generated_header.read_bytes()
            generated_header_hash = MODULE.sha256_file(generated_header)
            generated_header_mtime = generated_header.stat().st_mtime_ns
            unrelated_object = output / "unrelated.o"
            unrelated_hash = MODULE.sha256_file(unrelated_object)
            unrelated_mtime = unrelated_object.stat().st_mtime_ns

            # Reproduce the checkpoint's missing-digest record for this tracked
            # generator while preserving its build outputs and all other state.
            exported_state = json.loads(subprocess.check_output(
                [siso, "fs", "export", "-C", str(output)], cwd=source, text=True))
            generator_name = str(buildflag_generator.resolve())
            exported_state["entries"] = [entry for entry in exported_state.get("entries", [])
                                         if entry.get("name") != generator_name]
            missing_digests = exported_state.setdefault("missing_digests", [])
            if generator_name not in missing_digests:
                missing_digests.append(generator_name)
            imported_state = subprocess.run(
                [siso, "fs", "import", "-C", str(output)], cwd=source, env=env,
                input=json.dumps(exported_state), text=True, stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT)
            self.assertEqual(imported_state.returncode, 0, imported_state.stdout)

            checkpoint = root / "checkpoint"
            create = command([sys.executable, str(HERE / "chromium-build-checkpoint.py"), "create",
                              "--source", str(source), "--output", str(output), "--platform", "linux",
                              "--gn-args", "is_debug=false", "--destination", str(checkpoint)],
                             cwd=outer, env=env)
            self.assertEqual(create.returncode, 0, create.stdout)
            shutil.rmtree(output)

            write_layout(outer, current_patch, {}, fork)
            current_head = commit(outer, "current main with header change", fork)
            subprocess.run(["git", "apply", "--binary", "--reverse"], cwd=source,
                           input=old_patch, check=True)
            subprocess.run(["git", "apply", "--binary"], cwd=source,
                           input=current_patch, check=True)
            env.update({"GITHUB_REPOSITORY": "W3DevTech/cloud-chromium", "GITHUB_REF": "refs/heads/main",
                        "GITHUB_SHA": current_head,
                        "CLOUD_CHROME_EXPECTED_CHECKPOINT_RUN_ID": "789456123",
                        "CLOUD_CHROME_EXPECTED_CHECKPOINT_OUTER_HEAD": old_head})

            restore = command([sys.executable, str(HERE / "chromium-build-checkpoint.py"), "restore",
                               "--source", str(source), "--output", str(output), "--platform", "linux",
                               "--gn-args", "is_debug=false", "--checkpoint", str(checkpoint)],
                              cwd=outer, env=env)
            self.assertEqual(restore.returncode, 0, restore.stdout)
            self.assertIn(MODULE.layout_fingerprint(outer, old_head), restore.stdout)
            self.assertIn(MODULE.layout_fingerprint(outer, current_head), restore.stdout)
            self.assertEqual((source / "header.h").read_text(), '#define VALUE "new"\n')
            self.assertEqual((source / "gclient-managed.txt").read_text(),
                             "runner generated tracked state\n")
            self.assertEqual((source / "gclient-untracked.txt").read_text(),
                             "runner generated untracked state\n")
            self.assertEqual(subprocess.check_output([str(output / "mini-browser")], text=True).strip(),
                             "old 42 7")
            # A fresh checkout gives unchanged empty headers a new timestamp.
            os.utime(source / "empty.h", None)
            os.utime(buildflag_generator, ns=(
                buildflag_generator.stat().st_atime_ns, generated_header_mtime + 5 * 60 * 60 * 1_000_000_000))
            env["CLOUD_CHROME_BUILD_CHECKPOINT_DIR"] = str(checkpoint)
            retime = command([sys.executable, str(HERE / "chromium-build-checkpoint.py"), "retime",
                              "--source", str(source), "--output", str(output)], cwd=outer, env=env)
            self.assertEqual(retime.returncode, 0, retime.stdout)
            self.assertIn("restored_missing_generators=1", retime.stdout)
            del env["CLOUD_CHROME_BUILD_CHECKPOINT_DIR"]
            resumed = command([siso, "ninja", "-C", str(output), "mini-browser"],
                              cwd=source, env=env)
            self.assertEqual(resumed.returncode, 0, resumed.stdout)
            self.assertNotIn("GEN gen/debugging_buildflags.h", resumed.stdout)
            self.assertIn("CXX main.o", resumed.stdout)
            self.assertIn("LINK mini-browser", resumed.stdout)
            self.assertNotIn("CXX unrelated.o", resumed.stdout)
            self.assertEqual(MODULE.sha256_file(unrelated_object), unrelated_hash)
            self.assertEqual(unrelated_object.stat().st_mtime_ns, unrelated_mtime)
            self.assertEqual(generated_header.read_bytes(), generated_header_bytes)
            self.assertEqual(MODULE.sha256_file(generated_header), generated_header_hash)
            self.assertEqual(generated_header.stat().st_mtime_ns, generated_header_mtime)
            self.assertEqual(subprocess.check_output([str(output / "mini-browser")], text=True).strip(),
                             "new 42 7")

            # A changed generator must not inherit the restored timestamp. Build
            # a trusted source transition that changes only the generator on top
            # of the current layout, then verify both the provenance guard and
            # the real Siso edge regenerate its header.
            original_generator = buildflag_generator.read_bytes()
            changed_generator = original_generator.replace(
                b"GENERATED_VALUE 42", b"GENERATED_VALUE 99")
            self.assertNotEqual(changed_generator, original_generator)
            buildflag_generator.write_bytes(changed_generator)
            changed_generator_patch = subprocess.check_output(
                ["git", "diff", "--binary", "HEAD"], cwd=source)
            buildflag_generator.write_bytes(original_generator)
            with tempfile.TemporaryDirectory(prefix="checkpoint-generator-delta-") as scratch:
                for label, patch in (("current", current_patch), ("changed", changed_generator_patch)):
                    write_layout(Path(scratch) / label, patch, {}, fork)
                (Path(scratch) / "private").mkdir()
                _, old_tree, changed_tree, git_env = MODULE.patch_delta(
                    source, Path(scratch) / "current" / MODULE.LAYOUT, Path(scratch) / "changed" / MODULE.LAYOUT,
                    Path(scratch) / "private")
                changed_paths = MODULE.tree_change_paths(
                    source, old_tree, changed_tree, env=git_env)
                self.assertIn(b"build/write_buildflag_header.py", changed_paths)

                buildflag_generator.write_bytes(changed_generator)
                os.utime(buildflag_generator, None)
                changed_generator_mtime = buildflag_generator.stat().st_mtime_ns
                self.assertGreater(changed_generator_mtime, generated_header_mtime)
                restored_changed, skipped_changed = MODULE.retime_missing_generator_inputs(
                    source, output,
                    {"missing_digests": [str(buildflag_generator.resolve())], "entries": []},
                    old_tree, changed_tree, changed_paths, git_env)
                self.assertEqual((restored_changed, skipped_changed), (0, 1))
                self.assertEqual(buildflag_generator.stat().st_mtime_ns, changed_generator_mtime)

                changed_build = command([siso, "ninja", "-C", str(output), "mini-browser"],
                                        cwd=source, env=env)
                self.assertEqual(changed_build.returncode, 0, changed_build.stdout)
                self.assertIn("GEN gen/debugging_buildflags.h", changed_build.stdout)
                self.assertNotEqual(MODULE.sha256_file(generated_header), generated_header_hash)
                self.assertEqual(generated_header.read_text(), "#define GENERATED_VALUE 99\n")
                self.assertEqual(subprocess.check_output([str(output / "mini-browser")],
                                                        text=True).strip(), "new 99 7")

                buildflag_generator.write_bytes(original_generator)
                os.utime(buildflag_generator, None)
                restored_build = command([siso, "ninja", "-C", str(output), "mini-browser"],
                                         cwd=source, env=env)
                self.assertEqual(restored_build.returncode, 0, restored_build.stdout)
                self.assertIn("GEN gen/debugging_buildflags.h", restored_build.stdout)
                self.assertEqual(generated_header.read_bytes(), generated_header_bytes)
                self.assertEqual(subprocess.check_output([str(output / "mini-browser")],
                                                        text=True).strip(), "new 42 7")

            try:
                old_reader = subprocess.check_output(
                    ["git", "show", "d689123:infra/ci/chromium-build-checkpoint.py"],
                    cwd=HERE.parents[1])
            except subprocess.CalledProcessError:
                self.skipTest("the recorded old checkpoint reader commit is unavailable")
            old_reader_digest = hashlib.sha256(old_reader).hexdigest()
            self.assertIn(old_reader_digest, MODULE.KNOWN_OLD_READER_DIGESTS)
            current_reader = (outer / MODULE.CHECKPOINT_READER).read_bytes()
            (outer / MODULE.CHECKPOINT_READER).write_bytes(old_reader)
            git(outer, "add", MODULE.CHECKPOINT_READER)
            same_patch_old_head = commit(outer, "same patch with recorded old reader", fork)
            same_patch_checkpoint = root / "checkpoint-same-patch"
            same_create = command([sys.executable, str(HERE / "chromium-build-checkpoint.py"), "create",
                                   "--source", str(source), "--output", str(output), "--platform", "linux",
                                   "--gn-args", "is_debug=false", "--destination", str(same_patch_checkpoint)],
                                  cwd=outer, env=env)
            self.assertEqual(same_create.returncode, 0, same_create.stdout)
            (outer / MODULE.CHECKPOINT_READER).write_bytes(current_reader)
            git(outer, "add", MODULE.CHECKPOINT_READER)
            same_patch_current_head = commit(outer, "same patch with current reader", fork)
            env.update({"GITHUB_SHA": same_patch_current_head,
                        "CLOUD_CHROME_EXPECTED_CHECKPOINT_OUTER_HEAD": same_patch_old_head})

            shutil.rmtree(output)
            same_patch_restore = command([sys.executable, str(HERE / "chromium-build-checkpoint.py"), "restore",
                                          "--source", str(source), "--output", str(output), "--platform", "linux",
                                          "--gn-args", "is_debug=false", "--checkpoint", str(same_patch_checkpoint)],
                                         cwd=outer, env=env)
            self.assertEqual(same_patch_restore.returncode, 0, same_patch_restore.stdout)
            for required in MODULE.REQUIRED:
                self.assertTrue((output / required).exists(), f"restored checkpoint is missing {required}")
            self.assertEqual(MODULE.sha256_file(unrelated_object), unrelated_hash)
            self.assertEqual((output / "mini-browser").is_file(), True)
            # Siso records no hash for a file it never needed one for, only its size and time.
            # A fresh checkout then makes everything built from that file look out of date.
            exported_state = json.loads(subprocess.check_output(
                [siso, "fs", "export", "-C", str(output)], cwd=source, text=True))
            unhashed_name = str((source / "unrelated.cc").resolve())
            for entry in exported_state["entries"]:
                if entry.get("name") == unhashed_name:
                    entry.pop("digest")
                    entry["size"] = (source / "unrelated.cc").stat().st_size
            imported_state = subprocess.run(
                [siso, "fs", "import", "-C", str(output)], cwd=source, env=env,
                input=json.dumps(exported_state), text=True, stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT)
            self.assertEqual(imported_state.returncode, 0, imported_state.stdout)
            os.utime(source / "unrelated.cc", None)
            env["CLOUD_CHROME_BUILD_CHECKPOINT_DIR"] = str(same_patch_checkpoint)
            retime_unhashed = command([sys.executable, str(HERE / "chromium-build-checkpoint.py"), "retime",
                                       "--source", str(source), "--output", str(output)], cwd=outer, env=env)
            del env["CLOUD_CHROME_BUILD_CHECKPOINT_DIR"]
            self.assertEqual(retime_unhashed.returncode, 0, retime_unhashed.stdout)
            self.assertIn("unhashed_inputs_restored=1", retime_unhashed.stdout)
            retime_noop = command([sys.executable, str(HERE / "chromium-build-checkpoint.py"), "retime",
                                   "--source", str(source), "--output", str(output)], cwd=outer, env=env)
            self.assertEqual(retime_noop.returncode, 0, retime_noop.stdout)
            unrelated_mtime_after_restore = unrelated_object.stat().st_mtime_ns
            no_op = command([siso, "ninja", "-C", str(output), "mini-browser"], cwd=source, env=env)
            self.assertEqual(no_op.returncode, 0, no_op.stdout)
            self.assertNotIn("CXX ", no_op.stdout)
            self.assertNotIn("LINK ", no_op.stdout)
            self.assertEqual(unrelated_object.stat().st_mtime_ns, unrelated_mtime_after_restore)
            self.assertEqual(subprocess.check_output([str(output / "mini-browser")], text=True).strip(),
                             "new 42 7")

            shutil.rmtree(output)
            unrelated = source / "unrelated-local-edit.cc"
            unrelated.write_text("local state outside the committed patch\n")
            failed_transition = command([sys.executable, str(HERE / "chromium-build-checkpoint.py"), "restore",
                                         "--source", str(source), "--output", str(output), "--platform", "linux",
                                         "--gn-args", "is_debug=false", "--checkpoint", str(same_patch_checkpoint)],
                                        cwd=outer, env=env)
            self.assertNotEqual(failed_transition.returncode, 0, failed_transition.stdout)
            self.assertFalse(output.exists(), "dirty source permitted checkpoint publication")
            self.assertEqual(unrelated.read_text(), "local state outside the committed patch\n")
            self.assertEqual((source / "header.h").read_text(), '#define VALUE "new"\n')
            unrelated.unlink()

            manifest_path = same_patch_checkpoint / "checkpoint-manifest.json"
            manifest = json.loads(manifest_path.read_text())
            manifest["identity"]["gn_args"] = "tampered"
            manifest_path.write_text(json.dumps(manifest))
            rejected = command([sys.executable, str(HERE / "chromium-build-checkpoint.py"), "restore",
                                "--source", str(source), "--output", str(output), "--platform", "linux",
                                "--gn-args", "is_debug=false", "--checkpoint", str(same_patch_checkpoint)],
                               cwd=outer, env=env)
            self.assertNotEqual(rejected.returncode, 0, rejected.stdout)
            self.assertFalse(output.exists(), "invalid checkpoint was published to the output path")
            self.assertEqual((source / "header.h").read_text(), '#define VALUE "new"\n',
                             "failed validation did not restore the current source patch")

    def test_private_index_delta_round_trips_old_and_current_layouts(self) -> None:
        with tempfile.TemporaryDirectory(prefix="checkpoint-layout-test-") as temp:
            root = Path(temp)
            source, outer = root / "chromium", root / "outer"
            init_repo(source)
            (source / "base.txt").write_text("value=0\n")
            (source / "header.h").write_text("header=0\n")
            git(source, "add", "base.txt", "header.h")
            git(source, "commit", "-qm", "fork base")
            fork = git(source, "rev-parse", "HEAD")
            old_patch = edit_patch(source, fork, "base.txt", "value=1\n")
            current_patch = edit_patch(source, fork, "base.txt", "value=2\n")

            init_repo(outer)
            write_layout(outer, old_patch, {"old.txt": "old\n"}, fork)
            old_head = commit(outer, "previous main", fork)
            write_layout(outer, current_patch, {"new.txt": "new\n"}, fork)
            current_head = commit(outer, "current main", fork)
            apply_layout(outer, source, fork)
            self.assertEqual((source / "base.txt").read_text(), "value=2\n")
            old_fingerprint = MODULE.layout_fingerprint(outer, old_head)
            self.assertNotEqual(old_fingerprint, MODULE.layout_fingerprint(outer, current_head))
            self.assertEqual(MODULE.layout_fingerprint(outer), MODULE.layout_fingerprint(outer, current_head))
            starting_fingerprint = MODULE.source_fingerprint(source)
            with tempfile.TemporaryDirectory(prefix="private-index-") as private:
                with MODULE.checkpoint_source(source, outer, old_head, current_head,
                                              Path(private)) as prior_layout:
                    self.assertEqual(prior_layout, old_fingerprint)
                    self.assertEqual((source / "base.txt").read_text(), "value=1\n")
                    self.assertTrue((source / "old.txt").exists())
                    self.assertFalse((source / "new.txt").exists())
                    self.assertEqual(git(source, "diff", "--cached", "--binary"), "")
                    self.assertNotEqual(MODULE.source_fingerprint(source), starting_fingerprint)
            self.assertEqual(MODULE.source_fingerprint(source), starting_fingerprint)
            with tempfile.TemporaryDirectory(prefix="private-index-recovery-") as private:
                original_apply = MODULE.apply_delta

                def fail_forward(path: Path, delta: bytes, reverse: bool = False) -> None:
                    if reverse:
                        original_apply(path, delta, reverse=True)
                    else:
                        raise RuntimeError("injected forward-delta failure")

                with mock.patch.object(MODULE, "apply_delta", side_effect=fail_forward):
                    with self.assertRaisesRegex(RuntimeError, "source was reconstructed"):
                        with MODULE.checkpoint_source(source, outer, old_head, current_head,
                                                      Path(private)):
                            pass
                self.assertEqual((source / "base.txt").read_text(), "value=2\n")
                self.assertTrue((source / "new.txt").exists())
                self.assertFalse((source / "old.txt").exists())
                self.assertEqual(MODULE.source_fingerprint(source), starting_fingerprint)
            self.assertEqual((source / "base.txt").read_text(), "value=2\n")
            self.assertTrue((source / "new.txt").exists())
            self.assertFalse((source / "old.txt").exists())

            (source / "local-edit.txt").write_text("must be preserved\n")
            with tempfile.TemporaryDirectory(prefix="private-index-reject-") as private:
                with self.assertRaisesRegex(RuntimeError, "synthetic full-identity mismatch"):
                    with MODULE.checkpoint_source(
                        source, outer, old_head, current_head, Path(private)):
                        raise RuntimeError("synthetic full-identity mismatch")
            self.assertEqual((source / "local-edit.txt").read_text(), "must be preserved\n")

    def test_checkpoint_from_the_single_patch_scheme_never_matches(self) -> None:
        """A checkpoint made before the source layout folder existed has no layout identity."""
        with tempfile.TemporaryDirectory(prefix="checkpoint-old-scheme-") as temp:
            root = Path(temp)
            source, outer = root / "chromium", root / "outer"
            init_repo(source)
            (source / "base.txt").write_text("value=0\n")
            git(source, "add", "base.txt")
            git(source, "commit", "-qm", "fork base")
            fork = git(source, "rev-parse", "HEAD")
            init_repo(outer)
            (outer / "scripts/chromium").mkdir(parents=True)
            (outer / "scripts/chromium/macos-source.patch").write_text("the old single patch\n")
            old_head = commit(outer, "single patch scheme", fork)
            write_layout(outer, edit_patch(source, fork, "base.txt", "value=1\n"), {}, fork)
            current_head = commit(outer, "source layout folder", fork)
            apply_layout(outer, source, fork)
            with self.assertRaisesRegex(RuntimeError, "single-patch scheme has no such folder"):
                MODULE.layout_fingerprint(outer, old_head)
            with tempfile.TemporaryDirectory(prefix="old-scheme-scratch-") as private:
                with self.assertRaises(RuntimeError):
                    with MODULE.checkpoint_source(source, outer, old_head, current_head, Path(private)):
                        self.fail("a checkpoint from the old scheme must not be accepted")
            self.assertEqual((source / "base.txt").read_text(), "value=1\n")
            # An old manifest carries patch_sha256 and no layout_fingerprint: the identities differ.
            identity_keys = set(MODULE.identity.__code__.co_consts) | set(MODULE.identity.__code__.co_names)
            self.assertIn("layout_fingerprint", identity_keys)
            self.assertNotIn("patch_sha256", identity_keys)

    def test_apple_linker_version_requires_matching_source_and_graph(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary).resolve()
            source = root / "src"
            driver = source / MODULE.APPLE_LINKER
            driver.parent.mkdir(parents=True)
            driver.write_text("original")
            expected = MODULE.apple_linker_digest(source)
            graph = root / "toolchain.ninja"
            command = "  command = TOOL_VERSION={} ../../build/toolchain/apple/linker_driver.py -Wcrl,driver,clang++"
            graph.write_text(command.format(1000) + "\n")
            os.utime(driver, (2000, 2000))
            MODULE.restore_apple_linker_version(source, root, expected)
            self.assertEqual(driver.stat().st_mtime_ns, 1000_000_000_000)

            driver.write_text("changed")
            os.utime(driver, (2000, 2000))
            MODULE.restore_apple_linker_version(source, root, expected)
            self.assertEqual(driver.stat().st_mtime_ns, 2000_000_000_000)

            graph.write_text(command.format(1000) + "\n" + command.format(1500) + "\n")
            MODULE.restore_apple_linker_version(source, root, MODULE.apple_linker_digest(source))
            self.assertEqual(driver.stat().st_mtime_ns, 2000_000_000_000)

    def test_only_exact_cross_space_sidebar_case_is_compatible(self) -> None:
        with tempfile.TemporaryDirectory(prefix="sidebar-recipe-test-") as temp:
            outer = Path(temp)
            init_repo(outer)
            verifier = outer / MODULE.SIDEBAR_VERIFIER
            verifier.parent.mkdir(parents=True)
            old_bytes = (b"sidebar_cases = [\n"
                         b'    "SidebarCreatesAndReopensPersistentLocalSpace",\n'
                         b"]\n")
            verifier.write_bytes(old_bytes)
            other = outer / "recipe.sh"
            other.write_text("same recipe\n")
            old_head = commit(outer, "old recipe")
            old_recipes = {
                MODULE.SIDEBAR_VERIFIER: hashlib.sha256(old_bytes).hexdigest(),
                "recipe.sh": hashlib.sha256(b"same recipe\n").hexdigest(),
            }
            addition = MODULE.SIDEBAR_CASE_ADDITION
            new_bytes = old_bytes.replace(MODULE.SIDEBAR_CASE_ANCHOR,
                                          MODULE.SIDEBAR_CASE_ANCHOR + addition, 1)
            verifier.write_bytes(new_bytes)
            current_head = commit(outer, "one additional required case")
            expected = {"build_recipe_sha256": {
                MODULE.SIDEBAR_VERIFIER: hashlib.sha256(new_bytes).hexdigest(),
                "recipe.sh": old_recipes["recipe.sh"],
            }}
            adjusted = MODULE.compatible_transition_identity(
                expected, {"build_recipe_sha256": old_recipes}, outer=outer,
                old_head=old_head, current_head=current_head)
            self.assertEqual(adjusted["build_recipe_sha256"], old_recipes)

            verifier.write_bytes(new_bytes + b"# unrelated change\n")
            bad_head = commit(outer, "extra verifier change")
            with self.assertRaisesRegex(RuntimeError, "sidebar verifier changed"):
                MODULE.compatible_transition_identity(
                    expected, {"build_recipe_sha256": old_recipes}, outer=outer,
                    old_head=old_head, current_head=bad_head)

            verifier.write_bytes(new_bytes)
            other.write_text("unrelated recipe change\n")
            bad_recipe_head = commit(outer, "unrelated recipe change")
            with self.assertRaisesRegex(RuntimeError, "checkpoint recipe changed incompatibly: recipe.sh"):
                MODULE.compatible_transition_identity(
                    expected, {"build_recipe_sha256": old_recipes}, outer=outer,
                    old_head=old_head, current_head=bad_recipe_head)

    def test_recipe_includes_the_gn_arguments_file_of_each_platform(self) -> None:
        for platform in ("linux", "macos"):
            recipe = MODULE.recipe_files(platform)
            self.assertIn(f"infra/ci/gn-args/{platform}.gn", recipe)
            self.assertIn("infra/ci/gn-args.py", recipe)
            self.assertNotIn(f"infra/ci/gn-args/{'macos' if platform == 'linux' else 'linux'}.gn", recipe)
            for relative in recipe:
                self.assertTrue((REPO / relative).is_file(), relative)

    def test_a_changed_build_argument_makes_older_checkpoints_unusable(self) -> None:
        """DCHECKs and codecs change every compiled object, so a checkpoint must not survive them."""
        name = "infra/ci/gn-args/linux.gn"
        with tempfile.TemporaryDirectory(prefix="gn-args-recipe-test-") as temp:
            outer = Path(temp)
            init_repo(outer)
            (outer / name).parent.mkdir(parents=True)
            (outer / name).write_text("is_debug=false\nsome_argument=true\n")
            old_head = commit(outer, "argument on")
            old_recipes = {name: hashlib.sha256((outer / name).read_bytes()).hexdigest()}
            (outer / name).write_text("is_debug=false\nsome_argument=false\n")
            current_head = commit(outer, "argument off")
            expected = {"build_recipe_sha256": {name: hashlib.sha256((outer / name).read_bytes()).hexdigest()}}
            with self.assertRaisesRegex(RuntimeError, f"checkpoint recipe changed incompatibly: {name}"):
                MODULE.compatible_transition_identity(
                    expected, {"build_recipe_sha256": old_recipes}, outer=outer,
                    old_head=old_head, current_head=current_head)
            # A checkpoint from before the arguments file existed has another recipe file set.
            with self.assertRaisesRegex(RuntimeError, "checkpoint build recipe file set changed"):
                MODULE.compatible_transition_identity(
                    expected, {"build_recipe_sha256": {"infra/ci/build-linux-fork.sh": "0" * 64}}, outer=outer,
                    old_head=old_head, current_head=current_head)
            # Unchanged arguments stay compatible.
            self.assertEqual(MODULE.compatible_transition_identity(
                expected, {"build_recipe_sha256": expected["build_recipe_sha256"]}, outer=outer,
                old_head=current_head, current_head=current_head)["build_recipe_sha256"], expected["build_recipe_sha256"])

    def test_recorded_smoke_recipe_digests_are_the_commit_that_made_the_change(self) -> None:
        """MACOS_SMOKE_PYTHONPATH_RECIPE names the exact old and new build-macos-fork.sh of one commit.

        build-macos-fork.sh keeps changing, so the live file cannot be compared with the recorded
        pair; the pair is checked against the commit that introduced the addition instead.
        """
        try:
            old, new = (subprocess.check_output(
                ["git", "show", f"{revision}:infra/ci/build-macos-fork.sh"], cwd=REPO, stderr=subprocess.DEVNULL)
                for revision in ("153b5cf^", "153b5cf"))
        except (subprocess.CalledProcessError, FileNotFoundError):
            self.skipTest("commit 153b5cf (smoke test PYTHONPATH change) is not in this checkout's history")
        self.assertEqual(tuple(hashlib.sha256(value).hexdigest() for value in (old, new)),
                         MODULE.MACOS_SMOKE_PYTHONPATH_RECIPE)
        self.assertEqual(new.count(self.NEW_LINE), 1)
        self.assertEqual(new.replace(self.NEW_LINE, self.OLD_LINE, 1), old)

    NEW_LINE = (b"PYTHONPATH=third_party/catapult/telemetry/third_party/png:"
                b"third_party/catapult/third_party/six python3")
    OLD_LINE = b"PYTHONPATH=third_party/catapult/telemetry/third_party/png python3"

    def test_only_exact_macos_smoke_pythonpath_addition_is_compatible(self) -> None:
        """The mechanism: exactly the recorded (old, new) pair is accepted, nothing else.

        Uses a synthetic recipe and a recorded pair patched to its digests, so the test does not
        depend on how the live recipe has evolved since the recorded change.
        """
        new_bytes = b"#!/usr/bin/env bash\nPYTHONPATH_PLACEHOLDER\nsign the app\n".replace(
            b"PYTHONPATH_PLACEHOLDER", self.NEW_LINE)
        old_bytes = new_bytes.replace(self.NEW_LINE, self.OLD_LINE, 1)
        self.assertNotEqual(old_bytes, new_bytes)
        pair = tuple(hashlib.sha256(value).hexdigest() for value in (old_bytes, new_bytes))
        # Without the patched pair nothing synthetic is ever compatible.
        self.assertNotEqual(pair, MODULE.MACOS_SMOKE_PYTHONPATH_RECIPE)

        with tempfile.TemporaryDirectory(prefix="macos-smoke-recipe-test-") as temp:
            outer = Path(temp)
            init_repo(outer)
            recipe = outer / "infra/ci/build-macos-fork.sh"
            recipe.parent.mkdir(parents=True)
            recipe.write_bytes(old_bytes)
            other = outer / "recipe.sh"
            other.write_text("same recipe\n")
            old_head = commit(outer, "old macOS smoke recipe")
            old_recipes = {
                "infra/ci/build-macos-fork.sh": pair[0],
                "recipe.sh": hashlib.sha256(b"same recipe\n").hexdigest(),
            }
            recipe.write_bytes(new_bytes)
            current_head = commit(outer, "add Catapult six to smoke test path")
            expected = {"build_recipe_sha256": {
                "infra/ci/build-macos-fork.sh": pair[1],
                "recipe.sh": old_recipes["recipe.sh"],
            }}
            with self.assertRaisesRegex(RuntimeError, "checkpoint recipe changed incompatibly: infra/ci/build-macos-fork.sh"):
                MODULE.compatible_transition_identity(
                    expected, {"build_recipe_sha256": old_recipes}, outer=outer,
                    old_head=old_head, current_head=current_head)
            with mock.patch.object(MODULE, "MACOS_SMOKE_PYTHONPATH_RECIPE", pair):
                adjusted = MODULE.compatible_transition_identity(
                    expected, {"build_recipe_sha256": old_recipes}, outer=outer,
                    old_head=old_head, current_head=current_head)
                self.assertEqual(adjusted["build_recipe_sha256"], old_recipes)

                recipe.write_bytes(new_bytes + b"# unrelated change\n")
                bad_head = commit(outer, "add unrelated recipe change")
                with self.assertRaisesRegex(RuntimeError,
                                            "checkpoint recipe changed incompatibly: infra/ci/build-macos-fork.sh"):
                    MODULE.compatible_transition_identity(
                        expected, {"build_recipe_sha256": old_recipes}, outer=outer,
                        old_head=old_head, current_head=bad_head)


if __name__ == "__main__":
    unittest.main()
