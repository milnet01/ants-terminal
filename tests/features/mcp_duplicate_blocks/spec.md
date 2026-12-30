# `duplicate_blocks` — ANTS-5785

Code written out more than once across the given files, including copies
that have drifted apart. A shortlist for `coding.md` § 1.3: it grades
nothing, and a reader confirms or dismisses each group by its id. The
shape was agreed with claude-config (CFG-0830, 2026-10-19). The seam is
`src/duplicateblocks.{h,cpp}`; the file walk is `src/codewalk.{h,cpp}`.

## What is compared

Each file becomes its compared lines: trimmed, with blank lines, comment
lines, lines of only brackets and punctuation, and include or import lines
dropped. Under `normalise_names`, identifiers, numbers and string literals
are each replaced by one placeholder, so a copy with renamed variables
matches.

## Invariants

| # | Invariant | Test |
|---|---|---|
| 1 | A run of at least `min_lines` compared lines (default 5) found in two or more places is one group: `{id, lines, copies, diverged, finding_shape, similarity, sites:[{file, start, end}], diff}`. `start` and `end` are the first and last line of the site; `lines` is the longest match in compared lines. A run whose earlier seeds are all skipped (a repeated line, a seed in more than 30 places) is still found. | `DuplicateBlocks.Inv1ExactCopiesFormAGroup`, `DuplicateBlocks.Inv1CopiesAfterARepeatedLineFormAGroup` |
| 2 | A match continues across up to three edited lines on either side while matched lines stay at least `similarity` (default 0.8) of the longer side. Such a group is `diverged`, and `diff` lists the edited lines of each side, `{file, line, text}`, at most 20. | `DuplicateBlocks.Inv2DivergedCopiesStayOneGroup` |
| 3 | Three copies are one group with `copies` 3, not three pairs. `finding_shape` is true when `copies` is 3 or more, or the group is `diverged` (coding.md § 1.3, the Rule of Three). | `DuplicateBlocks.Inv3ThreeCopiesAreOneGroup` |
| 4 | Without `normalise_names`, renamed copies are not matched; with it they are, and a group whose sites differ in raw text is `diverged`. | `DuplicateBlocks.Inv4NormaliseNames` |
| 5 | Two sites of one group never overlap in one file, and a line repeated over and over in one file is not a group. | `DuplicateBlocks.Inv5NoSelfOverlap` |
| 6 | `id` is `dup:` and the first 12 hex digits of the SHA-1 of the first site's compared text, so it survives a move of the code. Groups are ordered by `lines`, then `copies`, both largest first. `top` caps them (default 50). | `DuplicateBlocks.Inv6StableIdAndOrder` |
| 7 | Tests and generated files are left out unless asked for. `scanned` holds the files read, the lines compared, `groups_total`, and `rows_truncated`, true when `top` cut groups. | `DuplicateBlocks.Inv7ScopeAndCounts` |
| 8 | `min_lines` that is not an integer from 2 to 200, `similarity` outside 0.5 to 1, `top` that is not an integer from 1 to 500, or a non-string `paths` entry refuses `bad_args`. A path outside the root or missing refuses `bad_path`. | `DuplicateBlocks.Inv8Refusals` |
| 9 | The verb is registered in `registerProjectScopedVerbs` with `CallerCwdContract::Required`, matches `callerCwdContractFor`, and its schema is a closed object. | `DuplicateBlocks.Inv9Wiring` |
| 10 | The same tree gives the same groups in every process, whatever its hash seed (ANTS-7371). | `DuplicateBlocks.Ants7371GroupsDoNotDependOnTheHashSeed` |
| 11 | (ANTS-7922) An import list over several lines (Python, JavaScript, TypeScript, Rust, Go) and a page's table head, `<thead>` to `</thead>` or a line opening with `<th>`, are not compared. The code after them is. | `DuplicateBlocks.Inv11ImportListsAndTableHeadsAreNotCode` |
| 12 | (ANTS-7922) `ignore` holds regular expressions; a trimmed line one matches is not compared. One that is not a valid expression, or an `ignore` that is not an array of strings, refuses `bad_args`. | `DuplicateBlocks.Inv12IgnoreDropsMatchingLines` |
| 13 | (ANTS-7869) `exclude` holds globs, read as `.ants/project.json` `generated` globs are; a file one matches is left out, named or walked, and `scanned.skipped_excluded` counts it. comment_claims and function_sizes take it too. A directory walk also reads CSS, SCSS and Less, where a line opening with `#` or `--` is no comment. | `DuplicateBlocks.Inv13ExcludeAndStyleSheets` |
| 14 | (ANTS-8138) Under `normalise_names`, a TypeScript `interface` or `type` written over several lines is not compared, in `.ts`, `.tsx`, `.mts`, `.cts`, Vue and Svelte files; the code after it is. One whose end is not found is compared. Without `normalise_names` a copied type is still a group. | `DuplicateBlocks.Inv14TypeMembersLookAlike` |
| 15 | (ANTS-8138) `max_diff`, an integer from 0 to 20, caps each group's `diff` (default 20); 0 lists none and the group stays `diverged`. | `DuplicateBlocks.Inv15MaxDiff` |
