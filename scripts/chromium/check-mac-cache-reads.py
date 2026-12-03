"""Measure remote reads on four previously warmed production commands."""
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys

out = Path("out/CloudChrome")
ninja = Path("third_party/ninja/ninja").resolve()
targets = sys.argv[1:]


def stats():
    return json.loads(subprocess.check_output(
        ["sccache", "--show-stats", "--stats-format=json"], text=True
    ))


def count(snapshot, field):
    return sum(snapshot["stats"][field]["counts"].values())


for target in targets:
    output = subprocess.check_output(
        [str(ninja), "-C", str(out), "-t", "commands", target])
    args = shlex.split(os.fsdecode(output.splitlines()[-1]))
    assert args[0] == "sccache" and args[args.index("-o") + 1] == target
    before = stats()
    assert before["effective_cache_mode"] == "ReadOnly", before["effective_cache_mode"]
    subprocess.run(args, cwd=out, check=True)
    after = stats()
    hits = count(after, "cache_hits") - count(before, "cache_hits")
    misses = count(after, "cache_misses") - count(before, "cache_misses")
    assert after["stats"]["cache_writes"] == before["stats"]["cache_writes"]
    assert hits + misses == 1
    print(json.dumps({"target": target, "hits": hits, "misses": misses,
                      "cache": after["cache_location"]}), flush=True)
