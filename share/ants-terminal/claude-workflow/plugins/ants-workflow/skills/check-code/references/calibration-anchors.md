# Calibration anchors — per-project audit baselines

Per-project flag sets, coverage notes, and raw / actionable / noise-rate
baselines for projects audited multiple times. Reference when comparing a new
run's results to "is this normal for this project?"

**Scope, and it decides what an anchor may do: an anchor supplies FLAGS,
COVERAGE NOTES, and pointers to a project's OWN artefacts — its `scope_file`,
its suppressions, its config path — for tools step 2 already selected. It never
substitutes for step 2's detection, it never decides that a tool runs or does
not, and it never itself supplies step 3 scope.** An anchor naming a project's
`scope_file` is pointing at where the exclusions live; an anchor listing
exclusions inline would be supplying them, which is the neighbouring
prohibition. A tool an
anchor names that no signal row selects is handled as § Arguments handles a
named tool no signal selected — it runs, and its line records that no signal
selected it. `trivy` below is the live case: it appears in no step 2 row.
Naming four tools for a project does not make them the set — `typos` is on the
`Always` row and still owes a line.

**A baseline is in raw / actionable / noise-rate and nothing else.** All three
are mechanical at step 7: raw is what the tools returned, actionable is what
the calibration match did not move out, the rate is the ratio. **A
`spec-needed` count is a disposition and is `close-findings`'** — it appears in
the RetroArch row below as a dated record of what that run found, not as a unit
this skill computes.

For new projects, these don't apply — let the project develop its own
baseline over 2–3 runs, then move it to `audit-config.json:calibration_anchor`.
**That counting is the caller's**; nothing on disk records a project's run
history.

**The baseline apparatus is declared housekeeping** — developing a baseline and
storing it finds no defect on this run; it serves comparison across runs.
`design.md` § Run housekeeping's `calibration_anchor` row names this file
alongside `config-fields.md`.

## Ants Terminal

Flags for cppcheck: `--library=qt`, per step 4's rule (`lang-cpp.md`), which fires here because
`CMakeLists.txt` names a Qt package. *(**Qt-aware** was the wording and it names
no flag set of its own; step 4 decides the flag on a named artefact, and this
row restates rather than adds.)* Typical report: ≤ 5 actionable findings against
the project's prior baseline.

**`tests/audit_self_test.sh` is NOT run by this skill.** It tests the
analyser; it does not analyse the project's code, and § Not its job's exemption
covers a project's own static-analysis *entry point* — `tools/audit/audit.py`,
`scripts/audit.sh`, a `Makefile audit:` target. A file under `tests/` named
`audit_self_test` is on the wrong side of every marker that exemption uses.
Dropped 2026-08-15; it was listed here as one of four "default" tools with
nothing saying which side of the line it sat on.

**This row lists flags, not the tool set.** Step 2 selects: `semgrep`,
`gitleaks` and `typos` from the `Always` row, plus the C++ row.

**No baseline is recorded for this project yet.** A baseline is raw / actionable
/ noise-rate and nothing else, and none of the three has been measured here —
*"≤ 5 actionable against the project's prior baseline"* is an expectation rather
than a baseline. a project and RetroArch below carry all three. Stated rather than
left silent, so an absent baseline is not read as one this file omitted.

## a project 3D Engine

Project lives at `<author-machine>/<project>/` (the legacy encoded
memory path `-mnt-Games-Scripts-Linux-3D-Engine` predates the rename).

Its `tools/audit/audit.py` is step 2's last row — the project's own analyser.
`-t 2 3` is the patterns + git-diff tier pair, ~2s.

**It runs SERIALLY, always.** Step 5 sets that rule, and no config field can
declare the analyser read-only. `~2s` is evidence about cost, not
about whether the script writes into the tree while `clazy` reads it. This row
put it in the parallel batch on the timing observation alone until 2026-08-15.

**Tiers 1 and 4–6 are not dropped for being heavy.** *"Heavier"* is not on the
closed list of permitted reasons, so a tier skipped that way left the analyser
with no honest line. **Put the tier restriction in the project config**, where
the skip reports as `disabled by project config` and § Not a coverage claim
already requires it be named in the report's first line.

## a project (Flask)

- ruff — invoke as-is, no `--select` override, **where its own config sets a
  `select`.** A `[tool.ruff.lint]` table that selects nothing is not a
  selection, and step 4 (`lang-python.md`) adds the flag there too.
- semgrep: `p/security-audit`, `p/python` and `p/flask` — **three separate
  invocations, concatenated.** Step 4 forbids chaining three or more configs on
  one invocation, because it duplicates header sections. This row read them as
  one `+`-joined invocation until 2026-08-15, which was a live contradiction of
  that rule. Exclude `logs/ data/ database/ static/ __pycache__/`
