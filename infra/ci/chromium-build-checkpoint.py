#!/usr/bin/env python3
"""Create and restore bounded, provenance-bound Chromium Siso build checkpoints."""

from __future__ import annotations

import argparse
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import posixpath
import re
import shutil
import shlex
from stat import S_ISREG
import subprocess
import sys
import tarfile
import tempfile

VERSION = 1
MAX_ARCHIVE_BYTES = 8 * 1024**3
MAX_OUTPUT_BYTES = 50 * 1024**3
REQUIRED = ("build.ninja", "args.gn", ".ninja_log", ".siso_config", ".siso_deps", ".siso_filegroups", ".siso_fs_state")
SAFE_MISSING_GENERATOR_INPUTS = (
    "build/write_buildflag_header.py",
    "base/allocator/partition_allocator/src/partition_alloc/write_buildflag_header.py",
)
# The project's source changes: the chromium/ folder, identified by one fingerprint (paths, modes,
# contents, order), and applied with the tool below. A checkpoint made at a commit that has no such
# folder (the single patch scheme) can never match: its manifest has no layout_fingerprint.
LAYOUT = "chromium"
# The tool of the checkout this script runs from, which is the workflow checkout.
LAYOUT_TOOL = Path(__file__).resolve().parents[2] / "scripts" / "chromium" / "source-layout.py"
CHECKPOINT_READER = "infra/ci/chromium-build-checkpoint.py"
GN_ARGS_READER = "infra/ci/gn-args.py"
SIDEBAR_VERIFIER = "scripts/verify-sidebar-results.py"
KNOWN_OLD_READER_DIGESTS = {
    "c9f5039e7beb6d6365f440d7872cedde8cac187dee07070c47485352fc7859ff",
    "8614222792fae794f82b4e303dac736384621a5c79504889e15d842230dc72cd",
    "d32088fcaa8462611712ea80a0223d391dfb4bb0f6d360057dd72ae2302520b3",
    "fc8188eda1abd35cb0c856c88943643be89c6b3c5baeaf179c67fddc8a1b3993",
    "f5229f251e058ed4297d5e343e014bf67a54f06fc6c61b27b20866ad2939b609",
    "0f8d0942741bb16a4b686ffbb6c5157938ec2ffc3a2b25c55a9052cbcebcfed4",
    "4715f1bccd5ed1788c87ef142d73a92f15d65da3371f22a1f05de69aae4dc7cf",
    "34a9980c722044eab06cbbca2e5d1a56ba040b50f4a9ae064d6dc87645bec2af",
}
# This exact post-link test-script change adds the ordinary-tab close case.
# It changes neither compiler inputs nor the artifacts stored in a checkpoint.
MAC_MOVE_TEST_RECIPE = ("62b43484f4cc0d05f593c0b17c5369980c4e2d368119a2366f0baa0a165a15f4",
                        "3fcd734f2ca4b9b782c492c7e44a98e4ca194eb02acfae2f64197a44803c12bc")
# This exact post-build smoke-test dependency addition fixes PNG decoding on
# current Python. It runs after the compiler build and does not change outputs.
MACOS_SMOKE_PYTHONPATH_RECIPE = (
    "42725133711a4019b6422bf4fcd0530bd6ba0803eb3fb057c5ccb2d37abd3957",
    "b238232b0e5946be8eec7035d150bda2931dbe5e7228d44e57fc6cedfcf1a79f",
)
# Both earlier verifier revisions used status alone and accepted skipped tests.
SIDEBAR_SKIP_CHECK_TRANSITIONS = {
    ("d58175af81e68c173da803e94177fb010383c7432bad504b085c318af69ff33a",
     "f608018d4bd1ec0a69ddb975035b89fe3fc3a66ccb60c04bacecacbb59edab12"),
    ("355f33940b51e1f22a93134eff48f0d87ac532678733f8732374dd904c8f2fe1",
     "f608018d4bd1ec0a69ddb975035b89fe3fc3a66ccb60c04bacecacbb59edab12"),
}
SIDEBAR_CASE_ADDITION = b'    "CrossSpaceDropRequestsUrlReopenWithoutAdoptingTab",\n'
SIDEBAR_CASE_ANCHOR = b'    "SidebarCreatesAndReopensPersistentLocalSpace",\n'


def run(*args: str, cwd: Path | None = None, env: dict[str, str] | None = None) -> str:
    return subprocess.check_output(args, cwd=cwd, env=env, text=True, stderr=subprocess.STDOUT).strip()


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def source_fingerprint(source: Path) -> tuple[str, str]:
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
    return hashlib.sha256(applied_diff.encode()).hexdigest(), untracked_hash.hexdigest()


