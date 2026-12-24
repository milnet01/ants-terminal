# Authoring a project-side audit config (for a new project)

**This whole file is declared housekeeping — it is `design.md` § Run housekeeping's *Config
recommendations* row expanded, and it has a row of its own.** Nothing in it
finds a defect. It serves the *next* run's setup, and every rule in it is
judged on that footing rather than against the Purpose sentence. **It stays in
scope for Q3 and Q4**: several signals below could not be evaluated, and that
is stated where it applies rather than waived here.

**What the label does not reach: the rails this file restates from elsewhere.**
The never-remove rail on `aggregate.py`, and the keyed-entries-only rule on
`suppressions.md`. Each is a purpose rule where it is owned, and a copy of a
purpose rule is not housekeeping because it happens to sit in a housekeeping
file. Removing the copies is safe; removing the rails is not.

**This skill RECOMMENDS and never authors.** Its `allowed-tools` grants no
`Write` and no `Edit`. **That is a statement of intent rather than a boundary**:
`Bash` is granted, so an author is one heredoc away and nothing mechanical stops
it. `SKILL.md` § Not its job names the other rules resting on the same grant.

**So the numbered steps below — copy this, edit that, smoke-test the other —
describe what the CALLER creates after the report says a config would help.**
Two passages here do fire on a run and say so at their own location: the
aggregation note under § How to populate, which fires at step 6, and the report
duties each numbered step states.

When `check-code` runs against a project that doesn't have a project-side config
and the run pattern suggests one would help, suggest creating one. The file
shape described here is what step 1 expects to find; step 1 picks it up
automatically on the next run.

## When to suggest creating one

Heuristic — **at least two of these** signal "this project wants a pinned
config".

**Four of the six read across runs, and a single run has no way to count its
own predecessors.** Nothing on disk records them: `last_audit_summary` returns
one prior run on the `audit_run` route, not a history, and no step resolves a
per-project run log. **So signals 2, 3, 4 and 5 are available only where the artefact they name is
absent AND the caller supplies no history; an unavailable signal counts as
neither present nor absent** — it is named in the report as unevaluated. Read as
absent they would bias the test toward "no config needed" every time. **Where a
signal's own artefact is on disk, it is evaluated from that artefact and this
does not fire** — signal 3 reads a ledger step 7 already opens, signal 4 the
`scope_file` and suppressions, signal 5 the tool lines.

**With signals unevaluated the two-of-six count is not decidable**, and the
recommendation says so rather than reporting a number: *"two of the four
evaluable signals present; the rest could not be evaluated."* No arithmetic is
invented for the unevaluated ones.

1. **Scale.** Project has >100k LoC of in-scope source, OR more than 500
   files in any single language tree. **Neither half is mechanically
   decidable**: no counting rule for LoC is fixed here, and "language tree" is
   undefined. The recommendation names how it counted.
2. **Audit volume.** Last `check-code` produced >200 raw findings, OR the user
   has run `check-code` ≥3 times across separate sessions on this project.
3. **Recurring FPs.** ≥3 distinct FP classes, same rule + same dir each time.
   **Read from `.ants_review_falsepos.jsonl`, which step 7 already reads** —
   *"triage output"* was the old wording and this skill emits none, so the
   signal named an artefact that exists only where `close-findings` or a human
   has run. Unavailable where that file is absent. **A record carrying no
   `rule` and no path counts as unevaluated** — `audit_falsepos_log` writes
   neither (`falsepos-ledger.md`), so "same rule + same dir" cannot be computed
   from it.
4. **Scope leak.** a project keep scanning subtrees the project config's
   `scope_file` or its suppressions already name as out-of-scope. **Read from
   those two artefacts**, not from *"subtrees the user has flagged"*, which
   named no place a flag lives.
5. **Tool-flag drift.** A tool line already carries `timed out`, or partial
   output, or a non-default flag every run (cppcheck `--max-configs`, semgrep
   `--skip-parse-errors`, clang-tidy needs a regenerated
   `compile_commands.json`). **Read from the tool lines**, not from whether a
   flag is *needed*. **This run's tool lines cannot show "every run"**, so
   that half is unevaluated unless the caller supplies prior runs' lines.
6. **Roadmap exists.** Project has a `ROADMAP.md` / `docs/ROADMAP.md` /
   `TODO.md` that already tracks recurring deferred / won't-fix items —
   that's pre-built input for `suppressions.md`. **Deciding that a roadmap
   "already tracks" such items is a JUDGEMENT and stays one.** The file test is
   mechanical; what the file contains is a read. Nothing checks it, and it is
   load-bearing, because this is one of the two signals always available. **So
   the recommendation names what it read** — the file, and the bullets that
   made it read TRUE.

If none of those apply, the global defaults are right for the project. Don't
fabricate config infrastructure the project hasn't earned.

## Where to put the files

Match step 1's probe order. Use the FIRST one that fits the project's
existing conventions; do not create competing locations. **"Fits the
conventions" is a judgement and stays one** — nothing decides it, and the
recommendation says which of the three it picked and why.

| Priority | Location | Use when... |
|---|---|---|
| 1 | `docs/private/audit/` | project already has a `docs/private/<other>/` folder for fork-internal artifacts (RetroArch convention) |
| 2 | `.claude/audit/` | personal-fork tuning the user doesn't want committed; gitignored |
| 3 | `tools/audit/` | project already has a `tools/` directory for build helpers, OR the audit infra is intended to be shared with collaborators |

