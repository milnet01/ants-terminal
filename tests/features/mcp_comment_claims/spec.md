# `comment_claims` — ANTS-5786

Code comments whose claims can be checked against the code. The shape was
agreed with claude-config (CFG-0830, 2026-10-19). The seam is
`src/commentclaims.{h,cpp}`; the file walk is `src/codewalk.{h,cpp}`.

Two buckets. `findings` are decided by the tool and go to check-code.
`candidates` need a reader's judgement and go to a readability lane. Each
row is `{id, file, line, kind, quote, why}`.

## Invariants

| # | Invariant | Test |
|---|---|---|
| 1 | Comments are `//` and `/* */` in C-family files, `#` in Python, shell, CMake and YAML files, and `--` in Lua. Text inside a string literal is not a comment. Consecutive line comments form one block. A directory walk reads the languages `codebase_index` indexes; a Lua, shell, CMake or YAML file is read when `paths` names it. | `CommentClaims.Inv1CommentsAreHarvested` |
| 2 | `missing_quotation` (finding): a double-quoted text of at least 12 characters which the existing file attributed to it does not contain. A file is attributed when its name sits beside the quotation with at most punctuation or one linking word between (`src/a.cpp says "…"`). Whitespace differences do not count; a quotation holding `...` is not checked. | `CommentClaims.Inv2QuotationMissingFromItsFile` |
| 3 | `dead_reference` (finding): `see X`, where X holds a `/` and no such file or directory exists under the root or the comment's directory, or X is `a::b`, or a `camelCase` or `snake_case` name written with `()` or in backticks, and no definition of its last part exists. A `see` inside a code span is not checked. Plain words, a bare name with neither, a bare file name, an all-caps name, a token starting with `-` (a flag), and Qt, `std::`, `boost::` and `testing::` names are not checked. | `CommentClaims.Inv3DeadReference`, `CommentClaims.Inv4InvariantIdsAndFlagsAreNotClaims` |
| 3a | ANTS-6350: a `see X` that matches the end of a project path is not dead, with or without the file's extension, on a whole path segment. Several matches still count as alive: the check reports references that name nothing, and does not guess which one was meant. A file in a noise directory does not count. | `CommentClaims.Inv3ShorterPathIsNotDead` |
| 3b | ANTS-6628: when the path index stops at its cap (200,000 entries), a `see X` path it cannot find is counted in `scanned.paths_unchecked` and not reported dead. | `CommentClaims.Inv3bCappedPathIndexCountsUnchecked` |
| 4 | `unknown_ticket` (finding): an id with a prefix the roadmap uses, absent from `ROADMAP.md` and `docs/roadmap/*.md`, and not cited in the changelog. An id with another prefix is not checked. `INV-<n>` names a spec invariant and is never a ticket, even where the roadmap quotes one. A prefix and its lowest item number come from items at the left margin, so an indented example bullet adds no prefix, and an id below that number is an example. `ANTS-0.7.52` is a version, not an id. An id repeated on one line is one finding. | `CommentClaims.Inv4UnknownTicket`, `CommentClaims.Inv4ChangelogIdIsKnown`, `CommentClaims.Inv4InvariantIdsAndFlagsAreNotClaims`, `CommentClaims.Ants7298ExampleIdsAreNotClaims` |
| 5 | `census_number` (candidate): an approximate number (`~140`), an `N-line` size, or a number of 2 or more before a plural noun (`the 5 keys`). Dates, versions, ids, time units and the units bytes, bits, degrees, radians and pixels are not counted. Nor is a number after `§`, `SS`, `$`, `section`, `step` or `decision`, nor an HTTP status before a verb (`404 keeps`, but not `404 files`). | `CommentClaims.Inv5CensusNumbers`, `CommentClaims.Inv5NumbersThatAreNotCounts` |
| 6 | A row's `id` is `file:line:kind:n`, with `n` counting rows of that kind on that line from 0, so it is the same on every run over the same text. | `CommentClaims.Inv6StableIds` |
| 7 | Tests and generated files are left out unless asked for. `limit` caps each bucket (default 500), and `scanned.rows_truncated` is true when it cut either; `scanned` holds the totals, the files and comments read, and how many symbols were not looked up because the walk was capped. | `CommentClaims.Inv7ScopeAndCounts` |
| 8 | A non-string `paths` entry or `limit` outside 1 to 5000 refuses `bad_args`. A path outside the root or missing refuses `bad_path`. | `CommentClaims.Inv8Refusals` |
| 9 | The verb is registered in `registerProjectScopedVerbs` with `CallerCwdContract::Required`, matches `callerCwdContractFor`, and its schema is a closed object. | `CommentClaims.Inv9Wiring` |
| 10 | Named in `paths`, a `.fish`, `.zsh` or `.ksh` file reads as `#` comments, and so does a file with no known suffix whose first line is `#compdef` or a `#!` naming a shell, Python, Ruby or Perl. A file still unread adds to `scanned.unread_files` and is named in `not_covered`, up to 20 names. `not_covered` also says a directory walk does not reach such files. | `CommentClaims.Inv10ShellFilesAndUnreadFiles` |
| 11 | A directory walk reads `.tsx`, `.jsx`, `.mjs`, `.cjs`, `.uc`, `.vsh` and `.fsh` files as C-family comments. An `.html` file stays unread. | `CommentClaims.Inv11MoreSlashCommentSuffixes` |
| 12 | Named in `paths`, a `.jsonc` or `.json5` file reads as C-family comments, `//` and `/* */`. A directory walk does not reach them, since `file_outline` cannot read them. (ANTS-6909) | `CommentClaims.Inv12JsonWithCommentsNamedInPaths` |
| 13 | Named in `paths`, every GLSL suffix `FileOutline::glslExtensions()` lists, and `.kts`, `.scala`, `.sc` and `.php`, reads as C-family comments: the scanner takes these suffixes from `FileOutline`'s lists rather than a copy of its own. (ANTS-7443) | `CommentClaims.Inv13SharedSuffixListsReachTheScanner` |
