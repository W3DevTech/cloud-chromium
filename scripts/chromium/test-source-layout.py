#!/usr/bin/env python3
"""Tests for source-layout.py on small git fixtures, plus (when deps/chromium has the
pinned base) on the real Chromium base.

Run: python3 scripts/chromium/test-source-layout.py
     python3 scripts/chromium/test-source-layout.py RealBaseTests   (the real-base part only)
"""
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
TOOL = HERE / "source-layout.py"
REPO = HERE.parent.parent
sl = runpy.run_path(str(TOOL))

GIT_ENV = {**os.environ, "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@example.com",
           "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@example.com",
           "GIT_CONFIG_GLOBAL": "/dev/null", "GIT_CONFIG_SYSTEM": "/dev/null",
           "PYTHONDONTWRITEBYTECODE": "1"}
for key in ("GIT_DIR", "GIT_INDEX_FILE", "GIT_WORK_TREE", "CC_FORK_DIR"):
    GIT_ENV.pop(key, None)


def git(cwd, *args, check=True, env=None):
    proc = subprocess.run(["git", *args], cwd=str(cwd), env=env or GIT_ENV, capture_output=True)
    if check and proc.returncode:
        raise AssertionError("git %s failed: %s" % (args, proc.stderr.decode()))
    return proc.stdout.decode("utf-8", "replace")


def tool(*args, env=None):
    proc = subprocess.run([sys.executable, str(TOOL), *map(str, args)], capture_output=True,
                          env=env or GIT_ENV)
    return proc.returncode, proc.stdout.decode("utf-8", "replace") + proc.stderr.decode("utf-8", "replace")


def numbered(name, n=60):
    return "".join("%s line %d\n" % (name, i) for i in range(1, n + 1))


def write(path, data, mode=None):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data if isinstance(data, bytes) else data.encode())
    if mode:
        os.chmod(str(path), mode)


def tree_of(work, exclude=()):
    """Git tree id of a working directory (everything not ignored by git), via a temporary index."""
    tmp = tempfile.mkdtemp()
    try:
        env = {**GIT_ENV, "GIT_INDEX_FILE": os.path.join(tmp, "index")}
        git(work, "read-tree", "HEAD", env=env)
        git(work, "add", "-A", env=env)
        for path in exclude:
            git(work, "rm", "--cached", "-q", "--ignore-unmatch", path, env=env)
        return git(work, "write-tree", env=env).strip()
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def snapshot(root, skip_git=True):
    """{relpath: (bytes, exec)} of every file below root."""
    out = {}
    for dirpath, dirnames, filenames in os.walk(str(root)):
        if skip_git and ".git" in dirnames:
            dirnames.remove(".git")
        for name in filenames:
            full = os.path.join(dirpath, name)
            with open(full, "rb") as f:
                out[os.path.relpath(full, str(root))] = (f.read(), bool(os.stat(full).st_mode & 0o100))
    return out


BRANDING_TEXT = (
    "<grit>\n"
    '  <message name="IDS_A" desc="Desc mentions Chromium here.">\n'
    "    Welcome to Chromium\n"
    "  </message>\n"
    '  <message name="IDS_B" desc="x">\n'
    "    Chromium is fast. Chromium is stable.\n"
    "    <ph>$1<ex>Chromium</ex></ph>\n"
    "  </message>\n"
    "  <!-- Chromium comment -->\n"
    "  The Chromium Authors\n"
    "  Running on ChromiumOS and https://www.chromium.org/ stays.\n"
    "</grit>\n")
RULES = {"format": 1, "files": [
    {"path": "strings/app.grd", "rules": [
        {"id": "product-name", "find": r"\bChromium\b", "replace": "CloudChromium", "count": 3,
         "skip": ['desc="', "<!--", "Chromium Authors", "<ex>Chromium</ex>"]}]},
    {"path": "theme/BRANDING", "rules": [
        {"id": "full-name", "find": "^PRODUCT=Chromium$", "replace": "PRODUCT=CloudChromium", "count": 1}]}]}
CONF = {"format": 1, "unsorted_patch": "9900-unsorted.patch",
        "ignore": [{"path": "stray.txt", "reason": "stray file in the developer checkout"}],
        "overlay": ["cloud/", "extra/*.h"],
        "patches": [
            {"name": "0100-feature-a.patch", "description": "Feature A.\nSecond line.", "paths": ["src/a.cc", "tools/", "keep/"]},
            {"name": "0200-feature-b.patch", "description": "Feature B.", "paths": ["src/b.cc", "data/", "src/nonl.cc", "src/modes.sh"]}]}


class Env:
    """A fake Chromium base repo plus a developer checkout with our edits on top."""

    def __init__(self, test, submodule=False):
        self.root = Path(tempfile.mkdtemp(prefix="cc-layout-test-"))
        test.addCleanup(shutil.rmtree, str(self.root), True)
        self.fork = self.root / "fork"          # the pinned base, checked out
        self.dev = self.root / "dev"            # developer working tree with edits
        self.layout = self.root / "layout"
        self.fork.mkdir()
        git(self.fork, "init", "-q", ".")
        write(self.fork / "src/a.cc", numbered("a.cc"))
        write(self.fork / "src/b.cc", numbered("b.cc"))
        write(self.fork / "src/nonl.cc", "no newline at end")
        write(self.fork / "src/modes.sh", "#!/bin/sh\necho hi\n", 0o644)
        write(self.fork / "strings/app.grd", BRANDING_TEXT)
        write(self.fork / "theme/BRANDING", "PRODUCT=Chromium\nOTHER=1\n")
        write(self.fork / "data/icon.bin", bytes(range(256)) * 8)
        write(self.fork / "keep/c.txt", "to be deleted\n")
        write(self.fork / ".gitignore", "out/\n")
        write(self.fork / "tools/run.sh", "#!/bin/sh\necho run\n", 0o755)
        if submodule:
            sub = self.root / "subrepo"
            sub.mkdir()
            git(sub, "init", "-q", ".")
            write(sub / "lib.c", "int lib;\n")
            git(sub, "add", "-A")
            git(sub, "commit", "-qm", "sub")
            git(self.fork, "-c", "protocol.file.allow=always", "submodule", "add", "-q", str(sub), "third_party/sub")
        git(self.fork, "add", "-A")
        git(self.fork, "commit", "-qm", "base")
        self.base = git(self.fork, "rev-parse", "HEAD").strip()
        git(self.root, "clone", "-q", str(self.fork), str(self.dev))
        if submodule:
            git(self.dev, "-c", "protocol.file.allow=always", "submodule", "update", "--init", "-q")
        self.edit_dev(self.dev)
        write(self.layout / "layout.json", json.dumps(self.conf(), indent=2) + "\n")
        write(self.layout / "branding/rules.json", json.dumps(RULES, indent=2) + "\n")
        write(self.layout / "patches/series", "")

    def conf(self):
        """layout.json for this fixture: CONF plus the base record that names the fixture's base commit."""
        conf = json.loads(json.dumps(CONF))
        conf["base"] = {"commit": self.base, "version": "1.2.3.4", "tag": "1.2.3.4",
                        "upstream": "https://example.invalid/chromium/src"}
        return conf

    @staticmethod
    def edit_dev(dev):
        a = numbered("a.cc").splitlines(keepends=True)
        a[9] = "a.cc CHANGED ten\n"
        a[44] = "a.cc CHANGED forty-five\n"
        write(dev / "src/a.cc", "".join(a))
        b = numbered("b.cc").splitlines(keepends=True)
        b.insert(30, "b.cc inserted\n")
        write(dev / "src/b.cc", "".join(b))
        write(dev / "src/nonl.cc", "no newline at end, changed")
        os.chmod(str(dev / "src/modes.sh"), 0o755)
        write(dev / "strings/app.grd", BRANDING_TEXT.replace("Welcome to Chromium", "Welcome to CloudChromium")
              .replace("Chromium is fast. Chromium is stable.", "CloudChromium is fast. CloudChromium is stable."))
        write(dev / "theme/BRANDING", "PRODUCT=CloudChromium\nOTHER=1\n")
        write(dev / "data/icon.bin", bytes(reversed(range(256))) * 8 + b"\0\1\2")
        os.remove(str(dev / "keep/c.txt"))
        write(dev / "cloud/x.cc", "// ours\r\nint x;  \r\n", None)
        write(dev / "cloud/sub/y.h", "#pragma once\n")
        write(dev / "cloud/run.sh", "#!/bin/sh\n", 0o755)
        write(dev / "extra/e.h", "// extra\n")
        write(dev / "stray.txt", "")

    def run(self, *args, fork=None):
        return tool(*args, "--layout", self.layout, "--fork", fork or self.dev, "--base", self.base)

    def export(self, *extra):
        rc, out = self.run("export", *extra)
        assert rc == 0, out
        return out

    def clean_clone(self, name="clean"):
        dest = self.root / name
        git(self.root, "clone", "-q", str(self.fork), str(dest))
        return dest

    def dev_tree(self):
        return tree_of(self.dev, exclude=["stray.txt"])


