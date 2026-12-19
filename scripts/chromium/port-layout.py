#!/usr/bin/env python3
"""Carry the previous chromium/ layout onto a checkout of a newer Chromium by three-way merge.

This is the first step of a Chromium upgrade. It writes into the NEW checkout's working tree
(nothing else is touched; the old checkout is only read, through temporary git objects):

  1. every file that a branding rule names is written with the NEW rules applied to the new base,
  2. every Chromium file the old layout edits is merged with `git merge-file --zdiff3`:
       base   = the old base file with the old branding rules (what the old patches were made against)
       ours   = the new base file with the new branding rules
       theirs = the old layout's result for that file
     Files the new Chromium did not touch take the old result unchanged. Conflicts keep their markers
     (<<<<<<< NEW-BASE, ||||||| OLD-BASE, ======= , >>>>>>> OURS) for you to resolve by hand,
  3. every overlay file of the old layout is copied in.

Before running it, fix the counts in chromium/branding/rules.json for the new base (`source-layout.py
tree --allow-other-base --base NEW` lists every rule that no longer matches) and put the new base
record in chromium/layout.json. After resolving the conflicts, `source-layout.py export` writes the
new layout, `check` and `tree` prove it, `apply` on a clean checkout of the new base must give the
same tree id. The steps are written up in .agents/tasks/2026-12-19/03-chromium-160/README.md.

usage: port-layout.py --old-layout-rev REV --old-fork DIR --new-fork DIR [--old-base COMMIT]
  --old-layout-rev   git revision of this repository whose chromium/ folder is the OLD layout
  --old-fork         a checkout (or clone) holding the OLD base commit; only read
  --new-fork         the clean checkout of the NEW base (must be at the base in chromium/layout.json)
  --old-base         the old base commit (default: the old layout's base record, else the deps/chromium
                     gitlink at --old-layout-rev)
"""
import argparse
import importlib.util
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("source_layout", os.path.join(HERE, "source-layout.py"))
sl = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sl)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--old-layout-rev", required=True)
    ap.add_argument("--old-fork", required=True)
    ap.add_argument("--new-fork", required=True)
    ap.add_argument("--old-base")
    args = ap.parse_args()
    project = sl.script_repo_root()
    old_layout = sl.layout_from_revision(project, args.old_layout_rev)
    new_layout = sl.Layout(os.path.join(project, "chromium"))
    if not new_layout.base():
        sys.exit("chromium/layout.json has no base record for the new Chromium; add it first")
    new_base = new_layout.base()["commit"]
    old_base = args.old_base or (old_layout.base() or {}).get("commit") or sl.gitlink_at(project, args.old_layout_rev)
    if not old_base:
        sys.exit("cannot tell the old base commit; pass --old-base")
    head = subprocess.run(["git", "-C", args.new_fork, "rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()
    if head != new_base:
        sys.exit("%s is at %s, not at the new base %s" % (args.new_fork, head[:12], new_base[:12]))
    dirty = subprocess.run(["git", "-C", args.new_fork, "status", "--porcelain", "--untracked-files=no"],
                           capture_output=True, text=True).stdout.strip()
    if dirty:
        sys.exit("%s has local changes; start from a clean checkout of the new base:\n%s" % (args.new_fork, dirty[:2000]))
    out = os.path.abspath(args.new_fork)
    work = tempfile.mkdtemp(prefix="cc-port-")
    old = sl.Repo(args.old_fork, old_base, os.path.join(work, "old-objects"))
    new = sl.Repo(args.new_fork, new_base, os.path.join(work, "new-objects"))
    try:
        old_pre, _ = old.pre_tree(old_layout)
        old_final = old.layout_tree(old_layout)
        new_pre, _ = new.pre_tree(new_layout)     # fails and lists the rules that no longer match
        changes = old.diff_tree(old_pre, old_final)
        edits = [c for c in changes if c[0] in "MD"]
        print("old layout: %d edited files, %d added files; new base tree %s" % (
            len(edits), len([c for c in changes if c[0] == "A"]), new.base_tree))

        def write(path, data, mode):
            full = os.path.join(out, path)
            os.makedirs(os.path.dirname(full), exist_ok=True)
            with open(full, "wb") as fh:
                fh.write(data)
            os.chmod(full, 0o755 if mode == "100755" else 0o644)

        report = {"clean": [], "merged": [], "conflict": [], "missing": [], "binary": []}
        for rule in new_layout.rules():
            ent = new.ls_tree_entry(new_pre, rule["path"])
            write(rule["path"], new.cat_blob(ent[1]), ent[0])
        tmp = os.path.join(work, "merge")
        os.makedirs(tmp)
        for status, _om, _nm, _osha, _nsha, path in edits:
            pre_ent = old.ls_tree_entry(old_pre, path)
            fin_ent = old.ls_tree_entry(old_final, path)
            new_ent = new.ls_tree_entry(new_pre, path)
            if status == "D":
                report["missing"].append((path, "deleted by the old layout; delete it by hand if still wanted"))
                continue
            if new_ent is None:
                report["missing"].append((path, "does not exist in the new base; port the change by hand"))
                continue
            base_data = old.cat_blob(pre_ent[1])
            theirs_data = old.cat_blob(fin_ent[1])
            ours_data = new.cat_blob(new_ent[1])
            if ours_data == base_data:
                write(path, theirs_data, fin_ent[0])
                report["clean"].append(path)
                continue
            if b"\0" in base_data[:8000]:
                report["binary"].append(path)
                continue
            names = []
            for name, data in (("ours", ours_data), ("base", base_data), ("theirs", theirs_data)):
                p = os.path.join(tmp, name)
                with open(p, "wb") as fh:
                    fh.write(data)
                names.append(p)
            proc = subprocess.run(["git", "merge-file", "-p", "--zdiff3", "-L", "NEW-BASE", "-L", "OLD-BASE", "-L", "OURS"]
                                  + names, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            if proc.returncode < 0:
                report["missing"].append((path, "merge-file failed: " + proc.stderr.decode()))
                continue
            write(path, proc.stdout, fin_ent[0])
            if proc.returncode == 0:
                report["merged"].append(path)
            else:
                report["conflict"].append((path, proc.returncode))
        for rel, full, exe in old_layout.overlay_files():
            with open(full, "rb") as fh:
                write(rel, fh.read(), "100755" if exe else "100644")
    finally:
        old.close()
        new.close()
    for key in ("clean", "merged", "conflict", "missing", "binary"):
        print("%-9s %d" % (key, len(report[key])))
    for key in ("conflict", "missing", "binary"):
        for item in report[key]:
            print("  %s: %s" % (key, item))
    print("Resolve the conflicts (grep -rn '^<<<<<<< NEW-BASE'), then: source-layout.py --fork %s export" % out)
    return 1 if report["conflict"] else 0


if __name__ == "__main__":
    sys.exit(main())
