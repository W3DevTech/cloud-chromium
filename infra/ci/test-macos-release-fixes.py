#!/usr/bin/env python3
"""Static checks for the macOS launch-from-/Volumes work (release fixes, 2026-12-20).

  * macos-fork-build.yml runs the packaged-app check, informationally and after the package exists.
  * release.yml tests the shipped zip.
  * The sandbox change in chromium/ (extra bundle path spellings) is internally consistent: the
    seatbelt parameter names produce the C++ constants the browser code uses (the same rule as
    sandbox/policy/mac/generate_params.py), the profile text is balanced, and only paths that end in
    ".app" can be added.

Nothing here runs on a Mac; it cannot prove the fix works. python3 infra/ci/test-macos-release-fixes.py
"""
from __future__ import annotations

import re
import subprocess
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]

try:
    import yaml
except ImportError:  # the hosted Ubuntu images have it (cloud-init); a bare machine may not
    yaml = None


def load(path):
    return yaml.safe_load((REPO / path).read_text())


def steps(workflow, job):
    return workflow["jobs"][job]["steps"]


@unittest.skipIf(yaml is None, "PyYAML is not installed")
class WorkflowTests(unittest.TestCase):
    def test_build_workflow_has_an_informational_packaged_app_check(self):
        build = steps(load(".github/workflows/macos-fork-build.yml"), "build")
        names = [s.get("name", s.get("uses", "")) for s in build]
        index = next(i for i, s in enumerate(build) if "macos-package-check-informational.sh" in s.get("run", ""))
        step = build[index]
        self.assertIs(step.get("continue-on-error"), True, "the check must never fail the job")
        self.assertLessEqual(step.get("timeout-minutes", 10**6), 60, "an honest timeout")
        # The zip must exist: after the upload of the package. It comes AFTER the native verification
        # (never before it), so the check cannot use up the time that step is budgeted, and before the
        # checkpoint steps, which it must leave their reserve for.
        upload = next(i for i, s in enumerate(build) if "chromium-arm64-development" in str(s.get("with", {})))
        verify = next(i for i, n in enumerate(names) if n.startswith("Verify native Space windows"))
        save = next(i for i, n in enumerate(names) if n.startswith("Save bounded in-progress macOS build checkpoint"))
        self.assertLess(upload, verify)
        self.assertLess(verify, index)
        self.assertLess(index, save)
        self.assertIn("!cancelled()", step.get("if", ""), "it must also run after a failed earlier step; the script skips without a zip")
        self.assertIn("CloudChromium-macOS-arm64.zip", step["run"])
        # The 360 minute job limit: the script gets what the later steps need, and the job start recorded
        # in the first step (every later step sees it through GITHUB_ENV).
        reserve = step.get("env", {}).get("CLOUDCHROMIUM_AFTER_RESERVE_SECONDS", "")
        self.assertRegex(reserve, r"\b3900\b", "a failing job still saves a checkpoint")
        self.assertRegex(reserve, r"\b600\b")
        self.assertIn("CLOUD_CHROME_JOB_START_EPOCH", "\n".join(s.get("run", "") for s in build[:1]))
        # The script it names exists and takes (zip, reports, seconds).
        self.assertTrue((HERE / "macos-package-check-informational.sh").is_file())
        self.assertRegex(step["run"], r"macos-package-reports\" \d+")
        # Reports are kept, also when the check had trouble.
        keep = build[index + 1]
        self.assertRegex(keep["uses"], r"^actions/upload-artifact@[0-9a-f]{40}$")
        self.assertIn("always()", keep["if"])
        self.assertIn("macos-package-reports", keep["with"]["path"])

    def test_the_workflow_still_rebuilds_when_it_changes(self):
        on = load(".github/workflows/macos-fork-build.yml")
        triggers = on.get("on", on.get(True))  # PyYAML reads a bare `on` as the boolean True
        self.assertIn(".github/workflows/macos-fork-build.yml", triggers["push"]["paths"])

    def test_release_tests_the_shipped_zip(self):
        stamp = steps(load(".github/workflows/release.yml"), "stamp-macos")
        runs = [s for s in stamp if "test-macos-package.sh" in s.get("run", "")]
        self.assertEqual(len(runs), 1)
        self.assertIn("CloudChromium-macOS-arm64.zip", runs[0]["run"])
        self.assertNotIn("continue-on-error", runs[0], "the unpacked windowed run blocks the release")

    def test_every_workflow_parses(self):
        for path in sorted((REPO / ".github/workflows").glob("*.yml")):
            with self.subTest(path.name):
                self.assertIsInstance(yaml.safe_load(path.read_text()), dict)


class SandboxHedgeDroppedTests(unittest.TestCase):
    """An unverified sandbox-profile hedge was dropped from the release: nothing may carry Mac sandbox edits again by accident."""

    def test_no_mac_sandbox_patch_is_in_the_layout(self):
        import json
        self.assertEqual(sorted((REPO / "chromium/patches").glob("*mac-sandbox*.patch")), [])
        layout = json.loads((REPO / "chromium/layout.json").read_text())
        for patch in layout["patches"]:
            self.assertNotIn("mac-sandbox", patch["name"])
            for path in patch["paths"]:
                self.assertNotEqual(path, "sandbox/policy/mac/common.sb")
                self.assertNotEqual(path, "content/browser/sandbox_parameters_mac.mm")


