# Extra tool families — detection, invocation, overlap

Loaded by `check-code` **step 4**, which cites it, and by nothing else.
Everything here is free/OSS and was installed and smoke-tested on this machine
— the first batch 2026-08-04, then `hadolint`, `sqlfluff` and `CodeChecker` on
2026-08-14 (ROADMAP CFG-0106). **The version column is what was verified, not
what the docs claim**, and every tool below resolves on `PATH` today.
*(Declared housekeeping — the tool set's provenance, the same service
§ Investigated and rejected's row names. No run acts on it.)*

**Scope, and it decides what this whole file can do: these are invocations and
calibrations for tools STEP 2 ALREADY SELECTED. This file selects nothing.**
Step 2's table is a closed list, so a tool named here that no signal row
selects cannot enter a run except by being named at the prompt, and it owes no
report line. **The remedy for wanting one is a step 2 row, never a paragraph
here** — which binds whoever EDITS that table and never fires on a run. As of 2026-08-15 that is `pinact`, `deptry`, `pip-audit`, `trivy`,
`scan-build`, `CodeChecker`, `codespell` and every tool in § Investigated and
rejected. **This said *"steps 2 and 4"* until 2026-08-15**, which read as
though the file fed detection; step 2 has never cited it.

**Read the overlap notes before adding a tool to step 2's table.** Three of
these duplicate something already in the pipeline, and a second scanner over
the same database costs a triage pass without finding a new class of defect.
**Scope: this binds whoever EDITS that table. It never fires on a run** — a
run's only route to a tool outside the table is § Arguments' named tool list,
which runs it regardless.

**Every path in the invocation blocks below is a placeholder for step 3's
resolved scope, substituted per tool.** A bare `.` or a bare root is what step
3 names as *not scoped, whatever this section says*; it is written here because
a reference file cannot know the tree.

**`eslint` and `tsc` are deliberately NOT installed globally** — see `check-code`
step 2's node-resolution rule. Installing them would make the probe pass and
the run worse.

**Scope: this binds whoever PROVISIONS this machine. It never fires on a run**
— the same scope the overlap-notes rule above carries. No run can obey or
breach it, and no run may install anything. **It is not licence for a run to
act**, in either direction.

---

## CI workflows — the biggest uncovered surface

Nothing in the base pipeline understands GitHub Actions *semantics*. semgrep
pattern-matches, gitleaks reads regexes, trivy scans dependencies and IaC — none
of them model expression contexts, trigger types or permission inheritance. On a
project set where every repo has workflows, this is the largest gap.

| Tool | Ver | Catches |
|---|---|---|
| `actionlint` | 1.7.12 | Workflow **correctness**: expression type errors, invalid `with`/`env` keys, job-dependency cycles, bad cron/glob, invalid runner labels. Pipes every `run:` block through **shellcheck** — shell bugs inside YAML that `shellcheck` alone never sees, because it is not looking at `.yml`. |
| `zizmor` | 1.29.0 | Workflow **security**: `template-injection` (attacker-controlled `${{ }}` reaching a `run:` block), `excessive-permissions`, `dangerous-triggers` (`pull_request_target`), `unpinned-uses`, `impostor-commit`, `cache-poisoning`, `secrets-inherit`. |
| `pinact` | 4.1.1 | Action **version drift** — the one tool that automates `standards/dependencies.md` § 5's check-don't-wait sweep for `uses:` pins. (This cited "global rule 5a" until 2026-08-14; rules 1-5 were retired on 2026-08-12 and there was never a 5a.) `-check` reports every `uses:` pinned to a mutable tag or behind its latest release. |

```bash
# $scratch: the run's scratch folder (parallel-runs.md § Output capture).
actionlint -format '{{json .}}' > "$scratch/audit-actionlint.json"
zizmor --format json --no-progress .github/workflows/ > "$scratch/audit-zizmor.json"
pinact run -check                      # network: GitHub API, rate-limited without a token
```

**Verified on a project (2 workflows): zizmor returned 22 findings — 2 HIGH,
4 MEDIUM, 9 informational, 7 self-suppressed.** Real output, not a dry run.

**actionlint does NOT flag stale-but-valid versions.** `actions/checkout@v4`
with `v5` released is silent. That is `pinact`'s job, and the two are not
substitutes.

**Neither covers stale runner images** (`runs-on: ubuntu-22.04`). No linter
does, as of this research. **So it is NOT this skill's** — the rule said it
"stays a grep", and a grep written by the reviewer is the reviewer deciding,
which is what the Purpose sentence exists to prevent. It is the version
question no tool decided, and `check-dependencies` names runner images in its
own scope. Moved there 2026-08-15.

## Python — three genuinely new classes

| Tool | Ver | Catches, and why ruff does not |
|---|---|---|
| `vulture` | 2.16 | **Whole-program dead code** — an unused module-level function, class or method. Ruff's F401/F841 stop at unused *imports* and unused *locals*; nothing else does reachability across files. |
| `deptry` | 0.25.1 | **Dependency declaration hygiene** — declared-but-unimported, imported-but-undeclared, transitive-imported-directly. A different class from CVE scanning: this is what breaks on a clean install. |
| `pip-audit` | 2.10.0 | Known CVEs in dependencies, from the PyPA Advisory DB + OSV. |

```bash
vulture src/ --min-confidence 80       # below 80 is unusable on dynamic code
deptry .
pip-audit --format json
```

**`vulture` is noisy on framework code** — Flask/Django/pytest register call
sites Python's dynamism hides, so decorated routes, fixtures, protocol methods
and operator overloads all read as dead. `--min-confidence 80` is the floor. **The CALLER generates a whitelist with
`vulture --make-whitelist` on a project's first run and commits it** — that
describes what happens after the report, and it fires on no run of this skill.
`Bash` is granted, so nothing mechanical stops a run doing it; that is why it is
said here rather than left to read as a step. **Declared housekeeping** — it
serves the next run's noise floor, not this run's answer, and it has a row.

**Sort vulture's hits with `tools/vulture-triage.py`** — `vulture … > out.txt`,
then `python3 <pack>/tools/vulture-triage.py --root <where vulture ran> out.txt`.
Never file the whole output as one decorator class: on a project (2026-12-08) that
hid 24 dead names among 662 hits. The script puts a hit with a registering
decorator, or a name pytest reads, in REGISTERED. It puts a name occurring once as a
whole word in the project's files (tracked or untracked, not ignored) in DEAD, and any other in ELSEWHERE. A DEAD row is a
lead, not a verdict; confirm each before reporting it as a defect. A decorator
the script does not know as a plain wrapper counts as registering, so read the
`decorators` field of `--json` when a REGISTERED pile looks too large.

**A vulture line run without `--min-confidence 80` is reported as partial**, on
its own tool line. **The missing whitelist alone is not partial** — it is
generated on a project's first run, so a whitelist-less project is the ordinary
state and would make every first run partial. That is the run-time form. The
old wording was *"never gate on vulture unfiltered"*, and this skill gates
nothing — no run could obey or breach it.

**`pip-audit` overlaps trivy** — both resolve to OSV-family data. It reads the
*installed environment*, catching transitive deps trivy's lockfile parse
misses. **Dropping it when runtime is tight is declared housekeeping and has a
row.** **Scope: it fires on no run.** No step 2 row selects `pip-audit`, so a
run includes it only when it is named, and a named list overrides `--quick`'s
drop set. Dropping it means not naming it.

## Shell and prose

| Tool | Ver | Catches |
|---|---|---|
| `shfmt` | 3.13.1 | Shell **formatting** — shellcheck finds bugs and has no opinion on layout. Independent parser (`mvdan/sh`), so it occasionally rejects syntax shellcheck accepts. |
| `typos` | 1.49.0 | Misspellings in code, comments, string literals, log messages, docs. Curated correction list, not a spellchecker — very low FP on identifiers and jargon. |
| `yamllint` | 1.38.0 | Non-workflow YAML: duplicate keys, indentation, structure. A layer below actionlint. **Where workflows are the only YAML it is not skipped.** Step 3 scopes it to nothing, and it reports `analysed zero files`, which is on the closed list of permitted reasons. *"Skip where workflows are the only YAML"* was not on that list, so the tool had no honest line. |

```bash
shfmt -d .                             # -d = diff only, never -w in an audit
typos --force-exclude --format json
# --force-exclude is REQUIRED when passing explicit paths: the project's
# _typos.toml extend-exclude is honoured only on a directory walk, so a file list
# silently bypasses it. Measured 2026-09-26: 13 hits became 45 on the --changed
# route. Reported by two sessions.
yamllint -f parsable .
```

**`typos`' JSON `byte_offset` counts from the start of its line, not the
file** (typos 1.49.0, 2026-12-04). Read the character after a token at
`line_num` plus that offset.

**Verified: `typos` found 6 real misspellings in a project on first run**,
including `restat`→`restart` in two build files. Zero configuration.

**`typos` over `codespell`:** faster (Rust), lower false-positive rate, and
measurably corrects more real typos despite the smaller dictionary. *(Declared
housekeeping — provenance for the `codespell` row in § Investigated and
rejected, which carries that service. It selects nothing, and no run can reach
`codespell`.)*
`codespell` is in § Investigated and rejected and in no step 2 row, so no run
can reach it. **The substitution is an edit to step 2's table — it binds whoever
edits that table and never fires on a run — and its trigger is a committed
`.codespellrc` or a `[tool.codespell]` section** — not *"an
existing suppression file makes switching costly"*, which two runs could
answer differently.

## Dockerfiles and SQL — added 2026-08-14

Both signals became live on this machine and neither had a tool. Installed and
smoke-tested against real files the same day (ROADMAP CFG-0106).

| Tool | Ver | Catches |
|---|---|---|
| `hadolint` | 2.15.1 | Dockerfile correctness and hygiene — untagged base images, `apt-get` without `--no-install-recommends`, `ADD` where `COPY` belongs, missing `WORKDIR`, root user. Pipes `RUN` bodies through **shellcheck**, the same trick `actionlint` plays on `run:` blocks. |
| `sqlfluff` | 4.3.0 | SQL that will not parse, and identifier hazards. **Layout rules must be excluded** — see below. |

```bash
hadolint --format json <every Dockerfile* and Containerfile* step 3 resolved>   # not the root one only
sqlfluff lint --dialect <d> --exclude-rules layout,capitalisation <path>
```

**`sqlfluff` is a formatter wearing a linter's clothes, and its default rule
set breaks this skill's own rule.** § Not its job drops a project's CI gate
scripts, and step 4 (`style-tools.md`) skips `shfmt` where no style is declared, on the same
ground: formatting is not bug-finding. sqlfluff unfiltered is
overwhelmingly `LT01` spacing complaints. **Measured on `a project`'s seven
migrations: dozens of layout violations by default, and exactly three findings
with `--exclude-rules layout,capitalisation`** — two `PRS` and one `RF04`.

**`PRS` is a parse failure, and this skill does not adjudicate one.** It means
sqlfluff could not read the statement, which is *either* real malformed SQL
*or* the dialect not modelling that syntax — and telling those apart is a
per-finding judgement, which is `review-code`'s. **So `PRS` is a rule-id
calibration: every hit is reported in its own bucket, labelled *parse failure
or dialect gap, not adjudicated*.** That is mechanical, applied by matching,
and it keeps the finding in the report. It read *"verify before reporting"*
until 2026-08-15, which made a reviewer decide whether a tool's output was
real. Both `PRS` hits above were
`CREATE INDEX IF NOT EXISTS … ON t(col)` under `--dialect sqlite`, which SQLite
itself accepts. **The dialect must be passed explicitly**; there is no reliable
detection, and sqlfluff's own warning ("Have you configured your dialect
correctly?") is the tell. **Nothing in this skill decides which dialect, and the
choice changes the finding set** — the measurement above is a wrong dialect
manufacturing `PRS` hits. **So sqlfluff's tool line names the dialect passed**,
which is what lets two runs on one tree be compared. Same treatment as semgrep's
language pack, and for the same reason.
**`hadolint` is near-zero-configuration and low-noise.** Verified on
`earlyoom/Dockerfile`: one finding, `DL3006` (untagged base image), correct.
It supersedes the "only if Dockerfiles are in scope" deferral below.

**`docker-compose*` matches step 2's signal and is NOT hadolint's surface** —
it selects the tool and the tool cannot read it. A compose file is `yamllint`'s.
**Where the only Dockerfile-row signal was a compose file, hadolint's line reads
`analysed zero files` and never `0 findings (clean)`.** Naming the case without
prescribing the line left the signal reading as covered, which is what this
paragraph exists to prevent. Step 2's row carries the same bound.

## GLSL shaders — added 2026-09-07

Step 2 had no shader row at all, so a shader-heavy project was covered by
nothing (ROADMAP CFG-0286). Trialled against a project's 92 shaders.

| Tool | Ver | Catches |
|---|---|---|
| `glslangValidator` | 16.5.0 | GLSL that will not compile — type errors, undeclared identifiers, bad swizzles, stage-illegal constructs. Khronos' own front end, so it is the reference parser rather than a third-party approximation. |

```bash
glslangValidator -S <stage> <each shader step 3 resolved>
# A Vulkan shader (push_constant, set=) fails without -V. -V writes <stage>.spv
# into the working folder, so pass -o /dev/null with it (2026-12-14).
# -I takes NO space: -I<dir>, never -I <dir>. With a space it fails per file with
# "-I<dir> include path must immediately follow option" -- which is a TOOL FAILURE,
# not a clean result, and step 8 must report it as one.
# A shader using #include ALSO needs GL_GOOGLE_include_directive declared, or
# glslc (which enables it by default). Without either, every such shader reads as
# tool-failed rather than as findings. Both reported 2026-09-26 from a live run.
```

**`-S` is not optional, and omitting it fails silently in the worst way.**
Handed a `.glsl` file with no stage, the tool prints its usage banner and
**exits 0**. Every file in the trial came back "pass" on the first run, having
been analysed by nothing — step 2's *a tool can exit 0 having analysed
nothing*, live. The no-op was proved by appending a deliberate type error to a
copy: silent without `-S`, caught and located with it.

**Derive the stage from the filename.** The common convention is
`<name>.<stage>.glsl` with a `frag`, `vert` or `comp` infix, and the extensions
`.frag` / `.vert` / `.comp` carry it directly. **A file whose stage cannot be
derived is reported as skipped, never guessed** — a wrong stage produces
stage-illegal-construct errors that are artefacts of the guess. **An
include-only file has no stage**: it is checked through the shaders that
include it, and its line says so.

**Calibration: 92 of 92 files classified, 92 clean, 0 errors, 0 false
positives.** A clean tree is a weak calibration on its own, which is why the
deliberate-error probe above is part of it rather than a footnote.

**`glslc` (Shaderc, 2026.3) is installed and is not proposed.** It compiles to
SPIR-V, so it answers the same question with a build artefact to discard;
`shaderc` and `glslls` are not installed here.

## C++ deep passes — opt-in, not default

Both need a build. **Neither enters a run except by being named at the prompt**
— § Arguments' named tool list is the only route, and no step 2 row selects
them. *Unattended sweep*, *release audit* and *chasing a class of defect* decide
nothing twice the same way, so none of them is the trigger.

- **`scan-build`** (installed, LLVM) — Clang Static Analyzer, path-sensitive:
  null deref, dead stores, leaks, division-by-zero on tainted values. Wraps the
  build: `scan-build cmake --build build/`. Single translation unit only.
- **CodeChecker** 6.28 (Ericsson, Apache-2.0) — **installed 2026-08-14**
  (`pipx install codechecker`); it was named here as an option and was not on
  the machine, so this row claimed coverage nobody had. Drives the same
  analyzer with **cross-translation-unit** analysis, so it traces a value
  across file boundaries. This is the only genuinely interprocedural static
  option here and the only one that catches "nulled in A, dereferenced in B".
  Needs `compile_commands.json`; CTU runs 2–5× a clang-tidy pass.
  **`CodeChecker analyzers` reports what it can actually drive** — verified
  here: `clangsa` 22.1.8, `clang-tidy` 22.1.8, `cppcheck` 2.21.0 and **`g++`
  16.2.0**, which is a compiler-warning pass nothing else in this pipeline
  runs. `infer` reports NOT FOUND and is rejected below on its own merits, so
  that line is expected rather than a gap.

**Moc-generated Qt code calibrates out**: `moc_*.cpp` and `*.moc` are a path
glob, which is a calibration by the skill's own definition. **The
template-heavy half does not** — it read *"budget triage"*, and triage is the
per-finding merit call this skill refuses, with no `Agent` tool granted to do
it with. That half is `review-code`'s.

## Investigated and rejected

**Declared housekeeping — it serves the tool set's provenance, and it has a
row.** No tool in this table runs, so none of it finds a defect. It is kept
because it stops a duplicate scanner being re-litigated every few months.
*"Revisit if gitleaks FP triage becomes the bottleneck"* and *"Add the row the
day one does"* both bind whoever edits step 2's table, never a run.

| Tool | Why not |
|---|---|
| `osv-scanner`, `grype`+`syft` | Same OSV-family data as trivy. Adding a second CVE scanner is duplicate coverage, not a new class. `syft` only if an SBOM artifact is itself the deliverable. |
| `trufflehog` | Verifies whether a secret is *live* — genuinely better triage than gitleaks. Costs an outbound API call per candidate and is AGPL. Revisit if gitleaks FP triage becomes the bottleneck. |
| `pylint` | Ruff covers most of it; the remainder is design smells at a well-documented noise cost. |
| `pyupgrade`, `radon`/`xenon`, `interrogate` | Absorbed by ruff (`UP`, `C901`, `D`). Adding them re-runs rules ruff already owns. |
| `safety` | Requires an account to run a local scan; database gated behind a paid tier. `pip-audit` does the job with no signup. |
| `codespell` | Superseded by `typos` above. |
| cppcheck MISRA addon | Free addon is MISRA-**C** only; MISRA-C++ needs paid Cppcheck Premium. Inapplicable to non-safety-critical Qt. |
| SonarQube CE, PVS-Studio, Coverity | Not free for this use: C++ removed from Sonar's free tier; PVS free only for non-commercial OSS by application; Coverity is cloud-submission with frequency caps. |
| ~~`hadolint`~~ | **Promoted 2026-08-14** — Dockerfiles are now in scope (two on this machine) and it is installed. See the section above. |
| `checkov` | Only if Terraform / K8s are in scope, and it overlaps `trivy config`. Nothing on this machine has either. |
| Infer | C++ is its weakest language and its buffer-overrun checker is deprecated. CodeChecker's CTU covers the same ground with less friction. |
| `qmllint` | Installed and zero-overlap, but no project in this set has `.qml` files. Add the row the day one does. |
