"""Tests for sweep-rerun-unacquired.py against a stateful fake GitHub API.

Run: python3 -m unittest infra/ci/test-sweep-rerun-unacquired.py
"""
import base64
import copy
import datetime as dt
import json
from pathlib import Path
import re
import runpy
import unittest
import urllib.parse

HERE = Path(__file__).resolve().parent
sw = runpy.run_path(str(HERE / "sweep-rerun-unacquired.py"))
ApiError, Malformed, Sweeper, GitHubApi = sw["ApiError"], sw["Malformed"], sw["Sweeper"], sw["GitHubApi"]
guard_resume = sw["guard_resume"]

REPO = "W3DevTech/cloud-chromium"
FORK = ".github/workflows/macos-fork-build.yml"
REL = ".github/workflows/release.yml"
RES = ".github/workflows/macos-build-resume.yml"
UNACQ = "The job was not acquired by Runner of type hosted even after multiple attempts"
BASE = dt.datetime(2026, 12, 19, 12, 0, 0, tzinfo=dt.timezone.utc).timestamp()
SHA_A, SHA_B, SHA_C = "a" * 40, "b" * 40, "c" * 40
FP_A, FP_B = "1" * 64, "2" * 64   # fingerprints of the chromium/ source folder


def stamp(epoch):
    return dt.datetime.fromtimestamp(epoch, dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


class World:
    """A tiny GitHub: runs, jobs, annotations, artifacts, a clock and events."""

    def __init__(self):
        self.t = BASE
        self.runs, self.jobs, self.annotations, self.artifacts = {}, {}, {}, {}
        # ref -> (deps/chromium pin, chromium/FINGERPRINT or None for a commit from the single-patch scheme)
        self.contents = {"main": (SHA_A, FP_B), SHA_C: (SHA_A, FP_B)}
        self.tags = {}
        self.events = []  # (time, seq, fn)
        self.seq = 0
        self.next_id = 1000
        self.posts = []   # (kind, id) of accepted mutating calls
        self.post_attempts = 0
        self.outcomes = {}  # run id -> list of outcomes for upcoming reruns
        self.get_log = []
        self.fail = []     # [path regex, remaining count or None]
        self.corrupt = []  # [path regex, fn(response)]
        self.post_mode = "ok"  # ok | reject502 | accept502
        self.builds_created = []

    # ---- clock
    def schedule(self, delay, fn):
        self.seq += 1
        self.events.append((self.t + delay, self.seq, fn))

    def sleep(self, seconds):
        end = self.t + seconds
        while True:
            due = sorted(e for e in self.events if e[0] <= end)
            if not due:
                break
            e = due[0]
            self.events.remove(e)
            self.t = max(self.t, e[0])
            e[2]()
        self.t = end

    def clock(self):
        return self.t

    # ---- construction
    def new_id(self):
        self.next_id += 1
        return self.next_id

    def add_run(self, path=FORK, event="push", branch="main", status="completed", conclusion="failure",
                attempt=1, age_hours=1.0, sha=SHA_C, title=None):
        rid = self.new_id()
        created = self.t - age_hours * 3600
        self.runs[rid] = {
            "id": rid, "path": path, "event": event, "head_branch": branch, "head_sha": sha, "status": status,
            "conclusion": conclusion, "run_attempt": attempt, "created_at": stamp(created), "run_started_at": stamp(created), "updated_at": stamp(created),
            "display_title": title or "run", "repository": {"full_name": REPO}, "head_repository": {"full_name": REPO},
        }
        self.jobs[rid] = []
        return rid

    def add_unacquired_job(self, rid, name="build"):
        jid = self.new_id()
        self.jobs[rid] = [{"id": jid, "name": name, "status": "completed", "conclusion": "cancelled",
                           "runner_name": "", "runner_id": 0, "steps": []}]
        self.annotations[jid] = [{"annotation_level": "failure", "message": UNACQ}]
        return jid

    def add_failed_job(self, rid, name="build"):
        jid = self.new_id()
        self.jobs[rid] = [{"id": jid, "name": name, "status": "completed", "conclusion": "failure",
                           "runner_name": "GitHub Actions 5", "runner_id": 5, "steps": [{"name": "x"}]}]
        self.annotations[jid] = [{"annotation_level": "failure", "message": "Process completed with exit code 1."}]
        return jid

    def unacquired_run(self, outcomes=(), **kw):
        rid = self.add_run(**kw)
        self.add_unacquired_job(rid)
        self.outcomes[rid] = list(outcomes)
        return rid

    # ---- what a rerun does
    def start_attempt(self, rid):
        run = self.runs[rid]
        run["run_attempt"] += 1
        run["run_started_at"] = stamp(self.t)
        run["status"], run["conclusion"] = "queued", None
        jid = self.new_id()
        self.jobs[rid] = [{"id": jid, "name": "build", "status": "queued", "conclusion": None,
                           "runner_name": "", "runner_id": 0, "steps": []}]
        outcome = (self.outcomes.get(rid) or ["unacquired"]).pop(0) if self.outcomes.get(rid) else "unacquired"

        def finish(conclusion, ann=None):
            job = self.jobs[rid][0]
            job.update(status="completed", conclusion=conclusion)
            run.update(status="completed", conclusion="failure" if conclusion != "success" else "success")
            if ann:
                self.annotations[job["id"]] = [{"annotation_level": "failure", "message": ann}]

        def runner():
            self.jobs[rid][0].update(status="in_progress", runner_name="GitHub Actions 9", runner_id=9, steps=[{"name": "x"}])
            run["status"] = "in_progress"

        if outcome == "unacquired":
            def fail_job():
                job = self.jobs[rid][0]
                job.update(status="completed", conclusion="cancelled")
                run.update(status="completed", conclusion="failure")
                self.annotations[job["id"]] = [{"annotation_level": "failure", "message": UNACQ}]
            self.schedule(15 * 60, fail_job)
        elif outcome == "compile":
            self.schedule(120, runner)
            self.schedule(3600, lambda: finish("failure", "Process completed with exit code 1."))
        elif outcome == "success":
            self.schedule(120, runner)
            self.schedule(3600, lambda: finish("success"))
        elif outcome == "running":
            self.schedule(120, runner)
        elif outcome == "stuck":
            pass  # never gets a runner, never ends

    def start_resume_run(self, target):
        """What the resume workflow does for `target`, for either trigger."""
        rid = self.add_run(path=RES, event="workflow_dispatch", branch="main", status="queued", conclusion=None,
                           age_hours=0, title=f"Resume from run {target}")

        def work():
            self.runs[rid]["status"] = "in_progress"
            sweeper = Sweeper(self, REPO, clock=self.clock, sleep=self.sleep)
            try:
                allowed = guard_resume(sweeper, target) == 0
            except (ApiError, Malformed):
                allowed = False
            if allowed and any(a["name"] == "chromium-build-checkpoint-macos" and not a["expired"]
                               for a in self.artifacts.get(target, [])):
                build = self.add_run(event="workflow_dispatch", status="queued", conclusion=None, age_hours=0)
                self.builds_created.append(build)
            self.runs[rid].update(status="completed", conclusion="success")
        self.schedule(30, work)
        return rid

    # ---- API
    def get(self, path):
        self.get_log.append(path)
        for item in self.fail:
            if re.search(item[0], path) and (item[1] is None or item[1] > 0):
                if item[1] is not None:
                    item[1] -= 1
                raise ApiError(f"GET {path}: HTTP 502", 502)
        data = self._get(path)
        for pattern, fn in self.corrupt:
            if re.search(pattern, path):
                data = fn(copy.deepcopy(data))
        return data

    def _get(self, path):
        url = urllib.parse.urlsplit(path)
        q = {k: v[0] for k, v in urllib.parse.parse_qs(url.query).items()}
        p = url.path
        m = re.fullmatch(rf"repos/{REPO}/actions/workflows/([\w.-]+)/runs", p)
        if m:
            file = ".github/workflows/" + m.group(1)
            runs = [r for r in self.runs.values() if r["path"] == file]
            if "branch" in q:
                runs = [r for r in runs if r["head_branch"] == q["branch"]]
            if "created" in q:
                runs = [r for r in runs if r["created_at"] >= q["created"][2:]]
            runs.sort(key=lambda r: r["created_at"], reverse=True)
            n, page = int(q.get("per_page", 30)), int(q.get("page", 1))
            return {"total_count": len(runs), "workflow_runs": copy.deepcopy(runs[(page - 1) * n:page * n])}
        m = re.fullmatch(rf"repos/{REPO}/actions/runs/(\d+)", p)
        if m:
            return copy.deepcopy(self.runs[int(m.group(1))])
        m = re.fullmatch(rf"repos/{REPO}/actions/runs/(\d+)/jobs", p)
        if m:
            jobs = self.jobs[int(m.group(1))]
            return {"total_count": len(jobs), "jobs": copy.deepcopy(jobs)}
        m = re.fullmatch(rf"repos/{REPO}/actions/runs/(\d+)/artifacts", p)
        if m:
            arts = self.artifacts.get(int(m.group(1)), [])
            return {"total_count": len(arts), "artifacts": copy.deepcopy(arts)}
        m = re.fullmatch(rf"repos/{REPO}/check-runs/(\d+)/annotations", p)
        if m:
            return copy.deepcopy(self.annotations.get(int(m.group(1)), []))
        m = re.fullmatch(rf"repos/{REPO}/contents/(.+)", p)
        if m:
            ref = q["ref"]
            pair = self.contents.get(ref)
            if pair is None:
                raise ApiError("404", 404)
            if m.group(1) == "deps/chromium":
                return {"sha": pair[0]}
            assert m.group(1) == "chromium/FINGERPRINT", m.group(1)
            if pair[1] is None:
                raise ApiError("404", 404)
            return {"encoding": "base64", "content": base64.encodebytes((pair[1] + "\n").encode()).decode()}
        m = re.fullmatch(rf"repos/{REPO}/git/ref/tags/(.+)", p)
        if m:
            return {"object": {"type": "commit", "sha": self.tags[m.group(1)]}}
        raise AssertionError(f"fake API has no GET {path}")

    def post(self, path, body=None):
        self.post_attempts += 1
        if self.post_mode == "reject502":
            raise ApiError(f"POST {path}: HTTP 502", 502)
        m = re.fullmatch(rf"repos/{REPO}/actions/runs/(\d+)/rerun-failed-jobs", path)
        if m:
            rid = int(m.group(1))
            if self.runs[rid]["status"] != "completed":
                raise ApiError("403 already running", 403)
            self.start_attempt(rid)
            self.posts.append(("rerun", rid))
        else:
            m = re.fullmatch(rf"repos/{REPO}/actions/workflows/macos-build-resume.yml/dispatches", path)
            assert m, path
            self.posts.append(("resume", int(body["inputs"]["run_id"])))
            self.start_resume_run(int(body["inputs"]["run_id"]))
        if self.post_mode == "accept502":
            raise ApiError(f"POST {path}: HTTP 502", 502)
        return 204

    def reruns(self, rid=None):
        return [p for p in self.posts if p[0] == "rerun" and (rid is None or p[1] == rid)]

    def resumes(self):
        return [p for p in self.posts if p[0] == "resume"]

    def snapshot(self):
        return json.dumps([self.runs, self.jobs, self.posts], sort_keys=True)

    def sweeper(self, **kw):
        return Sweeper(self, REPO, clock=self.clock, sleep=self.sleep, **kw)


def checkpoint():
    return [{"name": "chromium-build-checkpoint-macos", "expired": False}]


class RerunTests(unittest.TestCase):
    def test_several_unacquired_attempts_then_the_limit(self):
        w = World()
        rid = w.unacquired_run(outcomes=["unacquired"] * 5)
        w.sweeper().loop(150 * 60)
        self.assertEqual(w.reruns(rid), [("rerun", rid)] * 4)
        self.assertEqual(w.runs[rid]["run_attempt"], 5)
        self.assertEqual(w.runs[rid]["status"], "completed")
        # The fifth attempt also failed: another sweep does nothing.
        before = w.snapshot()
        w.sweeper().run_once()
        self.assertEqual(w.snapshot(), before)

    def test_unacquired_then_compile_failure(self):
        w = World()
        rid = w.unacquired_run(outcomes=["compile"])
        w.sweeper().loop(150 * 60)
        self.assertEqual(len(w.reruns(rid)), 1)
        self.assertEqual(w.runs[rid]["run_attempt"], 2)
        w.sleep(2 * 3600)  # the attempt, which had a runner, fails for real
        self.assertEqual(w.runs[rid]["status"], "completed")
        w.sweeper().loop(150 * 60)
        self.assertEqual(len(w.reruns(rid)), 1)  # a real failure is never rerun

    def test_wait_ends_once_the_job_has_a_runner(self):
        w = World()
        rid = w.unacquired_run(outcomes=["running"])
        pending = w.sweeper().run_once()
        t0 = w.t
        w.sweeper().wait(pending, w.t + 3 * 3600)
        self.assertLess(w.t - t0, 5 * 60)
        self.assertEqual(w.runs[rid]["status"], "in_progress")
        before = w.snapshot()
        w.sweeper().run_once()  # nothing to do for a running build
        self.assertEqual(w.snapshot(), before)

    def test_wait_is_bounded(self):
        w = World()
        w.unacquired_run(outcomes=["stuck"])
        s = w.sweeper()
        pending = s.run_once()
        t0 = w.t
        s.wait(pending, w.t + 3 * 3600)
        self.assertLessEqual(w.t - t0, 27 * 60)
        self.assertGreaterEqual(w.t - t0, 25 * 60)

    def test_post_accepted_but_reported_502(self):
        w = World()
        rid = w.unacquired_run(outcomes=["running"])
        w.post_mode = "accept502"
        pending = w.sweeper().run_once()
        self.assertEqual(w.post_attempts, 1)  # not retried blindly
        self.assertEqual(w.reruns(rid), [("rerun", rid)])
        self.assertEqual(len(pending), 1)  # it noticed the rerun and will wait for it
        w.sweeper().run_once()
        self.assertEqual(w.post_attempts, 1)

    def test_post_rejected_is_retried_by_the_next_sweep_only(self):
        w = World()
        rid = w.unacquired_run(outcomes=["running"])
        w.post_mode = "reject502"
        pending = w.sweeper().run_once()
        self.assertEqual((w.post_attempts, pending), (1, []))
        self.assertEqual(w.reruns(), [])
        w.post_mode = "ok"
        w.sweeper().run_once()
        self.assertEqual(w.reruns(rid), [("rerun", rid)])

    def run_with_get_failure(self, setup, pattern, count):
        w = World()
        setup(w)
        w.fail.append([pattern, count])
        try:
            w.sweeper().run_once()
        except Exception as error:  # a sweep must never crash on a failed read
            self.fail(f"{pattern}: {error!r}")
        return w

    def test_get_failures_at_every_call_never_rerun_and_transient_ones_are_retried(self):
        def setup(w):
            w.unacquired_run(outcomes=["running"])
        clean = World()
        setup(clean)
        clean.sweeper().run_once()
        self.assertEqual(len(clean.reruns()), 1)
        paths = sorted({re.sub(r"\d{3,}", "<N>", p.split("?")[0]) + ("?" + p.split("?")[1].split("&")[0] if "contents" in p else "")
                        for p in clean.get_log})
        self.assertGreaterEqual(len(paths), 6)
        # The release run list is read after the macOS part and does not gate it.
        for shape in paths:
            pattern = re.escape(shape).replace("<N>", r"\d+")
            w = self.run_with_get_failure(setup, pattern, None)
            expected = 1 if "release.yml" in shape else 0
            if "macos-build-resume" in shape or "artifacts" in shape:
                expected = 1  # only read after the rerun decision
            self.assertEqual(len(w.reruns()), expected, shape)
            # One failed read (the real API client retries; this fake does
            # not): no wrong action now, and the very next sweep acts.
            transient = self.run_with_get_failure(setup, pattern, 1)
            self.assertLessEqual(len(transient.reruns()), 1, f"transient {shape}")
            transient.sweeper().run_once()
            self.assertEqual(len(transient.reruns()), 1, f"transient {shape}")

    def test_null_and_missing_data_means_no_action(self):
        def setup(w):
            w.unacquired_run()
        cases = {
            r"workflows/macos-fork-build.yml/runs": [
                lambda d: {"total_count": 1, "workflow_runs": None},
                lambda d: {"workflow_runs": d["workflow_runs"]},
                lambda d: {"total_count": 5, "workflow_runs": d["workflow_runs"]},
                lambda d: None,
                lambda d: {"total_count": 1, "workflow_runs": [dict(d["workflow_runs"][0], created_at=None)]},
                lambda d: {"total_count": 1, "workflow_runs": [{k: v for k, v in d["workflow_runs"][0].items() if k != "id"}]},
                lambda d: {"total_count": 1, "workflow_runs": [dict(d["workflow_runs"][0], conclusion=None)]},
            ],
            r"/jobs": [
                lambda d: None, lambda d: {"jobs": None, "total_count": 1}, lambda d: {"jobs": d["jobs"]},
                lambda d: {"total_count": 3, "jobs": d["jobs"]},
                lambda d: {"total_count": 1, "jobs": [dict(d["jobs"][0], conclusion=None)]},
                lambda d: {"total_count": 1, "jobs": [{"name": "build"}]},
                lambda d: {"total_count": 1, "jobs": []},
            ],
            r"/annotations": [lambda d: None, lambda d: {}, lambda d: [], lambda d: [{"message": None}], lambda d: [None]],
            r"contents/deps/chromium": [lambda d: None, lambda d: {}, lambda d: {"sha": None}, lambda d: {"sha": "abc"}],
            r"contents/chromium": [lambda d: {"content": ""}, lambda d: [], lambda d: {"sha": "abc"},
                                   lambda d: {"content": base64.b64encode(b"not a fingerprint").decode()},
                                   lambda d: {"content": base64.b64encode(("A" * 64).encode()).decode()}],
        }
        for pattern, mutations in cases.items():
            for i, fn in enumerate(mutations):
                w = World()
                setup(w)
                w.corrupt.append([pattern, fn])
                w.sweeper().run_once()
                self.assertEqual(w.post_attempts, 0, f"{pattern} #{i}")

    def test_active_runs_on_main_older_and_newer_block(self):
        for age in (3.0, 0.2):  # the failed run is 1 h old
            for event in ("push", "schedule"):
                for status in ("queued", "in_progress", "waiting"):
                    w = World()
                    w.unacquired_run()
                    w.add_run(event=event, status=status, conclusion=None, age_hours=age)
                    w.sweeper().run_once()
                    self.assertEqual(w.post_attempts, 0, (age, event, status))

    def test_active_dispatch_run_older_than_the_failed_run_does_not_block(self):
        w = World()
        rid = w.unacquired_run()
        w.add_run(event="workflow_dispatch", status="in_progress", conclusion=None, age_hours=3)  # other group
        w.sweeper().run_once()
        self.assertEqual(len(w.reruns(rid)), 1)

    def test_finished_runs_and_other_branches_do_not_block(self):
        w = World()
        rid = w.unacquired_run()
        w.add_run(event="push", status="completed", conclusion="cancelled", age_hours=0.5)  # cancelled later run
        w.add_run(event="push", branch="feature", status="in_progress", conclusion=None, age_hours=0.5)
        w.sweeper().run_once()
        self.assertEqual(len(w.reruns(rid)), 1)

    def test_cancelled_timed_out_and_superseded_runs_are_not_rerun(self):
        for conclusion in ("cancelled", "timed_out", "success", "skipped"):
            w = World()
            w.unacquired_run(conclusion=conclusion)
            w.sweeper().run_once()
            self.assertEqual(w.post_attempts, 0, conclusion)
        for later in ("success", "failure", "timed_out"):
            w = World()
            w.unacquired_run()
            w.add_run(event="push", status="completed", conclusion=later, age_hours=0.5)
            w.sweeper().run_once()
            self.assertEqual(w.post_attempts, 0, later)
        w = World()  # native inputs moved on main
        w.unacquired_run()
        w.contents["main"] = (SHA_B, FP_B)
        w.sweeper().run_once()
        self.assertEqual(w.post_attempts, 0)
        w = World()  # older than 24 h
        w.unacquired_run(age_hours=25)
        w.sweeper().run_once()
        self.assertEqual(w.post_attempts, 0)

    def test_only_the_newest_of_two_failed_runs_is_rerun(self):
        w = World()
        old = w.unacquired_run(age_hours=3)
        new = w.unacquired_run(age_hours=1, outcomes=["running"])
        w.sweeper().run_once()
        self.assertEqual(w.reruns(), [("rerun", new)])
        self.assertEqual(w.runs[old]["run_attempt"], 1)

    def test_other_workflows_and_real_failures_are_ignored(self):
        w = World()
        rid = w.add_run()
        w.add_failed_job(rid)
        w.add_run(path=".github/workflows/ci.yml")
        w.sweeper().run_once()
        self.assertEqual(w.post_attempts, 0)

    def test_sweep_run_twice_changes_nothing_the_second_time(self):
        w = World()
        w.unacquired_run(outcomes=["running"])
        w.sweeper().loop(150 * 60)
        before = (w.snapshot(), w.post_attempts)
        w.sweeper().run_once()
        w.sweeper().run_once()
        self.assertEqual((w.snapshot(), w.post_attempts), before)


class ReleaseTests(unittest.TestCase):
    def release(self, w, tag="v2026-12-17", **kw):
        rid = w.add_run(path=REL, event="push", branch=tag, sha=SHA_A, **kw)
        w.add_unacquired_job(rid, "build-linux / build")
        w.outcomes[rid] = ["running"]
        w.tags[tag] = SHA_A
        return rid

    def test_release_unacquired_is_rerun_once(self):
        w = World()
        rid = self.release(w)
        w.sweeper().run_once()
        w.sweeper().run_once()
        self.assertEqual(w.reruns(rid), [("rerun", rid)])

    def test_release_blocked_by_any_other_unfinished_run_of_the_tag_or_a_moved_tag(self):
        for age in (3.0, 0.1):
            w = World()
            self.release(w)
            w.add_run(path=REL, event="push", branch="v2026-12-17", status="in_progress", conclusion=None, age_hours=age)
            w.sweeper().run_once()
            self.assertEqual(w.post_attempts, 0, age)
        w = World()
        self.release(w)
        w.tags["v2026-12-17"] = SHA_B
        w.sweeper().run_once()
        self.assertEqual(w.post_attempts, 0)
        w = World()
        self.release(w)
        w.corrupt.append([r"git/ref/tags", lambda d: {"object": None}])
        w.sweeper().run_once()
        self.assertEqual(w.post_attempts, 0)

    def test_release_with_real_failure_is_not_rerun(self):
        w = World()
        rid = self.release(w)
        w.add_failed_job(rid)
        w.sweeper().run_once()
        self.assertEqual(w.post_attempts, 0)

    def test_main_macos_run_does_not_block_a_release_rerun(self):
        w = World()
        rid = self.release(w)
        w.add_run(event="push", status="in_progress", conclusion=None)
        w.sweeper().run_once()
        self.assertEqual(w.reruns(rid), [("rerun", rid)])


class ResumeTests(unittest.TestCase):
    def failed_with_checkpoint(self, w, attempt=2, event="push", age=1.0):
        rid = w.add_run(event=event, attempt=attempt, age_hours=age)
        w.add_failed_job(rid)
        w.artifacts[rid] = checkpoint()
        return rid

    def settle(self, w):
        w.sleep(10 * 60)

    def test_bot_rerun_run_with_checkpoint_is_resumed_exactly_once(self):
        w = World()
        rid = self.failed_with_checkpoint(w)
        w.sweeper().run_once()
        self.assertEqual(w.resumes(), [("resume", rid)])
        self.settle(w)
        self.assertEqual(len(w.builds_created), 1)
        for _ in range(3):  # later sweeps, with the build queued, running or failed again
            w.sweeper().run_once()
            self.settle(w)
        self.assertEqual(w.resumes(), [("resume", rid)])
        self.assertEqual(len(w.builds_created), 1)
        self.assertEqual(w.reruns(), [])

    def test_normal_workflow_run_path_and_the_sweep_do_not_both_resume(self):
        # Both resume runs exist before either one has looked: the guard lets
        # exactly one start a build.
        w = World()
        rid = self.failed_with_checkpoint(w, attempt=1)
        w.start_resume_run(rid)          # the workflow_run trigger
        w.sweeper().run_once()           # sees a resume run for it: no dispatch
        self.assertEqual(w.resumes(), [])
        self.settle(w)
        self.assertEqual(len(w.builds_created), 1)

        w = World()
        rid = self.failed_with_checkpoint(w, attempt=1)
        w.sweeper().run_once()           # dispatches the resume workflow
        w.start_resume_run(rid)          # the workflow_run path fires at the same time
        self.settle(w)
        self.assertEqual(len(w.builds_created), 1)
        w.sweeper().run_once()
        self.settle(w)
        self.assertEqual(len(w.builds_created), 1)

    def test_no_resume_without_a_fresh_checkpoint_or_for_older_or_old_runs(self):
        w = World()
        rid = self.failed_with_checkpoint(w)
        w.artifacts[rid] = [{"name": "chromium-build-checkpoint-macos", "expired": True}]
        w.sweeper().run_once()
        self.assertEqual(w.resumes(), [])
        w = World()
        rid = self.failed_with_checkpoint(w)
        w.artifacts[rid] = [{"name": "other", "expired": False}]
        w.sweeper().run_once()
        self.assertEqual(w.resumes(), [])
        w = World()
        self.failed_with_checkpoint(w, age=26)
        w.sweeper().run_once()
        self.assertEqual(w.resumes(), [])
        w = World()  # superseded by a later build
        self.failed_with_checkpoint(w, age=3)
        w.add_run(event="push", status="completed", conclusion="failure", age_hours=1)
        w.sweeper().run_once()
        self.assertEqual(w.resumes(), [])
        w = World()  # a later build already resumed from it
        self.failed_with_checkpoint(w, age=3)
        w.add_run(event="workflow_dispatch", status="in_progress", conclusion=None, age_hours=0.5)
        w.sweeper().run_once()
        self.assertEqual(w.resumes(), [])

    def test_a_resume_run_that_looked_and_declined_is_not_repeated(self):
        w = World()
        rid = self.failed_with_checkpoint(w)
        w.add_run(path=RES, event="workflow_dispatch", status="completed", conclusion="success",
                  age_hours=0.2, title=f"Resume from run {rid}")
        w.sweeper().run_once()
        self.assertEqual(w.resumes(), [])

    def test_resume_of_an_earlier_attempt_does_not_suppress_a_later_attempt(self):
        # Attempt 1 failed unacquired; its workflow_run resume found no
        # checkpoint and succeeded. The bot rerun (attempt 2) then uploads one.
        w = World()
        rid = w.unacquired_run(outcomes=["compile"], attempt=1, age_hours=1)
        w.add_run(path=RES, event="workflow_run", status="completed", conclusion="success",
                  age_hours=0.9, title=f"Resume from run {rid}")
        w.sweeper().run_once()
        self.assertEqual(len(w.reruns(rid)), 1)
        w.sleep(2 * 3600)  # attempt 2 ends as a failure with a checkpoint
        w.jobs[rid][0]["steps"] = [{"name": "x"}]
        w.artifacts[rid] = checkpoint()
        for _ in range(5):
            w.sweeper().run_once()
            self.settle(w)
        self.assertEqual(w.resumes(), [("resume", rid)])
        self.assertEqual(len(w.builds_created), 1)
        self.assertEqual(len(w.reruns(rid)), 1)

    def test_cancelled_resume_run_is_requested_again(self):
        w = World()
        rid = self.failed_with_checkpoint(w)
        w.add_run(path=RES, event="workflow_dispatch", status="completed", conclusion="cancelled",
                  age_hours=0.2, title=f"Resume from run {rid}")
        for _ in range(3):
            w.sweeper().run_once()
            self.settle(w)
        self.assertEqual(w.resumes(), [("resume", rid)])
        self.assertEqual(len(w.builds_created), 1)

    def test_missing_run_started_at_means_no_resume(self):
        w = World()
        rid = self.failed_with_checkpoint(w)
        del w.runs[rid]["run_started_at"]
        w.sweeper().run_once()
        self.assertEqual(w.resumes(), [])

    def test_failed_resume_runs_are_retried_a_few_times(self):
        w = World()
        rid = self.failed_with_checkpoint(w)
        for _ in range(2):
            w.add_run(path=RES, event="workflow_dispatch", status="completed", conclusion="failure",
                      age_hours=0.2, title=f"Resume from run {rid}")
        w.sweeper().run_once()
        self.assertEqual(w.resumes(), [("resume", rid)])
        w = World()
        rid = self.failed_with_checkpoint(w)
        for _ in range(3):
            w.add_run(path=RES, event="workflow_dispatch", status="completed", conclusion="failure",
                      age_hours=0.2, title=f"Resume from run {rid}")
        w.sweeper().run_once()
        self.assertEqual(w.resumes(), [])

    def test_resume_dispatch_failures_and_bad_data_fail_closed(self):
        for pattern in (r"/artifacts", r"macos-build-resume.yml/runs"):
            w = World()
            self.failed_with_checkpoint(w)
            w.fail.append([pattern, None])
            w.sweeper().run_once()
            self.assertEqual(w.resumes(), [], pattern)
        w = World()
        self.failed_with_checkpoint(w)
        w.corrupt.append([r"/artifacts", lambda d: {"artifacts": None}])
        w.sweeper().run_once()
        self.assertEqual(w.resumes(), [])
        w = World()
        self.failed_with_checkpoint(w)
        w.post_mode = "reject502"
        w.sweeper().run_once()
        self.assertEqual(w.post_attempts, 1)  # no blind retry

    def test_unacquired_run_with_a_checkpoint_is_rerun_not_resumed(self):
        w = World()
        rid = w.unacquired_run(outcomes=["running"], attempt=1)
        w.artifacts[rid] = checkpoint()
        w.sweeper().run_once()
        self.assertEqual(len(w.reruns(rid)), 1)
        self.assertEqual(w.resumes(), [])

    def test_guard_fails_closed(self):
        w = World()
        rid = self.failed_with_checkpoint(w)
        self.assertEqual(guard_resume(w.sweeper(), rid), 0)
        w.fail.append([r"workflows/macos-fork-build.yml/runs", None])
        with self.assertRaises(ApiError):
            guard_resume(w.sweeper(), rid)


class HardeningTests(unittest.TestCase):
    """Cache reset, per-run data checks, http.client errors, re-read before POST."""

    def hook_list(self, w, workflow_file, nth, mutate):
        """Run `mutate` just before the nth listing of a workflow's runs is answered."""
        original, seen = w.get, [0]

        def get(path):
            if f"/actions/workflows/{workflow_file}/runs" in path and "page=1" in path:
                seen[0] += 1
                if seen[0] == nth:
                    mutate()
            return original(path)
        w.get = get

    def test_run_from_the_single_patch_scheme_is_never_rerun(self):
        """A failed run whose commit has no chromium/FINGERPRINT built the old scheme: not the same inputs."""
        w = World()
        rid = w.unacquired_run()
        head = w.runs[rid]["head_sha"]
        w.contents[head] = (SHA_A, None)   # same pin, but no source folder at that commit
        w.sweeper().run_once()
        self.assertEqual(w.post_attempts, 0)
        # and main without the folder never equals a newer main either
        w = World()
        rid = w.unacquired_run()
        head = w.runs[rid]["head_sha"]
        w.contents[head] = (SHA_A, FP_A)
        w.sweeper().run_once()
        self.assertEqual(w.post_attempts, 0, "a different fingerprint must supersede the run")

    def test_native_inputs_are_read_again_by_every_sweep(self):
        w = World()
        rid = w.unacquired_run()
        s = w.sweeper()  # one Sweeper object for both sweeps, as in the loop
        s.run_once()
        self.assertEqual(len(w.reruns(rid)), 1)
        w.sleep(20 * 60)  # the rerun fails to get a runner again
        self.assertEqual(w.runs[rid]["status"], "completed")
        # control: with unchanged inputs a second rerun would be issued
        control = w.sweeper().run_once()
        self.assertEqual(len(w.reruns(rid)), 2)
        w.sleep(20 * 60)
        self.assertEqual(w.runs[rid]["status"], "completed")
        w.contents["main"] = (SHA_B, FP_B)  # main moved its native inputs meanwhile
        s.run_once()
        self.assertEqual(len(w.reruns(rid)), 2)  # a stale cache would have rerun it (3)

    def release_pair(self, w):
        good = ReleaseTests().release(w, tag="v2026-12-16", age_hours=2.0)
        bad = ReleaseTests().release(w, tag="v2026-12-17", age_hours=1.0)
        return good, bad

    def test_bad_run_attempt_or_head_sha_skips_only_that_run(self):
        for field, value in (("run_attempt", None), ("run_attempt", 0), ("run_attempt", -1), ("run_attempt", "2"),
                             ("run_attempt", 1.5), ("run_attempt", True), ("head_sha", None), ("head_sha", ""),
                             ("head_sha", "abc"), ("head_sha", 12)):
            w = World()
            good, bad = self.release_pair(w)
            w.runs[bad][field] = value
            if field == "head_sha":
                w.tags["v2026-12-17"] = SHA_A
            w.sweeper().run_once()
            self.assertEqual(w.reruns(bad), [], (field, value))
            self.assertEqual(w.reruns(good), [("rerun", good)], (field, value))
        # a missing key, not just a bad value
        for field in ("run_attempt", "head_sha"):
            w = World()
            good, bad = self.release_pair(w)
            del w.runs[bad][field]
            w.sweeper().run_once()
            self.assertEqual((w.reruns(bad), w.reruns(good)), ([], [("rerun", good)]), field)

    def test_bad_run_attempt_on_main_is_no_action_and_does_not_abort(self):
        for value in (None, 0, "1", True):
            w = World()
            rid = w.unacquired_run()
            w.runs[rid]["run_attempt"] = value
            w.sweeper().run_once()
            self.assertEqual(w.post_attempts, 0, value)

    def test_http_client_errors_are_transport_errors(self):
        import http.client
        import io
        import unittest.mock as mock
        urllib_mod = sw["urllib"]
        for exc in (http.client.IncompleteRead(b"ab"), http.client.RemoteDisconnected("closed"),
                    http.client.BadStatusLine("x"), http.client.CannotSendRequest()):
            with mock.patch.object(urllib_mod.request, "urlopen", side_effect=exc):
                with self.assertRaises(ApiError):
                    GitHubApi._urllib("GET", "https://api.github.com/x", {}, None)
        # a read that breaks while reading an error body
        class Broken(io.BytesIO):
            def read(self, *a):
                raise http.client.IncompleteRead(b"")
        error = urllib_mod.error.HTTPError("https://api.github.com/x", 502, "bad", {}, Broken())
        with mock.patch.object(urllib_mod.request, "urlopen", side_effect=error):
            with self.assertRaises(ApiError):
                GitHubApi._urllib("GET", "https://api.github.com/x", {}, None)
        # a failed GET is retried and then reported, not raised as a foreign type
        calls = []

        def transport(method, url, headers, body):
            calls.append(1)
            raise ApiError("broken")
        api = GitHubApi("t", REPO, transport=transport, sleep=lambda s: None)
        with self.assertRaises(ApiError):
            api.get("x")
        self.assertEqual(len(calls), 4)

    def test_run_list_is_read_again_before_the_post_main(self):
        # another unfinished push run appears between the decision and the POST
        w = World()
        w.unacquired_run()
        self.hook_list(w, "macos-fork-build.yml", 2,
                       lambda: w.add_run(event="push", status="in_progress", conclusion=None, age_hours=0.1))
        w.sweeper().run_once()
        self.assertEqual(w.post_attempts, 0)
        # a newer failed main build appears (it superseded this run)
        w = World()
        w.unacquired_run()
        self.hook_list(w, "macos-fork-build.yml", 2, lambda: w.add_run(age_hours=0.1))
        w.sweeper().run_once()
        self.assertEqual(w.post_attempts, 0)
        # somebody else already reran it
        w = World()
        rid = w.unacquired_run()
        self.hook_list(w, "macos-fork-build.yml", 2, lambda: w.start_attempt(rid))
        w.sweeper().run_once()
        self.assertEqual(w.post_attempts, 0)
        # nothing changed: exactly one POST
        w = World()
        rid = w.unacquired_run()
        w.sweeper().run_once()
        self.assertEqual(w.reruns(rid), [("rerun", rid)])

    def test_run_list_is_read_again_before_the_post_release(self):
        w = World()
        ReleaseTests().release(w)
        self.hook_list(w, "release.yml", 2, lambda: w.add_run(
            path=REL, event="push", branch="v2026-12-17", status="in_progress", conclusion=None, age_hours=0.1))
        w.sweeper().run_once()
        self.assertEqual(w.post_attempts, 0)
        w = World()
        rid = ReleaseTests().release(w)
        self.hook_list(w, "release.yml", 2, lambda: w.start_attempt(rid))
        w.sweeper().run_once()
        self.assertEqual(w.post_attempts, 0)

    def test_failed_fresh_read_means_no_post(self):
        w = World()
        w.unacquired_run()
        original = w.get
        seen = [0]

        def get(path):
            if "/macos-fork-build.yml/runs" in path:
                seen[0] += 1
                if seen[0] == 2:
                    raise ApiError("GET runs: HTTP 502", 502)
            return original(path)
        w.get = get
        w.sweeper().run_once()
        self.assertEqual(w.post_attempts, 0)


class ApiTests(unittest.TestCase):
    def api(self, responses):
        calls = []
        sleeps = []

        def transport(method, url, headers, body):
            calls.append((method, url))
            status, payload = responses[min(len(calls), len(responses)) - 1]
            if isinstance(payload, Exception):
                raise payload
            return status, payload
        return GitHubApi("t", REPO, transport=transport, sleep=sleeps.append), calls, sleeps

    def test_get_retries_server_errors_and_stops_at_client_errors(self):
        api, calls, sleeps = self.api([(502, b""), (500, b""), (200, b'{"a": 1}')])
        self.assertEqual(api.get("x"), {"a": 1})
        self.assertEqual((len(calls), sleeps), (3, [2, 4]))
        api, calls, _ = self.api([(404, b"")])
        with self.assertRaises(ApiError):
            api.get("x")
        self.assertEqual(len(calls), 1)
        api, calls, _ = self.api([(200, b"not json")])
        with self.assertRaises(ApiError):
            api.get("x")
        self.assertEqual(len(calls), 4)
        api, calls, _ = self.api([(200, b"{}")] * 0 + [(0, ApiError("network"))])
        with self.assertRaises(ApiError):
            api.get("x")
        self.assertEqual(len(calls), 4)

    def test_post_is_never_retried(self):
        api, calls, _ = self.api([(502, b"")])
        with self.assertRaises(ApiError):
            api.post("x")
        self.assertEqual(len(calls), 1)
        api, calls, _ = self.api([(204, b"")])
        self.assertEqual(api.post("x", {"a": 1}), 204)


if __name__ == "__main__":
    unittest.main()
