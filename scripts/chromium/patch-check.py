#!/usr/bin/env python3
"""Upgrade trial and sparse-checkout helper for the chromium/ source layout.

Subcommands:
  sparse   LAYOUT                   sparse-checkout patterns for every Chromium file the layout
                                    reads or writes (patch targets, branding files, overlay paths)
  trial    LAYOUT SOURCE_DIR        which edits no longer place in another Chromium: per feature
                                    patch and per file, plus branding rules that no longer match
  report   JSON...                  markdown table over trial --json files
  versions                          newest stable and dev versions (Chromium Dash)

The strict application of the layout (no offsets, no fuzz, branding counts) is done by
source-layout.py tree / apply; this file only answers the upgrade question: for a newer
Chromium, which edits can still be placed at all (at any offset, no fuzz)? Trial mode never
fails because edits fail; it fails only when its inputs are broken.
"""
import argparse
import base64
import collections
import hashlib
import importlib.util
import json
import os
import re
import sys
import time
import urllib.request
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
HUNK_RE = re.compile(rb"^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@")
DIFF_RE = re.compile(rb"^diff --git (.+)$")
EMPTY_BLOB = "e69de29bb2d1d6434b8b29ae775ad8c2e48c5391"
_ESC = {b"a": 7, b"b": 8, b"f": 12, b"n": 10, b"r": 13, b"t": 9, b"v": 11, b'"': 34, b"\\": 92}


def _unquote(s, start):
    """Read a git C-quoted string beginning at s[start] == '"'. Return (bytes, end index)."""
    out, i = bytearray(), start + 1
    while i < len(s):
        c = s[i:i + 1]
        if c == b'"':
            return bytes(out), i + 1
        if c == b"\\":
            e = s[i + 1:i + 2]
            if e in _ESC:
                out.append(_ESC[e])
                i += 2
            elif re.match(rb"[0-7]{3}", s[i + 1:i + 4]):
                out.append(int(s[i + 1:i + 4], 8) & 0xFF)
                i += 4
            else:
                raise PatchError(f"bad escape in quoted path: {s!r}")
        else:
            out += c
            i += 1
    raise PatchError(f"unterminated quoted path: {s!r}")


def split_diff_header(rest):
    """Split the part after 'diff --git ' into (a, b) path bytes, with a/ and b/ prefixes.

    Supports unquoted paths containing spaces and git's C-style quoted paths. For an
    unquoted pair git itself relies on both names being equal (no rename); a rename whose
    names contain spaces is ambiguous from this line alone and is rejected clearly.
    """
    if rest.startswith(b'"'):
        a, end = _unquote(rest, 0)
        if rest[end:end + 1] != b" ":
            raise PatchError(f"unsupported diff header: {rest!r}")
        tail = rest[end + 1:]
        if tail.startswith(b'"'):
            b, end2 = _unquote(tail, 0)
            if end2 != len(tail):
                raise PatchError(f"unsupported diff header: {rest!r}")
        else:
            b = tail
        return a, b
    if rest.endswith(b'"'):
        k = rest.find(b' "b/')
        if k < 0:
            raise PatchError(f"unsupported diff header: {rest!r}")
        b, end = _unquote(rest, k + 1)
        if end != len(rest):
            raise PatchError(f"unsupported diff header: {rest!r}")
        return rest[:k], b
    # Both unquoted: "a/P b/P" with identical P is the normal case.
    if (len(rest) - 5) % 2 == 0 and len(rest) >= 5:
        n = (len(rest) - 5) // 2
        if rest[:2] == b"a/" and rest[2 + n:5 + n] == b" b/" and rest[2:2 + n] == rest[5 + n:]:
            return rest[:2 + n], rest[3 + n:]
    cands = [m.start() for m in re.finditer(rb" b/", rest)]
    if len(cands) == 1:
        return rest[:cands[0]], rest[cands[0] + 1:]
    raise PatchError(f"ambiguous diff header (renames of paths with spaces are not supported): "
                     f"{rest!r}")
INDEX_RE = re.compile(rb"^index ([0-9a-f]+)\.\.([0-9a-f]+)(?: (\d+))?$")


class PatchError(Exception):
    """The patch file itself is malformed or truncated."""