class FingerprintTests(unittest.TestCase):
    def folder(self):
        root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, str(root), True)
        write(root / "overlay/a/b.cc", "bb\n")
        write(root / "overlay/z.h", "zz\n", 0o755)
        write(root / "patches/series", "# s\n")
        return root

    def fp(self, root, env=None):
        rc, out = tool("fingerprint", "--layout", root, env=env)
        self.assertEqual(rc, 0, out)
        return out.strip()

    def test_known_answer(self):
        # Pins the hash format: if this changes, every recorded fingerprint is invalid.
        root = self.folder()
        expected = hashlib.sha256(
            b"cloudchromium-source-fingerprint v1\n"
            + ("644 3 %s overlay/a/b.cc\n" % hashlib.sha256(b"bb\n").hexdigest()).encode()
            + ("755 3 %s overlay/z.h\n" % hashlib.sha256(b"zz\n").hexdigest()).encode()
            + ("644 4 %s patches/series\n" % hashlib.sha256(b"# s\n").hexdigest()).encode()).hexdigest()
        self.assertEqual(self.fp(root), expected)

    def test_independent_of_time_locale_and_creation_order(self):
        root = self.folder()
        first = self.fp(root)
        other = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, str(other), True)
        write(other / "patches/series", "# s\n")       # created in the opposite order
        write(other / "overlay/z.h", "zz\n", 0o755)
        write(other / "overlay/a/b.cc", "bb\n")
        for p in other.rglob("*"):
            if p.is_file():
                os.utime(str(p), (1, 1))
        self.assertEqual(self.fp(other), first)
        for loc in ("C", "tr_TR.UTF-8", "de_DE.UTF-8"):
            self.assertEqual(self.fp(root, env={**GIT_ENV, "LC_ALL": loc, "LANG": loc}), first)

    def test_changes_with_every_ingredient(self):
        root = self.folder()
        base = self.fp(root)
        seen = {base}
        for mutate in (lambda: write(root / "overlay/a/b.cc", "bc\n"),
                       lambda: os.chmod(str(root / "overlay/a/b.cc"), 0o755),
                       lambda: os.rename(str(root / "overlay/z.h"), str(root / "overlay/y.h")),
                       lambda: write(root / "overlay/new.cc", "")):
            mutate()
            fp = self.fp(root)
            self.assertNotIn(fp, seen)
            seen.add(fp)

    def test_ignores_fingerprint_file_and_finder_litter(self):
        root = self.folder()
        base = self.fp(root)
        write(root / "FINGERPRINT", "anything\n")
        write(root / "overlay/.DS_Store", "x")
        self.assertEqual(self.fp(root), base)

    def test_rejects_symlinks(self):
        root = self.folder()
        os.symlink("overlay/z.h", str(root / "link"))
        rc, out = tool("fingerprint", "--layout", root)
        self.assertEqual(rc, 1)
        self.assertIn("link", out)

    def test_same_value_from_a_git_revision(self):
        root = self.folder()
        write(root / "overlay/crlf.txt", b"a\r\nb \r\n")
        write(root / "FINGERPRINT", "ignored\n")
        repo = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, str(repo), True)
        git(repo, "init", "-q", ".")
        git(repo, "config", "core.autocrlf", "true")       # must not matter, given the repo's .gitattributes
        write(repo / ".gitattributes", (REPO / ".gitattributes").read_text())
        shutil.copytree(str(root), str(repo / "chromium"))
        git(repo, "add", "-A")
        git(repo, "commit", "-qm", "layout")
        want = self.fp(root)
        rc, out = tool("fingerprint", "--layout", repo / "chromium", "--rev", "HEAD")
        self.assertEqual((rc, out.strip()), (0, want), out)
        rc, out = tool("fingerprint", "--layout", repo / "chromium", "--rev", "HEAD:chromium")
        self.assertEqual(rc, 1)   # a tree-ish of the folder itself has no 'chromium/' below it

    def test_write_and_check(self):
        root = self.folder()
        self.assertEqual(tool("fingerprint", "--layout", root, "--check")[0], 1)
        self.assertEqual(tool("fingerprint", "--layout", root, "--write")[0], 0)
        self.assertEqual(tool("fingerprint", "--layout", root, "--check")[0], 0)
        write(root / "overlay/z.h", "changed\n", 0o755)
        self.assertEqual(tool("fingerprint", "--layout", root, "--check")[0], 1)


class BrandingRuleTests(unittest.TestCase):
    def test_rules_replace_only_what_they_should(self):
        problems = []
        rules = RULES["files"][0]["rules"]
        out = sl["apply_rules"]("strings/app.grd", BRANDING_TEXT.encode(), rules, problems).decode()
        self.assertEqual(problems, [])
        self.assertIn("Welcome to CloudChromium", out)
        self.assertIn("CloudChromium is fast. CloudChromium is stable.", out)
        self.assertIn('desc="Desc mentions Chromium here."', out)
        self.assertIn("<!-- Chromium comment -->", out)
        self.assertIn("The Chromium Authors", out)
        self.assertIn("<ex>Chromium</ex>", out)
        self.assertIn("ChromiumOS and https://www.chromium.org/", out)

    def test_count_mismatch_and_missing_string_are_reported_with_lines(self):
        rules = RULES["files"][0]["rules"]
        problems = []
        sl["apply_rules"]("strings/app.grd", BRANDING_TEXT.replace("Welcome to Chromium", "Welcome").encode(), rules, problems)
        self.assertEqual(len(problems), 1)
        self.assertIn("expected 3", problems[0])
        self.assertIn("found 2", problems[0])
        self.assertIn("Chromium is fast", problems[0])
        problems = []
        sl["apply_rules"]("strings/app.grd", b"nothing here\n", rules, problems)
        self.assertIn("string is missing", problems[0])

    def test_rules_json_is_validated(self):
        tmp = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, str(tmp), True)
        bad = json.loads(json.dumps(RULES))
        bad["files"][0]["rules"][0]["cuont"] = 1
        write(tmp / "r.json", json.dumps(bad))
        with self.assertRaises(sl["LayoutError"]):
            sl["load_rules"](str(tmp / "r.json"))
        bad = json.loads(json.dumps(RULES))
        bad["files"][0]["rules"][0]["count"] = 0
        write(tmp / "r.json", json.dumps(bad))
        with self.assertRaises(sl["LayoutError"]):
            sl["load_rules"](str(tmp / "r.json"))


