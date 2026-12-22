#!/usr/bin/env python3
"""The podman guard runs ci.yml's own job steps. See spec.md beside this."""
import os
import re
import subprocess
import sys

try:
    import yaml
except ImportError:
    print("SKIP: PyYAML not installed")
    sys.exit(77)

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
GUARD = os.path.join(ROOT, "tools", "qt62-guard.sh")
GUARDED_JOBS = ("qt62-baseline", "build-test")
failures = []


def check(ok, msg):
    print(("PASS  " if ok else "FAIL  ") + msg)
    if not ok:
        failures.append(msg)


with open(os.path.join(ROOT, ".github", "workflows", "ci.yml")) as f:
    ci = yaml.safe_load(f)

# Code lines only: the header discusses commands it does not run.
with open(GUARD) as f:
    code = "\n".join(l for l in f.read().splitlines()
                     if not l.lstrip().startswith("#"))

# INV-1 — no configure or build line of the guard's own. An `echo` line is a
# message that may name the command, not a run of it.
# Continuation lines are joined first, so a flag counts wherever it sits among
# a command's arguments.
commands = "\n".join(l for l in code.replace("\\\n", " ").splitlines()
                     if not l.lstrip().startswith("echo "))
own = [c for c in re.findall(r"\bcmake\b[^\n;&|]*", commands)
       if re.search(r"(?<!\S)(?:-S|-B|--build)", c)]
check(not own, f"INV-1 the guard runs no cmake of its own (found {own})")

# INV-2 — one container run, and it runs the job through ci_workflow.py.
runs = [m.start() for m in re.finditer(r"\bpodman run\b", code)]
check(len(runs) == 1, f"INV-2 the guard has one podman run (found {len(runs)})")
if runs:
    block = code[runs[0]:code.find("&\n", runs[0])]
    check('tools/ci_workflow.py run "$job"' in block,
          "INV-2 that run executes tools/ci_workflow.py run \"$job\"")

# INV-3 — --print mounts the build volume at the job's own Configure -B dir.
for job in GUARDED_JOBS:
    steps = [s for s in ci["jobs"][job]["steps"]
             if s.get("name", "").startswith("Configure")]
    check(len(steps) == 1, f"{job} has one Configure step")
    if len(steps) != 1:
        continue
    want = re.search(r"-B\s+(\S+)", steps[0]["run"])
    check(want is not None, f"{job}'s Configure step names a -B directory")
    out = subprocess.run(["bash", GUARD, "--job", job, "--print"], cwd=ROOT,
                         capture_output=True, text=True)
    got = re.search(r"^volume: .*\(at /src/(\S+)\)$", out.stdout, re.M)
    check(out.returncode == 0 and got is not None,
          f"INV-3 {job}: --print names the volume's mount (rc {out.returncode}, "
          f"stderr {out.stderr.strip()!r})")
    if want and got:
        check(got.group(1) == want.group(1),
              f"INV-3 {job}: mounted at /src/{got.group(1)}, ci.yml builds in "
              f"{want.group(1)}")

# INV-4 (ANTS-7451, ANTS-7997) — the ccache restore, save and prune recipe has
# one copy, the local action .github/actions/ci-cache. Every job that keeps a
# cache calls it for restore and for save, and none carries the recipe itself.
CACHE_JOBS = ("build-test", "build-asan", "qt62-baseline", "cppcheck")
for job in CACHE_JOBS:
    steps = ci["jobs"][job]["steps"]
    calls = [s.get("with", {}).get("mode") for s in steps
             if s.get("uses") == "./.github/actions/ci-cache"]
    check(sorted(calls) == ["restore", "save"],
          f"INV-4 {job} calls the cache action once to restore and once to save (got {calls})")
    inline = [s.get("name") for s in steps
              if str(s.get("uses", "")).startswith("actions/cache")
              or "ci-prune-caches.sh" in str(s.get("run", ""))]
    check(not inline, f"INV-4 {job} has no cache step of its own (found {inline})")

# INV-5 (ANTS-7451) — the five files a release carries are listed in four
# places. Each must hold the same five, after the version spellings are unified.
APP = "@APP@"
WANTED = {APP, APP + ".zsync", APP + ".manifest", APP + ".manifest.sig", "@ALIAS@"}


def release_names(text, pattern):
    m = re.search(pattern, text, re.S)
    if not m:
        return None
    names = set()
    for raw in re.findall(r'"([^"]+)"', m.group(1)):
        raw = raw.replace("Ants_Terminal-${VER}-x86_64.AppImage", APP)
        raw = raw.replace("Ants_Terminal-${ver}-x86_64.AppImage", APP)
        raw = raw.replace("${OUTPUT}", APP)
        raw = raw.replace("Ants_Terminal-x86_64.AppImage", "@ALIAS@")
        names.add(raw.replace("${ALIAS}", "@ALIAS@"))
    return names


def read(*parts):
    with open(os.path.join(ROOT, *parts)) as f:
        return f.read()


release_yml = read(".github", "workflows", "release.yml")
sites = {
    "release.yml UPLOADS": (release_yml, r"UPLOADS=\((.*?)\)\n"),
    "release.yml WANT": (release_yml, r"WANT=\((.*?)\)\n"),
    "release-audit.yml": (read(".github", "workflows", "release-audit.yml"),
                          r"for want in(.*?); do"),
    "packaging/release.sh": (read("packaging", "release.sh"), r"for want in(.*?); do"),
}
for site, (text, pattern) in sites.items():
    got = release_names(text, pattern)
    check(got == WANTED, f"INV-5 {site} lists the five release files (got {got})")

sys.exit(1 if failures else 0)