class Hunk:
    def __init__(self, old_start, old_count, new_start, new_count, line_no):
        self.old_start, self.old_count = old_start, old_count
        self.new_start, self.new_count = new_start, new_count
        self.line_no = line_no
        self.lines = []  # (tag, content, noeol) with tag in " -+"

    @property
    def old_idx(self):
        return self.old_start - 1 if self.old_count else self.old_start

    @property
    def new_idx(self):
        return self.new_start - 1 if self.new_count else self.new_start

    @property
    def old_block(self):
        return [(c, e) for t, c, e in self.lines if t in " -"]

    @property
    def new_block(self):
        return [(c, e) for t, c, e in self.lines if t in " +"]

    @property
    def leading(self):
        n = 0
        for t, _, _ in self.lines:
            if t != " ":
                break
            n += 1
        return n

    @property
    def trailing(self):
        n = 0
        for t, _, _ in reversed(self.lines):
            if t != " ":
                break
            n += 1
        return n


class FilePatch:
    def __init__(self, a_path, b_path, line_no):
        self.a_path, self.b_path, self.line_no = a_path, b_path, line_no
        self.is_new = self.is_deleted = self.binary = False
        self.renamed = self.mode_change = False
        self.old_hash = self.new_hash = None
        self.hunks = []
        self.bin_sections = []  # [(kind, size, decoded bytes)]: forward, then reverse

    @property
    def path(self):
        return self.a_path if self.is_deleted else self.b_path


BIN_HEAD_RE = re.compile(rb"^(literal|delta) (\d+)$")


def decode_binary_section(lines, i, cur):
    """Decode one `literal N` / `delta N` section starting at lines[i].

    Returns (kind, size, data, next_index). Every payload line must carry the byte
    count it announces, the base85 must be valid, the zlib stream must be intact and
    its inflated size must equal N; anything else is a damaged patch.
    """
    m = BIN_HEAD_RE.match(lines[i])
    if not m:
        raise PatchError(f"{cur.path}: line {i + 1}: expected 'literal N' or 'delta N' in the binary patch")
    kind, size = m.group(1).decode(), int(m.group(2))
    start, i = i + 1, i + 1
    raw = bytearray()
    while True:
        if i >= len(lines):
            raise PatchError(f"{cur.path}: binary payload starting at patch line {start} is truncated "
                             "(no terminating blank line)")
        line = lines[i]
        if line == b"":
            break
        c = line[0]
        if 65 <= c <= 90:
            n = c - 64
        elif 97 <= c <= 122:
            n = c - 96 + 26
        else:
            raise PatchError(f"{cur.path}: line {i + 1}: bad length character in the binary payload")
        body = line[1:]
        if len(body) != (n + 3) // 4 * 5:
            raise PatchError(f"{cur.path}: line {i + 1}: binary payload line has {len(body)} characters "
                             f"but announces {n} bytes (corrupt binary patch)")
        try:
            raw += base64.b85decode(body)[:n]
        except ValueError as err:
            raise PatchError(f"{cur.path}: line {i + 1}: invalid base85 in the binary payload: {err}")
        i += 1
    try:
        data = zlib.decompress(bytes(raw))
    except zlib.error as err:
        raise PatchError(f"{cur.path}: binary payload at patch line {start} does not inflate: {err} "
                         "(corrupt binary patch)")
    if len(data) != size:
        raise PatchError(f"{cur.path}: binary payload at patch line {start} inflates to {len(data)} bytes, "
                         f"the header says {size} (corrupt binary patch)")
    return kind, size, data, i + 1


def _is_empty_blob(h):
    return bool(h) and len(h) >= 7 and EMPTY_BLOB.startswith(h)


def empty_file_section(f):
    """True for a hunkless section that adds or deletes an empty file (git writes no hunks)."""
    if f.is_new and not f.is_deleted:
        return _is_empty_blob(f.new_hash) and bool(f.old_hash) and not f.old_hash.strip("0")
    if f.is_deleted and not f.is_new:
        return _is_empty_blob(f.old_hash) and bool(f.new_hash) and not f.new_hash.strip("0")
    return False


