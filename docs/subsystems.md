# Ants Terminal — subsystem module map

Canonical per-subsystem reference for `src/`, **served on demand** by the
`subsystem` MCP tool (`op=map`). It deliberately lives **outside CLAUDE.md**
so the lane catalogue is not reloaded into every Claude session preamble
(ANTS-1292) — query it with the `subsystem` tool when you need a lane
summary.

**It is not what `indie_review_partition` returns, and has not been since
ANTS-4793.** That verb prefers `.indie-review/partition.json` when present,
and this project commits one. The two are different partitions on purpose,
at different granularities:

| | this file | `.indie-review/partition.json` |
|---|---|---|
| Serves | `subsystem op=map` — a human reading about one module | `indie_review_partition` — one review lane per entry |
| Granularity | fine, roughly per module | coarse, modules grouped into reviewable lanes |
| Coverage | the modules worth describing | **every** tracked `src/` file |

So a module absent here is not a module absent from review, and a lane name
here need not exist there. Where a reader wants "which lane reviews this
file?", the override answers it; this file answers "what does this module
do?". Keep this one in sync with the code the same way CLAUDE.md used to be
kept in sync.

Format contract (parsed by `SubsystemMap::parse`): the `## Module map
(src/)` H2 below, then one bullet per subsystem shaped as
``- `name` — summary`` (em-dash separator; multi-name and qualifier-paren
forms tolerated; two-space indented continuation lines append to the
summary).

## Module map (src/)

One line each — deep mechanism detail lives in the cited spec / the source.
Listed only where behavior isn't obvious from the name.

- `vtparser` — VT100/xterm state machine. Emits `VtAction` structs
  (Print/Execute/CSI/ESC/OSC/DCS/APC).
  Run `tools/vtparser-diff.sh` to compare its actions with an earlier revision.
- `terminalgrid` — cell grid + scrollback + cursor + modes. Owns OSC 8
  hyperlinks, OSC 52 clipboard, OSC 133 shell integration, OSC 9/777
  notifications, OSC 9;4 progress (peek-disambiguated from OSC 9), Kitty
  keyboard protocol, Sixel/Kitty-APC/iTerm2 images, DA/CPR/DSR response
  callback, per-line `combining` side-table (zero cost when absent),
  soft-wrap reflow on resize.
- `programstatus` (`ants_vt_lib`) — reads what a program says it is doing
  (OSC 7501) and keeps the newest report per id. `terminalgrid` holds one per
  terminal; the tab dot, the Waiting page and the notices show it. ANTS-8107.
- `inlineimagedecode` (`ants_core_lib`) — decodes iTerm2 and Kitty PNG
  inline images, and reads a Kitty image sent as a file (`t=f`, `t=t`).
  `VtStream` runs it on the parse worker and ships each image beside its
  batch, so the GUI thread places an image without decoding it. ANTS-1061.
- `kittyplaceholder` — resolves Kitty Unicode placeholder cells (U+10EEEE)
  to an image, row and column, and the part of the image a run of them
  shows. `TerminalWidget` draws them. ANTS-7203.
- `foldedview` (`ants_vt_lib`) — maps terminal rows to history lines across collapsed output. ANTS-7893.
- `terminalwidget` (QWidget) — QPainter + QTextLayout renderer with
  HarfBuzz ligatures. SGR mouse, focus reporting, sync output, undercurl,
  per-pixel bg alpha. (Was QOpenGLWidget pre-0.7.4; glyph-atlas
  `GlRenderer` retired in 0.7.44.)
- `terminalref` (`ants_vt_lib`) — finds a commit hash or roadmap id in a
  line of terminal text, and looks an id up in the roadmap files.
  `MainWindow::openReference` opens what Ctrl+click picked. ANTS-7882.
- `shellhistory` (`ants_core_lib`) — reads the tail of the shell's history
  file for autocomplete. `TerminalWidget` runs it on a worker. ANTS-5685.
- `themes` (`ants_vt_lib`) — the built-in colour themes, and the user's, read and
  checked from `~/.config/ants-terminal/themes/`. `themeimport` plans imports and
  writes imported or saved themes. The import window can try colours locally.
  Saving in the themes folder updates every window through Reload User Themes.
- `ptyhandler` — forkpty + QSocketNotifier.
- `claudeupdatewrapper` (`ants_core_lib`) — writes the `claude` wrapper
  (`packaging/claude-wrapper/claude`) at start and gives each tab's shell its
  PATH entry and bash function, so Claude Code updates before a session.
  ANTS-7844. It also writes the add-on (`packaging/claude-mod/`) the wrapper
  loads into each session: `register.js` puts `masking.js` on Claude Code's
  hooks, which hides secret values from Claude through `secrets.js`.
  ANTS-7225. Its `limits.js` writes the Claude plan's use for `planusage`, its
  `requests.js` does what `claudeaddon` asks of a session, and its `context.js`
  writes how big a chat's window is and what fills it. Its `repeats.js` tells
  Claude and `claudeaddon` when Claude goes round in circles (ANTS-5164).
- `commandledger` (`ants_mcpcore_lib`) — records finished tab commands and
  short failure output in `commands.sqlite` on a worker. Both MCP servers read
  it with `command_history`. It shares `sqlitestore.h` with `knowhowstore`
  for connections and file permissions. ANTS-5163.
  `recent_errors` uses it to link recurring failures to likely fixes (ANTS-5168).
- `commandblockfile` (`ants_core_lib`) — a finished command's output in a private
  file, and the line that names it in a chat. `MainWindow::giveOutputToClaude`
  uses it. ANTS-5180.
- `diffblocks` (`ants_core_lib`) — the blocks in Review Changes, which ones are
  kept, and how to keep, undo and restore them with a private copy. ANTS-8111.
- `changesteps` (`ants_core_lib`) — groups files in Review Changes by the last
  prompt that changed them in the tab's Claude chat. ANTS-5170.
- `turnsnapshot` (`ants_mcpcore_lib`) — a copy of a project's files before each
  Claude step, and putting them back. `turnstore` is the private git store of those
  copies, outside the project. `ants-mcpd --snapshot-turn` takes one, started by
  `hooks/ants-turn-snapshot.sh`; `turnundodialog` (`ants_dialogs_lib`) is the
  window. ANTS-5171.
- `diffrisks` (`ants_core_lib`) — the “Worth a closer look” list and file notes
  in `diffviewer`. `specscan` (`ants_mcpcore_lib`) finds documents that name
  each path, sharing the first pass of `invariant_check`. ANTS-5179.
- `diffcomments` (`ants_core_lib`) — which file and line a line of a diff is, and
  the message that holds the user's comments. `diffcommentspanel` collects them in
  Review Changes, and `MainWindow::giveComments` puts them in the chat. ANTS-8110.
- `claudeaddon` (`ants_claude_lib`) — asks Claude Code sessions to do something, by
  adding a line to a file the add-on listens to: compact one chat (the status
  bar's Compact button, ANTS-7212), reconnect Ants MCP in every session (Tools →
  Claude Code, ANTS-6727), or write down what fills a chat (ANTS-5174). It also
  reads how big each chat's window is, and which chats go round in circles, and
  tells when a Claude runs without the add-on: the status bar then says "Keys not
  hidden" (ANTS-8139).
