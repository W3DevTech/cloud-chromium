#!/usr/bin/env python3
"""Tests for patch-check.py (upgrade trial, sparse patterns) and fetch-sparse.sh, on small local fixtures.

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
LAYOUT_TOOL = HERE / "source-layout.py"
pc = runpy.run_path(str(CHECK))

GIT_ENV = {**os.environ, "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@example.com",
           "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@example.com",
           "GIT_CONFIG_GLOBAL": "/dev/null", "GIT_CONFIG_SYSTEM": "/dev/null", "PYTHONDONTWRITEBYTECODE": "1"}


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


def make_patch(root, before, after):
    """A git patch (bytes) turning {path: bytes} into {path: bytes}, paths relative to the tree root."""
    root = Path(root)
    for name, files in (("base", before), ("work", after)):
        for rel, data in files.items():
            path = root / name / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
    out = subprocess.run(
        ["git", "diff", "--no-index", "--no-color", "--binary", "--no-renames", "--src-prefix=a/",
         "--dst-prefix=b/", "base", "work"], cwd=root, env=GIT_ENV, capture_output=True).stdout
    for old, new in ((b"a/base/", b"a/"), (b"b/base/", b"b/"), (b"a/work/", b"a/"), (b"b/work/", b"b/")):
        out = out.replace(old, new)
    return out


STRINGS = ('<message name="A">Welcome to Chromium</message>\n'
           '<message name="B" desc="About Chromium">Chromium updated</message>\n'
           '<!-- Chromium comment -->\n'
           '<message name="C">Plain</message>\n')


class Fixture:
    """A fork tree (git repo) and a layout: two feature patches, branding rules, one overlay file.

    The Chromium tree holds src/a.cc, src/b.cc, src/c.cc, res/strings.grd (with product names) and
    bin/icon.bin. Patch 0100-alpha edits a.cc (two hunks) and b.cc; patch 0200-beta edits the branded
    strings file (against its branded content, as exported) and changes the binary icon.
    """

    def __init__(self, root):
        self.root = Path(root)
        self.fork = self.root / "fork"
        self.layout = self.root / "chromium"
        base = {"src/a.cc": numbered("a.cc").encode(), "src/b.cc": numbered("b.cc").encode(),
                "src/c.cc": numbered("c.cc").encode(), "res/strings.grd": STRINGS.encode(),
                "bin/icon.bin": b"\x00\x01binary-old\x02" * 8}
        self.fork.mkdir()
        for rel, data in base.items():
            (self.fork / rel).parent.mkdir(parents=True, exist_ok=True)
            (self.fork / rel).write_bytes(data)
        git(self.fork, "init", "-q")
        git(self.fork, "add", "-A")
        git(self.fork, "commit", "-q", "-m", "base")
        self.base = git(self.fork, "rev-parse", "HEAD").strip()
        a = numbered("a.cc").splitlines(keepends=True)
        a[9], a[44] = "a.cc CHANGED ten\n", "a.cc CHANGED forty-five\n"
        b = numbered("b.cc").splitlines(keepends=True)
        b.insert(30, "b.cc inserted\n")
        alpha = make_patch(self.root / "pa", {"src/a.cc": base["src/a.cc"], "src/b.cc": base["src/b.cc"]},
                           {"src/a.cc": "".join(a).encode(), "src/b.cc": "".join(b).encode()})
        branded = STRINGS.replace("Welcome to Chromium", "Welcome to CloudChromium")
        beta = make_patch(self.root / "pb", {"res/strings.grd": branded.encode(), "bin/icon.bin": base["bin/icon.bin"]},
                          {"res/strings.grd": branded.replace("Plain", "Plain edited").encode(),
                           "bin/icon.bin": b"\x00\x01binary-new\x02" * 9})
        self.patches = {"0100-alpha.patch": alpha, "0200-beta.patch": beta}
        self.write_layout()

    def write_layout(self, rules=None, overlay=None):
        import shutil
        if self.layout.exists():
            shutil.rmtree(self.layout)
        (self.layout / "patches").mkdir(parents=True)
        (self.layout / "branding").mkdir()
        conf = {"format": 1, "unsorted_patch": "9900-unsorted.patch", "ignore": [], "overlay": ["ours/"],
                "patches": [{"name": "0100-alpha.patch", "description": "Alpha feature.", "paths": ["src/*.cc"]},
                            {"name": "0200-beta.patch", "description": "Beta feature.",
                             "paths": ["res/strings.grd", "bin/icon.bin"]}]}
        (self.layout / "layout.json").write_text(json.dumps(conf))
        rules = rules if rules is not None else [{"path": "res/strings.grd", "rules": [{
            "id": "product-name", "find": "\\bChromium\\b", "replace": "CloudChromium",
            "skip": ["desc=\"", "<!\\-\\-"], "count": 1}]}]
        (self.layout / "branding" / "rules.json").write_text(json.dumps({"format": 1, "files": rules}))
        (self.layout / "patches" / "series").write_text("".join(n + "\n" for n in self.patches))
        for name, data in self.patches.items():
            (self.layout / "patches" / name).write_bytes(
                b"# " + name.encode() + b"\n# Fixture header.\n\n" + data)
        for rel, text in (overlay if overlay is not None else {"ours/new.cc": "ours\n"}).items():
            (self.layout / "overlay" / rel).parent.mkdir(parents=True, exist_ok=True)
            (self.layout / "overlay" / rel).write_text(text)

    def source(self, name, mutate=None):
        """A copy of the fork's files with an optional mutation (a plain directory, as a fetched sparse tree)."""
        dest = self.root / name
        subprocess.run(["cp", "-a", str(self.fork), str(dest)], check=True)
        if mutate:
            mutate(dest)
        return dest


