#!/usr/bin/env python3
"""tools/qt62-guard.sh run against a stub podman. See spec.md, INV-6 and INV-7."""
import contextlib
import fcntl
import os
import shutil
import subprocess
import sys
import tempfile
import time

try:
    import yaml  # noqa: F401 — the guard's ci_workflow.py needs it
except ImportError:
    print("SKIP: PyYAML not installed")
    sys.exit(77)
if not shutil.which("flock"):
    print("SKIP: flock not installed")
    sys.exit(77)

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
GUARD = os.path.join(ROOT, "tools", "qt62-guard.sh")
failures = []

# The stub answers "cached and idle" to every query, logs each `run`, and ends
# a run with STUB_RUN_RC once the file STUB_RUN_WAIT names is gone.
STUB = """#!/usr/bin/env bash
case "$1 $2" in
    "container inspect") echo false; exit 0 ;;
esac
if [[ "$1 $2" == "volume exists" && -n "${STUB_NO_VOLUME:-}" ]]; then exit 1; fi
if [[ "$1" == "run" ]]; then
    echo run >> "$STUB_LOG"
    printf '%s\\n' "$@" > "$STUB_LOG.args"
    while [[ -n "${STUB_RUN_WAIT:-}" && -e "$STUB_RUN_WAIT" ]]; do sleep 0.05; done
    exit "${STUB_RUN_RC:-0}"
fi
exit 0
"""


def check(ok, msg):
    print(("PASS  " if ok else "FAIL  ") + msg)
    if not ok:
        failures.append(msg)


class Bench:
    """One temp home for the stub, the marker directory and the logs."""

    def __init__(self, tmp):
        self.tmp = tmp
        os.mkdir(os.path.join(tmp, "bin"))
        stub = os.path.join(tmp, "bin", "podman")
        with open(stub, "w") as f:
            f.write(STUB)
        os.chmod(stub, 0o755)
        self.state = os.path.join(tmp, "cache", "ants-terminal", "qt62-guard")

    def env(self, name, rc=0, wait=None):
        e = dict(os.environ)
        e["PATH"] = os.path.join(self.tmp, "bin") + os.pathsep + e["PATH"]
        e["XDG_CACHE_HOME"] = os.path.join(self.tmp, "cache")
        # Keep the compile cache directory the guard creates out of the checkout.
        e["GIT_CONFIG_COUNT"] = "1"
        e["GIT_CONFIG_KEY_0"] = "ants.qt62CcacheDir"
        e["GIT_CONFIG_VALUE_0"] = os.path.join(self.tmp, "ccache")
        e["STUB_LOG"] = os.path.join(self.tmp, name + ".log")
        e["STUB_RUN_RC"] = str(rc)
        if wait:
            e["STUB_RUN_WAIT"] = wait
        return e

    def runs(self, name):
        path = os.path.join(self.tmp, name + ".log")
        return open(path).read().count("run") if os.path.exists(path) else 0

    def markers(self):
        if not os.path.isdir(self.state):
            return []
        return [n for n in os.listdir(self.state) if n.endswith(".interrupted")]


def guard(env):
    return subprocess.run([GUARD], env=env, capture_output=True, text=True, timeout=120)


# INV-7 — the marker goes when the job finished, and stays when it was killed.
for rc, kept, what in ((0, False, "a pass"), (1, False, "a job failure"),
                       (137, True, "an OOM kill"), (125, True, "podman's own failure")):
    with tempfile.TemporaryDirectory() as tmp:
        b = Bench(tmp)
        r = guard(b.env("a", rc=rc))
        check(b.runs("a") == 1, f"INV-7 the stub container ran for {what}")
        check((r.returncode == 0) == (rc == 0),
              f"INV-7 exit {r.returncode} after {what} (container exit {rc})")
        check(bool(b.markers()) == kept,
              f"INV-7 after {what} the marker is {'kept' if kept else 'removed'}"
              f" (found {b.markers()})")
        if kept:
            check("FAILED to build" not in r.stderr,
                  f"INV-7 {what} is not reported as a compile failure")
            check(r.returncode == 4,
                  f"INV-8 {what} exits 4, not a compile failure's 1 (got {r.returncode})")