def parse_patch(data):
    """Parse a git-style patch (bytes) into FilePatch objects, strictly."""
    lines = data.split(b"\n")
    if lines and lines[-1] == b"":
        lines.pop()
    else:
        raise PatchError("patch does not end with a newline (truncated?)")
    files, cur, i = [], None, 0
    while i < len(lines):
        line = lines[i]
        m = DIFF_RE.match(line)
        if m:
            a, b = split_diff_header(m.group(1))
            if not (a.startswith(b"a/") and b.startswith(b"b/")):
                raise PatchError(f"line {i + 1}: unsupported diff header")
            cur = FilePatch(os.fsdecode(a[2:]), os.fsdecode(b[2:]), i + 1)
            files.append(cur)
            i += 1
            continue
        if cur is None and (line.startswith(b"#") or not line.strip()):
            i += 1   # the generated comment header in front of the first diff
            continue
        if cur is None:
            raise PatchError(f"line {i + 1}: content before the first diff header")
        if line.startswith(b"@@ "):
            m = HUNK_RE.match(line)
            if not m:
                raise PatchError(f"line {i + 1}: malformed hunk header")
            oc = int(m.group(2)) if m.group(2) is not None else 1
            nc = int(m.group(4)) if m.group(4) is not None else 1
            hunk = Hunk(int(m.group(1)), oc, int(m.group(3)), nc, i + 1)
            i += 1
            seen_old = seen_new = 0
            while seen_old < oc or seen_new < nc:
                if i >= len(lines):
                    raise PatchError(
                        f"{cur.path}: hunk at patch line {hunk.line_no} is truncated "
                        f"(wanted {oc}/{nc} old/new lines, got {seen_old}/{seen_new})")
                body = lines[i]
                tag = body[:1]
                if tag == b"\\":
                    raise PatchError(f"{cur.path}: line {i + 1}: stray no-newline marker")
                if tag not in (b" ", b"-", b"+"):
                    raise PatchError(
                        f"{cur.path}: hunk at patch line {hunk.line_no} is truncated or "
                        f"has a bad line at patch line {i + 1} "
                        f"(wanted {oc}/{nc} old/new lines, got {seen_old}/{seen_new})")
                t = tag.decode()
                if t in " -":
                    seen_old += 1
                if t in " +":
                    seen_new += 1
                if seen_old > oc or seen_new > nc:
                    raise PatchError(f"{cur.path}: hunk at patch line {hunk.line_no} "
                                     "has more lines than its header says")
                i += 1
                noeol = False
                if i < len(lines) and lines[i].startswith(b"\\ "):
                    noeol = True
                    i += 1
                hunk.lines.append((t, body[1:], noeol))
            if i < len(lines) and lines[i].startswith(b"\\ "):
                raise PatchError(f"{cur.path}: line {i + 1}: stray no-newline marker")
            cur.hunks.append(hunk)
            continue
        if cur.hunks:
            raise PatchError(f"{cur.path}: line {i + 1}: unexpected text after a hunk")
        if line.startswith(b"new file mode"):
            cur.is_new = True
        elif line.startswith(b"deleted file mode"):
            cur.is_deleted = True
        elif line.startswith((b"old mode", b"new mode")):
            cur.mode_change = True
        elif line.startswith((b"rename ", b"copy ", b"similarity ", b"dissimilarity ")):
            cur.renamed = True
        elif line.startswith(b"index "):
            m = INDEX_RE.match(line)
            if not m:
                raise PatchError(f"line {i + 1}: malformed index line")
            cur.old_hash, cur.new_hash = m.group(1).decode(), m.group(2).decode()
        elif line.startswith(b"Binary files"):
            cur.binary = True
        elif line == b"GIT binary patch":
            cur.binary = True
            i += 1
            while i < len(lines) and BIN_HEAD_RE.match(lines[i]) and len(cur.bin_sections) < 2:
                kind, size, data, i = decode_binary_section(lines, i, cur)
                cur.bin_sections.append((kind, size, data))
            if not cur.bin_sections:
                raise PatchError(f"{cur.path}: line {i + 1}: 'GIT binary patch' without a payload")
            continue
        elif line.startswith((b"--- ", b"+++ ")):
            pass
        else:
            raise PatchError(f"{cur.path}: line {i + 1}: unrecognised header line")
        i += 1
    if not files:
        raise PatchError("patch contains no files")
    for f in files:
        if f.binary or f.hunks or empty_file_section(f):
            continue
        # A section without hunks changes nothing but metadata: a pure rename
        # or a pure mode change, whose index line (when git writes one) names
        # the same blob on both sides. Different hashes mean the content edit
        # was cut away, whatever else the section says.
        if f.old_hash and f.new_hash and not (f.old_hash.startswith(f.new_hash) or f.new_hash.startswith(f.old_hash)):
            raise PatchError(f"{f.path}: section has no hunks but its index line says the content changes "
                             f"({f.old_hash}..{f.new_hash}); hunks were dropped (truncated?)")
        if not (f.renamed or f.mode_change):
            raise PatchError(f"{f.path}: diff header has no hunks (truncated?)")
    return files


