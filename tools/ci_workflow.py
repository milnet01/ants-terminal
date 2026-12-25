#!/usr/bin/env python3
"""Run a job of .github/workflows/ci.yml on this machine, from ci.yml itself.

ANTS-5322. Replaces the hand-maintained copy of ci.yml's steps that
tools/ci-parity.sh used to carry (ANTS-4392): local-gate.md § 3 requires the
local run to execute the pipeline's own definition, because a copy drifts and
a drifted copy returns green for a pipeline that will fail.

Every `run:` step is executed as ci.yml writes it, with the job's and the
step's `env`, its `working-directory` and its `if:`. What a GitHub runner
provides and this machine does not is mapped by ACTIONS, RUNNER_ENV and
RUNNER_UNSET below; the *_KEYS sets and the *_CONDITIONS tables list what
ci.yml may say. ANYTHING they do not name is refused rather than guessed
at — so a new action, expression, key or shell in ci.yml stops the local run
until someone decides what it means here. One deliberate difference: step budgets (`timeout`) do not
apply here — see PREAMBLE — so a hang shows as a hang, not as a red step.

Usage:
  tools/ci_workflow.py jobs            # job ids in ci.yml, one per line
  tools/ci_workflow.py plan <job>      # what `run` would do, step by step
  tools/ci_workflow.py run <job>       # execute it in the repository root
  tools/ci_workflow.py docs-only       # paths on stdin; exit 0 if ci.yml's push
                                       # paths-ignore would skip them all
"""
import collections
import os
import re
import subprocess
import sys
import time

import yaml

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# CI_WORKFLOW_FILE exists for tests/features/ci_workflow_runner's fixtures.
WORKFLOW = os.environ.get("CI_WORKFLOW_FILE") or os.path.join(
    ROOT, ".github", "workflows", "ci.yml")

# `uses:` steps, by action (the part before `@`). Each stands for something
# the runner has to fetch and this machine already has.
ACTIONS = {
    "actions/checkout": "the working tree is the checkout",
    "awalsh128/cache-apt-pkgs-action":
        "packages come from this machine; the podman legs of "
        "tools/ci-parity.sh install ci.yml's own list",
    "actions/cache/restore": "the job's CCACHE_DIR persists between local runs",
    "actions/cache/save": "the job's CCACHE_DIR persists between local runs",
}
# `uses: ./dir` is a composite action of this repository: its steps are planned
# in its place, with the caller's `with:` as `inputs`.

# The job's `env` applies as written, CCACHE_* included: they point ccache at
# ${{ github.workspace }}/.ccache (ignored by git), a cache separate from this
# machine's own, so ci.yml's 2G cap bounds that cache and not the developer's.
# Dropping them instead let a test that read CCACHE_MAXSIZE pass here and fail
# on GitHub (run 36105166384) — the one divergence this runner had chosen.

# What the GitHub runner's environment sets that ci.yml relies on without
# declaring. LC_ALL: the runner is C.UTF-8, and a dev box's Unicode collation
# has changed a test outcome (ANTS-2120). No display: the runner has none.
# No BASH_ENV: a non-interactive bash sources it whatever --noprofile/--norc
# say, and the runner leaves it unset (found by games-hub, relayed by UT_Ants).
# No ANTS_GATE_SKIPPED: it is the push hook's record of skipped legs, and suite
# fixtures that run tools/local-ci.sh without podman wrote false entries to it,
# so a green gate left no passed record.
RUNNER_ENV = {
    "CI": "true",
    "GITHUB_ACTIONS": "true",
    "GITHUB_WORKSPACE": ROOT,
    "RUNNER_OS": "Linux",
    "LC_ALL": os.environ.get("CI_PARITY_LOCALE", "C.UTF-8"),
}
RUNNER_UNSET = ("DISPLAY", "WAYLAND_DISPLAY", "BASH_ENV", "ANTS_GATE_SKIPPED")