- `mainwindow` (`ants_chrome_lib`) — the window: tabs, panes, menus,
  sessions, quake mode, the MCP providers that read tab state. Its
  implementation is `src/mainwindow.cpp` plus the `src/mainwindow_*.cpp`
  pieces named in `ANTS_MAINWINDOW_SOURCES_REL`, each named for its
  concern, with shared helpers in `src/mainwindow_internal.h` (ANTS-1043,
  ANTS-1677).
- `auditdialog` — static-analysis panel. Filter→enrich→render pipeline:
  parse → drop/suppress/dedup → comment-string + mypy fold → cap →
  enrichment (snippet ±3, git blame, confidence 0-100) → trend →
  SARIF v2.1.0 / HTML. `.audit_suppress` *marks* findings (SARIF
  `suppressions[]`), doesn't drop. Recognises foreign suppression markers
  (NOLINT, cppcheck-suppress, noqa, nosec, nosemgrep, #gitleaks:allow,
  eslint-disable-*, pylint: disable) + native `// ants-audit: disable[=rule]`.
  Its implementation is `src/auditdialog.cpp` plus the `src/auditdialog_*.cpp`
  pieces named in `ANTS_AUDITDIALOG_SOURCES_REL`, with shared helpers in
  `src/auditdialog_internal.h` (ANTS-1044, ANTS-1677). `src/auditlinecache.h`
  holds the run's bounded cache of file lines (ANTS-6520).
- `auditengine` (Qt6::Core) — pure-function counterparts of the dialog
  pipeline; non-GUI consumers (CI, ants-helper, MCP) link this without
  Qt6::Widgets. ANTS-1119.
- `auditcache` (Qt6::Core) — per-project `.audit_cache/` for `audit_run`:
  SARIF + `index.json` manifest, atomic via QSaveFile + 0600, retention
  reaper caps history at 10. Spec ANTS-1555.
- `audithygiene` — splices project-local scanner config into invocations
  (`.semgrep.yml` → `--exclude-rule`; `pyproject.toml` ruff S-codes →
  bandit `--skip`).
- `auditproject` (Qt6::Core, `ants_audit_lib`) — a project's languages with
  their byte share, and its manifests, from `git ls-files` or a bounded walk.
  `AuditDialog` offers only the checks they fit. Tables shared with Hearth.
  ANTS-7974.
- `auditautofix` (Qt6::Core, `ants_audit_lib`) — native safe-list
  auto-fixer; `planRepair` returns a behaviour-neutral one-line `Repair`
  only for provable cases (dead `#include`, dead `Q_UNUSED`, expired TODO,
  `//word`→`// word`), atomic write + stale-plan refusal. Opt-in
  "Auto-fix safe" button only, never on a scan. ANTS-1719.
- `falseposledger` (Qt6::Core, `ants_core_lib`) — prose-grain
  false-positive ledger `.ants_review_falsepos.jsonl`, shared by
  /cold-eyes, /indie-review, /test-audit. Reads, and appends through `appendEntry` (ANTS-2129).
  Distinct from line-grain `.audit_suppress`. ANTS-1457; standard
  `docs/standards/audit-false-positives.md`.
- `auditfpledger` (Qt6::Core, `ants_core_lib`) — fingerprint-keyed
  learned-FP ledger for static-audit findings (`learned-fp.jsonl`);
  fingerprint is line-INDEPENDENT so a learned FP survives line shifts, and
  lapses when the flagged code changes (ANTS-7976).
  `applyLearnedFpSuppressions` MARKs (not drops). Code-grain sibling of
  `falseposledger`. ANTS-1708.
- `featurecoverage` — in-process audit lanes via
  `AuditCheck::inProcessRunner`: `spec_code_drift`,
  `contract_doc_drift` (ANTS-3600 — back-ticked literals in
  `docs/standards`/`docs/specs` that no longer appear in project sources),
  `changelog_test_coverage`. (`test_health` is shell-side in
  `auditdialog_catalogue.cpp`.)
- `markdownscan` (Qt6::Core, `ants_core_lib`) — shared CommonMark fence
  primitives (`fenceRe` / `fenceOpenerChar` / `fenceMask`), hoisted from the
  verbatim copies in `feedbackfile`/`speclog`. Consumed by `feedbackfile`,
  `speclog`, `featurecoverage` (contract_doc_drift), `docintegrity`. ANTS-3603.
- `docfinding` (Qt6::Core, `ants_core_lib`) — the one finding shape the
  doc-lint verbs share: `Finding{verb, kind, file, line, message,
  autoFixable, emissionIndex}`, `toJson` and `countsByVerbAndKind`.
  `emissionIndex` is an in-process sort tiebreak and is never serialised.
  Also fixes the family's engine calling convention (text in, never opens
  the document; anything `ants_core_lib` cannot see is injected via
  `Options`). Blocker for `docdedup`/`docsymbols`/`speclint`, composed by
  `doclint`. ANTS-3664.
- `docintegrity` (Qt6::Core, `ants_core_lib`) — deterministic doc-integrity
  engine: dead anchors, broken relative links, TOC coverage over a doc set.
  GitHub-compatible `gfmSlug`, fence-aware. Powers the `doc_integrity` MCP verb
  and the cold-eyes Phase-1e feed (`doc_integrity[]` in the brief). ANTS-3601.
- `doccitations` (Qt6::Core, `ants_core_lib`) — the citation SCAN layer: what
  does this document cite? A pure function — document text in, citation tokens
  out — with no filesystem, path resolution or status taxonomy; those belong to
  the read path that consumes it. Consumes `MarkdownScan`'s fenceMask +
  codeSpans. Matching is two-stage, a permissive RECOGNISE pass then a VALIDATE
  pass, so a token that fails to match can still be REPORTED rather than
  vanishing. Powers the `doc_citations` MCP verb. ANTS-3653.
- `docsymbols` (Qt6::Core, `ants_core_lib`) — resolves the identifiers a doc
  asserts something about: harvests inline code spans matching
  `ident(::ident)*()?`, applies six exclusions (paths, `doc-examples` regions,
  a short-lowercase floor, language keywords, and the injected MCP
  verb/argument vocabulary), then calls `SymbolQuery::findDefinition` per
  distinct needle. REPORT-ONLY — no severity, nothing auto-fixable; a needle
  the run never looked up is `not_checked`, never `unresolved`. Powers the
  `doc_symbols` MCP verb. ANTS-3661.
- `trace` (`src/trace/`, `ants_trace_lib`) — the `trace` MCP verb's engine:
  walks the project, parses each file naming the symbol with the vendored
  tree-sitter grammars (`third_party/`, `ants_treesitter_lib`) and its
  `assets/trace-queries/<lang>.scm` query (NASM files with `asmrows`, a line
  reader, ANTS-6779), follows callers and callees up to three calls away
  (`depth`), and joins docs, spec invariants and roadmap items. Linked into `ants-mcpd` and `test_trace` only, never
  `ants-terminal`. ANTS-5734.
