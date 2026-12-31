# mcp_workspace_search — ANTS-1248 + ANTS-1452

Locks the wiring contract for the `workspace_search` MCP tool —
a ripgrep wrapper that replaces a typical `Bash grep -r ... src/`
pattern with structured `{matches[], truncated, elapsed_ms}` results.

Specs of record: `docs/specs/ANTS-1248-workspace-search-mcp-tool-ripgrep.md` (introduction, 10 INVs)
and `docs/specs/ANTS-1452-workspace-search-opts-gitignored-hidden.md` (`respect_gitignore` + `include_hidden`
opt-ins, 6 additional INVs). The numbered rows below are
source-grep; the behaviour cases named further down run the verb and
ripgrep on fixture trees.

## Invariants

| # | Statement |
|---|-----------|
| 1 | `cmdWorkspaceSearch(const QJsonObject &req)` is declared public on `RemoteControl` in `src/remotecontrol.h`, alongside the ANTS-1244 trio (`cmdRoadmapQuery`/`cmdTabList`/`cmdGetText`). |
| 2 | `cmdWorkspaceSearch` is defined in the remotecontrol TUs, and its code (the verb and the `WsSearch` steps above it) carries the 10 invariant anchors `// ANTS-1248-INV-1` through `// ANTS-1248-INV-10` (one per spec invariant). Each anchor sits next to the code that enforces it. |
| 3 | `rg` is invoked with shell-less argv — `QProcess::start(\"rg\", QStringList...)` (the two-argument form), **not** `QProcess::start(\"bash -c ...\")`, **not** the single-string `start(\"...\")` overload, **not** `system(`, **not** `popen(`. Source-grep negative check. |
| 4 | The IPC dispatcher in `RemoteControl::dispatch` routes `\"workspace-search\"` to `cmdWorkspaceSearch`. |
| 5 | The MCP `tools/list` block in `src/claudeintegration.cpp` registers a `\"workspace_search\"` entry with an `inputSchema` that declares `properties.pattern` plus `regex`, `lane`, `glob`, `max_results`, `context`, `case`. ANTS-1256 parity: the schema is not the shared `emptySchema`. |
| 6 | The `tools/list` schema in the claudeintegration sources has a `"workspace_search"` entry. |
| 7 | `ClaudeIntegration` declares `registerToolProvider` and the `m_toolProviders` registry, with `ToolHandler` aliasing `mcp::ToolHandler`, a `std::function<QString(const QJsonObject&)>` (ANTS-1253). |
| 8 | `src/mcptoolregistry.cpp` registers `"workspace_search"` with `registerToolProvider` and delegates to `cmdWorkspaceSearch`. |
| 9 | The body uses ripgrep flags `--json`, `--no-heading`, `--line-number`, `--threads`. These appear literally in `rcRgJsonArgv`, which `WsSearch::buildRgArgv` calls. `--max-columns` does not: rg ignores it under `--json` (ANTS-5530). The thread count itself is `kWorkspaceSearchThreads` (4 since ANTS-3732, was 1) and is deliberately NOT asserted — it is a tuning value, not a contract. |
| 10 | Hard kill is wired via `QTimer::singleShot(2000` (or equivalent constant naming) sending `terminate()`, then a 200 ms grace before `kill()` — INV-5 in the spec. |
| 1452-1 | `--no-ignore-vcs` and the bare `--no-ignore` umbrella appear in `remotecontrol.cpp`, gated on `respect_gitignore`. (ANTS-1452 INV-1). |
| 1452-2 | `--hidden` appears in `remotecontrol.cpp`, gated on `include_hidden`. (ANTS-1452 INV-2). |
| 1452-4 | `ok:true` envelope assigns `out["respect_gitignore"]` and `out["include_hidden"]` — caller can diagnose filter-induced 0-match results. (ANTS-1452 INV-4). |
| 1452-5 | `tools/list` schema in `claudeintegration.cpp` registers `"respect_gitignore"` and `"include_hidden"` as input properties. (ANTS-1452 INV-5). |
| 1452-6 | Parse calls use the default-preserving overload — `.toBool(true)` for `respect_gitignore`, `.toBool(false)` for `include_hidden` — so existing callers are unaffected. (ANTS-1452 INV-6). |
| 1304-1 | workspace_search parses `type=="context"` events from rg's JSON stream, guarded by `context > 0`. Source-grep: the `"context"` string literal appears in its code paired with a `context > 0` guard. (ANTS-1304 INV-1). |
| 1304-2 | When `context > 0`, the body assigns both `context_before` and `context_after` keys on each match. Source-grep: both literals appear inside the parse loop. (ANTS-1304 INV-2). |
| 1304-6 | tools/list description for `workspace_search` mentions `context_before` and `context_after` AND the `[0, 10]` clamp / `server-clamped` language for the `context` parameter. (ANTS-1304 INV-6). |
| 1304-7 | rg argv `--context` is gated on `context > 0` — backwards-compatible for callers that don't opt in. (ANTS-1304 INV-7). |