# Prepended to every step. The step budgets in ci.yml are sized for the
# GitHub runner, and a `timeout` that fires here SIGTERMs ninja, which
# corrupts its deps log. `timeout DURATION cmd …` runs cmd unbounded;
# everything else in the line is ci.yml's. A call that starts with an option
# (`timeout -k 10s 25m …`) keeps the real `timeout`, so that step IS bounded
# here: dropping one word cannot strip an option and its value.
PREAMBLE = ('timeout() { if [[ "${1:-}" == -* ]]; then command timeout "$@"; '
            'else shift; "$@"; fi; }\n')
# GitHub's bash flags: a step with no `shell:` key runs as `bash -e {0}`, with
# no pipefail; only an explicit `shell: bash` adds --noprofile --norc and
# pipefail.
BASH_DEFAULT = ["bash", "-e", "-c"]
BASH_EXPLICIT = ["bash", "--noprofile", "--norc", "-eo", "pipefail", "-c"]
# A step that runs `cmake --build` waits for the machine-wide build lock and
# holds it while it runs (ANTS-4906): two builds at once can run the machine
# out of memory. Only the build: tests and lints run unlocked.
BUILD_LOCK_SCRIPT = os.path.join(ROOT, "tools", "build-lock.sh")

# Keys understood at each level. Anything else — defaults, strategy (matrix),
# needs, container, services, continue-on-error — changes what GitHub runs,
# so ignoring it would turn a divergence into a silent green. `True` is not a
# typo: PyYAML reads YAML 1.1, where the bare key `on:` is the boolean true.
WORKFLOW_KEYS = {"name", "on", True, "permissions", "concurrency", "env", "jobs"}
# `permissions` scopes GitHub's token. No local run holds that token, and the
# one step that uses it (ANTS-5532's cache prune) is skipped here.
JOB_KEYS = {"name", "runs-on", "timeout-minutes", "env", "steps", "if",
            "permissions"}

# Job-level `if:` values, each with its local meaning. ANTS-5343: build-asan
# is skipped on a GitHub push and runs nightly; locally the caller picked the
# job by name (the pre-push hook, ci-parity.sh), so it runs. Any other job
# condition is refused.
JOB_CONDITIONS = {
    "github.event_name != 'push'": "not on push — runs here because it was asked for",
}
STEP_KEYS = {"name", "uses", "with", "run", "env", "working-directory", "if",
             "shell"}

# Step-level `if:` values, each with its local meaning. ANTS-5375: the pre-push
# hook sets ANTS_PUSH_GATE=1, and a wall-clock benchmark on a machine shared
# with many sessions fails on load rather than on a regression, so that step
# is GitHub's alone there. GitHub never sets the variable, so the step always
# runs on the runner; a manual ci-parity.sh run leaves it unset and runs it too.
STEP_CONDITIONS = {
    "env.ANTS_PUSH_GATE != '1'": (
        lambda: os.environ.get("ANTS_PUSH_GATE") != "1",
        "push gate: this step runs on GitHub, not here (ANTS-5375)"),
    # ANTS-5532: the cache prune deletes entries from GitHub's cache store
    # with the job's token. A local run has neither, and must never reach the
    # real store through the developer's own gh login.
    "always() && github.token != ''": (
        lambda: False,
        "GitHub's cache store: this step runs on GitHub, not here (ANTS-5532)"),
}

# Runner variables a step may read: the ones RUNNER_ENV sets. A step that
# reads any other GITHUB_* / RUNNER_* — including writing $GITHUB_ENV,
# $GITHUB_PATH or $GITHUB_OUTPUT for later steps — is refused.
RUNNER_VAR = re.compile(r"\$\{?((?:GITHUB|RUNNER)_[A-Z_]+)")


class Refused(Exception):
    pass


# One planned step. `detail` is the shell script when kind is "run", and the
# reason it is skipped when kind is "skip". `always` runs it after a failure.
# `bash` is the command line that runs a "run" step's script.
Step = collections.namedtuple("Step", "name kind detail always env cwd bash",
                              defaults=(BASH_DEFAULT,))


