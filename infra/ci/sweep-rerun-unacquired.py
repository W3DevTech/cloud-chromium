#!/usr/bin/env python3
"""Stateless sweep: rerun macOS build and release runs that failed only because
GitHub never gave a job a runner, and resume checkpointed builds that a bot
rerun or dispatch hid from the normal workflow_run trigger.

  sweep-rerun-unacquired.py                  one or more sweeps (the workflow)
  sweep-rerun-unacquired.py guard-resume ID  used by macos-build-resume.yml

Nothing is remembered between sweeps. Each sweep lists the recent (24 h)
failed runs of the two workflows, decides each one with the pure decider
(decide-rerun-unacquired.py) and acts. Any API failure, and any missing, null
or malformed field, means no action for that run (or for the whole sweep when
the shared run list cannot be read); the next sweep reads the state again.

Safety rules:
  * GET is retried a bounded number of times. POST is never retried blindly:
    after a failed POST the state is read again to see whether it was accepted.
  * At most MAX_ATTEMPTS (5) attempts per run in total.
  * A main macOS rerun is skipped while any other unfinished push or schedule
    run on main exists (macos-cache-main group), older or newer, and when a
    later main build exists that is not cancelled (it superseded this run).
  * A release rerun is skipped while another run for the tag is unfinished, or
    when a newer one exists, or when the tag moved. A release never publishes
    twice (publish-release-platform.sh also exits 0 for a published asset).
  * Resume: only the latest main build, only when it failed, uploaded an
    unexpired checkpoint and no (non-cancelled) resume workflow run for it
    exists that was created since the current attempt started. The resume
    workflow serializes and re-checks with guard-resume, so the workflow_run
    path and this one cannot both start a build.

A rerun made with GITHUB_TOKEN seems to fire no workflow_run event, so after
issuing one the sweep waits (bounded, about 25 minutes per rerun) until the
rerun job has a runner or has failed again, then sweeps again. Losing that wait
is harmless: the schedule is the safety net (GitHub may run schedules hours
late) and every workflow_run completion starts a sweep.
"""
import base64
import datetime as dt
import http.client
import importlib.util
import json
import os
import re
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
_spec = importlib.util.spec_from_file_location("decide_rerun_unacquired", os.path.join(HERE, "decide-rerun-unacquired.py"))
decider = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(decider)

CANONICAL = decider.CANONICAL_REPOSITORY
FORK_FILE = "macos-fork-build.yml"
RELEASE_FILE = "release.yml"
RESUME_FILE = "macos-build-resume.yml"
CHECKPOINT_ARTIFACT = "chromium-build-checkpoint-macos"
RESUME_TITLE = "Resume from run {}"
MAX_FAILED_RESUME_RUNS = 3
SHA40 = re.compile(r"[0-9a-f]{40}")
FINGERPRINT = re.compile(r"[0-9a-f]{64}")
# One fingerprint over the whole chromium/ folder, recorded by scripts/chromium/source-layout.py export.
SOURCE_FINGERPRINT_PATH = "chromium/FINGERPRINT"
NO_SOURCE_LAYOUT = "no-source-layout"
HOUR = 3600


class ApiError(Exception):
    def __init__(self, message, status=None):
        super().__init__(message)
        self.status = status


class Malformed(Exception):
    pass


def warn(message):
    print(f"::warning::{message}", flush=True)


def log(message):
    print(message, flush=True)


# --------------------------------------------------------------------- API

