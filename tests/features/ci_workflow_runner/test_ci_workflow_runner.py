#!/usr/bin/env python3
"""ANTS-5322 — the local CI run executes ci.yml. See spec.md beside this."""
import os
import re
import shutil
import subprocess
import sys
import tempfile

try:
    import yaml
except ImportError:
    print("SKIP: PyYAML not installed")
    sys.exit(77)

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
RUNNER = os.path.join(ROOT, "tools", "ci_workflow.py")
PARITY = os.path.join(ROOT, "tools", "ci-parity.sh")
HOOK = os.path.join(ROOT, "tools", "local-ci.sh")
HOST_JOBS = ("build-test", "build-asan", "cppcheck")
GITHUB_ONLY = "always() && github.token != ''"
failures = []


def check(ok, msg):
    print(("PASS  " if ok else "FAIL  ") + msg)
    if not ok:
        failures.append(msg)


def runner(*args, workflow=None, extra_env=None):
    env = dict(os.environ)
    env.pop("CI_WORKFLOW_FILE", None)
    # INV-6 — the pre-push hook runs this test with ANTS_PUSH_GATE=1 set; clear
    # it so INV-1 plans ci.yml as GitHub runs it, and set it only on purpose.
    env.pop("ANTS_PUSH_GATE", None)
    # INV-3 asserts the WORKFLOW's CCACHE_* values reach the step. On GitHub
    # ci.yml's job env already puts CCACHE_MAXSIZE into this process, so the
    # caller's are cleared first: the fixture alone decides what the step sees,
    # here and there alike (run 36105166384 failed on exactly that difference).
    for k in [k for k in env if k.startswith("CCACHE_")]:
        del env[k]
    if workflow:
        env["CI_WORKFLOW_FILE"] = workflow
    if extra_env:
        env.update(extra_env)
    p = subprocess.run([sys.executable, RUNNER, *args], env=env,
                       capture_output=True, text=True)
    return p.returncode, p.stdout + p.stderr


with open(os.path.join(ROOT, ".github", "workflows", "ci.yml")) as f:
    ci = yaml.safe_load(f)

# INV-1
for job in HOST_JOBS:
    rc, out = runner("plan", job)
    check(rc == 0, f"INV-1 plan {job} exits 0 (got {rc}: {out[-300:]})")
    planned = [l[4:] for l in out.splitlines() if l.startswith("  | ")]
    # INV-7 — a GitHub-only step is planned as a skip, not a run.
    runs = [s for s in ci["jobs"][job]["steps"] if "run" in s
            and str(s.get("if", "")).strip() != GITHUB_ONLY]
    check(out.count("[run") == len(runs),
          f"INV-1 {job}: {len(runs)} run steps planned")
    body = [l.replace("${{ github.workspace }}", ROOT)
            for s in runs for l in s["run"].rstrip("\n").split("\n")]
    check(planned == body, f"INV-1 {job}: every script line, in order, unchanged")

# INV-2
with open(PARITY) as f:
    code = [l for l in f if not l.lstrip().startswith("#")]
# A command followed by an argument; `cppcheck` alone is also a job id.
copied = re.compile(r"\b(ctest|cppcheck|cmake --build|appstreamcli|"
                    r"desktop-file-validate|groff|shellcheck)\s+[-\w./]")
hits = [l.strip() for l in code if copied.search(l)]
check(not hits, f"INV-2 ci-parity.sh runs no step itself (found: {hits})")
text = "".join(code)
claimed = re.findall(r"^(?:host|container)_jobs=\(([^)]*)\)", text, re.M)
claimed = " ".join(claimed).split()
for job in ci["jobs"]:
    check(job in claimed, f"INV-2 ci.yml job '{job}' is claimed by ci-parity.sh")