- `speclint` (Qt6::Core, `ants_core_lib`) — the greppable half of the
  spec-format contract, which `/cold-eyes` § 1e hand-rolls every pass:
  `invariant_no_test`, `invariant_id_gap`, `loop_row_no_outcome`,
  `command_test_no_expectation` (a candidate — no subprocess is ever run),
  `invariants_unparsed` and `missing_section`. Consumes `SpecParse::parseSpecBody` for what each
  invariant says, but owns the id list itself via a fence-aware anchor scan
  confined to the Invariants section — the parser's table branch drops a row
  whose surface cell is empty, which is the very defect the check names.
  Tombstones (`*moved to <ID>*`, `*withdrawn — …*`) are exempt from both
  invariant checks. `missing_section` runs only when the project's format
  standard carries a `<!-- required-sections -->` block. Two here do, and
  ANTS-4895 puts a project's own `specs.md` ahead of the mirrored
  `spec-format.md`, so this project's own list runs against its specs;
  `sections_source` names the file consulted. ANTS-4127 adds
  three more kinds to the same walk — `test_surface_absent`,
  `test_surface_unresolved` and `test_surface_unwired` — resolving a
  `tests/features/<name>` a clause NAMES against disk and against
  `CMakeLists.txt`, bucketed by the spec's own `**Status:**` so only a
  shipped one yields a finding; wildcards are not resolved. Both filesystem
  facts are injected through `Options` like `requiredSections`, so the engine
  still opens nothing, and an empty set means skip rather than fail. Powers
  the `spec_lint` MCP verb. ANTS-3662, ANTS-4127.
- `codewalk` (Qt6::Core, `ants_mcpcore_lib`) — the source files a readability
  verb reads: `paths[]` under the project root resolved into files, leaving
  out tests and generated files unless asked. Holds the shared
  generated-file predicate (ANTS-4120). ANTS-5787.
- `filepurpose` (Qt6::Core, `ants_mcpcore_lib`) — one line on what a file
  is for, from the comment it opens with. `codebase_index` and the File Map
  window show it. ANTS-4914.
- `symbolrank` (Qt6::Core, `ants_mcpcore_lib`) — ranks symbols by following
  identifier uses from changed files for `codebase_index`. ANTS-5176.
- `indexcache` (header only) — the on-disk cache `codebase_index` and
  `docs_index` share: its path, its read and its atomic write (ANTS-6592).
- `functionsizes` (Qt6::Core, `ants_mcpcore_lib`) — the `function_sizes`
  verb's seam: FileOutline's functions measured to their closing brace, or by
  indentation for Python, and ranked longest first. ANTS-5787.
- `sourcescrapes` (Qt6::Core, `ants_mcpcore_lib`) — the `source_scrapes`
  verb's seam: the tests that read a source file as text, through the root
  `CMakeLists.txt`'s path definitions (`BuildTargets::pathDefinitions`),
  helpers and variables, and the strings each looks for. ANTS-5602. Python
  and shell tests get a line scan for reads only. ANTS-6180.
- `anchorhold` (Qt6::Core, `ants_mcpcore_lib`) — whether a file holds the
  text or regex a test searches for, now and at a git revision; `source_scrapes`
  uses it to charge an anchor to its holder and for `lost_since`. ANTS-6280.
- `commentclaims` (Qt6::Core, `ants_mcpcore_lib`) — the `comment_claims`
  verb's seam: comments harvested by each file's comment syntax and checked
  for missing quotations, dead `see` references and unknown ticket ids, with
  census numbers listed for a reader. ANTS-5786.
- `duplicateblocks` (Qt6::Core, `ants_mcpcore_lib`) — the `duplicate_blocks`
  verb's seam: compared lines matched in order across files, drifted copies
  kept in one group, pair matches joined so three copies are one group.
  ANTS-5785.
- `githooksreport` (Qt6::Core, `ants_mcpcore_lib`) — `git_state
  op:"hooks"`: the facts about a repository's push gate, with the
  machine-wide hook asked for its own discovery list. No verdict.
  ANTS-5505.
- `docdedup` (Qt6::Core, `ants_core_lib`) — near-duplicate passage detection
  across a doc set: paragraph segmentation (a list item is one passage, marker
  line included), word 3-gram shingles, exact Jaccard, and connected-component
  clustering so N docs sharing one stanza are one finding rather than
  N(N−1)/2. Fence-aware via `MarkdownScan`. The family's one **corpus-scoped**
  engine — `Accumulator::add` per document then `finish()` once, because a pair
  needs two documents — and so ANTS-3664 § 2.3's stated exception to the
  per-document signature. Candidate gathering is pruned by `maxPostings`;
  scoring never is, which is the seam INV-1 and INV-7 each govern one half of.
  REPORT-ONLY: which copy is canonical is a judgement, so nothing is ever
  auto-fixable and ANTS-3669 refuses to fix one by name. Powers the `doc_dedup`
  MCP verb. ANTS-3660.
- `docfacts` (Qt6::Core, `ants_core_lib`) — `doc_lint`'s sixth checker, four
  document-fact kinds: `invariant_duplicate`,
  `leaked_markup`, `version_drift`, `verb_arg_unknown`. Native (text in); the
  project version and the verb-argument map are injected. Report-only. No
  standalone verb. ANTS-5506.
- `doclint` (Qt6::Core, `ants_core_lib`) — composes the six deterministic doc
  checkers over ONE enumeration and one shared read, so a review pre-pass is one
  call rather than five that each re-walk the tree. The four native checkers
  take document text and share that read; `docintegrity` and `doccitations` are
  frozen engines reached through pure adapters and re-read the document
  themselves, which is why the per-document open budget is three rather than
  one. Never enumerates — the verb layer hands it a path list — but owns the
  CAPS, because eliding a document is an observable outcome a test must drive.
  Findings come back in a total order (file, line, verb, kind, message,
  `emissionIndex`) so two runs diff cleanly. Per-checker eligibility keeps
  `speclint` to documents under the project's specs dir. REPORT-ONLY in this
  phase; the fix path is ANTS-3669. Powers the `doc_lint` MCP verb. ANTS-3663.
- `focusedtest` (Qt6::Core) — resolves the `focused_test` MCP tool:
  changed files → `ctest -R` patterns via `tests/coverage-map.json`, with
  a basename heuristic and a full-suite fallback. Local test history adds
  names for files without explicit entries. See ANTS-1302 § 3.3.
- `testhistory` (Qt6::Core, `ants_mcpcore_lib`) — keeps bounded test
  history and compares named results on identical code for `test_results`
  and `focused_test`. ANTS-5175, see ANTS-1300 § 3.3.3.
- `testrunners` (Qt6::Core, `ants_mcpcore_lib`) — the test runners
  `test_results` and `focused_test` understand beyond ctest: pytest, jest,
  vitest, cargo and go. Detects a project's runner from its marker files,
  parses each runner's text output into `TestResCache::ParsedTests`, and
  builds `focused_test`'s command. Spawns nothing. Spec ANTS-5503.