class TrialTest(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.fx = Fixture(self._tmp.name)

    def trial(self, source, expect=0):
        out_json = Path(self._tmp.name) / "t.json"
        summary = Path(self._tmp.name) / "t.md"
        for p in (out_json, summary):
            if p.exists():
                p.unlink()
        rc, out = run_check("trial", self.fx.layout, source, "--label", "v1", "--json", out_json,
                            "--summary", summary)
        self.assertEqual(rc, expect, out)
        if expect:
            return None, None, out
        return json.loads(out_json.read_text()), summary.read_text(), out

    def test_unchanged_source_has_no_failures(self):
        data, md, _ = self.trial(self.fx.source("same"))
        self.assertEqual((data["failed"], data["shifted"], data["branding_failed"], data["binary_failed"]), (0, 0, 0, 0))
        self.assertEqual(data["edits"], 4)       # a.cc 2 hunks, b.cc 1, strings.grd 1
        self.assertEqual([p["name"] for p in data["patches"]], ["0100-alpha.patch", "0200-beta.patch"])
        self.assertEqual([(p["edits"], p["failed"]) for p in data["patches"]], [(3, 0), (1, 0)])
        self.assertEqual(data["branding_total"], 1)
        self.assertEqual(data["new_file_collisions"], [])
        self.assertIn("`0200-beta.patch`", md)

    def test_failed_and_shifted_edits_are_counted_per_file_and_per_feature_patch(self):
        def mutate(root):
            a = root / "src" / "a.cc"
            a.write_text("pad\n" * 3 + a.read_text().replace("a.cc line 46\n", "a.cc other 46\n"))
            (root / "src" / "b.cc").unlink()
        data, md, out = self.trial(self.fx.source("moved", mutate))
        rows = {r["path"]: r for r in data["rows"]}
        self.assertEqual((rows["src/a.cc"]["shifted"], rows["src/a.cc"]["failed"]), (1, 1))
        self.assertTrue(rows["src/b.cc"]["missing"])
        self.assertEqual(rows["src/a.cc"]["patch"], "0100-alpha.patch")
        alpha, beta = data["patches"]
        self.assertEqual((alpha["failed"], alpha["failed_files"], alpha["files"]), (2, 2, 2))
        self.assertEqual((beta["failed"], beta["failed_files"]), (0, 0))
        self.assertIn("2 of 4", out)
        self.assertIn("1 of 2 feature patches", out)
        self.assertIn("| `0100-alpha.patch` | `src/b.cc` |", md)
        self.assertIn("file missing upstream", md)

    def test_reduced_context_counts_fewer_failures(self):
        # Only the outermost context line differs: fails with 3 lines, passes with 1.
        src = self.fx.source("outer", lambda r: (r / "src" / "b.cc").write_text(
            (r / "src" / "b.cc").read_text().replace("b.cc line 28\n", "b.cc changed 28\n")))
        data, _, _ = self.trial(src)
        self.assertEqual((data["failed"], data["failed_c1"]), (1, 0))

    def test_branding_rules_that_no_longer_match_are_reported_not_hidden(self):
        def mutate(root):
            grd = root / "res" / "strings.grd"
            grd.write_text(grd.read_text().replace("Welcome to Chromium", "Welcome to Chromium, Chromium"))
        data, md, out = self.trial(self.fx.source("rebranded", mutate))
        self.assertEqual((data["branding_failed"], data["branding_total"]), (1, 1))
        row = data["branding"][0]
        self.assertEqual((row["path"], row["rule"], row["expected"], row["found"], row["state"]),
                         ("res/strings.grd", "product-name", 1, 2, "count changed"))
        self.assertIn("branding rules that no longer match: 1 of 1", out)
        self.assertIn("| `res/strings.grd` | `product-name` | 1 | 2 | count changed |", md)

        def gone(root):
            grd = root / "res" / "strings.grd"
            grd.write_text(grd.read_text().replace("Chromium", "Browser"))
        data, md, _ = self.trial(self.fx.source("gone", gone))
        self.assertEqual(data["branding"][0]["state"], "string missing")
        def no_file(root):
            (root / "res" / "strings.grd").unlink()
        data, md, _ = self.trial(self.fx.source("nofile", no_file))
        self.assertEqual(data["branding"][0]["state"], "file missing")
        self.assertEqual(data["failed"], 1)        # the beta edit of that file cannot be placed either

    def test_patches_are_placed_against_the_branded_content(self):
        # The beta patch was cut against the branded file; the raw upstream file only matches after the rules.
        data, _, _ = self.trial(self.fx.source("raw"))
        beta = data["patches"][1]
        self.assertEqual((beta["edits"], beta["failed"]), (1, 0))

    def test_changed_binary_blob_and_new_file_collision(self):
        def mutate(root):
            (root / "bin" / "icon.bin").write_bytes(b"upstream changed the icon")
            (root / "ours").mkdir()
            (root / "ours" / "new.cc").write_text("upstream now has this\n")
        data, md, out = self.trial(self.fx.source("icon", mutate))
        self.assertEqual((data["binary_total"], data["binary_failed"]), (1, 1))
        self.assertEqual(data["binary"][0]["patch"], "0200-beta.patch")
        self.assertEqual(data["new_file_collisions"], ["ours/new.cc"])
        self.assertIn("`bin/icon.bin` (changed, 0200-beta.patch)", md)

    def test_broken_patch_or_rules_are_an_error_not_a_count(self):
        src = self.fx.source("x")
        path = self.fx.layout / "patches" / "0100-alpha.patch"
        path.write_bytes(path.read_bytes()[:300])
        rc, out = run_check("trial", self.fx.layout, src, "--label", "v")
        self.assertEqual(rc, 2, out)
        self.fx.write_layout()
        (self.fx.layout / "branding" / "rules.json").write_text("{not json")
        rc, out = run_check("trial", self.fx.layout, src, "--label", "v")
        self.assertEqual(rc, 2, out)

    def test_report_has_per_patch_and_branding_columns(self):
        data, _, _ = self.trial(self.fx.source("a"))
        j = Path(self._tmp.name) / "t.json"
        rc, out = run_check("report", j)
        self.assertEqual(rc, 0, out)
        self.assertIn("Branding rules not matching", out)
        self.assertIn("| `0100-alpha.patch` | 0 of 3 (0) |", out)

    def test_trial_agrees_with_the_strict_tool(self):
        """The counting must say 'all fine' exactly when source-layout.py tree applies strictly."""
        def tree(fork):
            proc = subprocess.run([sys.executable, str(LAYOUT_TOOL), "tree", "--layout", str(self.fx.layout),
                                   "--fork", str(fork), "--base", self.fx.base],
                                  capture_output=True, text=True, env=GIT_ENV)
            return proc.returncode, proc.stdout + proc.stderr
        data, _, _ = self.trial(self.fx.fork)
        rc, out = tree(self.fx.fork)
        self.assertEqual(rc, 0, out)
        self.assertEqual((data["failed"], data["shifted"], data["branding_failed"]), (0, 0, 0))
        # a branding drift: both must notice
        grd = self.fx.fork / "res" / "strings.grd"
        grd.write_text(grd.read_text() + "<message name=\"D\">More Chromium</message>\n")
        git(self.fx.fork, "add", "-A")
        git(self.fx.fork, "commit", "-q", "-m", "more Chromium")
        self.fx.base = git(self.fx.fork, "rev-parse", "HEAD").strip()
        data, _, _ = self.trial(self.fx.fork)
        rc, out = tree(self.fx.fork)
        self.assertNotEqual(rc, 0)
        self.assertIn("count changed", out)
        self.assertEqual(data["branding_failed"], 1)


class SparseTest(unittest.TestCase):
    def test_patterns_cover_patch_targets_branding_files_and_overlay_paths(self):
        with tempfile.TemporaryDirectory() as tmp:
            fx = Fixture(tmp)
            rc, out = run_check("sparse", fx.layout)
            self.assertEqual(rc, 0, out)
            self.assertEqual(set(out.split()), {"/src/a.cc", "/src/b.cc", "/res/strings.grd", "/bin/icon.bin",
                                                "/ours/new.cc"})

    def test_glob_characters_and_spaces_are_escaped(self):
        with tempfile.TemporaryDirectory() as tmp:
            fx = Fixture(tmp)
            fx.patches = {"0100-alpha.patch": make_patch(
                Path(tmp) / "odd", {"a b/c[1] d.cc": b"x\ny\nz\n"}, {"a b/c[1] d.cc": b"x\nY\nz\n"})}
            fx.write_layout(rules=[], overlay={})
            rc, out = run_check("sparse", fx.layout)
            self.assertEqual(rc, 0, out)
            self.assertEqual(out.strip(), "/a b/c\\[1\\] d.cc")


class ParseTest(unittest.TestCase):
    def test_header_comments_before_the_first_diff_are_skipped(self):
        files = pc["parse_patch"](b"# 0100-x.patch\n# Description.\n\n"
                                  b"diff --git a/f b/f\nindex 1..2 100644\n--- a/f\n+++ b/f\n@@ -1 +1 @@\n-a\n+b\n")
        self.assertEqual([f.path for f in files], ["f"])

    def test_other_text_before_the_first_diff_is_still_rejected(self):
        with self.assertRaises(pc["PatchError"]):
            pc["parse_patch"](b"garbage\ndiff --git a/f b/f\n--- a/f\n+++ b/f\n@@ -1 +1 @@\n-a\n+b\n")

    def test_truncated_patch_is_rejected(self):
        patch = make_patch(tempfile.mkdtemp(), {"f": numbered("f").encode()}, {"f": numbered("f").replace("f line 5", "X").encode()})
        with self.assertRaises(pc["PatchError"]):
            pc["parse_patch"](patch[:-30])

    def test_paths_with_spaces_and_quotes(self):
        names = ["dir with space/a b.cc", "caf\u00e9 x.cc", 'we"ird\ttab.cc']
        tmp = tempfile.mkdtemp()
        patch = make_patch(tmp, {n: numbered("q", 20).encode() for n in names},
                           {**{n: numbered("q", 20).replace("q line 5", "CHANGED").encode() for n in names},
                            "tab\tnew.cc": b"new\n"})
        paths = {f.path for f in pc["parse_patch"](patch)}
        self.assertEqual(paths, set(names) | {"tab\tnew.cc"})

    def test_ambiguous_rename_with_spaces_is_a_clear_rejection(self):
        data = (b"diff --git a/x b/y b/z\nsimilarity index 100%\n"
                b"rename from x b/y\nrename to z\n")
        with self.assertRaises(pc["PatchError"]) as cm:
            pc["parse_patch"](data)
        self.assertIn("ambiguous", str(cm.exception))

    def test_binary_patch_is_decoded(self):
        patch = make_patch(tempfile.mkdtemp(), {"b.bin": b"\x00old" * 10}, {"b.bin": b"\x00new" * 12})
        (f,) = pc["parse_patch"](patch)
        self.assertTrue(f.binary)
        self.assertTrue(f.bin_sections)


class FetchTest(unittest.TestCase):
    def _layout(self, tmp, paths):
        """A layout folder whose one patch edits the given paths."""
        layout = tmp / "layout"
        (layout / "patches").mkdir(parents=True)
        (layout / "branding").mkdir()
        (layout / "layout.json").write_text(json.dumps({
            "format": 1, "unsorted_patch": "9900-unsorted.patch", "ignore": [], "overlay": ["ours/"],
            "patches": [{"name": "0100-x.patch", "description": "x", "paths": paths}]}))
        (layout / "branding" / "rules.json").write_text(json.dumps({"format": 1, "files": []}))
        (layout / "patches" / "series").write_text("0100-x.patch\n")
        body = "".join(
            f"diff --git a/{p} b/{p}\nindex 1..2 100644\n--- a/{p}\n+++ b/{p}\n@@ -1,3 +1,3 @@\n one\n-two\n+TWO\n three\n"
            for p in paths)
        (layout / "patches" / "0100-x.patch").write_text("# 0100-x.patch\n\n" + body)
        (layout / "overlay" / "ours").mkdir(parents=True)
        (layout / "overlay" / "ours" / "new.txt").write_text("hi\n")
        return layout

    def _upstream(self, tmp, files):
        up = tmp / "upstream"
        for rel, text in files.items():
            (up / rel).parent.mkdir(parents=True, exist_ok=True)
            (up / rel).write_text(text)
        git(up, "init", "-q")
        git(up, "config", "uploadpack.allowFilter", "true")
        git(up, "config", "uploadpack.allowAnySHA1InWant", "true")
        git(up, "add", "-A")
        git(up, "commit", "-q", "-m", "x")
        return up, git(up, "rev-parse", "HEAD").strip()

    def test_fetches_only_the_files_the_layout_touches_including_glob_characters(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            up, rev = self._upstream(tmp, {"dir/a[1].txt": "one\ntwo\nthree\n", "dir/other.txt": "not touched\n",
                                           "top.txt": "a\nb\nc\n"})
            layout = self._layout(tmp, ["dir/a[1].txt"])
            dest = tmp / "dest"
            proc = subprocess.run(["bash", str(FETCH), f"file://{up}", rev, str(dest), str(layout)],
                                  capture_output=True, text=True, env=GIT_ENV)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertTrue((dest / "dir" / "a[1].txt").is_file())
            self.assertFalse((dest / "dir" / "other.txt").exists())
            self.assertFalse((dest / "top.txt").exists())
            self.assertEqual(git(dest, "rev-parse", "HEAD").strip(), rev)
            # Refuses a non-empty destination rather than mixing trees.
            again = subprocess.run(["bash", str(FETCH), f"file://{up}", rev, str(dest), str(layout)],
                                   capture_output=True, text=True, env=GIT_ENV)
            self.assertEqual(again.returncode, 2)
            # and a missing layout folder
            bad = subprocess.run(["bash", str(FETCH), f"file://{up}", rev, str(tmp / "d2"), str(tmp / "nope")],
                                 capture_output=True, text=True, env=GIT_ENV)
            self.assertEqual(bad.returncode, 2)

    def _fetch_with_failing_checkouts(self, failures):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            up, rev = self._upstream(tmp, {"f.txt": "one\ntwo\nthree\n"})
            layout = self._layout(tmp, ["f.txt"])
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
            proc = subprocess.run(["bash", str(FETCH), f"file://{up}", rev, str(tmp / "dest"), str(layout)],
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
