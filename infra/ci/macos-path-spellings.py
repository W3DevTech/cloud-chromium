#!/usr/bin/env python3
"""Print every spelling of an app bundle's path that the browser and its helpers use.

On macOS the browser hands its sandboxed helpers one spelling of the bundle path
(open() + F_GETPATH, the kernel's own idea of the path) and each helper finds
its framework from another (realpath() of the path it was started with). When
the two differ, the helper cannot read its framework inside its sandbox and
aborts in base::apple::BundleFromPath. That is the suspected cause of the
v2026-12-17 crash when the app ran from /Volumes (UNVERIFIED ON MAC). This tool
records the spellings for one app location so a CI run shows it directly.

Usage: macos-path-spellings.py LABEL APP [--json FILE]
Exit status 0 always: it reports, it does not judge (the report says "same").
"""
import argparse
import fcntl
import glob
import json
import os
import subprocess
import sys

F_GETPATH_DARWIN = 50  # <sys/fcntl.h>; the fcntl module only has the name on newer Pythons


def canonical(path):
    """What the browser's sandbox code computes: open(path) then F_GETPATH."""
    if sys.platform != "darwin":
        return None
    try:
        fd = os.open(path, os.O_RDONLY)
    except OSError as error:
        return f"open failed: {error}"
    try:
        raw = fcntl.fcntl(fd, getattr(fcntl, "F_GETPATH", F_GETPATH_DARWIN), b"\0" * 1024)
        return raw.split(b"\0", 1)[0].decode()
    except OSError as error:
        return f"F_GETPATH failed: {error}"
    finally:
        os.close(fd)


def outer_app(path):
    parts = path.split("/")
    for i, part in enumerate(parts):
        if part.endswith(".app") and len(part) > 4:
            return "/".join(parts[:i + 1])
    return None


def mounts_under(path):
    """`mount` lines whose mount point contains `path` (the volume the app is on)."""
    try:
        out = subprocess.run(["mount"], capture_output=True, text=True, timeout=20).stdout
    except (OSError, subprocess.SubprocessError):
        return []
    real = os.path.realpath(path)
    keep = []
    for line in out.splitlines():
        if " on " not in line:
            continue
        point = line.split(" on ", 1)[1].split(" (", 1)[0]
        if point == "/" or real == point or real.startswith(point.rstrip("/") + "/"):
            keep.append(line)
    return keep[-3:]  # the most specific mounts come last


def describe(label, app):
    raw = os.path.abspath(app)
    helpers = sorted(glob.glob(os.path.join(raw, "Contents", "Frameworks", "*.framework", "Versions", "*",
                                           "Helpers", "*.app", "Contents", "MacOS", "*")))
    helper = helpers[0] if helpers else None
    spellings = {
        "main": {"raw": raw, "realpath": os.path.realpath(raw), "fGetPath": canonical(raw)},
    }
    if helper:
        helper_real = os.path.realpath(helper)
        spellings["helper"] = {"exe": helper, "exeRealpath": helper_real, "appOfRealpath": outer_app(helper_real)}
    # The sandbox profile allows BUNDLE_PATH = fGetPath (plus, with the
    # extra-spellings change, the others). A helper reads under appOfRealpath.
    allowed = spellings["main"]["fGetPath"]
    reads = spellings.get("helper", {}).get("appOfRealpath")
    report = {"label": label, "platform": sys.platform, "spellings": spellings, "mounts": mounts_under(raw),
              "sandboxAllows": allowed, "helperReadsUnder": reads,
              "same": (allowed == reads) if (allowed and reads and not allowed.endswith("failed")) else None}
    return report


def main():
    cli = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    cli.add_argument("label")
    cli.add_argument("app")
    cli.add_argument("--json", help="also write the report to this file")
    opts = cli.parse_args()
    report = describe(opts.label, opts.app)
    text = json.dumps(report, indent=2)
    print(text)
    if opts.json:
        with open(opts.json, "w") as handle:
            handle.write(text + "\n")
    if report["same"] is False:
        print(f"SPELLINGS DIFFER for {opts.label}: the sandbox allows {report['sandboxAllows']} "
              f"but a helper reads under {report['helperReadsUnder']}", file=sys.stderr)
    return 0


sys.exit(main())