class GitHubApi:
    """GET with bounded retries; POST exactly once."""

    def __init__(self, token, repo, transport=None, sleep=time.sleep, tries=4):
        self.token, self.repo, self.sleep, self.tries = token, repo, sleep, tries
        self.transport = transport or self._urllib

    @staticmethod
    def _urllib(method, url, headers, body):
        request = urllib.request.Request(url, data=body, headers=headers, method=method)
        try:
            with urllib.request.urlopen(request, timeout=60) as response:
                return response.status, response.read()
        except urllib.error.HTTPError as error:
            try:
                return error.code, error.read()
            except (http.client.HTTPException, OSError) as read_error:
                raise ApiError(f"{method} {url}: HTTP {error.code}, body unreadable: {read_error}") from read_error
        except (urllib.error.URLError, TimeoutError, OSError, http.client.HTTPException) as error:
            raise ApiError(f"{method} {url}: {error}") from error

    def _call(self, method, path, body=None):
        headers = {"Authorization": f"Bearer {self.token}", "Accept": "application/vnd.github+json",
                   "X-GitHub-Api-Version": "2022-11-28", "User-Agent": "rerun-unacquired-sweep"}
        data = None
        if body is not None:
            data = json.dumps(body).encode()
            headers["Content-Type"] = "application/json"
        return self.transport(method, "https://api.github.com/" + path, headers, data)

    def get(self, path):
        last = None
        for attempt in range(self.tries):
            if attempt:
                self.sleep(2 ** attempt)
            try:
                status, payload = self._call("GET", path)
            except ApiError as error:
                last = error
                continue
            if status == 200:
                try:
                    return json.loads(payload)
                except ValueError as error:
                    last = ApiError(f"GET {path}: unparsable body ({error})", status)
                    continue
            last = ApiError(f"GET {path}: HTTP {status}", status)
            if status < 500 and status not in (403, 408, 429):
                break
        raise last

    def post(self, path, body=None):
        status, _ = self._call("POST", path, body)
        if not 200 <= status < 300:
            raise ApiError(f"POST {path}: HTTP {status}", status)
        return status


# ------------------------------------------------------------ data helpers

def parse_time(value):
    if not isinstance(value, str):
        raise Malformed(f"bad timestamp {value!r}")
    try:
        return dt.datetime.strptime(value, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=dt.timezone.utc)
    except ValueError as error:
        raise Malformed(str(error)) from error


def iso(when):
    return when.strftime("%Y-%m-%dT%H:%M:%SZ")


def need(obj, key, kind):
    value = obj.get(key) if isinstance(obj, dict) else None
    if not isinstance(value, kind) or isinstance(value, bool):
        raise Malformed(f"{key} missing or not {kind.__name__}")
    return value


def check_run(run):
    """Return the run when its fields used here are present and sane."""
    need(run, "id", int)
    need(run, "status", str)
    need(run, "created_at", str)
    parse_time(run["created_at"])
    need(run, "event", str)
    if run["status"] == "completed":
        need(run, "conclusion", str)
    return run


def check_rerunnable(run):
    """A run is acted on only with an integer run_attempt >= 1 and a head_sha.
    Raises Malformed (no action for this run, the others go on) otherwise."""
    attempt = run.get("run_attempt")
    if not isinstance(attempt, int) or isinstance(attempt, bool) or attempt < 1:
        raise Malformed(f"run_attempt {attempt!r} is not an integer >= 1")
    sha = run.get("head_sha")
    if not isinstance(sha, str) or not SHA40.fullmatch(sha):
        raise Malformed(f"head_sha {sha!r} missing or malformed")
    return run


def canonical(run):
    return (run.get("repository") or {}).get("full_name") == CANONICAL and \
        (run.get("head_repository") or {}).get("full_name") == CANONICAL


def later_than(a, b):
    return (a["created_at"], a["id"]) > (b["created_at"], b["id"])


def resume_blocker(run, main_runs):
    """None when `run` may be resumed from, else why not. Pure."""
    if run.get("status") != "completed" or run.get("conclusion") != "failure":
        return f"run {run.get('id')} is {run.get('status')}/{run.get('conclusion')}, not a failure"
    if run.get("head_branch") != "main" or not canonical(run) or str(run.get("path") or "").split("@")[0] != ".github/workflows/" + FORK_FILE:
        return "not a main build of this repository"
    for other in main_runs:
        if other["id"] != run["id"] and later_than(other, run) and \
                (other["status"] != "completed" or other.get("conclusion") != "cancelled"):
            return f"run {other['id']} ({other['status']}/{other.get('conclusion')}) is later: it resumed from or superseded this run"
    return None


def has_checkpoint(artifacts):
    items = artifacts.get("artifacts") if isinstance(artifacts, dict) else None
    if not isinstance(items, list):
        raise Malformed("artifact list missing")
    for item in items:
        if not isinstance(item, dict):
            raise Malformed("artifact entry malformed")
        if item.get("name") == CHECKPOINT_ARTIFACT:
            if item.get("expired") is not False:
                continue
            return True
    return False