# INV-3
FIXTURE = """
env:
  WF_VAR: workflow
jobs:
  j:
    env:
      JOB_VAR: job
      CCACHE_MAXSIZE: 2G
    steps:
      - uses: actions/checkout@0000000000000000000000000000000000000000
      - name: env and cwd
        working-directory: tools
        env:
          STEP_VAR: step
        run: |
          test "$WF_VAR" = workflow
          test "$JOB_VAR" = job && test "$STEP_VAR" = step
          test "$CCACHE_MAXSIZE" = 2G
          test "$(basename "$PWD")" = tools
          test "$CI" = true && test "$LC_ALL" = C.UTF-8
          test -z "${DISPLAY:-}"
          test -z "${ANTS_GATE_SKIPPED:-}"
          timeout 1s sleep 2
          echo MARK-ENV-OK
      - name: fails
        run: exit 3
      - name: skipped after failure
        run: echo MARK-SKIPPED-RAN
      - name: always
        if: always()
        run: echo MARK-ALWAYS-RAN
"""
with tempfile.TemporaryDirectory() as tmp:
    wf = os.path.join(tmp, "ci.yml")
    with open(wf, "w") as f:
        f.write(FIXTURE)
    benv = os.path.join(tmp, "benv.sh")
    with open(benv, "w") as f:
        f.write("exit 7\n")
    # Set for this call only, so no later case inherits them.
    rc, out = runner("run", "j", workflow=wf,
                     extra_env={"DISPLAY": ":99", "BASH_ENV": benv,
                                "ANTS_GATE_SKIPPED": os.path.join(tmp, "skipped")})
    check("MARK-ENV-OK" in out,
          "INV-3 workflow/job/step env incl. CCACHE_, cwd, CI/LC_ALL, "
          "no DISPLAY, no BASH_ENV, no ANTS_GATE_SKIPPED, timeout shim")
    check("MARK-SKIPPED-RAN" not in out, "INV-3 a step after a failure is skipped")
    check("MARK-ALWAYS-RAN" in out, "INV-3 an if: always() step still runs")
    check(rc != 0, "INV-3 a failing step fails the run")

    # INV-4
    ok_steps = "    steps:\n      - run: true\n"
    for label, text in (
            ("unknown action",
             "jobs:\n  j:\n    steps:\n      - uses: someone/new-action@v1\n"),
            ("unknown expression",
             "jobs:\n  j:\n    steps:\n      - run: echo ${{ github.sha }}\n"),
            ("local action that is not there",
             "jobs:\n  j:\n    steps:\n      - uses: ./.github/actions/nope\n"),
            ("input the local action does not declare",
             "jobs:\n  j:\n    steps:\n      - uses: ./.github/actions/ci-cache\n"
             "        with:\n          mode: save\n          path: x\n"
             "          prefix: p\n          extra: 1\n"),
            ("unknown if",
             "jobs:\n  j:\n    steps:\n      - if: success()\n        run: true\n"),
            ("unknown job if",
             "jobs:\n  j:\n    if: github.event_name == 'schedule'\n" + ok_steps),
            ("workflow defaults",
             "defaults:\n  run:\n    shell: sh\njobs:\n  j:\n" + ok_steps),
            ("job strategy (matrix)",
             "jobs:\n  j:\n    strategy:\n      matrix:\n        a: [1]\n" + ok_steps),
            ("job container",
             "jobs:\n  j:\n    container: ubuntu:22.04\n" + ok_steps),
            ("step continue-on-error",
             "jobs:\n  j:\n    steps:\n      - run: true\n        continue-on-error: true\n"),
            ("write to $GITHUB_ENV",
             "jobs:\n  j:\n    steps:\n      - run: echo A=1 >> \"$GITHUB_ENV\"\n"),
            ("write to $GITHUB_PATH",
             "jobs:\n  j:\n    steps:\n      - run: echo /x >> \"$GITHUB_PATH\"\n"),
            ("write to $GITHUB_OUTPUT",
             "jobs:\n  j:\n    steps:\n      - run: echo a=1 >> \"$GITHUB_OUTPUT\"\n"),
            ("unset runner var",
             "jobs:\n  j:\n    steps:\n      - run: echo ${RUNNER_TEMP}\n")):
        with open(wf, "w") as f:
            f.write(text)
        rc, out = runner("plan", "j", workflow=wf)
        check(rc == 3 and "refused" in out, f"INV-4 {label} is refused")

    # INV-4 — a refused job fails ci-parity.sh; it is not skipped.
    with open(wf, "w") as f:
        f.write("jobs:\n  build-test:\n    steps:\n"
                "      - run: echo A=1 >> \"$GITHUB_ENV\"\n")
    p = subprocess.run(["bash", PARITY], capture_output=True, text=True,
                       env=dict(os.environ, CI_WORKFLOW_FILE=wf))
    out = p.stdout + p.stderr
    check(p.returncode == 1 and "refused" in out and "✗ build-test" in out,
          f"INV-4 ci-parity.sh fails on a refused job (got {p.returncode}: {out[-300:]})")

    # INV-5
    with open(wf, "w") as f:
        f.write("jobs:\n  j:\n    if: github.event_name != 'push'\n"
                "    steps:\n      - run: echo MARK-GATED-RAN\n")
    rc, out = runner("plan", "j", workflow=wf)
    check(rc == 0 and "not on push" in out,
          f"INV-5 the not-on-push job condition is planned and named (got {rc}: {out[-200:]})")
    rc, out = runner("run", "j", workflow=wf)
    check(rc == 0 and "MARK-GATED-RAN" in out,
          "INV-5 a not-on-push job still runs locally when asked for")

    # INV-6
    with open(wf, "w") as f:
        f.write("jobs:\n  j:\n    steps:\n      - run: echo MARK-FIRST-RAN\n"
                "      - name: perf\n        if: env.ANTS_PUSH_GATE != '1'\n"
                "        run: echo MARK-PERF-RAN\n")
    rc, out = runner("run", "j", workflow=wf)
    check(rc == 0 and "MARK-PERF-RAN" in out,
          f"INV-6 the push-gate step runs when ANTS_PUSH_GATE is unset (got {rc}: {out[-200:]})")
    rc, out = runner("run", "j", workflow=wf, extra_env={"ANTS_PUSH_GATE": "1"})
    check(rc == 0 and "MARK-FIRST-RAN" in out and "MARK-PERF-RAN" not in out
          and "push gate" in out,
          f"INV-6 the push-gate step is skipped, and says so, under ANTS_PUSH_GATE=1 (got {rc}: {out[-200:]})")

    # INV-7
    with open(wf, "w") as f:
        f.write("jobs:\n  j:\n    permissions:\n      actions: write\n"
                "    steps:\n      - run: echo MARK-FIRST-RAN\n"
                "      - name: prune\n        if: " + GITHUB_ONLY + "\n"
                "        env:\n          GH_TOKEN: ${{ github.token }}\n"
                "        run: echo MARK-PRUNE-RAN\n")
    rc, out = runner("run", "j", workflow=wf)
    check(rc == 0 and "MARK-FIRST-RAN" in out and "MARK-PRUNE-RAN" not in out
          and "GitHub's cache store" in out,
          f"INV-7 a GitHub-only step is skipped, and says so (got {rc}: {out[-200:]})")

    # INV-8 — no shell: key is GitHub's `bash -e` (no pipefail); an explicit
    # `shell: bash` adds pipefail.
    with open(wf, "w") as f:
        f.write("jobs:\n  j:\n    steps:\n"
                "      - name: default shell\n"
                "        run: false | true; echo MARK-NOPIPEFAIL-RAN\n"
                "      - name: explicit bash\n        if: always()\n        shell: bash\n"
                "        run: false | true; echo MARK-PIPEFAIL-RAN\n")
    rc, out = runner("run", "j", workflow=wf)
    check("MARK-NOPIPEFAIL-RAN" in out,
          f"INV-8 a step with no shell: key runs without pipefail (got {rc}: {out[-200:]})")
    check(rc != 0 and "MARK-PIPEFAIL-RAN" not in out,
          f"INV-8 a `shell: bash` step runs with pipefail (got {rc}: {out[-200:]})")