def recipe_files(platform: str) -> list[str]:
    """The files (relative to the outer checkout) that make up the build recipe of a platform.

    Save and restore must bind to precisely the same recipe on each platform. The platform's GN
    arguments file and its reader are part of it: changing a build argument (DCHECKs, codecs, ...)
    makes every older checkpoint of that platform unusable."""
    recipe = ["infra/ci/chromium-build-checkpoint.py", "infra/ci/run-with-checkpoint-budget.py",
              GN_ARGS_READER, f"infra/ci/gn-args/{platform}.gn"]
    if platform == "macos":
        recipe.extend([".github/workflows/macos-fork-build.yml", "infra/ci/build-macos-fork.sh",
                       "infra/ci/verify-macos-fork.sh", "scripts/verify-sidebar-results.py"])
    else:
        recipe.extend(["infra/ci/build-linux-fork.sh", "infra/worker-image/stage-fork-browser.py"])
    return recipe


def identity(
    source: Path,
    output: Path,
    gn_args: str,
    platform: str,
    *,
    outer_head: str = "HEAD",
    layout_fingerprint_value: str | None = None,
) -> dict:
    outer = Path(os.environ["GITHUB_WORKSPACE"])
    fork = run("git", "rev-parse", "HEAD", cwd=source)
    pinned_fork = run("git", "rev-parse", f"{outer_head}:deps/chromium", cwd=outer)
    if fork != pinned_fork:
        raise RuntimeError(f"checked-out fork {fork} does not match outer gitlink {pinned_fork}")
    applied_diff_sha256, untracked_source_sha256 = source_fingerprint(source)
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
        # Only major.minor: runner images update the patch release of the host Python between two
        # resume runs, and that interpreter only runs this script, it never touches the build outputs.
        "python": "Python %d.%d" % sys.version_info[:2],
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
    recipe = recipe_files(platform)
    recipe_hashes = {name: sha256_file(outer / name) for name in recipe}
    return {
        "fork_head": fork,
        "outer_gitlink": pinned_fork,
        "source_root": str(source.resolve()),
        "output_root": str(output.resolve()),
        "layout_fingerprint": layout_fingerprint_value or layout_fingerprint(outer),
        "applied_source_diff_sha256": applied_diff_sha256,
        "untracked_source_sha256": untracked_source_sha256,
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


def layout_tool(outer: Path, *args: str, env: dict[str, str] | None = None) -> str:
    """Run the layout tool of the current outer checkout."""
    return run(sys.executable, str(LAYOUT_TOOL), *args, cwd=outer, env=env).splitlines()[-1]


def layout_fingerprint(outer: Path, revision: str | None = None) -> str:
    """Fingerprint of chromium/ in the working tree, or as committed at revision (no checkout needed)."""
    try:
        if revision is None:
            return layout_tool(outer, "fingerprint", "--layout", str(outer / LAYOUT))
        return layout_tool(outer, "fingerprint", "--layout", str(outer / LAYOUT), "--rev", revision)
    except subprocess.CalledProcessError as failure:
        raise RuntimeError(f"cannot fingerprint {LAYOUT}/ at {revision or 'the working tree'} (a revision from "
                           f"the single-patch scheme has no such folder, so its checkpoints never match): "
                           f"{(failure.output or '').strip()[-300:]}") from failure


def committed_layout(outer: Path, revision: str, destination: Path) -> Path:
    """Export chromium/ as committed at revision into destination; returns the folder."""
    destination.mkdir(parents=True)
    with subprocess.Popen(["git", "archive", "--format=tar", revision, LAYOUT], cwd=outer,
                          stdout=subprocess.PIPE) as archive:
        with tarfile.open(fileobj=archive.stdout, mode="r|") as tar:
            for member in tar:
                target = PurePosixPath(member.name)
                if target.is_absolute() or ".." in target.parts or target.parts[:1] != (LAYOUT,):
                    raise RuntimeError(f"unsafe entry in {LAYOUT} at {revision}: {member.name}")
                path = destination / member.name
                if member.isdir():
                    path.mkdir(parents=True, exist_ok=True)
                elif member.isfile():
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_bytes(tar.extractfile(member).read())
                    path.chmod(0o755 if member.mode & 0o100 else 0o644)
                else:
                    raise RuntimeError(f"unexpected entry in {LAYOUT} at {revision}: {member.name}")
    if archive.returncode != 0:
        raise RuntimeError(f"cannot read {LAYOUT}/ at {revision}: the revision has no source layout folder")
    return destination / LAYOUT


def committed_bytes(outer: Path, revision: str, relative: str) -> bytes:
    return subprocess.check_output(["git", "show", f"{revision}:{relative}"], cwd=outer)


def patch_delta(source: Path, old_layout: Path, current_layout: Path, scratch: Path) -> tuple[bytes, str, str, dict[str, str]]:
    """Compute the old-layout to current-layout delta using private object storage.

    The layout tool builds both trees on the checked-out base in a private object directory
    (read access to the fork's own objects through alternates), never touching the fork's index.
    """
    objects = Path(run("git", "rev-parse", "--git-path", "objects", cwd=source))
    if not objects.is_absolute():
        objects = source / objects
    private_objects = scratch / "objects"
    private_objects.mkdir()
    env_base = dict(os.environ)
    env_base.pop("GIT_INDEX_FILE", None)
    env_base["GIT_OBJECT_DIRECTORY"] = str(private_objects)
    env_base["GIT_ALTERNATE_OBJECT_DIRECTORIES"] = str(objects.resolve())
    tool = LAYOUT_TOOL
    # The layout tool compares --base with the layout's own base record, so it must get the commit, not "HEAD".
    base_commit = run("git", "rev-parse", "--verify", "HEAD^{commit}", cwd=source)
    trees = []
    for layout in (old_layout, current_layout):
        trees.append(run(sys.executable, str(tool), "--layout", str(layout), "--fork", str(source), "--base", base_commit,
                         "--object-dir", str(private_objects), "tree", cwd=source).splitlines()[-1])
    delta = subprocess.check_output(["git", "diff", "--binary", *trees], cwd=source, env=env_base)
    return delta, trees[0], trees[1], env_base


def tree_change_paths(source: Path, base: str, revision: str, *git_args: str,
                      env: dict[str, str] | None = None) -> set[bytes]:
    raw = subprocess.check_output(
        ["git", "diff", "--name-only", "-z", *git_args, base, revision], cwd=source, env=env
    )
    return {path for path in raw.split(b"\0") if path}


def apply_delta(source: Path, delta: bytes, reverse: bool = False) -> None:
    if delta:
        command = ["git", "apply"] + (["--reverse"] if reverse else []) + ["--binary"]
        subprocess.run(command, cwd=source, input=delta, check=True)
    subprocess.run(["git", "diff", "--check"], cwd=source, check=True)


def snapshot_source_paths(source: Path, paths: set[bytes]) -> dict[bytes, tuple[str, bytes, int] | None]:
    snapshot = {}
    for raw_path in paths:
        path = source / os.fsdecode(raw_path)
        if path.is_symlink():
            snapshot[raw_path] = ("symlink", os.readlink(path).encode(), 0)
        elif path.is_file():
            snapshot[raw_path] = ("file", path.read_bytes(), path.stat().st_mode & 0o777)
        elif path.exists():
            raise RuntimeError(f"patch delta unexpectedly touches a directory: {path}")
        else:
            snapshot[raw_path] = None
    return snapshot


def restore_source_paths(source: Path, snapshot: dict[bytes, tuple[str, bytes, int] | None]) -> None:
    """Recover the exact starting state of patch-touched paths after an apply failure."""
    for raw_path, state in snapshot.items():
        path = source / os.fsdecode(raw_path)
        if path.is_dir() and not path.is_symlink():
            raise RuntimeError(f"cannot restore patch path over a directory: {path}")
        if path.exists() or path.is_symlink():
            path.unlink()
        if state is None:
            continue
        kind, data, mode = state
        path.parent.mkdir(parents=True, exist_ok=True)
        if kind == "symlink":
            path.symlink_to(os.fsdecode(data))
        else:
            path.write_bytes(data)
            path.chmod(mode)


@contextmanager
def checkpoint_source(source: Path, outer: Path, old_head: str,
                       current_head: str, scratch: Path):
    """Temporarily put source at the checkpoint source layout; always restore the current one."""
    old_gitlink = run("git", "rev-parse", f"{old_head}:deps/chromium", cwd=outer)
    current_gitlink = run("git", "rev-parse", f"{current_head}:deps/chromium", cwd=outer)
    if old_gitlink != current_gitlink or run("git", "rev-parse", "HEAD", cwd=source) != current_gitlink:
        raise RuntimeError("source transition requires the same pinned Chromium gitlink")
    old_fingerprint = layout_fingerprint(outer, old_head)
    current_fingerprint = layout_fingerprint(outer, current_head)
    if layout_fingerprint(outer) != current_fingerprint:
        raise RuntimeError("current source layout is not the committed main revision's layout")
    if old_fingerprint == current_fingerprint:
        raise RuntimeError("checkpoint source layout is already identical to current main")
    old_layout = committed_layout(outer, old_head, scratch / "old-layout")
    current_layout = committed_layout(outer, current_head, scratch / "current-layout")
    delta, old_tree, current_tree, env = patch_delta(source, old_layout, current_layout, scratch)
    affected_paths = tree_change_paths(source, old_tree, current_tree, env=env)
    starting_fingerprint = source_fingerprint(source)
    source_paths = snapshot_source_paths(source, affected_paths)
    try:
        apply_delta(source, delta, reverse=True)
    except Exception as failure:
        restore_source_paths(source, source_paths)
        if source_fingerprint(source) != starting_fingerprint:
            raise RuntimeError("could not restore source fingerprint after failed reverse delta") from failure
        raise RuntimeError("source recovered after reverse delta failure; checkpoint was not restored") from failure
    try:
        yield old_fingerprint
    finally:
        try:
            apply_delta(source, delta)
            if source_fingerprint(source) != starting_fingerprint:
                raise RuntimeError("source fingerprint differs after delta reapplication")
        except Exception as failure:
            try:
                restore_source_paths(source, source_paths)
                if source_fingerprint(source) != starting_fingerprint:
                    raise RuntimeError("reconstructed source fingerprint differs from its starting value")
            except Exception as recovery_failure:
                raise RuntimeError("failed to restore current source; checkpoint output will not be published") from recovery_failure
            raise RuntimeError("current source was reconstructed after delta failure; checkpoint output will not be published") from failure


def compatible_transition_identity(
    expected: dict,
    manifest_identity: dict,
    *,
    outer: Path,
    old_head: str,
    current_head: str,
) -> dict:
    """Allow known checkpoint readers and exact post-build test additions."""
    result = json.loads(json.dumps(expected))
    old_recipes = manifest_identity.get("build_recipe_sha256", {})
    current_recipes = result.get("build_recipe_sha256", {})
    if set(old_recipes) != set(current_recipes):
        raise RuntimeError("checkpoint build recipe file set changed")
    current_committed = run("git", "rev-parse", "HEAD", cwd=outer)
    if current_committed != current_head:
        raise RuntimeError("current recipe checkout differs from the committed revision")
    for relative, old_digest in old_recipes.items():
        old_bytes = committed_bytes(outer, old_head, relative)
        current_bytes = committed_bytes(outer, current_head, relative)
        if hashlib.sha256(old_bytes).hexdigest() != old_digest:
            raise RuntimeError(f"checkpoint recipe digest is not from its declared revision: {relative}")
        if (outer / relative).read_bytes() != current_bytes:
            raise RuntimeError(f"current build recipe has uncommitted changes: {relative}")
        current_digest = hashlib.sha256(current_bytes).hexdigest()
        if current_digest == old_digest:
            result["build_recipe_sha256"][relative] = old_digest
        elif relative == CHECKPOINT_READER and old_digest in KNOWN_OLD_READER_DIGESTS:
            result["build_recipe_sha256"][relative] = old_digest
        elif (relative == "infra/ci/verify-macos-fork.sh" and
              (old_digest, current_digest) == MAC_MOVE_TEST_RECIPE):
            result["build_recipe_sha256"][relative] = old_digest
        elif (relative == "infra/ci/build-macos-fork.sh" and
              (old_digest, current_digest) == MACOS_SMOKE_PYTHONPATH_RECIPE):
            result["build_recipe_sha256"][relative] = old_digest
        elif relative == SIDEBAR_VERIFIER and (old_digest, current_digest) in SIDEBAR_SKIP_CHECK_TRANSITIONS:
            result["build_recipe_sha256"][relative] = old_digest
        elif relative == SIDEBAR_VERIFIER:
            expected_current = old_bytes.replace(SIDEBAR_CASE_ANCHOR, SIDEBAR_CASE_ANCHOR + SIDEBAR_CASE_ADDITION, 1)
            if (old_bytes.count(SIDEBAR_CASE_ANCHOR) != 1 or SIDEBAR_CASE_ADDITION in old_bytes or
                    current_bytes != expected_current):
                raise RuntimeError("sidebar verifier changed beyond the single cross-space required case")
            result["build_recipe_sha256"][relative] = old_digest
        else:
            raise RuntimeError(f"checkpoint recipe changed incompatibly: {relative}")
    return result


def checkpoint_files(root: Path):
    for path in sorted(root.rglob("*")):
        rel = path.relative_to(root)
        if ".git" in rel.parts or "Crash Reports" in rel.parts:
            continue
        if "crashpad" in rel.parts:
            # Crashpad's compiler products are inputs to the next build. Runtime
            # crash databases and reports elsewhere still stay out of the archive.
            prefix = rel.parts[:3]
            compiled = prefix == ("obj", "third_party", "crashpad") and path.suffix in {".a", ".o", ".ninja"}
            generated = prefix == ("gen", "third_party", "crashpad") and path.suffix in {".c", ".h"}
            if (compiled or generated) and path.is_file() and not path.is_symlink():
                yield path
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


def extract_checkpoint(args: argparse.Namespace, manifest: dict, archive: Path, staging: Path) -> None:
    if shutil.disk_usage(staging.parent).free < manifest["output_bytes"] + 1024**3:
        raise RuntimeError("insufficient free disk to restore checkpoint safely")
    staging.mkdir()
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
            # mac_sdk.gni regenerates these links from the selected local Xcode.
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


def differing_identity_fields(old: dict, new: dict, prefix: str = "") -> list[str]:
    """Names (never values) of the identity fields that differ, e.g. toolchain.python."""
    fields: list[str] = []
    for key in sorted(set(old) | set(new)):
        a, b = old.get(key), new.get(key)
        if a == b:
            continue
        if isinstance(a, dict) and isinstance(b, dict):
            fields.extend(differing_identity_fields(a, b, prefix + key + "."))
        else:
            fields.append(prefix + key)
    return fields


def verified_transition_heads(manifest: dict) -> tuple[Path, str, str]:
    outer = Path(os.environ["GITHUB_WORKSPACE"])
    if os.environ.get("GITHUB_REPOSITORY") != "W3DevTech/cloud-chromium" or os.environ.get("GITHUB_REF") != "refs/heads/main":
        raise RuntimeError("source transition is restricted to the canonical main workflow")
    current_head = run("git", "rev-parse", "HEAD", cwd=outer)
    if current_head != os.environ.get("GITHUB_SHA"):
        raise RuntimeError("current source checkout differs from the workflow revision")
    old_head = os.environ.get("CLOUD_CHROME_EXPECTED_CHECKPOINT_OUTER_HEAD", "")
    expected_run = os.environ.get("CLOUD_CHROME_EXPECTED_CHECKPOINT_RUN_ID", "")
    if not expected_run.isdigit() or len(old_head) != 40:
        raise RuntimeError("source transition requires verified checkpoint run and head values")
    if str(manifest.get("run_id")) != expected_run or manifest.get("outer_head") != old_head:
        raise RuntimeError("checkpoint manifest differs from the verified main run")
    try:
        run("git", "cat-file", "-e", f"{old_head}^{{commit}}", cwd=outer)
    except subprocess.CalledProcessError:
        run("git", "fetch", "--no-tags", "--depth=1", "origin", old_head, cwd=outer)
    return outer, old_head, current_head


APPLE_LINKER = Path("build/toolchain/apple/linker_driver.py")


def apple_linker_digest(source: Path) -> str | None:
    path = source / APPLE_LINKER
    if path.resolve() != path or not path.is_file():
        return None
    return sha256_file(path)


def restore_apple_linker_version(source: Path, staged_output: Path, old_digest: str | None) -> None:
    # Apple's GN toolchain embeds the driver's integer mtime in the link command.
    # Recover it before GN runs, and only for identical old and current driver bytes.
    graph = staged_output / "toolchain.ninja"
    if (not old_digest or apple_linker_digest(source) != old_digest or
            not graph.is_file() or graph.is_symlink()):
        return
    version_rule = re.compile(rb"^  command = TOOL_VERSION=([0-9]{1,10}) "
                              rb"\.\./\.\./build/toolchain/apple/linker_driver\.py ")
    versions = set()
    with graph.open("rb") as lines:
        for line in lines:
            match = version_rule.match(line)
            if match:
                versions.add(int(match.group(1)))
    if len(versions) != 1:
        return
    version_ns = versions.pop() * 1_000_000_000
    driver = source / APPLE_LINKER
    stat = driver.stat()
    if stat.st_mtime_ns // 1_000_000_000 > version_ns // 1_000_000_000:
        os.utime(driver, ns=(stat.st_atime_ns, version_ns))
        print("Restored the verified Apple linker driver version before GN generation")


def restore(args: argparse.Namespace) -> None:
    source, output = args.source.resolve(), args.output.resolve()
    outer = Path(os.environ["GITHUB_WORKSPACE"])
    checkpoint = args.checkpoint.resolve()
    manifest = json.loads((checkpoint / "checkpoint-manifest.json").read_text())
    if manifest.get("version") != VERSION or manifest.get("state") != "in_progress" or manifest.get("platform") != args.platform:
        raise RuntimeError("checkpoint state/version/platform is not resumable")
    expected_run = os.environ.get("CLOUD_CHROME_EXPECTED_CHECKPOINT_RUN_ID")
    if expected_run and str(manifest.get("run_id")) != expected_run:
        raise RuntimeError("checkpoint manifest run ID does not match the verified artifact run")
    expected_outer = os.environ.get("CLOUD_CHROME_EXPECTED_CHECKPOINT_OUTER_HEAD")
    if expected_outer and manifest.get("outer_head") != expected_outer:
        raise RuntimeError("checkpoint manifest outer revision does not match the verified workflow run")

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
    if output.exists() or output.is_symlink():
        raise RuntimeError(f"refusing to overlay existing output directory: {output}")

    expected = identity(source, output, args.gn_args, args.platform)
    old_linker = apple_linker_digest(source) if args.platform == "macos" else None
    current_layout_digest = expected["layout_fingerprint"]
    checkpoint_identity = manifest.get("identity")
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=f".{output.name}.restore-", dir=output.parent) as scratch:
        if checkpoint_identity != expected:
            if not isinstance(checkpoint_identity, dict):
                raise RuntimeError("checkpoint is missing its build identity")
            outer, old_head, current_head = verified_transition_heads(manifest)
            if checkpoint_identity.get("layout_fingerprint") != expected["layout_fingerprint"]:
                with checkpoint_source(source, outer, old_head, current_head, Path(scratch)) as old_fingerprint:
                    if args.platform == "macos":
                        old_linker = apple_linker_digest(source)
                    expected = identity(source, output, args.gn_args, args.platform,
                                        outer_head=old_head, layout_fingerprint_value=old_fingerprint)
            expected = compatible_transition_identity(
                expected, checkpoint_identity, outer=outer, old_head=old_head, current_head=current_head)
            if checkpoint_identity != expected:
                raise RuntimeError(
                    "checkpoint differs from the verified source or build recipe (differing fields: "
                    + (", ".join(differing_identity_fields(checkpoint_identity, expected)) or "none found") + ")")

        staged_output = Path(scratch) / "output"
        extract_checkpoint(args, manifest, archive, staged_output)
        if output.exists() or output.is_symlink():
            raise RuntimeError(f"refusing to publish over existing output directory: {output}")
        if args.platform == "macos":
            restore_apple_linker_version(source, staged_output, old_linker)
        staged_output.rename(output)
    if checkpoint_identity["layout_fingerprint"] != current_layout_digest:
        print(f"Validated checkpoint source layout {checkpoint_identity['layout_fingerprint']} "
              f"and restored the checkout at layout {current_layout_digest}")
    print(f"Restored validated {args.platform} in-progress checkpoint to {output}")


