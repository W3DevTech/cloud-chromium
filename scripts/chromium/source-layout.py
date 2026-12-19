#!/usr/bin/env python3
"""The CloudChromium source layout: apply, export, fingerprint and equality tools.

The project's changes to Chromium live in the repository folder chromium/:

  chromium/overlay/<chromium path>   files that are entirely ours (a mirror of the tree)
  chromium/patches/series            patch order, one name per line
  chromium/patches/NNNN-*.patch      edits to Chromium files, one patch per feature
  chromium/branding/rules.json       product-name changes generated from rules
  chromium/layout.json               the base Chromium commit this folder is made for,
                                     which patch a changed Chromium file belongs to,
                                     where new files may live, the ignore list
  chromium/FINGERPRINT               one hash for the whole folder

Result = the layout's Chromium base commit (layout.json "base"), then the branding rules, then the patches in
series order (strict: no offsets, no reduced context), then the overlay files.

Commands (all accept --layout or --layout-rev, --fork and --base):
  fingerprint [--write|--check|--rev REV]
                                  hash of paths, modes, contents and order
  check [--pin]                   static consistency of the folder (no Chromium needed);
                                  --pin also requires the deps/chromium gitlink at HEAD to be the base
  base [--field F]                print the base commit (or its version, tag, upstream)
  tree                            git tree id the folder produces on the base
  apply [--dry-run]               turn a clean pinned checkout into the full tree
  export [--check] [--unsorted]   regenerate the folder from a working tree
  equal [--legacy | --reference-patch F | --reference-rev REV[:PATH] | --reference-tree T]
                                  prove the folder gives the same git tree as a
                                  reference (a default exists only for the legacy 155 base)

The base commit is recorded in layout.json, so one checkout of the right commit is all that
is needed; --base is only accepted when it is that commit (--allow-other-base lifts this for an
upgrade trial on a newer Chromium). To check an OLDER layout (for
example the one for the previous Chromium), read it from git history instead of the working
tree: --layout-rev REV materialises chromium/ as committed at REV (its own base commit, or the
deps/chromium gitlink at REV for layouts that predate the "base" record).

Nothing here ever modifies the fork's index, refs or objects: every git command
runs with a temporary index and a temporary object directory. Only `apply` writes
files in the fork's working tree. Needs git and python3 (3.7+); no GNU tools.
"""
import argparse
import atexit
import fnmatch
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

FORMAT = 1
FINGERPRINT_TAG = b"cloudchromium-source-fingerprint v1\n"
# Names that never belong in the folder or in an export.
JUNK_PATTERNS = ["*~", "*.orig", "*.rej", "*.swp", "*.swo", ".DS_Store", "*.pyc", "*.bak"]
# Never hashed, never exported (macOS Finder litter).
FS_NOISE = {".DS_Store"}
KNOWN_TOP = {"layout.json", "FINGERPRINT", "README.md", "overlay", "patches", "branding"}
# Files that would change this repository's own tooling if they were mirrored.
TOOLING_NAMES = {"package.json", "bunfig.toml", ".gitignore", ".gitattributes", "tsconfig.json",
                 "bun.lock", ".npmrc", ".prettierrc", ".editorconfig"}
NULL_SHA = "0" * 40
GIT_CONFIG = ["-c", "core.fsmonitor=false", "-c", "gc.auto=0", "-c", "core.quotePath=false",
              "-c", "advice.detachedHead=false", "-c", "core.excludesFile=/dev/null"]
# Untracked files are judged by the committed .gitignore files only; a developer's global
# excludes and .git/info/exclude must never hide a file from the export.
# (--exclude-per-directory also reads uncommitted .gitignore files; Repo.stray_gitignores reports those.)
PER_DIR_IGNORE = "--exclude-per-directory=.gitignore"
# The single 78,000-line patch this layout replaced, kept in history: the default reference.
# --- LEGACY (Chromium 155.0.8052.0) -----------------------------------------------------------
# Everything below that names the old pin is kept only so the 155 layout and the old single
# patch can still be compared from git history (`--layout-rev`, `equal`). Nothing else may use it.
LEGACY_BASE = "f1f1c8be96a15128dbe1e3ad99ba366b6f18f2d1"
LEGACY_LAYOUT_REV = "a92b45a15b74fce990ca08fc6ad3c60c099f2e85"   # last commit with the 155 chromium/ folder
LEGACY_PATCH_PATH = "scripts/chromium/macos-source.patch"
LEGACY_REFERENCE = "21bc6193264f621caf75c6d51fbcaced48a6441b:" + LEGACY_PATCH_PATH
# --- end of the legacy section -------------------------------------------------------------------
COMMIT_RE = re.compile(r"^[0-9a-f]{40}$")
PATCH_NAME = re.compile(r"^[0-9]{4}-[a-z0-9][a-z0-9-]*\.patch$")


class LayoutError(Exception):
    """A problem the user must fix; printed without a traceback."""


def say(msg=""):
    sys.stdout.write(msg + "\n")
    sys.stdout.flush()


def warn(msg):
    sys.stderr.write(msg + "\n")
    sys.stderr.flush()


# ---------------------------------------------------------------------------
# Paths and the folder
# ---------------------------------------------------------------------------

def script_repo_root():
    here = os.path.dirname(os.path.abspath(__file__))
    out = subprocess.run(["git", "-C", here, "rev-parse", "--show-toplevel"], capture_output=True,
                         text=True)
    if out.returncode:
        raise LayoutError("cannot find the repository root from %s" % here)
    return out.stdout.strip()


def bad_path(path):
    """Reason a path may not be mirrored, or None."""
    if not path or path.startswith("/") or path.endswith("/") or "\\" in path or "\0" in path:
        return "not a relative file path"
    parts = path.split("/")
    if any(p in ("", ".", "..", ".git") for p in parts):
        return "contains an empty, '.', '..' or '.git' component"
    try:
        path.encode("ascii")
    except UnicodeEncodeError:
        return "not ASCII (paths must be identical on every OS)"
    return None


def match_pattern(pattern, path):
    """Exact path, directory prefix (ends with '/'), or glob where * also crosses '/'."""
    if pattern.endswith("/"):
        return path.startswith(pattern)
    if any(c in pattern for c in "*?["):
        return fnmatch.fnmatchcase(path, pattern)
    return path == pattern


def match_any(patterns, path):
    return any(match_pattern(p, path) for p in patterns)


def is_junk(path):
    return any(fnmatch.fnmatchcase(path.rsplit("/", 1)[-1], p) for p in JUNK_PATTERNS)


def read_bytes(path):
    with open(path, "rb") as f:
        return f.read()


def write_if_changed(path, data, executable=None):
    """Write only when bytes (or the exec bit) differ. Returns True when it wrote."""
    try:
        same = read_bytes(path) == data
    except IOError:
        same = False
    if same:
        if executable is not None and bool(os.stat(path).st_mode & 0o100) != executable:
            os.chmod(path, 0o755 if executable else 0o644)
            return True
        return False
    os.makedirs(os.path.dirname(path), exist_ok=True)
    tmp = path + ".cc-tmp"
    with open(tmp, "wb") as f:
        f.write(data)
    os.chmod(tmp, 0o755 if executable else 0o644)
    os.replace(tmp, path)
    return True


def list_files(top):
    """Regular files below top as sorted (relpath, absolute, is_executable); rejects links."""
    found = []
    if not os.path.isdir(top):
        return found
    for dirpath, dirnames, filenames in os.walk(top):
        dirnames.sort()
        for name in list(dirnames):
            full = os.path.join(dirpath, name)
            if os.path.islink(full):
                raise LayoutError("symlink not allowed: %s" % full)
        for name in filenames:
            if name in FS_NOISE:
                continue
            full = os.path.join(dirpath, name)
            if os.path.islink(full) or not os.path.isfile(full):
                raise LayoutError("not a regular file: %s" % full)
            rel = os.path.relpath(full, top).replace(os.sep, "/")
            found.append((rel, full, bool(os.stat(full).st_mode & 0o100)))
    found.sort(key=lambda e: e[0].encode("utf-8"))
    return found


