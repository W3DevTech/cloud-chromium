#!/usr/bin/env python3
"""Find the highest GLIBC_x.y symbol version any ELF file in a package needs.

A browser that needs a newer glibc than the oldest system we promise to
support fails to start there with "version `GLIBC_2.xx' not found". This scans
every ELF file under the package (executables, helpers and shared libraries),
prints the highest version needed and the files that need it, and exits 1 when
it is above the committed limit (infra/ci/linux-glibc-limit.txt).

Usage: check-linux-glibc.py PACKAGE_DIR [--limit X.Y | --limit-file FILE] [--write FILE]
  --write FILE   write the bare highest version (for BUILD-INFO and release notes)
"""
import argparse
import os
import re
import subprocess
import sys

SYMBOL = re.compile(r"@GLIBC_(\d+(?:\.\d+)+)\b")
# Entries of the version-needs section: "0x0010:   Name: GLIBC_2.17  Flags: none ..."
NEEDED = re.compile(r"\bName:\s*GLIBC_(\d+(?:\.\d+)+)\b")
# Marker versions with no number. GLIBC_ABI_DT_RELR (packed relative relocs,
# -z pack-relative-relocs) is only understood by glibc 2.36 and newer, and a
# binary can need it without importing any versioned symbol.
MARKERS = {"GLIBC_ABI_DT_RELR": "2.36"}
NEEDED_MARKER = re.compile(r"\bName:\s*(" + "|".join(MARKERS) + r")\b")
DEFAULT_LIMIT_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "linux-glibc-limit.txt")


def parse_version(text):
    return tuple(int(part) for part in text.split("."))


def is_elf(path):
    try:
        with open(path, "rb") as handle:
            return handle.read(4) == b"\x7fELF"
    except OSError:
        return False


def needed_versions(path, readelf="readelf"):
    """GLIBC versions the file needs: undefined symbols, the version-needs section and marker versions."""
    result = subprocess.run([readelf, "-W", "--dyn-syms", path], capture_output=True, text=True)
    if result.returncode != 0:
        raise RuntimeError(f"readelf failed on {path}: {result.stderr.strip()}")
    versions = set()
    for line in result.stdout.splitlines():
        if " UND " in line:
            versions.update(SYMBOL.findall(line))
    # Version requirements are recorded in .gnu.version_r whether or not an
    # undefined symbol carries them.
    result = subprocess.run([readelf, "-W", "-V", path], capture_output=True, text=True)
    if result.returncode != 0:
        raise RuntimeError(f"readelf -V failed on {path}: {result.stderr.strip()}")
    for line in result.stdout.splitlines():
        versions.update(NEEDED.findall(line))
        versions.update(MARKERS[m] for m in NEEDED_MARKER.findall(line))
    return versions


def scan(root, readelf="readelf"):
    """Return ({relative path: highest version tuple or None}, elf count)."""
    per_file = {}
    for base, _, names in os.walk(root):
        for name in names:
            path = os.path.join(base, name)
            if os.path.islink(path) or not is_elf(path):
                continue
            versions = needed_versions(path, readelf)
            per_file[os.path.relpath(path, root)] = max(map(parse_version, versions)) if versions else None
    return per_file


def main():
    cli = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    cli.add_argument("package")
    cli.add_argument("--limit")
    cli.add_argument("--limit-file", default=DEFAULT_LIMIT_FILE)
    cli.add_argument("--write")
    options = cli.parse_args()
    limit_text = options.limit or open(options.limit_file).read().strip()
    if not re.fullmatch(r"\d+(\.\d+)+", limit_text):
        print(f"FAIL: invalid glibc limit {limit_text!r}", file=sys.stderr)
        return 2
    limit = parse_version(limit_text)
    try:
        per_file = scan(options.package)
    except (RuntimeError, OSError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        return 1
    if not per_file:
        print(f"FAIL: no ELF files found under {options.package}", file=sys.stderr)
        return 1
    versioned = {f: v for f, v in per_file.items() if v}
    if not versioned:
        print("FAIL: no ELF file imports a GLIBC symbol; refusing to treat the scan as a pass", file=sys.stderr)
        return 1
    highest = max(versioned.values())
    text = ".".join(map(str, highest))
    print(f"Highest GLIBC version needed: {text} (limit {limit_text}) across {len(per_file)} ELF files")
    for name in sorted(f for f, v in versioned.items() if v == highest):
        print(f"  needs GLIBC_{text}: {name}")
    if options.write:
        with open(options.write, "w") as handle:
            handle.write(text + "\n")
    if highest > limit:
        print(f"FAIL: GLIBC_{text} is above the supported limit GLIBC_{limit_text}. Older systems "
              f"would fail to start the browser. Fix the build, or raise {os.path.basename(options.limit_file)} "
              f"and the README requirement on purpose.", file=sys.stderr)
        for name, version in sorted(versioned.items(), key=lambda kv: kv[1], reverse=True):
            if version > limit:
                print(f"  too new: {name} needs GLIBC_{'.'.join(map(str, version))}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
