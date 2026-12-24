# Why a rule in `check-code` reads as it does

**What may live in this file, and what may not:
`skills/_shared/rationale-file.md`.** It carries the run-path rule, its scope,
and what a dated figure keeps by staying here.

Loaded on demand. **Declared housekeeping, with a row in `design.md` § Run housekeeping** —
remove it and a run detects, invokes, calibrates and reports identically. What
it buys is a later editor's ability to tell a rule that earned its place from
one that merely sounds right.

The dated gate and run records are the fuller story:
`<author-machine>/docs/check-code-*.md`.

## Step 7 named the wrong ledger (until 2026-08-24)

The step matched raw findings against `.ants_review_falsepos.jsonl` alone. That
is the **prose** ledger — `audit_falsepos_log`'s own description says it
suppresses nothing in `audit_run` and is read by the review briefs. The
tool-finding ledger, `.audit_cache/learned-fp.jsonl`, was named nowhere in the
skill.

Two consequences, both live for as long as the wording was:

- On the direct route, every finding `audit_dismiss` had dismissed came back on
  every run.
- `references/falsepos-ledger.md` had been patched on 2026-08-15 to say step 7
  matches on `tool` + `rule` + `path_glob`. The writing verb's schema carries
  none of those, so every record written by the documented route was
  unmatchable by construction. The patch invented fields the writer cannot
  emit.

And the two step-5 routes silently applied different calibration, because
`audit_run` defaults to `suppressions: "auto"` and filters on the fingerprint
ledger server-side.

Found by reading the verbs' schemas rather than the skill — the class of defect
a text gate cannot reach. Both of this skill's `review-skill` gates had passed
over it.

## Step 2's signal table

Moved from `SKILL.md` step 2 on 2026-10-15 (CFG-0773), where it followed
*The table is a closed list*. It explains how the GLSL, JavaScript, Python
and non-workflow YAML rows of step 2's table came to read as they do. Step
names refer to `SKILL.md`; *this skill* means `check-code`.

**The GLSL row was added 2026-09-07 (CFG-0286).** Until then no row named a
shader language, so a project of shaders matched nothing at all and step 8's
census could report the gap with no tool to offer against it.
**`glslangValidator` prints its usage banner and exits 0** when handed a
`.glsl` file with no `-S <stage>`, which is step 2's *a tool can exit 0 having
analysed nothing* case — so the stage is part of the row rather than a detail
of the invocation.

**The JavaScript row keyed on `package.json` alone until 2026-09-07
(CFG-0335), and the Python row on `*.py` alone (CFG-0336).** A project serving
JavaScript and CSS from a templates directory with no Node toolchain matched no
row, so a 581-line `static/app.js` was analysed by nothing; a PyInstaller
`.spec` is Python and matched nothing either. Both were reported from a live
run where step 8's census was the only thing that surfaced the gap.

**The non-workflow YAML row was added 2026-08-18 (CFG-0132).** Until then
`yamllint` was selected by the workflow signal alone, so a project whose only
YAML is a `config.yaml` matched no row — while `extra-tools.md` calls that tool
the *non-workflow* YAML checker. `write-code` had shed the whole-file lint to
this skill, and this skill selected it for workflows only, so each read the
other as covering it.