- `mcpprojection` (Qt6::Core) — `fields=` response projection for MCP
  read tools; `projectFields`, universal since ANTS-4524 (read the
  predicate for the current allowlist — it grows a verb at a time, and a
  count stated here goes stale on the next addition). ANTS-1720.
- `mcpquerymatch` (Qt6::Core) — `roadmap_query`'s text matcher
  (`QueryMatcher`, `QueryMode`): substring, whole-word or regex, shared by
  the `query`, section and body filters. ANTS-4367, ANTS-5104.
- `mcpundeclaredargs` (Qt6::Core, `ants_core_lib`) — survey ledger of the
  argument names callers send that a verb does not declare. One JSONL line
  per call, names only, never values. `finishToolDispatch` writes it in a
  process that set a path: `ants-mcpd` and the terminal. ANTS-4659.
- `briefdispatch` (Qt6::Core, `ants_core_lib`) — shared dispatch-brief
  composer for the review-dialog family: `fenceBody` (4-backtick
  fence-hardening kernel), `inlineBodies`, `inlineRelevantSections`
  (keyword-sliced cross-ref docs). ANTS-1727.
- `llmclient` (Qt6::Core+Network, `ants_core_lib`) — OpenAI-compatible
  streaming chat client (request build, SSE drain, 10 MiB caps, scheme
  allowlist, OWASP LLM06 scrub). Static test seams for parse/scrub/cap.
  Drives `AiDialog`'s network. ANTS-1727.
- `llmdispatcher` (Qt6::Core+Network, `ants_core_lib`) —
  bounded-concurrency pool over `LlmClient`; `maxConcurrent` clamped
  `[1,4]` (`ai_review_concurrency`, default 2). ANTS-1727.
- `reviewdialogbase` (`ants_dialogs_lib`) — shared QDialog scaffold for
  the v2 review-dialog family. Owns partition tabs, Dispatch button (→
  `LlmDispatcher`), results host, Fold-into-ROADMAP. Hooks:
  `derivePartition` / `briefWork` / `onAllReportsCollected` /
  `performFoldIn`; each lane's brief is built on a worker thread
  (ANTS-5624). Base provides fold-in *helpers*, not an orchestrator
  (the subclass owns the sequence, so engine-owned fold-in doesn't
  double-allocate). ANTS-1721.
- `coldeyesdialog` (`ants_dialogs_lib`) — native in-app cold-eyes doc
  review over `ColdEyesEngine`. Composes its own inlined-bodies brief
  (not the engine's paths-only manifest), 200 KiB cap; corroborates via
  cross-doc diff. Tools › Review. Spec ANTS-1721.
- `testauditdialog` (`ants_dialogs_lib`) — native in-app test-suite
  review over `TestAuditEngine`. Per-chunk lanes; `briefFor` retries once
  on `stale_partition`; fold-in calls engine `foldIn` DIRECTLY (engine
  owns ID allocation). Resume via `SessionMemoryEngine`. Tools › Review.
  Spec ANTS-1722.
- `indiereviewdialog` (`ants_dialogs_lib`) — native in-app source-code
  review over `IndieReviewEngine` (one lane per module-map subsystem).
  REUSES the engine's `assembleBriefForDispatch` (already FP-injected +
  fenced); only sum-caps. Tools › Review. Spec ANTS-1258.
- `welcomedialog` (`ants_dialogs_lib`) — the first-run welcome: thanks, a
  feature summary, setup rows and donation links. Opens once per config
  (`ui.welcome_shown`) and from Help › Show Welcome. Spec ANTS-5558.
- `whatsnew` (`ants_dialogs_lib`) — Help › What's New: each release's
  highlights from `assets/whats-new.md`, opened once after an update
  (`ui.last_seen_version`). ANTS-2171.
- `reportissue` (`ants_dialogs_lib`) — Help › Report an Issue: a bug-or-idea
  dialog that opens GitHub's issue form pre-filled with the system details,
  and warns before a debug log is shared. ANTS-6911.
- `claudesessionrequest` (`ants_dialogs_lib`) — Ants' side of the copied
  Intelligent UI plugin (`claude-plugins/ants-intelligent-ui/`):
  `ClaudeSessionRequests`, the session socket that opens a new Claude tab
  for a "Resume in new session" click and the `--claude-session` client;
  `ReplyPagesSwitch`, the Settings switch that installs the plugin. Spec
  ANTS-7912.
- `filemap` (`ants_dialogs_lib`) — lists a project's files from git with
  their sizes, line counts and purpose, and builds the folder tree with
  totals.
  `filemapdialog` is the window the File Map button opens. ANTS-7900.
- `claudefreshstart` (`ants_dialogs_lib`) — types `/clear` into a Claude
  tab, waits for Claude Code to record a new idle session, then sends the
  selected text as its first prompt. ANTS-7883.
- `claudeplugincli` (`ants_dialogs_lib`) — the `claude plugin` commands the
  two Settings switches run in the background, and the readers for their
  `--json` listings.
- `worktreesession`, `worktreedialogs` (`ants_dialogs_lib`) — The File menu
  opens Claude on its own branch and offers to merge the work, remove the
  folder or keep it. Git runs on a worker thread. ANTS-8112.
- `projecttemplate`, `newprojectdialog` (`ants_dialogs_lib`) — File › New
  Project: copies a template folder, fills its `{{NAME}}` blanks, runs git,
  turns on the template's hooks, registers the project through
  `ants-mcpd --call` and commits, on a worker thread. ANTS-1057.
- `claudemodelchoice` (`ants_mcpcore_lib`), `claudemodeldialog`
  (`ants_dialogs_lib`) — Tools › Claude Code › Model and Effort for New Chats:
  a project's own choice, in its `.claude/settings.local.json`, and a timed one
  for every project, which the `claude` wrapper adds at each start. ANTS-6838.
- `workflowdialog`, `mcpdrunner`, `releasebox`, `upkeepbox`
  (`ants_dialogs_lib`) — Tools › Workflow: runs a project's checks, adds to its
  roadmap and changelog and changes its version, each step one
  `ants-mcpd --call` child process. `releasebox` runs the project's own release
  commands; `upkeepbox` looks for leftovers and starts a test file from a
  spec. ADR-0006, ANTS-1108.
- `workflowpack` (`ants_dialogs_lib`) — `WorkflowPackSwitch`, the Settings
  switch that installs the Claude Code workflow pack Ants carries
  (`share/ants-terminal/claude-workflow/`) after a token-cost warning.
  ANTS-5570.
- `claudesetup` (`ants_dialogs_lib`) — the setup actions the welcome dialog
  and Settings share: the Claude Code hooks, registering `ants-mcpd` with
  `claude mcp add`, the optional CLAUDE.md note, shell integration. Spec
  ANTS-5558.
- `jsonlayout` (`ants_mcpcore_lib`) — writes a changed JSON object over the
  text it was read from, keeping its key order and indentation. Every writer
  of Claude Code's settings files uses it. ANTS-5561.