# INV-7 — every step that calls the cache prune is GitHub-only. The prune lives
# in the local cache action, which ci.yml's jobs call.
with open(os.path.join(ROOT, ".github", "actions", "ci-cache", "action.yml")) as f:
    cache_action = yaml.safe_load(f)
prunes = [st for st in cache_action["runs"]["steps"]
          if "ci-prune-caches.sh" in str(st.get("run", ""))]
prunes += [st for j in ci["jobs"].values() for st in j.get("steps", [])
           if "ci-prune-caches.sh" in str(st.get("run", ""))]
check(len(prunes) >= 1 and all(
        GITHUB_ONLY in str(st.get("if", "")).replace("&& inputs.mode == 'save'", "").strip()
        and str(st.get("if", "")).strip().startswith(GITHUB_ONLY) for st in prunes),
      "INV-7 every cache-prune step carries the GitHub-only condition")

# INV-9 — a local composite action is planned in place of its call: the steps
# its `inputs.mode` test selects, each named after the call, and the prune
# skipped as GitHub-only.
with tempfile.TemporaryDirectory() as tmp:
    wf = os.path.join(tmp, "ci.yml")
    for mode, want, absent in (("restore", "Restore cache", "Save cache"),
                               ("save", "Save cache", "Restore cache")):
        with open(wf, "w") as f:
            f.write("jobs:\n  j:\n    steps:\n      - name: C\n"
                    "        if: always()\n        uses: ./.github/actions/ci-cache\n"
                    f"        with:\n          mode: {mode}\n          path: x\n"
                    "          prefix: ${{ runner.os }}-p-\n")
        rc, out = runner("plan", "j", workflow=wf)
        check(rc == 0 and f"C / {want}" in out and f"C / {absent}" not in out,
              f"INV-9 mode {mode} plans '{want}' only (got {rc}: {out[-300:]})")
        check(("C / Prune older caches" in out) == (mode == "save")
              and (mode != "save" or "GitHub's cache store" in out),
              f"INV-9 mode {mode}: the prune is planned only on save, as GitHub-only")
        check(mode != "save" or "[skip always] C / Save cache" in out,
              "INV-9 the caller's if: always() reaches the action's steps")

