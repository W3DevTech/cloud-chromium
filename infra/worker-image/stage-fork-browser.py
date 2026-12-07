#!/usr/bin/env python3
"""Stage the GN runtime closure of an already built Linux Chromium browser."""

import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import shutil
import stat
import subprocess
import tempfile


REPO = Path(__file__).resolve().parents[2]
REQUIRED = {"CloudChromium", "chrome_crashpad_handler", "icudtl.dat", "resources.pak"}


def output(command, *, cwd):
    return subprocess.check_output(command, cwd=cwd)


def fingerprint(path):
    info = path.stat()
    return (info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns)


def sha256(path):
    with path.open("rb") as handle:
        return hashlib.file_digest(handle, "sha256").hexdigest()


def runtime_closure(chromium, build_dir, gn):
    description = output(
        [gn, "desc", os.path.relpath(build_dir, chromium), "//chrome:chrome", "runtime_deps"],
        cwd=chromium,
    ).decode()
    paths = {}
    for row in description.splitlines():
        dependency = PurePosixPath(row)
        if dependency.is_absolute() or ".." in dependency.parts or not dependency.parts:
            raise ValueError(f"GN dependency escapes the build directory: {row!r}")
        relative = dependency.as_posix()
        if "\\" in relative:
            raise ValueError(f"GN dependency is not a portable manifest path: {row!r}")
        source = build_dir / relative
        if source.resolve(strict=True) != source or not source.is_file():
            raise ValueError(f"GN dependency is not a regular in-tree file: {relative}")
        paths[relative] = source
    if not REQUIRED <= paths.keys() or not os.access(paths["CloudChromium"], os.X_OK):
        raise ValueError("Runtime closure must contain executable Chrome and its core data")
    return dict(sorted(paths.items()))


def copy_runtime(source, destination, strip):
    destination.parent.mkdir(parents=True, exist_ok=True)
    with source.open("rb") as handle:
        is_elf = handle.read(4) == b"\x7fELF"
    if strip is not None and is_elf:
        subprocess.run([strip, "--strip-debug", "-o", destination, source], check=True)
        shutil.copymode(source, destination)
        return True
    shutil.copy2(source, destination)
    return False


def revision(root, source_paths):
    untracked = output(
        ["git", "ls-files", "--others", "--exclude-standard", "-z", "--", *source_paths],
        cwd=root,
    ).split(b"\x00")
    untracked_fingerprint = hashlib.sha256()
    for entry in sorted(filter(None, untracked)):
        path = root / os.fsdecode(entry)
        if path.is_file() and not path.is_symlink():
            untracked_fingerprint.update(entry + b"\x00" + sha256(path).encode() + b"\n")
    return {
        "head": output(["git", "rev-parse", "HEAD"], cwd=root).decode().strip(),
        "trackedDiffSha256AtStaging": hashlib.sha256(
            output(["git", "diff", "HEAD", "--binary", "--ignore-submodules=dirty"], cwd=root)
        ).hexdigest(),
        "untrackedSourceSha256AtStaging": untracked_fingerprint.hexdigest(),
        "untrackedSourcePaths": source_paths,
    }


def timestamp(path):
    return datetime.fromtimestamp(path.stat().st_mtime, timezone.utc).isoformat()


def write_manifest(bundle):
    files = sorted(path for path in bundle.rglob("*") if path.is_file())
    with (bundle / "SHA256SUMS").open("x", encoding="utf-8") as manifest:
        for path in files:
            manifest.write(f"{sha256(path)}  {path.relative_to(bundle).as_posix()}\n")


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("build_dir", type=Path)
    cli.add_argument("bundle", type=Path, nargs="?")
    cli.add_argument("--chromium", type=Path, default=REPO / "deps/chromium")
    cli.add_argument("--inspect", action="store_true", help="List closure size and mtime without staging")
    cli.add_argument("--build-exit-file", type=Path, help="Exit artifact from the completed chrome build")
    cli.add_argument("--chrome-not-before", help="UTC ISO timestamp for the intended Chrome build")
    cli.add_argument("--strip-debug", action="store_true", help="Strip ELF debug sections on copied files only")
    options = cli.parse_args()
    chromium = options.chromium.resolve(strict=True)
    build_dir = options.build_dir.resolve(strict=True)
    gn = chromium / "buildtools/linux64/gn"
    paths = runtime_closure(chromium, build_dir, gn)
    chrome = paths["CloudChromium"]
    stats = {
        "runtimeFiles": len(paths),
        "sourceBytes": sum(path.stat().st_size for path in paths.values()),
        "browserMtimeUtc": timestamp(chrome),
    }
    if options.inspect:
        print(json.dumps(stats))
        return
    if options.bundle is None or options.build_exit_file is None:
        cli.error("staging requires a fresh bundle path and --build-exit-file")
    if not options.build_exit_file.is_file() or options.build_exit_file.read_text().strip() != "0":
        cli.error("the selected Chrome build has no successful exit artifact")
    if options.chrome_not_before is not None:
        requested = datetime.fromisoformat(options.chrome_not_before)
        if requested.tzinfo is None:
            cli.error("--chrome-not-before requires a timezone")
        if chrome.stat().st_mtime < requested.timestamp():
            cli.error("Chrome executable predates the intended successful build")
    destination = options.bundle.resolve()
    if destination.exists() or destination.is_relative_to(chromium):
        cli.error("bundle must be a new directory outside the Chromium checkout")
    if not destination.parent.is_dir():
        cli.error("bundle parent directory must exist")
    strip = chromium / "third_party/llvm-build/Release+Asserts/bin/llvm-strip" if options.strip_debug else None
    snapshot = {name: fingerprint(source) for name, source in paths.items()}
    with tempfile.TemporaryDirectory(prefix=".chromium-stage-", dir=destination.parent) as temp:
        staged = Path(temp) / "bundle"
        staged.mkdir()
        stripped = sum(
            copy_runtime(source, staged / name, strip) for name, source in paths.items()
        )
        shutil.copy2(chromium / "LICENSE", staged / "LICENSE")
        shutil.copy2(build_dir / "args.gn", staged / "build-args.gn")
        provenance = {
            **stats,
            "target": "//chrome:chrome",
            "outer": revision(REPO, ["infra", "packages", "services"]),
            "fork": revision(chromium, ["chrome", "content", "components"]),
            "buildExitArtifactSha256": sha256(options.build_exit_file),
            "originalBrowserSha256": sha256(chrome),
            "stagedBrowserSha256": sha256(staged / "CloudChromium"),
            "gnVersion": output([gn, "--version"], cwd=chromium).decode().strip(),
            "strippedRuntimeFiles": stripped,
        }
        if strip is not None:
            provenance["stripVersion"] = output([strip, "--version"], cwd=chromium).decode().splitlines()[0]
        (staged / "build-provenance.json").write_text(
            json.dumps(provenance, indent=2, sort_keys=True) + "\n", encoding="utf-8"
        )
        write_manifest(staged)
        if any(fingerprint(source) != snapshot[name] for name, source in paths.items()):
            raise RuntimeError("Chrome runtime output changed while staging; wait for all builds to finish")
        # Runtime files are collected in a private temporary directory first.
        # Do not replace another bundle that appeared after validation.
        destination.mkdir()
        staged.rename(destination)
    print(json.dumps({**stats, "bundle": str(destination), "strippedRuntimeFiles": stripped}))


if __name__ == "__main__":
    main()
