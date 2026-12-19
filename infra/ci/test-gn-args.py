#!/usr/bin/env python3
"""Tests of the GN arguments files (infra/ci/gn-args/<platform>.gn) and of everything that must read them."""

from __future__ import annotations

import importlib.util
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
TOOL = HERE / "gn-args.py"
SPEC = importlib.util.spec_from_file_location("gn_args", TOOL)
assert SPEC and SPEC.loader
MODULE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MODULE)

# What a release must have on every platform.
REQUIRED = {
    "is_debug": "false",
    "is_component_build": "false",
    "dcheck_always_on": "false",
    "proprietary_codecs": "true",
    "ffmpeg_branding": '"Chrome"',
}
# Names that only the arguments files may spell out: a script that lists them again is a second source.
SINGLE_SOURCE_NAMES = ("is_component_build", "symbol_level", "dcheck_always_on", "proprietary_codecs",
                       "ffmpeg_branding", "use_clang_modules")


def run(*args: str) -> subprocess.CompletedProcess:
    return subprocess.run([sys.executable, str(TOOL), *args], text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, env={"PYTHONDONTWRITEBYTECODE": "1", "PATH": "/usr/bin:/bin"})


class FileTests(unittest.TestCase):
    def test_every_platform_has_a_file_with_the_release_arguments(self) -> None:
        for platform in MODULE.PLATFORMS:
            with self.subTest(platform=platform):
                arguments = dict(MODULE.load(platform))
                for name, value in REQUIRED.items():
                    self.assertEqual(arguments.get(name), value, f"{platform}: {name}")

    def test_the_files_have_no_other_files_next_to_them(self) -> None:
        self.assertEqual(sorted(path.name for path in MODULE.DIRECTORY.iterdir()),
                         sorted(f"{platform}.gn" for platform in MODULE.PLATFORMS))

    def test_platforms_stay_equal_until_someone_makes_them_differ_on_purpose(self) -> None:
        # Both platforms build the same product. If a platform needs its own argument, change this test.
        self.assertEqual(MODULE.lines("linux"), MODULE.lines("macos"))

    def test_the_one_line_form_is_what_gn_and_the_checkpoint_expect(self) -> None:
        checkpoint = importlib.util.spec_from_file_location("checkpoint", HERE / "chromium-build-checkpoint.py")
        module = importlib.util.module_from_spec(checkpoint)
        sys.modules[checkpoint.name] = module
        checkpoint.loader.exec_module(module)
        for platform in MODULE.PLATFORMS:
            expected = module.expected_gn_args(MODULE.one_line(platform))
            written = module.parsed_gn_args("\n".join(MODULE.lines(platform)))
            self.assertEqual(expected, written)
            self.assertEqual(expected["ffmpeg_branding"], "Chrome")
            self.assertEqual(len(expected), len(MODULE.load(platform)))


class ReaderTests(unittest.TestCase):
    def test_outputs(self) -> None:
        one_line = run("linux")
        self.assertEqual(one_line.returncode, 0, one_line.stderr)
        self.assertEqual(one_line.stdout.strip(), MODULE.one_line("linux"))
        self.assertNotIn("\n", one_line.stdout.strip())
        self.assertEqual(run("macos", "--lines").stdout.splitlines(), MODULE.lines("macos"))
        self.assertEqual(run("linux", "--path").stdout.strip(), str(MODULE.DIRECTORY / "linux.gn"))

    def test_write_makes_the_args_gn_of_an_output_directory(self) -> None:
        with tempfile.TemporaryDirectory() as temp:
            output = Path(temp) / "out" / "CloudChrome"
            self.assertEqual(run("macos", "--write", str(output)).returncode, 0)
            self.assertEqual((output / "args.gn").read_text().splitlines(), MODULE.lines("macos"))

    def test_omit_leaves_one_argument_out_and_rejects_unknown_names(self) -> None:
        self.assertNotIn("cc_wrapper", MODULE.one_line("linux", ("cc_wrapper",)))
        self.assertIn("dcheck_always_on=false", MODULE.one_line("linux", ("cc_wrapper",)))
        failed = run("linux", "--omit", "no_such_argument")
        self.assertNotEqual(failed.returncode, 0)
        self.assertIn("cannot omit", failed.stderr)

    def test_malformed_files_are_refused(self) -> None:
        cases = {
            "duplicate": "is_debug=false\nis_debug=true\n",
            "spaces around the equals sign": "is_debug = false\n",
            "a value with a space": 'ffmpeg_branding="Chrome Branded"\n',
            "an expression": "symbol_level=1+1\n",
            "a bad name": "Is-Debug=false\n",
            "no value": "is_debug\n",
        }
        original = MODULE.DIRECTORY
        try:
            with tempfile.TemporaryDirectory() as temp:
                MODULE.DIRECTORY = Path(temp)
                for label, text in cases.items():
                    with self.subTest(label):
                        (Path(temp) / "linux.gn").write_text("# comment\n\n" + text)
                        with self.assertRaises(ValueError):
                            MODULE.load("linux")
                (Path(temp) / "linux.gn").write_text("# comment\n\nis_debug=false\n  cc_wrapper=\"sccache\"\n")
                self.assertEqual(MODULE.load("linux"), [("is_debug", "false"), ("cc_wrapper", '"sccache"')])
        finally:
            MODULE.DIRECTORY = original

    def test_unknown_platform(self) -> None:
        self.assertNotEqual(run("windows").returncode, 0)