def split_lines(data):
    """Return [(content, has_eol)] for a file's bytes."""
    if not data:
        return []
    parts = data.split(b"\n")
    if parts[-1] == b"":
        parts.pop()
        return [(p, True) for p in parts]
    return [(p, True) for p in parts[:-1]] + [(parts[-1], False)]


def blob_hash(data):
    return hashlib.sha1(b"blob %d\0" % len(data) + data).hexdigest()


def read_source(source_dir, rel):
    path = os.path.join(source_dir, rel)
    if not os.path.isfile(path) or os.path.islink(path):
        return None
    with open(path, "rb") as fh:
        return fh.read()


def block_matches(src, pos, block):
    if pos < 0 or pos + len(block) > len(src):
        return False
    for k, (content, noeol) in enumerate(block):
        s_content, s_eol = src[pos + k]
        if s_content != content:
            return False
        # A hunk line followed by "\ No newline" must be the file's unterminated last line,
        # and an unterminated last line must be marked as such.
        if s_eol == noeol:
            return False
    return True


def boundary_ok(h, pos, src_len):
    """git apply's rule: edge hunks must match at the edge."""
    if (h.old_start == 0 or h.old_start == 1) and pos != 0:
        return False
    if h.trailing == 0 and pos + len(h.old_block) != src_len:
        return False
    return True


def render(lines):
    out = []
    for content, eol in lines:
        out.append(content + (b"\n" if eol else b""))
    return b"".join(out)



def trimmed(h, context):
    """The hunk's old lines with at most `context` context lines kept at each end.

    Returns (block, front, back): front and back are the context lines dropped.
    """
    front = max(0, h.leading - context)
    back = max(0, h.trailing - context)
    lines = h.lines[front:len(h.lines) - back]
    return [(c, e) for t, c, e in lines if t in " -"], front, back


def place_hunks(fp, src, context):
    """Classify each hunk of a file as exact, shifted or failed against src lines.

    context=3 is what git apply demands of a patch made with -U3. context=1
    mimics `git apply -C1`, which tolerates changes in the outer context lines.
    """
    index = collections.defaultdict(list)
    for n, (content, _) in enumerate(src):
        index[content].append(n)
    results, drift = [], 0
    for h in fp.hunks:
        old, front, back = trimmed(h, context)
        want = h.old_idx + front
        if not old:
            results.append(("exact", 0) if want <= len(src) else ("failed", 0))
            continue
        cands = []
        for p in index.get(old[0][0], []):
            if not block_matches(src, p, old):
                continue
            if h.old_start <= 1 and p != front:
                continue
            if h.trailing == 0 and p + len(old) != len(src):
                continue
            cands.append(p)
        if not cands:
            results.append(("failed", 0))
            continue
        best = min(cands, key=lambda p: abs(p - (want + drift)))
        shift = best - want
        results.append(("exact" if shift == 0 else "shifted", shift))
        drift = shift
    return results




def load_layout_module():
    spec = importlib.util.spec_from_file_location("source_layout", os.path.join(HERE, "source-layout.py"))
    module = importlib.util.module_from_spec(spec)
    sys.modules["source_layout"] = module
    spec.loader.exec_module(module)
    return module


# ---------------------------------------------------------------- trial


def layout_files(sl, layout):
    """[(patch name, description, [FilePatch])] in series order, plus the branding rules."""
    conf = layout.conf()
    described = {e["name"]: e["description"] for e in conf["patches"]}
    out = []
    for name in layout.series():
        with open(os.path.join(layout.patches_dir, name), "rb") as fh:
            out.append((name, described.get(name, ""), parse_patch(fh.read())))
    return out, layout.rules()


