#!/usr/bin/env python3
"""Measure Linux renderer restrictions against the browser using the same profile."""
import json
import os
from pathlib import Path
import sys

DISABLING_SWITCHES = {
    b"--no-sandbox", b"--disable-seccomp-filter-sandbox",
    b"--disable-namespace-sandbox", b"--disable-setuid-sandbox",
}


def main(profile_root):
    profile_prefix = b"--user-data-dir=" + os.fsencode(profile_root.resolve()) + b"/"
    browsers = []
    renderers = []
    for process in Path("/proc").iterdir():
        if not process.name.isdecimal():
            continue
        try:
            if (process / "comm").read_bytes().strip() != b"CloudChromium":
                continue
            title = (process / "cmdline").read_bytes().replace(b"\0", b" ")
        except (FileNotFoundError, ProcessLookupError, PermissionError):
            continue
        # Chromium flattens child argv into a single Linux process title.
        if b" " + profile_prefix not in title:
            continue
        args = title.split()
        if any(arg.split(b"=", 1)[0] in DISABLING_SWITCHES for arg in args):
            raise SystemExit("Chromium sandbox disabling switch found")
        renderer = b"--type=renderer" in args
        if not renderer and any(arg.startswith(b"--type=") and arg != b"--type=browser" for arg in args):
            continue
        try:
            lines = (process / "status").read_text().splitlines()
        except (FileNotFoundError, ProcessLookupError):
            continue
        status = dict(line.split(":", 1) for line in lines if ":" in line)
        (renderers if renderer else browsers).append(
            tuple(int(status[key]) for key in ("Seccomp", "NoNewPrivs", "Seccomp_filters"))
        )
    if not browsers or not renderers:
        raise SystemExit("Missing live browser or renderer sandbox evidence for this profile")
    browser_filters = max(filters for _, _, filters in browsers)
    renderer_filters = min(filters for _, _, filters in renderers)
    if any(mode != 2 or flag != 1 for mode, flag, _ in renderers) or renderer_filters <= browser_filters:
        raise SystemExit("Expected an additional renderer seccomp filter with no_new_privs")
    print(json.dumps({
        "browserProcesses": len(browsers), "rendererProcesses": len(renderers),
        "browserSeccompFilters": browser_filters, "rendererSeccompFilters": renderer_filters,
        "rendererSeccompMode": 2, "rendererNoNewPrivs": 1,
    }))


if __name__ == "__main__":
    main(Path(sys.argv[1]))