# ------------------------------------------------------------------- sweep

class Pending:
    def __init__(self, run_id, old_attempt, job_names, deadline):
        self.run_id, self.old_attempt, self.job_names, self.deadline = run_id, old_attempt, job_names, deadline


class Sweeper:
    def __init__(self, api, repo, clock=time.time, sleep=time.sleep, max_attempts=5,
                 window_hours=24, rerun_wait=25 * 60, poll=60):
        self.api, self.repo, self.clock, self.sleep = api, repo, clock, sleep
        self.max_attempts, self.window, self.rerun_wait, self.poll = max_attempts, window_hours * HOUR, rerun_wait, poll
        self.native_cache = {}
        self.rerun_ids = set()

    def now(self):
        return dt.datetime.fromtimestamp(self.clock(), dt.timezone.utc)

    def recent(self, run):
        return (self.now() - parse_time(run["created_at"])).total_seconds() <= self.window

    # -- listings
    def list_runs(self, workflow, **query):
        runs = []
        for page in range(1, 6):
            q = dict(query, per_page=100, page=page)
            data = self.api.get(f"repos/{self.repo}/actions/workflows/{workflow}/runs?{urllib.parse.urlencode(q)}")
            items = data.get("workflow_runs") if isinstance(data, dict) else None
            total = data.get("total_count") if isinstance(data, dict) else None
            if not isinstance(items, list) or not isinstance(total, int):
                raise Malformed(f"run list of {workflow} malformed")
            runs.extend(items)
            if len(runs) >= total:
                return [check_run(r) for r in runs]
            if not items:
                break
        raise Malformed(f"run list of {workflow} is incomplete")

    def list_main_builds(self):
        since = iso(self.now() - dt.timedelta(hours=48))
        runs = self.list_runs(FORK_FILE, branch="main", created=">=" + since)
        return [r for r in runs if r.get("head_branch") == "main"]

    def native(self, ref):
        """The native inputs of a commit: the Chromium pin and the fingerprint of the chromium/ folder.

        A commit from before the folder existed (the single-patch scheme) has no FINGERPRINT file; that
        is a value of its own, so it never equals the fingerprint of a newer main.
        """
        if ref not in self.native_cache:
            quoted = urllib.parse.quote(ref, safe="")
            data = self.api.get(f"repos/{self.repo}/contents/deps/chromium?ref={quoted}")
            pin = data.get("sha") if isinstance(data, dict) else None
            if not isinstance(pin, str) or not SHA40.fullmatch(pin):
                raise Malformed(f"no SHA for deps/chromium at {ref}")
            try:
                data = self.api.get(f"repos/{self.repo}/contents/{SOURCE_FINGERPRINT_PATH}?ref={quoted}")
            except ApiError as error:
                if error.status != 404:
                    raise
                self.native_cache[ref] = f"{pin} {NO_SOURCE_LAYOUT}"
                return self.native_cache[ref]
            try:
                fingerprint = base64.b64decode(data["content"]).decode("ascii").strip()
            except (KeyError, TypeError, ValueError) as error:
                raise Malformed(f"no fingerprint in {SOURCE_FINGERPRINT_PATH} at {ref}") from error
            if not FINGERPRINT.fullmatch(fingerprint):
                raise Malformed(f"bad fingerprint in {SOURCE_FINGERPRINT_PATH} at {ref}")
            self.native_cache[ref] = f"{pin} {fingerprint}"
        return self.native_cache[ref]

    def tag_commit(self, tag):
        data = self.api.get(f"repos/{self.repo}/git/ref/tags/{tag}")
        for _ in range(5):
            obj = data.get("object") if isinstance(data, dict) else None
            if not isinstance(obj, dict) or not isinstance(obj.get("sha"), str) or not SHA40.fullmatch(obj["sha"]):
                raise Malformed("tag ref malformed")
            if obj.get("type") == "commit":
                return obj["sha"]
            if obj.get("type") != "tag":
                raise Malformed("tag points at a non-commit")
            data = self.api.get(f"repos/{self.repo}/git/tags/{obj['sha']}")
        raise Malformed("tag chain too long")

    # -- one run
    def gather(self, run, context):
        run_id = run["id"]
        jobs_data = self.api.get(f"repos/{self.repo}/actions/runs/{run_id}/jobs?filter=latest&per_page=100")
        jobs = jobs_data.get("jobs") if isinstance(jobs_data, dict) else None
        if not isinstance(jobs, list) or not isinstance(jobs_data.get("total_count"), int) or jobs_data["total_count"] > len(jobs):
            raise Malformed("job list missing or incomplete")
        annotations = {}
        for job in jobs:
            if not isinstance(job, dict):
                raise Malformed("job malformed")
            need(job, "id", int)
            if job.get("conclusion") not in ("success", "skipped") and not job.get("runner_name") \
                    and not job.get("steps"):
                found = self.api.get(f"repos/{self.repo}/check-runs/{job['id']}/annotations")
                if not isinstance(found, list):
                    raise Malformed("annotations malformed")
                annotations[str(job["id"])] = found
        return {"run": run, "jobs": jobs, "annotations": annotations, "context": context,
                "max_attempts": self.max_attempts}

    def issue_rerun(self, run, decision, jobs):
        run_id, attempt = run["id"], check_rerunnable(run)["run_attempt"]
        try:
            self.api.post(f"repos/{self.repo}/actions/runs/{run_id}/rerun-failed-jobs")
        except ApiError as error:
            warn(f"rerun of run {run_id} answered {error}; checking whether it was accepted")
            if not self.rerun_accepted(run_id, attempt):
                return None
        self.rerun_ids.add(run_id)
        log(f"Reran failed jobs of run {run_id} (attempt {attempt} -> {attempt + 1}): {decision['reason']}")
        names = [j["name"] for j in jobs if j["id"] in decision["job_ids"] and isinstance(j.get("name"), str)]
        return Pending(run_id, attempt, names, self.clock() + self.rerun_wait)

    def rerun_accepted(self, run_id, attempt):
        # Never repost blindly; read the state instead (a few times, the API
        # can lag behind an accepted request).
        for i in range(3):
            self.sleep(5 * (i + 1))
            try:
                now = self.api.get(f"repos/{self.repo}/actions/runs/{run_id}")
                if now.get("status") != "completed" or (now.get("run_attempt") or 1) > attempt:
                    return True
            except (ApiError, AttributeError):
                continue
        return False

    def sweep_main(self, pending):
        builds = self.list_main_builds()  # failure: no macOS action at all
        candidates = sorted((r for r in builds if r["status"] == "completed" and r["conclusion"] == "failure"
                             and self.recent(r)), key=lambda r: (r["created_at"], r["id"]), reverse=True)
        for run in candidates:
            try:
                result = self.consider_main(run, builds)
            except (ApiError, Malformed) as error:
                warn(f"run {run['id']}: no action ({error})")
                continue
            if result is not None:
                pending.append(result)
                # Now unfinished: blocks older candidates and supersedes them.
                run["status"], run["conclusion"] = "queued", None
        latest = max(builds, key=lambda r: (r["created_at"], r["id"]), default=None)
        if latest is not None and latest["status"] == "completed" and latest["conclusion"] == "failure" \
                and self.recent(latest):
            try:
                self.maybe_resume(latest, builds)
            except (ApiError, Malformed) as error:
                warn(f"resume check of run {latest['id']}: no action ({error})")

    def decide_main(self, run, builds):
        check_rerunnable(run)
        active = [r for r in builds if r.get("event") in ("push", "schedule") and r["status"] != "completed"]
        later = [r for r in builds if r["id"] != run["id"] and later_than(r, run)]
        context = {"native_head": self.native(run["head_sha"]), "native_main": self.native("main"),
                   "active_runs": [{k: r.get(k) for k in ("id", "status", "created_at")} for r in active],
                   "later_runs": [{k: r.get(k) for k in ("id", "status", "conclusion", "created_at")} for r in later]}
        data = self.gather(run, context)
        return decider.decide(data), data

    def consider_main(self, run, builds):
        if not canonical(run):
            return None
        decision, data = self.decide_main(run, builds)
        if not decision["rerun"]:
            log(f"run {run['id']}: no rerun: {decision['reason']}")
            return None
        # The list was read a while ago (other candidates, jobs, annotations):
        # read it again right before the POST and decide again on what is true now.
        fresh = self.list_main_builds()
        for other in fresh:
            if other["id"] in self.rerun_ids and other["status"] == "completed" and other["conclusion"] == "failure":
                other["status"], other["conclusion"] = "queued", None  # the API may lag behind our own rerun
        current = next((r for r in fresh if r["id"] == run["id"]), None)
        if current is None:
            raise Malformed(f"run {run['id']} is gone from the fresh run list")
        if current["status"] != "completed" or current["conclusion"] != "failure" \
                or current.get("run_attempt") != run.get("run_attempt"):
            log(f"run {run['id']}: no rerun: it changed ({current['status']}/{current.get('conclusion')}) before the rerun")
            return None
        decision, data = self.decide_main(current, fresh)
        if not decision["rerun"]:
            log(f"run {run['id']}: no rerun after re-reading: {decision['reason']}")
            return None
        return self.issue_rerun(current, decision, data["jobs"])

    def maybe_resume(self, run, builds):
        if resume_blocker(run, builds):
            return
        if not has_checkpoint(self.api.get(f"repos/{self.repo}/actions/runs/{run['id']}/artifacts?per_page=100")):
            return
        title = RESUME_TITLE.format(run["id"])
        # A rerun keeps the run id, so only resume runs created since this
        # attempt started say anything about this attempt's checkpoint; one
        # made for an earlier attempt (it found no checkpoint then) must not
        # suppress this one.
        started = parse_time(need(run, "run_started_at", str))
        since = iso(min(started, self.now() - dt.timedelta(hours=48)))
        resumes = [r for r in self.list_runs(RESUME_FILE, created=">=" + since)
                   if r.get("display_title") == title and parse_time(r.get("created_at")) >= started]
        # A cancelled resume run (replaced while pending by the concurrency
        # group) never looked at the checkpoint: it counts as nothing.
        resumes = [r for r in resumes if not (r["status"] == "completed" and r.get("conclusion") == "cancelled")]
        if any(r["status"] != "completed" or r.get("conclusion") != "failure" for r in resumes):
            return  # one is queued, running or finished its check already
        if len(resumes) >= MAX_FAILED_RESUME_RUNS:
            return
        try:
            self.api.post(f"repos/{self.repo}/actions/workflows/{RESUME_FILE}/dispatches",
                          {"ref": "main", "inputs": {"run_id": str(run["id"])}})
        except ApiError as error:
            warn(f"resume dispatch for run {run['id']} answered {error}; the next sweep reads the state again")
            return
        log(f"Dispatched {RESUME_FILE} for run {run['id']} (it has a checkpoint)")

    def decide_release(self, run, runs):
        check_rerunnable(run)
        tag = run.get("head_branch")
        context = {}
        if isinstance(tag, str) and re.fullmatch(r"v\d{4}-\d{2}-\d{2}", tag) and run.get("event") == "push":
            context = {"tag_commit": self.tag_commit(tag),
                       "tag_runs": [{k: r.get(k) for k in ("id", "status", "created_at")}
                                    for r in runs if r.get("head_branch") == tag]}
        data = self.gather(run, context)
        return decider.decide(data), data

    def list_releases(self):
        since = iso(self.now() - dt.timedelta(hours=48))
        return self.list_runs(RELEASE_FILE, created=">=" + since)

    def sweep_releases(self, pending):
        runs = self.list_releases()
        for run in sorted((r for r in runs if r["status"] == "completed" and r["conclusion"] == "failure"
                           and self.recent(r)), key=lambda r: (r["created_at"], r["id"]), reverse=True):
            try:
                decision, data = self.decide_release(run, runs)
                if not decision["rerun"]:
                    log(f"run {run['id']}: no rerun: {decision['reason']}")
                    continue
                # Read the list again right before the POST and decide again.
                fresh = self.list_releases()
                for other in fresh:
                    if other["id"] in self.rerun_ids and other["status"] == "completed" and other["conclusion"] == "failure":
                        other["status"], other["conclusion"] = "queued", None
                current = next((r for r in fresh if r["id"] == run["id"]), None)
                if current is None:
                    raise Malformed(f"run {run['id']} is gone from the fresh run list")
                if current["status"] != "completed" or current["conclusion"] != "failure" \
                        or current.get("run_attempt") != run.get("run_attempt"):
                    log(f"run {run['id']}: no rerun: it changed before the rerun")
                    continue
                decision, data = self.decide_release(current, fresh)
                if not decision["rerun"]:
                    log(f"run {run['id']}: no rerun after re-reading: {decision['reason']}")
                    continue
                result = self.issue_rerun(current, decision, data["jobs"])
            except (ApiError, Malformed) as error:
                warn(f"run {run['id']}: no action ({error})")
                continue
            if result is not None:
                pending.append(result)
                run["status"], run["conclusion"] = "queued", None

    def run_once(self):
        # Native inputs of main and of commits can change between sweeps (a
        # sweep loop can span hours): never carry them over.
        self.native_cache = {}
        self.rerun_ids = set()
        pending = []
        for part in (self.sweep_main, self.sweep_releases):
            try:
                part(pending)
            except (ApiError, Malformed) as error:
                warn(f"{part.__name__}: nothing done ({error})")
        return pending

    # -- waiting
    def settled(self, item):
        """True when the rerun job has a runner or the run is over again."""
        run = self.api.get(f"repos/{self.repo}/actions/runs/{item.run_id}")
        if (run.get("run_attempt") or 1) <= item.old_attempt:
            return False  # the rerun has not started an attempt yet
        if run.get("status") == "completed":
            return True
        jobs = self.api.get(f"repos/{self.repo}/actions/runs/{item.run_id}/jobs?filter=latest&per_page=100").get("jobs")
        mine = [j for j in jobs if j.get("name") in item.job_names]
        return bool(mine) and all(j.get("runner_name") or j.get("runner_id") or j.get("status") == "completed"
                                  for j in mine)

    def wait(self, pending, hard_deadline):
        waiting = list(pending)
        while waiting and self.clock() < hard_deadline:
            self.sleep(self.poll)
            keep = []
            for item in waiting:
                if self.clock() >= item.deadline:
                    log(f"Stopped waiting for the rerun of run {item.run_id}")
                    continue
                try:
                    if not self.settled(item):
                        keep.append(item)
                except (ApiError, Malformed, AttributeError, TypeError):
                    keep.append(item)  # a failed read is not an answer; ask again
            waiting = keep

    def loop(self, budget_seconds, max_sweeps=6):
        hard = self.clock() + budget_seconds
        for _ in range(max_sweeps):
            pending = self.run_once()
            if not pending:
                return
            self.wait(pending, hard)
            if self.clock() >= hard:
                return