- `selfupdate` (`ants_dialogs_lib`) — the AppImage self-updater's pure
  parts: signed-manifest verification (libsodium, optional), install kind,
  the in-place download and swap (`Session`), the relaunch command, and
  `compareSemver`. Spec ANTS-5560.
- `appimageenv` (`ants_mcpcore_lib`) — run at start-up: drops
  `packaging/appimage/AppRun`'s OpenSSL 3 shim directory from
  `LD_LIBRARY_PATH`, so tab shells never inherit it, and an `APPIMAGE`
  inherited from another program's AppImage. ANTS-5574, ANTS-8059.
- `updatedialog` (`ants_dialogs_lib`) — the update dialog: Update now / Skip
  / Later, the download progress, then Restart now / Restart later. Spec
  ANTS-5560.
- `remotecontrol` — Kitty-style JSON-over-Unix-socket IPC. Verbs: `ls`,
  `send-text`, `new-tab`, `select-window`, `set-title`, `get-text`,
  `launch`, `tab-list`, `roadmap-query`, `workspace-search`,
  `file-outline`, `find-definition`, `find-caller`, `similar-code`,
  `git-state`, `subsystem`; and, only on an instance launched with
  `--e2e`, `inject-key`, `inject-click`, `resize-window`, `grab-image`.
  Trust model:
  UID-scoped + 0700 perms + `lstat`-checked `S_ISSOCK`.
  **The class is split across `remotecontrol_*.cpp` translation units
  (ANTS-3833, ANTS-3855, ANTS-4620, ANTS-4622, ANTS-7431), each with its own
  entry below.** `src/remotecontrol.h` is unchanged; only the bodies were cut, and
  `remotecontrol.cpp` keeps the shared `rcdetail` helper pool.
  `CMakeLists.txt`'s `ANTS_RC_SOURCES_REL` names the TUs in slice order, and
  the `ANTS_RC_SOURCES` compile definition carries the same order to the test
  tree, where `ants_test::slurpRemoteControl()` reads the whole set. ANTS-4932
  splits the list by filter: `remotecontrol_terminal.cpp`, which holds the
  `dispatch` chain and the `--remote` socket, goes to `ants_core_lib`; every
  other TU is window-free and goes to `ants_mcpcore_lib`. A new verb's body
  goes in its family's TU, its `dispatch` routing entry in
  `remotecontrol_terminal.cpp`. Cross-TU helpers are declared in
  `src/remotecontrol_internal.h`, which nothing outside the list may include.
  **Position in that list is load-bearing**, and the `TU n/N` header ordinals
  track it: a TU that is a SLICE of the pre-split file is inserted at its
  slice position, one that never existed there is appended, so the
  two-anchor scrape windows the tests use do not silently move.
- `remotecontrol_terminal` — the `--remote` socket and `dispatch()`, then the
  terminal and window verbs: tabs, windows, text send and capture, plus the
  `--e2e` input-injection and screenshot verbs (`cmdSendText`, `cmdGetText`,
  `cmdTabList`, `cmdInjectKey`, `cmdGrabImage`). The one GUI-side TU.
- `remotecontrol_roadmap_shared` — the `rl*` helpers the roadmap write TUs
  share, the store access every roadmap verb uses and the pass-headings write
  ops.
- `remotecontrol_roadmap_query_verb` — the roadmap READ surface
  (`cmdRoadmapQuery`: bullets, bundles, reports), the `cmdRoadmapLog` op
  dispatcher, and the roadmap test hooks. Cut from `remotecontrol_roadmap_shared` at
  the line cap (ANTS-5319).
- `remotecontrol_changelog` — reads and writes `CHANGELOG.md`: section
  queries, and entry appends singly or in batches.
- `remotecontrol_roadmap_log` — single-item roadmap writes: append a bullet,
  flip its status, amend its body or one trailer column.
- `remotecontrol_roadmap_log_batch` — multi-item roadmap writes and section
  surgery: batch append and flip, bundle rows, create / retitle / rotate a
  section. Cut out of the TU above when it reached ANTS-3833 INV-6's line
  cap, and INSERTED at its slice position rather than appended (ANTS-4620).
- `remotecontrol_workspace` — code navigation and file I/O: search, outline,
  region reads, `apply_edits`, the codebase and build-target index, and
  `mutation_probe`.
- `remotecontrol_docs` — documentation health: the docs index, integrity /
  citation / dedup checks, spec lint and conformance, and the per-project
  `.ants/project.json` settings verb.
- `remotecontrol_feedback` — the cross-session feedback files (read and
  write, through `feedbackstore`) and the helpers that find them, spec-file
  writes, and audit false-positive bookkeeping.
- `remotecontrol_roots` — the `caller_cwd` → project-root resolvers every
  verb depends on (`resolveRootCanonical`, `ants::resolveCallerCwdRoot`).
- `remotecontrol_gitstate` — `git_state`: the op dispatch and the status /
  log / diff / rename_sweep plumbing.
- `remotecontrol_client` — the `--remote` command-line client
  (`runClient`).
- `remotecontrol_state` — session orientation and "where am I" state
  (subsystem, audit, spec), and the per-session advisory verbs
  (`invariant_check`, `task_priors`, `project_conventions`,
  `focused_test`).
- `remotecontrol_symbols` — the symbol-lookup verbs (`find_definition`,
  `find_caller`, `similar_code`).
- `remotecontrol_review` — the AI-reviewer pipeline (partition, brief,
  dispatch, corroborate), plus `verify_changes` and `token_usage`.
- `remotecontrol_coldeyes` — the cold-eyes document-review verbs, alongside
  session memory, workflow / layout state, and build and test reporting.
- `remotecontrol_roadmap_backfill` — one-off git walk that dates roadmap rows
  predating forward ship-date stamping (`roadmap_log op:"backfill_dates"`).
- `remotecontrol_roadmap_repair` — recovers trailer values migration cut
  short, by re-parsing each bullet's stored prose (`op:"repair_trailers"`).
- `remotecontrol_roadmap_publish` — publishes the store to `ROADMAP.md` with
  no semantic change (`op:"render"`).
- `remotecontrol_session_message` — thin handler for the cross-session
  mailbox verb; the store does the work.
- `remotecontrol_colony` — the `colony` verb: resolves the caller to a project
  and to worker or orchestrator. `colonyqueue` holds the rules (ANTS-4908).
  `colonyspawn` holds those of `colony_spawn`, which opens a worker's tab
  and is handled in `remotecontrol_terminal` (ANTS-4909).
- `remotecontrol_roadmap_lock` — the roadmap lock: shared holds for
  `roadmap_log`, exclusive for `roadmap_migrate`, and the per-root writer
  turn, across threads and processes (ANTS-5086, ANTS-5420).
- `gitrepo` (header only) — a checkout's repo root, the git directory a
  `.git` entry names (worktrees included) and its branch, read without
  running git. The branch chip, the visibility badge and `rcGitDirOf`
  share it (ANTS-6187).
- `repobadge` (header only) — the one GitHub query behind the visibility badge,
  the open pull request and issue counts and the branch's latest checks, and the
  text of the last two (ANTS-6295, ANTS-7221).