def load():
    with open(WORKFLOW, encoding="utf-8") as f:
        return yaml.safe_load(f)


def expand_inputs(text, inputs, where):
    """Substitute `${{ inputs.X }}` from a local action's inputs."""
    if inputs is None:
        return text

    def value(m):
        if m.group(1) not in inputs:
            raise Refused(f"{where}: no input {m.group(1)}")
        return inputs[m.group(1)]
    return re.sub(r"\$\{\{\s*inputs\.([\w-]+)\s*\}\}", value, text)


def expand(text, where, inputs=None):
    """Substitute the expressions a run step may use; refuse the rest."""
    text = expand_inputs(text, inputs, where).replace("${{ github.workspace }}", ROOT)
    left = re.search(r"\$\{\{[^}]*\}\}", text)
    if left:
        raise Refused(f"{where}: no local meaning for {left.group(0)}")
    return text


def unknown(node, allowed, where):
    extra = [str(k) for k in node if k not in allowed]
    if extra:
        raise Refused(f"{where}: no local meaning for key(s) {', '.join(extra)}")


def plan(job_id):
    """[Step] for one job, or Refused."""
    wf = load()
    unknown(wf, WORKFLOW_KEYS, "workflow")
    jobs = wf.get("jobs", {})
    if job_id not in jobs:
        raise Refused(f"no job '{job_id}' in ci.yml (have: {', '.join(jobs)})")
    job = jobs[job_id]
    unknown(job, JOB_KEYS, job_id)
    job_cond = str(job.get("if", "")).strip()
    if job_cond and job_cond not in JOB_CONDITIONS:
        raise Refused(f"{job_id}: no local meaning for job if: {job_cond}")
    job_env = {k: expand(str(v), f"env.{k}")
               for k, v in (wf.get("env") or {}).items()}
    job_env.update({k: expand(str(v), f"{job_id}.env.{k}")
                    for k, v in (job.get("env") or {}).items()})
    return plan_steps(job.get("steps"), job_id, job_env)


def plan_steps(steps, job_id, job_env, inputs=None, always=False, prefix=""):
    """[Step] for a list of steps. `inputs` is set inside a local action:
    the values its caller passed, which `${{ inputs.X }}` and `if:` read.
    `always` is true when the caller's step runs after a failure too."""
    out = []
    for i, step in enumerate(steps or []):
        name = step.get("name") or f"step {i + 1}"
        where = f"{job_id} / {prefix}{name}"
        unknown(step, STEP_KEYS, where)
        cond = str(step.get("if", "")).strip()
        if inputs is not None:
            cond = settle_inputs(cond, inputs, where)
            if cond is None:  # the action's own mode test: this step is not for this call
                continue
        if cond in STEP_CONDITIONS:
            holds, why = STEP_CONDITIONS[cond]
            if not holds():
                out.append(Step(prefix + name, "skip", why, False, {}, ROOT))
                continue
            # It holds, so the step runs as an ordinary one: an always() inside
            # the condition is dropped. Only a bare `if: always()` keeps it.
            cond = ""
        elif cond not in ("", "always()"):
            raise Refused(f"{where}: no local meaning for if: {cond}")
        runs_always = always or cond == "always()"
        if "uses" in step:
            action = step["uses"].split("@")[0]
            if action.startswith("./"):
                out.extend(plan_local_action(step, action, where, job_id, job_env,
                                             inputs, cond, runs_always, prefix + name))
                continue
            if action not in ACTIONS:
                raise Refused(f"{where}: no local meaning for uses: {action}")
            out.append(Step(prefix + name, "skip", ACTIONS[action], runs_always,
                            {}, ROOT))
            continue
        if step.get("shell", "bash") != "bash":
            raise Refused(f"{where}: shell {step['shell']} is not bash")
        env = dict(job_env)
        env.update({k: expand(str(v), f"{where} env.{k}", inputs)
                    for k, v in (step.get("env") or {}).items()})
        cwd = os.path.join(ROOT, expand(step.get("working-directory", "."),
                                        where, inputs))
        script = expand(step["run"], where, inputs)
        for var in RUNNER_VAR.findall(script):
            if var not in RUNNER_ENV:
                raise Refused(f"{where}: no local meaning for ${var}")
        out.append(Step(prefix + name, "run", script, runs_always, env, cwd,
                        BASH_EXPLICIT if "shell" in step else BASH_DEFAULT))
    return out


