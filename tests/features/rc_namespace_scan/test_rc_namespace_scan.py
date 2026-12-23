#!/usr/bin/env python3
"""ANTS-3848 — see spec.md."""
import os
import subprocess
import sys
import tempfile

TOOL = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                    "..", "..", "..", "tools", "rc-namespace-scan.py")

# Line numbers matter: the expected extents below count them.
SOURCE = """\
using namespace alpha;
namespace beta = alpha::gamma;
void first() {
}
namespace {
int a = 1;
}
namespace outer {
namespace inner {
const char *s = "}";
char c = '}';
// }
/* } */
}
}
void last() {}
"""

failures = []


def run(*extra):
    with tempfile.TemporaryDirectory(prefix="rc-ns-") as tmp:
        path = os.path.join(tmp, "s.cpp")
        with open(path, "w", encoding="utf-8") as f:
            f.write(SOURCE)
        return subprocess.run([sys.executable, TOOL, path, *extra],
                              capture_output=True, text=True, timeout=30)


def blocks(out):
    """[(open, close, name)] from the tool's listing."""
    found = []
    for line in out.splitlines():
        parts = line.split()
        if len(parts) > 2 and parts[1] == "..":
            found.append((int(parts[0]), int(parts[2]), parts[-1]))
    return found


def check(label, got, want):
    if got != want:
        failures.append(f"{label}: expected {want!r}, got {got!r}")


r = run("--ns", "anon,outer,inner,beta,alpha")
check("INV-1/2/3 blocks", blocks(r.stdout), [(5, 7, "anon"), (8, 15, "outer"), (9, 14, "inner")])
check("INV-4 no seams", r.returncode, 0)

check("INV-4 open seam", run("--seams", "16").returncode, 0)
check("INV-4 seam inside", run("--seams", "6").returncode, 1)

# Line 11 is inside `outer` and `inner`, outside the anonymous block.
check("INV-5 default selects anon only", run("--seams", "11").returncode, 0)
check("INV-5 named selection", run("--ns", "inner", "--seams", "11").returncode, 1)

r = run("--ns", "absent", "--seams", "11")
check("INV-6 nothing matched", r.returncode, 2)
check("INV-6 no seam called open", "open code" in r.stdout, False)

for f in failures:
    print("FAIL " + f, file=sys.stderr)
print(f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
