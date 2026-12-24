# Project-side audit config — field semantics

Loaded by `check-code` step 1 when a project-side config file is found at one of
the probed paths. The orchestrator parses the file as JSON and treats each
field below as authoritative, replacing the corresponding step's defaults.

**Authoritative has two limits, and they are absolute.** It does not reach
step 4's three per-tool floors, stated under `tools.<name>` below. And it does
not reach step 3's two exclusion rails — no set may drop a file in the
`--changed` diff, or a directory holding a tracked file a step 2 signal
matches (step 3 reads it against `git ls-files`). A reader of this file
alone would otherwise get no signal that any field is bounded.

## Probe paths (step 1)

| Priority | Path | Convention |
|---|---|---|
| 1 | `docs/private/audit/audit-config.json` | "private docs" — fork-internal; run `git check-ignore` on it before writing, since an ignored path is not tracked *(declared housekeeping: it binds whoever writes the config, serves the next run's setup, and fires on no run)* |
| 2 | `.claude/audit/audit-config.json` | per-developer, gitignored |
| 3 | `tools/audit/audit-config.json` | shared tooling directory |

All three paths use the same `<dir>/audit-config.json` shape so siblings
(`scope.txt`, `suppressions.md`, `aggregate.py`) colocate cleanly in the
same directory.

Stop at the first match. If none exist, proceed with defaults.

## Fields the orchestrator consumes

**Step numbers below are `check-code`'s.** They were the predecessor's until
2026-08-15, and the two do not line up.

| Field | Replaces | Used in step |
|---|---|---|
| `scope_file` | default exclusion set | 3 |
| `tools.<name>.flags` / `.configs` / `.checks` | per-tool default invocation | 4 |
| `tools.<name>.requires` | n/a — gates skip | 4 (skip with note if missing) |
| `presets.<mode>` (`default` / `quick` / `all`) | "everything detected" | 2 (user filter still wins) |
| `suppressions_doc` | n/a — matched against raw findings | 7 |
| sibling `aggregate.py` | inline rule × dir aggregation | 6 |
| `calibration_anchor` | n/a — printed for comparison | 7 (before the match) |
| `incremental.anchor` | the base of a `--changed` run — **never a `--tree` or default-branch run's scope** | 3 |
| `incremental.min_file_count_for_full_scan` | n/a — fallback gate | 3 |

**A tool a preset excludes still gets a report line**, as `disabled by project
config` — § Not a coverage claim counts a config preset as one of the three
narrowings, and it is the one nobody chose at the prompt.

## Field details

### `scope_file` (string — path)

Path to a one-subtree-per-line text file. Format: `#`-comment / blank-line /
one-prefix-per-non-comment-line. Each line is a path prefix passed to every
tool's exclusion mechanism (semgrep `--exclude`, ruff `--exclude`, etc.).

**A tool with no exclusion flag takes the prefixes applied for it, not passed
to it** — the file list step 3 materialises, with those prefixes already
filtered out. `gitleaks` is the live case and it is the one that matters:
handed a directory root it ignores the prefixes silently, and a project's
scope decision never applies at all. **Each tool's report line names which
exclusions applied to it**, which is where a silent failure becomes visible.

### `tools.<name>` (object)

Per-tool overrides. Common subfields:

- `command` — binary name (e.g. `cppcheck`, `semgrep`). **`tools.<name>`
  supplies the invocation for a tool step 2 already selected; it never adds one
  to the run.** An entry naming an unselected tool is ignored, and the report
  says so. Step 2's table is the closed list, and § Arguments' named tool list
  is the only route to a tool outside it.
- `flags` — array of CLI flags, used as-is.
- `configs` — array of `--config <path>` arguments to chain (semgrep).

**A per-tool override replaces the default invocation. It does not lift step
4's floor**, and three of those are absolute: `p/cpp` is a 404 on the registry
and is never included; no semgrep invocation chains three or more configs; and
a tool's report path is never dropped, because without it every individual
finding is lost. An override that breaches one is refused, and the tool's line
says which. **`configs` positively invites the chaining step 4 forbids**, which
is why the floor is stated here rather than only there.
- `checks` — array of check IDs (clang-tidy, cppcheck enable categories).
- `requires` — array of artifacts (e.g. `compile_commands.json`) that must
  exist for the tool to run. A missing one skips the tool as **`no config to
  run against`** — the same reason step 2 gives `clazy` for the same artifact,
  and one of the closed list of permitted reasons. **A `requires` skip IS a
  project-config narrowing** and owes the report's first-line declaration, on the
  same footing as a preset exclusion: nobody chose it at the prompt. It read *"skip with a
  one-line note"* until 2026-08-15, and a free-form note is how a tool ends up
  with no honest line.

### `presets.<mode>` (array of tool names)

Replaces "everything detected" for the named invocation mode. **`default`
fires on a run with no `--quick` and no named tool list** — `--changed`,
`--tree` and `--since` pin scope, not tools, and do not stop it. **`quick` on `--quick`, replacing
§ Arguments' drop set. `all` is selected by no invocation this skill accepts, so
it never fires** — it is kept for a project whose config predates that, and the
report names it as present and unused. User-passed tool list (e.g. `check-code
cppcheck ruff`) still wins over the preset.

### `suppressions_doc` (string — path)

Markdown file cataloguing recurring FP / won't-fix classes. **Matched against
raw findings at step 7, by this skill, with no subagent.**

**Only its entries carrying a matchable key are used: a tool plus a rule id, or
a path glob.** Deciding that a finding is an instance of a prose-described
*class* is the case-by-case judgement step 7 refuses, and two runs would answer
it differently. A narrative entry with no key is skipped, and the calibration
line says how many were skipped for that reason — the document is written for a
human and this skill reads only the part a match can be computed on. The predecessor
attached it verbatim to an `audit-triage` subagent's brief; `check-code`
dispatches none and is granted no agent tool, because ranking a finding is the
case-by-case judgement it may not make. A finding that matches is moved out of
the actionable list and counted; one that does not is reported as-is.

### sibling `aggregate.py`

If a `aggregate.py` exists at `<config-dir>/aggregate.py`, pipe each tool's
structured output through it. **It replaces step 6's inline aggregation and
fires at step 6, which is before step 7's calibration match.** *(The
substitution is declared housekeeping — `check-code` `design.md` § Run housekeeping's
*Aggregation* row covers the grouping-and-presentation half, and that row names
this file as one of its homes. The never-remove rail below is not: it is a
purpose rule.)*