def ninja_outputs_for_input(build_ninja: Path, output: Path, source_input: Path) -> list[Path]:
    """Find outputs consuming a source input in the active Ninja graph."""
    def scan_file(ninja_file: Path) -> tuple[list[Path], list[Path]]:
        outputs: list[Path] = []
        included_files: list[Path] = []
        if not ninja_file.is_file():
            return outputs, included_files
        lines = ninja_file.read_text(errors="replace").splitlines()
        index = 0
        while index < len(lines):
            line = lines[index]
            index += 1
            if line.startswith(("subninja ", "include ")):
                include_name = line.split(maxsplit=1)[1].split(" #", maxsplit=1)[0].strip()
                included = Path(os.path.abspath(output / include_name))
                if included.is_relative_to(output):
                    included_files.append(included)
                continue
            if not line.startswith("build "):
                continue
            statement = line
            while statement.endswith("$") and index < len(lines):
                statement = statement[:-1] + lines[index]
                index += 1
            if source_input.name not in statement:
                continue
            target, separator, rule_and_inputs = statement.partition(":")
            if not separator:
                continue
            tokens = rule_and_inputs.split()
            if len(tokens) < 2:
                continue
            input_paths = [token for token in tokens[1:] if token not in {"|", "||", "|@"}]
            if not any(Path(os.path.abspath(output / token)) == source_input for token in input_paths):
                continue
            for token in target.removeprefix("build ").split():
                candidate = Path(os.path.abspath(output / token))
                if candidate.is_relative_to(output) and candidate.is_file():
                    outputs.append(candidate)
        return outputs, included_files

    root = Path(os.path.abspath(build_ninja))
    direct_outputs, direct_includes = scan_file(root)
    visited = {root}
    outputs = list(direct_outputs)
    remaining: list[Path] = []
    # GN places buildflag-header actions in the output's top-level toolchain.ninja.
    # Check every direct subninja first; on a hit, avoid parsing thousands of
    # unrelated target ninjas. If the graph differs, fall back to full traversal.
    for included in direct_includes:
        if included in visited or not included.is_relative_to(output):
            continue
        visited.add(included)
        included_outputs, children = scan_file(included)
        outputs.extend(included_outputs)
        if included_outputs:
            return outputs
        remaining.extend(children)

    while remaining:
        ninja_file = remaining.pop()
        ninja_file = Path(os.path.abspath(ninja_file))
        if ninja_file in visited or not ninja_file.is_relative_to(output):
            continue
        visited.add(ninja_file)
        included_outputs, children = scan_file(ninja_file)
        outputs.extend(included_outputs)
        remaining.extend(children)
    return outputs


