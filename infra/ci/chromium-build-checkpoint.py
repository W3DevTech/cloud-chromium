#!/usr/bin/env python3
"""Create and restore bounded, provenance-bound Chromium Siso build checkpoints."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import posixpath
import shutil
import shlex
import subprocess
import sys
import tarfile
import tempfile

VERSION = 1
MAX_ARCHIVE_BYTES = 8 * 1024**3
MAX_OUTPUT_BYTES = 50 * 1024**3
REQUIRED = ("build.ninja", "args.gn", ".ninja_log", ".siso_config", ".siso_deps", ".siso_filegroups", ".siso_fs_state")


def run(*args: str, cwd: Path | None = None) -> str:
    return subprocess.check_output(args, cwd=cwd, text=True, stderr=subprocess.STDOUT).strip()


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def identity(source: Path, output: Path, gn_args: str, platform: str) -> dict:
    outer = Path(os.environ["GITHUB_WORKSPACE"])
    fork = run("git", "rev-parse", "HEAD", cwd=source)
    pinned_fork = run("git", "rev-parse", "HEAD:deps/chromium", cwd=outer)
    if fork != pinned_fork:
        raise RuntimeError(f"checked-out fork {fork} does not match outer gitlink {pinned_fork}")
    patch = outer / "scripts/chromium/macos-source.patch"
    applied_diff = run("git", "diff", "--binary", "HEAD", cwd=source)
    untracked = subprocess.check_output(
        ["git", "ls-files", "--others", "--exclude-standard", "-z"], cwd=source
    ).split(b"\0")
    untracked_hash = hashlib.sha256()
    for raw_path in sorted(path for path in untracked if path):
        path = source / os.fsdecode(raw_path)
        untracked_hash.update(raw_path)
        if path.is_symlink():
            untracked_hash.update(os.readlink(path).encode())
        elif path.is_file():
            untracked_hash.update(bytes.fromhex(sha256_file(path)))
    depot = Path(os.environ.get("DEPOT_TOOLS", source.parent / "depot_tools"))
    gn = source / ("buildtools/linux64/gn" if platform == "linux" else "buildtools/mac/gn")
    if not gn.is_file():
        gn_path = shutil.which("gn")
        if not gn_path:
            raise RuntimeError("GN executable was not found on PATH or in the source toolchain")
        gn = Path(gn_path)
    siso = source / "third_party/siso/cipd/siso"
    clang = source / "third_party/llvm-build/Release+Asserts/bin/clang"
    rustc = source / "third_party/rust-toolchain/bin/rustc"
    llvm_bin = source / "third_party/llvm-build/Release+Asserts/bin"
    toolchain = {
        "gn_sha256": sha256_file(gn),
        # Use the checked-in, hashed GN binary. The depot_tools `gn` shim only
        # resolves this binary when the current directory is Chromium's root,
        # but checkpoint creation runs from the outer workspace.
        "gn_version": run(str(gn), "--version"),
        "siso_sha256": sha256_file(siso),
        "clang_sha256": sha256_file(clang),
        "lld_sha256": sha256_file(llvm_bin / "ld.lld"),
        "llvm_ar_sha256": sha256_file(llvm_bin / "llvm-ar"),
        "depot_tools": run("git", "rev-parse", "HEAD", cwd=depot),
        "rustc_sha256": sha256_file(rustc),
        "rustc": run(str(rustc), "--version"),
        "python": run(sys.executable, "--version"),
        "os": run("uname", "-sm"),
    }
    if platform == "linux":
        toolchain["os_release"] = Path("/etc/os-release").read_text()
        package_versions = run("dpkg-query", "-W", "-f=${binary:Package}=${Version}\\n")
        toolchain["host_packages_sha256"] = hashlib.sha256(package_versions.encode()).hexdigest()
    else:
        toolchain["xcode"] = run("xcodebuild", "-version")
        toolchain["sdk"] = run("xcrun", "--sdk", "macosx", "--show-sdk-version")
    # Save and restore must bind to precisely the same recipe on each platform.
    recipe = ["infra/ci/chromium-build-checkpoint.py", "infra/ci/run-with-checkpoint-budget.py"]
    if platform == "macos":
        recipe.extend([".github/workflows/macos-fork-build.yml", "infra/ci/build-macos-fork.sh",
                       "infra/ci/verify-macos-fork.sh", "scripts/verify-sidebar-results.py"])
    else:
        recipe.extend(["infra/ci/build-linux-fork.sh", "infra/worker-image/stage-fork-browser.py"])
    recipe_hashes = {name: sha256_file(outer / name) for name in recipe}
    return {
        "fork_head": fork,
        "outer_gitlink": pinned_fork,
        "source_root": str(source.resolve()),
        "output_root": str(output.resolve()),
        "patch_sha256": sha256_file(patch),
        "applied_source_diff_sha256": hashlib.sha256(applied_diff.encode()).hexdigest(),
        "untracked_source_sha256": untracked_hash.hexdigest(),
        "build_recipe_sha256": recipe_hashes,
        "gn_args": gn_args,
        "toolchain": toolchain,
    }


def tree_bytes(root: Path) -> int:
    return sum(path.lstat().st_size for path in root.rglob("*") if path.is_file() or path.is_symlink())


def parsed_gn_args(text: str) -> dict[str, str]:
    result: dict[str, str] = {}
    for line in text.splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        key, separator, value = line.partition("=")
        if not separator:
            raise RuntimeError(f"cannot parse GN argument line: {line}")
        key, value = key.strip(), value.strip()
        if key in result:
            raise RuntimeError(f"duplicate GN argument: {key}")
        parsed = shlex.split(value)
        if len(parsed) != 1:
            raise RuntimeError(f"cannot parse GN argument value for {key}")
        result[key] = parsed[0]
    return result


def expected_gn_args(text: str) -> dict[str, str]:
    result: dict[str, str] = {}
    for token in shlex.split(text):
        key, separator, value = token.partition("=")
        if not separator or key in result:
            raise RuntimeError(f"invalid/duplicate expected GN argument: {token}")
        result[key] = value
    return result


def checkpoint_files(root: Path):
    for path in sorted(root.rglob("*")):
        rel = path.relative_to(root)
        if any(part in {".git", "crashpad", "Crash Reports"} for part in rel.parts):
            continue
        if path.name == ".siso_lock" or (path.name.startswith("siso.") and ".INFO" in path.name) or path.name.startswith(("siso.WARNING", "siso.ERROR", "siso_output")):
            continue
        yield path


def create(args: argparse.Namespace) -> None:
    output = args.output.resolve()
    destination = args.destination.resolve()
    if not output.is_dir():
        raise RuntimeError(f"missing output directory: {output}")
    destination.mkdir(parents=True, exist_ok=True)
    missing = [name for name in REQUIRED if not (output / name).exists()]
    if missing:
        raise RuntimeError("Siso checkpoint metadata is incomplete: " + ", ".join(missing))
    if parsed_gn_args((output / "args.gn").read_text()) != expected_gn_args(args.gn_args):
        raise RuntimeError("output args.gn does not match the declared build arguments")
    raw_size = tree_bytes(output)
    if raw_size > MAX_OUTPUT_BYTES:
        raise RuntimeError(f"output is {raw_size} bytes, above {MAX_OUTPUT_BYTES} byte checkpoint cap")
    free = shutil.disk_usage(destination).free
    if free < min(MAX_ARCHIVE_BYTES, raw_size) + 512 * 1024**2:
        raise RuntimeError("insufficient free disk for bounded checkpoint archive")
    archive = destination / f"chromium-checkpoint-{args.platform}.tar.gz"
    with tarfile.open(archive, "w:gz", compresslevel=1) as tar:
        for path in checkpoint_files(output):
            tar.add(path, arcname=path.relative_to(output), recursive=False)
            if archive.stat().st_size > MAX_ARCHIVE_BYTES:
                archive.unlink(missing_ok=True)
                raise RuntimeError("compressed checkpoint exceeded 8 GiB cap")
    manifest = {
        "version": VERSION,
        "state": "in_progress",
        "platform": args.platform,
        "run_id": os.environ.get("GITHUB_RUN_ID", "local"),
        "run_attempt": os.environ.get("GITHUB_RUN_ATTEMPT", "0"),
        "outer_head": run("git", "rev-parse", "HEAD", cwd=Path(os.environ["GITHUB_WORKSPACE"])),
        "runner_image": os.environ.get("ImageVersion", "unknown (audit only)"),
        "identity": identity(args.source.resolve(), output, args.gn_args, args.platform),
        "archive": archive.name,
        "archive_sha256": sha256_file(archive),
        "archive_bytes": archive.stat().st_size,
        "output_bytes": raw_size,
    }
    (destination / "checkpoint-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"Created in-progress checkpoint: {raw_size} output bytes, {archive.stat().st_size} compressed bytes")


def safe_member(root: Path, member: tarfile.TarInfo) -> Path:
    name = PurePosixPath(member.name)
    if name.is_absolute() or ".." in name.parts or not name.parts:
        raise RuntimeError(f"unsafe archive path: {member.name}")
    target = root.joinpath(*name.parts)
    if not target.resolve(strict=False).is_relative_to(root.resolve()):
        raise RuntimeError(f"archive path escapes output: {member.name}")
    if not (member.isfile() or member.isdir() or member.issym() or member.islnk()):
        raise RuntimeError(f"unsupported archive entry: {member.name}")
    if member.issym():
        link = PurePosixPath(posixpath.normpath(str(PurePosixPath(member.name).parent / member.linkname)))
        if link.is_absolute() or link.parts and link.parts[0] == "..":
            raise RuntimeError(f"unsafe symlink: {member.name}")
    if member.islnk():
        link = PurePosixPath(member.linkname)
        if link.is_absolute() or ".." in link.parts:
            raise RuntimeError(f"unsafe hardlink: {member.name}")
    return target


def restore(args: argparse.Namespace) -> None:
    source, output = args.source.resolve(), args.output.resolve()
    checkpoint = args.checkpoint.resolve()
    manifest_path = checkpoint / "checkpoint-manifest.json"
    manifest = json.loads(manifest_path.read_text())
    if manifest.get("version") != VERSION or manifest.get("state") != "in_progress" or manifest.get("platform") != args.platform:
        raise RuntimeError("checkpoint state/version/platform is not resumable")
    expected_run = os.environ.get("CLOUD_CHROME_EXPECTED_CHECKPOINT_RUN_ID")
    if expected_run and str(manifest.get("run_id")) != expected_run:
        raise RuntimeError("checkpoint manifest run ID does not match the verified artifact run")
    expected_outer = os.environ.get("CLOUD_CHROME_EXPECTED_CHECKPOINT_OUTER_HEAD")
    if expected_outer and manifest.get("outer_head") != expected_outer:
        raise RuntimeError("checkpoint manifest outer revision does not match the verified workflow run")
    expected = identity(source, output, args.gn_args, args.platform)
    # The first hosted checkpoints used the same compiler recipe and archived
    # GN's generated Xcode links. Only the archive reader changed for this format.
    reader = "infra/ci/chromium-build-checkpoint.py"
    previous_reader = "4715f1bccd5ed1788c87ef142d73a92f15d65da3371f22a1f05de69aae4dc7cf"
    archived_recipes = manifest.get("identity", {}).get("build_recipe_sha256", {})
    if archived_recipes.get(reader) == previous_reader:
        expected["build_recipe_sha256"][reader] = previous_reader
    if manifest.get("identity") != expected:
        raise RuntimeError("checkpoint build identity differs from current source, recipe, GN args, or toolchain")
    archive_name = manifest.get("archive")
    if not isinstance(archive_name, str) or Path(archive_name).name != archive_name or not archive_name.endswith(".tar.gz"):
        raise RuntimeError("checkpoint manifest contains an unsafe archive filename")
    if not isinstance(manifest.get("archive_bytes"), int) or not isinstance(manifest.get("output_bytes"), int):
        raise RuntimeError("checkpoint manifest has invalid size fields")
    archive = checkpoint / archive_name
    if archive.stat().st_size != manifest["archive_bytes"] or sha256_file(archive) != manifest["archive_sha256"]:
        raise RuntimeError("checkpoint archive size or SHA-256 does not match manifest")
    if archive.stat().st_size > MAX_ARCHIVE_BYTES or manifest.get("output_bytes", MAX_OUTPUT_BYTES + 1) > MAX_OUTPUT_BYTES:
        raise RuntimeError("checkpoint exceeds configured size bound")
    if output.exists():
        raise RuntimeError(f"refusing to overlay existing output directory: {output}")
    output.parent.mkdir(parents=True, exist_ok=True)
    if shutil.disk_usage(output.parent).free < manifest["output_bytes"] + 1024**3:
        raise RuntimeError("insufficient free disk to restore checkpoint safely")
    staging = Path(tempfile.mkdtemp(prefix=f".{output.name}.restore-", dir=output.parent))
    try:
        with tarfile.open(archive, "r:gz") as tar:
            members = tar.getmembers()
            if sum(member.size for member in members if member.isfile()) > MAX_OUTPUT_BYTES:
                raise RuntimeError("archive expands beyond configured size bound")
            by_name = {}
            for index, member in enumerate(members):
                if member.name in by_name:
                    raise RuntimeError(f"duplicate archive path: {member.name}")
                by_name[member.name] = (index, member)
            links = {PurePosixPath(member.name) for member in members if member.issym() or member.islnk()}
            extractable = []
            for member in members:
                member_path = PurePosixPath(member.name)
                if any(parent in links for parent in member_path.parents):
                    raise RuntimeError(f"archive descends through a symlink: {member.name}")
                # mac_sdk.gni runs sdk_info.py during the next gn gen. Let it
                # recreate these links from the selected local Xcode installation.
                if (args.platform == "macos" and member.issym() and
                        member_path.parent == PurePosixPath("sdk/xcode_links")):
                    continue
                safe_member(staging, member)
                extractable.append(member)
                if member.islnk():
                    link_name = str(PurePosixPath(member.linkname))
                    linked = by_name.get(link_name)
                    if linked is None or not (linked[1].isfile() or linked[1].islnk()) or linked[0] >= by_name[member.name][0]:
                        raise RuntimeError(f"unsafe or forward hardlink target: {member.name}")
            for member in extractable:
                tar.extract(member, staging, set_attrs=True, numeric_owner=False)
        missing = [name for name in REQUIRED if not (staging / name).exists()]
        if missing:
            raise RuntimeError("restored Siso metadata incomplete: " + ", ".join(missing))
        if parsed_gn_args((staging / "args.gn").read_text()) != expected_gn_args(args.gn_args):
            raise RuntimeError("restored args.gn differs from the declared build arguments")
        staging.rename(output)
    except Exception:
        shutil.rmtree(staging, ignore_errors=True)
        raise
    print(f"Restored validated {args.platform} in-progress checkpoint to {output}")


def retime(args: argparse.Namespace) -> None:
    source, output = args.source.resolve(), args.output.resolve()
    siso = source / "third_party/siso/cipd/siso"
    exported = subprocess.check_output([str(siso), "fs", "export", "-C", str(output)], cwd=source)
    state = json.loads(exported)
    restored = matched = skipped = missing = 0
    for entry in state.get("entries", []):
        name = entry.get("name")
        digest = entry.get("digest", {})
        mod_time = entry.get("id", {}).get("mod_time")
        if not isinstance(name, str) or not isinstance(mod_time, int):
            skipped += 1
            continue
        path = Path(name)
        if not path.is_absolute():
            skipped += 1
            continue
        # Siso can record host SDK inputs. Only normalize files inside this checkout.
        if not path.resolve().is_relative_to(source):
            skipped += 1
            continue
        if not (path.exists() or path.is_symlink()):
            missing += 1
            continue
        try:
            stat = path.stat()
        except OSError:
            skipped += 1
            continue
        if stat.st_mtime_ns == mod_time:
            matched += 1
            skipped += 1
            continue
        expected_hash = digest.get("hash")
        expected_size = digest.get("size_bytes")
        if not isinstance(expected_hash, str) or not isinstance(expected_size, int) or stat.st_size != expected_size:
            skipped += 1
            continue
        if sha256_file(path) != expected_hash:
            skipped += 1
            continue
        try:
            os.utime(path, ns=(stat.st_atime_ns, mod_time))
        except PermissionError:
            skipped += 1
            continue
        restored += 1
        matched += 1
    if not matched:
        raise RuntimeError("Siso exported no matching file timestamps; refusing to continue")
    print(f"Siso state matches {matched} files; restored {restored} timestamps; skipped={skipped}, missing={missing}")


def main() -> None:
    parser = argparse.ArgumentParser()
    sub = parser.add_subparsers(dest="command", required=True)
    for name in ("create", "restore", "retime"):
        cmd = sub.add_parser(name)
        cmd.add_argument("--source", type=Path, required=True)
        cmd.add_argument("--output", type=Path, required=True)
        if name != "retime":
            cmd.add_argument("--platform", choices=("linux", "macos"), required=True)
            cmd.add_argument("--gn-args", required=True)
        if name == "create":
            cmd.add_argument("--destination", type=Path, required=True)
        elif name == "restore":
            cmd.add_argument("--checkpoint", type=Path, required=True)
        cmd.set_defaults(func={"create": create, "restore": restore, "retime": retime}[name])
    args = parser.parse_args()
    args.func(args)


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(f"checkpoint error: {exc}", file=sys.stderr)
        sys.exit(1)