# INV-6 — a second run, started while the first holds the tree and before any
# container is visible, runs nothing and leaves the first run's marker.
with tempfile.TemporaryDirectory() as tmp:
    b = Bench(tmp)
    gate = os.path.join(tmp, "gate")
    open(gate, "w").close()
    first = subprocess.Popen([GUARD], env=b.env("a", wait=gate),
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    deadline = time.time() + 60
    while b.runs("a") == 0 and time.time() < deadline:
        time.sleep(0.05)
    check(b.runs("a") == 1, "INV-6 the first run reached its container")
    second = guard(b.env("b", rc=125))
    check(b.runs("b") == 0, f"INV-6 the second run started no container (ran {b.runs('b')})")
    check(second.returncode == 1, f"INV-6 the second run exits 1 (got {second.returncode})")
    check("still running" in second.stdout + second.stderr,
          "INV-6 the second run says the first is still running")
    check(bool(b.markers()), "INV-6 the first run's marker survives the second run")
    skipped, declared = os.path.join(tmp, "skipped"), ""
    warm = subprocess.run([GUARD, "--warm-only"],
                          env=dict(b.env("c"), ANTS_GATE_SKIPPED=skipped),
                          capture_output=True, text=True, timeout=120)
    with contextlib.suppress(FileNotFoundError), open(skipped) as f:
        declared = f.read()
    check("guard" in declared,
          "INV-10 a skipped --warm-only run is declared to the gate")
    check(warm.returncode == 3 and b.runs("c") == 0,
          f"INV-6 --warm-only skips with exit 3 (got {warm.returncode}, ran {b.runs('c')})")
    os.remove(gate)
    out, err = first.communicate(timeout=60)
    check(first.returncode == 0, f"INV-6 the first run then passes (got {first.returncode})")
    check(not b.markers(), "INV-6 the first run removes its own marker")

# INV-12 (ANTS-8091) — a tree whose first run failed is not warm; a pass makes it so.
with tempfile.TemporaryDirectory() as tmp:
    b = Bench(tmp)

    def warm_check():
        return subprocess.run([GUARD, "--check-warm"], env=b.env("w"), capture_output=True,
                              text=True, timeout=120).returncode

    guard(dict(b.env("a", rc=1), STUB_NO_VOLUME="1"))
    check(warm_check() == 3, "INV-12 a failed first run leaves the tree not warm")
    guard(b.env("b", rc=0))
    check(warm_check() == 0, "INV-12 the first pass makes it warm")
    guard(b.env("c", rc=1))
    check(warm_check() == 0, "INV-12 a later failure leaves it warm")

# INV-13 (ANTS-8091) — in a linked worktree the container gets the git folder.
with tempfile.TemporaryDirectory() as tmp:
    b = Bench(tmp)
    main, linked = os.path.join(tmp, "main"), os.path.join(tmp, "linked")
    for name in ("tools", ".github"):
        shutil.copytree(os.path.join(ROOT, name), os.path.join(main, name))
    env = b.env("a")
    for k in ("GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE"):
        env.pop(k, None)
    for cmd in (["init", "-q"], ["add", "-A"],
                ["-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "x"],
                ["worktree", "add", "-q", linked]):
        subprocess.run(["git", "-C", main, *cmd], env=env, check=True, capture_output=True)
    for tree, name, want in ((main, "a", False), (linked, "b", True)):
        env["STUB_LOG"] = os.path.join(tmp, name + ".log")
        subprocess.run([os.path.join(tree, "tools", "qt62-guard.sh")], env=env,
                       capture_output=True, text=True, timeout=120)
        with open(env["STUB_LOG"] + ".args") as f:
            args = f.read().splitlines()
        git = os.path.join(os.path.realpath(main), ".git")
        check((f"{git}:{git}:ro" in args) == want,
              f"INV-13 {'a linked worktree mounts' if want else 'a plain checkout needs no'}"
              " git folder")

# INV-11 (ANTS-8088) — each checkout has a build volume of its own.
with tempfile.TemporaryDirectory() as tmp:
    volumes = []
    for name in ("one", "two"):
        tree = os.path.join(tmp, name)
        shutil.copytree(os.path.join(ROOT, "tools"), os.path.join(tree, "tools"))
        shutil.copytree(os.path.join(ROOT, ".github"), os.path.join(tree, ".github"))
        r = subprocess.run([os.path.join(tree, "tools", "qt62-guard.sh"), "--print"],
                           capture_output=True, text=True, timeout=120)
        volumes += [line.split()[1] for line in r.stdout.splitlines()
                    if line.startswith("volume:")]
    check(len(volumes) == 2 and volumes[0] != volumes[1],
          f"INV-11 two checkouts name two build volumes (got {volumes})")

# INV-14 (ANTS-8094) — --clean drops a volume's markers only once it is gone,
# and leaves a volume whose lock a run holds. The stub's volumes are files.
CLEAN_STUB = """#!/usr/bin/env bash
case "$1 $2" in
    "volume ls") ls "$STUB_VOLUMES" ;;
    "volume exists") [[ -e "$STUB_VOLUMES/$3" ]] ;;
    "volume rm") [[ "$4" != *stuck* ]] && rm "$STUB_VOLUMES/$4" ;;
esac
"""
with tempfile.TemporaryDirectory() as tmp:
    b = Bench(tmp)
    with open(os.path.join(tmp, "bin", "podman"), "w") as f:
        f.write(CLEAN_STUB)
    vols = os.path.join(tmp, "vols")
    os.mkdir(vols)
    os.makedirs(b.state)
    names = {k: f"ants-qt62-build-{k}" for k in ("free", "stuck", "held", "gone")}
    for k, v in names.items():
        if k != "gone":
            open(os.path.join(vols, v), "w").close()
        open(os.path.join(b.state, v + ".interrupted"), "w").close()
    env = dict(b.env("clean"), STUB_VOLUMES=vols)
    held = os.path.join(b.state, names["held"] + ".lock")
    with open(held, "w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        r = subprocess.run([GUARD, "--clean"], env=env, capture_output=True, text=True, timeout=120)
    left = sorted(os.listdir(vols))
    marks = sorted(n.removesuffix(".interrupted") for n in b.markers())
    want = sorted([names["stuck"], names["held"]])
    check(left == want, f"INV-14 only the free volume goes (left: {left})")
    check(marks == want, f"INV-14 a volume still there keeps its marker (left: {marks})")
    check(r.returncode == 4, f"INV-14 an incomplete clean exits 4 (got {r.returncode})")

if failures:
    print(f"\n{len(failures)} failure(s)")
    sys.exit(1)
print("\nall checks passed")
