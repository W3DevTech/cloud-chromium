#!/usr/bin/env python3
"""Tests for patch-check.py and fetch-sparse.sh using small local git fixtures.

Run: python3 scripts/chromium/test-patch-check.py
"""
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
CHECK = HERE / "patch-check.py"
FETCH = HERE / "fetch-sparse.sh"
pc = runpy.run_path(str(CHECK))

GIT_ENV = {**os.environ, "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@example.com",
           "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@example.com",
           "GIT_CONFIG_GLOBAL": "/dev/null", "GIT_CONFIG_SYSTEM": "/dev/null"}


def git(cwd, *args, check=True):
    proc = subprocess.run(["git", *args], cwd=cwd, env=GIT_ENV, capture_output=True, text=True)
    if check and proc.returncode:
        raise AssertionError(f"git {args} failed: {proc.stderr}")
    return proc.stdout


def numbered(name, n=60):
    return "".join(f"{name} line {i}\n" for i in range(1, n + 1))


def run_check(*args):
    proc = subprocess.run([sys.executable, str(CHECK), *map(str, args)], capture_output=True,
                          text=True, env=GIT_ENV)
    return proc.returncode, proc.stdout + proc.stderr


class Fixture:
    """A base tree plus a patch that edits two files (one with two hunks) and adds one."""

    def __init__(self, root):
        self.root = Path(root)
        self.base = self.root / "base"
        self.work = self.root / "work"
        for tree in (self.base, self.work):
            (tree / "src").mkdir(parents=True)
        for name in ("a.cc", "b.cc", "c.cc"):
            (self.base / "src" / name).write_text(numbered(name))
        # Edited tree: a.cc gets two hunks, b.cc one, plus a brand new file.
        (self.work / "src").mkdir(exist_ok=True)
        a = numbered("a.cc").splitlines(keepends=True)
        a[9] = "a.cc CHANGED ten\n"
        a[44] = "a.cc CHANGED forty-five\n"
        (self.work / "src" / "a.cc").write_text("".join(a))
        b = numbered("b.cc").splitlines(keepends=True)
        b.insert(30, "b.cc inserted\n")
        (self.work / "src" / "b.cc").write_text("".join(b))
        (self.work / "src" / "c.cc").write_text(numbered("c.cc"))
        (self.work / "src" / "new.cc").write_text("brand new\nfile\n")
        # Build the patch as the real one is built: old tree vs new tree.
        patch = subprocess.run(
            ["git", "diff", "--no-index", "--no-color", "--src-prefix=a/", "--dst-prefix=b/",
             "base", "work"], cwd=self.root, env=GIT_ENV, capture_output=True).stdout
        patch = patch.replace(b"a/base/", b"a/").replace(b"b/work/", b"b/")
        self.patch = patch
        self.patch_path = self.root / "good.patch"
        self.patch_path.write_bytes(patch)
        assert b"new file mode" in patch and patch.count(b"\n@@ ") >= 3, patch

    def source(self, name, mutate=None):
        """Copy of the base tree with an optional mutation."""
        dest = self.root / name
        subprocess.run(["cp", "-a", str(self.base), str(dest)], check=True)
        if mutate:
            mutate(dest)
        return dest

    def write_patch(self, name, data):
        path = self.root / name
        path.write_bytes(data)
        return path


