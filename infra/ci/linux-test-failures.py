"""Publish only tracked test paths and stack locations from private Bun logs."""

from pathlib import Path
import re
import subprocess
import sys


def report(evidence: Path) -> None:
    root = Path(subprocess.check_output(
        ["git", "rev-parse", "--show-toplevel"], text=True
    ).strip())
    paths = set(subprocess.check_output(
        ["git", "ls-files", "*.test.ts"], cwd=root, text=True
    ).splitlines())
    frame = re.compile(r"(?:^|[ (])" + re.escape(str(root)) + r"/([^():]+):(\d+):(\d+)\)?$")
    print("suite\tfile\tline\tcolumn")
    for suite in ("outer", "browser", "identity"):
        log = evidence / f"{suite}.log"
        if not log.exists():
            continue
        current = None
        location = None
        for line in log.read_text(errors="replace").splitlines():
            if line.endswith(".test.ts:") and line[:-1] in paths:
                current = line[:-1]
                location = None
                continue
            match = frame.search(line.strip())
            if match and match[1] == current and location is None:
                location = (match[2], match[3])
            if line.startswith("(fail)"):
                print(suite, current or "-", *(location or ("-", "-")), sep="\t")
            if line.startswith(("(pass)", "(fail)", "(skip)")):
                location = None


if __name__ == "__main__":
    report(Path(sys.argv[1]))