Pick one. Place ALL files there. Don't split scope.txt in `tools/` and config
in `.claude/` — the orchestrator probes for one root.

## What to create

| File | Required? | Purpose |
|---|---|---|
| `audit-config.json` | yes | per-tool invocations + presets; consumed by step 1 |
| `scope.txt` | yes (most projects) | exclusion list; consumed by step 3 via the config's `scope_file` field |
| `suppressions.md` | recommended | catalog of FP / won't-fix classes. **Step 7 reads only its keyed entries** (tool + rule id, or a path glob). The narrative half is written for a human. **Authoring it is `close-findings`' work.** Its source is findings that reached a human, and its verbs are *suppress / drop / await-spec*, which are dispositions. This skill recommends the file and reads it. |
| `aggregate.py` | recommended once raw findings >200/run | rule × dir aggregation; consumed by **step 6**. **It may group and count and may never remove** — `config-fields.md` § sibling `aggregate.py` owns that rail and the count check. |
| `README.md` | recommended | index + quick-reference + calibration baseline |

## How to populate (don't guess — derive)

1. **`scope.txt`.** Read `.gitignore`, `CMakeLists.txt`, `Makefile`, the
   project's build-matrix docs. Anything the build doesn't reach goes here —
   **except what step 3's two rails protect.** **Deciding what the build does
   not reach is a JUDGEMENT and stays one** — nothing checks it, so the
   recommendation names what it read. A recommended `scope.txt` never
   lists a directory holding a tracked file a step 2 signal matches, nor a file in the
   `--changed` diff. A project keeping its SQL outside the build has it excluded
   by this rule and re-admitted by that one.
   Add "deferred — vendored / out-of-scope" subtrees from the artefacts that
   actually record them: `.ants_review_falsepos.jsonl` and the project's
   `suppressions.md`, both of which step 7 already reads. **"Prior audit
   triage" was the old wording and this skill produces no such artefact** — it
   dispatches no triage subagent and is granted no agent tool. Signal 3 above
   was repaired for exactly this. Where neither artefact exists, the input is
   caller-supplied, and the recommendation says so.
2. **`audit-config.json`.** Copy the RetroArch one as a starting template
   (`docs/private/audit/audit-config.json` in `milnet01/RetroArch`) and edit
   per project. Required top-level: `tools` (per-tool flags) + `presets`
   (default/quick/all). Optional but useful: `scope_file`, `suppressions_doc`,
   `incremental.anchor`, `calibration_anchor`. Strip RetroArch-specific notes;
   keep the structure. **A copied `tools` block may not carry an invocation
   step 4's floor refuses** — the template pins `p/c + p/security-audit`, which
   `calibration-anchors.md` records as a project-side config defect. Strip it
   with the notes.
3. **`suppressions.md`.** **`close-findings` owns this file**, because its
   source is findings that reached a human and its actions are dispositions.
   What this skill needs from it is the keyed part: rule-id → sites → why-FP →
   action (suppress / drop / await-spec), plus a bottom-of-file drop-rules
   table (`tool | rule pattern | justification | action`) that step 7 matches
   mechanically. Recommend the file; do not derive it here.

**Running the aggregation (SKILL.md step 6).** If `aggregate.py` exists
alongside `audit-config.json`, pipe each tool's output through it — subject to
the never-remove rail. Otherwise do per-rule-ID aggregation as a `jq` / Python
one-liner; the grouping is what matters, not the tool.

4. **`aggregate.py`.** Copy RetroArch's and edit the `KNOWN_FP_RULES` lambdas
   to reflect THIS project's FP catalog. Smoke-test with synthetic findings
   JSON before committing. **The smoke test must show raw count in equal to
   count out**, with anything dropped reported as a step 7 calibration match —
   the never-remove rail, at the point the script is signed off. The RetroArch
   one was tested with `9 raw → 5 dropped → 4 surviving in 2 groups`, which
   passes the shape of a smoke test and fails that rail.
5. **`README.md`.** Index the other files, document any manual orchestration
   commands the project needs (`bear -- make` invocation, per-tool `tee`
   redirects), capture the latest
   calibration baseline (raw / actionable / noise-rate). **The documented
   orchestration may not include a gitleaks invocation pointed at a directory
   root.** `gitleaks-pattern.md` is the one home for the invocation.

## Minimal skeleton

The smallest viable `audit-config.json` — enough for step 1 to find a scope
file and one custom tool invocation:

```json
{
  "project": "<name>",
  "scope_file": "<config-dir>/scope.txt",
  "tools": {
    "<tool-name>": {
      "command": "<tool-name>",
      "flags": ["..."]
    }
  },
  "presets": {
    "default": ["<tool-name>"]
  }
}
```

Add fields incrementally as the project's audit needs surface them. Don't
pre-populate every section RetroArch has — only what the project actually
demonstrates a need for. **"Demonstrates a need" is a judgement and stays
one**; what makes it checkable is that each field recommended cites the signal
above that produced it.

**`indie-review-partition.md` is no longer recommended here.** It is consumed
only by `review-code` step 1a′, on a threshold this skill never
measures, and its authoring guidance lives in that skill's
`references/authoring-partition.md`. Moved 2026-08-15.

## Reference implementation

`milnet01/RetroArch:docs/private/audit/` — full reference: 6 files, ~1100
lines total (config + scope + suppressions + aggregate + partition + README).
Use as a template for STRUCTURE; each project's contents are project-specific.
Don't copy RetroArch's drop rules into another project — `location_drivers[]
OOB FP` is meaningless outside RetroArch.