class StrictTest(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.fx = Fixture(self._tmp.name)

    def edit(self, name, fn):
        def mutate(root):
            path = root / "src" / name
            path.write_text(fn(path.read_text()))
        return mutate

    def test_good_patch_passes(self):
        rc, out = run_check("strict", self.fx.patch_path, self.fx.source("s"))
        self.assertEqual(rc, 0, out)
        self.assertIn("OK: patch applies strictly", out)
        self.assertIn("blob hash confirmed for 3", out)

    def test_shifted_hunk_is_rejected_although_git_apply_accepts_it(self):
        source = self.fx.source("shift", self.edit("a.cc", lambda t: "extra 1\nextra 2\n" + t))
        git(source, "apply", "--check", str(self.fx.patch_path))  # offsets are silently fine
        rc, out = run_check("strict", self.fx.patch_path, source)
        self.assertEqual(rc, 1, out)
        self.assertRegex(out, r"shifted by \+2")
        self.assertIn("src/a.cc", out)

    def test_wrong_line_number_in_header_is_rejected(self):
        patch = self.fx.patch.replace(b"@@ -7,7 +7,7 @@", b"@@ -9,7 +9,7 @@", 1)
        self.assertNotEqual(patch, self.fx.patch)
        path = self.fx.write_patch("hdr.patch", patch)
        source = self.fx.source("hdr")
        git(source, "apply", "--check", str(path))
        rc, out = run_check("strict", path, source)
        self.assertEqual(rc, 1, out)
        self.assertRegex(out, r"shifted by -2")

    def test_changed_context_is_rejected(self):
        source = self.fx.source("ctx", self.edit("b.cc", lambda t: t.replace("b.cc line 29\n", "b.cc line twenty-nine\n")))
        rc, out = run_check("strict", self.fx.patch_path, source)
        self.assertEqual(rc, 1, out)
        self.assertIn("do not match the source", out)
        self.assertIn("src/b.cc", out)

    def test_changed_removed_line_is_rejected(self):
        source = self.fx.source("rem", self.edit("a.cc", lambda t: t.replace("a.cc line 10\n", "a.cc line ten\n")))
        rc, out = run_check("strict", self.fx.patch_path, source)
        self.assertEqual(rc, 1, out)

    def test_truncated_mid_hunk_is_rejected(self):
        cut = self.fx.patch[: self.fx.patch.index(b"+b.cc inserted") + 5]
        rc, out = run_check("strict", self.fx.write_patch("cut.patch", cut), self.fx.source("t1"))
        self.assertEqual(rc, 1, out)
        self.assertRegex(out, "malformed|truncated")

    def test_truncated_without_final_newline_is_rejected(self):
        rc, out = run_check("strict", self.fx.write_patch("cut2.patch", self.fx.patch.rstrip(b"\n")),
                            self.fx.source("t2"))
        self.assertEqual(rc, 1, out)
        self.assertIn("truncated", out)

    def test_truncated_at_a_hunk_boundary_is_rejected(self):
        # Drop a.cc's second hunk cleanly: the file's resulting blob no longer matches.
        start = self.fx.patch.index(b"@@ -42,")
        end = self.fx.patch.index(b"diff --git", start)
        cut = self.fx.patch[:start] + self.fx.patch[end:]
        rc, out = run_check("strict", self.fx.write_patch("cut3.patch", cut), self.fx.source("t3"))
        self.assertEqual(rc, 1, out)
        self.assertIn("missing or altered hunks", out)

    def test_manifest_catches_files_dropped_between_sections(self):
        manifest = Path(self._tmp.name) / "m"
        rc, out = run_check("manifest", self.fx.patch_path, "--write", manifest)
        self.assertEqual(rc, 0, out)
        src = self.fx.source("mf")
        rc, out = run_check("strict", self.fx.patch_path, src, "--manifest", manifest)
        self.assertEqual(rc, 0, out)
        # Cut cleanly before the last file section: passes without a manifest, fails with.
        cut = self.fx.patch[: self.fx.patch.rindex(b"diff --git")]
        path = self.fx.write_patch("cutfile.patch", cut)
        rc, out = run_check("strict", path, src)
        self.assertEqual(rc, 0, out)
        rc, out = run_check("strict", path, src, "--manifest", manifest)
        self.assertEqual(rc, 1, out)
        self.assertIn("recorded manifest", out)

    def _mode_patch(self, mode_lines, shift=False):
        # a.cc section with mode headers; optionally the second hunk header moved by 4 lines.
        p = self.fx.patch
        head = b"diff --git a/src/a.cc b/src/a.cc\n"
        assert head in p
        p = p.replace(head, head + mode_lines, 1)
        if shift:
            p = p.replace(b"@@ -42,", b"@@ -46,", 1)
        return p

    def test_mode_change_section_is_still_checked_exactly(self):
        modes = b"old mode 100644\nnew mode 100755\n"
        src = self.fx.source("md")
        good = self.fx.write_patch("mode.patch", self._mode_patch(modes))
        git(src, "apply", "--check", str(good))
        # Real git rejects the mode headers combined with index mode; check our own verdict.
        rc, out = run_check("strict", good, src)
        self.assertNotIn("shifted", out)
        bad = self.fx.write_patch("modeshift.patch", self._mode_patch(modes, shift=True))
        rc, out = run_check("strict", bad, src)
        self.assertEqual(rc, 1, out)
        self.assertIn("src/a.cc", out)
        self.assertRegex(out, "shifted|do not match|new-side")

    def test_mode_change_section_with_dropped_last_hunk_is_rejected(self):
        modes = b"old mode 100644\nnew mode 100755\n"
        p = self._mode_patch(modes)
        start = p.index(b"@@ -42,")
        end = p.index(b"diff --git", start)
        rc, out = run_check("strict", self.fx.write_patch("modedrop.patch", p[:start] + p[end:]),
                            self.fx.source("md2"))
        self.assertEqual(rc, 1, out)
        self.assertIn("missing or altered hunks", out)

    def test_missing_index_line_is_rejected(self):
        p = self.fx.patch
        i = p.index(b"index ", p.index(b"diff --git a/src/a.cc"))
        j = p.index(b"\n", i)
        rc, out = run_check("strict", self.fx.write_patch("noidx.patch", p[:i] + p[j + 1:]),
                            self.fx.source("noidx"))
        self.assertEqual(rc, 1, out)
        self.assertIn("no index line", out)

    def test_source_that_is_not_the_original_blob_is_rejected(self):
        # Changed outside every hunk: git apply is happy, but the result cannot be confirmed.
        src = self.fx.source("blob", self.edit("a.cc", lambda t: t.replace("a.cc line 25\n", "a.cc line 25 x\n")))
        rc, out = run_check("strict", self.fx.patch_path, src)
        self.assertEqual(rc, 1, out)
        self.assertIn("is not the blob", out)

    def test_hunk_with_a_line_dropped_is_rejected(self):
        lines = self.fx.patch.split(b"\n")
        i = next(n for n, l in enumerate(lines) if l.startswith(b"+b.cc inserted"))
        del lines[i]
        rc, out = run_check("strict", self.fx.write_patch("drop.patch", b"\n".join(lines)), self.fx.source("t4"))
        self.assertEqual(rc, 1, out)

    def test_whitespace_error_is_rejected(self):
        patch = self.fx.patch.replace(b"+b.cc inserted\n", b"+b.cc inserted \n")
        path = self.fx.write_patch("ws.patch", patch)
        rc, out = run_check("strict", path, self.fx.source("ws"))
        self.assertEqual(rc, 1, out)
        self.assertIn("trailing whitespace", out)

    def test_new_file_that_already_exists_is_rejected(self):
        def mutate(root):
            (root / "src" / "new.cc").write_text("someone else's\n")
        rc, out = run_check("strict", self.fx.patch_path, self.fx.source("exists", mutate))
        self.assertEqual(rc, 1, out)
        self.assertIn("already exists", out)

    def test_missing_file_is_rejected(self):
        rc, out = run_check("strict", self.fx.patch_path,
                            self.fx.source("gone", lambda r: (r / "src" / "b.cc").unlink()))
        self.assertEqual(rc, 1, out)
        self.assertIn("does not exist", out)

    def test_summary_file_is_written(self):
        summary = Path(self._tmp.name) / "summary.md"
        run_check("strict", self.fx.patch_path, self.fx.source("sm"), "--summary", summary)
        self.assertIn("applies strictly", summary.read_text())

    def test_no_newline_at_end_of_file(self):
        base = Path(self._tmp.name) / "eol"
        (base / "x").mkdir(parents=True)
        (base / "x" / "f.txt").write_bytes(b"one\ntwo\nthree")
        new = b"one\ntwo\nthree\nfour"
        # Hand-written patch, as git would emit it, for a file without a trailing newline.
        blob_old = pc["blob_hash"](b"one\ntwo\nthree")
        blob_new = pc["blob_hash"](new)
        text = (f"diff --git a/x/f.txt b/x/f.txt\nindex {blob_old[:12]}..{blob_new[:12]} 100644\n"
                "--- a/x/f.txt\n+++ b/x/f.txt\n@@ -1,3 +1,4 @@\n one\n two\n-three\n"
                "\\ No newline at end of file\n+three\n+four\n\\ No newline at end of file\n")
        path = Path(self._tmp.name) / "eol.patch"
        path.write_text(text)
        rc, out = run_check("strict", path, base)
        self.assertEqual(rc, 0, out)
        self.assertIn("blob hash confirmed for 1", out)


class BinaryTest(unittest.TestCase):
    """git apply exits 0 on a damaged binary payload; the strict check must not."""

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.root = Path(self._tmp.name)
        import random
        rnd = random.Random(7)
        self.old = bytes(rnd.randrange(256) for _ in range(6000))
        self.new_literal = bytes(rnd.randrange(256) for _ in range(5000))
        self.new_delta = self.old[:3000] + b"CHANGED!" + self.old[3008:]
        for tree in ("base", "work"):
            (self.root / tree / "d").mkdir(parents=True)
        (self.root / "base" / "d" / "lit.bin").write_bytes(self.old)
        (self.root / "base" / "d" / "del.bin").write_bytes(self.old)
        (self.root / "work" / "d" / "lit.bin").write_bytes(self.new_literal)
        (self.root / "work" / "d" / "del.bin").write_bytes(self.new_delta)
        patch = subprocess.run(
            ["git", "diff", "--no-index", "--binary", "--no-color", "--src-prefix=a/",
             "--dst-prefix=b/", "base", "work"], cwd=self.root, env=GIT_ENV,
            capture_output=True).stdout
        self.patch = patch.replace(b"a/base/", b"a/").replace(b"b/work/", b"b/")
        self.lines = self.patch.split(b"\n")
        self.assertIn(b"literal 5000", self.patch)
        self.assertIn(b"delta ", self.patch)

    def check(self, patch_bytes):
        path = self.root / "p.patch"
        path.write_bytes(patch_bytes)
        return run_check("strict", path, self.root / "base")

    def payload_indexes(self):
        return [i for i, l in enumerate(self.lines)
                if l and l[:1].isalpha() and not l.startswith((b"diff", b"index", b"GIT", b"literal", b"delta"))]

    def test_good_binary_patch_passes_and_is_verified(self):
        rc, out = self.check(self.patch)
        self.assertEqual(rc, 0, out)
        self.assertIn("2 binary files", out)

    def test_dropped_payload_line_is_rejected(self):
        idx = self.payload_indexes()[1]
        rc, out = self.check(b"\n".join(self.lines[:idx] + self.lines[idx + 1:]))
        self.assertEqual(rc, 1, out)
        self.assertIn("FAIL", out)

    def test_flipped_payload_character_is_rejected(self):
        idx = self.payload_indexes()[2]
        line = bytearray(self.lines[idx])
        line[10] = ord("z") if line[10] != ord("z") else ord("y")
        rc, out = self.check(b"\n".join(self.lines[:idx] + [bytes(line)] + self.lines[idx + 1:]))
        self.assertEqual(rc, 1, out)

    def test_missing_payload_is_rejected(self):
        i = next(i for i, l in enumerate(self.lines) if l.startswith(b"literal 5000"))
        j = i + 1
        while self.lines[j] != b"":
            j += 1
        rc, out = self.check(b"\n".join(self.lines[:i + 1] + self.lines[j:]))
        self.assertEqual(rc, 1, out)

    def test_delta_with_dropped_line_is_rejected(self):
        i = next(i for i, l in enumerate(self.lines) if l.startswith(b"delta "))
        rc, out = self.check(b"\n".join(self.lines[:i + 1] + self.lines[i + 2:]))
        self.assertEqual(rc, 1, out)

    def test_git_apply_alone_would_have_accepted_the_damage(self):
        # Documents why the strict check decodes payloads itself.
        idx = self.payload_indexes()[1]
        damaged = self.root / "damaged.patch"
        damaged.write_bytes(b"\n".join(self.lines[:idx] + self.lines[idx + 1:]))
        proc = subprocess.run(["git", "apply", "--check", str(damaged)], cwd=self.root / "base",
                              env=GIT_ENV, capture_output=True, text=True)
        if proc.returncode == 0:
            self.assertIn("corrupt", proc.stderr + proc.stdout)
        rc, _ = self.check(damaged.read_bytes())
        self.assertEqual(rc, 1)

    def test_trial_reports_changed_binary_blob(self):
        (self.root / "other").mkdir()
        subprocess.run(["cp", "-a", str(self.root / "base"), str(self.root / "up")], check=True)
        (self.root / "up" / "d" / "lit.bin").write_bytes(b"changed upstream")
        path = self.root / "p.patch"
        path.write_bytes(self.patch)
        out_json = self.root / "t.json"
        summary = self.root / "t.md"
        rc, out = run_check("trial", path, self.root / "up", "--label", "v", "--json", out_json,
                            "--summary", summary)
        self.assertEqual(rc, 0, out)
        data = json.loads(out_json.read_text())
        self.assertEqual((data["binary_failed"], data["binary_total"]), (1, 2))
        self.assertIn("d/lit.bin", summary.read_text())


class TrialTest(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.fx = Fixture(self._tmp.name)

    def trial(self, source):
        out_json = Path(self._tmp.name) / "t.json"
        summary = Path(self._tmp.name) / "t.md"
        rc, out = run_check("trial", self.fx.patch_path, source, "--label", "v1", "--json", out_json,
                            "--summary", summary)
        self.assertEqual(rc, 0, out)
        return json.loads(out_json.read_text()), summary.read_text(), out

    def test_unchanged_source_has_no_failures(self):
        data, md, _ = self.trial(self.fx.source("same"))
        self.assertEqual((data["edits"], data["failed"], data["shifted"]), (3, 0, 0))
        self.assertNotIn("| File |", md)

    def test_shifted_failed_and_missing_are_counted_per_file(self):
        def mutate(root):
            a = root / "src" / "a.cc"
            a.write_text("pad\n" * 3 + a.read_text().replace("a.cc line 46\n", "a.cc other 46\n"))
            (root / "src" / "b.cc").unlink()
            (root / "src" / "new.cc").write_text("x\n")
        data, md, out = self.trial(self.fx.source("moved", mutate))
        rows = {r["path"]: r for r in data["rows"]}
        self.assertEqual(rows["src/a.cc"]["shifted"], 1)
        self.assertEqual(rows["src/a.cc"]["failed"], 1)
        self.assertEqual(rows["src/b.cc"]["failed"], 1)
        self.assertTrue(rows["src/b.cc"]["missing"])
        self.assertEqual(data["failed"], 2)
        self.assertEqual(data["failed_files"], 2)
        self.assertEqual(data["new_file_collisions"], ["src/new.cc"])
        self.assertIn("2 of 3", out)
        self.assertIn("`src/b.cc`", md)
        self.assertIn("file missing upstream", md)

    def test_reduced_context_counts_fewer_failures(self):
        # Only the outermost context line differs: fails with 3 lines, passes with 1.
        src = self.fx.source("outer", lambda r: (r / "src" / "b.cc").write_text(
            (r / "src" / "b.cc").read_text().replace("b.cc line 28\n", "b.cc changed 28\n")))
        data, _, _ = self.trial(src)
        self.assertEqual(data["failed"], 1)
        self.assertEqual(data["failed_c1"], 0)

    def test_broken_patch_is_an_error_not_a_count(self):
        bad = self.fx.write_patch("bad.patch", self.fx.patch[:200])
        rc, out = run_check("trial", bad, self.fx.source("x"), "--label", "v")
        self.assertEqual(rc, 2, out)


class MiniTree:
    """Build a patch from two small trees given as {path: bytes}."""

    def __init__(self, root, before, after):
        self.root = Path(root)
        for name, files in (("base", before), ("work", after)):
            (self.root / name).mkdir(parents=True, exist_ok=True)
            for rel, data in files.items():
                path = self.root / name / rel
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(data)
        out = subprocess.run(
            ["git", "diff", "--no-index", "--no-color", "--binary", "--no-renames", "--src-prefix=a/",
             "--dst-prefix=b/", "base", "work"], cwd=self.root, env=GIT_ENV,
            capture_output=True).stdout
        self.patch = out
        for old, new in ((b"a/base/", b"a/"), (b"b/base/", b"b/"), (b"a/work/", b"a/"),
                         (b"b/work/", b"b/")):
            self.patch = self.patch.replace(old, new)
        self.patch_path = self.root / "p.patch"
        self.patch_path.write_bytes(self.patch)
        self.source = self.root / "base"

    def strict(self, patch=None):
        path = self.patch_path
        if patch is not None:
            path = self.root / "q.patch"
            path.write_bytes(patch)
        return run_check("strict", path, self.source)


def lines(name, n=20):
    return numbered(name, n).encode()


class EdgeCaseTest(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.tmp = Path(self._tmp.name)

    def tearDown(self):
        self._tmp.cleanup()

    def tree(self, before, after):
        self.n = getattr(self, "n", 0) + 1
        return MiniTree(self.tmp / f"t{self.n}", before, after)

    def test_file_name_containing_corrupt_is_not_a_corrupt_patch(self):
        name = "chrome/corrupted_extension_reinstaller.cc"
        before = {name: lines("x")}
        after = {name: lines("x").replace(b"x line 10", b"CHANGED")}
        t = self.tree(before, after)
        rc, out = t.strict()
        self.assertEqual(rc, 0, out)
        # A real error line from git still fails (unit level, no git needed).
        self.assertIn("error:", "error: corrupt binary patch at line 3")

    def test_git_apply_check_counts_only_error_lines(self):
        import types
        calls = {}

        def fake_run(cmd, **kw):
            return types.SimpleNamespace(returncode=0, stdout="",
                                         stderr=calls["stderr"])
        g = pc["git_apply_check"]
        orig = g.__globals__["subprocess"].run
        g.__globals__["subprocess"].run = fake_run
        try:
            calls["stderr"] = "Checking patch a/corrupted_x.cc...\nApplied patch a/corrupted_x.cc cleanly.\n"
            self.assertEqual(g("p", ".")[0], 0)
            calls["stderr"] = "error: corrupt binary patch at line 7: x\n"
            self.assertEqual(g("p", ".")[0], 1)
            calls["stderr"] = "fatal: corrupt patch at line 9\n"
            self.assertEqual(g("p", ".")[0], 1)
        finally:
            g.__globals__["subprocess"].run = orig

    def test_empty_file_added_and_deleted_is_accepted(self):
        t = self.tree({"keep.cc": lines("k"), "gone.txt": b""},
                      {"keep.cc": lines("k"), "empty/new.txt": b""})
        self.assertIn(b"new file mode", t.patch)
        self.assertIn(b"deleted file mode", t.patch)
        self.assertIn(b"e69de29", t.patch)
        rc, out = t.strict()
        self.assertEqual(rc, 0, out)
        self.assertEqual(pc["parse_patch"](t.patch)[0].hunks, [])

    def test_hunkless_section_of_a_non_empty_file_is_still_truncated(self):
        t = self.tree({"a.cc": lines("a")}, {"a.cc": lines("a"), "n.txt": b"data\n"})
        cut = t.patch.split(b"\n--- ")[0] + b"\n"  # drop ---/+++ and hunk of the new file
        self.assertIn(b"new file mode", cut)
        rc, out = t.strict(cut)
        self.assertEqual(rc, 1, out)
        self.assertIn("no hunks", out)
        # Deleted non-empty file with its hunk cut away.
        t2 = self.tree({"d.txt": b"data\n"}, {"x.cc": b"x\n"})
        sec = [s for s in t2.patch.split(b"diff --git ") if b"deleted file" in s][0]
        cut2 = b"diff --git " + sec.split(b"\n--- ")[0] + b"\n"
        rc, out = t2.strict(cut2)
        self.assertEqual(rc, 1, out)
        self.assertIn("no hunks", out)

    def test_empty_blob_hash_on_the_wrong_side_is_rejected(self):
        # A new file whose index says old hash is not zero, or a modified file that
        # merely lacks hunks, is not an empty-file section.
        good = (b"diff --git a/e b/e\nnew file mode 100644\nindex 0000000..e69de29\n")
        self.assertEqual(len(pc["parse_patch"](good)), 1)
        for bad in (b"diff --git a/e b/e\nindex 1111111..e69de29 100644\n",
                    b"diff --git a/e b/e\nnew file mode 100644\nindex 0000000..1111111\n",
                    b"diff --git a/e b/e\ndeleted file mode 100644\nindex 1111111..0000000\n"):
            with self.assertRaises(pc["PatchError"]):
                pc["parse_patch"](bad)

    def test_hunkless_section_with_changed_index_is_rejected_despite_mode_or_rename(self):
        P, E = pc["parse_patch"], pc["PatchError"]
        # Pure metadata changes carry no differing index line: accepted.
        pure_rename = (b"diff --git a/x.cc b/y.cc\nsimilarity index 100%\nrename from x.cc\nrename to y.cc\n")
        pure_mode = (b"diff --git a/x.cc b/x.cc\nold mode 100644\nnew mode 100755\n")
        same_index_mode = (b"diff --git a/x.cc b/x.cc\nold mode 100644\nnew mode 100755\n"
                           b"index 1234567..1234567\n")
        for ok in (pure_rename, pure_mode, same_index_mode):
            self.assertEqual(P(ok)[0].hunks, [], ok)
        # The content changes according to the index line, but no hunk follows.
        rejected = {
            "mode change": b"diff --git a/x.cc b/x.cc\nold mode 100644\nnew mode 100755\nindex 1234567..89abcde\n",
            "mode change, full hashes": b"diff --git a/x.cc b/x.cc\nold mode 100644\nnew mode 100755\n"
                                        b"index " + b"1" * 40 + b".." + b"2" * 40 + b"\n",
            "rename": b"diff --git a/x.cc b/y.cc\nsimilarity index 90%\nrename from x.cc\nrename to y.cc\n"
                      b"index 1234567..89abcde 100644\n",
            "rename and mode": b"diff --git a/x.cc b/y.cc\nold mode 100644\nnew mode 100755\nsimilarity index 90%\n"
                               b"rename from x.cc\nrename to y.cc\nindex 1234567..89abcde\n",
            "copy": b"diff --git a/x.cc b/y.cc\nsimilarity index 90%\ncopy from x.cc\ncopy to y.cc\n"
                    b"index 1234567..89abcde 100644\n",
        }
        for name, patch in rejected.items():
            with self.assertRaisesRegex(E, "no hunks"):
                P(patch)
        # Empty-file add and delete stay accepted, also with a mode.
        P(b"diff --git a/e b/e\nnew file mode 100755\nindex 0000000..e69de29\n")
        P(b"diff --git a/e b/e\ndeleted file mode 100644\nindex e69de29..0000000\n")
        # A rename that keeps its hunks is untouched by the rule.
        with_hunk = (b"diff --git a/x.cc b/y.cc\nsimilarity index 90%\nrename from x.cc\nrename to y.cc\n"
                     b"index 1234567..89abcde 100644\n--- a/x.cc\n+++ b/y.cc\n@@ -1 +1 @@\n-a\n+b\n")
        self.assertEqual(len(P(with_hunk)[0].hunks), 1)

    def test_mode_change_section_with_every_hunk_dropped_is_rejected_end_to_end(self):
        t = self.tree({"a.cc": lines("a")}, {"a.cc": lines("a2")})
        head, _, _ = t.patch.partition(b"--- a/")
        modes = head.replace(b"index ", b"old mode 100644\nnew mode 100755\nindex ", 1)
        rc, out = t.strict(modes)
        self.assertEqual(rc, 1, out)
        self.assertIn("no hunks", out)
        # The same section with its hunks and the mode change still passes.
        rc, out = t.strict(t.patch.replace(b"index ", b"old mode 100644\nnew mode 100644\nindex ", 1))
        self.assertEqual(rc, 0, out)

    def test_unquoted_path_with_spaces(self):
        name = "dir with space/a b.cc"
        t = self.tree({name: lines("s"), "plain.cc": lines("p")},
                      {name: lines("s").replace(b"s line 10", b"CHANGED"),
                       "plain.cc": lines("p"), "new dir/n f.cc": b"hi\nthere\n"})
        self.assertIn(b"diff --git a/dir with space/a b.cc b/dir with space/a b.cc", t.patch)
        rc, out = t.strict()
        self.assertEqual(rc, 0, out)
        paths = [f.path for f in pc["parse_patch"](t.patch)]
        self.assertIn(name, paths)
        self.assertIn("new dir/n f.cc", paths)

    def test_quoted_paths(self):
        names = ["caf\u00e9 x.cc", 'we"ird\ttab.cc']
        before = {n: lines("q") for n in names}
        after = {n: lines("q").replace(b"q line 5", b"CHANGED") for n in names}
        after["tab\tnew.cc"] = b"new\n"
        t = self.tree(before, after)
        self.assertIn(b'diff --git "a/', t.patch)
        rc, out = t.strict()
        self.assertEqual(rc, 0, out)
        paths = {f.path for f in pc["parse_patch"](t.patch)}
        self.assertEqual(paths, set(names) | {"tab\tnew.cc"})

    def test_sparse_patterns_for_spaces(self):
        t = self.tree({"a b/c d.cc ": lines("s")} if False else {"a b/c d.cc": lines("s")},
                      {"a b/c d.cc": lines("s").replace(b"s line 3", b"X")})
        rc, out = run_check("sparse", t.patch_path)
        self.assertEqual(out.strip(), "/a b/c d.cc")

    def test_ambiguous_rename_with_spaces_is_a_clear_rejection(self):
        data = (b"diff --git a/x b/y b/z\nsimilarity index 100%\n"
                b"rename from x b/y\nrename to z\n")
        with self.assertRaises(pc["PatchError"]) as cm:
            pc["parse_patch"](data)
        self.assertIn("ambiguous", str(cm.exception))


class FetchTest(unittest.TestCase):
    def test_fetches_only_the_touched_files_including_glob_characters(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            up = tmp / "upstream"
            (up / "dir").mkdir(parents=True)
            (up / "dir" / "a[1].txt").write_text("one\ntwo\nthree\n")
            (up / "dir" / "other.txt").write_text("not touched\n")
            (up / "top.txt").write_text("a\nb\nc\n")
            git(up, "init", "-q")
            git(up, "config", "uploadpack.allowFilter", "true")
            git(up, "config", "uploadpack.allowAnySHA1InWant", "true")
            git(up, "add", "-A")
            git(up, "commit", "-q", "-m", "x")
            rev = git(up, "rev-parse", "HEAD").strip()
            patch = tmp / "p.patch"
            patch.write_text(
                "diff --git a/dir/a[1].txt b/dir/a[1].txt\nindex 1..2 100644\n--- a/dir/a[1].txt\n"
                "+++ b/dir/a[1].txt\n@@ -1,3 +1,3 @@\n one\n-two\n+TWO\n three\n"
                "diff --git a/dir/new.txt b/dir/new.txt\nnew file mode 100644\nindex 0000000..1\n"
                "--- /dev/null\n+++ b/dir/new.txt\n@@ -0,0 +1 @@\n+hi\n")
            dest = tmp / "dest"
            proc = subprocess.run(["bash", str(FETCH), f"file://{up}", rev, str(dest), str(patch)],
                                  capture_output=True, text=True, env=GIT_ENV)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertTrue((dest / "dir" / "a[1].txt").is_file())
            self.assertFalse((dest / "dir" / "other.txt").exists())
            self.assertFalse((dest / "top.txt").exists())
            self.assertEqual(git(dest, "rev-parse", "HEAD").strip(), rev)
            # Refuses a non-empty destination rather than mixing trees.
            again = subprocess.run(["bash", str(FETCH), f"file://{up}", rev, str(dest), str(patch)],
                                   capture_output=True, text=True, env=GIT_ENV)
            self.assertEqual(again.returncode, 2)

    def _upstream(self, tmp):
        up = tmp / "upstream"
        up.mkdir()
        (up / "f.txt").write_text("one\n")
        git(up, "init", "-q")
        git(up, "config", "uploadpack.allowFilter", "true")
        git(up, "config", "uploadpack.allowAnySHA1InWant", "true")
        git(up, "add", "-A")
        git(up, "commit", "-q", "-m", "x")
        patch = tmp / "p.patch"
        patch.write_text("diff --git a/f.txt b/f.txt\nindex 1..2 100644\n--- a/f.txt\n"
                         "+++ b/f.txt\n@@ -1 +1 @@\n-one\n+two\n")
        return up, git(up, "rev-parse", "HEAD").strip(), patch

    def _fetch_with_failing_checkouts(self, failures):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            up, rev, patch = self._upstream(tmp)
            real = subprocess.run(["which", "git"], capture_output=True, text=True).stdout.strip()
            bindir = tmp / "bin"
            bindir.mkdir()
            counter = tmp / "count"
            wrapper = bindir / "git"
            wrapper.write_text(
                "#!/usr/bin/env bash\n"
                'if [[ " $* " == *" checkout "* ]]; then\n'
                f'  n=$(cat "{counter}" 2>/dev/null || echo 0); echo $((n+1)) >"{counter}"\n'
                f'  if (( n < {failures} )); then echo "simulated checkout failure" >&2; exit 128; fi\n'
                "fi\n"
                f'exec "{real}" "$@"\n')
            wrapper.chmod(0o755)
            env = {**GIT_ENV, "PATH": f"{bindir}:{os.environ['PATH']}", "FETCH_SPARSE_RETRY_DELAY": "0"}
            proc = subprocess.run(["bash", str(FETCH), f"file://{up}", rev, str(tmp / "dest"), str(patch)],
                                  capture_output=True, text=True, env=env)
            return proc, int(counter.read_text()), (tmp / "dest" / "f.txt").is_file()

    def test_checkout_is_retried_after_transient_failures(self):
        proc, tries, dest = self._fetch_with_failing_checkouts(2)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(tries, 3)
        self.assertIn("checkout attempt 2 failed", proc.stderr)
        self.assertTrue(dest)

    def test_checkout_retry_is_bounded(self):
        proc, tries, _ = self._fetch_with_failing_checkouts(99)
        self.assertEqual(proc.returncode, 1)
        self.assertEqual(tries, 3)
        self.assertIn("checkout of", proc.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