- `utf8cut` (header only) — cuts UTF-8 bytes to a byte budget on a character
  boundary. A new byte-budget clip calls it rather than adding a copy
  (ANTS-6269, ANTS-6592).
- `utf16append` (header only) — writes a codepoint as UTF-16 and counts its
  units. `TerminalWidget`'s line text and the scrollback exporter encode
  through it (ANTS-6615).
- `gitorigin` (header only) — the GitHub `owner/name` of a checkout's
  `origin`, and of every GitHub remote (ANTS-6726), read from `.git/config`.
  Shared by `session_message` op `projects` and the status bar's repo label
  (ANTS-6720).
- `remotecontrol_know_how` resolves the caller's folder for `know_how`
  (ANTS-6310) and `command_history` (ANTS-5163).
- `remotecontrol_run_trace` — thin handler for `run_trace`, which records a
  review run's trace-index row; the seam is `runtraceverb` (ANTS-5299).
- `dependencyinventory` — `dependency_inventory`: what a project pins, read offline
  from tracked files; its handler is in `remotecontrol_docs` (ANTS-5515).
- `remotecontrol_ci` — thin handler for `ci_report`, and `session_orient`'s
  `ci_report` block (ANTS-6399). Its seams follow.
- `ciworkflows` — reads budgets and cache steps from `.github/workflows`.
- `cihistory` — every `gh` call `ci_report` makes, bounded.
- `githubfile` — `github_file`: a file of a GitHub repository at a tag, branch
  or commit; its handler is in `remotecontrol_ci` (ANTS-5347).
- `ghcli` — the environment, result and single call that `cihistory` and
  `githubfile` share for running `gh`.
- `cireport` — the pure analyser: run history in, findings out.
- `versioncheck` — `version_check`: does each file `.claude/bump.json` lists hold
  the source's version; `version_bump` changes it in all of them or none
  (ANTS-1108). Their handlers are in `remotecontrol_docs` (ANTS-5510).
- `remotecontrol_quotation_check` — thin handler for `quotation_check`, which
  checks many quotations in one call; the seam is `quotationcheckverb`
  (ANTS-5502).
- `sessionload` — counts Claude Code startup instructions, rules and memory
  for `session_load` in `remotecontrol_workspace` and the Context meter in
  `claudestatuswidgets` (ANTS-5173).
- `remotecontrol_session_cost` — thin handler for `session_cost`, which
  reports a session's context rent from its transcript; the seam is
  `sessioncostverb` (ANTS-5698). It also handles `session_returns`, which
  reads helper-agent returns back from the transcript; the seam is
  `sessionreturnsverb` (ANTS-4746). Its digest mode and the optional
  `session_orient.last_session` block share `sessiondigest` (ANTS-5165,
  ANTS-5166). It pairs calls with results while reading the transcript
  backwards and scrubs the record before applying its JSON byte limit.
- `remotecontrol_readability` — thin handlers for the readability verbs
  (`function_sizes`, `source_scrapes`, `comment_claims`, `duplicate_blocks`);
  the seams are `functionsizes`, `sourcescrapes`, `commentclaims`,
  `duplicateblocks` and `codewalk` (ANTS-5787, ANTS-5602, ANTS-5786,
  ANTS-5785).
  (`remotecontrol_roadmap_migrate` is the remaining TU and has its own entry
  further down.)
- `antshelper` (optional CLI, `-DANTS_ENABLE_HELPER_CLI=ON`) — local
  subagent for Claude Code; v1 surface is `drift-check`. ANTS-1116.
- `luaengine` / `pluginmanager` — sandboxed Lua (5.4 or 5.5); plugins in
  `~/.config/ants-terminal/plugins/`, gated by `ANTS_LUA_PLUGINS`.
  **Per-plugin worker-thread model (ANTS-1750):** each `LuaEngine` runs
  on its own `QThread`; the `lua_State` is created and only ever touched
  on that worker. Every GUI→worker edge is `QueuedConnection` (the GUI
  never blocks); the one worker→GUI read (`ants.settings.get`) is
  `BlockingQueuedConnection` → acyclic, no deadlock. **Route
  keybinding/palette through `dispatchTo`, never
  `engineFor()->fireEvent()`.** A 2 s `healthTick` demotes a plugin past
  budget (atomic `m_abortRequested`); a wedged worker is detached into
  `m_zombies` (never joined). Spec ANTS-1750; its § 2.6 veto contract is
  not planned; process-isolation follow-up ANTS-1795.
- `mcpcore` / `mcpd` (ANTS-4932) — `ants_mcpcore_lib` is every project-scoped
  MCP verb and the engines behind them, with no GUI library. `ants-mcpd`
  (`src/mcpdmain.cpp`) serves those verbs to Claude Code over stdio and
  forwards the terminal-scoped ones to a running terminal
  (`src/mcpdforwarder.cpp`, socket picker and uid checks in
  `src/mcpdsocket.cpp`). It asks the terminal to prompt for trust in a
  project's `.ants/verify.json` (`src/mcpdtrustclient.cpp`); the terminal's
  answer is `src/verifytrustprompt.cpp` (ANTS-5464). Its `--version` line, and the lookup Help → About
  uses to find it, are in `src/mcpdversion.cpp`. The one registration list is
  `mcp::registerProjectScopedVerbs()` in `src/mcptoolregistry.cpp`; both
  hosts run it. Verbs reach their host only through `ants::RootProvider`
  (`src/rootprovider.h`). A rebuilt `ants-mcpd` reaches a session on its
  next MCP reconnect, with no terminal relaunch. Spec:
  `docs/specs/ANTS-4932-standalone-mcp-server.md`.
- `secret-box` (ANTS-7223) — a value the user gives without Claude seeing it.
  `SecretRequests` (`src/secretrequests.cpp`) serves `request_secret` in
  `ants-mcpd` and starts one `ants-secret-box` (`src/secretboxmain.cpp`) per
  request. Its window is `src/secretbox.cpp`; `src/envsecret.cpp` makes git
  ignore the `.env` file and writes the line. Only the window's process holds
  the value. Spec: `docs/specs/ANTS-7223-secret-box.md`.
- `sessionprocesses` (ANTS-5172) — the `processes` verb: what a session left
  running, its ports, cc-job jobs, and stopping a process tree. It reads
  `/proc` through `src/proctree.cpp`, which `sessionmemory` shares.
  `ants-mcpd` serves it. Contract: `tests/features/session_processes/spec.md`.
- `trace` (ANTS-5734) — the engine behind the `trace` verb, in `src/trace/`
  (`ants_trace_lib`). It parses code with tree-sitter: the runtime is
  vendored in `third_party/tree-sitter/` and the grammars in
  `third_party/tree-sitter-grammars/`, pinned in that directory's
  `MANIFEST.json` and refreshed by `tools/vendor-grammars.sh`. Both
  libraries link into `ants-mcpd` and the `test_trace` bundle only, never
  `ants-terminal`. `src/trace/languages.cpp` lists the vendored languages.
  Spec: `docs/specs/ANTS-5734-trace-verb.md`.
