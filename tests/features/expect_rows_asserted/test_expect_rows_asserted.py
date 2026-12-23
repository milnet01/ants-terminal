#!/usr/bin/env python3
"""ANTS-6377 — see spec.md."""
import os
import pathlib
import re
import sys
import tempfile

ASSERTS = re.compile(r"expect_failures|expect_finish|expect_scope_")
CALL = re.compile(r"\bexpect\s*\(")
# Literals are matched so that a // inside one is not read as a comment.
TOKEN = re.compile(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])+\'|//[^\n]*|/\*.*?\*/', re.S)


def advisory(root):
    """(files that call expect(), those of them that never read the count)."""
    calling, bad = 0, []
    for path in sorted(pathlib.Path(root).rglob("*.cpp")):
        src = path.read_text(encoding="utf-8", errors="replace")
        if "_support/expect.h" not in src:
            continue
        code = TOKEN.sub(lambda m: " " if m.group().startswith("/") else m.group(), src)
        if not CALL.search(code):
            continue
        calling += 1
        if not ASSERTS.search(code):
            bad.append(str(path))
    return calling, bad


def main():
    failures = []
    with tempfile.TemporaryDirectory(prefix="expect-rows-") as tmp:
        head = '#include "../../_support/expect.h"\n'
        files = {
            "silent.cpp": head + 'void f() { expect(false, "http://x"); }  // expect_finish\n',
            "asserted.cpp": head + 'int f() { expect(false, "a"); return expect_finish(); }\n',
        }
        for name, body in files.items():
            pathlib.Path(tmp, name).write_text(body, encoding="utf-8")
        calling, bad = advisory(tmp)
        if (calling, [os.path.basename(p) for p in bad]) != (2, ["silent.cpp"]):
            failures.append(f"INV-2: expected 2 callers and silent.cpp, got {calling}, {bad}")

    features = pathlib.Path(__file__).resolve().parent.parent
    calling, bad = advisory(features)
    if calling == 0:
        failures.append(f"INV-1: no file under {features} calls expect(); the scan is blind")
    failures += [f"INV-1: {p} calls expect() and never reads the failure count" for p in bad]

    for f in failures:
        print("FAIL " + f, file=sys.stderr)
    print(f"{calling} file(s) checked, {len(failures)} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