class ExportApplyTests(unittest.TestCase):
    def setUp(self):
        self.e = Env(self)

    def test_export_writes_the_expected_layout(self):
        out = self.e.export()
        lay = self.e.layout
        self.assertIn("ignored (layout.json): stray.txt", out)
        self.assertEqual((lay / "patches/series").read_text().split("\n")[1:3],
                         ["0100-feature-a.patch", "0200-feature-b.patch"])
        self.assertTrue((lay / "overlay/cloud/x.cc").read_bytes() == b"// ours\r\nint x;  \r\n")
        self.assertTrue(os.stat(str(lay / "overlay/cloud/run.sh")).st_mode & 0o100)
        self.assertFalse((lay / "overlay/stray.txt").exists())
        a = (lay / "patches/0100-feature-a.patch").read_text()
        self.assertTrue(a.startswith("# 0100-feature-a.patch\n# Feature A.\n# Second line.\n"))
        for path in ("src/a.cc", "keep/c.txt"):
            self.assertIn("diff --git a/%s b/%s" % (path, path), a)
        b = (lay / "patches/0200-feature-b.patch").read_text()
        self.assertIn("GIT binary patch", b)
        self.assertIn("old mode 100644\nnew mode 100755", b)
        # The branded file and BRANDING come from rules: only the non-rule line is a hunk,
        # and no patch contains a rule-only file.
        every = a + b
        self.assertNotIn("theme/BRANDING", every)
        self.assertNotIn("CloudChromium is fast", every)
        self.assertEqual((lay / "FINGERPRINT").read_text().strip(), lay_fingerprint(lay))

    def test_layout_checks_clean_after_export(self):
        self.e.export()
        rc, out = tool("check", "--layout", self.e.layout)
        self.assertEqual(rc, 0, out)

    def test_branded_file_with_extra_edit_gets_a_residual_hunk(self):
        # strings/app.grd has the rule changes plus <extra/>; only <extra/> may be a patch hunk.
        conf = self.e.conf()
        conf["patches"][0]["paths"].append("strings/")
        write(self.e.layout / "layout.json", json.dumps(conf, indent=2) + "\n")
        write(self.e.dev / "strings/app.grd", (self.e.dev / "strings/app.grd").read_text().replace("</grit>", "  <extra/>\n</grit>"))
        self.e.export()
        a = (self.e.layout / "patches/0100-feature-a.patch").read_text()
        self.assertIn("+  <extra/>", a)
        added = [l for l in a.splitlines() if l.startswith("+") and not l.startswith("+++") and "extra" not in l and "cloud" not in l.lower()]
        self.assertEqual([l for l in added if "Chromium" in l], [])
        self.assertNotIn("CloudChromium is fast", a)

    def test_export_twice_is_identical_and_check_passes(self):
        self.e.export()
        first = snapshot(self.e.layout)
        out = self.e.export()
        self.assertEqual(snapshot(self.e.layout), first)
        self.assertIn("0 file(s) written or removed", out)
        rc, out = self.e.run("export", "--check")
        self.assertEqual(rc, 0, out)

    def test_export_check_reports_drift(self):
        self.e.export()
        write(self.e.dev / "cloud/new.cc", "// new\n")
        rc, out = self.e.run("export", "--check")
        self.assertEqual(rc, 1)
        self.assertIn("overlay/cloud/new.cc", out)
        self.assertFalse((self.e.layout / "overlay/cloud/new.cc").exists())

    def test_export_is_read_only_towards_the_fork(self):
        before_status = git(self.e.dev, "status", "--porcelain=v2", "--untracked-files=all")  # refreshes the index first
        before = snapshot(self.e.dev, skip_git=False)    # working tree, index, refs and objects
        self.e.export()
        self.e.export("--check")
        self.assertEqual(snapshot(self.e.dev, skip_git=False), before)
        self.assertEqual(before_status, git(self.e.dev, "status", "--porcelain=v2", "--untracked-files=all"))

    def test_export_then_apply_reproduces_the_tree(self):
        self.e.export()
        clean = self.e.clean_clone()
        rc, out = self.e.run("apply", fork=clean)
        self.assertEqual(rc, 0, out)
        self.assertEqual(tree_of(clean), self.e.dev_tree())
        self.assertEqual((clean / "cloud/x.cc").read_bytes(), b"// ours\r\nint x;  \r\n")
        self.assertTrue(os.stat(str(clean / "cloud/run.sh")).st_mode & 0o100)
        self.assertTrue(os.stat(str(clean / "src/modes.sh")).st_mode & 0o100)
        self.assertFalse((clean / "keep/c.txt").exists())
        grd = (clean / "strings/app.grd").read_text()
        self.assertIn("ChromiumOS and https://www.chromium.org/", grd)
        self.assertIn("The Chromium Authors", grd)
        # the layout's own tree id equals the developer tree's
        rc, out = self.e.run("tree")
        self.assertEqual(out.strip(), self.e.dev_tree())

    def test_apply_is_safe_to_repeat(self):
        self.e.export()
        clean = self.e.clean_clone()
        self.assertEqual(self.e.run("apply", fork=clean)[0], 0)
        before = snapshot(clean)
        rc, out = self.e.run("apply", fork=clean)
        self.assertEqual(rc, 0, out)
        self.assertIn("Already applied", out)
        self.assertEqual(snapshot(clean), before)

    def test_apply_refuses_dirty_and_partial_trees_without_touching_them(self):
        self.e.export()
        clean = self.e.clean_clone()
        write(clean / "src/a.cc", "locally edited\n")
        before = snapshot(clean)
        rc, out = self.e.run("apply", fork=clean)
        self.assertEqual(rc, 1)
        self.assertIn("src/a.cc (modified)", out)
        self.assertEqual(snapshot(clean), before)
        # an overlay path that already exists with other content is dirty too
        clean2 = self.e.clean_clone("clean2")
        write(clean2 / "cloud/x.cc", "mine\n")
        rc, out = self.e.run("apply", fork=clean2)
        self.assertEqual(rc, 1)
        self.assertIn("cloud/x.cc", out)
        # partly applied: apply, then undo one file
        clean3 = self.e.clean_clone("clean3")
        self.assertEqual(self.e.run("apply", fork=clean3)[0], 0)
        shutil.copyfile(str(self.e.fork / "src/b.cc"), str(clean3 / "src/b.cc"))
        before = snapshot(clean3)
        rc, out = self.e.run("apply", fork=clean3)
        self.assertEqual(rc, 1)
        self.assertIn("partly applied", out)
        self.assertEqual(snapshot(clean3), before)

    def test_apply_refuses_wrong_revision_and_supports_dry_run(self):
        self.e.export()
        clean = self.e.clean_clone()
        before = snapshot(clean)
        rc, out = self.e.run("apply", "--dry-run", fork=clean)
        self.assertEqual(rc, 0, out)
        self.assertIn("Would write", out)
        self.assertEqual(snapshot(clean), before)
        git(clean, "commit", "-q", "--allow-empty", "-m", "moved")
        rc, out = self.e.run("apply", fork=clean)
        self.assertEqual(rc, 1)
        self.assertIn("not at the pinned base", out)

    def test_apply_rejects_offsets(self):
        self.e.export()
        # A newer base that shifted src/a.cc by two lines: git apply alone would accept it.
        clean = self.e.clean_clone()
        write(clean / "src/a.cc", "new top 1\nnew top 2\n" + numbered("a.cc"))
        git(clean, "commit", "-qam", "newer base")
        newer = git(clean, "rev-parse", "HEAD").strip()
        rc, out = tool("apply", "--layout", self.e.layout, "--fork", clean, "--base", newer, "--allow-other-base")
        self.assertEqual(rc, 1)
        self.assertIn("loosely", out)
        self.assertIn("offset", out)
        self.assertEqual((clean / "src/a.cc").read_text()[:20], "new top 1\nnew top 2\n")

    def test_apply_rejects_changed_context(self):
        self.e.export()
        clean = self.e.clean_clone()
        a = numbered("a.cc").replace("a.cc line 11\n", "a.cc line eleven\n")
        write(clean / "src/a.cc", a)
        git(clean, "commit", "-qam", "newer base")
        rc, out = tool("apply", "--layout", self.e.layout, "--fork", clean, "--base", git(clean, "rev-parse", "HEAD").strip(),
                     "--allow-other-base")
        self.assertEqual(rc, 1)
        self.assertIn("0100-feature-a.patch does not apply", out)

    def test_branding_rule_failure_lists_what_changed(self):
        self.e.export()
        clean = self.e.clean_clone()
        write(clean / "strings/app.grd", BRANDING_TEXT.replace("Welcome to Chromium", "Welcome to the browser"))
        git(clean, "commit", "-qam", "upgrade")
        rc, out = tool("tree", "--layout", self.e.layout, "--fork", clean, "--base", git(clean, "rev-parse", "HEAD").strip(),
                     "--allow-other-base")
        self.assertEqual(rc, 1)
        self.assertIn("branding rules no longer match", out)
        self.assertIn("strings/app.grd: rule 'product-name'", out)
        self.assertIn("expected 3 replacement(s), found 2", out)

    def test_overlay_file_that_exists_in_base_is_an_error(self):
        self.e.export()
        write(self.e.layout / "overlay/src/a.cc", "x\n")
        conf = self.e.conf()
        conf["overlay"].append("src/")
        write(self.e.layout / "layout.json", json.dumps(conf))
        rc, out = tool("tree", "--layout", self.e.layout, "--fork", self.e.fork, "--base", self.e.base)
        self.assertEqual(rc, 1)
        self.assertIn("already exist", out)

    def test_untracked_file_nobody_claims_fails_and_writes_nothing(self):
        self.e.export()
        before = snapshot(self.e.layout)
        write(self.e.dev / "elsewhere/new_thing.cc", "// forgotten\n")
        write(self.e.dev / "cloud/editor.cc~", "x")
        rc, out = self.e.run("export")
        self.assertEqual(rc, 1)
        self.assertIn("elsewhere/new_thing.cc", out)
        self.assertIn("neither exported", out)
        self.assertIn("cloud/editor.cc~", out)
        self.assertIn("litter", out)
        self.assertEqual(snapshot(self.e.layout), before)

    def test_ignore_list_is_the_only_way_to_skip_a_file(self):
        write(self.e.dev / "elsewhere/new_thing.cc", "// forgotten\n")
        self.assertEqual(self.e.run("export")[0], 1)
        conf = self.e.conf()
        conf["ignore"].append({"path": "elsewhere/", "reason": "scratch directory"})
        write(self.e.layout / "layout.json", json.dumps(conf))
        rc, out = self.e.run("export")
        self.assertEqual(rc, 0, out)
        self.assertIn("ignored (layout.json): elsewhere/new_thing.cc", out)
        self.assertFalse((self.e.layout / "overlay/elsewhere").exists())
        self.assertEqual(self.e.run("tree")[1].strip(), tree_of(self.e.dev, exclude=["stray.txt", "elsewhere/new_thing.cc"]))

    def test_ignore_entries_need_a_reason(self):
        conf = self.e.conf()
        conf["ignore"][0]["reason"] = " "
        write(self.e.layout / "layout.json", json.dumps(conf))
        rc, out = self.e.run("export")
        self.assertEqual(rc, 1)
        self.assertIn("reason", out)

    def test_changed_file_without_a_patch_fails_unless_unsorted(self):
        conf = self.e.conf()
        conf["patches"][0]["paths"].remove("src/a.cc")
        write(self.e.layout / "layout.json", json.dumps(conf))
        rc, out = self.e.run("export")
        self.assertEqual(rc, 1)
        self.assertIn("src/a.cc", out)
        self.assertIn("no patch in layout.json claims", out)
        self.assertFalse((self.e.layout / "overlay").exists() and any((self.e.layout / "overlay").iterdir()))
        rc, out = self.e.run("export", "--unsorted")
        self.assertEqual(rc, 0, out)
        self.assertIn("WARNING", out)
        self.assertTrue((self.e.layout / "patches/9900-unsorted.patch").exists())
        rc, out = tool("check", "--layout", self.e.layout)
        self.assertEqual(rc, 1)
        self.assertIn("9900-unsorted.patch is present", out)

    def test_file_ignored_by_git_next_to_exported_files_fails(self):
        write(self.e.dev / ".gitignore", "*.gen\n")
        write(self.e.dev / "cloud/needed.gen", "// generated but ours\n")
        rc, out = self.e.run("export")
        self.assertEqual(rc, 1)
        self.assertIn("cloud/needed.gen", out)
        self.assertIn("git ignores it", out)

    def test_same_size_edit_right_after_a_checkout_is_not_lost(self):
        # A copied index gets a new mtime and makes git trust stale stat data (racy-clean).
        for i in range(6):
            git(self.e.dev, "checkout", "--", "src/b.cc")
            text = (self.e.dev / "src/b.cc").read_text().replace("b.cc line 5\n", "b.cc LINE 5\n")
            write(self.e.dev / "src/b.cc", text)
            self.e.export()
            self.assertIn("+b.cc LINE 5", (self.e.layout / "patches/0200-feature-b.patch").read_text(), i)
            rc, out = self.e.run("export", "--check")
            self.assertEqual(rc, 0, out)

    def test_assume_unchanged_and_skip_worktree_flags_do_not_hide_edits(self):
        for flag in ("--assume-unchanged", "--skip-worktree"):
            git(self.e.dev, "update-index", flag, "src/a.cc")
            self.e.export()
            a = (self.e.layout / "patches/0100-feature-a.patch").read_text()
            self.assertIn("+a.cc CHANGED ten", a, flag)
            git(self.e.dev, "update-index", flag.replace("--", "--no-"), "src/a.cc")

    def test_real_sparse_checkout_still_exports(self):
        sparse = self.e.root / "sparse"
        git(self.e.root, "clone", "-q", "--no-checkout", str(self.e.fork), str(sparse))
        git(sparse, "sparse-checkout", "init", "--no-cone")
        git(sparse, "sparse-checkout", "set", "/*", "!/data/")
        git(sparse, "checkout", "-q")
        self.assertFalse((sparse / "data").exists())
        write(sparse / "src/a.cc", numbered("a.cc").replace("a.cc line 3\n", "a.cc sparse edit\n"))
        write(self.e.layout / "branding/rules.json", json.dumps({"format": 1, "files": []}))
        rc, out = self.e.run("export", fork=sparse)
        self.assertEqual(rc, 0, out)
        a = (self.e.layout / "patches/0100-feature-a.patch").read_text()
        self.assertIn("+a.cc sparse edit", a)
        self.assertNotIn("data/", "".join(p.name for p in (self.e.layout / "patches").iterdir()) + a)

    def test_edit_outside_sparse_patterns_is_exported_not_dropped(self):
        sparse = self.e.root / "sparse2"
        git(self.e.root, "clone", "-q", "--no-checkout", str(self.e.fork), str(sparse))
        git(sparse, "sparse-checkout", "init", "--no-cone")
        git(sparse, "sparse-checkout", "set", "/*", "!/src/a.cc")
        git(sparse, "checkout", "-q")
        self.assertFalse((sparse / "src/a.cc").exists())
        # the file is tracked and skip-worktree, yet the user wrote it by hand
        write(sparse / "src/a.cc", numbered("a.cc").replace("a.cc line 3\n", "a.cc outside edit\n"))
        self.assertIn("src/a.cc", git(sparse, "status", "--porcelain"))
        write(self.e.layout / "branding/rules.json", json.dumps({"format": 1, "files": []}))
        rc, out = self.e.run("export", "--check", fork=sparse)
        self.assertNotEqual(rc, 0, out)
        rc, out = self.e.run("export", fork=sparse)
        self.assertEqual(rc, 0, out)
        self.assertIn("+a.cc outside edit", (self.e.layout / "patches/0100-feature-a.patch").read_text())

    def test_local_excludes_cannot_hide_new_files(self):
        gx = self.e.root / "global-ignore"
        write(gx, "feature_x/\n")
        git(self.e.dev, "config", "core.excludesFile", str(gx))
        write(self.e.dev / "feature_x/new.cc", "// forgotten\n")
        rc, out = self.e.run("export")
        self.assertEqual(rc, 1, out)
        self.assertIn("feature_x/new.cc", out)
        write(self.e.dev / ".git/info/exclude", "feature_y/\n")
        write(self.e.dev / "feature_y/new.cc", "// forgotten\n")
        rc, out = self.e.run("export")
        self.assertEqual(rc, 1, out)
        self.assertIn("feature_y/", out)
        self.assertIn("info/exclude", out)

    def test_edits_inside_a_submodule_are_reported_not_lost(self):
        self.e = Env(self, submodule=True)
        sub = self.e.dev / "third_party/sub"
        self.assertEqual(self.e.run("export", "--check")[0], 1)   # (layout is empty, drift expected)
        self.e.export()
        rc, out = self.e.run("export", "--check")
        self.assertEqual(rc, 0, out)
        write(sub / "lib.c", "int lib = 1;\n")
        write(sub / "new.json", "{}\n")
        for mode in ("--check", None):
            rc, out = self.e.run("export", *([mode] if mode else []))
            self.assertEqual(rc, 1, out)
            self.assertIn("third_party/sub/lib.c", out)
            self.assertIn("third_party/sub/new.json", out)
        # an explicit ignore entry for the two files lets it through, with a reason
        conf = json.loads((self.e.layout / "layout.json").read_text())
        conf["ignore"] += [{"path": "third_party/sub/new.json", "reason": "scratch"}]
        write(self.e.layout / "layout.json", json.dumps(conf))
        rc, out = self.e.run("export", "--check")
        self.assertEqual(rc, 1, out)
        self.assertIn("third_party/sub/lib.c", out)
        self.assertNotIn("new.json", out)
        git(sub, "checkout", "-q", "--", "lib.c")
        rc, out = self.e.run("export")
        self.assertEqual(rc, 0, out)
        # a submodule moved to another commit is reported too
        write(sub / "lib.c", "int lib = 2;\n")
        git(sub, "commit", "-qam", "moved")
        rc, out = self.e.run("export", "--check")
        self.assertEqual(rc, 1, out)
        self.assertIn("third_party/sub", out)

    def test_uncommitted_gitignore_cannot_hide_new_files(self):
        self.e.export()
        write(self.e.dev / "src/zz/.gitignore", "*\n")
        write(self.e.dev / "src/zz/new.cc", "// forgotten\n")
        for mode in (["--check"], []):
            rc, out = self.e.run("export", *mode)
            self.assertEqual(rc, 1, out)
            self.assertIn("src/zz/.gitignore", out)
        # ignored as a whole by a committed rule: fine
        shutil.rmtree(str(self.e.dev / "src/zz"))
        write(self.e.dev / "out/x/.gitignore", "*\n")
        write(self.e.dev / "out/x/y.o", "o")
        rc, out = self.e.run("export", "--check")
        self.assertEqual(rc, 0, out)

    def test_apply_refuses_skip_worktree_edits_and_self_ignoring_directories(self):
        self.e.export()
        c1 = self.e.clean_clone("c1")
        write(c1 / "src/zz/.gitignore", "*\n")
        write(c1 / "src/zz/new.cc", "// x\n")
        before = snapshot(c1)
        for mode in ((), ("--dry-run",)):
            rc, out = self.e.run("apply", *mode, fork=c1)
            self.assertEqual(rc, 1, out)
            self.assertIn("src/zz/.gitignore", out)
        self.assertEqual(snapshot(c1), before)
        c2 = self.e.clean_clone("c2")
        # an edit to a tracked file the layout does not touch, hidden with skip-worktree
        git(c2, "update-index", "--skip-worktree", "tools/run.sh")
        write(c2 / "tools/run.sh", "#!/bin/sh\necho edited behind git's back\n", 0o755)
        self.assertEqual(git(c2, "status", "--porcelain"), "")
        before = snapshot(c2)
        for mode in ((), ("--dry-run",)):
            rc, out = self.e.run("apply", *mode, fork=c2)
            self.assertEqual(rc, 1, out)
            self.assertIn("skip-worktree", out)
            self.assertIn("tools/run.sh", out)
        self.assertEqual(snapshot(c2), before)
        # an unedited skip-worktree file that is present is fine
        c4 = self.e.clean_clone("c4")
        git(c4, "update-index", "--skip-worktree", "tools/run.sh")
        rc, out = self.e.run("apply", "--dry-run", fork=c4)
        self.assertEqual(rc, 0, out)
        os.chmod(str(c4 / "tools/run.sh"), 0o644)   # mode change alone is an edit
        rc, out = self.e.run("apply", "--dry-run", fork=c4)
        self.assertEqual(rc, 1, out)

    def test_apply_refuses_stray_files_and_edits_outside_the_layout(self):
        self.e.export()
        c1 = self.e.clean_clone("c1")
        self.assertEqual(self.e.run("apply", fork=c1)[0], 0)
        os.remove(str(c1 / "cloud/run.sh"))
        write(c1 / "cloud/stale.cc", "// stale\n")
        write(c1 / "theme/extra.cc", "// extra\n")
        write(c1 / "cloud/run.sh", "#!/bin/sh\n", 0o755)
        before = snapshot(c1)
        for mode in ((), ("--dry-run",)):
            rc, out = self.e.run("apply", *mode, fork=c1)
            self.assertEqual(rc, 1, out)
            self.assertIn("cloud/stale.cc", out)
            self.assertIn("theme/extra.cc", out)
            self.assertNotIn("Already applied", out)
        self.assertEqual(snapshot(c1), before)
        c2 = self.e.clean_clone("c2")
        write(c2 / "tools/run.sh", "#!/bin/sh\necho changed\n", 0o755)
        before = snapshot(c2)
        rc, out = self.e.run("apply", fork=c2)
        self.assertEqual(rc, 1, out)
        self.assertIn("tools/run.sh", out)
        self.assertEqual(snapshot(c2), before)
        # the ignore list and .gitignore still allow litter
        c3 = self.e.clean_clone("c3")
        write(c3 / "stray.txt", "")
        self.assertEqual(self.e.run("apply", fork=c3)[0], 0)

    def test_new_executable_and_removed_files_follow_the_working_tree(self):
        self.e.export()
        os.remove(str(self.e.dev / "cloud/sub/y.h"))
        write(self.e.dev / "extra/e.h", "// extra v2\n")
        self.e.export()
        self.assertFalse((self.e.layout / "overlay/cloud/sub").exists())
        self.assertEqual((self.e.layout / "overlay/extra/e.h").read_text(), "// extra v2\n")
        clean = self.e.clean_clone()
        self.assertEqual(self.e.run("apply", fork=clean)[0], 0)
        self.assertEqual(tree_of(clean), self.e.dev_tree())

    def test_reverted_branding_shows_as_an_edit(self):
        # The developer undoes the rule change in BRANDING: the patch must carry the revert.
        write(self.e.dev / "theme/BRANDING", "PRODUCT=Chromium\nOTHER=1\n")
        conf = self.e.conf()
        conf["patches"][0]["paths"].append("theme/")
        write(self.e.layout / "layout.json", json.dumps(conf))
        self.e.export()
        a = (self.e.layout / "patches/0100-feature-a.patch").read_text()
        self.assertIn("-PRODUCT=CloudChromium\n+PRODUCT=Chromium", a)
        clean = self.e.clean_clone()
        self.assertEqual(self.e.run("apply", fork=clean)[0], 0)
        self.assertEqual((clean / "theme/BRANDING").read_text(), "PRODUCT=Chromium\nOTHER=1\n")

    def test_check_finds_inconsistencies(self):
        self.e.export()
        lay = self.e.layout

        def check():
            return tool("check", "--layout", lay)

        self.assertEqual(check()[0], 0)
        write(lay / "overlay/cloud/stale.cc~", "x")
        rc, out = check()
        self.assertEqual(rc, 1)
        self.assertIn("litter", out)
        self.assertIn("FINGERPRINT", out)
        os.remove(str(lay / "overlay/cloud/stale.cc~"))
        write(lay / "overlay/package.json", "{}")
        self.assertIn("overlay/package.json", check()[1])
        os.remove(str(lay / "overlay/package.json"))
        write(lay / "overlay/not/covered.cc", "")
        self.assertIn("not covered by the overlay patterns", check()[1])
        os.remove(str(lay / "overlay/not/covered.cc"))
        os.rmdir(str(lay / "overlay/not"))
        write(lay / "patches/0300-extra.patch", "diff --git a/q b/q\n")
        self.assertIn("not in the series", check()[1])
        os.remove(str(lay / "patches/0300-extra.patch"))
        # one file in two patches
        a = (lay / "patches/0100-feature-a.patch").read_text()
        dup = a[a.index("diff --git a/src/a.cc"):]
        dup = dup[:dup.index("diff --git", 10)] if "diff --git" in dup[10:] else dup
        b_path = lay / "patches/0200-feature-b.patch"
        b_path.write_text(b_path.read_text() + dup)
        out = check()[1]
        self.assertIn("src/a.cc is in two patches", out)
        write(lay / "FINGERPRINT", "0" * 64 + "\n")
        self.assertIn("FINGERPRINT is", check()[1])

    def test_unknown_files_in_the_folder_are_reported(self):
        self.e.export()
        write(self.e.layout / "notes.txt", "x")
        self.assertIn("unexpected entry in the folder: notes.txt", tool("check", "--layout", self.e.layout)[1])