class Layout:
    def __init__(self, root, from_rev=None):
        self.root = os.path.abspath(root)
        self.from_rev = from_rev       # set when materialised from git history (--layout-rev)
        self.overlay_dir = os.path.join(self.root, "overlay")
        self.patches_dir = os.path.join(self.root, "patches")
        self.series_file = os.path.join(self.patches_dir, "series")
        self.rules_file = os.path.join(self.root, "branding", "rules.json")
        self.conf_file = os.path.join(self.root, "layout.json")
        self.fingerprint_file = os.path.join(self.root, "FINGERPRINT")
        self._conf = None
        self._rules = None

    # -- configuration -----------------------------------------------------
    def conf(self):
        if self._conf is None:
            self._conf = load_conf(self.conf_file)
        return self._conf

    def base(self):
        """The recorded base record, or None for a layout that predates it."""
        return self.conf().get("base")

    def rules(self):
        if self._rules is None:
            self._rules = load_rules(self.rules_file)
        return self._rules

    def series(self):
        if not os.path.isfile(self.series_file):
            raise LayoutError("missing %s" % self.series_file)
        names = []
        for line in read_bytes(self.series_file).decode("utf-8").split("\n"):
            line = line.strip()
            if line and not line.startswith("#"):
                names.append(line)
        return names

    def overlay_files(self):
        return list_files(self.overlay_dir)

    # -- fingerprint -------------------------------------------------------
    def fingerprint(self):
        """One hash over every file below the folder: path, exec bit, size, content, order."""
        return fingerprint_of((rel, exe, read_bytes(full)) for rel, full, exe in list_files(self.root))


def fingerprint_of(entries):
    """entries: (relpath, is_executable, bytes) sorted by path. The one definition of the hash."""
    outer = hashlib.sha256()
    outer.update(FINGERPRINT_TAG)
    for rel, exe, data in entries:
        if rel == "FINGERPRINT" or rel.rsplit("/", 1)[-1] in FS_NOISE:
            continue
        reason = bad_path(rel)
        if reason:
            raise LayoutError("cannot fingerprint %s: %s" % (rel, reason))
        outer.update(("%s %d %s %s\n" % ("755" if exe else "644", len(data),
                                         hashlib.sha256(data).hexdigest(), rel)).encode("ascii"))
    return outer.hexdigest()


