#!/usr/bin/env python3
"""Decide whether a finished workflow run should be rerun because GitHub never
gave one of its jobs a runner. Pure: no network, no clock.

Input is one JSON document, assembled by sweep-rerun-unacquired.py:

  run          workflow run (GET /actions/runs/{id})
  jobs         jobs of the latest attempt (GET /actions/runs/{id}/jobs?filter=latest)
  annotations  {job id: check-run annotations}, needed only for candidate jobs
  context      macOS fork build: {native_head, native_main, active_runs, later_runs}
               release:          {tag_commit, tag_runs}
  max_attempts total attempts allowed, default 5

Signal: a job that ended failure/cancelled with no runner (runner_name empty,
runner_id 0), no steps, and the check-run failure annotation "The job was not
acquired by Runner of type hosted ...". The run itself concludes "failure".
A job cancelled by a concurrency group has the same empty shape but a
different annotation, so the annotation is required.

Missing, null or malformed data always means "no rerun".

Prints {"rerun": bool, "reason": str, "job_ids": [...]}; exits 0 on
well-formed JSON.
"""
import json
import re
import sys

CANONICAL_REPOSITORY = "W3DevTech/cloud-chromium"
FORK_BUILD = ".github/workflows/macos-fork-build.yml"
RELEASE = ".github/workflows/release.yml"
UNACQUIRED = re.compile(r"The job was not acquired by Runner of type hosted")
RELEASE_TAG = re.compile(r"v\d{4}-\d{2}-\d{2}")
BAD_CONCLUSIONS = {"failure", "cancelled", "timed_out", "action_required", "startup_failure", "stale"}


def no(reason):
    return {"rerun": False, "reason": reason, "job_ids": []}


def is_unacquired(job, annotations):
    if job.get("runner_name") or job.get("runner_id"):
        return False
    if job.get("steps"):
        return False
    return any(
        a.get("annotation_level") == "failure" and UNACQUIRED.search(a.get("message") or "")
        for a in annotations.get(str(job["id"]), [])
    )


def decide_rerun(data):
    run = data["run"]
    jobs = data.get("jobs")
    if not isinstance(jobs, list) or not jobs or not all(isinstance(j, dict) and "id" in j for j in jobs):
        return no("job list missing or malformed")
    annotations = data.get("annotations")
    if not isinstance(annotations, dict):
        return no("annotations missing")
    context = data.get("context")
    if not isinstance(context, dict):
        return no("context missing")
    if not isinstance(run.get("id"), int) or not isinstance(run.get("created_at"), str) or not run["created_at"]:
        return no("run id or creation time missing")
    max_attempts = int(data.get("max_attempts") or 5)

    if run.get("status") != "completed":
        return no("run is not completed")
    if run.get("conclusion") != "failure":
        # Cancellation (by a person or a newer push), timeout and success.
        return no(f"run conclusion is {run.get('conclusion')}, not failure")
    # Runs from some events report "<file>@<ref>".
    path = str(run.get("path") or "").split("@")[0]
    if path not in (FORK_BUILD, RELEASE):
        return no(f"workflow {path} is not covered")
    if (run.get("repository") or {}).get("full_name") != CANONICAL_REPOSITORY or \
            (run.get("head_repository") or {}).get("full_name") != CANONICAL_REPOSITORY:
        return no("run is not from the canonical repository")
    attempt = int(run.get("run_attempt") or 1)
    if attempt >= max_attempts:
        return no(f"attempt {attempt} reached the limit of {max_attempts}")

    unacquired = []
    for job in jobs:
        if job.get("status") != "completed":
            return no(f"job {job.get('name')} is still {job.get('status')}")
        conclusion = job.get("conclusion")
        if conclusion is None:
            return no(f"job {job.get('name')} is completed without a conclusion")
        if conclusion not in BAD_CONCLUSIONS:
            continue
        if is_unacquired(job, annotations):
            unacquired.append(job["id"])
        else:
            return no(f"job {job.get('name')} ended {conclusion} for another reason")
    if not unacquired:
        return no("no job was left without a runner")

    branch = run.get("head_branch")
    if path == RELEASE:
        if run.get("event") != "push" or not RELEASE_TAG.fullmatch(branch or ""):
            return no("release run is not a date tag push")
        # The tag must still point at the commit this run built, and no newer
        # release run may exist for the tag; otherwise a rerun would build and
        # publish a stale commit under the tag. Fail closed on missing data.
        tag_commit = context.get("tag_commit")
        if not tag_commit or not isinstance(context.get("tag_runs"), list):
            return no("release tag could not be resolved")
        if tag_commit != run.get("head_sha"):
            return no(f"tag {branch} no longer points at this run's commit")
        for other in context["tag_runs"]:
            if not isinstance(other, dict) or "id" not in other or not other.get("created_at") or not other.get("status"):
                return no("release run list is malformed")
            if other["id"] == run.get("id"):
                continue
            # A release must not publish twice: any other unfinished run for
            # the tag, older or newer, blocks the rerun; so does a newer run.
            if other["status"] != "completed":
                return no(f"release run {other['id']} for {branch} is {other['status']}")
            if other["created_at"] >= run["created_at"]:
                return no(f"newer release run {other['id']} exists for {branch}")
        # rerun-failed-jobs also reruns dependents of the failed job, so a
        # succeeded publish job can run again (for example publish-macos when
        # build-linux got no runner). That cannot publish twice because
        # publish-release-platform.sh exits 0 when the platform's asset is
        # already published.
        return {"rerun": True, "reason": f"release {branch} jobs never got a runner", "job_ids": unacquired}

    if branch != "main" or run.get("event") not in ("push", "schedule", "workflow_dispatch"):
        return no("macOS fork build is not a main-branch run")
    head, main = context.get("native_head"), context.get("native_main")
    if not head or not main:
        return no("native inputs could not be compared")
    if head != main:
        return no("main changed its native inputs since this run")
    active, later = context.get("active_runs"), context.get("later_runs")
    if not isinstance(active, list) or not isinstance(later, list):
        return no("main run lists missing")
    for other in active + later:
        if not isinstance(other, dict) or "id" not in other or not other.get("status") or not other.get("created_at"):
            return no("main run list is malformed")
    # Everything in active_runs is an unfinished push or schedule run on main,
    # which shares the macos-cache-main concurrency group: older or newer, it
    # would be queued behind or cancel this rerun.
    for other in active:
        if other["id"] != run["id"]:
            return no(f"run {other['id']} is {other['status']} in the macos-cache-main group")
    # A later run that is unfinished or ended in anything but cancelled has
    # superseded this one.
    for other in later:
        if other["id"] != run["id"] and (other["status"] != "completed" or other.get("conclusion") != "cancelled"):
            return no(f"superseded by later run {other['id']} ({other['status']}/{other.get('conclusion')})")
    return {"rerun": True, "reason": "macOS build job never got a runner", "job_ids": unacquired}


def decide(data):
    try:
        return decide_rerun(data)
    except (KeyError, TypeError, ValueError, AttributeError) as error:
        return no(f"malformed input: {error!r}")


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else "-"
    data = json.load(sys.stdin if path == "-" else open(path))
    json.dump(decide(data), sys.stdout)
    print()


if __name__ == "__main__":
    main()