def settle_inputs(cond, inputs, where):
    """`cond` with an action's `inputs.X == 'v'` terms decided, or None when
    one is false. Any other term is left for the caller's tables."""
    kept = []
    for term in (t.strip() for t in cond.split(" && ")):
        m = re.fullmatch(r"inputs\.([\w-]+) == '([^']*)'", term)
        if not m:
            kept.append(term)
        elif m.group(1) not in inputs:
            raise Refused(f"{where}: no input {m.group(1)}")
        elif inputs[m.group(1)] != m.group(2):
            return None
    return " && ".join(kept)


def plan_local_action(step, action, where, job_id, job_env, outer_inputs, cond,
                      always, prefix):
    """The steps of a composite action in this repository, `uses: ./dir`."""
    unknown(step, {"name", "uses", "with", "if"}, where)
    if cond not in ("", "always()"):
        raise Refused(f"{where}: no local meaning for if: {cond} on a local action")
    path = os.path.normpath(os.path.join(ROOT, action))
    if os.path.commonpath([ROOT, path]) != ROOT:
        raise Refused(f"{where}: {action} is outside the repository")
    try:
        with open(os.path.join(path, "action.yml"), encoding="utf-8") as f:
            spec = yaml.safe_load(f)
    except OSError as e:
        raise Refused(f"{where}: cannot read {action}/action.yml: {e.strerror}")
    unknown(spec, {"name", "description", "inputs", "runs"}, f"{where} ({action})")
    runs = spec.get("runs") or {}
    if runs.get("using") != "composite" or set(runs) - {"using", "steps"}:
        raise Refused(f"{where}: {action} is not a plain composite action")
    declared = spec.get("inputs") or {}
    given = {k: expand_inputs(str(v), outer_inputs, where)
             for k, v in (step.get("with") or {}).items()}
    extra = [k for k in given if k not in declared]
    if extra:
        raise Refused(f"{where}: {action} has no input {', '.join(extra)}")
    for k, decl in declared.items():
        if k not in given:
            if "default" not in (decl or {}):
                raise Refused(f"{where}: input {k} of {action} is required")
            given[k] = str(decl["default"])
    return plan_steps(runs.get("steps"), job_id, job_env, given, always, prefix + " / ")


def builds(step):
    """A step whose script contains `cmake --build`, wherever it appears."""
    return step.kind == "run" and "cmake --build" in step.detail


def run(job_id):
    steps = plan(job_id)
    base = {k: v for k, v in os.environ.items() if k not in RUNNER_UNSET}
    base.update(RUNNER_ENV)
    failed = []
    killed = 0
    for s in steps:
        print(f"── {job_id} / {s.name}", flush=True)
        if s.kind == "skip":
            print(f"   ⊘ {s.detail}", flush=True)
            continue
        if failed and not s.always:
            print("   ⊘ skipped — an earlier step failed", flush=True)
            continue
        started = time.monotonic()
        cmd, env = s.bash + [PREAMBLE + s.detail], {**base, **s.env}
        if builds(s):
            cmd = [BUILD_LOCK_SCRIPT] + cmd
            env["ANTS_BUILD_LOCK_LABEL"] = f"ci.yml {job_id} / {s.name}, in {ROOT}"
        rc = subprocess.run(cmd, cwd=s.cwd, env=env).returncode
        took = f"{time.monotonic() - started:.0f}s"
        if rc == 0:
            print(f"   ✓ {s.name} ({took})", flush=True)
        else:
            print(f"   ✗ {s.name} (exit {rc}, {took})", flush=True)
            failed.append(s.name)
            # A build a signal ended leaves a tree no later run may trust, so
            # the callers that mark such a tree must see it (ANTS-8091).
            signal = -rc if rc < 0 else rc - 128
            if builds(s) and signal > 0:
                killed = killed or 128 + signal
    for name in failed:
        print(f"FAILED: {job_id} / {name}")
    return killed or (1 if failed else 0)


