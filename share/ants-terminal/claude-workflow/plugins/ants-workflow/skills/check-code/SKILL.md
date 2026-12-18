---
name: check-code
description: "Run the project's static-analysis tools over changed files or the whole tree; report calibrated findings and any tool that did not run. Use for \"audit the code\", \"run the linters\", \"check for bugs\". Judgement: review-code. Tests: review-tests. CI run history: the ci_report verb. Acting on findings: close-findings."
argument-hint: "[tool-name…] | --changed | --since <ref> | --tree | --quick | --dry-run"
allowed-tools: [Read, Grep, Glob, Bash, mcp__ants__audit_run, mcp__ants__audit_poll, mcp__ants__last_audit_summary, mcp__ants__file_outline, mcp__ants__read_region, mcp__ants__workspace_search]
---

> Pack root: `${CLAUDE_PLUGIN_ROOT}`. In this pack's other files, `<pack>/` means that folder. `<scratch>/` means a working folder of your choice, outside the project.

# check-code

> **Purpose — so that every defect a tool can decide is found by the tool, not
> by a reviewer.**

Every rule below traces to that sentence, or is labelled as not tracing.

**Replaced `/audit` on 2026-08-15** (`docs/charters-item-building.md` § 10). The
predecessor was deleted in the promoting commit and its four reference files
moved here.

**Gated twice by `review-skill`, three cold lanes each.** 2026-08-14, 44 rules,
23 findings — `<author-machine>/docs/check-code-first-gate-2026-08-14.md`. 2026-08-15,
87 rules, 33 findings, none dismissed —
`<author-machine>/docs/check-code-second-gate-2026-08-15.md`. **The seven
`references/` files were gated separately on 2026-08-15** — 60 rules, 44
verified findings: `<author-machine>/docs/check-code-references-gate-2026-08-15.md`.

**Two runs, and the second is why the first was not enough.**
`<author-machine>/docs/check-code-second-run-2026-08-15.md`. The first target was
shell-only and fired 5 of ~20 tools; the second was multi-language and found
five defects the first could not reach, three of them one class.
`skill-method.md` § Promotion criterion 3 owns the rule this measured, and
binds whoever gates a skill rather than any run.

**Why a rule here reads as it does: `references/rationale.md`.** Loaded on
demand; no rule lives only there. *(That sentence binds whoever EDITS this
skill. It fires on no run.)*

## The two scopes, and the report says which one ran

- **`--changed`** — the files an edit touched. The `write-code` handoff:
  charter 9 forbids that skill the standing sweep, so it hands the sweep here.
- **`--tree`** — everything. **The whole-tree run is this skill's or nobody's.**

**Resolution, and it is mechanical. Three branches, because two left a
reachable state unresolved:**

1. **Default branch** → `--tree`, whatever its tracking state.
2. **Not the default branch, and HEAD has an upstream** → `--changed`.
3. **Not the default branch, and no upstream** → `--changed` against the
   **merge-base with the default branch**. A local branch before its first
   push is the common case, not an edge, and a detached HEAD is the other.

Nothing turns on the phrase *feature branch*, which nobody can decide.

**All three branches turn on *the default branch*, and it is not always
decidable.** Read it from `origin/HEAD`. Where `origin/HEAD` does not resolve
there is none — no remote, a remote added rather than cloned, or a remote not
named `origin`. Then choosing between `main` and `master` is a guess — so the
scope line says the default branch could not be resolved and names the branch
it assumed. Recorded rather than dressed up as mechanical.

**A pinned `--changed` that cannot resolve a base reports `no base; scope not
resolvable` and runs nothing** — the same shape as step 3's `0 files in scope`.
§ Arguments lets a run pin `--changed`, so the unresolvable case is reachable
by argument even where resolution would never have chosen it.

**Name the resolved scope in the report's first line.** A run whose scope the
reader has to guess cannot be compared to the last one.

## What it must answer

1. **Which tools apply to this project?** By language signal, not by hope.
2. **Is each one installed?**
3. **Did each one actually run to completion?**
4. **What did each find?**
5. **Which of those findings matches a recorded calibration?**

**All five on any run that executes tools.** `--dry-run` answers 1 and 2 only
and says so. A named tool list narrows 2 to 5 to the tools named, and still
answers 1 for the whole project — see § Not a coverage claim.

## Calibration is mechanical; a ledger is not, and is not here

**A calibration is a standing list applied to raw tool output before anyone
sees it.** A rule id, a path glob, a tool known to misfire on a construct.
Applied by matching. It needs no judgement, it makes the run reproducible, and
it **stays here**.

**A ledger records what happened to findings that reached a human.** That is
finding-management, it is `close-findings`', and this skill does not write it.

**Deciding a finding's merit case by case is `review-code`'s.** `charters.md`
§ Naming admits the recorded list and refuses the case-by-case call. So this
skill has **no triage subagent** — the predecessor dispatched one to rank
findings by severity, which is exactly the judgement it may not make.

## A crashed tool is not a clean tool

**Zero findings and zero confidence look identical in a report.** A tool that
exits 0 having analysed nothing, one never installed, one skipped by a flag —
each leaves the same empty section as a genuinely clean pass.