# INV-6 — ci.yml's perf step carries the condition, so the hook skips it.
perf = [st for st in ci["jobs"]["build-test"]["steps"]
        if "-L perf" in str(st.get("run", ""))]
check(len(perf) == 1 and str(perf[0].get("if", "")).strip()
      == "env.ANTS_PUSH_GATE != '1'",
      "INV-6 build-test's perf step is gated on ANTS_PUSH_GATE")
with open(HOOK) as f:
    hook = f.read()
check('ANTS_PUSH_GATE=1 python3 "$runner" run build-test' in hook,
      "INV-6 the pre-push hook sets ANTS_PUSH_GATE=1 for build-test")

# INV-10 — --distro alone builds and tests with rpm's package flags, and runs
# no ci.yml job; link threads are capped at 4. Stubs stand in for rpm, cmake and ctest, and log their calls.
with tempfile.TemporaryDirectory() as tmp:
    log = os.path.join(tmp, "calls")
    for name, body in (
            ("rpm", "echo '-O2 -DMARK_OPTFLAGS -flto=auto'"),
            ("cmake", f'echo "cmake $*" >> "{log}"'),
            ("ctest", f'echo "ctest $*" >> "{log}"')):
        stub = os.path.join(tmp, name)
        with open(stub, "w") as f:
            f.write("#!/bin/sh\n" + body + "\n")
        os.chmod(stub, 0o755)
    env = dict(os.environ, PATH=tmp + os.pathsep + os.environ["PATH"],
               ANTS_BUILD_LOCK=os.path.join(tmp, "build.lock"))
    p = subprocess.run(["bash", PARITY, "--distro"], env=env,
                       capture_output=True, text=True)
    calls = []
    if os.path.exists(log):
        with open(log) as f:
            calls = f.read().splitlines()
    out = (p.stdout + p.stderr)[-300:]
    check(p.returncode == 0 and len(calls) == 3 and "ci.yml job:" not in p.stdout,
          f"INV-10 --distro runs its own leg only (got {p.returncode}: {calls} {out})")
    check(len(calls) == 3
          and "-B build-distro" in calls[0]
          and "-DCMAKE_CXX_FLAGS=-O2 -DMARK_OPTFLAGS -flto=4" in calls[0]
          and calls[1] == "cmake --build build-distro"
          and calls[2].startswith("ctest --test-dir build-distro"),
          f"INV-10 it configures with the package flags, builds, then tests (got {calls})")