- `claudeintegration` — singleton owning the Claude Code hook server
  (one UDS shared across all tabs), `m_pollTimer` (2 s) PID detection,
  `sessionPathForCwd` (project-scoped JSONL resolver, ANTS-1163),
  `processHookEvent` with the `isFocusedTabSession` gate (ANTS-1161 drops
  foreign-tab events). PermissionRequest routes via `m_lastHookSessionId`,
  not the gate. Its implementation is `src/claudeintegration.cpp` plus the
  `src/claudeintegration_*.cpp` pieces named in
  `ANTS_CLAUDEINTEGRATION_SOURCES_REL`: `_sessions` (process detection,
  transcripts, project discovery), `_callpolicy` (reply wrapping, in-flight
  caps, audit jobs, ETags, the read cache, rate limits), and one piece per
  family of `tools/list` descriptors. Shared helpers are in
  `src/claudeintegration_internal.h` (ANTS-4919, ANTS-1677).
- `claudestatuswidgets` — `ClaudeStatusBarController` owns the bottom-bar
  Claude chips (review-changes, bg-tasks, tasks, context-bar, error,
  model-recommender). The repo-visibility label lives in `MainWindow`;
  "audit" is a `m_statusLabel` state, not a chip. Refreshers fire on the
  2 s status timer + `poll()` / `sweepLiveness()` for watch-loss recovery.
  The bottom `Claude: <state>` label and the per-tab dot read through
  the shared `claudestateresolver` helper (ANTS-1873) so the two
  surfaces cannot disagree. The model chip's switch and the
  answer to Claude's "Switch model?" dialog live in
  `src/claudestatuswidgets_modelswitch.cpp`; shared helpers are in
  `src/claudestatuswidgets_internal.h` (ANTS-7427, ANTS-1677).
- `claudestateresolver` (Qt6::Core, `ants_claude_lib`) — single
  source-of-truth helper for the focused Claude session's display
  state. `Resolved` value (`base/tool/planMode/auditing/awaitingInput`)
  + `Display` precedence ladder
  (`awaitingInput` — which includes a blocking `AskUserQuestion` /
  `ExitPlanMode` tool, ANTS-5718 — `→ planMode → auditing → base`; an
  idle base with pending background work shows Background), consumed by
  `claudestatuswidgets`' tab-dot lambda + `apply()`. ANTS-1873.
- `modelrecommender` (Qt6::Core) — stateless `score(transcriptPath)`:
  tail-reads ≤ 512 KB JSONL, scores the last 20 assistant turns
  (file-writes, tool diversity, plan keywords, length), returns a `Result`
  struct (`Tier` + reason + `currentModel`). No side effects. ANTS-1226. Sibling
  `modelDisplayName` (ANTS-6748) names a model id for the model chip
  ("Fable 5.2"). `effortFromLatestAssistantTurn` (ANTS-6749) feeds the
  thinking-level chip — same tail-read pattern, returning the
  `perTurnEffort` Claude Code recorded on the newest assistant record. Scorer-v2 (ANTS-1890, shipped 2026-05-26) adds two pure helpers:
  `hasCommitIntent` (commit-intent hard override on the latest user turn
  — stem-regex over commit/push/stage/bump/rebase with per-keyword
  English morphology) and `weightForTurnIndex` (1.0×→3.0× linear
  recency weighting applied to fileWriteCount + avgLen; threshold
  raised 4→8 to compensate for the doubled mass). `score()` now also
  walks for the latest user-turn text in the same single pass (no extra
  tail-read) and skips tool_result-only user lines.
- `modelswitchconfirm` (Qt6::Core, `ants_claude_lib`) — pure checks for
  Claude's "Switch model?" dialog: is it on screen, and may Ants confirm one
  the user opened by typing `/model`. `modelcommandtracker.h`, in the same
  namespace, notices that typed command. The keys are sent by
  `src/claudestatuswidgets_modelswitch.cpp`. ANTS-1920, ANTS-1951.
- `roadmapdialog` — ROADMAP.md viewer. `renderCardsHtml` is its one
  renderer: a single table whose heading and card rows share columns
  (ANTS-5604). `roadmap-query` IPC uses `parseBullets` + `RoadmapIndex`, not the
  renderer. Section collapse via `ants://expand-section/<slug>`; state
  persists in nine `Config::roadmap*` keys. Spec ANTS-1154.
- `roadmapparse` (`ants_roadmapparse_lib`) — the roadmap markdown reader
  for all three formats (`detectRoadmapFormat` / `parseBullets`), lifted
  out of `roadmapdialog` by ANTS-3764 so headless callers share one
  implementation. Qt6::Core only, in its own leaf library since ANTS-3808
  so the store's headless path reaches the grammar without dragging
  `ants_core_lib`'s Widgets/Network/DBus surface. Owns the ONLY bullet
  grammar: `parseAntsV1Bullet()` (ANTS-3793) hands one bullet's worth of
  it to the store reader rather than letting that reader grow a copy.
- `roadmapstore` (`ants_roadmapstore_lib`) — the store itself: engine,
  location, schema and connection pragmas. It is PRIMARY, not a cache —
  it lives under `XDG_DATA_HOME` (never a cache path), is created
  `synchronous=FULL` and mode 0600, and its only rebuild path is the
  export. Spec ANTS-3756.
- `roadmapstore_feedback` (`ants_roadmapstore_lib`) — the feedback corpus
  tables' rows: one reporter per feedback file, and its derived findings
  (ANTS-4513).
- `feedbackstore` (`ants_mcpcore_lib`) — the feedback corpus in the store:
  import on first touch, the locked write, drift, and the read-only export
  file (ANTS-4513).
- `knowhowstore` (`ants_roadmapstore_lib`) — the machine-global know-how store
  in its own `knowhow.sqlite`: every op, refusal and reply of `know_how`
  (ANTS-6310).
- `roadmapcheck` (`ants_roadmapstore_lib`) — store health checks. Today
  one: whole-store relationship acyclicity over the four acyclic types,
  reported rather than refused, read through the typed store surface.
  No scheduled caller yet (ANTS-3794 owns cadence). Spec ANTS-3810 § 2.2.
- `roadmaprender` (`ants_roadmapstore_lib`) — the inverse of the
  migration: generates `ROADMAP.md` from the store at full fidelity, every
  item in `roadmap-format.md` § 3.5 bullet form, so the generated file is
  the file that used to be written by hand. Lossy in MEMBERSHIP only
  (`internal` and `dropped` are excluded), never in detail. Qt6::Core +
  Qt6::Sql only, so a headless publish path can call it. Spec ANTS-3758.
- `roadmapexport` (`ants_roadmapstore_lib`) — the DURABLE RECORD: the
  store is untracked and the published render is lossy, so the JSONL
  export is the only complete copy that survives a lost disk. Reader and
  writer live together because INV-1 is a round trip (export → rebuild →
  re-export → byte-identical) and neither half is testable alone. Spec
  ANTS-3761.
