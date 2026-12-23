# indie_review_engine — IndieReviewEngine pure functions (ANTS-1112)

Locks the six pure helpers in src/indiereviewengine.{h,cpp}.

## INVs

- INV-1: derivePartition returns >= 1 lane for any CLAUDE.md
  containing `## Module map (src/)` with at least one bullet.
- INV-2: derivePartition honours
  `<projectPath>/.indie-review/partition.json` when present.
- INV-3: *removed in ANTS-2187* — exercised the unfenced v1
  `assembleBrief`, deleted as a latent prompt-injection trap (it
  inlined raw source into an LLM prompt with no fence-hardening). The
  live brief assemblers are covered elsewhere:
  `assembleBriefForDispatch` by brief_dispatch_fence /
  indie_review_dispatch / indie_review_dialog, and
  `assembleBriefManifest` by indie_review_brief_manifest.
- INV-4: extractFileLineCitations returns a Citation with
  `(file, line)` for `src/foo.cpp:42` (when foo.cpp exists in the
  fixture), and skips citations whose file doesn't resolve.
- INV-5: corroboratedFindings returns one finding cited by 2 lanes
  for two reports both citing `src/foo.cpp:42`.
- INV-6: corroboratedFindings treats `(file, -1)` and `(file, 42)`
  as distinct keys.
- INV-7: synthesisPrompt emits `## Lane: <name>` for every lane key.
- INV-8: templateIndieReviewFoldInBlock first line is
  `### 🔍 Indie-review fold-in (DATE)`; first bullet starts with
  `- 📋 [ANTS-<id>]`; bullet contains `Source: review-code-<date>.`,
  and `Kind: fix.` when no per-finding `kind` override is supplied.
- INV-13 (ANTS-1278): when `CorroboratedFinding` carries the
  optional `title` / `description` / `layman` / `kind` fields, the
  renderer emits the standard roadmap-card shape — bold `title` as
  the headline, `description` as the body paragraph, `Layman:` line
  from the supplied `layman`, and `Kind:` from the supplied `kind`.
  When those fields are absent, the renderer emits a LOUD
  `**TODO: describe this finding (cited by N lanes at \`file:line\`).**`
  placeholder so a caller cannot accidentally ship a stub bullet,
  followed by the same `Cited-by:` / `Kind:` / `Source:` / `Lanes:`
  metadata as before. In that placeholder's code span, a backtick in
  `file` becomes `'` and a line break a space (ANTS-6982).
- INV-9 (ANTS-1445): synthesisPrompt wraps each per-lane report in a
  `<lane_report lane="…">…</lane_report>` fence; the threat-model
  block (when non-empty) wraps in `<threat_model>…</threat_model>`.
  Both fence pairs stay balanced (exactly one open + one close per
  lane / per threat-model block).
- INV-10 (ANTS-1445): a hostile per-lane report cannot escape its
  fence — the helper rewrites both the inner `<lane_report` (open)
  and `</lane_report>` (close) markers to HTML-escaped form so the
  outer fence's open + close tags stay unique. Attacker text
  remains inside the fence as quoted data.
- INV-11 (ANTS-1445): threat-model extras containing
  `<threat_model>` or `</threat_model>` are similarly escaped to
  keep the threat-model fence balanced.
- INV-14 (ANTS-7128): the `## Lane:` heading and the fence's `lane`
  attribute hold the lane name on one line: each control or line-separator
  character becomes a space and the name is HTML-escaped, so a lane name
  cannot forge a line or a fence tag.
- assembleThreatModelExtras concatenates CLAUDE.md / SECURITY.md /
  .semgrep.yml under `=== <header> ===` markers; missing files
  contribute empty bodies.
- INV-15 (ANTS-5978): the synthesis prompt names no project and states the
  number of lane reports.
- INV-12 (ANTS-1288): suggestedMerges flags pairs of lanes with
  duplicate summaries — byte-identical summaries → rationale
  "identical summary text"; length-gated normalised Levenshtein
  similarity ≥ 0.90 → "near-identical summary text (NN% similar)";
  distinct summaries are never flagged. Advisory only — it does not
  mutate the partition (complements the ANTS-1685 file-set dedup,
  which already merges lanes resolving to the *same* files). The
  `indie_review_partition` MCP envelope surfaces these as
  `suggested_merges:[{lanes:[a,b],rationale}]`.

## ANTS-4846 — a rejected override says why

`IndieReviewEngine::partitionOverrideRejection(projectPath)` returns an empty
string when `.indie-review/partition.json` is absent or yields lanes, and
otherwise a one-line reason: invalid JSON, a top level that is not an object,
`"version"` not 1, no lane with a non-empty `name`, or (ANTS-6993) a file that
is empty or cannot be read. `indie_review_partition`
reports it as `map_rejected:[{path, reason}]`, and its `path` names the
override only when the override was used. *Tests:*
`IndieReviewEngine.Ants4846OverrideRejectionIsNamed`,
`indie_review_partition_sparse_hint.Ants4846RejectedOverrideIsReported`.

## ANTS-5583 — an override lane may name any path inside the project

A `sourcePaths` entry in `.indie-review/partition.json` is kept when it is a
project-relative path that canonicalises inside the project and is not under
`.git/`. An absolute path, an escaping path (ANTS-1832) and a `.git/` path
are dropped. It used to be kept only when it began `src/`, so a project with
its code elsewhere pinned a partition and got every lane back empty.
*Test:* `IndieReviewEngine.Ants5583OverrideAcceptsPathsOutsideSrc`.