def lay_fingerprint(layout):
    return tool("fingerprint", "--layout", layout)[1].strip()


class EqualityTests(unittest.TestCase):
    def setUp(self):
        self.e = Env(self)
        self.e.export()
        # The reference patch: what the old tooling would have produced from the dev tree.
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        env = {**GIT_ENV, "GIT_INDEX_FILE": os.path.join(tmp, "index")}
        git(self.e.dev, "read-tree", "HEAD", env=env)
        git(self.e.dev, "add", "-A", env=env)
        git(self.e.dev, "rm", "--cached", "-q", "stray.txt", env=env)
        self.ref = Path(tmp) / "ref.patch"
        self.ref.write_text(git(self.e.dev, "diff", "--cached", "--binary", "--full-index", self.e.base, env=env))

    def test_equal_to_the_old_patch(self):
        rc, out = self.e.run("equal", "--reference-patch", self.ref)
        self.assertEqual(rc, 0, out)
        self.assertIn("EQUAL", out)
        self.assertIn(self.e.dev_tree(), out)

    def test_equal_against_a_tree(self):
        git(self.e.dev, "add", "-A")
        git(self.e.dev, "rm", "--cached", "-q", "stray.txt")
        git(self.e.dev, "commit", "-qm", "dev")
        rc, out = self.e.run("equal", "--reference-tree", "HEAD")
        self.assertEqual(rc, 0, out)

    def test_difference_is_detected_and_listed(self):
        text = self.ref.read_text().replace("a.cc CHANGED ten", "a.cc CHANGED TEN")
        self.ref.write_text(text)
        rc, out = self.e.run("equal", "--reference-patch", self.ref)
        self.assertEqual(rc, 1)
        self.assertIn("DIFFERENT", out)
        self.assertIn("src/a.cc", out)

    def test_mode_difference_is_detected(self):
        text = self.ref.read_text()
        start = text.index("diff --git a/src/modes.sh")
        end = text.find("diff --git", start + 10)
        text = text[:start] + (text[end:] if end > 0 else "")
        self.ref.write_text(text)
        rc, out = self.e.run("equal", "--reference-patch", self.ref)
        self.assertEqual(rc, 1)
        self.assertIn("src/modes.sh", out)

    def test_wrapper_scripts_exist_and_work(self):
        for name in ("apply-source.sh", "export-source.sh", "source-fingerprint.sh", "prove-source-equality.sh"):
            path = HERE / name
            self.assertTrue(os.access(str(path), os.X_OK), name)
            text = path.read_text()
            self.assertTrue(text.startswith("#!/usr/bin/env bash\n"))
            self.assertIn("set -euo pipefail", text)
        proc = subprocess.run([str(HERE / "source-fingerprint.sh"), "--layout", str(self.e.layout)],
                              capture_output=True, text=True, env=GIT_ENV)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(len(proc.stdout.strip()), 64)