# INV-11 — --qt62-clean cleans, then runs whatever else was asked for. The
# stub podman lists nothing, so no real image or volume is touched.
with tempfile.TemporaryDirectory() as tmp:
    stub = os.path.join(tmp, "podman")
    with open(stub, "w") as f:
        f.write("#!/bin/sh\nexit 0\n")
    os.chmod(stub, 0o755)
    wf = os.path.join(tmp, "ci.yml")
    with open(wf, "w") as f:
        f.write("jobs:\n" + "".join(
            f"  {j}:\n    steps:\n      - run: echo MARK-{j}\n" for j in HOST_JOBS))
    env = dict(os.environ, PATH=tmp + os.pathsep + os.environ["PATH"],
               XDG_CACHE_HOME=tmp, CI_WORKFLOW_FILE=wf,
               ANTS_ASAN_DIR=os.path.join(tmp, "asan"))
    for flag, job in (("--asan", "build-asan"), ("--lints", "cppcheck")):
        p = subprocess.run(["bash", PARITY, "--qt62-clean", flag], env=env,
                           capture_output=True, text=True)
        check(p.returncode == 0 and f"MARK-{job}" in p.stdout,
              f"INV-11 --qt62-clean {flag} still runs {job} (got {p.returncode}: "
              f"{(p.stdout + p.stderr)[-300:]})")
    p = subprocess.run(["bash", PARITY, "--qt62-clean"], env=env,
                       capture_output=True, text=True)
    check(p.returncode == 0 and "ci.yml job:" not in p.stdout,
          f"INV-11 --qt62-clean alone only cleans (got {p.returncode})")

# INV-12 (ANTS-8091) — a build step a signal ended keeps that status; any other
# failure is 1, whatever the step's own number was.
with tempfile.TemporaryDirectory() as tmp:
    wf = os.path.join(tmp, "ci.yml")
    lock = {"ANTS_BUILD_LOCK": os.path.join(tmp, "build.lock")}
    for script, want in (("kill -9 $$ # cmake --build x", 137),
                         ("exit 143 # cmake --build x", 143),
                         ("exit 2 # cmake --build x", 1), ("exit 139", 1)):
        with open(wf, "w") as f:
            yaml.safe_dump({"jobs": {"j": {"steps": [{"name": "s", "run": script}]}}}, f)
        rc, out = runner("run", "j", workflow=wf, extra_env=lock)
        check(rc == want, f"INV-12 '{script}' ends the run with {want} (got {rc}: {out[-200:]})")

