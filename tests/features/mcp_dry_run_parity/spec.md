# mcp_dry_run_parity — dry_run preview on mutating verbs (ANTS-2227)

## Problem

Only roadmap_log / changelog_log / spec_log expose `dry_run:true` (ANTS-2077 /
2136). Every other mutating verb writes immediately, with no "show me what this
would change" pre-flight. This feature adds a uniform `dry_run`:

- **Part 1** — verbs with bounded write seams: **apply_edits** (the biggest
  blast-radius verb), **project_settings** (init/set), **feedback_log**
  (append_finding) and **audit_falsepos_log**.
- **Engine primitives** — `peekIds`, `applyMechanicalFix`'s `dryRun` and
  `FoldInRequest::dryRun`, which the GUI dialogs drive (INV-6 to INV-8).

## Surface

- `ants::falsepos::appendEntry(projectPath, entry, dryRun)` — the would-be
  append result without the O_APPEND write (the preview shares the write code).
- `RoadmapFoldIn::peekIds(projectPath, n)` — the IDs allocateIds WOULD return,
  WITHOUT bumping `.roadmap-counter` (via inspectCounter; empty on any counter
  error, mirroring allocateIds' refusal). The fold-in dry_run primitive.
- `DebtSweepEngine::applyMechanicalFix(projectPath, finding, dryRun)` — under
  dryRun, runs every guard + computes the patched body but skips the
  `QSaveFile` write; the verdict carries `wouldApply=true` (and
  `applied=false`). The source-mutation dry_run primitive.
- `TestAuditEngine::FoldInRequest::dryRun` — threads the flag into the engine,
  which uses `peekIds` (not allocateIds) and skips both insert paths.
- Per-handler `dry_run` gate in the remotecontrol TUs (cmdApplyEdits,
  cmdProjectSettings, cmdFeedbackLog, cmdAuditFalseposLog).
- A uniform `makeDryRunProp` schema-prop factory in
  `src/claudeintegration.cpp`, declared on the part-1 descriptors.

## Invariants

- **INV-1 no write under dry_run** — `appendEntry(dir, e, /*dryRun=*/true)`
  returns `ok` with `created` + `bytesAppended` set but leaves
  `.ants_review_falsepos.jsonl` absent on disk.
- **INV-2 preview can't drift** — the `bytesAppended` a dry-run reports equals
  the bytes a subsequent real append writes (same record-building code path).
- **INV-3 validation still fires** — a dry-run with an invalid `review_kind`
  refuses with `bad_args` (the preview runs the full validation, it does not
  short-circuit to a fake success).
- **INV-4 handler gates** — each part-1 handler reads `dry_run` and
  diverges to a preview that returns `dry_run:true` *before* its write
  (apply_edits' would-write branch, project_settings' writeOut early-return,
  feedback_log's pre-QSaveFile preview, audit_falsepos_log passing the flag to
  appendEntry). Source-scrape — the handlers need a full RemoteControl to run.
- **INV-5 schema parity** — `makeDryRunProp` exists and is declared
  (`props["dry_run"] = makeDryRunProp()`) on the part-1 descriptors.
- **INV-6 peekIds (part 2)** — `peekIds(root, N)` returns the same IDs
  `allocateIds(root, N)` would (`current+1 … current+N`) but leaves
  `.roadmap-counter` unbumped; a fresh/absent counter peeks as `1…N` and is
  never created.
- **INV-7 apply_fix no-write (part 3)** — `applyMechanicalFix(dir, finding,
  /*dryRun=*/true)` on a still-valid auto-fixable finding returns
  `wouldApply==true`, `applied==false`, and leaves the source file's bytes
  unchanged on disk; the same finding with `dryRun=false` returns
  `applied==true` and the file IS mutated (preview can't drift — shared
  validate+patch path).
- **INV-8 engine gates (part 3)** — `TestAuditEngine::foldIn` routes
  `req.dryRun ? peekIds : allocateIds` and gates both `insertBlock` calls;
  `applyMechanicalFix` sets `wouldApply` under `dryRun` (source-scrape).