class OptionTests(unittest.TestCase):
    """--layout, --fork, --base and --object-dir mean the same before and after the subcommand."""

    def test_options_before_the_subcommand_are_honoured(self):
        e = Env(self)
        e.export()
        want = e.run("tree")
        self.assertEqual(want[0], 0, want[1])
        rc, out = tool("--layout", e.layout, "--fork", e.dev, "--base", e.base, "tree")
        self.assertEqual((rc, out), want)
        rc, out = tool("--layout", e.layout, "tree", "--fork", e.dev, "--base", e.base)
        self.assertEqual((rc, out), want)
        # A wrong fork before the subcommand must not be silently replaced by the default checkout.
        rc, out = tool("--fork", e.root / "nowhere", "--layout", e.layout, "--base", e.base, "tree")
        self.assertNotEqual(rc, 0)
        self.assertIn("nowhere", out)

    def test_apply_writes_to_the_fork_given_before_the_subcommand(self):
        e = Env(self)
        e.export()
        clean = e.clean_clone()
        rc, out = tool("--layout", e.layout, "--fork", clean, "--base", e.base, "apply")
        self.assertEqual(rc, 0, out)
        self.assertEqual(tree_of(clean), e.dev_tree())

    def test_object_dir_keeps_the_generated_trees_resolvable(self):
        e = Env(self)
        e.export()
        objects = e.root / "kept-objects"
        rc, out = e.run("tree", "--object-dir", objects)
        self.assertEqual(rc, 0, out)
        tree = out.strip().splitlines()[-1]
        env = {**GIT_ENV, "GIT_OBJECT_DIRECTORY": str(objects),
               "GIT_ALTERNATE_OBJECT_DIRECTORIES": str(e.fork / ".git" / "objects")}
        self.assertEqual(git(e.fork, "cat-file", "-t", tree, env=env).strip(), "tree")
        # nothing was written to the fork's own object store
        self.assertNotEqual(subprocess.run(["git", "cat-file", "-e", tree], cwd=str(e.fork), env=GIT_ENV,
                                           capture_output=True).returncode, 0)