**Every applicable tool gets a line. A tool that did not run says why.** The
permitted reasons are: not installed, crashed, timed out, skipped by
`--quick`, **skipped by argument** (the caller's instruction counts as one),
**disabled by the project config** (whose path step 1 resolved — name it), no
config to run against, analysed zero files, **skipped for cost** (§ Not a
coverage claim), **refused by the permission system** (quote the refusal),
**deferred because the machine was busy** (`CLAUDE.md` rule 17c: heavy work
waits until the machine frees; name what held it).

**The list is closed, and adding to it is how a silent skip is prevented.** A
tool that did not run for a reason not on this list has no honest line, and a
run with no honest line available writes a misleading one.

**Scope of "every applicable tool": every tool step 2 probed for this
project — the ones a language signal selected, AND the ones its `Always` row
selects.** A tool whose signal is absent is out of scope and gets no line —
`cppcheck` earns no line on a Python project. `semgrep`, `gitleaks` and `typos`
are selected by no signal at all and are always in scope. **A signal-only test
would have put the `Always` row out of scope**, which nobody reads it as and
which the wording permitted. This section does not fire on `--dry-run`, whose
deliverable is the plan.

**Exit status does not decide question 3, and this skill does not pretend it
does.** A tool can exit 0 having analysed nothing — step 4 carries the live
instance, where `semgrep`'s `p/c` pack yields zero findings and N errors on
C++ headers. **So capture each tool's files-analysed and error counts where
its output carries them, and report a zero-files or all-errors run as *did not
run*.** Where a tool reports neither, say on its line that completion could not
be confirmed.

***All-errors* is decidable only where the tool produced no findings.** Zero
files is a count. A run that returned findings AND its own errors has no
threshold here and gets none invented: report both on the tool's line and let
the reader judge. Recorded rather than left to a run to settle.

**"Errors" means the tool's OWN internal, parse and config errors — never its
diagnostics.** Several tools call their findings errors: `mypy`, `tsc
--noEmit`, `eslint` and `ruff` all do. **This rule is forbidden from firing on
those**, and the collision is not hypothetical — step 2's own dated measurement
reads *"a global `mypy` returned 26 errors in 22 files"*, which the unqualified
rule classifies as *did not run*. The channel to read is the one `semgrep`
reports separately from `results`, and the one a parse failure lands in. That
sentence is the honest output, and it is § The method item 3's recorded
unverifiability.

## Not a coverage claim

**A run narrowed by argument OR by the project config is not a statement about
the project.** Four narrowings exist, and each owes the reader a line:

- **A named tool list** — every applicable tool it excluded is still listed,
  as `skipped by argument`.
- **`--quick`** — same, as `skipped by --quick`.
- **The project config** — a preset or a per-tool disablement, listed as
  `disabled by project config`. **This is the one nobody chose at the prompt**,
  so it is the one a reader has no reason to suspect; step 1 already resolved
  the path, and the line names it.

- **Cost** — a tool cut to part of its scope, or skipped, because the whole
  would run too long (`clang-tidy` over a large `tests/` was about an hour,
  Ants Terminal 2026-12-03). The line names the paths left out and the
  estimate. Where to cut is a judgement; nothing checks it.

Step 3's exclusions are a fifth narrowing and need no bullet here — step 8 puts
them on each tool's own line.

**Say in the first line that the run was narrowed.** Otherwise a partial sweep
reads as a clean project, which is the failure § A crashed tool exists to
prevent. **Scope: the four narrowings above, plus a runaway-kill narrowing
(`references/parallel-runs.md` § Runaway scans), and never step 3's exclusions.**
Those apply on essentially every run, so a first line that declared them would
carry no signal at all.

## Not its job

- **Running a script because CI references it.** The predecessor enumerated
  every script named in a workflow and *executed* it, treating any output as a
  finding. **That is running someone's gates, not analysing their code**, and
  it is **dropped rather than rehomed**. `verify-instructions` shares the shape
  and not the subject — its subject is `README`, `INSTALL`, `CONTRIBUTING` and
  runbooks. **Naming a shape is not naming an owner.** *(That
  sentence binds whoever proposes rehoming this job. It fires on no run.)*
  Recorded so the drop is a decision. Widening `verify-instructions` to cover CI scripts is the change
  to make if it is wanted.

  **Scope, and it is the whole of the distinction: this fires on a script
  because CI references it.** It is **forbidden from firing on a project's own
  static-analysis entry point** — `tools/audit/audit.py`, `scripts/audit.sh`,
  a `Makefile audit:` target. Those are analysers, step 2 detects them, and
  step 4 invokes them as tools.
- **Judgement findings** — `review-code`. **Test-suite quality** —
  `review-tests`: flakiness, weak assertions, duplication, none of which a tool
  decides. **A tool-decided finding that happens to sit in a test file is
  this skill's** — a `ruff S101` or a `shellcheck` hit under `tests/` is
  reported here.
- **Dependency staleness** — `check-dependencies`, whose question is *are we
  behind* rather than *is this code wrong*. **A tool-decided finding that
  happens to concern a dependency is this skill's**, on the same footing as a
  tool-decided finding in a test file: `zizmor`'s `unpinned-uses` and
  `actionlint`'s pin findings are reported here, and step 6 already cites the
  first as this skill's own. What goes to `check-dependencies` is the version
  question **no tool decided**.
- **CI run history** — flaky jobs, jobs near their timeout, cache and queue
  problems — is Ants MCP's `ci_report`. This skill reads files, not runs.
  `local-gate.md` § 9 says which of its levers each finding concerns.
- **Writing the roadmap, and writing the false-positive ledger** —
  `close-findings`. Findings leave this skill as findings.
- **Fixing anything.** `close-findings`, live since 2026-08-31.

**Three of those rest on the frontmatter, which is a statement of intent
rather than a boundary.** `allowed-tools` grants no `Write`, no `Edit` and no
agent tool — that is what *"fixing anything"*, *"this skill does not write
it"* and *"no triage subagent"* rest on. **But it grants `Bash`, so a write is
one heredoc away and nothing mechanical stops it.** Corrected 2026-08-18
(CFG-0122): this called the list the only mechanically enforced rule in the
file. A reader who checks the frontmatter, finds the missing verb and
concludes the rule is enforced has been misled — and that reader is the next
session deciding whether it may edit. **Adding `Write` or `Agent` to that list
silently breaks three prose rules**, and nothing else in the file says so.
*(That sentence binds whoever EDITS the frontmatter. It fires on no run.)*

## The method, applied to this skill

**This section binds whoever EDITS this file. It never fires on a run.** A run
cannot check that a rule helps the Purpose, and has no use for the admissible
categories — read as run instructions the section reads as a fifth procedure
nobody can execute. The opening line *"Every rule below traces to that
sentence, or is labelled as not tracing"* is the same class and has the same
scope. Neither takes a § Run housekeeping row: that table's members are rules a
*run* obeys that serve something other than the Purpose, and these are not
addressed to a run at all.

**A rule joins that third class by saying so where it is written** — *binds
whoever edits this / provisions this machine / gates this skill; fires on no
run*. There is no other route in, and an unmarked rule is not a member. Said
because the class was named by its founding members and by nothing else, so
every later edit-time rule sat between it and § Run housekeeping with nothing
deciding which side it was on.

**1. What is it for?** The Purpose above.

**2. Does each rule help?** The five answers are the deliverable. Everything
else is detection, invocation, the calibration match, and the report. **Those
four are the admissible categories** — a rule that is none of them either
traces some other way and says how, or takes a row in § Run housekeeping.

**3. Is each rule needed?** Each falls in one of the four categories above.
Two leave a gap a reader would assume is checked, so the report says so.

**Whether a tool ran to completion is not decidable from exit status.** § A
crashed tool says what stands in: files-analysed and error counts where the
tool reports them, and an explicit *"completion not confirmed"* line where it
does not.

**Whether the tool set is the right set is not decidable, and the mitigation
is narrower than it looks.** Step 2's table is a **closed list**. It has no row
for Go, Java, C#, Ruby, PHP, Kotlin or Swift, so a Go repository produces a
report naming only absent C++, Python and shell tools, and nothing says Go was
never probed for. **So § 8 names the language signals found in the tree and
which of them matched no row.** That makes the gap visible without making it
decidable.

**The mitigation needs an input, and it is the resolved scope's own extension
census.** It was a second closed list of manifests until 2026-09-01
(CFG-0286) — a closed list checking a closed list, so a language named in
neither stayed invisible however present it was. A census of the files the run
resolved cannot omit a language that is in the tree, because the tree is what
it reads. **The residue is smaller and has changed shape: it is a judgement
now rather than a list.** § 8 scopes the gap to extensions carrying source, so
deciding that `.md` is not a gap and an unfamiliar extension is remains a call
nothing checks.

**4. Could a careful reader apply it where it should not?** § Not its job above says where it stops.

## Arguments

- `[tool-name…]` — run only these. **Overrides every preset, and `--quick`'s
  drop set with them** — `check-code semgrep --quick` runs semgrep. Still reports
  the applicable tools it excluded (§ Not a coverage claim). **A named tool no
  language signal selected is RUN anyway**, and its line records that no signal
  selected it. Naming a tool is asking for it; § A crashed tool's scope rule
  governs which tools owe a line unasked, not which a run may be told to
  execute.

  **Scope: a static-analysis TOOL, and never a script § Not its job removes from
  this skill.** `check-code scripts/local-ci.sh` is refused, with that section
  named as the reason. A project's own analyser is a tool and is admitted — that
  same section says so.
- `--changed` / `--tree` — pin the scope instead of resolving it.
- `--since <ref>` — pins `--changed` with `<ref>` as `<base>`, in place of the
  upstream or the merge-base. It is a pinned `--changed` in every other
  respect: an empty diff against `<ref>` runs nothing (step 3).
- `--quick` — **drop `semgrep`, `clazy`, `clang-tidy`, `pyright` and any
  project analyser**, and cap the rest at 60 s each. **The set is named rather
  than described**: *"the expensive tools"* is a judgement, two runs on one tree
  could legitimately drop different tools, and the `skipped by --quick` line
  would then record a choice nobody can check — inside a skill whose whole claim
  is that it decides nothing case by case.

  **A capped tool that produced partial output reports BOTH** — `timed out`
  *and* its findings, marked partial. **Partial output is never reported as
  `0 findings (clean)`**, which is § A crashed tool's failure reintroduced by a
  flag.
- `--dry-run` — resolve scope, probe the tools, print the plan, run nothing.

## Procedure

**Detail read on demand.** Each file below is read at the step named; the
condition beside it shows when it does not apply. The other `references/`
files are named at the step that uses them.

- **`references/lang-cpp.md`** — step 4's `cppcheck`, `clang-tidy` and
  `clazy` (`clazy-standalone`) calibrations, and the GCC precompiled-header
  trap. Read at step 2 where the `CMakeLists.txt` + `*.cpp`/`*.h` row (C trees with headers included) is
  selected or one of those tools is named; otherwise never.
- **`references/lang-python.md`** — step 4's `ruff`, `mypy` / `pyright` and
  `bandit` calibrations, including which of `mypy` and `pyright` runs and
  when the pair is skipped. Read at step 2 where the Python row is selected
  or one of those tools is named; otherwise never.
- **`references/style-tools.md`** — step 4's `yamllint` and `shfmt`
  calibrations: when each runs, runs relaxed, or is skipped. Read at step 2
  where the shell row or either YAML row is selected, or either tool is
  named; otherwise never.

Step 4 reads a file step 2 did not before running one of its tools, and step
5 reads them before taking the `audit_run` route.

### 1. Probe for a project config

`docs/private/audit/audit-config.json` → `.claude/audit/audit-config.json` →
`tools/audit/audit-config.json`, first match wins. It is authoritative for
scope, per-tool flags, presets, suppressions and calibration. Field reference:
`references/config-fields.md`.

**A project's policy for a tool is often not in any of those files.** Before
running a tool, **grep the project's own gate script for that tool's name** and
take the flags it uses there. A policy expressed inline in a gate script is just
as binding as one in a config file, and the probe cannot see it.

**The files it reads are a closed list**: `scripts/local-ci.sh`, `Makefile`,
`.pre-commit-config.yaml`, and every file under `.github/workflows/`. It
fires on no other — not a
`tox.ini`, a `justfile` or `package.json` scripts — because an open list lets
two runs on one tree adopt different flags for one tool.

**It never adopts a flag step 4's floor forbids.** `p/cpp` stays out, clang-tidy
never takes `--quiet`, gitleaks keeps its report path. A project's own gate is
not a route around a floor that exists because the flag produced a false green.

**Whether the probe ran cannot be checked from the report**, and no step 8
bullet requires the gate script to be named or a flag attributed to it. Recorded
rather than dropped; the sibling config path owes exactly that say-so. Measured
2026-09-01: a bare `yamllint` run produced four findings the project had
disabled by policy, one of which was "fixed" and then reverted. **This reads
the script for its FLAGS; it does not run it** — running a project's gates is
out of scope by name.

**The probe is repository-root-relative and fires once per invocation.** Step 2
can produce several runs from one invocation — one per `package.json`
surviving step 3's exclusions — and those **inherit** the resolved config
rather than
re-probing from their own directories. Without that, step 4's ruff calibration
(`references/lang-python.md`) has no settled answer, and line-for-line that is
the difference between 6 bugs and 162 findings.

**Name the resolved path in the report, or `no project config found`.** It is
load-bearing rather than cosmetic, for the reason just given.

**Distinct from a tool-side `audit_config.yaml`**, which belongs to a project's
own `audit.py` and is passed to it with `-c`.

### 2. Detect what is runnable

**Signals are searched in the resolved scope minus step 3's exclusions.** A
signal file that step 3's exclusions remove **is not a signal** — otherwise a
vendored `package.json` conjures a tool row from content the run then excludes.
`node_modules/`, `.venv/`, `dist/` and `build/` are the usual cases and are all
in that set. **The test is the resolved set, not the word "vendored"**, which
nothing here defines: two runs could disagree about `third_party/` and end up
with different tool lists.

**Under `--changed` the resolved scope is the diff, and the C++ and Rust rows
read their manifest against the tree.** The `CMakeLists.txt` or `Cargo.toml`
half is searched in the whole tree minus step 3's exclusions; the source half
in the diff. They are the two rows that join a manifest to source files. Every
other signal is searched in the diff alone.

| Language signal | a project to probe |
|---|---|
| `CMakeLists.txt` + `*.cpp/*.h` | `cppcheck`, `clazy-standalone`, `clang-tidy` |
| `*.glsl` / `*.vert` / `*.frag` / `*.comp` | `glslangValidator -S <stage>` — **the stage is required, and `references/extra-tools.md` owns how to derive it** |
| `pyproject.toml` / `requirements*.txt` / `*.py` / `*.spec`, or a tracked file with no extension whose first line is a `python`/`python3` shebang | `ruff`, `bandit`, `pyright`/`mypy`, `vulture` — **resolved from the project's own venv first** (below). **Pass a shebang file by its path**: every one of these tools reads it then, but `ruff check .` and `bandit -r .` skip it (2026-12-07). A PyInstaller `.spec` is executed as Python and every Python rule reaches it. **A `*.spec` whose first non-blank line is an RPM tag (`Name:`, `%global`, `%define`) is not a signal** |
| `Cargo.toml` + `*.rs` | `cargo clippy` |
| `package.json` / `*.js` / `*.jsx` / `*.ts` / `*.tsx` | `eslint`, `tsc --noEmit` — **resolved from `node_modules/.bin/` first**, then a global |
| `*.sh`, or a tracked file with no extension whose first line is a `sh`/`bash` shebang (`.githooks/pre-push`, `AppRun`) | `shellcheck`, `shfmt -d` |
| `*.asm` / `*.nasm` / `*.s` / `*.S` | NASM: `nasm -w+all -w-reloc-rel-dword -f <format> -o /dev/null` (that warning fires on every correct `default rel` data reference), with the build's own format and `-I` include paths. GAS: `as --fatal-warnings -o /dev/null`; a `*.S` goes through the C preprocessor, so `cc -c -Wall -o /dev/null`. **Assemble each file the build assembles**: a `*.inc` is checked through the files that include it |
| `Dockerfile*` / `Containerfile*` / `docker-compose*` | `hadolint` — **fires on `Dockerfile*` and `Containerfile*` only.** A compose file selects the row and `hadolint` cannot read one; `references/extra-tools.md` owns what its line then reports |
| `*.sql` | `sqlfluff lint --dialect <the project's database> --exclude-rules layout,capitalisation`; drop `--dialect` where a `.sqlfluff` sets one. With neither, sqlfluff refuses to run (4.3.0, 2026-12-14) |
| `.github/workflows/*.yml` | `actionlint`, `zizmor`, `yamllint` |
| `*.yml` / `*.yaml` outside `.github/workflows/` | `yamllint` |
| Always | `semgrep`, `gitleaks`, `typos` |
| Project's own analyser | `tools/audit/audit.py`, `scripts/audit.sh`, `Makefile audit:` |

**The table is a closed list** — § The method item 3 records what that costs.

**Read the language files now, before probing** — `references/lang-cpp.md`
where the `CMakeLists.txt` + `*.cpp`/`*.h` row (C trees with headers included) is selected, `references/lang-python.md` where the Python
row is, `references/style-tools.md` where the shell row or either YAML row
is, and any of them holding a tool § Arguments names. They hold step 4's
calibrations for those tools and two decisions this step's probe needs:
which of `mypy` and `pyright` runs, and when `yamllint` and `shfmt` are
skipped. A run that selects none of those rows and names none of those tools
reads none.

**Keying a
row on a manifest rather than on the language is the shape to distrust** — it
is the third time this table has had it, after `pinact` and non-workflow YAML.
*(That sentence binds whoever EDITS the table. It fires on no run.)*

How the GLSL, JavaScript and Python rows came to read as they do:
`references/rationale.md` § Step 2's signal table.

**Templates are still unowned**, and no row here names a tool for them: the
CFG-0335 run had thirteen unanalysed. Nothing is claimed against them and step
8's census is what reports them.

How the non-workflow YAML row came to be: `references/rationale.md` § Step
2's signal table.

`command -v <tool>` for each, **then check for its project config**.

**These tools are skipped for want of a config, and the list is closed**:
`clazy` with no `compile_commands.json`; `shfmt` with no `.editorconfig`
section whose glob selects `*.sh`; and `mypy` / `pyright` where neither has
a config artefact. **These may be skipped instead of run on a fixed
fallback, at the caller's choice**: `yamllint` with no declared YAML style
(the fallback is `-d relaxed`), and `clang-tidy` with no `.clang-tidy` (the
fallback is an explicit `--checks=`). Each skip is *no config to run
against*, one of § A crashed tool's permitted reasons.
`references/lang-cpp.md` (`clazy`, `clang-tidy`),
`references/lang-python.md` (`mypy` / `pyright`) and
`references/style-tools.md` (`shfmt`, `yamllint`) state the tests.
**Every other tool runs on its defaults.**

**The closed list replaced *"no default worth running"*. That phrase decided
whether a tool ran at all on a judgement nothing could check.**
`references/style-tools.md`'s `shfmt` entry is what that costs. The loose reading of a declared style read
TRUE on a blanket `[*]` section. It shipped 397 lines of the noise the rule
exists to prevent. A skip is the strongest thing this skill does to a tool,
and it does not rest on a word like *worth*.

**`command -v` is the wrong probe wherever a language installs its tooling
per project. It fails in BOTH directions.** It reports a false gap when the
tool exists only in the project. And — worse — it reports a false *pass* when
a global copy shadows the project's. The global one then analyses the project
from outside its environment.

**Resolve the project's own environment first**, on the rows whose tooling a
language installs per project. **Python** — `.venv/bin/<tool>`, else `venv/bin/`, else the venv the project's CI config pins (a project keeps `.ci-venvs/py3.X/bin/`). **JavaScript** —
`node_modules/.bin/<tool>`, then `npx --no-install <tool>`. **Rust** — the
toolchain a `rust-toolchain.toml` pins, via `cargo` rather than a bare binary.
Run each from the directory that owns that environment. **`command -v` is the
probe on every other row**, where the tool is installed once for the machine.

**Where several `package.json` files survive step 3's exclusions, each is its
own run — and each owes its own tool line**, named by the directory it ran in.
One line covering several runs lets a run that found something hide behind one
that did not, which is § A crashed tool's founding failure. The test is that
resolved set. The word *vendored* is dropped here because the
paragraph above declares it undefined and unusable.

**Measured 2026-08-14:** `command -v eslint` and `command -v tsc` both came
back empty while a project's `node_modules/.bin/` held both — the false gap.
A global `eslint` also cannot resolve a project's own plugins under flat
config.

**Measured 2026-08-15, and this is the direction that reports fiction:** a
global `mypy` returned **26 errors in 22 files** on a project whose own
`.venv/bin/mypy` returned **`Success: no issues found in 81 source files`**.
Every one of the 26 was `import-not-found` or `import-untyped` — the
project's dependencies, invisible from outside its virtualenv. **Nothing in
that output looks like environment noise**; it reads as 26 code defects, and
a global probe that succeeds gives the reader no reason to doubt it.

**A missing tool never gets a silent skip** — § A crashed tool already requires
its line, with `not installed` as the reason.

**It also gets a one-line install hint, and THAT half is housekeeping** — it
serves the next run's setup rather than this run's answer, which is word for
word what § Run housekeeping says of *Config recommendations*. It has its own
row there.

**Scope: any tool step 2 probed for — the ones a language signal selected, AND
the ones the `Always` row selects.** That is § A crashed tool's scope, and it is
the same scope on purpose. `semgrep`, `gitleaks` and `typos` are selected by no
signal, so a signal-only scope would drop the hint on the three tools most
likely to be absent. **Not a row whose tooling is resolved from a project-local
environment first** — the JavaScript and Python rows, and the Rust toolchain.
There a missing global is the expected state, and the hint would fire on those
projects forever. **A JavaScript tree with no `package.json` is the
exception**: it has no project-local environment, so nothing will ever
resolve. Its hint names the route: a dev-only `package.json` holding
`eslint`, `@eslint/js` and `globals`, and an `eslint.config.js` using
`js.configs.recommended` with `globals.browser`. The probe then resolves
`eslint` from `node_modules/.bin/`. Nothing checks the hint fires. Stated as the property rather than as one row's name, because
the reason given is a property and the table carries more than one row with it.
**Step 8's census still reports the files as unanalysed**, which is the signal
that survives, and it can now name the tool it wanted.

### 3. Resolve scope and exclusions

**`--changed`:** `git diff --name-only <base>...HEAD`, then filter by each
tool's extensions. **No per-tool extension mapping exists in this skill, so the
filter is not checkable**: two runs can hand one tool different file sets and
nothing distinguishes them. Take each tool's own documented extensions and name
on its line what you filtered to. Recorded rather than papered over — the same
shape as semgrep's language pack. **`<base>` is the upstream where HEAD has one, and the
merge-base with the default branch where it does not** — § The two scopes'
third branch. A pinned `--changed` with neither reports `no base; scope not
resolvable` and runs nothing.

**An empty diff widens to `--tree` only when the scope was RESOLVED by
default.** A pinned scope that silently becomes a whole-tree sweep is not the
scope that was pinned.

**An explicit `--changed` with an empty diff runs nothing, and says NOTHING WAS
CHECKED — never a clean result.** Report it as *"NOT CHECKED — 0 files in scope
(base `<ref>`)"*, naming the base it resolved. **The common way in is a check run
after a push**: the base is then the upstream, the diff is empty by construction,
and *0 files in scope* reads exactly like a pass to whoever asked. **`--since
<ref>` is the way to check what a push just sent** — it takes any ref, so a
post-push check still has a scope. Reported 2026-09-26.

**Exclusions, unless the project config supplies its own set:**

```
logs/  data/  database/  node_modules/  dist/  build/  _build/
__pycache__/  .venv/  venv/  env/
static/images/  static/videos/
```

**A path list cannot keep binaries out, and that is the set's standing hole.**
Add an extension rule beside it: no text-scanning tool (`typos`, `gitleaks`,
`semgrep`) reads `.png`, `.jpg`, `.jpeg`, `.gif`, `.webp`, `.ico`, `.pdf`,
`.zip`, `.woff`, `.woff2`, `.ttf`, `.mp4` or `.wasm`, wherever they sit.
**`typos` also skips data files: `.jsonl`, `.csv`, `.tsv`.** Its line names
them. On one project they gave about 1,330 of 1,451 hits (a project,
2026-12-04).
Measured 2026-09-01: a project keeping images under `screenshots/` — a
directory this list does not name and never could, since the list can only
name the ones somebody already met — put two PNGs into the `typos` scan, and
they produced roughly a third of that whole run's findings. **An extension
rule generalises where a path list cannot**, and both are kept: the paths
exclude generated trees the extension rule would still read.

**Two things NO exclusion set may do — the project's own included.** It
**never removes a file that appeared in a `--changed` diff** — the author just
edited it. And it **never removes a directory holding a TRACKED file that
matches a step 2 signal pattern** — read against `git ls-files`, not against
step 2's own post-exclusion search. **Scope: tracked files only**, so the rail
cannot fire on an untracked vendored or generated tree. `node_modules/` holds
`package.json` and `.venv/` holds `*.py`; read against the whole tree, the rail
would re-admit the trees step 2 relies on excluding. A project keeping its SQL under `database/`
would otherwise have `sqlfluff` detected and then handed nothing, which reports
as a clean tool; and `database/` is in the default set, so on step 2's reading
the `*.sql` files are not signals and the rail never fires on its own example.
**Each tool's line says which exclusions applied to it.**

**A set that breaches either rail is refused for the paths that breach it, and
each affected tool's line says which paths were re-admitted and why.** The set
is not discarded whole — the rest of it stands. Stated because the prohibition
had no consequence, where `references/config-fields.md` disposes of the parallel
case for a per-tool override in so many words.

**These bind whichever set is in force. That is the point.** The line above
lets a project config supply its own set in place of the default. So reading
*"this set"* as the literal block would leave a project-supplied set free to
delete the file the author just edited — with neither prohibition firing. **The
rails matter more on the set nobody here reviewed.**

**The set is not self-applying, and a tool that ignores it fails silently.**
Some tools honour `.gitignore` unasked, some take an exclude flag, and some
take neither — and those three are indistinguishable in a report, because a
tool that scanned a vendored tree returns *more* findings rather than an
error. **So materialise the scope per tool**: an explicit path list, an
exclude flag, or `git ls-files` filtered by that tool's extensions. A tool
invoked with a bare `.` has not been scoped, whatever this section says.

**Scope: tools this skill invokes with its own command line.** It does not fire
under `--dry-run`, which invokes nothing, and it **does not fire on a project's
own analyser** — step 2's last row, where a `Makefile audit:` target has no
route to any of the three and is scoped by its own config. That tool's line says
its scope was not materialised here.

**Measured 2026-08-15 on one project, with every one of these directories
already named in the set above:**

| Tool | Bare invocation | Scoped | Noise |
|---|---|---|---|
| `vulture` | 131 findings, all but 3 in `.venv/` | **3** | 97.7% |
| `typos` | 298 findings, 206 in `frontend/dist/` | **92** | 69% |
| `semgrep` | 380 files, 0 vendored | 380 | — |

**`semgrep` is why this stayed hidden**: it reads `.gitignore` on its own, so
the one tool most likely to be spot-checked was already correct.

**`gitleaks` has no exclude flag, so it scans a copy of the resolved file list
and never a project directory.** That is the decidable form of the rule. *"Never point it at a
media tree"* is the illustration of why — measured on a 36 GB ROM directory,
roughly 200 false positives — and it is not the test, because nothing decides
whether a given directory is one, and a ROM directory is in neither
`static/images/` nor `static/videos/`. The invocation has one home:
`references/gitleaks-pattern.md`.

**Where the repository tracks only a subset of its own directory, scan the
TRACKED files, not the filesystem.** `--no-git --source .` walks everything on
disk, and when `.gitignore` is an allowlist the two sets barely overlap.
**Measured 2026-08-14 on `${CLAUDE_PLUGIN_ROOT}/` itself: 2.89 GB scanned, 64 findings,
every one of them outside the tracked tree** — 42 in a vendored `plugins/`
directory, the rest in conversation transcripts and session state. Zero were in
code anyone wrote. For `gitleaks`, scan the resolved list by
`references/gitleaks-pattern.md`'s invocation instead.

**Scope: every tool whose paths come from a filesystem walk rather than from a
file list this run supplies.** `gitleaks`, `typos` and `vulture` are the usual
ones; `shfmt -d .` and `yamllint -f parsable .` are the same shape wherever
step 4 invokes them at a bare root. The measurement above is `gitleaks`', and
the rule is written about the repository, so left unscoped it reads as
universal — and enumerated by tool name it misses the two this skill invokes
that way itself.

**`git ls-files` omits untracked files, and the carve-out re-admits them:
under `--changed`, feed the tool the diff's files as well as the tracked list,
whether or not they are tracked.** A file written and not yet committed is
exactly what a run is most likely to be checking. **Under `--tree` the carve-out
does not fire** — there is no diff, and the tracked set is the scope.

**The `--changed` diff itself is committed changes only**, since step 3 resolves
it with `git diff --name-only <base>...HEAD`. So the untracked file this
protects is one the run was handed some other way, not one the diff produced.
Stated because *"tracked or not"* described a set the diff cannot yield.

**That case is also a privacy question, not only a noise one** — and it is
housekeeping rather than a defect-finding rule, with its own row in § Run
housekeeping. It would still bind if the noise were zero. Transcripts and
session state are the user's own conversations, and a secrets scanner pointed
at them reports their contents back, which is not what anyone asked for.

**It fires on the paths a project's own agent state occupies and on nothing
else** — under this machine that is `projects/`, `todos/`, `shell-snapshots/`
and `statsig/` beneath the config root. Name the paths in the report. A category
word like *transcripts* is drawn differently by two runs, which is the shape
this skill refuses twice elsewhere.

### 4. Invoke, with the measured calibrations

**A command's FLAGS are the calibration. Its PATHS are step 3's resolved
scope**, substituted per tool. **Scope: the tools this skill invokes with its
own command line, and never a project's own analyser**, which step 3's
mirror-image rule already exempts because it is scoped by its own config. The
roots below are illustrative, not fixed —
under `--changed` these commands take the changed files, and a project with no
`src/` directory gets its own layout rather than an empty run.

**The C++, Python, YAML and shell entries live in the three language files
step 2 reads** (§ Procedure's *Detail read on demand*). A citation of step 4's
calibrations or floors reaches them, and every rule in this step binds them.

- **cppcheck, clang-tidy, clazy (`clazy-standalone`), and clang-tidy and clazy
  on a project with a GCC precompiled header** — `references/lang-cpp.md`, read at step 2. **Read
  it now if step 2 did not and one of those tools is about to run.**
- **ruff, mypy / pyright, bandit** — `references/lang-python.md`, read at step
  2. **Read it now if step 2 did not and one of those tools is about to run.**
- **semgrep** — `--json --timeout 60 --metrics=off --config p/security-audit`
  plus one language pack. **`p/cpp` is a 404 on the registry — never include
  it. `p/c` errors on every C++ header** (`explicit`, `const`-after-name),
  yielding zero findings and N errors. For C++, `p/security-audit` alone.
  **Never chain three or more configs on one invocation** — it duplicates
  header sections. Run each and concatenate.

  **Pass step 3's files as explicit paths, never a directory.** A directory
  walk drops `tests/` and `test/` by semgrep's default ignore, says so only in
  its summary, and `--include` does not bring them back. Explicit paths are
  scanned (semgrep 1.161.0, 2026-12-04).

  **Which language pack every other language gets is NOT decided here.** No
  mapping from a step 2 language signal to a semgrep pack exists anywhere in
  this skill. Nothing checks the choice, so it is recorded rather than
  papered over: **semgrep's tool line names the pack that was used.** That is
  what lets two runs on one tree be compared. § The method item 3 carries the
  other recorded unverifiabilities.

  **`--timeout 60` and `--metrics=off` are not calibrations** — wall-clock and
  telemetry, with their own § Run housekeeping row. The timeout fires on
  **every** run, a full `--tree` sweep included, which is stronger than
  `--quick`'s cap. **So a rule that timed out is named on semgrep's tool
  line**: `--timeout` abandons individual rule/file pairs and still exits 0, so
  without that line a timed-out rule and a rule that found nothing are the same
  output — § A crashed tool's failure, reintroduced inside a calibration.
- **gitleaks** — the invocation is `references/gitleaks-pattern.md`'s, and it
  is stated only there. **Without
  `--report-path`/`--report-format` only a summary line prints and every
  individual finding is lost.**
- **yamllint, shfmt** — `references/style-tools.md`, read at step 2. **Read
  it now if step 2 did not and either tool is about to run.**
- **eslint** — **take its default formatter.** Measured 2026-08-15: `-f unix`
  exits 2 with a one-line *"the unix formatter is no longer part of core
  ESLint"* message and zero findings, where the default run on the same tree
  exits 0 clean. A formatter flag that a major version dropped turns a clean
  tool into an apparent crash, and the failure is in the reporting layer rather
  than in anything analysed.

  **The general shape, and its scope: any tool whose non-zero exit carries a
  single line of output and zero findings.** That line is a tool complaint —
  **do not file it as a finding**. It is **forbidden from removing the tool's
  line from the report**: the tool still reports as `crashed` or as completion
  not confirmed, per § A crashed tool. Not filing the line and not reporting the
  tool are different acts, and only the first is meant.
- **typos** — **`mis` occurring as a hyphenated prefix (`mis-<word>`) is a
  standing false positive.** Fires on every project; **forbidden from firing on
  a bare `mis` token**, which is a real typo for `miss` and a defect the tool
  decided. The measurement below licenses the prefix form only. Measured 2026-08-14: 10
  of 16 findings on this repository were `mis` inside a hyphenated prefix —
  `mis-specified`, `mis-genre`, `mis-cut`, `mis-stated`. Calibrate it out
  rather than re-reading it every run.

  **Match on the source character after the token, never on the message.**
  Measured 2026-08-24: `mis-specified` and a bare `mis` produce the identical
  diagnostic — same rule, same text, same column, same three-character span.
  So a message-keyed suppression removes both, which is the bare-token defect
  disappearing.

**Per-project calibration anchors** — measured per-project flag sets, and which
tools a given project's own analyser already covers:
`references/calibration-anchors.md`.

**Many of step 4's calibrations, its language files' included, are inherited
from `/audit` and carry no date, and the test is per line rather than a
list.** **An UNDATED calibration is dropped
on one contrary run** — it misfired on a real tree. **A DATED one is refuted
only by a counter-measurement.** Dating one as it is re-confirmed is the way
this list improves.

**Both bind whoever EDITS `SKILL.md` or a language file, and neither fires on
a run.** Dropping or dating a calibration is an edit, and `allowed-tools` grants no `Write`. **What
a RUN does with a contrary observation is report it** — on the tool's own line,
naming the calibration and what was seen — and that line is where a later editor
finds the evidence. **Whether an observation is contrary to a calibration is a
JUDGEMENT and stays one** — nothing checks it. The line names what was seen, so
a later editor can judge it again.

**The membership used to be enumerated here and the enumeration went stale
within a day** — it named eslint as the one dated calibration while `shfmt`
carried two dates, `typos` one, and eslint's own line another. A run holding a
contrary observation could not tell which bar applied to it. **The test carries
its own scope; a list of which lines it covers does not.**

Workflow, Python, shell and typo families — invocations, overlap warnings and
false-positive notes: `references/extra-tools.md`.
**Those invocations are calibrations too**, and this section's bar applies to
them.

### 5. Run independent tools in parallel

`Bash` with `run_in_background: true`, one literal session id per run.
Mechanics, output capture and id minting:
`references/parallel-runs.md`.

**"Independent" means read-only.** Anything that builds, writes into the tree,
or regenerates a file another tool reads runs **serially** — a `Makefile
audit:` target that rewrites `compile_commands.json` under a concurrent
`clazy` is the case this exists for. **That constraint is a PURPOSE rule and
sits outside § Run housekeeping's *Parallel dispatch* row**, which covers the
dispatch itself: remove the serial requirement and a tool analyses a file
another tool is rewriting, so defects it could have decided go unfound. Stop condition 3's re-run is always
foreground.

**The fixed tools that write into the tree, and so run serially:** `cargo
clippy` (builds into `target/`), `ruff` (`.ruff_cache/`), `mypy`
(`.mypy_cache/`), and `tsc
--noEmit` where the project's `tsconfig.json` sets `incremental` or `composite`
(its `.tsbuildinfo`). Every other fixed tool in step 2's table is read-only on
the invocations step 4 gives it; `eslint` writes `.eslintcache` only with
`--cache`, which step 4 does not pass. Checked 2026-09-28 against step 4's
invocations. A tool gaining a cache or build-dir flag in step 4 or its language files joins
this list.

**Read-onlyness is decidable for the fixed tools and NOT for a project's own
analyser**, which is arbitrary code — nothing outside `tools/audit/audit.py` or
a `Makefile audit:` target says whether it writes into the tree. **So step 2's
last row runs serially, always.** No field in `references/config-fields.md`
expresses read-onlyness, so a config cannot declare it — and inventing a
declaration nothing parses would be the undecidable escape hatch this paragraph
was written to close.
Serial is the safe direction, and the parallel dispatch keeps its value for
every tool that is decidably read-only. Recorded here as a third
unverifiability rather than left silent; § The method item 3 carries two more.

**`mcp__ants__audit_run` runs steps 2 to 5 server-side** and returns one
envelope plus a SARIF path, instead of N raw tool outputs. **Prefer it only
where its per-tool invocations are known to carry § 4's calibrations** — it
owns step 4 when it runs, and an implementation that drops the `p/cpp` ban or
ruff's `--select` produces a different sweep under the same name. **The
PREFERENCE is housekeeping and carries a row; the CONDITION on it is not.**
Remove the condition while the verb stays granted and the route drops step 4's
floors, which changes what the sweep finds. Where that
cannot be inspected, run the tools directly. **Say which route the run took.**
**Checking that condition needs the language files of every row this project
selects; read any step 2 has not.**

**Its tool set is a subset of step 2's table.** Read the verb's `tools` enum,
and treat every tool step 2 selected that is absent from it as still owed a
line under § A crashed tool — run it directly, or report it. Auto-detect also
omits `mypy` unless it is named. **The verb's own skip reasons are not on that
closed list.** `not_file_scoped` and `no_changed_files_for_languages` map to
`analysed zero files`. **Any other skip reason the verb returns maps to
`completion not confirmed`**, quoted verbatim beside it — never to a reason on
the closed list that was not what the verb said. An unmapped reason would leave
a tool with no honest line, which the list exists to prevent.

**A full-tree sweep can outlast the MCP request timer and report a transport
failure for a run that completed server-side** — pass `async: true` and poll
`audit_poll`, or read `last_audit_summary`.

**It does not aggregate.** Every raw finding comes back, so step 6 is still
yours.

### 6. Aggregate on concentration, not on volume

**Aggregation summarises and never omits.** Every tool-decided finding stays in
the report; grouping changes how it is presented, not whether it is there. A
`top-K` that drops the tail would fail the Purpose sentence's own clause —
*found by the tool* — by discarding what the tool decided.

**That rail is a PURPOSE rule and sits outside § Run housekeeping's
*Aggregation* row**, which covers grouping and presentation only. Without it a
finding the tool decided never reaches the report. `config-fields.md` § sibling
`aggregate.py`'s raw-count-in-equals-count-out check is the same rail enforced
against a project's own script, and it is a purpose rule for the same reason.

**Trigger: one rule id accounts for a third or more of ITS OWN TOOL's
findings, with a floor of 5 hits.** `> 200` findings across the whole run
stays as a backstop for a sweep both large and flat. Numbers rather than
*dominating*, so the trigger can be checked. **Raw count is the weaker
proxy** — reported 2026-08-06.

**Per-tool is the denominator, and naming it is a fix rather than a
clarification.** The rule said *the run's findings* and the falsification note
below computed against one tool's, so the two disagreed and both readings were
available. They give opposite answers: measured 2026-08-15, `zizmor`'s
`unpinned-uses` was **17 of that tool's 25** — a clear trigger — and **17 of
the run's 132**, which is not. Whole-run is also the wrong question: it lets
one noisy tool's volume suppress aggregation on every other tool in the sweep.

**The floor was 20 for about an hour and the first run falsified it**: `typos`
returned 16 findings of which 10 were one rule, 62% of that tool's output, and
the trigger did not fire. A floor above a small sweep's whole size can never
fire on it.

**Rule-id grouping on the per-tool trigger. Directory grouping ONLY on the
`> 200` backstop**, which is the one case where no rule id dominates by
construction. Offered as a free alternative it had no trigger, no denominator
and no floor, so two runs over one tree could present the same findings two
ways.

```
[N findings grouped into K rules; the largest is <rule>, M hits]
[N findings grouped into K directories; the largest is <dir>, M hits]
```

### 7. Apply the recorded calibration

Match raw findings against the project config's suppressions and the ledgers
below. **Matching only.** Record shape and precedence:
`references/falsepos-ledger.md`. **Reading a ledger is this skill's; WRITING
one is `close-findings`'** — § Not its job draws the line, and the reference
file describes both halves.

**A tool-decided finding is recorded in the fingerprint ledger, never the prose
one.** *(That binds whoever WRITES a record, which is `close-findings`', and it
fires on no run of this skill. Step 7 matches against both ledgers — the prose
one on the narrower key the next bullet states.)*

- **`.audit_cache/learned-fp.jsonl`**, with `.audit_allowlist.json` —
  fingerprint-keyed on rule + file + message, written by `audit_dismiss`.
  **The tool-finding ledger**, and the one this step's findings can match.
- **`.ants_review_falsepos.jsonl`** — a reviewer's prose claim, written by
  `audit_falsepos_log`, whose own description says it **suppresses nothing in
  `audit_run`**. Matchable only where a record carries `tool` + `rule`.
  **A record without them still annotates**: where its `claim` holds a
  finding's rule id and file path, the finding stays actionable and carries
  *"recorded false: <claim>"*. Line numbers drift, so they are not matched.
  On Ants Terminal, 2026-12-03, eight findings were re-verified by hand that
  such records had settled.

**The step-5 routes apply this differently.** `audit_run` defaults to
`suppressions: "auto"` and applies the fingerprint ledger server-side, so its
envelope arrives filtered. **The direct route applies both ledgers here**;
*"not applied"* is not a calibration line it may write.

A finding that matches is moved out of the actionable list and counted. **On
the `audit_run` route the run did not perform the match**, so the count is
whatever the envelope reports; where it reports none, the calibration line says
the count is unavailable rather than giving a zero.

**A finding that does not match is reported as-is.** Do not rank it, grade it,
or decide whether it is worth fixing. That is `review-code`'s.

**Scope: a severity, rank or priority THIS RUN would assign.** It is forbidden
from firing on one the tool itself decided — bandit's threshold line, zizmor's
own severity counts, step 6's largest-rule line. Those are what the tool
decided, which the Purpose sentence puts in the report by construction.

### 8. Report

- **Where ONE RULE dominates the findings — step 6's per-tool trigger, a
  third or more of its tool's findings with a floor of 5 hits — report the
  class and name `suppressions_doc` as its answer. Do not walk it finding by
  finding.** Measured
  2026-09-26: a tree returned about 1,400 tool false positives across twelve
  rules, and the per-finding dismissal route was unaffordable at that scale while
  the one-line-per-class route existed only in `references/config-fields.md`,
  where nothing sent the reader. **Spot-check three hits in such a rule**, and
  record one line per class. *(Which hits to read, and what they show, is a
  JUDGEMENT and stays one — nothing checks it.)* **The real defects were in the rules with one to
  three hits** — a rule with hundreds is usually a tool misread, such as a
  framework-specific check on a project that does not use it.
- **vulture is sorted by `tools/vulture-triage.py` before this rule applies**
  (`references/extra-tools.md` § Python). Its DEAD and STALE rows are
  reported one by one; only its REGISTERED and ELSEWHERE piles may be classes.
- **The resolved scope**, and **every narrowing that applied** — § Not a
  coverage claim owns the list, and the project config's preset or per-tool
  disablement is the one a reader has no reason to suspect. Naming two
  mechanisms here left that one on each tool's line and nowhere in the line the
  reader looks first.
- **The resolved config path**, or `no project config found`.
- **One line per applicable tool**: its findings, `0 findings (clean)`, or the
  reason it did not run. Include which exclusions applied to it, and whether
  completion could be confirmed. **It does not fire on `--dry-run`, whose
  deliverable is the plan, nor on the scope-resolved-to-nothing stop.** In both,
  an installed tool did not run and no member of § A crashed tool's closed list
  fits, so the bullet would demand a line whose three permitted contents are all
  unavailable.

  **What a `--dry-run` owes across the whole procedure is the plan and nothing
  else**: § What it must answer's questions 1 and 2, the resolved scope, the
  tools probed and their install state. Every other report duty in this skill is
  switched off by it. Said once here because the exemption had been acquired
  section by section, so a section nobody thought about had none.
- **The language signals found in the tree, and any language that matched no
  table row** — § The method item 3's mitigation, and the only place a closed
  table's gap becomes visible. **Build the gap list from the extensions
  actually present in the resolved scope, not from a second list of
  manifests.** A manifest list is a closed list checking a closed list, so a
  language named in neither stays invisible — measured 2026-09-01 (CFG-0286)
  on a project of shaders, where the catalogue holds no GLSL analyser and the
  gap reached the report only because its author noticed. An extension census
  of the files the run resolved is one command, it is bounded by the scope
  already settled, and a language cannot be absent from it while being
  present in the tree. **Scope: extensions carrying source.** A format no
  analyser class exists for — `.md`, `.txt`, `.json` and their kind — is not a
  gap and gets no line; listing them all would bury the one that matters.
- **The findings**, grouped by tool. **Semgrep's JSON `extra.lines` holds only
  the first line of the matched span**, or the text `requires login` when
  semgrep is not logged in — read `start.line` to `end.line` yourself.
  That clause traces: the tool decided a *span* and serialised one line of it,
  so reading it back recovers what the tool decided rather than adding
  anything. **The general three-lines-of-context habit does not trace** — it
  serves the next reader's ability to judge, which is `review-code`'s and
  `close-findings`' work, and it has its own § Run housekeeping row.
- **The calibration**: how many findings it moved out, and against what.
- **Config recommendations**: tools worth installing, and **path or directory**
  exclusions worth making permanent, on this run's own noise counts. *(Deciding
  that a tool is worth installing, or an exclusion worth making permanent, is a
  JUDGEMENT and stays one — nothing checks either, and the noise counts anchor
  the second half alone.)*
  **Forbidden from recommending the suppression of a rule id, or of any
  individual finding.** *"Suppress `ruff B008` project-wide"* is a severity
  judgement wearing a config flavour — it belongs to `review-code`, and the
  record of it to `close-findings`' ledger. A labelled housekeeping rule still
  owes its scope, and this one is a short step from the merit call the whole
  skill refuses. **When to recommend authoring a project config at all, and
  where to put it**: `references/authoring-config.md`.

## Run housekeeping — useful, and NOT purpose rules

**Labelled as a group** because they do not trace to the Purpose sentence.
Remove any of them and every defect a tool can decide is still found by a tool.

| Rule | Where it lives | What it actually serves |
|---|---|---|
| `--quick` and its 60 s caps | § Arguments | Wall-clock on a routine sweep |
| `--dry-run` | § Arguments | Checking the plan before spending a run |
| `argument-hint` | Frontmatter | Caller discoverability at the prompt. `name` and `description` are not in this row — without them the skill is never invoked |
| The install hint on a missing tool, and the install command § Stop conditions' *no tools detected* case suggests | Step 2, and § Stop conditions | The *next* run's setup, not this one's answer |
| Not scanning transcripts and session state | Step 3 | The user's privacy — it binds even where the noise is zero |
| semgrep `--timeout 60` and `--metrics=off` | Step 4 | Wall-clock, and telemetry |
| Parallel dispatch | Step 5 | Wall-clock |
| Preferring `audit_run` to N raw outputs — **the preference itself, not the calibration condition on it, the still-owed-a-line rule, or the say-which-route line** | Step 5 | This run's own token cost |
| Aggregation — the grouping and presentation half only, **including a project's own `aggregate.py` substitution**. Not the never-remove rail | Step 6, and `references/config-fields.md` | The reader's attention, and this run's token cost |
| Source context on a finding — the general habit, not the semgrep read-around | Step 8 | The next reader's ability to judge a finding |
| Config recommendations | Step 8 | The *next* run's setup, not this one's answer |
| The whole of `references/authoring-config.md` | That file | The *next* run's setup — it is this table's *Config recommendations* row expanded |
| `calibration_anchor` printing, and the baseline apparatus that produces one — developing it over 2–3 runs and storing it | `references/config-fields.md` and `references/calibration-anchors.md` | Comparison across runs |
| The `vulture` whitelist, generated and committed | `references/extra-tools.md` | The *next* run's noise floor |
| Dropping `pip-audit` when runtime is tight | `references/extra-tools.md` | Wall-clock |
| § Investigated and rejected, **the verified-version note, and the `typos`-over-`codespell` justification** | `references/extra-tools.md` | The tool set's provenance |
| Killing a runaway scan — the kill itself, not the line it owes | `references/parallel-runs.md` | Wall-clock |
| The no-MCP `Bash` append recipe, the `rationale` field rule, **the record-shape fields no run reads (`lane`, `logged_by`, the project-document precedence), and the read-the-language-standard rule before a dismissal** — the write-side half of the ledger | `references/falsepos-ledger.md` | `close-findings`' record, pending the move to that skill; the one non-tracing rule this skill *could* execute, since `Bash` is granted |
| The `git check-ignore` step before writing a config | `references/config-fields.md` | The *next* run's setup |
| The reference-template sentence | `references/calibration-anchors.md` | The *next* run's setup, the same service as the row above |
| The whole file | `references/rationale.md` | A later editor's ability to tell a rule that earned its place from one that sounds right |

**Session id minting was in this table and is not any more; it traces.** Each
`Bash` call is its own shell, so `$$` differs per call — without one hardcoded
id the file a tool writes is not the file the orchestrator reads, and what the
tool decided reaches nobody. `references/parallel-runs.md` states the same
conclusion at its own copy of the label.

**A new rule of this kind needs its own justification and does not inherit
theirs.** **This binds whoever EDITS the skill and never fires on a run.**
**Scope: any rule in this SKILL, reference files included, that does not trace
to the Purpose sentence, wherever it is written.** Adding one means
adding its row here, with where it lives and what it serves. Not one of the
rows above lives in this table — a scope of *additions to this table* would
have excluded every member of it.

**It read *"any rule in this file"* until 2026-08-15. That was the run's
strongest finding: all three lanes hit it independently.** The seven
`references/` files hold non-tracing rules of exactly these kinds. The scope
stopped at this file's boundary. So none of them could be labelled. Every one
of them read as an unlabelled rule that traces to nothing.

## Stop conditions

- **No tools detected** — every tool step 2 probed is not installed. The
  `Always` row selects three tools on every project, so no other state reaches
  this stop. Name everything probed and stop. Suggest one install
  command (declared housekeeping — the Step 2 install-hint row names this stop
  condition too). *(Which tool's install to suggest is a JUDGEMENT and stays
  one — nothing checks it.)* **Do not report "clean"**; nothing was checked.
- **Scope resolved to nothing** — `no base; scope not resolvable`, or an
  explicit `--changed` with `0 files in scope` (§ The two scopes, step 3).
  Report the stop and answer § What it must answer's questions 1 and 2 only,
  as `--dry-run` does. **No tool owes a did-not-run reason**: § A crashed
  tool's closed list holds none that fits, and inventing one is the misleading
  line that section forbids. **Do not report "clean"**; nothing was checked.
- **A project's own analyser errors** — surface its stderr; never bury it.
  Scope: a script this skill invoked from step 2's last row. It never fires on
  a CI gate script, which § Not its job removes from this skill entirely.
- **A tool's output file is 0 bytes after it exits** — re-run that one
  synchronously in the foreground. **Fires once per tool.** Check the tool's
  known empty-result form first (`[]`, an empty SARIF run); a legitimately
  clean tool is not a crash. **A second 0-byte result is reported as a crash on
  that tool's line, not re-run again.**

  **Where a tool has no known empty-result form, that verdict is not
  decidable** — 0 bytes cannot separate *crashed* from *clean and silent*. It
  is reported as crashed because that is the safe direction, and **the line
  says so** rather than presenting a chosen default as an observation.
- **Every tool clean** — report clean, with each tool's line carrying its
  files-analysed and error counts, and **naming any tool whose completion could
  not be confirmed**. *"Lines that prove each one ran"* was the wording, and it
  asserted as decidable exactly what § The method item 3 records as not. **A run
  with any unconfirmed tool is reported as clean-with-unconfirmed-tools, never
  as clean** — this is the one place the skill states a verdict for the RUN, so
  it is the one place the hedge cannot be dropped. **Scope: the run's own
  verdict, and never a per-tool `0 findings (clean)` line**, which step 8
  requires and § Arguments assumes.

## Never chain

**This run chains into nothing at all.** Not a fix, not the roadmap, not
`review-code`, not `close-findings`, and not `review-tests` or
`check-dependencies` — those four are instances rather than the list. The report
is the deliverable.

**Naming an owner is a pointer for the CALLER, never a handoff this run
performs.** That holds for every owner § Not its job names, `close-findings`
included — it was the one a run would most plausibly chain into, and the one the
prohibition had left out.