# --------------------------------------------------------------------- CLI

def guard_resume(sweeper, run_id):
    """0: resume may go ahead, 1: do not resume. ApiError/Malformed: fail closed."""
    run = sweeper.api.get(f"repos/{sweeper.repo}/actions/runs/{run_id}")
    check_run(run)
    reason = resume_blocker(run, sweeper.list_main_builds())
    if reason:
        print(f"Not resuming: {reason}")
        return 1
    return 0


def main(argv):
    repo = os.environ.get("GITHUB_REPOSITORY", "")
    token = os.environ.get("GH_TOKEN", "")
    if repo != CANONICAL:
        log(f"Not {CANONICAL}; nothing to do")
        return 0
    if not token:
        print("GH_TOKEN is not set", file=sys.stderr)
        return 2
    sweeper = Sweeper(GitHubApi(token, repo), repo, max_attempts=int(os.environ.get("MAX_ATTEMPTS", "5")))
    if len(argv) == 3 and argv[1] == "guard-resume":
        if not argv[2].isdigit():
            return 2
        try:
            return guard_resume(sweeper, int(argv[2]))
        except (ApiError, Malformed) as error:
            print(f"Cannot decide, failing closed: {error}", file=sys.stderr)
            return 3
    if len(argv) != 1:
        print(__doc__, file=sys.stderr)
        return 2
    sweeper.loop(float(os.environ.get("SWEEP_BUDGET_MINUTES", "150")) * 60)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