class ReferenceTests(unittest.TestCase):
    """The reference of `equal` can come from the project's git history, not only from a file."""

    def setUp(self):
        self.e = Env(self)
        self.e.export()
        tmp = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, str(tmp), True)
        env = {**GIT_ENV, "GIT_INDEX_FILE": str(tmp / "index")}
        git(self.e.dev, "read-tree", "HEAD", env=env)
        git(self.e.dev, "add", "-A", env=env)
        git(self.e.dev, "rm", "--cached", "-q", "stray.txt", env=env)
        patch = git(self.e.dev, "diff", "--cached", "--binary", "--full-index", self.e.base, env=env)
        # A project repository holding a copy of the tool and the old patch in its history.
        self.project = tmp / "project"
        (self.project / "scripts/chromium").mkdir(parents=True)
        shutil.copy(str(TOOL), str(self.project / "scripts/chromium/source-layout.py"))
        git(self.project, "init", "-q", ".")
        write(self.project / "scripts/chromium/macos-source.patch", patch)
        write(self.project / "other.patch", patch.replace("a.cc CHANGED ten", "a.cc CHANGED TEN"))
        git(self.project, "add", "-A")
        git(self.project, "commit", "-qm", "old patch")
        self.rev = git(self.project, "rev-parse", "HEAD").strip()
        git(self.project, "rm", "-q", "scripts/chromium/macos-source.patch")
        git(self.project, "commit", "-qm", "remove the old patch")

    def equal(self, *args):
        proc = subprocess.run([sys.executable, str(self.project / "scripts/chromium/source-layout.py"), "equal",
                               "--layout", str(self.e.layout), "--fork", str(self.e.dev), "--base", self.e.base, *args],
                              capture_output=True, text=True, env=GIT_ENV)
        return proc.returncode, proc.stdout + proc.stderr

    def test_reference_rev_reads_the_removed_patch_from_history(self):
        rc, out = self.equal("--reference-rev", self.rev)
        self.assertEqual(rc, 0, out)
        self.assertIn("EQUAL", out)
        self.assertIn("macos-source.patch", out)

    def test_reference_rev_with_an_explicit_path(self):
        rc, out = self.equal("--reference-rev", self.rev + ":other.patch")
        self.assertEqual(rc, 1, out)
        self.assertIn("DIFFERENT", out)

    def test_missing_history_is_a_clear_error_not_a_pass(self):
        rc, out = self.equal("--reference-rev", "0" * 40)
        self.assertEqual(rc, 1, out)
        self.assertIn("cannot read the reference patch", out)
        rc, out = self.equal()      # a new base has no default reference at all
        self.assertEqual(rc, 1, out)
        self.assertIn("no default reference for this base", out)


class BaseRecordTests(unittest.TestCase):
    """layout.json records the base commit; the tools default to it, refuse any other, and read old layouts from history."""

    def setUp(self):
        self.e = Env(self)
        self.e.export()

    def test_base_command_prints_the_record(self):
        rc, out = tool("base", "--layout", self.e.layout)
        self.assertEqual((rc, out.strip()), (0, self.e.base))
        rc, out = tool("base", "--layout", self.e.layout, "--field", "version")
        self.assertEqual((rc, out.strip()), (0, "1.2.3.4"))

    def test_tools_default_to_the_recorded_base_and_refuse_another(self):
        rc, out = tool("tree", "--layout", self.e.layout, "--fork", self.e.dev)     # no --base at all
        self.assertEqual(rc, 0, out)
        self.assertEqual(out.strip().splitlines()[-1], self.e.run("tree")[1].strip().splitlines()[-1])
        other = "1" * 40
        rc, out = tool("tree", "--layout", self.e.layout, "--fork", self.e.dev, "--base", other)
        self.assertEqual(rc, 1, out)
        self.assertIn("made for Chromium 1.2.3.4", out)
        self.assertIn(self.e.base, out)
        self.assertIn("--allow-other-base", out)

    def test_a_symbolic_base_means_the_commit_it_names(self):
        # infra/ci/chromium-build-checkpoint.py once passed "--base HEAD"; a spelling is not a different base.
        rc, out = tool("tree", "--layout", self.e.layout, "--fork", self.e.dev, "--base", "HEAD")
        self.assertEqual(rc, 0, out)
        self.assertEqual(out.strip().splitlines()[-1], self.e.run("tree")[1].strip().splitlines()[-1])
        # ... while a symbolic name for another commit is still refused, and an unknown name is an error.
        clean = self.e.clean_clone()
        write(clean / "src/zz.cc", "later upstream commit\n")
        git(clean, "add", "-A")
        git(clean, "commit", "-qm", "later")
        rc, out = tool("tree", "--layout", self.e.layout, "--fork", clean, "--base", "HEAD")
        self.assertEqual(rc, 1, out)
        self.assertIn("made for Chromium 1.2.3.4", out)
        rc, out = tool("tree", "--layout", self.e.layout, "--fork", self.e.dev, "--base", "no-such-ref")
        self.assertEqual(rc, 1, out)
        self.assertIn("does not name a commit", out)

    def test_apply_refuses_a_checkout_at_another_commit(self):
        clean = self.e.clean_clone()
        write(clean / "src/zz.cc", "later upstream commit\n")
        git(clean, "add", "-A")
        git(clean, "commit", "-qm", "later")
        rc, out = tool("apply", "--layout", self.e.layout, "--fork", clean)
        self.assertEqual(rc, 1, out)
        self.assertIn("not at the pinned base", out)

    def test_a_bad_record_is_rejected(self):
        for bad in ({"commit": "abc", "version": "1", "tag": "1", "upstream": "u"},
                    {"commit": self.e.base, "version": "", "tag": "1", "upstream": "u"},
                    {"commit": self.e.base, "version": "1", "tag": "1"}):
            conf = self.e.conf()
            conf["base"] = bad
            write(self.e.layout / "layout.json", json.dumps(conf))
            rc, out = tool("check", "--layout", self.e.layout)
            self.assertEqual(rc, 1, out)
            self.assertIn("base", out)

    def test_check_requires_the_record_in_the_working_tree_layout(self):
        conf = self.e.conf()
        del conf["base"]
        write(self.e.layout / "layout.json", json.dumps(conf))
        rc, out = tool("check", "--layout", self.e.layout)
        self.assertEqual(rc, 1, out)
        self.assertIn('no "base" record', out)
        # ... but a layout without one still works when the base is given (old layouts from history)
        rc, out = tool("tree", "--layout", self.e.layout, "--fork", self.e.dev, "--base", self.e.base)
        self.assertEqual(rc, 0, out)

    def test_equal_has_no_default_reference_for_a_new_base(self):
        rc, out = self.e.run("equal")
        self.assertEqual(rc, 1, out)
        self.assertIn("no default reference for this base", out)

    def project_repo(self, gitlink):
        """A project repository with a copy of the tool, chromium/ committed, and a deps/chromium gitlink."""
        project = self.e.root / "project"
        (project / "scripts/chromium").mkdir(parents=True)
        shutil.copy(str(TOOL), str(project / "scripts/chromium/source-layout.py"))
        shutil.copytree(str(self.e.layout), str(project / "chromium"))
        git(project, "init", "-q", ".")
        git(project, "add", "-A")
        git(project, "update-index", "--add", "--cacheinfo", "160000,%s,deps/chromium" % gitlink)
        git(project, "commit", "-qm", "layout")
        return project

    def run_in(self, project, *args):
        proc = subprocess.run([sys.executable, str(project / "scripts/chromium/source-layout.py"), *map(str, args)],
                              capture_output=True, text=True, env=GIT_ENV)
        return proc.returncode, proc.stdout + proc.stderr

    def test_check_pin_compares_the_gitlink_with_the_base(self):
        project = self.project_repo(self.e.base)
        rc, out = self.run_in(project, "check", "--pin")
        self.assertEqual(rc, 0, out)
        git(project, "update-index", "--cacheinfo", "160000,%s,deps/chromium" % ("2" * 40))
        git(project, "commit", "-qm", "gitlink elsewhere")
        rc, out = self.run_in(project, "check", "--pin")
        self.assertEqual(rc, 1, out)
        self.assertIn("gitlink at HEAD is " + "2" * 40, out)
        rc, out = self.run_in(project, "check")        # without --pin the gitlink does not matter
        self.assertEqual(rc, 0, out)

    def test_an_old_layout_is_read_from_git_history(self):
        # An old layout (no base record) committed together with its gitlink; later replaced by a new one.
        old = json.loads((self.e.layout / "layout.json").read_text())
        del old["base"]
        write(self.e.layout / "layout.json", json.dumps(old, indent=2) + "\n")
        self.assertEqual(tool("fingerprint", "--write", "--layout", self.e.layout)[0], 0)
        project = self.project_repo(self.e.base)
        old_rev = git(project, "rev-parse", "HEAD").strip()
        want = self.e.run("tree")[1].strip().splitlines()[-1]
        # the working tree now holds a layout for another base
        new = self.e.conf()
        new["base"]["commit"] = "3" * 40
        write(project / "chromium/layout.json", json.dumps(new, indent=2) + "\n")
        self.assertEqual(tool("fingerprint", "--write", "--layout", project / "chromium")[0], 0)
        git(project, "update-index", "--cacheinfo", "160000,%s,deps/chromium" % ("3" * 40))
        git(project, "commit", "-qam", "new layout")
        rc, out = self.run_in(project, "--layout-rev", old_rev, "--fork", self.e.dev, "tree")
        self.assertEqual(rc, 0, out)
        self.assertEqual(out.strip().splitlines()[-1], want)
        rc, out = self.run_in(project, "--layout-rev", old_rev, "check")
        self.assertEqual(rc, 0, out)
        self.assertIn("legacy layout", out)
        # the working-tree layout wants another base and says so
        rc, out = self.run_in(project, "--fork", self.e.dev, "--base", self.e.base, "tree")
        self.assertEqual(rc, 1, out)
        self.assertIn("only applies to its own base", out)
        # reading history never writes the working tree, and export refuses it
        rc, out = self.run_in(project, "--layout-rev", old_rev, "--fork", self.e.dev, "export")
        self.assertEqual(rc, 1, out)
        self.assertIn("cannot write to a layout read with --layout-rev", out)
        rc, out = self.run_in(project, "--layout-rev", "0" * 40, "check")
        self.assertEqual(rc, 1, out)
        self.assertIn("cannot read chromium/", out)


