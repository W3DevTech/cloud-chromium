#!/usr/bin/env python3
"""Validate and compile one private, disjoint trusted-main sccache shard."""

from __future__ import annotations

import argparse
import csv
import importlib.util
import json
import os
import re
import subprocess
from pathlib import Path

# LEGACY (Chromium 155.0.8052.0): the cache-warm shard lists in infra/ci/macos-cache-warm-shard-*.tsv were
# generated for this fork commit, so the warmer only accepts it. For the 160 base the shard lists must be
# regenerated first (later step of the Chromium 160 upgrade); until then the warmer refuses a newer fork.
EXPECTED_FORK = "f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1"


def expected_gn_args() -> list[str]:
    """The production graph's args.gn: the lines of infra/ci/gn-args/macos.gn (the single source)."""
    spec = importlib.util.spec_from_file_location("gn_args", Path(__file__).resolve().parents[2] / "infra/ci/gn-args.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.lines("macos")


EXPECTED_GN_ARGS = expected_gn_args()


def fail(message: str) -> None:
    raise SystemExit(message)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--shard", choices=("a", "b", "c", "d", "e", "f", "g", "h"), required=True)
    parser.add_argument("--source-sha", required=True)
    parser.add_argument("--production-run-id", default="")
    parser.add_argument("--source-fingerprint-file", type=Path, required=True)
    parser.add_argument("--artifact-dir", type=Path, required=True)
    parser.add_argument("--validate-only", action="store_true")
    args = parser.parse_args()
    if args.production_run_id and not args.production_run_id.isdigit():
        fail("production run id must contain decimal digits")

    repo = Path(__file__).resolve().parents[2]
    source_root = Path(os.environ.get("CLOUD_CHROME_WARMER_SOURCE_ROOT", ""))
    if not source_root.is_dir():
        fail("CLOUD_CHROME_WARMER_SOURCE_ROOT must name the prepared Chromium source")
    fork = subprocess.check_output(
        ["git", "-C", str(source_root), "rev-parse", "HEAD"], text=True
    ).strip()
    if fork != EXPECTED_FORK:
        fail(f"target manifest requires fork {EXPECTED_FORK}, got {fork}")
    source_fingerprint = args.source_fingerprint_file.read_text().split()[0]
    if not re.fullmatch(r"[0-9a-f]{64}", source_fingerprint):
        fail("source fingerprint file is malformed")

    gn_args_file = source_root / "out/CloudChrome/args.gn"
    if gn_args_file.read_text().splitlines() != EXPECTED_GN_ARGS:
        fail(f"GN args differ from production graph: {gn_args_file}")

    target_file = repo / "infra/ci" / f"macos-cache-warm-shard-{args.shard}.tsv"
    targets: list[str] = []
    source_bytes = 0
    rows = []
    expected_sources: dict[str, str] = {}
    roots = ("chrome/browser/",)
    if args.shard == "c":
        roots = ("content/browser/", "third_party/blink/renderer/")
    elif args.shard in ("d", "e", "g"):
        roots = (
            "chrome/", "components/", "content/", "device/", "extensions/", "google_apis/",
            "media/", "pdf/", "printing/", "services/", "third_party/", "ui/",
        )
        if args.shard == "g":
            roots += ("crypto/",)
    elif args.shard in ("f", "h"):
        roots = (
            "base/", "cc/", "chrome/", "components/", "content/", "crypto/", "device/",
            "google_apis/", "gpu/", "media/", "net/", "services/", "third_party/", "ui/",
        )
        if args.shard == "h":
            roots += ("extensions/", "sql/", "storage/")
    with target_file.open(newline="") as handle:
        for row in csv.reader(handle, delimiter="\t"):
            if not row or row[0].startswith("#"):
                continue
            if len(row) != 3:
                fail(f"invalid target manifest row: {row!r}")
            target, size_text, source = row
            source_parts = Path(source.removeprefix("../../")).parts
            if ".." in source_parts or ".." in Path(target).parts:
                fail(f"invalid parent traversal in target manifest: {target}")
            if not target.endswith(".o") or not any(
                target.startswith("obj/" + root) and source.startswith("../../" + root) for root in roots
            ):
                fail(f"target outside verified graph-object shard: {target}")
            if target in targets:
                fail(f"duplicate target or invalid source mapping: {row!r}")
            size = int(size_text)
            if size < 13_000:
                fail(f"target no longer meets the size screen: {row!r}")
            source_path = source_root / source.removeprefix("../../")
            if not source_path.is_file():
                fail(f"source is absent from this pinned fork: {source!r}")
            targets.append(target)
            expected_sources[target] = source
            source_bytes += size
            rows.append({"target": target, "source_bytes": size, "source": source})
    if len(targets) != 600:
        fail(f"expected 600 targets in shard {args.shard}, found {len(targets)}")

    args.artifact_dir.mkdir(parents=True, exist_ok=True)
    manifest = {
        "source_outer_sha": args.source_sha,
        "fork_sha": fork,
        "source_fingerprint": source_fingerprint,
        "production_run_id": args.production_run_id or None,
        "gn_args": EXPECTED_GN_ARGS,
        "shard": args.shard,
        "target_count": len(targets),
        "source_bytes_screened": source_bytes,
        "targets": rows,
    }
    (args.artifact_dir / "target-manifest.json").write_text(
        json.dumps(manifest, indent=2) + "\n"
    )
    ninja = source_root / "third_party/ninja/ninja"
    if not ninja.is_file():
        fail(f"pinned Ninja tool is missing: {ninja}")
    graph_target = "browser_tests" if args.shard in ("f", "h") else "chrome"
    query = subprocess.Popen(
        [str(ninja), "-C", "out/CloudChrome", "-t", "commands", graph_target],
        cwd=source_root,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        errors="surrogateescape",
    )
    found: dict[str, str] = {}
    assert query.stdout is not None
    output_pattern = re.compile(r"(?:^|\s)-o\s+([^\s]+)")
    source_pattern = re.compile(r"(?:^|\s)-c\s+([^\s]+)")
    for line in query.stdout:
        output_match = output_pattern.search(line)
        if not output_match:
            continue
        target = output_match.group(1).strip('"')
        if target not in expected_sources:
            continue
        source_match = source_pattern.search(line)
        if not source_match:
            fail(f"selected graph target has no source argument: {target}")
        found[target] = source_match.group(1).strip('"')
    stderr = query.stderr.read() if query.stderr is not None else ""
    query_status = query.wait()
    if query_status != 0:
        fail(f"failed to query generated chrome graph: {stderr}")
    missing = set(expected_sources) - set(found)
    wrong_sources = {
        target: (expected_sources[target], found[target])
        for target in set(expected_sources) & set(found)
        if expected_sources[target] != found[target]
    }
    if missing or wrong_sources:
        fail(f"shard is not the generated {graph_target} graph: missing={len(missing)}, wrong_sources={wrong_sources}")
    manifest["graph_membership"] = f"all selected outputs and source mappings found in ninja -t commands {graph_target}"
    (args.artifact_dir / "target-manifest.json").write_text(
        json.dumps(manifest, indent=2) + "\n"
    )
    if args.validate_only:
        print(json.dumps({"shard": args.shard, "targets": len(targets), "source_bytes": source_bytes}))
        return

    # The dry run rejects targets missing from the freshly generated GN graph
    # before any object compilation is started.
    subprocess.run(
        ["autoninja", "-C", "out/CloudChrome", "-n", *targets],
        cwd=source_root,
        check=True,
    )
    subprocess.run(
        ["autoninja", "-C", "out/CloudChrome", *targets],
        cwd=source_root,
        check=True,
    )
    print(f"Compiled {len(targets)} verified chrome-closure objects in shard {args.shard}.")


if __name__ == "__main__":
    main()