def trial_branding(sl, rules, source_dir):
    """Run every rule against the new source. Returns (branded contents, rule rows, failed rows)."""
    branded, rows = {}, []
    for entry in rules:
        path = entry["path"]
        data = read_source(source_dir, path)
        if data is None:
            for rule in entry["rules"]:
                rows.append({"path": path, "rule": rule["id"], "expected": rule["count"], "found": 0,
                             "state": "file missing", "lines": []})
            continue
        try:
            lines = data.decode("utf-8").split("\n")
        except UnicodeDecodeError:
            for rule in entry["rules"]:
                rows.append({"path": path, "rule": rule["id"], "expected": rule["count"], "found": 0,
                             "state": "not UTF-8", "lines": []})
            continue
        for rule in entry["rules"]:
            total, hits = sl.run_rule(lines, rule)
            state = "ok" if total == rule["count"] else ("string missing" if total == 0 else "count changed")
            rows.append({"path": path, "rule": rule["id"], "expected": rule["count"], "found": total,
                         "state": state, "lines": [[n, t[:140]] for n, t in hits[:8]]})
        branded[path] = "\n".join(lines).encode("utf-8")
    return branded, rows


def trial(layout_root, source_dir):
    sl = load_layout_module()
    layout = sl.Layout(layout_root)
    patches, rules = layout_files(sl, layout)
    branded, brand_rows = trial_branding(sl, rules, source_dir)
    rows, collisions, binary, per_patch = [], [], [], []
    for name, description, files in patches:
        p = {"name": name, "description": description, "edits": 0, "failed": 0, "shifted": 0, "failed_c1": 0,
             "files": 0, "failed_files": 0, "binary_total": 0, "binary_failed": 0, "new_files": 0}
        for fp in files:
            if fp.is_new:
                p["new_files"] += 1
                if os.path.lexists(os.path.join(source_dir, fp.b_path)):
                    collisions.append(fp.b_path)
                continue
            if fp.binary:
                data = read_source(source_dir, fp.a_path)
                if data is None:
                    state = "missing"
                elif fp.old_hash and not blob_hash(data).startswith(fp.old_hash):
                    state = "changed"
                else:
                    state = "unchanged"
                binary.append({"path": fp.a_path, "state": state, "patch": name})
                p["binary_total"] += 1
                p["binary_failed"] += state != "unchanged"
                continue
            if not fp.hunks:
                continue
            data = branded.get(fp.a_path)
            if data is None:
                data = read_source(source_dir, fp.a_path)
            n = len(fp.hunks)
            if data is None:
                row = {"patch": name, "path": fp.a_path, "total": n, "exact": 0, "shifted": 0, "failed": n,
                       "failed_c1": n, "missing": True, "failed_lines": []}
            else:
                src = split_lines(data)
                res = place_hunks(fp, src, 3)
                c = collections.Counter(r for r, _ in res)
                c1 = collections.Counter(r for r, _ in place_hunks(fp, src, 1))
                row = {"patch": name, "path": fp.a_path, "total": n, "exact": c["exact"],
                       "shifted": c["shifted"], "failed": c["failed"], "failed_c1": c1["failed"],
                       "missing": False,
                       "failed_lines": [h.old_start for h, (r, _) in zip(fp.hunks, res) if r == "failed"]}
            rows.append(row)
            p["files"] += 1
            p["edits"] += n
            p["failed"] += row["failed"]
            p["shifted"] += row["shifted"]
            p["failed_c1"] += row["failed_c1"]
            p["failed_files"] += bool(row["failed"])
        per_patch.append(p)
    for rel, _, _ in layout.overlay_files():
        if os.path.lexists(os.path.join(source_dir, rel)) and rel not in collisions:
            collisions.append(rel)
    return rows, collisions, binary, per_patch, brand_rows


