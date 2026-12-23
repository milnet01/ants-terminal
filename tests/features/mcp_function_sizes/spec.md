# `function_sizes` — ANTS-5787

A ranked shortlist of the longest functions in given paths, for a
readability review. The shape was agreed with claude-config (CFG-0830,
2026-10-19). The seam is `src/functionsizes.{h,cpp}`; the file walk it
shares with the other readability verbs is `src/codewalk.{h,cpp}`.

## Invariants

| # | Invariant | Test |
|---|---|---|
| 1 | Rows are ordered by `lines`, longest first, then by file and `body_start`. `lines` is `body_end - body_start + 1`. `top` caps the rows (default 20). | `FunctionSizes.Inv1RankedLongestFirst` |
| 2 | A brace-family body ends at the brace that balances its first `{`, skipping braces in comments and strings. A declaration ending in `;`, its comments aside, is not a row. | `FunctionSizes.Inv2BraceBodyEndsAtItsBrace`, `FunctionSizes.Inv2DeclarationWithTrailingCommentIsNotARow`, `FunctionSizes.Inv2DeclarationWithBlockOrQuotedCommentIsNotARow`, `FunctionSizes.Inv2DeclarationWithLifetimeAndCommentIsNotARow` |
| 2a | A function whose first `{` comes at or after the next symbol's line has no brace body (`fun f() = x`), and a Ruby function closes with `end`: each is counted in `scanned.unmeasured` and named in `unmeasured` (`file`, `symbol`, `line`, `why`, capped at `top`), never given another function's size. `not_covered` names the languages a directory walk leaves out. | `FunctionSizes.Inv2aNoBraceBodyIsUnmeasured` |
| 2b | A shell body skips braces after a `#` that starts a word, inside `'…'` or `"…"` (which may span lines), after a backslash, and in a heredoc body up to its delimiter line. `//` and `/*` mean nothing in shell. | `FunctionSizes.Inv2bShellBodyEndsAtItsBrace` |
| 3 | A Python body ends at its last non-blank line indented deeper than its `def`. | `FunctionSizes.Inv3PythonBodyEndsByIndentation` |
| 4 | `nesting_depth` counts the body's own level as 1 and each level opened inside it as one more. | `FunctionSizes.Inv4NestingDepth` |
| 5 | A directory walk leaves out test and generated files unless `include_tests` or `include_generated` is set, and `scanned` counts each kind left out. A file named in `paths` is measured whatever it is. Overlapping `paths` walk each file once. | `FunctionSizes.Inv5TestsAndGeneratedLeftOut`, `FunctionSizes.Inv5OverlappingPathsCountEachFileOnce` |
| 6 | Every reply names what it looked at: `scanned.files`, `scanned.functions_measured` and `scanned.unmeasured`, so an empty answer is not a silent one. | `FunctionSizes.Inv6EmptyAnswerSaysWhatItScanned` |
| 7 | `top` outside 1 to 500 and a non-string `paths` entry refuse `bad_args`. A path outside the root or missing refuses `bad_path`. | `FunctionSizes.Inv7Refusals` |
| 8 | The verb is registered in `registerProjectScopedVerbs` with `CallerCwdContract::Required`, matches `callerCwdContractFor`, and its schema is a closed object. | `FunctionSizes.Inv8Wiring` |
| 9 | For a shell or Python file, lines outside every measured function, neither blank nor `#` comments, are `top_level` rows (`file`, `lines`, `first_line`, `last_line`), most lines first and capped at `top`. `scanned.top_level_lines` is the uncapped total. | `FunctionSizes.Inv9TopLevelCodeIsMeasured` |
| 10 | An extensionless script named in `paths` with a shell or Python shebang is measured as that language. `not_covered` names an extensionless script with any other shebang. | `FunctionSizes.Inv10ExtensionlessPythonScriptIsMeasured` |
| 11 | (ANTS-6501) A file over `CodeWalk::kMaxFileBytes` (2 MiB) is not read, and `scanned.skipped_too_large` counts it. A file that grows past the limit after the walk stops being read at the limit and is counted the same way. | `FunctionSizes.Inv11OversizedFileIsSkippedAndCounted` |
| 12 | (ANTS-7305) `per_path:true` applies `top` to each `paths` entry: a row belongs to the first entry holding its file, and names it, as given, in `path`. `top_level` and `unmeasured` stay capped across all entries. `per_path` with no `paths` refuses `bad_args`. | `FunctionSizes.Inv12PerPathTopAppliesToEachPath` |
| 13 | (ANTS-7872, ANTS-6429) `min_lines` leaves out shorter functions, and `scanned.functions_at_min_lines` counts the rest. `offset` starts `functions`, `top_level` and `unmeasured` that many rows in (each entry's rows under `per_path`), and `next_offset` is given while any list has more. `min_lines` under 1 or a negative `offset` refuses `bad_args`. | `FunctionSizes.Inv13MinLinesAndOffsetReachEveryRow` |