def fingerprint_at_revision(repo_root, folder, rev):
    """The fingerprint of the folder as committed at rev (any commit or tree), without a checkout."""
    def run(args, data=None):
        proc = subprocess.run(["git", "-C", repo_root] + GIT_CONFIG + args, input=data,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if proc.returncode:
            raise LayoutError("git %s failed: %s" % (args[0], clean_stderr(proc.stderr)))
        return proc.stdout
    listing = run(["ls-tree", "-r", "-z", rev, "--", folder])
    prefix = folder.rstrip("/") + "/"
    found = []
    for rec in listing.split(b"\0"):
        if not rec:
            continue
        meta, _, name = rec.partition(b"\t")
        mode, kind, sha = meta.decode().split()
        name = name.decode("utf-8", "surrogateescape")
        if mode not in ("100644", "100755"):
            raise LayoutError("%s at %s is not a regular file (mode %s)" % (name, rev, mode))
        found.append((name[len(prefix):], mode == "100755", sha))
    if not found:
        raise LayoutError("no folder %s at %s" % (folder, rev))
    found.sort(key=lambda e: e[0].encode("utf-8"))
    out = run(["cat-file", "--batch"], ("".join(sha + "\n" for _, _, sha in found)).encode())
    entries = []
    pos = 0
    for rel, exe, sha in found:
        end = out.index(b"\n", pos)
        _, kind, size = out[pos:end].decode().split()
        start = end + 1
        entries.append((rel, exe, out[start:start + int(size)]))
        pos = start + int(size) + 1
    return fingerprint_of(entries)


def load_json(path, what):
    try:
        return json.loads(read_bytes(path).decode("utf-8"))
    except IOError:
        raise LayoutError("missing %s" % path)
    except ValueError as exc:
        raise LayoutError("%s is not valid JSON: %s" % (what, exc))


def expect_keys(obj, allowed, required, what):
    if not isinstance(obj, dict):
        raise LayoutError("%s must be an object" % what)
    unknown = sorted(set(obj) - set(allowed))
    if unknown:
        raise LayoutError("%s: unknown key(s) %s" % (what, ", ".join(unknown)))
    missing = [k for k in required if k not in obj]
    if missing:
        raise LayoutError("%s: missing key(s) %s" % (what, ", ".join(missing)))


def load_conf(path):
    conf = load_json(path, "layout.json")
    expect_keys(conf, ["format", "base", "unsorted_patch", "ignore", "overlay", "patches"],
                ["format", "unsorted_patch", "ignore", "overlay", "patches"], "layout.json")
    if "base" in conf:
        # Layouts committed before the base record existed (format 1 without "base") still load, so
        # they can be checked from git history; the working-tree layout always has it (check requires it).
        expect_keys(conf["base"], ["commit", "version", "tag", "upstream"],
                    ["commit", "version", "tag", "upstream"], "layout.json base")
        if not COMMIT_RE.match(str(conf["base"]["commit"])):
            raise LayoutError("layout.json base.commit must be a full 40-character commit id")
        for key in ("version", "tag", "upstream"):
            if not isinstance(conf["base"][key], str) or not conf["base"][key].strip():
                raise LayoutError("layout.json base.%s must be a non-empty string" % key)
    if conf["format"] != FORMAT:
        raise LayoutError("layout.json: unsupported format %r" % (conf["format"],))
    if not PATCH_NAME.match(str(conf["unsorted_patch"])):
        raise LayoutError("layout.json: bad unsorted_patch name %r" % (conf["unsorted_patch"],))
    for i, entry in enumerate(conf["ignore"]):
        expect_keys(entry, ["path", "reason"], ["path", "reason"], "layout.json ignore[%d]" % i)
        if not entry["reason"].strip():
            raise LayoutError("layout.json ignore[%d]: a reason is required" % i)
    if not all(isinstance(p, str) and p for p in conf["overlay"]):
        raise LayoutError("layout.json: overlay must be a list of path patterns")
    names = set()
    for i, entry in enumerate(conf["patches"]):
        expect_keys(entry, ["name", "description", "paths"], ["name", "description", "paths"],
                    "layout.json patches[%d]" % i)
        if not PATCH_NAME.match(entry["name"]):
            raise LayoutError("layout.json patches[%d]: name %r must look like 0100-feature.patch"
                              % (i, entry["name"]))
        if entry["name"] in names or entry["name"] == conf["unsorted_patch"]:
            raise LayoutError("layout.json: duplicate patch name %s" % entry["name"])
        names.add(entry["name"])
        if not all(isinstance(p, str) and p for p in entry["paths"]):
            raise LayoutError("layout.json patches[%d]: paths must be path patterns" % i)
    order = [e["name"] for e in conf["patches"]]
    if order != sorted(order):
        raise LayoutError("layout.json: patches must be listed in ascending name order")
    return conf


def load_rules(path):
    doc = load_json(path, "branding/rules.json")
    expect_keys(doc, ["format", "description", "files"], ["format", "files"], "rules.json")
    if doc["format"] != FORMAT:
        raise LayoutError("rules.json: unsupported format %r" % (doc["format"],))
    seen = set()
    files = []
    for i, entry in enumerate(doc["files"]):
        what = "rules.json files[%d]" % i
        expect_keys(entry, ["path", "rules"], ["path", "rules"], what)
        if bad_path(entry["path"]):
            raise LayoutError("%s: bad path %r" % (what, entry["path"]))
        if entry["path"] in seen:
            raise LayoutError("%s: %s listed twice" % (what, entry["path"]))
        seen.add(entry["path"])
        if not entry["rules"]:
            raise LayoutError("%s: no rules" % what)
        for j, rule in enumerate(entry["rules"]):
            rw = "%s rules[%d]" % (what, j)
            expect_keys(rule, ["id", "find", "replace", "count", "literal", "skip", "note"],
                        ["id", "find", "replace", "count"], rw)
            if not isinstance(rule["count"], int) or isinstance(rule["count"], bool) or rule["count"] < 1:
                raise LayoutError("%s: count must be a positive integer" % rw)
            try:
                re.compile(rule["find"])
                for s in rule.get("skip", []):
                    re.compile(s)
            except re.error as exc:
                raise LayoutError("%s: bad regular expression: %s" % (rw, exc))
        files.append(entry)
    return files


# ---------------------------------------------------------------------------
# Branding rules
# ---------------------------------------------------------------------------

def run_rule(lines, rule):
    """Apply one branding rule to the list of lines in place; return (replacements, [(line no, text)])."""
    find = re.compile(re.escape(rule["find"]) if rule.get("literal") else rule["find"])
    skips = [re.compile(s) for s in rule.get("skip", [])]
    replacement = rule["replace"]
    total = 0
    hits = []
    for i, line in enumerate(lines):
        if any(s.search(line) for s in skips):
            continue
        new, n = find.subn(lambda m: replacement, line)
        if n:
            lines[i] = new
            total += n
            hits.append((i + 1, line.strip()))
    return total, hits


def apply_rules(path, data, rules, problems):
    """Return data with the rules applied; append a description to problems on any mismatch."""
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError:
        problems.append("%s: not valid UTF-8, branding rules cannot apply" % path)
        return data
    lines = text.split("\n")
    for rule in rules:
        total, hits = run_rule(lines, rule)
        if total != rule["count"]:
            sample = "".join("\n      line %d: %s" % (n, t[:140]) for n, t in hits[:12])
            more = "\n      ... %d more lines" % (len(hits) - 12) if len(hits) > 12 else ""
            what = "string is missing" if total == 0 else "count changed"
            problems.append("%s: rule %r (%s): expected %d replacement(s), found %d%s%s"
                            % (path, rule["id"], what, rule["count"], total, sample, more))
    return "\n".join(lines).encode("utf-8")


# ---------------------------------------------------------------------------
# Git plumbing on a temporary index and object directory
# ---------------------------------------------------------------------------

class Repo:
    """Runs git against the fork without ever writing to its index, refs or objects."""

    def __init__(self, fork, base, object_dir=None):
        self.fork = os.path.abspath(fork)
        if not os.path.isdir(self.fork):
            raise LayoutError("no Chromium checkout at %s (use --fork)" % self.fork)
        self.tmp = tempfile.mkdtemp(prefix="cc-layout-")
        # The generated objects go to a private directory (alternates give read access to the fork's
        # own store). With object_dir they outlive this process, so a caller can resolve the tree ids.
        self.obj_dir = os.path.abspath(object_dir) if object_dir else os.path.join(self.tmp, "obj")
        os.makedirs(self.obj_dir, exist_ok=True)
        env = dict(os.environ)
        for key in ("GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE", "GIT_OBJECT_DIRECTORY",
                    "GIT_ALTERNATE_OBJECT_DIRECTORIES", "GIT_COMMON_DIR", "GIT_NAMESPACE"):
            env.pop(key, None)
        env["GIT_OPTIONAL_LOCKS"] = "0"
        env["GIT_TERMINAL_PROMPT"] = "0"
        env["LC_ALL"] = "C"
        env["PYTHONDONTWRITEBYTECODE"] = "1"
        self.env = env
        self._counter = 0
        try:
            self.git_dir = self._git_path("")
            self.objects = self._git_path("objects")
            env["GIT_OBJECT_DIRECTORY"] = self.obj_dir
            env["GIT_ALTERNATE_OBJECT_DIRECTORIES"] = self.objects
            self.base_commit = None
            self.base_tree = self._resolve(base + "^{tree}", "base tree")
            try:
                self.base_commit = self._resolve(base + "^{commit}", "base commit")
            except LayoutError:
                pass
        except BaseException:
            self.close()
            raise

    def close(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def _git_path(self, name):
        out = subprocess.run(["git", "-C", self.fork, "rev-parse", "--git-path", name or "."],
                             capture_output=True, text=True, env=self.env)
        if out.returncode:
            raise LayoutError("%s is not a git checkout: %s" % (self.fork, out.stderr.strip()))
        path = out.stdout.strip()
        if not os.path.isabs(path):
            path = os.path.join(self.fork, path)
        return os.path.normpath(path)

    def _resolve(self, rev, what):
        out = subprocess.run(["git", "-C", self.fork] + GIT_CONFIG + ["rev-parse", "--verify", "-q", rev],
                             capture_output=True, text=True, env=self.env)
        if out.returncode or not out.stdout.strip():
            raise LayoutError("cannot resolve %s %r in %s" % (what, rev, self.fork))
        return out.stdout.strip()

    def new_index(self):
        self._counter += 1
        return os.path.join(self.tmp, "index.%d" % self._counter)

    def git(self, *args, **kw):
        """Run git in the fork; kw: index=, input=, check=, cwd_fork=True. Returns stdout bytes."""
        env = dict(self.env)
        if kw.get("index"):
            env["GIT_INDEX_FILE"] = kw["index"]
        proc = subprocess.run(["git", "-C", self.fork] + GIT_CONFIG + list(args), env=env,
                              input=kw.get("input"), stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if proc.returncode and kw.get("check", True):
            raise LayoutError("git %s failed:\n%s" % (" ".join(args[:3]), clean_stderr(proc.stderr)))
        self.last_stderr = proc.stderr
        self.last_returncode = proc.returncode
        return proc.stdout

    def git_in(self, subdir, *args):
        """Run a read-only git command inside a submodule checkout of the fork; stdout bytes."""
        env = dict(self.env)   # the submodule has its own object store, not the scratch one
        env.pop("GIT_OBJECT_DIRECTORY", None)
        env.pop("GIT_ALTERNATE_OBJECT_DIRECTORIES", None)
        proc = subprocess.run(["git", "-C", os.path.join(self.fork, subdir)] + GIT_CONFIG + list(args),
                              env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if proc.returncode:
            raise LayoutError("git %s failed in %s:\n%s" % (" ".join(args[:3]), subdir, clean_stderr(proc.stderr)))
        return proc.stdout

    def dirty_submodules(self, ignore_patterns):
        """Messages for every submodule checkout whose content differs from what the fork records.

        git add -A only records a submodule's HEAD, so uncommitted edits (and untracked files)
        inside a gitlink checkout are invisible to a tree snapshot. They are read here from
        git status --ignore-submodules=none, which is read only (no optional locks). A dirty
        submodule is accepted only when every changed file inside it is on the ignore list.
        """
        out = self.git("status", "--porcelain=v2", "-z", "--untracked-files=no", "--no-renames",
                       "--ignore-submodules=none")
        found = []
        items = out.split(b"\0")
        i = 0
        while i < len(items):
            item = items[i]
            i += 1
            if not item:
                continue
            kind = item[:1]
            if kind == b"2":
                fields = item.split(b" ", 9)
                i += 1   # the original path follows as its own item
            elif kind == b"u":
                fields = item.split(b" ", 10)
            elif kind == b"1":
                fields = item.split(b" ", 8)
            else:
                continue
            if len(fields) < 9:
                continue
            sub = fields[2].decode("ascii", "replace")
            path = fields[-1].decode("utf-8", "surrogateescape")
            if sub[:1] != "S" or sub == "N...":
                continue
            if match_any(ignore_patterns, path):
                continue
            if sub[1:2] == "C":
                found.append("%s (submodule is checked out at a commit other than the recorded one)" % path)
            if sub[2:3] != "." or sub[3:4] != ".":
                inner = self.git_in(path, "status", "--porcelain=v1", "-z", "--untracked-files=all",
                                    "--no-renames", "--ignore-submodules=none")
                files = [e[3:].decode("utf-8", "surrogateescape") for e in inner.split(b"\0") if len(e) > 3]
                bad = [f for f in files if not match_any(ignore_patterns, path + "/" + f)]
                for f in bad[:20]:
                    found.append("%s/%s (changed or untracked inside the submodule %s; export cannot carry it)"
                                 % (path, f, path))
                if len(bad) > 20:
                    found.append("%s: ... and %d more changed files inside the submodule" % (path, len(bad) - 20))
                if not files:
                    found.append("%s (submodule reports changes that git status cannot list)" % path)
        return found

    def stray_gitignores(self, ignore_patterns, index=None):
        """Untracked .gitignore files that hide themselves (and so their neighbours) from git.

        Untracked files are judged by the committed .gitignore files only. An uncommitted
        .gitignore is also read by --exclude-per-directory, and one containing '*' ignores itself
        and everything beside it. Such a file is listed individually by ls-files -o -i; directories
        that the committed rules ignore as a whole (out/) are collapsed and never show up here.
        """
        out = self.git("ls-files", "-o", "-i", "-z", "--directory", PER_DIR_IGNORE, index=index)
        found = []
        for item in out.split(b"\0"):
            path = item.decode("utf-8", "surrogateescape")
            if path and not path.endswith("/") and path.rsplit("/", 1)[-1] == ".gitignore" \
                    and not match_any(ignore_patterns, path):
                found.append("%s: .gitignore that is not committed in HEAD; it hides files beside it, so they "
                             "would silently not ship (remove it, commit it, or list it under ignore in layout.json)"
                             % path)
        return found

    def skip_worktree_dirty(self, ignore_patterns, skip_paths=()):
        """Skip-worktree entries whose file is on disk but differs from HEAD (git status hides these)."""
        present = []
        for item in self.git("ls-files", "-t", "-z").split(b"\0"):
            if item[:2] == b"S ":
                path = item[2:].decode("utf-8", "surrogateescape")
                if path not in skip_paths and os.path.lexists(os.path.join(self.fork, path)):
                    present.append(path)
        if not present:
            return []
        idx = self.new_index()
        self.git("read-tree", "HEAD", index=idx)
        head = {}
        for line in self.git("ls-files", "-s", "-z", index=idx).split(b"\0"):
            meta, _, name = line.partition(b"\t")
            if meta:
                mode, sha, _stage = meta.decode().split()
                head[name.decode("utf-8", "surrogateescape")] = (mode, sha)
        found = []
        for path in sorted(present):
            if match_any(ignore_patterns, path):
                continue
            full = os.path.join(self.fork, path)
            want = head.get(path)
            if want is None:
                found.append("%s (marked skip-worktree but not in HEAD)" % path)
            elif want[0] == "160000":
                continue
            elif os.path.islink(full):
                sha = self.hash_object(os.readlink(full).encode("utf-8", "surrogateescape"))
                if want != ("120000", sha):
                    found.append("%s (marked skip-worktree; the symlink differs from HEAD)" % path)
            elif not os.path.isfile(full):
                found.append("%s (marked skip-worktree; not a regular file)" % path)
            else:
                mode = "100755" if os.stat(full).st_mode & 0o100 else "100644"
                sha = self.git("hash-object", "--no-filters", "--", full).decode().strip()
                if want != (mode, sha):
                    found.append("%s (marked skip-worktree and edited; git status hides this)" % path)
        return found

    # -- trees and indexes -------------------------------------------------
    def base_index(self):
        idx = self.new_index()
        self.git("read-tree", self.base_tree, index=idx)
        return idx

    def write_tree(self, idx):
        return self.git("write-tree", "--missing-ok", index=idx).decode().strip()

    def ls_tree_entry(self, tree, path):
        """(mode, sha) of path in tree or None."""
        out = self.git("ls-tree", "-z", tree, "--", path)
        if not out:
            return None
        meta, _, name = out.rstrip(b"\0").partition(b"\t")
        mode, kind, sha = meta.decode().split()
        if name.decode("utf-8", "surrogateescape") != path:
            return None
        return mode, sha

    def cat_blob(self, sha):
        return self.git("cat-file", "blob", sha)

    def hash_object(self, data):
        return self.git("hash-object", "-w", "--no-filters", "--stdin", input=data).decode().strip()

    def update_index(self, idx, entries):
        """entries: [(mode, sha, path)]; mode '0' removes the path."""
        if not entries:
            return
        lines = []
        for mode, sha, path in entries:
            if mode == "0":
                lines.append("0 %s\t%s\n" % (NULL_SHA, path))
            else:
                lines.append("%s %s\t%s\n" % (mode, sha, path))
        self.git("update-index", "--index-info", index=idx, input="".join(lines).encode("utf-8"))

    def diff_tree(self, a, b, *extra):
        """Raw changes between trees: [(status, old_mode, new_mode, old_sha, new_sha, path)]."""
        out = self.git("diff-tree", "-r", "-z", "--raw", "--no-renames", "--full-index", *(list(extra) + [a, b]))
        toks = out.split(b"\0")
        changes = []
        i = 0
        while i + 1 < len(toks) and toks[i]:
            meta = toks[i].decode().lstrip(":").split()
            path = toks[i + 1].decode("utf-8", "surrogateescape")
            changes.append((meta[4][0], meta[0], meta[1], meta[2], meta[3], path))
            i += 2
        return changes

    # -- the layout pipeline ----------------------------------------------
    def branded_entries(self, layout):
        """Entries that put the branding rules on top of the base: [(mode, sha, path)]."""
        entries = []
        problems = []
        for entry in layout.rules():
            path = entry["path"]
            found = self.ls_tree_entry(self.base_tree, path)
            if not found or found[0] not in ("100644", "100755"):
                problems.append("%s: branding rule file is not in the Chromium base" % path)
                continue
            data = self.cat_blob(found[1])
            new = apply_rules(path, data, entry["rules"], problems)
            entries.append((found[0], self.hash_object(new), path))
        if problems:
            raise LayoutError("branding rules no longer match the Chromium base:\n  " + "\n  ".join(problems))
        return entries

    def pre_tree(self, layout):
        """Base plus branding rules: the tree the patches are made against."""
        idx = self.base_index()
        self.update_index(idx, self.branded_entries(layout))
        return self.write_tree(idx), idx

    def apply_patch_strict(self, idx, patch_path, label):
        """git apply --cached with no offsets and no reduced context."""
        self.git("apply", "--cached", "--verbose", "--whitespace=nowarn", "-C3", patch_path, index=idx,
                 check=False)
        err = self.last_stderr.decode("utf-8", "replace")
        if self.last_returncode:
            raise LayoutError("patch %s does not apply:\n%s" % (label, clean_stderr(self.last_stderr)))
        loose = [l for l in err.splitlines() if "(offset" in l or "fuzz" in l.lower()
                 or l.startswith("Context reduced")]
        if loose:
            raise LayoutError("patch %s applies only loosely (offsets or reduced context are not "
                              "allowed; re-export it):\n  %s" % (label, "\n  ".join(loose[:10])))

    def layout_tree(self, layout):
        """Apply branding, patches and overlay to the base in a temporary index; return tree id."""
        pre, idx = self.pre_tree(layout)
        names = layout.series()
        for name in names:
            path = os.path.join(layout.patches_dir, name)
            if not os.path.isfile(path):
                raise LayoutError("series lists %s but the file is missing" % name)
            self.apply_patch_strict(idx, path, name)
        files = layout.overlay_files()
        existing = set()
        if files:
            out = self.git("ls-files", "-z", "--", *[f[0] for f in files], index=idx)
            existing = set(p.decode("utf-8", "surrogateescape") for p in out.split(b"\0") if p)
        clash = sorted(rel for rel, _, _ in files if rel in existing)
        if clash:
            raise LayoutError("overlay files that already exist in the Chromium base or in a patch "
                              "(ours must be new files):\n  " + "\n  ".join(clash))
        entries = []
        if files:
            shas = self.git("hash-object", "-w", "--no-filters", "--stdin-paths",
                            input="".join(f[1] + "\n" for f in files).encode("utf-8")).decode().split()
            for (rel, _, exe), sha in zip(files, shas):
                entries.append(("100755" if exe else "100644", sha, rel))
        self.update_index(idx, entries)
        return self.write_tree(idx)

    def reference_tree_from_patch(self, patch_path):
        idx = self.base_index()
        self.git("apply", "--cached", "--whitespace=nowarn", patch_path, index=idx, check=False)
        if self.last_returncode:
            raise LayoutError("reference patch does not apply to the base:\n" + clean_stderr(self.last_stderr))
        return self.write_tree(idx)

    # -- the working tree --------------------------------------------------
    def snapshot_worktree(self):
        """(tree id, index file, hidden) of the fork's working tree.

        The index is built fresh from HEAD, so it holds no stat data: git must rehash every file
        and cannot take a same-size edit for unchanged (a copied index would, because the copy gets
        a new mtime), and assume-unchanged or skip-worktree flags cannot hide an edit. Only the
        fork's own index is read, never written. hidden lists untracked files (or directories)
        that only .git/info/exclude hides; the committed .gitignore files are the only excludes.
        """
        idx = self.new_index()
        real = self._git_path("index")
        sparse = []
        if os.path.exists(real):
            out = self.git("ls-files", "-t", "-z")
            for item in out.split(b"\0"):
                if item[:2] == b"S ":
                    path = item[2:].decode("utf-8", "surrogateescape")
                    if not os.path.lexists(os.path.join(self.fork, path)):
                        sparse.append(path)
        self.git("read-tree", "HEAD", index=idx, check=False)
        if self.last_returncode:
            self.git("read-tree", "--empty", index=idx)
        held = {}
        if sparse:
            want = set(sparse)
            for line in self.git("ls-files", "-s", "-z", index=idx).split(b"\0"):
                meta, _, name = line.partition(b"\t")
                name = name.decode("utf-8", "surrogateescape")
                if name in want:
                    mode, sha, _stage = meta.decode().split()
                    held[name] = (mode, sha, name)
        # Always --sparse: without it git skips edits to tracked files outside the sparse patterns
        # and still exits 0, which would silently drop them from the export.
        self.git("add", "-A", "--sparse", "--", ".", index=idx, check=False)
        if self.last_returncode:
            raise LayoutError("git add failed:\n%s" % clean_stderr(self.last_stderr))
        if held:
            # Files a sparse checkout leaves out of the working tree are not deletions.
            self.update_index(idx, [held[p] for p in sorted(held)])
        out = self.git("ls-files", "-o", "-z", "--directory", "--no-empty-directory", PER_DIR_IGNORE,
                        index=idx)
        hidden = [p.decode("utf-8", "surrogateescape") for p in out.split(b"\0") if p]
        return self.write_tree(idx), idx, hidden


def clean_stderr(raw):
    lines = raw.decode("utf-8", "replace").splitlines()
    lines = [l for l in lines if "unable to normalize alternate object path" not in l]
    return "\n".join(lines[:40])


# ---------------------------------------------------------------------------
# Resolving the arguments
# ---------------------------------------------------------------------------

_TEMP_LAYOUTS = []


def _cleanup_temp_layouts():
    while _TEMP_LAYOUTS:
        shutil.rmtree(_TEMP_LAYOUTS.pop(), ignore_errors=True)


atexit.register(_cleanup_temp_layouts)


def layout_from_revision(project, rev):
    """Materialise chromium/ as committed at REV in a temporary folder (deleted at exit)."""
    tmp = tempfile.mkdtemp(prefix="cc-layout-rev-")
    _TEMP_LAYOUTS.append(tmp)
    arch = subprocess.run(["git", "-C", project] + GIT_CONFIG + ["archive", "--format=tar", rev, "chromium"],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if arch.returncode or not arch.stdout:
        raise LayoutError("cannot read chromium/ at %s from the project history (%s)"
                          % (rev, clean_stderr(arch.stderr) or "no such folder"))
    proc = subprocess.run(["tar", "-x", "-C", tmp], input=arch.stdout, stderr=subprocess.PIPE)
    if proc.returncode:
        raise LayoutError("cannot unpack chromium/ at %s: %s" % (rev, clean_stderr(proc.stderr)))
    return Layout(os.path.join(tmp, "chromium"), from_rev=rev)


def open_layout(args):
    """The layout folder named by --layout / --layout-rev, else the working tree's chromium/."""
    rev = getattr(args, "layout_rev", None)
    if rev and getattr(args, "layout", None):
        raise LayoutError("use either --layout or --layout-rev, not both")
    if rev:
        return layout_from_revision(script_repo_root(), rev)
    return Layout(args.layout or os.path.join(script_repo_root(), "chromium"))


def gitlink_at(project, rev):
    out = subprocess.run(["git", "-C", project] + GIT_CONFIG + ["rev-parse", "%s:deps/chromium" % rev],
                         capture_output=True, text=True)
    if out.returncode or not COMMIT_RE.match(out.stdout.strip()):
        return None
    return out.stdout.strip()


def resolve_base(layout, args):
    """The base commit: the layout's own record. --base may only restate it."""
    given = getattr(args, "base", None)
    rec = layout.base()
    if rec:
        if given and given != rec["commit"]:
            if not getattr(args, "allow_other_base", False):
                raise LayoutError("this layout is made for Chromium %s (%s) but --base is %s; a layout only applies "
                                  "to its own base. To look at an older layout use --layout-rev REV (its base comes "
                                  "from git history); to try the layout on a newer Chromium (an upgrade trial) add "
                                  "--allow-other-base." % (rec["version"], rec["commit"], given))
            warn("warning: trial on %s, not on the layout's own base %s (%s)" % (given, rec["commit"], rec["version"]))
            return given
        return rec["commit"]
    # A layout that predates the base record (only possible from git history): its base is the
    # deps/chromium gitlink of the revision it was committed at, unless --base says otherwise.
    if given:
        return given
    project = None
    try:
        project = script_repo_root()
    except LayoutError:
        pass
    rev = layout.from_rev or "HEAD"
    base = gitlink_at(project or ".", rev) if project else None
    if not base:
        raise LayoutError("this layout has no base record and %s:deps/chromium cannot be read; pass --base REV" % rev)
    return base


def resolve_context(args, need_repo):
    layout = open_layout(args)
    if not need_repo:
        return layout, None
    project = None
    try:
        project = script_repo_root()
    except LayoutError:
        pass
    fork = args.fork or os.environ.get("CC_FORK_DIR") or (os.path.join(project, "deps", "chromium") if project else None)
    if not fork:
        raise LayoutError("no Chromium checkout: pass --fork DIR")
    given = getattr(args, "base", None)
    if given and not COMMIT_RE.match(given):
        # A symbolic --base (HEAD, a tag, a branch) means the commit it names in the checkout; the layout's
        # base record is compared with that commit, never with the spelling.
        resolved = subprocess.run(["git", "rev-parse", "--verify", "--quiet", given + "^{commit}"], cwd=fork,
                                  stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
        if resolved.returncode != 0 or not resolved.stdout.strip():
            raise LayoutError("--base %s does not name a commit in %s" % (given, fork))
        args.base = resolved.stdout.strip()
    base = resolve_base(layout, args)
    return layout, Repo(fork, base, getattr(args, "object_dir", None))


# ---------------------------------------------------------------------------
# check
# ---------------------------------------------------------------------------

def patch_paths(data):
    """Paths a patch file touches, from its 'diff --git a/X b/X' lines."""
    paths = []
    for m in re.finditer(rb"(?m)^diff --git a/(.+?) b/(.+)$", data):
        a, b = m.group(1).decode("utf-8", "surrogateescape"), m.group(2).decode("utf-8", "surrogateescape")
        if a != b:
            raise LayoutError("renames and copies are not supported in patches: %s -> %s" % (a, b))
        paths.append(b)
    return paths


def assign_patch(conf, path):
    for entry in conf["patches"]:
        if match_any(entry["paths"], path):
            return entry["name"]
    return None


def git_ignored(cwd, rels):
    """Paths among rels (relative to cwd) that .gitignore would exclude; [] outside a repository."""
    if not rels:
        return []
    proc = subprocess.run(["git", "check-ignore", "--no-index", "-z", "--stdin"], cwd=cwd,
                          input="\0".join(rels).encode("utf-8") + b"\0", stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE)
    if proc.returncode not in (0, 1):
        return []
    return [p.decode("utf-8", "surrogateescape") for p in proc.stdout.split(b"\0") if p]


def check_layout(layout, require_fingerprint=True):
    problems = []
    conf = layout.conf()
    rules = layout.rules()
    for name in sorted(os.listdir(layout.root)):
        if name not in KNOWN_TOP and name not in FS_NOISE:
            problems.append("unexpected entry in the folder: %s" % name)
    names = layout.series()
    expected = [e["name"] for e in conf["patches"]]
    on_disk = sorted(n for n in (os.listdir(layout.patches_dir) if os.path.isdir(layout.patches_dir) else [])
                     if n != "series" and n not in FS_NOISE)
    if len(set(names)) != len(names):
        problems.append("series lists a patch twice")
    for n in names:
        if n not in on_disk:
            problems.append("series lists %s but the file is missing" % n)
    for n in on_disk:
        if n not in names:
            problems.append("patches/%s is not in the series" % n)
        elif not PATCH_NAME.match(n):
            problems.append("patches/%s: bad name" % n)
    known = expected + [conf["unsorted_patch"]]
    if names != [n for n in known if n in names]:
        problems.append("series order differs from layout.json (series: %s)" % ", ".join(names))
    if conf["unsorted_patch"] in names:
        problems.append("%s is present: assign its files to a feature patch in layout.json and export again"
                        % conf["unsorted_patch"])
    owner = {}
    overlay_paths = set(rel for rel, _, _ in layout.overlay_files())
    for n in names:
        path = os.path.join(layout.patches_dir, n)
        if not os.path.isfile(path):
            continue
        data = read_bytes(path)
        paths = patch_paths(data)
        if not paths:
            problems.append("%s: contains no 'diff --git' sections" % n)
        for p in paths:
            reason = bad_path(p)
            if reason:
                problems.append("%s: %s: %s" % (n, p, reason))
            if p in owner:
                problems.append("%s is in two patches (%s and %s): one file, one patch" % (p, owner[p], n))
            owner[p] = n
            if p in overlay_paths:
                problems.append("%s is both an overlay file and edited by %s" % (p, n))
            want = assign_patch(conf, p) or conf["unsorted_patch"]
            if want != n:
                problems.append("%s is in %s but layout.json assigns it to %s" % (p, n, want))
    rule_paths = set(e["path"] for e in rules)
    for p in sorted(rule_paths & overlay_paths):
        problems.append("%s is both an overlay file and a branding rule target" % p)
    lowered = {}
    for rel, _, _ in layout.overlay_files():
        reason = bad_path(rel)
        if reason:
            problems.append("overlay/%s: %s" % (rel, reason))
        if rel.lower() in lowered:
            problems.append("overlay/%s and overlay/%s differ only by case" % (rel, lowered[rel.lower()]))
        lowered[rel.lower()] = rel
        if is_junk(rel):
            problems.append("overlay/%s looks like editor or merge litter" % rel)
        if rel.rsplit("/", 1)[-1] in TOOLING_NAMES:
            problems.append("overlay/%s would be picked up by this repository's tooling" % rel)
        if not match_any(conf["overlay"], rel):
            problems.append("overlay/%s is not covered by the overlay patterns in layout.json" % rel)
    for entry in conf["ignore"]:
        if entry["path"] in overlay_paths:
            problems.append("ignored path %s is also an overlay file" % entry["path"])
    everything = [rel for rel, _, _ in list_files(layout.root)]
    for rel in git_ignored(layout.root, everything):
        problems.append("%s is ignored by .gitignore and would be dropped from git" % rel)
    if require_fingerprint:
        want = layout.fingerprint()
        try:
            have = read_bytes(layout.fingerprint_file).decode("ascii").strip()
        except IOError:
            have = None
        if have != want:
            problems.append("FINGERPRINT is %s, folder hashes to %s (run export, or `fingerprint --write`)"
                            % (have or "missing", want))
    return problems


# ---------------------------------------------------------------------------
# export
# ---------------------------------------------------------------------------

def patch_header(entry):
    lines = ["# %s" % entry["name"]]
    for l in entry["description"].strip().splitlines():
        lines.append("# " + l if l.strip() else "#")
    lines += ["#", "# Generated by scripts/chromium/source-layout.py export. Change the files in",
              "# deps/chromium and export again instead of editing this patch by hand.", ""]
    return ("\n".join(lines) + "\n").encode("utf-8")


def make_diff(repo, pre, work, paths):
    """Git diff between two trees for exactly these paths, in path order."""
    out = []
    paths = sorted(paths, key=lambda p: p.encode("utf-8"))
    for i in range(0, len(paths), 150):
        chunk = paths[i:i + 150]
        out.append(repo.git("--literal-pathspecs", "diff-tree", "-p", "-r", "--no-renames", "--full-index",
                            "--binary", "--no-color", "--no-ext-diff", "--no-textconv", "-U3",
                            "--diff-algorithm=myers", "--src-prefix=a/", "--dst-prefix=b/",
                            pre, work, "--", *chunk))
    return b"".join(out)


def plan_export(repo, layout, allow_unsorted):
    """Work out the new folder content from the fork's working tree. Returns a plan dict."""
    conf = layout.conf()
    work_tree, work_idx, hidden = repo.snapshot_worktree()
    changes = repo.diff_tree(repo.base_tree, work_tree)
    problems = []
    ignored = []
    overlay = {}      # path -> (mode, sha)
    edits = []        # paths of changed Chromium files
    ignore_patterns = [e["path"] for e in conf["ignore"]]
    for status, old_mode, new_mode, old_sha, new_sha, path in changes:
        if match_any(ignore_patterns, path):
            ignored.append(path)
            continue
        if "160000" in (old_mode, new_mode):
            problems.append("%s: changed submodule (gitlink); not supported" % path)
        elif status == "A":
            reason = bad_path(path)
            if new_mode not in ("100644", "100755"):
                problems.append("%s: new %s is not a regular file" % (path, "symlink" if new_mode == "120000" else "entry"))
            elif reason:
                problems.append("%s: %s" % (path, reason))
            elif is_junk(path):
                problems.append("%s: looks like editor or merge litter (delete it, or list it under ignore in layout.json)" % path)
            elif path.rsplit("/", 1)[-1] in TOOLING_NAMES:
                problems.append("%s: would be picked up by this repository's tooling when mirrored" % path)
            elif not match_any(conf["overlay"], path):
                problems.append("%s: new file that is neither exported (no overlay pattern in layout.json "
                                "covers it) nor on the ignore list" % path)
            else:
                overlay[path] = (new_mode, new_sha)
        elif status in ("M", "D"):
            if "120000" in (old_mode, new_mode):
                problems.append("%s: symlink changes are not supported" % path)
            else:
                edits.append(path)
        else:
            problems.append("%s: change of kind %s is not supported" % (path, status))
    # Ignored files under git's own ignore rules that sit next to files we export.
    dirs = sorted(set(p.rsplit("/", 1)[0] + "/" for p in overlay if "/" in p))
    if dirs:
        out = repo.git("--literal-pathspecs", "ls-files", "-z", "-o", "-i",
                       "--directory", PER_DIR_IGNORE, "--", *dirs, index=work_idx)
        for p in out.split(b"\0"):
            p = p.decode("utf-8", "surrogateescape")
            if p and not match_any(ignore_patterns, p) and not match_any(ignore_patterns, p.rstrip("/")):
                problems.append("%s: exists next to exported files but git ignores it, so it would "
                                "silently not ship (rename it, or list it under ignore in layout.json)" % p)
    hidden = [p for p in hidden if not match_any(ignore_patterns, p) and not match_any(ignore_patterns, p.rstrip("/"))]
    for p in hidden[:40]:
        problems.append("%s: untracked and hidden only by .git/info/exclude, so it would silently not "
                        "ship (remove the exclude, or list it under ignore in layout.json)" % p)
    if len(hidden) > 40:
        problems.append("... and %d more hidden by .git/info/exclude" % (len(hidden) - 40))
    problems.extend(repo.dirty_submodules(ignore_patterns))
    problems.extend(repo.stray_gitignores(ignore_patterns, index=work_idx))
    # Paths that carry branding rules always take part, so a reverted rule shows as an edit.
    # Only files whose content differs from "base plus branding rules" need a patch.
    pre, _ = repo.pre_tree(layout)
    candidates = set(edits) | set(e["path"] for e in layout.rules() if not match_any(ignore_patterns, e["path"]))
    edits = [c[5] for c in repo.diff_tree(pre, work_tree) if c[5] in candidates]
    groups = {}
    unassigned = []
    for p in sorted(set(edits)):
        name = assign_patch(conf, p)
        if name is None:
            unassigned.append(p)
        else:
            groups.setdefault(name, []).append(p)
    if unassigned:
        if allow_unsorted:
            groups[conf["unsorted_patch"]] = unassigned
        else:
            problems.append("changed Chromium files that no patch in layout.json claims:\n    "
                            + "\n    ".join(unassigned)
                            + "\n  add them to a patch's paths in layout.json, or export with --unsorted")
    if problems:
        raise LayoutError("export refused; nothing was written.\n  " + "\n  ".join(problems))
    # The tree the folder must reproduce: the working tree minus ignored paths.
    eff_idx = repo.new_index()
    shutil.copyfile(work_idx, eff_idx)
    fixups = []
    for p in ignored:
        base = repo.ls_tree_entry(repo.base_tree, p)
        fixups.append((base[0], base[1], p) if base else ("0", NULL_SHA, p))
    repo.update_index(eff_idx, fixups)
    expected_tree = repo.write_tree(eff_idx)
    patches = {}
    order = [e["name"] for e in conf["patches"]] + [conf["unsorted_patch"]]
    desc = dict((e["name"], e) for e in conf["patches"])
    desc[conf["unsorted_patch"]] = {"name": conf["unsorted_patch"], "paths": [],
                                    "description": "Changed Chromium files not yet assigned to a feature patch.\nMove them in layout.json."}
    for name in order:
        if name not in groups:
            continue
        diff = make_diff(repo, pre, work_tree, groups[name])
        if diff:
            patches[name] = patch_header(desc[name]) + diff
    files = {}
    for path, (mode, sha) in overlay.items():
        files["overlay/" + path] = (repo.cat_blob(sha), mode == "100755")
    for name, data in patches.items():
        files["patches/" + name] = (data, False)
    series = [n for n in order if n in patches]
    series_text = "# Patch order. Generated by scripts/chromium/source-layout.py export.\n" + "".join(n + "\n" for n in series)
    files["patches/series"] = (series_text.encode("utf-8"), False)
    return {"files": files, "expected_tree": expected_tree, "ignored": ignored, "series": series,
            "overlay": sorted(overlay), "unsorted": bool(unassigned)}


def current_files(layout):
    """Everything the export owns today: relpath -> (bytes, exec)."""
    have = {}
    for rel, full, exe in layout.overlay_files():
        have["overlay/" + rel] = (read_bytes(full), exe)
    if os.path.isdir(layout.patches_dir):
        for name in sorted(os.listdir(layout.patches_dir)):
            full = os.path.join(layout.patches_dir, name)
            if name not in FS_NOISE and os.path.isfile(full):
                have["patches/" + name] = (read_bytes(full), False)
    return have


def cmd_export(args):
    if getattr(args, "layout_rev", None):
        raise LayoutError("export writes the layout folder; it cannot write to a layout read with --layout-rev")
    layout, repo = resolve_context(args, True)
    with repo:
        plan = plan_export(repo, layout, args.unsorted)
        files = plan["files"]
        # Prove the new content before touching anything: build it in a scratch folder.
        scratch = os.path.join(repo.tmp, "layout")
        shutil.copytree(layout.root, scratch)
        stage = Layout(scratch)
        apply_files(stage, files)
        got = repo.layout_tree(stage)
        if got != plan["expected_tree"]:
            diff = repo.diff_tree(plan["expected_tree"], got)
            raise LayoutError("internal check failed: exported folder gives tree %s, working tree is %s\n  %s"
                              % (got, plan["expected_tree"], "\n  ".join("%s %s" % (d[0], d[5]) for d in diff[:20])))
        fp = stage.fingerprint()
        have = current_files(layout)
        changed = sorted(set(files) ^ set(have)) + sorted(k for k in files if k in have and files[k] != have[k])
        changed = sorted(set(changed))
        try:
            old_fp = read_bytes(layout.fingerprint_file).decode("ascii").strip()
        except IOError:
            old_fp = None
        if args.check:
            if changed or old_fp != fp:
                say("The folder is out of date with the working tree:")
                for c in changed[:50]:
                    say("  %s %s" % ("changed" if c in files and c in have else ("new" if c in files else "stale"), c))
                if old_fp != fp:
                    say("  FINGERPRINT %s -> %s" % (old_fp, fp))
                return 1
            say("Up to date: %s" % fp)
            return 0
        apply_files(layout, files)
        write_if_changed(layout.fingerprint_file, (layout.fingerprint() + "\n").encode("ascii"))
        for p in plan["ignored"]:
            say("ignored (layout.json): %s" % p)
        say("Exported %d overlay file(s) and %d patch(es): %s"
            % (len(plan["overlay"]), len(plan["series"]), ", ".join(plan["series"]) or "none"))
        say("%d file(s) written or removed. Tree %s" % (len(changed), plan["expected_tree"]))
        say("Fingerprint %s" % layout.fingerprint())
        if plan["unsorted"]:
            warn("WARNING: %s holds unassigned files; assign them in layout.json." % layout.conf()["unsorted_patch"])
        return 0


def apply_files(layout, files):
    """Make overlay/ and patches/ contain exactly files (relpath under the folder -> (bytes, exec))."""
    have = current_files(layout)
    for rel in sorted(set(have) - set(files)):
        os.remove(os.path.join(layout.root, rel))
    for rel in sorted(files):
        data, exe = files[rel]
        write_if_changed(os.path.join(layout.root, rel), data, exe)
    for top in (layout.overlay_dir, layout.patches_dir):
        for dirpath, dirnames, filenames in os.walk(top, topdown=False):
            if dirpath != top and not os.listdir(dirpath):
                os.rmdir(dirpath)


# ---------------------------------------------------------------------------
# apply
# ---------------------------------------------------------------------------

def worktree_state(repo, rel):
    """(kind, sha, exec) of a path in the fork: kind is 'file', 'missing' or 'other'."""
    full = os.path.join(repo.fork, rel)
    if os.path.islink(full) or (os.path.exists(full) and not os.path.isfile(full)):
        return ("other", None, False)
    if not os.path.exists(full):
        return ("missing", None, False)
    return ("file", None, bool(os.stat(full).st_mode & 0o100))


def stray_in_checkout(repo, conf, touched):
    """What differs in the fork outside the paths the layout writes: a list of messages.

    Tracked changes come from git status on the fork's own index (read only); untracked files are
    judged by the committed .gitignore files and the layout's ignore list alone. Entries marked
    assume-unchanged cannot be verified and are refused too.
    """
    ignore_patterns = [e["path"] for e in conf["ignore"]]
    found = []
    out = repo.git("status", "--porcelain=v1", "-z", "--untracked-files=no", "--no-renames",
                   "--ignore-submodules=none")
    gitlinks = set()
    for line in repo.git("ls-files", "-s", "-z").split(b"\0"):
        meta, _, name = line.partition(b"\t")
        if meta.startswith(b"160000"):
            gitlinks.add(name.decode("utf-8", "surrogateescape"))
    for item in out.split(b"\0"):
        if len(item) > 3:
            path = item[3:].decode("utf-8", "surrogateescape")
            if path not in touched and path not in gitlinks:   # submodules: see dirty_submodules
                found.append("%s (tracked file changed outside the layout)" % path)
    for item in repo.git("ls-files", "-v", "-z").split(b"\0"):
        if len(item) > 2 and item[1:2] == b" " and item[:1].islower():
            found.append("%s (marked assume-unchanged, so its state cannot be checked)"
                         % item[2:].decode("utf-8", "surrogateescape"))
    found.extend(repo.dirty_submodules(ignore_patterns))
    found.extend(repo.skip_worktree_dirty(ignore_patterns, skip_paths=touched))
    found.extend(repo.stray_gitignores(ignore_patterns))
    for item in repo.git("ls-files", "-o", "-z", PER_DIR_IGNORE).split(b"\0"):
        path = item.decode("utf-8", "surrogateescape")
        if path and path not in touched and not match_any(ignore_patterns, path):
            found.append("%s (untracked file that git does not ignore)" % path)
    return sorted(set(found))


def cmd_apply(args):
    layout, repo = resolve_context(args, True)
    with repo:
        problems = check_layout(layout, require_fingerprint=False)
        if problems:
            raise LayoutError("the layout folder is inconsistent:\n  " + "\n  ".join(problems))
        head = repo._resolve("HEAD", "HEAD")
        if repo.base_commit and head != repo.base_commit:
            raise LayoutError("%s is at %s, not at the pinned base %s; check out the pinned revision "
                              "first (git submodule update deps/chromium)" % (repo.fork, head[:12], repo.base_commit[:12]))
        result = repo.layout_tree(layout)
        changes = repo.diff_tree(repo.base_tree, result)
        # Hash what is on disk for every path we would touch.
        present = [c[5] for c in changes]
        disk = {}
        files = [p for p in present if worktree_state(repo, p)[0] == "file"]
        if files:
            out = repo.git("hash-object", "--no-filters", "--stdin-paths",
                           input="".join(os.path.join(repo.fork, p) + "\n" for p in files).encode("utf-8"))
            for p, sha in zip(files, out.decode().split()):
                disk[p] = sha
        clean, applied, dirty = [], [], []
        for status, old_mode, new_mode, old_sha, new_sha, path in changes:
            kind, _, exe = worktree_state(repo, path)
            cur = disk.get(path)
            at_base = (kind == "missing" and old_mode == "000000") or \
                      (kind == "file" and old_mode != "000000" and cur == old_sha and exe == (old_mode == "100755"))
            at_result = (kind == "missing" and new_mode == "000000") or \
                        (kind == "file" and new_mode != "000000" and cur == new_sha and exe == (new_mode == "100755"))
            if at_result:
                applied.append(path)
            elif at_base:
                clean.append(path)
            else:
                dirty.append((path, "not a regular file" if kind == "other" else ("missing" if kind == "missing" else "modified")))
        total = len(changes)
        stray = stray_in_checkout(repo, layout.conf(), set(c[5] for c in changes))
        if stray:
            raise LayoutError("the checkout is not a clean pinned tree; nothing was changed.\n  "
                              + "\n  ".join(stray[:40]) + ("\n  ... and %d more" % (len(stray) - 40) if len(stray) > 40 else "")
                              + "\n  Remove or restore these first, or use a fresh checkout.")
        if total and len(applied) == total:
            say("Already applied: all %d files match the layout (nothing to do)." % total)
            return 0
        if dirty or applied:
            lines = ["%s (%s)" % d for d in dirty[:40]]
            if applied:
                lines.append("%d file(s) already have the layout's content but others do not (partly applied)" % len(applied))
            raise LayoutError("the checkout is not a clean pinned tree; nothing was changed.\n  "
                              + "\n  ".join(lines) + ("\n  ... and %d more" % (len(dirty) - 40) if len(dirty) > 40 else "")
                              + "\n  Restore these files to the pinned revision first, or use a fresh checkout.")
        if args.dry_run:
            say("Would write %d file(s); layout tree %s" % (total, result))
            return 0
        for status, old_mode, new_mode, old_sha, new_sha, path in changes:
            full = os.path.join(repo.fork, path)
            real = os.path.realpath(os.path.dirname(full))
            if not (real + os.sep).startswith(os.path.realpath(repo.fork) + os.sep):
                raise LayoutError("refusing to write outside the checkout: %s" % path)
            if new_mode == "000000":
                os.remove(full)
            else:
                write_if_changed(full, repo.cat_blob(new_sha), new_mode == "100755")
                if new_mode == "100755":
                    os.chmod(full, 0o755)
        say("Applied the layout: %d file(s) written (tree %s)." % (total, result))
        return 0


# ---------------------------------------------------------------------------
# equal / tree / fingerprint / check
# ---------------------------------------------------------------------------

def cmd_equal(args):
    if args.legacy:
        if args.layout_rev or args.layout:
            raise LayoutError("--legacy already means the 155 layout at %s" % LEGACY_LAYOUT_REV[:12])
        args.layout_rev = LEGACY_LAYOUT_REV
    layout, repo = resolve_context(args, True)
    with repo:
        if args.reference_tree:
            ref = repo._resolve(args.reference_tree + "^{tree}", "reference tree")
            ref_label = "tree %s" % args.reference_tree
        else:
            if args.reference_patch:
                patch, ref_label = args.reference_patch, "patch %s" % args.reference_patch
            else:
                if not args.reference_rev and repo.base_commit != LEGACY_BASE:
                    raise LayoutError("there is no default reference for this base (%s); the old single patch only "
                                      "exists for the legacy 155 base. Pass --reference-patch, --reference-rev or "
                                      "--reference-tree." % (repo.base_commit or "tree")[:12])
                spec = args.reference_rev or LEGACY_REFERENCE
                patch = os.path.join(repo.tmp, "reference.patch")
                rev, _, rel = spec.partition(":")
                rel = rel or LEGACY_PATCH_PATH
                proc = subprocess.run(["git", "-C", script_repo_root()] + GIT_CONFIG + ["show", "%s:%s" % (rev, rel)],
                                      stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                if proc.returncode:
                    raise LayoutError("cannot read the reference patch %s:%s from the project history (%s); "
                                      "fetch the history or pass --reference-patch FILE / --reference-tree TREE"
                                      % (rev, rel, clean_stderr(proc.stderr)))
                with open(patch, "wb") as fh:
                    fh.write(proc.stdout)
                ref_label = "patch %s:%s" % (rev[:12], rel)
            ref = repo.reference_tree_from_patch(patch)
        mine = repo.layout_tree(layout)
        say("base:      %s (%s)" % (repo.base_tree, repo.base_commit or "tree"))
        say("reference: %s  (%s)" % (ref, ref_label))
        say("layout:    %s  (%s, fingerprint %s)" % (mine, layout.root, layout.fingerprint()))
        if ref == mine:
            say("EQUAL: both give the same git tree object id.")
            return 0
        say("DIFFERENT: files that differ (reference -> layout):")
        for st, om, nm, osha, nsha, path in repo.diff_tree(ref, mine)[:200]:
            say("  %s %s %s -> %s %s" % (st, path, om, nm, "content" if osha != nsha else "mode"))
        return 1


def cmd_tree(args):
    layout, repo = resolve_context(args, True)
    with repo:
        say(repo.layout_tree(layout))
    return 0


def cmd_fingerprint(args):
    layout = open_layout(args)
    if args.rev:
        top = subprocess.run(["git", "-C", layout.root, "rev-parse", "--show-toplevel"], capture_output=True, text=True)
        if top.returncode:
            raise LayoutError("%s is not inside a git repository" % layout.root)
        root = top.stdout.strip()
        folder = os.path.relpath(os.path.realpath(layout.root), os.path.realpath(root)).replace(os.sep, "/")
        say(fingerprint_at_revision(root, folder, args.rev))
        return 0
    fp = layout.fingerprint()
    if args.write:
        write_if_changed(layout.fingerprint_file, (fp + "\n").encode("ascii"))
        say(fp)
        return 0
    if args.check:
        try:
            have = read_bytes(layout.fingerprint_file).decode("ascii").strip()
        except IOError:
            have = None
        if have != fp:
            warn("FINGERPRINT mismatch: recorded %s, folder hashes to %s" % (have, fp))
            return 1
    say(fp)
    return 0


def cmd_base(args):
    layout = open_layout(args)
    rec = layout.base()
    if not rec:
        raise LayoutError("this layout has no base record (it predates it); see --layout-rev and `check`")
    say(rec[args.field])
    return 0


def cmd_check(args):
    layout = open_layout(args)
    problems = check_layout(layout)
    if layout.base() is None and not layout.from_rev:
        problems.append("layout.json has no \"base\" record (commit, version, tag, upstream)")
    if args.pin:
        rec = layout.base()
        pinned = gitlink_at(script_repo_root(), "HEAD")
        if not rec:
            problems.append("--pin: the layout has no base record to compare with")
        elif pinned != rec["commit"]:
            problems.append("--pin: the deps/chromium gitlink at HEAD is %s but the layout is made for %s (%s). "
                            "Push that commit to the fork and move the gitlink to it (see the task README)."
                            % (pinned or "unreadable", rec["commit"], rec["version"]))
    if problems:
        warn("layout problems:\n  " + "\n  ".join(problems))
        return 1
    rec = layout.base()
    say("Layout OK (%d patch(es), %d overlay file(s), fingerprint %s, base %s)"
        % (len(layout.series()), len(layout.overlay_files()), layout.fingerprint(),
           ("%s %s" % (rec["version"], rec["commit"][:12])) if rec else "unrecorded (legacy layout)"))
    return 0


def build_parser():
    def common_options(**kw):
        common = argparse.ArgumentParser(add_help=False, **kw)
        common.add_argument("--layout", help="the layout folder (default: <repo>/chromium)")
        common.add_argument("--layout-rev", metavar="REV", help="use chromium/ as committed at this git revision "
                            "(to check an older layout, such as the one for the previous Chromium, from history)")
        common.add_argument("--fork", help="Chromium checkout (default: $CC_FORK_DIR or <repo>/deps/chromium)")
        common.add_argument("--base", help="base revision (default and only allowed value: the base recorded in "
                            "layout.json; for a layout from history without one, the gitlink at that revision)")
        common.add_argument("--allow-other-base", action="store_true", help="let --base name a commit other than the "
                            "layout's base (an upgrade trial: what fails on a newer Chromium); never for a result to ship")
        common.add_argument("--object-dir", help="keep the generated git objects in this directory, so the tree "
                            "ids stay resolvable afterwards (default: a temporary directory that is deleted)")
        return common
    # These options work before and after the subcommand. The copy on each subcommand must not
    # set a default: it would overwrite a value given before the subcommand with None.
    common = common_options(argument_default=argparse.SUPPRESS)
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0], parents=[common_options()])
    sub = parser.add_subparsers(dest="command", required=True)
    p = sub.add_parser("fingerprint", parents=[common], help="print the folder fingerprint")
    p.add_argument("--write", action="store_true", help="record it in chromium/FINGERPRINT")
    p.add_argument("--check", action="store_true", help="fail if it differs from chromium/FINGERPRINT")
    p.add_argument("--rev", help="fingerprint the folder as committed at this git revision instead of the files on disk")
    p = sub.add_parser("check", parents=[common], help="static consistency of the folder")
    p.add_argument("--pin", action="store_true", help="also require the deps/chromium gitlink at HEAD to be the layout's base")
    p = sub.add_parser("base", parents=[common], help="print the layout's base commit")
    p.add_argument("--field", choices=["commit", "version", "tag", "upstream"], default="commit")
    sub.add_parser("tree", parents=[common], help="print the git tree id the folder produces")
    p = sub.add_parser("apply", parents=[common], help="apply the folder to a clean pinned checkout")
    p.add_argument("--dry-run", action="store_true")
    p = sub.add_parser("export", parents=[common], help="regenerate the folder from a working tree")
    p.add_argument("--check", action="store_true", help="only report whether the folder is up to date")
    p.add_argument("--unsorted", action="store_true", help="put unassigned changed Chromium files in the unsorted patch")
    p = sub.add_parser("equal", parents=[common], help="prove tree equality against a reference")
    p.add_argument("--legacy", action="store_true", help="compare the legacy 155 layout, read from git history "
                   "(%s), with the old single patch; needs a checkout holding the 155 base %s"
                   % (LEGACY_LAYOUT_REV[:12], LEGACY_BASE[:12]))
    p.add_argument("--reference-patch", help="patch file applied to the base")
    p.add_argument("--reference-rev", metavar="REV[:PATH]",
                   help="patch read from the project's git history, PATH defaulting to scripts/chromium/"
                        "macos-source.patch (only the legacy 155 base has a default: the single-patch layout at %s)" % LEGACY_REFERENCE[:12])
    p.add_argument("--reference-tree", help="any tree-ish in the fork to compare with instead of a patch")
    return parser


def main(argv=None):
    args = build_parser().parse_args(argv)
    handlers = {"fingerprint": cmd_fingerprint, "check": cmd_check, "tree": cmd_tree, "apply": cmd_apply,
                "export": cmd_export, "equal": cmd_equal, "base": cmd_base}
    try:
        return handlers[args.command](args)
    except LayoutError as exc:
        warn("error: %s" % exc)
        return 1


if __name__ == "__main__":
    sys.exit(main())