def cmd_trial(args):
    rows, collisions, binary, per_patch, brand = trial(args.layout, args.source)
    bin_bad = [b for b in binary if b["state"] != "unchanged"]
    brand_bad = [b for b in brand if b["state"] != "ok"]
    total = sum(r["total"] for r in rows)
    failed = sum(r["failed"] for r in rows)
    shifted = sum(r["shifted"] for r in rows)
    failed1 = sum(r["failed_c1"] for r in rows)
    bad_files = [r for r in rows if r["failed"]]
    line = (f"{args.label}: {failed} of {total} edits to existing files no longer apply "
            f"({len(bad_files)} of {len(rows)} files, {sum(1 for p in per_patch if p['failed'])} of "
            f"{len(per_patch)} feature patches); {shifted} apply only at an offset; "
            f"{len(collisions)} of our new files already exist upstream; "
            f"with only 1 line of context (git apply -C1): {failed1} of {total}; "
            f"binary edits whose old blob changed upstream: {len(bin_bad)} of {len(binary)}; "
            f"branding rules that no longer match: {len(brand_bad)} of {len(brand)}")
    print(line)
    md = [f"### {args.label}", "", f"**{failed} of {total}** edits to existing files no longer apply "
          f"({len(bad_files)} of {len(rows)} files). {shifted} more apply only at a shifted line, "
          f"{total - failed - shifted} at their exact line. {len(collisions)} of our new files "
          f"already exist upstream. Counting with only one line of context (`git apply -C1`) "
          f"leaves **{failed1} of {total}** failing; that is the figure comparable to the "
          "plan's trial numbers.", "",
          "| Feature patch | Edits | Failed | Failed (-C1) | Shifted | Files with failures | Binary edits changed |",
          "| --- | --- | --- | --- | --- | --- | --- |"]
    for p in per_patch:
        md.append(f"| `{p['name']}` | {p['edits']} | {p['failed']} | {p['failed_c1']} | {p['shifted']} | "
                  f"{p['failed_files']} of {p['files']} | {p['binary_failed']} of {p['binary_total']} |")
    md.append("")
    if bad_files:
        md += ["| Patch | File | Failed / edits | Failed with -C1 | Note |", "| --- | --- | --- | --- | --- |"]
        for r in sorted(bad_files, key=lambda r: (r["patch"], -r["failed"], r["path"])):
            note = "file missing upstream" if r["missing"] else \
                "old lines at " + ", ".join(str(n) for n in r["failed_lines"][:8])
            md.append(f"| `{r['patch']}` | `{r['path']}` | {r['failed']} / {r['total']} | {r['failed_c1']} | {note} |")
        md.append("")
    md += [f"Binary edits (not counted above; a binary edit applies only if the old blob is unchanged): "
           f"**{len(bin_bad)} of {len(binary)}** no longer apply."
           + "".join(f" `{b['path']}` ({b['state']}, {b['patch']})" for b in bin_bad), ""]
    md += [f"Branding rules (product name, generated from `chromium/branding/rules.json`): "
           f"**{len(brand_bad)} of {len(brand)}** no longer match their expected count.", ""]
    if brand_bad:
        md += ["| File | Rule | Expected | Found | State |", "| --- | --- | --- | --- | --- |"]
        for b in brand_bad:
            md.append(f"| `{b['path']}` | `{b['rule']}` | {b['expected']} | {b['found']} | {b['state']} |")
        md.append("")
    if collisions:
        md += ["Our new files that already exist upstream: " +
               ", ".join(f"`{p}`" for p in collisions[:20]), ""]
    if args.summary:
        with open(args.summary, "a") as fh:
            fh.write("\n".join(md) + "\n")
    if args.json:
        with open(args.json, "w") as fh:
            json.dump({"label": args.label, "edits": total, "failed": failed, "shifted": shifted,
                       "failed_c1": failed1, "files": len(rows), "failed_files": len(bad_files),
                       "new_file_collisions": collisions, "binary": binary,
                       "binary_failed": len(bin_bad), "binary_total": len(binary),
                       "branding_failed": len(brand_bad), "branding_total": len(brand),
                       "branding": brand, "patches": per_patch, "rows": rows}, fh, indent=1)
    return 0


# ---------------------------------------------------------------- misc


def cmd_sparse(args):
    sl = load_layout_module()
    layout = sl.Layout(args.layout)
    patches, rules = layout_files(sl, layout)
    paths = []
    for _, _, files in patches:
        for fp in files:
            paths.extend([fp.a_path, fp.b_path])
    paths.extend(entry["path"] for entry in rules)
    paths.extend(rel for rel, _, _ in layout.overlay_files())
    seen = set()
    for p in paths:
        if p in seen:
            continue
        seen.add(p)
        pat = re.sub(r"([*?\[\]\\])", r"\\\1", p)
        if pat.endswith(" "):  # a trailing space is dropped by gitignore syntax unless escaped
            pat = pat[:-1] + "\\ "
        print("/" + pat)
    return 0