class PortTests(unittest.TestCase):
    """port-layout.py carries the old layout onto a newer base by three-way merge."""

    def test_old_layout_is_merged_onto_a_newer_base(self):
        e = Env(self)
        e.export()
        project = e.root / "project"
        (project / "scripts/chromium").mkdir(parents=True)
        for name in ("source-layout.py", "port-layout.py"):
            shutil.copy(str(HERE / name), str(project / "scripts/chromium" / name))
        shutil.copytree(str(e.layout), str(project / "chromium"))
        git(project, "init", "-q", ".")
        git(project, "add", "-A")
        git(project, "commit", "-qm", "old layout")
        old_rev = git(project, "rev-parse", "HEAD").strip()
        # upstream moved on: a harmless line at the top of a.cc, and a change right where b.cc was edited
        new_fork = e.clean_clone("newer")
        a = (new_fork / "src/a.cc").read_text()
        write(new_fork / "src/a.cc", "// upstream header\n" + a)
        b = numbered("b.cc").splitlines(keepends=True)
        b[30] = "b.cc changed upstream\n"
        write(new_fork / "src/b.cc", "".join(b))
        git(new_fork, "commit", "-qam", "newer base")
        newer = git(new_fork, "rev-parse", "HEAD").strip()
        conf = json.loads((project / "chromium/layout.json").read_text())
        conf["base"]["commit"] = newer
        write(project / "chromium/layout.json", json.dumps(conf, indent=2) + "\n")
        proc = subprocess.run([sys.executable, str(project / "scripts/chromium/port-layout.py"), "--old-layout-rev", old_rev,
                               "--old-fork", str(e.fork), "--new-fork", str(new_fork)],
                              capture_output=True, text=True, env=GIT_ENV)
        out = proc.stdout + proc.stderr
        self.assertEqual(proc.returncode, 1, out)           # one conflict left for a human
        self.assertIn("conflict: ('src/b.cc'", out)
        merged = (new_fork / "src/a.cc").read_text()
        self.assertTrue(merged.startswith("// upstream header\n"), merged[:80])
        self.assertIn("a.cc CHANGED forty-five", merged)
        self.assertIn("<<<<<<< NEW-BASE", (new_fork / "src/b.cc").read_text())
        self.assertEqual((new_fork / "cloud/x.cc").read_bytes(), b"// ours\r\nint x;  \r\n")
        self.assertIn("CloudChromium", (new_fork / "strings/app.grd").read_text())
        # a dirty target or the wrong commit is refused
        proc = subprocess.run([sys.executable, str(project / "scripts/chromium/port-layout.py"), "--old-layout-rev", old_rev,
                               "--old-fork", str(e.fork), "--new-fork", str(new_fork)],
                              capture_output=True, text=True, env=GIT_ENV)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("local changes", proc.stdout + proc.stderr)
        proc = subprocess.run([sys.executable, str(project / "scripts/chromium/port-layout.py"), "--old-layout-rev", old_rev,
                               "--old-fork", str(e.fork), "--new-fork", str(e.fork)],
                              capture_output=True, text=True, env=GIT_ENV)
        self.assertIn("not at the new base", proc.stdout + proc.stderr)


class ConsumerTests(unittest.TestCase):
    """Every consumer reads the chromium/ folder and its fingerprint; nothing reads the old patch."""

    OLD_NAMES = ("macos-source.patch", "macos-source-patch.sh", "apply-source-patch.sh")
    # Tools that name the old patch on purpose: the default reference of `equal` lives in history.
    MAY_NAME_OLD = {"scripts/chromium/source-layout.py", "scripts/chromium/test-source-layout.py",
                    "infra/ci/test-chromium-build-checkpoint.py"}

    def files(self, *tops):
        for top in tops:
            base = REPO / top
            for dirpath, dirnames, filenames in os.walk(str(base)):
                dirnames[:] = [d for d in dirnames if d not in ("node_modules", ".git")]
                for name in filenames:
                    path = Path(dirpath) / name
                    if path.suffix in (".png", ".bin", ".pyc", ".tsv"):
                        continue
                    yield path.relative_to(REPO).as_posix(), path

    def test_the_old_patch_and_its_tools_are_gone(self):
        for name in self.OLD_NAMES + ("macos-source.patch.manifest",):
            self.assertFalse((HERE / name).exists(), name)

    def test_no_consumer_reads_the_old_patch(self):
        offenders = []
        for rel, path in self.files(".github", "infra", "scripts", ".devcontainer", "apps/site/src"):
            if rel in self.MAY_NAME_OLD:
                continue
            text = path.read_text(errors="replace")
            for name in self.OLD_NAMES + ("macos-source.patch.manifest",):
                if name in text:
                    offenders.append("%s mentions %s" % (rel, name))
        self.assertEqual(offenders, [])

    def test_no_consumer_records_a_patch_digest(self):
        offenders = []
        for rel, path in self.files(".github", "infra", "scripts", "apps/site/src"):
            if rel in self.MAY_NAME_OLD or rel.endswith("test-find-main-macos-package.sh"):
                continue
            text = path.read_text(errors="replace")
            for needle in ("patch_sha256", "source_patch_sha", "patchSha256", "sourcePatchSha", "linux-worker-source.sha256",
                           "patch digest", "patch-sha"):
                if needle in text and not rel.startswith("infra/ci/test-"):
                    offenders.append("%s mentions %s" % (rel, needle))
        self.assertEqual(offenders, [])

    def workflow(self, name):
        return (REPO / ".github/workflows" / name).read_text()

    def test_path_filters_that_start_builds_cover_the_folder(self):
        for name in ("macos-fork-build.yml", "chromium-patch-check.yml"):
            self.assertIn('"chromium/**"', self.workflow(name), name)
        self.assertIn('"deps/chromium"', self.workflow("macos-fork-build.yml"))

    def test_builds_apply_the_folder_with_the_tool_and_check_the_fingerprint(self):
        for text in (self.workflow("macos-fork-build.yml"), self.workflow("macos-cache-warmer.yml"),
                     (REPO / "infra/ci/build-linux-fork.sh").read_text()):
            self.assertIn("source-layout.py", text)
            self.assertIn("apply", text)
            self.assertNotIn("git -C chromium apply", text)
        self.assertIn("source-fingerprint.sh", self.workflow("macos-fork-build.yml"))
        self.assertIn("source-fingerprint.sh", (REPO / "infra/ci/build-linux-fork.sh").read_text())

    def test_ci_runs_the_new_tests(self):
        text = self.workflow("ci.yml")
        for needle in ("scripts/chromium/test-source-layout.py", "scripts/chromium/test-patch-check.py",
                       "infra/ci/test-chromium-build-checkpoint.py", "infra/ci/test-find-main-macos-package.sh",
                       "source-layout.py check"):
            self.assertIn(needle, text)

    def test_weekly_trial_reports_per_patch_and_branding(self):
        text = (HERE / "trial-newer-chromium.sh").read_text()
        self.assertIn("branding_failed", text)
        self.assertIn("chromium", self.workflow("chromium-patch-trial.yml"))

    def test_scripts_that_run_on_macos_avoid_bash4_features(self):
        bash4 = ("declare -A", "mapfile", "readarray", "${", )
        scripts = sorted(HERE.glob("*.sh")) + [REPO / "infra/ci/read-source-fingerprint.sh"]
        for path in scripts:
            text = path.read_text()
            for needle in ("declare -A", "mapfile", "readarray", "&>>", "|&", ",,}", "^^}", "coproc", "local -n"):
                self.assertNotIn(needle, text, "%s uses %s (macOS has bash 3.2)" % (path.name, needle))

    def test_old_scheme_is_never_matched(self):
        # The fingerprint helper refuses (non-zero exit) a revision without the folder.
        proc = subprocess.run([sys.executable, str(TOOL), "fingerprint", "--rev", "21bc6193264f621caf75c6d51fbcaced48a6441b"],
                              capture_output=True, text=True, env=GIT_ENV, cwd=str(REPO))
        if subprocess.run(["git", "cat-file", "-e", "21bc6193264f621caf75c6d51fbcaced48a6441b^{commit}"],
                          capture_output=True, env=GIT_ENV, cwd=str(REPO)).returncode != 0 or any(
                m in proc.stderr for m in ("bad object", "not a valid", "unknown revision", "not a tree object")):
            self.skipTest("commit 21bc619 is not in this checkout's history")
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("no folder chromium", proc.stderr + proc.stdout)


