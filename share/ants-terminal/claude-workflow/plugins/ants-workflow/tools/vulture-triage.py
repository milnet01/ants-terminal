#!/usr/bin/env python3
"""Sort vulture's hits into three piles, so real dead code is not filed
as one decorator class (CFG-0979).

vulture cannot see a call made through a decorator (a Flask route, a
pytest fixture, a signal handler), so on framework code most hits are
false. Filing them all as one class hides the real dead items among them.
This script sorts each hit with two tests:

  REGISTERED  the hit is a function or class with a decorator that can
              register it (any decorator but the plain wrappers listed in
              PLAIN). vulture reports a decorated definition at its def
              line or, in some versions, its first decorator line; both
              are matched. Also a module variable pytest reads
              (PYTEST_NAMES) in conftest.py or a test file.
              Likely false.
  DEAD        the name occurs once as a whole word in every tracked text
              file of the tree: its own definition and nothing else, not
              even a string. Likely real dead code; confirm each.
  ELSEWHERE   the name occurs more than once. It may be used, by call,
              string or attribute; or it may share a name. Read by hand.

A hit with no name (unreachable code, a redundant condition) and a hit
whose name is not on its reported line (the file changed since the run)
are listed as OTHER and STALE.

Usage: vulture-triage.py [--root DIR] [--json] [VULTURE_OUTPUT]
Reads vulture's text output from the file, or standard input; the file
itself is left out of the count. Paths in it
are taken relative to --root (default: the current directory), which
should be where vulture ran. The tree is every tracked or untracked,
not ignored, file of the git checkout holding --root, or every file under
--root outside .git, .venv, venv and node_modules when it is not a git
checkout. Every named row carries its word count, so a REGISTERED row with
count 1 under a home-made wrapper can be read as a likely dead item.

Exit 0 when the output was read, 2 when no line of it was a vulture hit
or --root is not a directory.
"""
import argparse
import ast
import collections
import json
import os
import re
import subprocess
import sys

HIT = re.compile(r"^(?P<path>.+?):(?P<line>\d+): (?P<msg>.+?)(?: \((?P<conf>\d+)% confidence(?:, \d+ lines?)?\))?$")
NAMED = re.compile(r"^unused (?P<kind>\w+) '(?P<name>[^']+)'$")
WORD = re.compile(r"\w+")
# Decorators that wrap a definition without registering it anywhere, so a
# definition carrying only these is as dead as an undecorated one.
PLAIN = {
    "staticmethod", "classmethod", "property", "cached_property", "cache",
    "lru_cache", "wraps", "abstractmethod", "overload",
    "dataclass", "total_ordering", "final", "contextmanager",
    "asynccontextmanager", "singledispatch",
}
# Module-level names pytest reads by name, never by a reference in code.
PYTEST_NAMES = {"pytestmark", "pytest_plugins", "collect_ignore", "collect_ignore_glob"}
SKIP_DIRS = {".git", ".venv", "venv", "node_modules", "__pycache__"}


def tree_files(root):
    try:
        top = subprocess.run(["git", "-C", root, "rev-parse", "--show-toplevel"],
                             capture_output=True, check=True).stdout.decode().strip()
        out = subprocess.run(["git", "-C", top, "ls-files", "-z", "-co", "--exclude-standard"],
                             capture_output=True, check=True).stdout
        return [os.path.join(top, p) for p in out.decode("utf-8", "surrogateescape").split("\0") if p]
    except (OSError, subprocess.CalledProcessError):
        found = []
        for d, dirs, files in os.walk(root):
            dirs[:] = [x for x in dirs if x not in SKIP_DIRS]
            found.extend(os.path.join(d, f) for f in files)
        return found


def word_counts(files):
    counts = collections.Counter()
    for f in files:
        try:
            with open(f, "rb") as fh:
                data = fh.read()
        except OSError:
            continue
        if b"\0" in data[:8192]:
            continue  # binary
        counts.update(WORD.findall(data.decode("utf-8", "replace")))
    return counts