def dash(channel):
    url = ("https://chromiumdash.appspot.com/fetch_releases?"
           f"channel={channel}&platform=Linux&num=1")
    req = urllib.request.Request(url, headers={"User-Agent": "patch-check/1"})
    for attempt in range(3):
        try:
            with urllib.request.urlopen(req, timeout=60) as resp:
                data = json.load(resp)
            break
        except OSError as err:
            if attempt == 2:
                raise SystemExit(f"Chromium Dash request failed: {err}")
            time.sleep(5 * (attempt + 1))
    if not data or not re.fullmatch(r"\d+\.\d+\.\d+\.\d+", data[0].get("version", "")):
        raise SystemExit(f"Chromium Dash returned no usable {channel} release: {data!r:.200}")
    return data[0]["version"]


PLAN_NOTE = (
    "The plan's earlier trial counted about 26 of 360 edits failing for 156, 61 for 159 and 84 "
    "for 160. Those numbers sit close to the `-C1` column above, not the full-context column "
    "(the patch has grown since, so absolute counts are higher): a hunk "
    "carries up to three context lines on each side, and a change in any of them fails the "
    "hunk under `git apply` although the edit itself is intact. Counting with one context "
    "line is the closest to counting edits. Both figures are shown; they are not comparable "
    "to each other or across patch revisions without that in mind.")


def cmd_report(args):
    rows = [json.load(open(f)) for f in args.json]
    print("## Chromium patch trial\n")
    print("| Chromium | Edits to existing files | Fail (git apply, 3 lines of context) | "
          "Fail (`-C1`, comparable to the plan) | Files with failures | Apply only shifted | "
          "Binary edits changed | Branding rules not matching |")
    print("| --- | --- | --- | --- | --- | --- | --- | --- |")
    for r in rows:
        print(f"| {r['label']} | {r['edits']} | {r['failed']} | {r['failed_c1']} | "
              f"{r['failed_files']} of {r['files']} | {r['shifted']} | "
              f"{r.get('binary_failed', 0)} of {r.get('binary_total', 0)} | "
              f"{r.get('branding_failed', 0)} of {r.get('branding_total', 0)} |")
    names = [p["name"] for p in rows[0].get("patches", [])] if rows else []
    if names:
        print("\n### Failed edits per feature patch (`-C1` count in brackets)\n")
        print("| Feature patch | " + " | ".join(r["label"] for r in rows) + " |")
        print("| --- |" + " --- |" * len(rows))
        for name in names:
            cells = []
            for r in rows:
                p = next((q for q in r.get("patches", []) if q["name"] == name), None)
                cells.append("n/a" if p is None else f"{p['failed']} of {p['edits']} ({p['failed_c1']})")
            print(f"| `{name}` | " + " | ".join(cells) + " |")
    print("\n" + PLAN_NOTE + "\n")
    return 0


def cmd_versions(args):
    stable, dev = dash("Stable"), dash("Dev")
    print(json.dumps({"stable": stable, "dev": dev}))
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("sparse"); p.add_argument("layout"); p.set_defaults(fn=cmd_sparse)
    p = sub.add_parser("trial"); p.add_argument("layout"); p.add_argument("source")
    p.add_argument("--label", required=True); p.add_argument("--summary"); p.add_argument("--json")
    p.set_defaults(fn=cmd_trial)
    p = sub.add_parser("report"); p.add_argument("json", nargs="+"); p.set_defaults(fn=cmd_report)
    p = sub.add_parser("versions"); p.set_defaults(fn=cmd_versions)
    args = ap.parse_args(argv)
    try:
        return args.fn(args)
    except PatchError as err:
        print(f"ERROR: a patch is malformed: {err}", file=sys.stderr)
        return 2
    except Exception as err:
        if type(err).__name__ == "LayoutError":
            print(f"ERROR: {err}", file=sys.stderr)
            return 2
        raise


if __name__ == "__main__":
    sys.exit(main())