**It may group and count. It may NEVER remove.** Step 6's own first rule is
that aggregation summarises and never omits, and a `top-K` that drops the tail
fails the Purpose sentence's own clause. **So the raw count in must equal the
count out**, and the run checks that. The reference implementation is the
reason this is stated: it applies a drop catalog, and its smoke test reads
*9 raw → 5 dropped → 4 surviving*. **Anything it drops is a step 7 calibration
match** — reported with its count and what it matched against, never silently
absent.

**Whether an arbitrary project script obeys that is not decidable from
outside**, which is this skill's fourth recorded unverifiability. The count
check is what stands in for it, and it catches removal without catching
substitution. The rule read *"the script is project-specific; don't
second-guess it"* until 2026-08-15 — which forbade the one check that would
catch a dropped tail.

### `calibration_anchor` (object)

Prior-run baseline. Print at step 7, before the calibration match, so the user
can compare: `raw_findings`, `actionable`, `noise_rate_pct`.

**Declared housekeeping — it has a row.** Printing a prior figure finds no
defect; it serves comparison across runs. **All three quantities are
mechanical** under step 7's own definition: raw is what the tools returned,
actionable is what the match did not move out, and the rate is the ratio. **A
baseline in any other unit is not this skill's** — a `spec-needed` count or a
severity split is a disposition, and dispositions are `close-findings`'.

### `incremental` (object)

- `anchor` — git ref (default `main`). **Supplies `<base>` for a `--changed`
  run**, replacing the upstream-then-merge-base resolution:
  `git diff --name-only $ANCHOR...HEAD -- <ext-glob>`.

  **This read *"when the user is on a feature branch"* until 2026-08-15**, and
  § The two scopes says outright that nothing turns on that phrase, "which
  nobody can decide". Scope resolution is the skill's, mechanically, on three
  branches; this field supplies a base, never a trigger.
- `min_file_count_for_full_scan` — integer. If the diff exceeds this, fall
  back to a full scan (incremental loses correctness past some breadth).

  **Scope: it fires only where the scope was RESOLVED by default, never on a
  pinned `--changed`.** Step 3 draws that line for the empty-diff widening in
  the other direction, and for the same reason — a pinned scope that silently
  becomes a whole-tree sweep is not the scope that was pinned. When it does
  fire, the widened scope is what the report's first line names.

## Parse failure

If the config exists but doesn't parse as JSON, fall back to defaults — don't
abort the run. **Surface the error on step 1's own report line**, which names
the resolved path and then says the file did not parse and was not used. Neither
of that line's two ordinary states is true here: a config was found, and it was
not applied. The user can fix the JSON and re-run.

## Authoring a config from scratch

See `authoring-config.md` (sibling) for the file shape, where to put it,
and how to populate it for a new project.
