#!/usr/bin/env python3
"""What release.yml and the workflows it calls may do with the release secrets.

A release package holds code from many places, and a program that runs in a job
can read that job's secrets and write token. These checks hold the split:
nothing from a package runs where the signing key or a write token is, the key
and the token are each given to one step, and nothing the release runs can be
changed from outside the repository.

Usage: python3 infra/ci/test-release-workflow.py   (needs PyYAML)
"""
import pathlib
import re
import unittest

import yaml

REPO = pathlib.Path(__file__).resolve().parents[2]
RELEASE = REPO / ".github/workflows/release.yml"
KEY = "CLOUDCHROMIUM_UPDATE_SIGNING_KEY"
# Scripts that run what a package holds.
RUNS_A_PACKAGE = re.compile(r"check-linux-package|test-macos-package|smoke-packaged-browser|macos-package-check")
# The only commands of a job that holds a secret or a write token.
HOLDER_COMMAND = re.compile(
    r'^bash infra/ci/publish-release-platform\.sh (sign (linux|macos) "\$RUNNER_TEMP/[\w./-]+"|upload (linux|macos))$')


def load(path):
    return yaml.safe_load(path.read_text())


def workflows():
    """release.yml and every workflow of this repository it calls, by path."""
    found, waiting = {}, [RELEASE]
    while waiting:
        path = waiting.pop()
        if path in found:
            continue
        found[path] = load(path)
        for job in found[path]["jobs"].values():
            if "uses" in job:
                waiting.append(REPO / job["uses"])
    return found


def writes(job, workflow):
    permissions = job.get("permissions", workflow.get("permissions"))
    if not isinstance(permissions, dict):
        return True  # Unsaid is the repository's default, which may write.
    return any(value == "write" for value in permissions.values())


def holds(job, workflow):
    return writes(job, workflow) or "environment" in job or "secrets" in job or "secrets." in str(job)


