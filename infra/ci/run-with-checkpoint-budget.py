#!/usr/bin/env python3
"""Run a build under a job-wide deadline, leaving time to checkpoint its output."""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import time

JOB_TIMEOUT_SECONDS = 360 * 60
INTERRUPT_GRACE_SECONDS = 120
TERM_GRACE_SECONDS = 30


def write_incomplete(path: Path | None, reason: str, started: float, deadline: float, returncode: int | None) -> None:
    if path is None:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_suffix(path.suffix + ".tmp")
    temporary.write_text(json.dumps({
        "state": "in_progress",
        "reason": reason,
        "started_epoch": int(started),
        "build_deadline_epoch": int(deadline),
        "returncode": returncode,
    }) + "\n")
    temporary.replace(path)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--job-start-epoch", type=int, required=True)
    parser.add_argument("--reserve-seconds", type=int, required=True)
    parser.add_argument("--job-timeout-seconds", type=int, default=JOB_TIMEOUT_SECONDS)
    parser.add_argument("--incomplete-marker", type=Path, required=True)
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not command:
        parser.error("a command is required after --")
    if args.job_start_epoch <= 0 or args.reserve_seconds <= 0 or args.reserve_seconds >= args.job_timeout_seconds:
        parser.error("invalid job start/reserve budget")

    deadline = args.job_start_epoch + args.job_timeout_seconds - args.reserve_seconds
    started = time.time()
    remaining = deadline - started
    if remaining <= 1:
        print("CLOUD_CHROME_BUILD_INCOMPLETE: no build time remains before checkpoint reserve", file=sys.stderr)
        write_incomplete(args.incomplete_marker, "budget_exhausted_before_start", started, deadline, None)
        return 124

    print(f"Build budget: {int(remaining)} seconds; checkpoint reserve ends at epoch {int(deadline)}")
    try:
        child = subprocess.Popen(command, start_new_session=True)
    except OSError as exc:
        write_incomplete(args.incomplete_marker, "failed_to_start", started, deadline, None)
        print(f"CLOUD_CHROME_BUILD_INCOMPLETE: cannot start build command: {exc}", file=sys.stderr)
        return 127

    received_signal: list[int | None] = [None]

    def forward_signal(signum: int, _frame: object) -> None:
        received_signal[0] = signum
        try:
            os.killpg(child.pid, signum)
        except ProcessLookupError:
            pass

    old_handlers = {sig: signal.signal(sig, forward_signal) for sig in (signal.SIGINT, signal.SIGTERM)}
    reason: str | None = None
    forced = False
    try:
        while child.poll() is None:
            if received_signal[0] is not None:
                reason = f"runner_signal_{received_signal[0]}"
                break
            if time.time() >= deadline:
                reason = "job_deadline_checkpoint_reserve"
                print("CLOUD_CHROME_BUILD_INCOMPLETE: sending SIGINT to build process group", file=sys.stderr)
                try:
                    os.killpg(child.pid, signal.SIGINT)
                except ProcessLookupError:
                    pass
                break
            time.sleep(min(1.0, max(0.05, deadline - time.time())))

        if reason is not None:
            try:
                child.wait(timeout=INTERRUPT_GRACE_SECONDS)
            except subprocess.TimeoutExpired:
                print("Build process group did not stop after SIGINT; sending SIGTERM", file=sys.stderr)
                try:
                    os.killpg(child.pid, signal.SIGTERM)
                except ProcessLookupError:
                    pass
                try:
                    child.wait(timeout=TERM_GRACE_SECONDS)
                except subprocess.TimeoutExpired:
                    print("Build process group did not stop after SIGTERM; sending SIGKILL", file=sys.stderr)
                    forced = True
                    try:
                        os.killpg(child.pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
                    child.wait()
    finally:
        for sig, handler in old_handlers.items():
            signal.signal(sig, handler)

    returncode = child.returncode
    if reason is not None or returncode != 0:
        reason = reason or "build_command_failed"
        write_incomplete(args.incomplete_marker, reason, started, deadline, returncode)
        print(f"CLOUD_CHROME_BUILD_INCOMPLETE: reason={reason} returncode={returncode} forced={forced}", file=sys.stderr)
        if reason == "job_deadline_checkpoint_reserve":
            return 124
        if returncode is not None and returncode < 0:
            return 128 - returncode
        return returncode or 1
    print("Build command completed successfully before checkpoint reserve")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