def retime_missing_generator_inputs(
    source: Path,
    output: Path,
    state: dict,
    old_tree: str,
    current_tree: str,
    changed_paths: set[bytes],
    git_env: dict[str, str],
) -> tuple[int, int]:
    """Normalize only explicitly allowlisted inputs absent from the trusted Siso digest state."""
    missing_digests = set(state.get("missing_digests", []))
    entries = {
        entry.get("name") for entry in state.get("entries", [])
        if isinstance(entry, dict) and isinstance(entry.get("name"), str)
    }
    restored = skipped = 0
    for relative in SAFE_MISSING_GENERATOR_INPUTS:
        candidate_path = source / relative
        path = candidate_path.resolve(strict=False)
        if str(path) not in missing_digests or str(path) in entries:
            continue
        if candidate_path.is_symlink() or not path.is_file() or not path.is_relative_to(source):
            skipped += 1
            continue
        relative_bytes = os.fsencode(relative)
        try:
            old_blob = run("git", "rev-parse", f"{old_tree}:{relative}", cwd=source, env=git_env)
            current_blob = run("git", "rev-parse", f"{current_tree}:{relative}", cwd=source, env=git_env)
            actual_blob = run("git", "hash-object", "--", relative, cwd=source)
        except subprocess.CalledProcessError:
            skipped += 1
            continue
        if relative_bytes in changed_paths or old_blob != current_blob or current_blob != actual_blob:
            skipped += 1
            continue

        generated_outputs = ninja_outputs_for_input(output / "build.ninja", output, path)
        output_times = [candidate.stat().st_mtime_ns for candidate in generated_outputs]
        if not output_times:
            skipped += 1
            continue
        # The generator content is identical in both authenticated source trees.
        # Set it just before the oldest extant output from that generator, so
        # restored outputs remain current without assigning a broad checkout time.
        safe_mtime_ns = min(output_times) - 1
        try:
            stat = path.stat()
            if safe_mtime_ns < 0 or stat.st_mtime_ns <= safe_mtime_ns:
                skipped += 1
                continue
            os.utime(path, ns=(stat.st_atime_ns, safe_mtime_ns))
        except OSError:
            skipped += 1
            continue
        restored += 1
    return restored, skipped


