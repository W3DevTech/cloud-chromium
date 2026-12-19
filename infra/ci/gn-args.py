#!/usr/bin/env python3
"""Read the GN arguments of a platform from infra/ci/gn-args/<platform>.gn (the single source).

  gn-args.py PLATFORM                 print the arguments on one line, for `gn gen --args=...` or `--gn-args`
  gn-args.py PLATFORM --lines         print one `name=value` per line (the content of an args.gn)
  gn-args.py PLATFORM --write OUTDIR  write OUTDIR/args.gn (created if needed)
  gn-args.py PLATFORM --path          print the path of the file
  --omit NAME                         leave one argument out (repeatable; local builds without sccache use it)

Other scripts import `load` and `one_line` (load the module by path: the file name has a hyphen).
"""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import sys

DIRECTORY = Path(__file__).resolve().parent / "gn-args"
PLATFORMS = ("linux", "macos")
NAME = re.compile(r"[a-z][a-z0-9_]*")
# true, false, a number, or a double-quoted string without spaces, quotes or backslashes
# (so that the one-line form can be split by a shell without surprises).
VALUE = re.compile(r'true|false|-?[0-9]+|"[^"\\\s$`]*"')


def path_of(platform: str) -> Path:
    if platform not in PLATFORMS:
        raise SystemExit(f"unknown platform {platform!r}; expected one of {', '.join(PLATFORMS)}")
    return DIRECTORY / f"{platform}.gn"


def load(platform: str, omit: tuple[str, ...] = ()) -> list[tuple[str, str]]:
    """The arguments in file order as (name, value) pairs; raises ValueError for a malformed file."""
    path = path_of(platform)
    arguments: list[tuple[str, str]] = []
    seen: set[str] = set()
    for number, raw in enumerate(path.read_text().splitlines(), start=1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        name, separator, value = line.partition("=")
        if not separator or not NAME.fullmatch(name) or not VALUE.fullmatch(value):
            raise ValueError(f"{path}:{number}: expected name=value with a simple value, got {raw!r}")
        if name in seen:
            raise ValueError(f"{path}:{number}: duplicate argument {name}")
        seen.add(name)
        arguments.append((name, value))
    for name in omit:
        if name not in seen:
            raise ValueError(f"{path}: cannot omit {name}: not an argument of {platform}")
    return [(name, value) for name, value in arguments if name not in omit]


def one_line(platform: str, omit: tuple[str, ...] = ()) -> str:
    return " ".join(f"{name}={value}" for name, value in load(platform, omit))


def lines(platform: str, omit: tuple[str, ...] = ()) -> list[str]:
    return [f"{name}={value}" for name, value in load(platform, omit)]


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("platform", choices=PLATFORMS)
    parser.add_argument("--omit", action="append", default=[], metavar="NAME")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--lines", action="store_true")
    mode.add_argument("--write", type=Path, metavar="OUTDIR")
    mode.add_argument("--path", action="store_true")
    args = parser.parse_args()
    omit = tuple(args.omit)
    try:
        if args.path:
            print(path_of(args.platform))
        elif args.write:
            args.write.mkdir(parents=True, exist_ok=True)
            (args.write / "args.gn").write_text("".join(f"{line}\n" for line in lines(args.platform, omit)))
        elif args.lines:
            print("\n".join(lines(args.platform, omit)))
        else:
            print(one_line(args.platform, omit))
    except ValueError as failure:
        sys.exit(str(failure))


if __name__ == "__main__":
    main()