## Acceptance

Exit 0 = all 10 ANTS-1248 invariants and all 6 ANTS-1452 invariants hold.

Wired as a source file in `ants_add_gui_bundle(test_claude …)` in
top-level `CMakeLists.txt`. No per-feature `CMakeLists.txt`. Uses
the existing `SRC_CLAUDE_INTEGRATION_CPP_PATH`,
`SRC_CLAUDE_INTEGRATION_H_PATH`, `SRC_REMOTECONTROL_H_PATH`,
`ANTS_RC_SOURCES`, `SRC_MAINWINDOW_CPP_PATH` compile
defs already declared on `test_claude`.

## ANTS-4650 — a start failure names its cause

| # | Statement |
|---|-----------|
| 4650-1 | `RgDiagnosis::explain` returns a DIFFERENT sentence for each of four causes: a search root that no longer exists, rg absent from PATH, rg present but still starting when the wait expired, and rg present but refused by the OS. Two causes that read alike are two causes one of which gets the wrong repair. |
| 4650-2 | The absent branch names the PATH it searched; the still-starting branch names the timeout it exceeded and does NOT say ripgrep is missing; the refused branch carries `QProcess::errorString()`. |
| 4650-3 | No rg call site emits the retired single-cause string `rg failed to start (is ripgrep installed?)`. All three (`workspace_search`, `cited_by`, `co_change_family`) route through the shared diagnosis. |
| 4855-1 | An unknown `lane` refuses `bad_path` with `candidates`: the directories in the deepest folder of its path that exists, longest shared name start first, up to 10. Test: `McpWorkspaceSearch.Ants4855UnknownLaneNamesNearbyDirectories`. |
| 6188-1 | With `include_hidden` false, a zero or cut-off reply lists the hidden directories directly under the searched path in `hidden_dirs_skipped`, leaving out `.git`, and `hidden_dirs_hint` names the flag. Test: `McpWorkspaceSearch.Ants6188HiddenDirsAreNamed`. |
| 6679-1 | `count_only` combined with `files_only` or `matches_only` answers as `count_only` alone does, in the scan as well as the reply: a complete answer carries no `hidden_dirs_skipped`. Test: `McpWorkspaceSearch.Ants6679CountOnlyWinsInTheScan`. |
| 6202-1 | A zero reply from a glob holding `\|` carries `glob_hint`, naming the `{a,b}` form. Test: `McpWorkspaceSearch.Ants6202BarInGlobIsNamed`. |
| 6207-1 | A regex with look-around or a backreference runs through `--pcre2`. A ripgrep without PCRE2 refuses `rg_failed` with a `hint` saying so. Test: `McpWorkspaceSearch.Ants6207LookaroundRuns`. |
| 4851-1 | `multiline:true` with `regex:true` lets a match cross a line break: `line` is where it starts and `text` is folded to one line. A regex holding `\n` without it refuses `rg_failed` with a `hint` naming `multiline:true`. `multiline` without `regex` refuses `bad_args` with a `hint` naming `match_wrapped`. Test: `McpWorkspaceSearch.Ants4851MultilineRegexCrossesALineBreak`. |
| 5226-1 | An rg run that fails with nothing found (an error exit, a crash, or a hang past the wall budget) refuses with `ok:false` in every mode; it never answers `ok:true` with no matches. Test: `McpWorkspaceSearch.Ants5226FailedRunNeverAnswersEmpty`. |

The classifier is pure so the four branches are testable without making
ripgrep vanish — which is why the evidence is gathered at the spawn site and
passed in, rather than classified there.

## Out of scope

- Ripgrep's own correctness.
- Path-traversal / regex-DoS exploit attempts — the spec already
  audited these surfaces via cold-eyes; no fuzz harness here.
- Output-shape JSON validation. The `{matches[], truncated,
  elapsed_ms}` envelope is enforced by the body's own structure;
  source-grep covers the field names.

## ANTS-5117 — a slash glob under a lane

