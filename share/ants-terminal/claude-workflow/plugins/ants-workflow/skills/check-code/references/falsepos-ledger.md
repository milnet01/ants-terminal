# `.ants_review_falsepos.jsonl` — record shape and the no-MCP append

Loaded on demand by `check-code` step 7.

**This file describes two halves, and only one of them is `check-code`'s.**

- **Reading the ledger is step 7's.** It matches raw findings against these
  records and moves a match out of the actionable list. § Record shape is what
  it reads.
- **Writing a record is `close-findings`'**, per § Not its job. **No
  `check-code` run appends to this file, ever.** Its `allowed-tools` grants no
  `Write`, no `Edit` and not `audit_falsepos_log` — a statement of intent, not
  a boundary, because `Bash` is granted and § No-MCP fallback below is a
  `Bash` append. **That recipe is `close-findings`' and fires on no run of
  this skill.** This read *enforced rather than promised* until 2026-08-18
  (CFG-0122), in the same sentence that names the route around it.

## Record shape

One JSON object per line:

```json
{
  "review_kind": "audit",
  "claim":       "<one-line summary, ≤280 chars>",
  "rationale":   "<why it's a FP; cite file:line + reasoning; load-bearing>",
  "topic":       "<short tag e.g. cppcheck-flow-blind-spot>",
  "timestamp":   "<YYYY-MM-DD>"
}
```

`lane` and `logged_by` are optional. Where the target project keeps a
`docs/standards/audit-false-positives.md`, that file wins on the record shape —
there is no global standard behind this one. **Both sentences bind the WRITE
half only.** They say nothing about step 7's match, which takes its fields from
the rule below and never from a project document. *(Declared housekeeping with
the other write-side items — no run of this skill reads either field.)*

**Step 7 matches on `tool` + `rule` (+ `path_glob` where present), and on
nothing else.** Those three are the only matchable fields; `claim` is free
prose and `topic` a loose tag, so matching a finding against either is the
judgement step 7 refuses. **A record carrying no `tool` and `rule` moves
nothing**, and is counted on the calibration line. It may still annotate a
finding (`SKILL.md` step 7). Added
2026-08-15: the shape had no matchable field at all, and a match against prose
would have moved a tool-decided finding out of the actionable list on a
reviewer's read.

```json
{ "tool": "cppcheck", "rule": "nullPointer", "path_glob": "src/gfx/**" }
```

**`audit_falsepos_log`'s schema carries none of those fields** — verified
2026-08-24 against the verb; read it there rather than from a copy here. So a
record written by the verb is unmatchable here by construction, and the
matchable shape above is reachable only by the `Bash` append below. **That is why the tool-finding
ledger is `.audit_cache/learned-fp.jsonl`** (`SKILL.md` step 7): it is keyed on
rule + file + message and needs no field a writer has to remember.

**Before dismissing a SECURITY-rule hit, read the project's language standard.**
A hit that looks like noise may be a breach of a rule that admits no exceptions —
measured 2026-09-26, where `python.md`'s ban on `shell=True` includes a constant
argument, and a dismissal had already been recorded. **A dismissal here has no
revoke**, so the stale entry then suppresses the regression silently, which is the
one direction this ledger cannot self-correct. The standard is the authority on
whether the rule admits a case, never the tool's own severity. *(Declared
housekeeping with the other write-side items — it binds whoever WRITES a
dismissal, which is `close-findings`', and fires on no run of this skill.)*

**The `rationale` field is load-bearing and must be self-contained.** A future
reviewer reading only the ledger entry has to understand why the finding was
dismissed and not re-raise it. **The decidable floor is that "False positive" is
not a rationale**; self-containedness itself is a judgement about prose that
nothing checks, and two writers would answer differently on one record.
Recorded rather than dressed up as a test.

**Declared housekeeping, with a row in `design.md` § Run housekeeping.** Step 7 matches on
`tool` + `rule` (+ `path_glob`) and on nothing else, so no run of this skill
ever reads `rationale`. The rule binds whoever WRITES a record, which is
`close-findings`'. It is kept here pending that move.

## No-MCP fallback (atomic, append-only) — `close-findings`', not this skill's

**Declared housekeeping, with a row in `design.md` § Run housekeeping.** An append recipe
fires on no run of this skill and finds no defect. It is the one non-tracing
rule this skill *could* execute, since `Bash` is granted — which is why it is
labelled rather than left to read as a rule a run might follow.

Only when `audit_falsepos_log` is unavailable, and only in the skill that owns
the write:

```bash
record=$(jq -nc \
  --arg kind audit \
  --arg claim "<one-line summary, ≤280 chars>" \
  --arg rationale "<why it's a FP; cite file:line + reasoning>" \
  --arg topic "<short tag e.g. cppcheck-flow-blind-spot>" \
  --arg ts "$(date +%F)" \
  '{review_kind:$kind, claim:$claim, rationale:$rationale, topic:$topic, timestamp:$ts}')
printf '\n%s\n' "$record" >> .ants_review_falsepos.jsonl
```

**Never use `Write`** — read-modify-write interleaves catastrophically when two
Claude Code sessions log concurrently. The leading `\n` is intentional
self-healing against a truncated previous line; the standard's reader skips
blank lines.