def glob_rx(pattern):
    """GitHub's path-filter glob: `**` crosses `/` and `*` does not. `?` and
    `+` repeat what is before them, zero or one time and one or more; `[a-z]`
    is one character of a set of letters and digits."""
    out, i = "", 0
    single = False  # the last thing written was one character, so `?` may follow
    while i < len(pattern):
        if pattern.startswith("**", i):
            out += ".*"
            i += 2
            single = False
        elif pattern[i] == "*":
            out += "[^/]*"
            i += 1
            single = False
        elif pattern[i] in "?+":
            if not single:
                raise Refused(f"no local meaning for '{pattern[i]}' in path filter {pattern}")
            out += pattern[i]
            i += 1
            single = False
        elif pattern[i] == "[":
            chars = re.compile(r"\[[A-Za-z0-9-]+\]").match(pattern, i)
            if not chars:
                raise Refused(f"no local meaning for the [set] in path filter {pattern}")
            out += chars.group(0)
            i = chars.end()
            single = True
        else:
            out += re.escape(pattern[i])
            i += 1
            single = True
    return re.compile(out + r"\Z")


def docs_only(paths):
    """True when ci.yml's push trigger would skip every one of `paths`.

    The machine-wide pre-push hook asks this, through ants.gate.docsCommand,
    instead of keeping its own copy of the list (ANTS-5322, ANTS-5542): a
    hand twin of paths-ignore is the drift local-gate.md § 3 forbids.
    """
    on = load().get(True) or load().get("on") or {}  # True: see WORKFLOW_KEYS
    ignore = (on.get("push") or {}).get("paths-ignore") or []
    if any(str(g).startswith("!") for g in ignore):
        raise Refused("no local meaning for a negated paths-ignore pattern")
    rxs = [glob_rx(str(g)) for g in ignore]
    return bool(paths) and bool(rxs) and all(
        any(rx.match(p) for rx in rxs) for p in paths)


def main(argv):
    if len(argv) == 2 and argv[1] == "docs-only":
        paths = [l.strip() for l in sys.stdin if l.strip()]
        try:
            return 0 if docs_only(paths) else 1
        except Refused as e:
            print(f"ci_workflow: refused — {e}", file=sys.stderr)
            return 3
    if len(argv) == 2 and argv[1] == "jobs":
        print("\n".join(load().get("jobs", {})))
        return 0
    if len(argv) != 3 or argv[1] not in ("plan", "run"):
        print(__doc__.strip().split("Usage:")[1], file=sys.stderr)
        return 2
    try:
        if argv[1] == "run":
            return run(argv[2])
        steps = plan(argv[2])
        cond = str(load()["jobs"][argv[2]].get("if", "")).strip()
        if cond:
            print(f"[job if] {cond}: {JOB_CONDITIONS[cond]}")
        for s in steps:
            print(f"[{s.kind}{' always' if s.always else ''}] {s.name}")
            if s.kind == "run":
                print(f"  cwd: {os.path.relpath(s.cwd, ROOT)}")
                if builds(s):
                    print("  lock: the machine-wide build lock (tools/build-lock.sh)")
                for k, v in s.env.items():
                    print(f"  env: {k}={v}")
                for line in s.detail.rstrip("\n").split("\n"):
                    print(f"  | {line}")
            else:
                print(f"  {s.detail}")
        return 0
    except Refused as e:
        print(f"ci_workflow: refused — {e}", file=sys.stderr)
        return 3


if __name__ == "__main__":
    sys.exit(main(sys.argv))