With `lane` set, a `glob` or `exclude_glob` entry that contains `/` is
resolved against the lane: `{alpha,beta}/*.cpp` under lane `tests/features`
matches `tests/features/alpha/*.cpp` and `tests/features/beta/*.cpp`. An entry
that already starts with the lane path, or starts with `**/`, is passed
unchanged, as is any entry with no `/`. *Test:*
`McpWorkspaceSearch.Ants5117SlashGlobResolvesUnderLane`, through the real verb
and ripgrep on a fixture tree.

## ANTS-6698 — a list of globs

`glob` takes a string or an array of strings, and a file matching any one is
searched. The 256-byte cap, the `..` check and the leading `!` check apply to
each entry, and one that fails refuses `bad_glob`; so does an entry that is
not text. `exclude_glob` is read by the same code. *Test:*
`McpWorkspaceSearch.Ants6698GlobTakesAList`.

## ANTS-5279 — one side of context at a time

`context_before` and `context_after` (each 0 to 10) set one side's window and
override `context` for that side; `context` still sets both. A side left
unset takes `context`. A symmetric request passes ripgrep `--context N` as
before. *Test:* `McpWorkspaceSearch.Ants5279AsymmetricContext`.

## ANTS-5278 — a bare identifier names the call-site verbs

When the pattern is a bare identifier, matches were found, and the call
asked for context or was cut off, the reply carries `call_site_hint` naming
`find_caller` and `trace`. It is a hint, never a refusal: a search for
mentions is a real question. *Test:*
`McpWorkspaceSearch.Ants5278BareIdentifierNamesCallSiteVerbs`.

## ANTS-4892 — a spilling reply says which files matched

When offload is on and the reply is large enough to spill, it carries
`files`: `[{file, count}]` in `files_only`'s shape, most-matched first, as
many rows as fit the spill layer's per-field cap (`kPreservedFieldMaxBytes`),
and `files_total`. A file named in a row's `also_at` counts too. The spill
keeps both as preserved top-level fields, beside `rows_preview`. A reply that
will not spill carries neither. *Test:*
`McpWorkspaceSearch.Ants4892SpilledSearchKeepsFileCounts`.

## ANTS-5588 — context lines go before rows

When offload is on, the reply would spill, and it fits inline without its
`context_before` / `context_after`, the reply drops both from every row, keeps
every row inline and carries `context_dropped: true`. A reply that would spill
either way keeps its context, because the spill file holds all of it. A reply
that fits keeps its context and carries no `context_dropped`. *Test:*
`McpWorkspaceSearch.Ants5588ContextIsDroppedBeforeRows`.

## ANTS-5348 — the last N matches of each file

`last_per_file: N` (1-500) keeps each file's last N matches, in file order,
and adds `file_totals`: `[{file, count}]`, every match in each matched file.
Rows it drops are the request, so they do not set `truncated`. A
`max_results` cap that lands inside a file keeps that file's newest rows and
sets `truncated`. With `offset` it refuses `bad_args`. *Test:*
`McpWorkspaceSearch.Ants5348LastMatchesPerFile`.

## ANTS-5705 — files marked as generated are left out

A file matching one of `ProjectSettings::generatedGlobs()` is not searched,
and the reply carries `generated_skipped`, the globs applied. With
`include_generated: true` those files are searched and the field is absent.
A `glob` equal to one of the globs searches that file; a wider `glob` does
not. *Test:* `McpWorkspaceSearch.Ants5705GeneratedFilesAreSkipped`.

## ANTS-8087 — paging meets every row

Rows are listed in path order, so `offset` pages neither repeat nor miss one.
Where the byte cap drops rows, `next_offset` points at the first one dropped.
Inside a Flatpak, a host with no `rg` answers `rg_failed`. *Tests:* the
`McpWorkspaceSearch.Ants8087*` cases.

## ANTS-8150 — a slow start is not a failure

`rg` may take as long to start as the search's own time budget, and what the
start used comes off that budget. A missing `rg` still fails at once. *Test:*
`McpWorkspaceSearch.Ants8150ASlowStartIsNotAFailure`.

## ANTS-8092 — odd names, odd bytes, and what was not searched

- A `lane` is a folder's name: `[`, `*` and the like in it are not a pattern.
- The user's own ripgrep config file is not read.
- A line that is not UTF-8 keeps its text, each bad byte shown as U+FFFD.
- `context_after` counts from the line a match ends on.
- `matches_only` obeys `max_match_bytes` and `max_bytes`, like the rows.
- A scan that found something but could not search every file or folder carries
  `scan_errors`, how many failed. It names no path (ANTS-1248-INV-8).
- In a Flatpak the timeout fallback's needle file sits where the host's git can
  read it. Not covered: it needs a real sandbox.

*Tests:* the `McpWorkspaceSearch.Ants8092*` cases.