class RepoToolingTests(unittest.TestCase):
    """The mirrored sources must not disturb this repository's own tools."""

    @unittest.skipUnless((REPO / "chromium").is_dir(), "no chromium/ folder")
    def test_nothing_in_chromium_is_git_ignored(self):
        files = ["chromium/" + rel for rel, _, _ in sl["list_files"](str(REPO / "chromium"))]
        proc = subprocess.run(["git", "check-ignore", "--no-index", "-z", "--stdin"], cwd=str(REPO),
                              input="\0".join(files).encode() + b"\0", capture_output=True)
        self.assertEqual(proc.stdout, b"", proc.stdout)

    @unittest.skipUnless((REPO / "chromium").is_dir(), "no chromium/ folder")
    def test_attributes_keep_files_byte_exact(self):
        out = git(REPO, "check-attr", "text", "whitespace", "--", "chromium/overlay/x.cc", "chromium/patches/a.patch")
        self.assertEqual(out.count("text: unset"), 2, out)
        self.assertEqual(out.count("whitespace: unset"), 2, out)

    def test_typecheck_and_test_globs_skip_the_mirror(self):
        tsconfig = json.loads((REPO / "tsconfig.json").read_text())
        for pattern in tsconfig["include"]:
            self.assertFalse(pattern.startswith(("chromium", "**", "*")), pattern)
        bunfig = (REPO / "bunfig.toml").read_text()
        self.assertIn("chromium/**", bunfig)
        ci = (REPO / ".github/workflows/ci.yml").read_text()
        self.assertNotIn("bun test ./chromium", ci)
        self.assertNotIn("bun test chromium", ci)


def layout_base():
    """The base commit recorded in the working-tree layout.json (None if the folder is missing)."""
    try:
        return json.loads((REPO / "chromium" / "layout.json").read_text())["base"]["commit"]
    except (IOError, KeyError, ValueError):
        return None


def fork_with(commit):
    """A Chromium checkout whose object store holds COMMIT: $CC_FORK_DIR, else deps/chromium."""
    if not commit:
        return None
    for candidate in (os.environ.get("CC_FORK_DIR"), str(REPO / "deps" / "chromium")):
        if candidate and Path(candidate).is_dir() and subprocess.run(
                ["git", "-C", candidate, "cat-file", "-e", commit + "^{tree}"], capture_output=True).returncode == 0:
            return Path(candidate)
    return None


# --- LEGACY (Chromium 155.0.8052.0) ---------------------------------------------------------------
# The previous layout lives in git history only. These tests read it from there, never from the
# working tree, and compare it with the old single patch. They need the old base commit in some fork.
LEGACY_LAYOUT_REV = sl["LEGACY_LAYOUT_REV"]
# --- end of the legacy section ---------------------------------------------------------------------


def legacy_reference_available():
    probe = subprocess.run(["git", "-C", str(REPO), "cat-file", "-e", sl["LEGACY_REFERENCE"]], capture_output=True)
    layout = subprocess.run(["git", "-C", str(REPO), "cat-file", "-e", LEGACY_LAYOUT_REV + ":chromium/layout.json"],
                            capture_output=True)
    return probe.returncode == 0 and layout.returncode == 0


@unittest.skipUnless(fork_with(layout_base()) and (REPO / "chromium" / "FINGERPRINT").exists(),
                     "the layout's base commit is not in $CC_FORK_DIR or deps/chromium")
class RealBaseTests(unittest.TestCase):
    """Against the real Chromium base named by layout.json (read-only; uses temporary indexes and clones)."""

    def test_layout_is_consistent(self):
        rc, out = tool("check")
        self.assertEqual(rc, 0, out)

    def test_apply_to_a_clean_checkout_gives_the_layout_tree(self):
        base = layout_base()
        fork = fork_with(base)
        tmp = Path(tempfile.mkdtemp(prefix="cc-real-"))
        self.addCleanup(shutil.rmtree, str(tmp), True)
        gitdir = subprocess.run(["git", "-C", str(fork), "rev-parse", "--absolute-git-dir"],
                                capture_output=True, text=True).stdout.strip()
        kept = tmp / "kept-objects"       # the generated tree objects, so the tree ids stay readable
        rc, out = tool("tree", "--fork", fork, "--object-dir", kept)
        self.assertEqual(rc, 0, out)
        want = out.strip().splitlines()[-1]
        # A shared clone reads the fork's objects and writes nothing to them. Check out
        # only the files the layout touches (sparse), then apply.
        clone = tmp / "clone"
        git(tmp, "clone", "-q", "--shared", "--no-checkout", gitdir, str(clone))
        read_env = {**GIT_ENV, "GIT_OBJECT_DIRECTORY": str(kept),
                    "GIT_ALTERNATE_OBJECT_DIRECTORIES": str(Path(gitdir) / "objects")}
        touched = subprocess.run(["git", "-C", str(clone), "diff-tree", "-r", "--name-only", "--diff-filter=MD", "-z",
                                  base + "^{tree}", want], capture_output=True, env=read_env).stdout.decode().split("\0")
        self.assertGreater(len(touched), 100, "could not list the files the layout touches")
        git(clone, "sparse-checkout", "init", "--no-cone")
        write(clone / ".git/info/sparse-checkout", "\n".join("/" + p for p in touched if p) + "\n")
        git(clone, "checkout", "-q", "--detach", base)
        rc, out = tool("apply", "--fork", clone)
        self.assertEqual(rc, 0, out)
        rc, out = tool("apply", "--fork", clone)
        self.assertIn("Already applied", out)
        # tree of the clone's real index (it knows which files are sparse) plus the working tree
        tmpidx = tmp / "index"
        shutil.copyfile(str(clone / ".git/index"), str(tmpidx))
        env = {**GIT_ENV, "GIT_INDEX_FILE": str(tmpidx)}
        git(clone, "add", "-A", "--sparse", env=env)
        self.assertEqual(git(clone, "write-tree", env=env).strip(), want)


@unittest.skipUnless(fork_with(sl["LEGACY_BASE"]) and legacy_reference_available(),
                     "the old base commit or the old layout's history is not available")
class LegacyLayoutTests(unittest.TestCase):
    """The 155 layout, read from git history, still gives the same tree as the old single patch."""

    def test_old_layout_from_history_equals_the_old_patch(self):
        fork = fork_with(sl["LEGACY_BASE"])
        rc, out = tool("--layout-rev", LEGACY_LAYOUT_REV, "--fork", fork, "equal")
        self.assertEqual(rc, 0, out)
        self.assertIn("EQUAL", out)
        rc, out = tool("--fork", fork, "equal", "--legacy")       # the same, spelled by the tool
        self.assertEqual(rc, 0, out)
        self.assertIn("EQUAL", out)

    def test_old_layout_is_checked_with_its_own_base(self):
        rc, out = tool("--layout-rev", LEGACY_LAYOUT_REV, "check")
        self.assertEqual(rc, 0, out)
        self.assertIn("legacy layout", out)


if __name__ == "__main__":
    unittest.main()