def checkpoint_matches_current_source(source: Path, checkpoint_value: str | None) -> bool:
    """True when the checkpoint was made from this very fork commit and this very source layout.

    Then a file the build only read from the checkout holds the bytes it held when the saved
    objects were made: the fork commit pins the tree and the tools downloaded for it, and the
    layout fingerprint pins our own changes. A transition between two layouts never qualifies."""
    if not checkpoint_value:
        return False
    manifest = json.loads((Path(checkpoint_value).resolve() / "checkpoint-manifest.json").read_text())
    recorded_identity = manifest.get("identity", {})
    if manifest.get("version") != VERSION or manifest.get("state") != "in_progress":
        return False
    if run("git", "rev-parse", "HEAD", cwd=source) != recorded_identity.get("fork_head"):
        return False
    outer, old_head, current_head = verified_transition_heads(manifest)
    recorded = recorded_identity.get("layout_fingerprint")
    return bool(recorded) and (recorded == layout_fingerprint(outer, old_head)
                               == layout_fingerprint(outer, current_head) == layout_fingerprint(outer))


def retime_unhashed_inputs(source: Path, output: Path, entries: list) -> tuple[int, int]:
    """Give the files Siso only looked at back the times it recorded for them.

    Siso records a content hash only for files it needed one for. The rest (generator scripts,
    warning lists, downloaded tools) are known by size and time alone, so a fresh checkout makes
    every object built from them look out of date, even though nothing changed. Only call this
    after checkpoint_matches_current_source. A file is moved only to an OLDER time, only when it
    is a regular file of the recorded size, and never inside the build output."""
    restored = skipped = 0
    for entry in entries:
        if not isinstance(entry, dict) or "digest" in entry or "cmd_hash" in entry or entry.get("kind") != 1:
            continue
        name = entry.get("name")
        mod_time = entry.get("id", {}).get("mod_time")
        # Siso omits zero-valued protobuf fields when exporting its JSON state.
        size = entry.get("size", 0)
        if not isinstance(name, str) or not isinstance(mod_time, int) or not isinstance(size, int):
            skipped += 1
            continue
        path = Path(name)
        if not path.is_absolute():
            skipped += 1
            continue
        try:
            located = path.parent.resolve() / path.name
            if not located.is_relative_to(source) or located.is_relative_to(output):
                skipped += 1
                continue
            info = os.lstat(located)
        except OSError:
            skipped += 1
            continue
        if not S_ISREG(info.st_mode) or info.st_size != size:
            skipped += 1
            continue
        if info.st_mtime_ns <= mod_time:
            continue
        try:
            os.utime(located, ns=(info.st_atime_ns, mod_time))
        except OSError:
            skipped += 1
            continue
        restored += 1
    return restored, skipped