class ReleaseWorkflow(unittest.TestCase):
    def setUp(self):
        self.release = load(RELEASE)
        self.jobs = self.release["jobs"]

    def holders(self):
        return {name: job for name, job in self.jobs.items() if holds(job, self.release)}

    def test_only_the_publishing_jobs_hold_anything(self):
        self.assertEqual(set(self.holders()), {"publish-linux", "publish-macos"})
        for name, job in self.jobs.items():
            self.assertNotIn("secrets", job, name)  # Nothing is handed to a called workflow.
        for path, workflow in workflows().items():
            if path == RELEASE:
                continue
            for name, job in workflow["jobs"].items():
                self.assertNotIn(KEY, str(job), f"{path.name}: {name}")
                self.assertNotEqual(job.get("environment"), "release-signing", f"{path.name}: {name}")
                # A job with another environment or its secrets does not run for a release.
                if "environment" in job or "secrets." in str(job):
                    self.assertIn("!inputs.build_only", job.get("if", ""), f"{path.name}: {name}")

    def test_a_job_that_holds_a_secret_runs_nothing_but_sign_and_upload(self):
        for name, job in self.holders().items():
            self.assertNotIn("env", job, name)
            for step in job["steps"]:
                if "run" in step:
                    self.assertRegex(step["run"].strip(), HOLDER_COMMAND, name)
                else:
                    self.assertRegex(step["uses"], r"^actions/(checkout|download-artifact)@", name)
        self.assertNotIn("env", self.release)

    def test_the_key_and_the_token_each_go_to_one_step(self):
        for name, job in self.holders().items():
            sign = [s for s in job["steps"] if " sign " in s.get("run", "")]
            upload = [s for s in job["steps"] if " upload " in s.get("run", "")]
            self.assertEqual((len(sign), len(upload)), (1, 1), name)
            for step in job["steps"]:
                text = str(step)
                self.assertEqual(KEY in text, step is sign[0], f"{name}: {step.get('name')}")
                self.assertEqual("github.token" in text, step is upload[0], f"{name}: {step.get('name')}")

    def test_a_package_runs_only_where_there_is_nothing_to_take(self):
        ran = set()
        for name, job in self.jobs.items():
            for step in job.get("steps", []):
                if RUNS_A_PACKAGE.search(step.get("run", "")):
                    ran.add(name)
                    self.assertFalse(holds(job, self.release), name)
        self.assertEqual(ran, {"check-linux", "stamp-macos"})

    def test_the_signed_package_is_the_one_made_before_anything_ran_it(self):
        def environment(job, phase):
            return next(s for s in self.jobs[job]["steps"] if f" {phase} " in s.get("run", ""))["env"]

        linux = environment("publish-linux", "sign")
        self.assertEqual(linux["EXPECTED_SHA256"], "${{ needs.package-linux.outputs.sha256 }}")
        self.assertEqual(linux["LINUX_GLIBC"], "${{ needs.package-linux.outputs.glibc }}")
        self.assertNotIn("needs.check-linux.outputs", str(self.jobs["publish-linux"]))
        # Published only after its check passed, with no condition that would skip that.
        self.assertIn("check-linux", self.jobs["publish-linux"]["needs"])
        self.assertNotIn("if", self.jobs["publish-linux"])
        macos = environment("publish-macos", "sign")
        self.assertEqual(macos["EXPECTED_SHA256"], "${{ needs.stamp-macos.outputs.sha256 }}")
        runs = [s.get("run", "") for s in self.jobs["stamp-macos"]["steps"]]
        digest = next(i for i, run in enumerate(runs) if "shasum -a 256" in run)
        self.assertLess(digest, next(i for i, run in enumerate(runs) if RUNS_A_PACKAGE.search(run)))

    def test_every_action_is_named_by_its_commit(self):
        for path, workflow in workflows().items():
            for name, job in workflow["jobs"].items():
                for used in [job.get("uses")] + [s.get("uses") for s in job.get("steps", [])]:
                    if used is None or used.startswith("./"):
                        continue
                    self.assertRegex(used, r"^[\w.-]+/[\w./-]+@[0-9a-f]{40}$", f"{path.name}: {name}")

    def test_the_shipped_program_is_built_without_any_installed_package(self):
        runs = "\n".join(s.get("run", "") for s in self.jobs["build-machine-program"]["steps"])
        self.assertNotRegex(runs, r"\b(bun|npm|npx|bunx|pnpm|yarn) (install|i|ci|add|x)\b")
        self.assertIn("infra/machine/link-workspace.sh", runs)

    def test_the_test_jobs_install_without_scripts(self):
        # bun.lock is not in the repository, so the frozen flag pins nothing
        # there until it is; nothing these jobs install is shipped or signed.
        installs = 0
        for path, workflow in workflows().items():
            for name, job in workflow["jobs"].items():
                for step in job.get("steps", []):
                    for line in step.get("run", "").splitlines():
                        if re.search(r"\bbun install\b", line):
                            installs += 1
                            self.assertIn("--frozen-lockfile", line, f"{path.name}: {name}")
                            self.assertIn("--ignore-scripts", line, f"{path.name}: {name}")
        self.assertGreater(installs, 0)

    def test_the_shipped_program_is_compiled_by_a_bun_whose_hash_is_committed(self):
        steps = self.jobs["build-machine-program"]["steps"]
        self.assertFalse([s for s in steps if "setup-bun" in s.get("uses", "")])
        run = next(s["run"] for s in steps if "infra/machine/build.sh" in s.get("run", ""))
        check = run.index('sha256sum --strict --check "$GITHUB_WORKSPACE/infra/machine/bun-linux-x64.sha256"')
        self.assertLess(check, run.index("unzip "))
        pinned = (REPO / "infra/machine/bun-linux-x64.sha256").read_text()
        self.assertRegex(pinned, r"^[0-9a-f]{64}  bun-linux-x64\.zip\n$")
        # The same Bun as the one the tests use.
        version = re.search(r"releases/download/bun-v([\d.]+)/", run).group(1)
        ci = (REPO / ".github/workflows/ci.yml").read_text()
        self.assertIn(f"bun-version: {version}", ci)


if __name__ == "__main__":
    unittest.main()