def decorator_name(dec):
    node = dec.func if isinstance(dec, ast.Call) else dec
    while isinstance(node, ast.Attribute):
        if node.attr in ("setter", "getter", "deleter"):
            return "property"
        return node.attr
    return node.id if isinstance(node, ast.Name) else ""


class Defs:
    """Decorated definitions per file, keyed by every line vulture may report."""

    def __init__(self, root):
        self.root = root
        self.cache = {}

    def at(self, path, line):
        if path not in self.cache:
            table = {}
            try:
                with open(os.path.join(self.root, path), encoding="utf-8", errors="replace") as fh:
                    tree = ast.parse(fh.read())
            except (OSError, SyntaxError, ValueError):
                tree = None
            for node in ast.walk(tree) if tree else ():
                if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)) and node.decorator_list:
                    lines = {node.lineno} | {d.lineno for d in node.decorator_list}
                    for n in lines:
                        table[n] = node
            self.cache[path] = table
        return self.cache[path].get(line)


_LINES = {}


def source_line(root, path, line):
    cache = _LINES
    if path not in cache:
        try:
            with open(os.path.join(root, path), encoding="utf-8", errors="replace") as fh:
                cache[path] = fh.read().splitlines()
        except OSError:
            cache[path] = []
    lines = cache[path]
    return lines[line - 1] if 0 < line <= len(lines) else ""


def triage(text, root, skip=None):
    hits = []
    for raw in text.splitlines():
        m = HIT.match(raw.strip())
        if m:
            hits.append((raw.strip(), m))
    if not hits:
        return None
    skip = os.path.realpath(skip) if skip else None
    counts = word_counts(f for f in tree_files(root) if os.path.realpath(f) != skip)
    defs = Defs(root)
    piles = {k: [] for k in ("REGISTERED", "DEAD", "ELSEWHERE", "STALE", "OTHER")}
    for raw, m in hits:
        path, line = m["path"], int(m["line"])
        named = NAMED.match(m["msg"])
        row = {"hit": raw}
        if named:
            row["count"] = counts[named["name"].split(".")[-1]]
        if not named:
            piles["OTHER"].append(row)
            continue
        name = named["name"].split(".")[-1]
        base = os.path.basename(path)
        if (name in PYTEST_NAMES and named["kind"] == "variable"
                and (base == "conftest.py" or base.startswith("test_") or base.endswith("_test.py"))):
            row["read_by"] = "pytest"
            piles["REGISTERED"].append(row)
            continue
        node = defs.at(path, line)
        if node is not None and node.name == name:
            decs = sorted({decorator_name(d) for d in node.decorator_list})
            row["decorators"] = decs
            if any(d not in PLAIN for d in decs):
                piles["REGISTERED"].append(row)
                continue
        if node is None and not re.search(rf"\b{re.escape(name)}\b", source_line(root, path, line)):
            piles["STALE"].append(row)
            continue
        piles["DEAD" if counts[name] <= 1 else "ELSEWHERE"].append(row)
    return piles


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--root", default=".")
    ap.add_argument("--json", action="store_true")
    ap.add_argument("output", nargs="?")
    a = ap.parse_args()
    if not os.path.isdir(a.root):
        print(f"vulture-triage: --root {a.root} is not a directory", file=sys.stderr)
        return 2
    if a.output:
        with open(a.output, encoding="utf-8", errors="replace") as fh:
            text = fh.read()
    else:
        text = sys.stdin.read()
    piles = triage(text, a.root, a.output)
    if piles is None:
        print("vulture-triage: no vulture hit in the input", file=sys.stderr)
        return 2
    if a.json:
        print(json.dumps(piles, indent=1))
        return 0
    for pile in ("DEAD", "ELSEWHERE", "REGISTERED", "STALE", "OTHER"):
        print(f"{pile} {len(piles[pile])}")
    for pile in ("DEAD", "STALE", "OTHER"):
        for row in piles[pile]:
            print(f"  {pile}: {row['hit']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