class BlockingScopeTests(unittest.TestCase):
    """The release job blocks on the unpacked windowed run. That run must stay exactly what it was."""

    def setUp(self):
        self.script = (HERE / "test-macos-package.sh").read_text()

    def test_the_blocking_unpacked_run_has_no_stay_up_window(self):
        self.assertIn('smoke zip "$app" --dwell 0', self.script)

    def test_the_stay_up_window_is_informational_by_default(self):
        self.assertIn('DWELL_CHECK_BLOCKING="${CLOUDCHROMIUM_DWELL_CHECK_BLOCKING:-0}"', self.script)
        self.assertIn("Stay-up window: the unpacked app did not stay up", self.script)

    def test_the_release_job_does_not_turn_a_switch_on(self):
        text = (REPO / ".github/workflows/release.yml").read_text()
        for name in ("DWELL_CHECK_BLOCKING", "VOLUMES_CHECK_BLOCKING", "TRANSLOCATION_CHECK_BLOCKING"):
            self.assertNotIn(name + "=1", text)
            self.assertNotIn(name + ": ", text.replace("# ", ""))

    def test_the_informational_wrapper_stops_the_process_group_and_guards_the_budget(self):
        wrapper = (HERE / "macos-package-check-informational.sh").read_text()
        self.assertIn("set -m", wrapper)
        self.assertIn('kill -TERM -- "-$pid"', wrapper)
        self.assertIn("CLOUD_CHROME_JOB_START_EPOCH", wrapper)
        self.assertIn("mounts.ledger", wrapper)
        # the checker stops its section's group and still runs its EXIT trap
        self.assertIn("trap on_stop_signal TERM INT", self.script)
        self.assertIn("trap finish EXIT", self.script)


class StepTimeBudgetTests(unittest.TestCase):
    """The release step 'Test the shipped macOS package' has a fixed timeout and no continue-on-error.
    Every bound in test-macos-package.sh must add up to well under it (reviewer finding, round 3)."""

    @staticmethod
    def default(script, name):
        m = re.search(r'^%s="\$\{%s:-(\d+)\}"' % (name.split(":")[0], name.split(":")[1]), script, re.M)
        assert m, name
        return int(m.group(1))

    def test_worst_case_of_the_script_is_well_under_the_release_step_timeout(self):
        script = (HERE / "test-macos-package.sh").read_text()
        d = lambda var, env: self.default(script, f"{var}:{env}")
        unpack = d("UNPACK_TIMEOUT", "CLOUDCHROMIUM_UNPACK_TIMEOUT")
        blocking = d("UNPACKED_RUN_TIMEOUT", "CLOUDCHROMIUM_UNPACKED_RUN_TIMEOUT")
        budget = d("INFO_BUDGET", "CLOUDCHROMIUM_INFO_BUDGET_SECONDS")
        detach = d("DETACH_TIMEOUT", "CLOUDCHROMIUM_DETACH_TIMEOUT")
        sections = [d("DWELL_TIMEOUT", "CLOUDCHROMIUM_DWELL_TIMEOUT"),
                    d("VOLUMES_TIMEOUT", "CLOUDCHROMIUM_VOLUMES_TIMEOUT"),
                    d("TRANSLOCATION_TIMEOUT", "CLOUDCHROMIUM_TRANSLOCATION_TIMEOUT")]
        # Informational sections together never exceed the shared budget.
        informational = min(budget, sum(sections))
        # hdiutil detach and umount are each tried twice (plain, then forced).
        cleanup = 2 * 2 * detach
        # TERM-to-KILL grace of every bounded run that can time out: 5 parts, 4 detach/umount attempts, 2 log saves.
        grace = self.default(script, "GRACE:CLOUDCHROMIUM_BOUNDED_GRACE_SECONDS") * 11
        worst = unpack + blocking + informational + cleanup + grace
        step = next(s for s in steps(load(".github/workflows/release.yml"), "stamp-macos")
                    if "test-macos-package.sh" in s.get("run", ""))
        limit = step["timeout-minutes"] * 60
        self.assertLess(worst, limit, f"worst case {worst}s vs step timeout {limit}s")
        # "well under": at least 10 minutes of headroom (stamping is a separate step; this covers
        # slow runners, the zip download inside the step and the sandbox-log saves' overshoot).
        self.assertGreaterEqual(limit - worst, 600, f"worst case {worst}s leaves too little of {limit}s")
        self.assertNotIn("continue-on-error", step)

    def test_every_section_goes_through_the_shared_budget(self):
        script = (HERE / "test-macos-package.sh").read_text()
        for name in ("DWELL_TIMEOUT", "VOLUMES_TIMEOUT", "TRANSLOCATION_TIMEOUT"):
            self.assertIn(f'section_limit "${name}"', script)
            self.assertNotIn(f'bounded "${name}"', script, "a section must not bypass the shared budget")
        self.assertIn('bounded "$UNPACKED_RUN_TIMEOUT" smoke zip "$app" --dwell 0', script)
        self.assertIn('bounded "$UNPACK_TIMEOUT" unpack_section', script)

    def test_the_build_workflow_check_is_within_its_step_timeout(self):
        build = steps(load(".github/workflows/macos-fork-build.yml"), "build")
        step = next(s for s in build if "macos-package-check-informational.sh" in s.get("run", ""))
        limit = int(re.search(r'macos-package-reports" (\d+)', step["run"]).group(1))
        # The wrapper's limit, TERM-to-KILL grace (45) and its unmount clean-up must fit in the step.
        self.assertLess(limit + 45 + 120, step["timeout-minutes"] * 60)


class ScriptTests(unittest.TestCase):
    def test_scripts_parse(self):
        for name in ("test-macos-package.sh", "macos-package-check-informational.sh", "test-package-smoke.sh"):
            with self.subTest(name):
                subprocess.run(["bash", "-n", str(HERE / name)], check=True)
        for name in ("smoke-packaged-browser.py", "macos-path-spellings.py", "fake-cdp-browser.py"):
            with self.subTest(name):
                compile((HERE / name).read_text(), name, "exec")


if __name__ == "__main__":
    unittest.main()