def regenerate_toolchain_versions(source: Path, output: Path) -> bool:
    """Apple's GN toolchain writes the times of its helper scripts into the build commands.

    `gn gen` ran before the times were restored, so those commands name today's times and every
    Rust, link and asset step looks changed. Generate again now that the times are back."""
    graph = output / "toolchain.ninja"
    if not graph.is_file() or graph.is_symlink():
        return False
    with graph.open("rb") as lines:
        if b"TOOL_VERSION=" not in lines.read(256 * 1024):
            return False
    gn = shutil.which("gn")
    if not gn:
        print("gn is not on PATH; leaving the tool versions as generated")
        return False
    run(gn, "gen", str(output), cwd=source)
    return True


def retime(args: argparse.Namespace) -> None:
    source, output = args.source.resolve(), args.output.resolve()
    checkpoint_value = args.checkpoint or os.environ.get("CLOUD_CHROME_BUILD_CHECKPOINT_DIR")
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
        # Siso omits zero-valued protobuf fields when exporting its JSON state.
        expected_size = digest.get("size_bytes", 0)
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
    unhashed_restored = unhashed_skipped = 0
    if checkpoint_matches_current_source(source, checkpoint_value):
        unhashed_restored, unhashed_skipped = retime_unhashed_inputs(source, output, state.get("entries", []))
        if unhashed_restored and regenerate_toolchain_versions(source, output):
            print("Regenerated the toolchain graph with the restored helper script times")
    generator_restored = generator_skipped = 0
    entries = {
        entry.get("name") for entry in state.get("entries", [])
        if isinstance(entry, dict) and isinstance(entry.get("name"), str)
    }
    missing = set(state.get("missing_digests", []))
    needs_generator_check = any(str((source / relative).resolve()) in missing and
                                 str((source / relative).resolve()) not in entries
                                 for relative in SAFE_MISSING_GENERATOR_INPUTS)
    if checkpoint_value and needs_generator_check:
        checkpoint = Path(checkpoint_value).resolve()
        manifest = json.loads((checkpoint / "checkpoint-manifest.json").read_text())
        checkpoint_identity = manifest.get("identity", {})
        if manifest.get("version") != VERSION or manifest.get("state") != "in_progress":
            raise RuntimeError("timestamp restore requires a trusted in-progress checkpoint")
        if run("git", "rev-parse", "HEAD", cwd=source) != checkpoint_identity.get("fork_head"):
            raise RuntimeError("timestamp restore source does not match the checkpoint fork revision")
        outer, old_head, current_head = verified_transition_heads(manifest)
        if layout_fingerprint(outer, old_head) != checkpoint_identity.get("layout_fingerprint"):
            raise RuntimeError("timestamp restore old source layout differs from the trusted checkpoint")
        if layout_fingerprint(outer) != layout_fingerprint(outer, current_head):
            raise RuntimeError("timestamp restore current source layout differs from its committed revision")
        with tempfile.TemporaryDirectory(prefix="checkpoint-retime-layout-") as scratch:
            old_layout = committed_layout(outer, old_head, Path(scratch) / "old-layout")
            current_layout = committed_layout(outer, current_head, Path(scratch) / "current-layout")
            _, old_tree, current_tree, git_env = patch_delta(source, old_layout, current_layout, Path(scratch))
            changed_paths = tree_change_paths(source, old_tree, current_tree, env=git_env)
            generator_restored, generator_skipped = retime_missing_generator_inputs(
                source, output, state, old_tree, current_tree, changed_paths, git_env
            )
    if not matched:
        raise RuntimeError("Siso exported no matching file timestamps; refusing to continue")
    print(f"Siso state matches {matched} files; restored {restored} timestamps; "
          f"unhashed_inputs_restored={unhashed_restored}, unhashed_inputs_skipped={unhashed_skipped}; "
          f"restored_missing_generators={generator_restored}; "
          f"skipped={skipped}, missing={missing}, skipped_missing_generators={generator_skipped}")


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
        elif name == "retime":
            cmd.add_argument("--checkpoint", type=Path)
        cmd.set_defaults(func={"create": create, "restore": restore, "retime": retime}[name])
    args = parser.parse_args()
    args.func(args)


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(f"checkpoint error: {exc}", file=sys.stderr)
        sys.exit(1)
