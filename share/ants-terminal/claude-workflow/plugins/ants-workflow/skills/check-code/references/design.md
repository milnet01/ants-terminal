# Design record for `check-code`

**For whoever edits the skill, and for `review-skill`. No run reads it.** Moved
from `SKILL.md`, 2026-12-22. A bare § name below is a section of `SKILL.md`.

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
