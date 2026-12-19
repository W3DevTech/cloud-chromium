"""Cases for decide-rerun-unacquired.py using fixtures trimmed from real runs."""
import copy
import json
from pathlib import Path
import runpy
import unittest

HERE = Path(__file__).parent
decide = runpy.run_path(str(HERE / "decide-rerun-unacquired.py"))["decide"]
FIX = HERE / "fixtures" / "rerun-unacquired"


def load(name):
    return json.loads((FIX / f"{name}.json").read_text())


SAME = {"native_head": "a b", "native_main": "a b", "active_runs": [], "later_runs": []}


class DecideTest(unittest.TestCase):
    def unacquired(self):
        data = load("unacquired")
        data["context"] = copy.deepcopy(SAME)
        return data

    def test_real_unacquired_run_is_rerun(self):
        result = decide(self.unacquired())
        self.assertTrue(result["rerun"], result)
        self.assertEqual(result["job_ids"], [155011482169])

    def test_real_concurrency_cancel_is_not_rerun(self):
        data = load("superseded")
        data["run"]["conclusion"] = "failure"  # even if the run said failure
        data["context"] = copy.deepcopy(SAME)
        result = decide(data)
        self.assertFalse(result["rerun"])
        self.assertIn("another reason", result["reason"])

    def test_real_compile_failure_is_not_rerun(self):
        data = load("compile-failure")
        data["context"] = copy.deepcopy(SAME)
        self.assertIn("another reason", decide(data)["reason"])
        self.assertFalse(decide(data)["rerun"])

    def test_run_level_conclusions(self):
        for conclusion in ("cancelled", "success", "timed_out", None):
            data = self.unacquired()
            data["run"]["conclusion"] = conclusion
            self.assertFalse(decide(data)["rerun"], conclusion)
        data = self.unacquired()
        data["run"]["status"] = "in_progress"
        self.assertFalse(decide(data)["rerun"])

    def test_every_consecutive_unacquired_attempt_is_rerun_until_the_limit(self):
        # The same empty job on attempts 1..4 (as in real run 49811884913).
        expected = {1: True, 2: True, 3: True, 4: True, 5: False}
        for attempt, rerun in expected.items():
            data = self.unacquired()
            data["run"]["run_attempt"] = attempt
            self.assertEqual(decide(data)["rerun"], rerun, attempt)

    def test_attempt_limit(self):
        for attempt, expected in ((1, True), (4, True), (5, False), (6, False)):
            data = self.unacquired()
            data["run"]["run_attempt"] = attempt
            self.assertEqual(decide(data)["rerun"], expected, attempt)
        data = self.unacquired()
        data["run"]["run_attempt"] = 5
        data["max_attempts"] = 7
        self.assertTrue(decide(data)["rerun"])

    def test_job_shape_is_required(self):
        for mutate in (
            lambda j: j.update(runner_name="GitHub Actions 7", runner_id=7),
            lambda j: j.update(steps=[{"name": "Set up job", "conclusion": "success"}]),
        ):
            data = self.unacquired()
            mutate(data["jobs"][0])
            self.assertFalse(decide(data)["rerun"])

    def test_annotation_is_required(self):
        data = self.unacquired()
        data["annotations"] = {}
        self.assertFalse(decide(data)["rerun"])
        data["annotations"] = {"155011482169": [{"annotation_level": "notice", "message": "The job was not acquired by Runner of type hosted"}]}
        self.assertFalse(decide(data)["rerun"])

    def test_mixed_with_real_failure_is_not_rerun(self):
        data = self.unacquired()
        real = copy.deepcopy(load("compile-failure")["jobs"][0])
        data["jobs"].append(real)
        data["annotations"].update(load("compile-failure")["annotations"])
        self.assertFalse(decide(data)["rerun"])

    def test_unfinished_job_blocks(self):
        data = self.unacquired()
        data["jobs"].append({"id": 1, "name": "other", "status": "in_progress", "conclusion": None})
        self.assertFalse(decide(data)["rerun"])

    def test_superseded_by_new_native_inputs(self):
        data = self.unacquired()
        data["context"]["native_main"] = "c d"
        self.assertIn("native inputs", decide(data)["reason"])
        data["context"] = {}
        self.assertFalse(decide(data)["rerun"])

    def test_any_other_active_group_run_blocks_older_or_newer(self):
        for created in ("2000-01-01T00:00:00Z", "2099-01-01T00:00:00Z"):
            data = self.unacquired()
            data["context"]["active_runs"] = [{"id": 2, "status": "in_progress", "created_at": created}]
            self.assertFalse(decide(data)["rerun"], created)
        data = self.unacquired()
        data["context"]["active_runs"] = [{"id": data["run"]["id"], "status": "queued", "created_at": data["run"]["created_at"]}]
        self.assertTrue(decide(data)["rerun"])  # only itself

    def test_later_runs_supersede_unless_cancelled(self):
        def later(status, conclusion):
            data = self.unacquired()
            data["context"]["later_runs"] = [{"id": 3, "status": status, "conclusion": conclusion, "created_at": "2099-01-01T00:00:00Z"}]
            return decide(data)["rerun"]
        self.assertFalse(later("completed", "success"))
        self.assertFalse(later("completed", "failure"))
        self.assertFalse(later("completed", "timed_out"))
        self.assertFalse(later("in_progress", None))
        self.assertTrue(later("completed", "cancelled"))

    def test_missing_null_or_malformed_data_fails_closed(self):
        for mutate in (
            lambda d: d.pop("jobs"), lambda d: d.update(jobs=None), lambda d: d.update(jobs=[]),
            lambda d: d.update(annotations=None), lambda d: d.update(context=None),
            lambda d: d["context"].update(active_runs=None), lambda d: d["context"].pop("later_runs"),
            lambda d: d["context"].update(active_runs=[{"id": 1}]),
            lambda d: d["run"].update(created_at=None), lambda d: d["run"].update(id=None),
            lambda d: d["jobs"][0].update(conclusion=None),
            lambda d: d["annotations"].update({"155011482169": None}),
            lambda d: d["run"].update(run_attempt="x"),
        ):
            data = self.unacquired()
            mutate(data)
            self.assertFalse(decide(data)["rerun"])

    def test_other_repository_and_workflow_and_branch(self):
        data = self.unacquired()
        data["run"]["head_repository"]["full_name"] = "someone/fork"
        self.assertFalse(decide(data)["rerun"])
        data = self.unacquired()
        data["run"]["path"] = ".github/workflows/ci.yml"
        self.assertFalse(decide(data)["rerun"])
        data = self.unacquired()
        data["run"]["head_branch"] = "feature"
        self.assertFalse(decide(data)["rerun"])

    def release(self, tag="v2026-12-17"):
        data = self.unacquired()
        run = data["run"]
        run.update(path=".github/workflows/release.yml", event="push", head_branch=tag, name="Publish dated development release")
        data["jobs"][0]["name"] = "build-macos / build"
        data["jobs"].append({"id": 9, "name": "publish-linux", "status": "completed", "conclusion": "success",
                             "runner_name": "GitHub Actions 3", "runner_id": 3, "steps": [{"name": "x"}]})
        data["jobs"].append({"id": 10, "name": "publish-macos", "status": "completed", "conclusion": "skipped",
                             "runner_name": "", "runner_id": 0, "steps": []})
        run["head_sha"] = "a" * 40
        data["context"] = {"tag_commit": "a" * 40, "tag_runs": [{"id": run["id"], "status": "completed", "created_at": run["created_at"]}]}
        return data

    def test_release_unacquired_is_rerun_without_main_checks(self):
        result = decide(self.release())
        self.assertTrue(result["rerun"], result)
        self.assertEqual(result["job_ids"], [155011482169])

    def test_release_rejects_non_tag_and_real_failures(self):
        self.assertFalse(decide(self.release("main"))["rerun"])
        self.assertFalse(decide(self.release("v2026-12-17-rc"))["rerun"])
        data = self.release()
        data["jobs"][1].update(conclusion="failure")  # publish job failed for real
        self.assertFalse(decide(data)["rerun"])

    def test_release_moved_tag_is_not_rerun(self):
        data = self.release()
        data["context"]["tag_commit"] = "b" * 40
        result = decide(data)
        self.assertFalse(result["rerun"])
        self.assertIn("no longer points", result["reason"])

    def test_release_newer_run_for_tag_is_not_rerun(self):
        data = self.release()
        data["context"]["tag_runs"].append({"id": 5, "status": "completed", "created_at": "2099-01-01T00:00:00Z"})
        self.assertIn("newer release run", decide(data)["reason"])
        data = self.release()
        data["context"]["tag_runs"].append({"id": 5, "status": "completed", "created_at": "2000-01-01T00:00:00Z"})
        self.assertTrue(decide(data)["rerun"])  # older finished run does not matter
        for created in ("2000-01-01T00:00:00Z", "2099-01-01T00:00:00Z"):
            data = self.release()
            data["context"]["tag_runs"].append({"id": 5, "status": "in_progress", "created_at": created})
            self.assertFalse(decide(data)["rerun"], created)  # no second publish

    def test_release_fails_closed_without_tag_data(self):
        for ctx in ({}, {"tag_commit": "", "tag_runs": []}, {"tag_commit": "a" * 40}, {"tag_commit": "a" * 40, "tag_runs": None}):
            data = self.release()
            data["context"] = ctx
            self.assertFalse(decide(data)["rerun"], ctx)

    def test_release_dependent_publish_job_is_still_accepted(self):
        # publish-macos succeeded and build-linux got no runner: the rerun
        # repeats publish-macos, which is a no-op because the publish script
        # exits 0 when the asset already exists.
        data = self.release()
        data["jobs"][1].update(name="publish-macos", conclusion="success")
        self.assertTrue(decide(data)["rerun"])


if __name__ == "__main__":
    unittest.main()