- `roadmapsource` (`ants_roadmapstore_lib`) — the read seam: the same
  `BulletRecord`s a consumer would have parsed out of `ROADMAP.md`,
  sourced from the store instead. `bulletsFor()` dispatches on a project
  row existing AND its roadmap being recognisably `ants-v1`, with three
  outcomes — store, markdown, or refuse, never a silent fallback;
  `bulletsFromStore()` walks sections in `sectionOrderLess()` order and
  builds each record by parsing `RoadmapRender::bulletText()`, so the two
  backends agree by construction. Refuses a project over `kItemCeiling` items. Spec
  ANTS-3793.
- `roadmapwrite` (`ants_roadmapstore_lib`) — the write seam's ordering,
  in one function because eight `roadmap_log` ops would each get a chance
  to write it differently. `commitAndRender()` is begin → mutate → **dry**
  render → commit → publish the dry render's text (rendering again only if
  the store changed in between, ANTS-6916): the render commits its own files, so
  validating with the real one would leave a file ahead of a store that
  then rolled back, and `Options::dryRun` is what makes the safe order
  expressible. Six outcomes, each with its own refusal code
  (`render_gate_unmet` / `render_would_drop` / `render_failed` /
  `store_failed` / `write_failed`). `render_would_drop` is ANTS-4141's
  divergence guard, between the dry render and the commit: the design
  assumes the store is a superset of the file, and where it is not the
  render DELETES what the store never imported. The one open window is
  deliberate: a failed *publish*
  leaves the store committed and the file stale-behind, because the store
  is primary. Spec ANTS-3809.
- `roadmapmigrate` (`ants_core_lib`) — the migration read half:
  `findRoadmaps()` resolves a project's roadmap case-insensitively,
  decodes it, and adds every rotated archive under `docs/roadmap/`
  beside it, detecting each source's format separately; the pure
  `planFrom()` turns that `Discovery` into one `MigrationPlan`
  (sections / items / elements / legend / notes) for ANTS-3765 to load.
  Archive sections are namespaced per source file, so a live slug never
  moves. Calls `roadmapparse` for bullets and owns the structural walk
  that reader never had. Specs ANTS-3757 and ANTS-3766.
- `roadmapmigrateload` (`ants_roadmapstore_lib`) — the migration load
  half: `load()` writes one `MigrationPlan` into the store as **one
  project, one transaction**. In the store lib and not `ants_core_lib`
  because it needs Qt6::Sql — that split is the read/load seam made
  mechanical. Matches a re-run on `(project_id, id_fold)`, or on a
  natural key (same section + migration-allocated id + identical
  headline) for the ~40% of the corpus with no id; writes only the
  fields that differ; rebuilds each section's `element` rows rather
  than shifting positions in place; deletes an item absent from source
  unless another row references it or the caller set `keepAbsent`, and
  re-files and reports one it keeps; refuses to delete more than a
  quarter of the stored items without `acceptDeletions` (ANTS-5287);
  allocates ids inside the transaction so a
  rolled-back load burns none. Refuses an `Access::Interactive` store.
  Spec ANTS-3765.
- `remotecontrol_roadmap_migrate` (`ants_core_lib`) — the `roadmap_migrate`
  verb, and the ONLY production entry point into the three subsystems above:
  before it, the whole migration engine was shipped and reachable from tests
  only. `RemoteControl::cmdRoadmapMigrate` resolves the caller's root, stamps
  the clock once and names `RoadmapStore::defaultPath()`; the free
  `RoadmapMigrateVerb::run(storePath, req)` does everything else, taking the
  path as a parameter so a test can drive it against a `QTemporaryDir` instead
  of the developer's real store. Opens its OWN `Access::Bulk` connection for
  the call and releases it before returning — never the process-owned
  `Interactive` one, which `load()` refuses. `dry_run` previews the counts and
  rolls back, but does open (and may create) the store. Spec ANTS-3855.
- `clauderequests` — the requests a transcript records (tokens read from and
  written to the prompt cache, when each was sent, how long the cache lasts),
  a third tracker on the base below. The status bar's cache countdown reads it
  (ANTS-7206).
- `claudecachereport` — the wording for those requests: the table of turns, why
  a request missed the cache, and idle compaction (ANTS-7226 to 7228).
- `claudereply` — the newest finished turn of those requests as the status bar's
  last-reply pill: time, files edited, failures, cost (ANTS-7216).
- `planusage` — reads how much of the Claude plan is used, which the add-on
  writes, and words it for the status bar's plan pill (ANTS-5182).
- `claudecontextreport` — words what fills a chat for the Context meter's
  window, and says which chats have just got too full (ANTS-5174).
- `sessionmemory.h` — the session monitor, its controller and the checks for parking a chat (ANTS-5719).
- `sessionmemory.cpp` — measures memory and CPU use on a worker, warns when memory runs low and parks idle Claude sessions.
- `sessionmanagerdialog.h` — the window listing running and parked Claude sessions.
- `sessionmanagerdialog.cpp` — shows memory by tab and resumes parked conversations in place.
- `claudewaitalerts` — tells the user, by desktop notice, which background tab's
  Claude waits for them, and counts those tabs for the window title (ANTS-5181).
- `permissionnotices` — keeps each tab's permission questions, and answers one
  from its notice through `claudeaddon`. `permissionask` words a question and
  says whether Allow may be offered. `desktopnotices` shows a notice with
  buttons through the desktop's own service. The add-on's half is
  `permission.js` (ANTS-8109).
- `claudeagentcards` — what each running helper agent is doing, from its
  transcript. `claudeagentspage` shows it (ANTS-7218).
- `claudedrawings` — the diagrams Claude drew in each terminal, picked out of
  the pictures it was sent by what the chat says. `claudedrawingspage` shows
  them (ANTS-7219).
- `claudewaits` — what each chat is waiting on the user for: a prompt, or the
  question that ends its last reply, with the answers to offer.
  `claudewaitingpage` lists the tabs, with the answers as buttons (ANTS-7220,
  ANTS-7222).
- `claudenotespage` — what the user wants Claude to keep to in a project, one
  file per project. The add-on's `notes.js` gives it to Claude (ANTS-5185).
- `claudepanel` — the panel beside the tabs that holds those pages.
  `claudecardlist` is the list of cards two of them use. The panel, its pages
  and the list are in `ants_chrome_lib`.
- `claudepermissions` — every permission check a chat and its helper agents
  record, read off the GUI thread when `claudepermissionsdialog` opens
  (ANTS-7215).
- `claudetasklist` / `claudebgtasks` — per-tab JSONL trackers on one
  base, `claudetranscripttracker` (ANTS-6228): path binding, one shared
  watch per transcript (`claudetranscriptwatch`, ANTS-1285), debounced
  rescan, and `poll()` mtime rescue for tmpfile+rename rewrites (which
  drop the watch). Each tracker keeps only its fold. `sweepLiveness()`
  is bg-only. Parser:
  `TodoWrite` (snapshot replace), `TaskCreate` + tool_result (add),
  `TaskUpdate` (status flip). Chip reads `done/total` (ANTS-1246). Both
  filter `isSidechain` and skip `isCompactSummary` events.