class ConsumerTests(unittest.TestCase):
    """Nothing but the arguments files lists a build argument; the build scripts and workflows read them."""

    def tracked_scripts(self) -> list[Path]:
        listing = subprocess.check_output(["git", "ls-files", "--cached", "--others", "--exclude-standard", "-z",
                                           "--", "infra", "scripts", ".github", "Makefile", "RELEASING.md"],
                                          cwd=REPO).split(b"\0")
        paths = [REPO / name.decode() for name in listing if name]
        return [path for path in paths if path.is_file() and
                (path.suffix in {".sh", ".py", ".yml", ".yaml"} or path.name == "Makefile")]

    def test_no_script_repeats_the_arguments(self) -> None:
        this_test = Path(__file__).resolve()
        for path in self.tracked_scripts():
            if path.resolve() == this_test or MODULE.DIRECTORY in path.resolve().parents:
                continue
            text = path.read_text(errors="replace")
            for name in SINGLE_SOURCE_NAMES:
                if name in text:
                    self.fail(f"{path.relative_to(REPO)} spells out the build argument {name}; "
                              f"read infra/ci/gn-args/<platform>.gn through infra/ci/gn-args.py")

    def test_every_build_reads_the_file(self) -> None:
        expectations = {
            "infra/ci/build-linux-fork.sh": ('gn-args.py" linux)',),
            "infra/ci/build-macos-fork.sh": ('gn-args.py" macos)', 'gn-args.py" macos --write'),
            ".github/workflows/macos-fork-build.yml": ("gn-args.py macos)",),
            ".github/workflows/mac-linux-acceptance.yml": ("gn-args.py linux)",),
            ".github/workflows/macos-cache-warmer.yml": ("gn-args.py\" macos --write",),
            "Makefile": ("gn-args.py\" linux --lines",),
        }
        for relative, needles in expectations.items():
            text = (REPO / relative).read_text()
            for needle in needles:
                self.assertIn(needle, text, relative)

    def test_the_cache_warmer_expects_exactly_the_macos_file(self) -> None:
        spec = importlib.util.spec_from_file_location("warmer", REPO / "scripts/chromium/run-macos-cache-warmer.py")
        warmer = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(warmer)
        self.assertEqual(warmer.EXPECTED_GN_ARGS, MODULE.lines("macos"))

    def test_changes_to_the_files_reach_the_workflow_triggers_and_the_package_checks(self) -> None:
        workflow = (REPO / ".github/workflows/macos-fork-build.yml").read_text()
        for needle in ('"infra/ci/gn-args.py"', '"infra/ci/gn-args/macos.gn"'):
            self.assertIn(needle, workflow)
        verify = (REPO / "infra/ci/verify-build-inputs.sh").read_text()
        for needle in ("infra/ci/gn-args/macos.gn", "infra/ci/gn-args/linux.gn", "infra/ci/gn-args.py"):
            self.assertIn(needle, verify)

    def test_every_script_still_parses(self) -> None:
        for relative in ("infra/ci/build-linux-fork.sh", "infra/ci/build-macos-fork.sh"):
            subprocess.run(["bash", "-n", str(REPO / relative)], check=True)


if __name__ == "__main__":
    unittest.main()