- gitleaks: **no directory list here.** Step 3 derives its file list per run,
  so a frozen five-directory list would silently skip every directory added
  since this anchor was written and still report clean. `gitleaks-pattern.md`
  owns the mechanics. The recurring allowlist entries — `logs/`,
  `data/scraper_settings.json`, `data/psn_tokens.json`,
  `data/xbox_tokens.json`, and the Claude model-id sentinel in
  `templates/settings.html` — belong in the project's `scope_file` and its
  suppressions. **An anchor's allowlist entry names a PATH and never an
individual finding site** — no entry narrower than a file, and none narrower
than a directory in a `scope_file`, whose own shape is one subtree per line. The
model-id sentinel above is named as the file it sits in.
  **Authoring them is `close-findings`'; this skill reads them.**
- trivy: `requirements.lock` is parsed cleanly — 0 HIGH/CRITICAL observed
  2026-04-20. **`trivy` is in no step 2 row**, so it enters a run only by being
  named at the prompt, and its line says no signal selected it.

Baselines:
- **2026-04 (first):** 4 actionable / 421 raw findings. 99% noise from
  unscoped gitleaks + default-ruff style + Jinja-template XSS rules on
  admin-authored settings pages.
- **2026-04-20 (second, post-v2.77.10):** 0 actionable / 51 raw. 100%
  noise — every SQL f-string is guarded by `safe_column()` or `column_map`
  lookup; template XSS rules fire on admin-authored settings (out of scope
  per the admin-attacks-self threat model); `debug-enabled` is gated by
  `RETRODB_DEBUG`; MD5/SHA1 are remote-API contract hashes (RetroAchievements,
  ScreenScraper).

## RetroArch (milnet01 fork, ~1.56M LoC, ~1620 in-scope C/C++ files)

The project ships a complete project-side audit config at
`docs/private/audit/audit-config.json` — **probe for it via step 1 and use
it.** The config pins:
- cppcheck: XML output, jobs=4
- clang-tidy: bugprone + clang-analyzer security/unix/core, requires
  `bear -- make` for `compile_commands.json`
- semgrep: **`p/security-audit` alone.** The config pins `p/c + p/security-audit`
  and **step 4 overrides it**: `p/c` errors on every C++ header (`explicit`,
  `const`-after-name), yielding zero findings and N errors, so C++ gets
  `p/security-audit` alone. This row reproduced the config's pin until
  2026-08-15, which was a live contradiction of that rule. **The pin is a
  project-side config defect and this anchor does not reproduce it** — a rule
  binding whoever EDITS this file, and firing on no run. Fixing the project's
  config is the project's.
- gitleaks + trivy: the config's presets put them in `all` only. **That is a
  narrowing and it reports as one** — each gets a line reading `disabled by
  project config`, and § Not a coverage claim counts a config preset among the
  three narrowings. *"Demoted"* named no line at all.

Sibling `aggregate.py` consumes cppcheck XML / semgrep JSON / ruff JSON,
applies the scope prune from `scope.txt` (~24% of the tree — vendored deps,
console-only ports, irrelevant shaders), and applies the FP-class drop catalog
from `suppressions.md` (location_drivers OOB NULL-terminator FP, gfx_thumbnail
stack-array, JNI missingReturn cluster, push_entry ownership-move, semgrep
double-free cluster, S11 identicalInnerCondition pending-strip).

**Both of those are step 7 calibration matches, not aggregation.** The script
may group and count and may never remove — `config-fields.md` § sibling
`aggregate.py` owns the rail. So what it drops is reported with its count and
what it matched against, and the raw count in equals the count out. **This is
the anchor that made the rail necessary**: the script's own smoke test reads
*9 raw → 5 dropped → 4 surviving*.

**`cppcheck --max-configs=1` on `materialui.c`.** A conditional calibration
with its own trigger, not part of the baseline below. Observed 2026-04-25.
**Nothing decides when a translation unit has timed out** — step 4 (`lang-cpp.md`) passes
cppcheck no timeout, and `--quick`'s cap is per tool rather than per unit. So
the trigger is the named file, and a run reaching for the flag elsewhere is
making a judgement nothing checks.

Baseline 2026-04-25: **24 actionable / 660 raw** (96% noise rate); cppcheck
partial at 449/450; clang-tidy not run on the baseline (compile_commands.json
hadn't been generated yet — now is). *12 spec-needed* was recorded that day and
is a disposition rather than a unit this skill computes; kept as a dated record
of that run. Project's
roadmap and per-bundle history at `docs/private/ROADMAP.md`; subsystem
partition for `review-code` at
`docs/private/audit/indie-review-partition.md`.

**Use as the reference template when authoring a project-side config for any
other project — see `authoring-config.md` (sibling).** *(Declared housekeeping,
service the next run's setup — the same footing `check-code` `design.md` § Run housekeeping
gives that whole sibling file. Authoring a config finds no defect on this run.)*