# INV-13 (ANTS-8091) — ci-parity.sh builds build-asan/ under its lock and
# interrupted marker, as the push gate does.
with tempfile.TemporaryDirectory() as tmp:
    asan = os.path.join(tmp, "asan")
    marker = os.path.join(asan, ".ants-prepush-interrupted")
    os.mkdir(asan)
    open(os.path.join(asan, "build.ninja"), "w").close()
    calls = os.path.join(tmp, "calls")
    stub = os.path.join(tmp, "ninja")
    with open(stub, "w") as f:
        f.write(f'#!/bin/sh\necho "ninja $*" >> "{calls}"\n')
    os.chmod(stub, 0o755)
    wf = os.path.join(tmp, "ci.yml")
    env = dict(os.environ, PATH=tmp + os.pathsep + os.environ["PATH"], CI_WORKFLOW_FILE=wf,
               ANTS_ASAN_DIR=asan, ANTS_BUILD_LOCK=os.path.join(tmp, "build.lock"))

    def asan_run(script):
        with open(wf, "w") as f:
            yaml.safe_dump({"jobs": {
                "build-test": {"steps": [{"name": "t", "run": "true"}]},
                "build-asan": {"steps": [{"name": "s", "run": script}]}}}, f)
        return subprocess.run(["bash", PARITY, "--asan"], env=env,
                              capture_output=True, text=True)

    held = f'flock -n "{asan}/.ants-build.lock" true && exit 9; test -e "{marker}"'
    p = asan_run(held)
    check(p.returncode == 0, f"INV-13 the job runs locked and marked (got {p.returncode}: "
                             f"{(p.stdout + p.stderr)[-300:]})")
    check(not os.path.exists(marker) and not os.path.exists(calls),
          "INV-13 a finished run leaves no marker, and cleaned nothing")
    p = asan_run("kill -9 $$ # cmake --build x")
    check(p.returncode == 1 and os.path.exists(marker),
          f"INV-13 a killed build leaves the tree marked (got {p.returncode})")
    p = asan_run("true")
    check(p.returncode == 0 and os.path.exists(calls) and not os.path.exists(marker),
          f"INV-13 the next run cleans a marked tree first (got {p.returncode})")

# INV-14 (ANTS-8091) — with no podman, a requested container job is no pass.
with tempfile.TemporaryDirectory() as tmp:
    for tool in ("bash", "dirname", "readlink", "mkdir", "flock", "date", "head"):
        os.symlink(shutil.which(tool), os.path.join(tmp, tool))
    os.symlink(sys.executable, os.path.join(tmp, "python3"))
    wf = os.path.join(tmp, "ci.yml")
    with open(wf, "w") as f:
        f.write("jobs:\n  build-test:\n    steps:\n      - run: echo ok\n"
                "  qt62-baseline:\n    steps:\n      - run: echo ok\n")
    p = subprocess.run([shutil.which("bash"), PARITY, "--qt62"], capture_output=True, text=True,
                       env=dict(os.environ, PATH=tmp, CI_WORKFLOW_FILE=wf))
    check(p.returncode == 3 and "every requested job passed" not in p.stdout,
          f"INV-14 a skipped job exits 3 (got {p.returncode}: {(p.stdout + p.stderr)[-300:]})")

# INV-15 (ANTS-8094) — path filters mean what GitHub's do.
sys.path.insert(0, os.path.join(ROOT, "tools"))
import ci_workflow  # noqa: E402
for glob, path, want in (("*.jsx?", "a.js", True), ("*.jsx?", "a.jsx", True),
                         ("*.jsx?", "a.jsxy", False), ("v[12].[0-9]+", "v1.20", True),
                         ("v[12].[0-9]+", "v3.2", False), ("docs/*", "docs/a/b", False)):
    got = bool(ci_workflow.glob_rx(glob).match(path))
    check(got == want, f"INV-15 {glob} on {path} is {want}")
for glob in ("?a", "a[!b]"):
    try:
        ci_workflow.glob_rx(glob)
        check(False, f"INV-15 {glob} is refused")
    except ci_workflow.Refused:
        check(True, f"INV-15 {glob} is refused")

print(f"\n{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
