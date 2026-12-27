<!-- ants-mcp-behavioural-notes: 1 -->
# Ants Terminal MCP per-verb behavioural notes

Behavioural reference for individual MCP verbs — *not* authoring rules
(those live in [`mcp-tools.md`](mcp-tools.md)). Relocated out of the
always-loaded `CLAUDE.md` preamble by ANTS-2088 so the per-session token
cost is only paid when a verb's exact behaviour is actually in question.
Read this on demand; the verb catalogue + one-line *when to use* per verb
is available live via `tool_info {catalog:true}`.

Keep this file in sync with the code as you would any spec.

## Dispatch-wide read-response nudges (ANTS-2081 / ANTS-2086)

Applied by `mcp::appendReadHints` after the etag/`fields=` steps to a
successful read response — independent of which verb produced it, so they
appear in no single tool schema. **The two nudges do not share a size
gate**, which is the part callers get wrong:

- **`next_call_hint`** — when the response carries a fresh `etag` and the
  caller didn't send `etag_match`, nudges reusing it
  (`pass etag_match="<etag>" next call to skip an unchanged re-read`).
  **Fires at any body size** (ANTS-2180): a 304 on the *next* call saves
  the full body however small *this* slice was, and the highest-churn
  re-read targets — `read_region` / `file_outline` symbol slices across an
  edit loop — are usually under 4 KiB.
- **`leaner_call_hint`** — names the cheaper mode on that verb
  (`roadmap_query`→`headline_only`/`section_index`/`status:active`;
  `workspace_search`→ a narrower `lane=`/`glob=`, or
  `headline_only=`/`count_only=`/`files_only=` for a leaner row shape;
  `file_outline`→`filter`; else the generic `fields=`). **Gated on a body
  of ≥ 4 KiB** (`kLeanerThresholdBytes`) — a lean-mode hint only pays on a
  worthwhile body. The `roadmap_query` and `file_outline` branches
  additionally fire only when the caller isn't already on that lean path;
  the `workspace_search` branch has no such check.

Two traps in `leanerModeHintFor`'s branch list, both live:

- **The `workspace_search` branch no longer names `max_match_bytes`**, and
  a maintainer re-deriving the branch list from an older copy of this doc
  will put it back. ANTS-3548 made that clip default-ON (512 B), so
  nudging it buys nothing; the remaining levers are the narrower search
  and the leaner row shape above.
- **The `file_outline` branch names a `filter` argument its published
  schema does not expose** (`leanerModeHintFor` emits `pass
  filter=<substr>`; the verb's inputSchema has no such property). A caller
  cannot act on it. Tracked as ANTS-3839 — the defect is code-side, not
  here.

Both hints are presentation-only (added after the etag is computed, so
they never perturb the hash) and are skipped on 304s, refusals
(`ok:false`) and `fields=`-narrowed calls. **Each is also emitted at most
once per process per tool** — `claimHint`'s test-and-set latch (ANTS-3550;
the key is `claude.mcp_hint_latch`, catalogued with its default in
[`mcp-config-keys.md`](mcp-config-keys.md)). So a hint that appears once
and never again is working as designed, not a bug; a test or retry path
written against "every qualifying response" will be wrong on the second
call.

## Tabular (columnar) array encoding (ANTS-2090)

Opt-in per-call `encoding:"tabular"` on the list-shaped read verbs —
`roadmap_query`, `workspace_search`, `file_outline`, `find_sources`,
`find_caller`, `codebase_index`, `docs_index`, `changelog_query`. The
dispatcher runs
`mcp::tabularize` after `appendReadHints` and before `offloadBody`: each
**top-level** array-of-objects is repacked into a columnar form that drops
the per-row key repetition dominating list replies (30–60% smaller on big
lists):

```json
"bullets": { "__cols__": ["id","status"],
             "__rows__": [["ANTS-2090","📋"], ["ANTS-2093","📋"]] }
```

**Decode:** for any object value carrying a `__cols__` key, zip `__cols__`
with each `__rows__` entry to rebuild the array; a `null` cell means that
key was absent on that element (an explicit-null and a missing key decode
identically — the documented collapse).

Self-guarding per array — it no-ops on a non-object body, an `ok:false`
refusal, a 304, an array with <2 elements or any non-object element, and
any array whose columnar form would not be strictly smaller (so it can
**never** cost bytes). `__cols__` is lexicographically sorted, output is
deterministic, and nested object/array cell values are carried verbatim
(no recursion in v1). Per-call only — it changes a field's *shape*, so the
caller must know how to decode it; there is no session default (unlike
`compact`/`offload`). Composes with `fields=` (tabularizes whatever
survived projection) and `offload` (a smaller body may now fit under the
spill threshold; if it still spills, the spill file holds valid tabular
JSON).

**But tabular + offload costs you row paging, and that is not obvious from
either feature on its own.** `dominantArrayKey` does not recurse into
nested objects, so a `{__cols__,__rows__}` member is never selected as the
dominant array — a tabularised body that spills therefore carries no
`head_rows` preview and no `head_rows_key`, and `read_spill` **row mode
refuses `not_array`** on it. Byte-page a tabularised spill
(`offset`/`max_bytes`); reach for row mode only on an untabularised one.

Spec + cold-eyes log: `docs/specs/ANTS-2090-tabular-columnar-encoding-homogeneous.md`.

## Result offload + `read_spill` (ANTS-2094 / ANTS-3538 / ANTS-3545)

When a read reply exceeds the spill threshold, the dispatcher's last step
(`mcp::offloadBody`, after `appendReadHints` and `tabularize`) parks the
full body on disk and returns a small pointer instead — so a giant reply
costs a few hundred tokens up front, and the caller re-reads only the slice
it needs. The body is written **content-addressed** to
`~/.cache/ants-terminal/mcp-spill/<sha256>.json` (swept at 24 h). The write
is **fail-open**: if the private dir, `open`, write, or `commit` fails —
or the built envelope isn't smaller than the body — the verb returns the
**full inline body**, never an error (a partial temp file is cancelled, and
a content-addressed spill written just before a late fail-open is a benign
duplicate the 24 h sweep reclaims).

**Offload envelope** (`offloaded:true`): the base fields are `handle` (the
64-char sha256), `head` (a leading byte-prefix of the body),
`head_truncated`, `bytes` (the full body size), and a `hint` — all emitted
unconditionally. When the body's dominant field is a row-shaped array,
ANTS-3538 adds a typed **`head_rows` preview** — `head_rows` (the first few
whole elements), `head_rows_key` (the array's field name),
`head_rows_truncated`, `row_count` (the array's total length) — so the
caller sees real rows, not just a clipped byte-string, and the `hint`
additionally advertises row paging (it does so whenever a dominant array
exists, even when the rows are too large to fit the preview budget). A body
with no row-shaped array carries only the base fields, the preserved fields
below, and a byte-paging-only `hint`.

**Shape preview (ANTS-4397 / ANTS-4474 / ANTS-4519).** When the row BODIES
do not all fit, the envelope instead carries one summary row per actual row:
`rows_preview` (`{index, bytes, head}` each), `rows_preview_key`,
`rows_preview_truncated` and `rows_preview_hint`, with
`rows_preview_head_chars` present only where the per-row head was narrowed to
cover every row. Where not even narrowed heads cover them all, the array is
omitted and `rows_preview_omitted` is set instead — a bare list of row
LENGTHS says no more than `row_count` and `bytes` already do. So a body of a
few very wide rows is not the bare-base-fields case.

**Preserved top-level fields (ANTS-4692).** An offload rebuilds the envelope,
which used to discard every root member of the body except the previewed
array. The envelope now carries the body's own top-level members: everything
that is not the dominant array, is not a key the offload owns, fits 512 B
(`kPreservedFieldMaxBytes`) and fits a running total of `offloadHeadBytes()`
— plus, regardless of that total, every key `mcp::isProtectedCompactKey`
protects, the same floor compact mode uses. A body's own `ok` overrides the
envelope's placeholder, so an offloaded refusal is not reported as a success.

**Read `preserved_omitted` before concluding a field was never returned.** A
member dropped for the per-member cap or the running total is named there; a
skipped key and the dominant array are not. Without it, `roadmap_query`'s
`file_in_sync` / `sync_checked` / `source` simply vanished whenever the call
happened to spill — and absent is indistinguishable from never-requested, so
a caller reading a missing field as its zero value concluded "out of sync",
or skipped the check its own schema told it to make.

**`read_spill` — byte mode (default).** `offset`/`max_bytes` return
`{ok, content, offset, bytes, total_bytes, truncated}`; page forward by
re-calling with `offset` ← the returned `offset + bytes` until
`truncated` is false. **`bytes` here is *this page's* length**, not the
offload envelope's `bytes` (which is the whole body) — the whole-body
figure in this envelope is `total_bytes`. Sizing a page loop off the wrong
one of the two fetches everything in one go. Byte mode never parses the body, so it works on any
spill regardless of size or shape.

**`read_spill` — row mode (ANTS-3545).** A numeric `row_offset`/`row_count`
routes to the parsed row-pager and returns
`{ok, mode:"rows", key, rows, row_offset, total_rows, truncated}` — clean
element boundaries over the dominant array (same key as `head_rows_key`).
**Either key alone routes to row mode** — `row_offset` alone, `row_count`
alone (which starts at row 0), or both; omitting *both* stays in byte mode.
A `row_count` of `0`, or omitted with `row_offset` present, serves the
default page (`kSpillRowsDefault`, 100 rows). A **negative** `row_offset`
or `row_count` never reaches the pager — it is refused `bad_args` first, so
"≤ 0" is two different answers and not one. `row_offset` past the end
yields an empty non-truncated page.
Row mode **wins over byte mode** when a call carries both key sets (the
byte `offset`/`max_bytes` are ignored).

**Refusal codes** (all on the `read_spill` verb):
- `bad_args` — `handle` isn't a 64-char lowercase sha256, or a byte/row
  arg is negative.
- `not_found` — handle never spilled or was evicted; re-issue the original
  call to regenerate it.
- `too_large` — body > 1 MiB (`kStructuredParseMaxBytes`), stat-gated
  **before** load so an over-cap body is never parsed into RAM; the `hint`
  says byte-page it via `offset`/`max_bytes` instead. Row mode only.
- `not_array` — body isn't a JSON object with a dominant row-shaped array
  to page: a scalar-only body, a **bare root array**, or a fully-tabular
  `{__cols__,__rows__}` body. The `hint` says byte-page it instead. Row
  mode only.

`raw:true` suppresses offload entirely (see its bullet under § Read /
incremental verbs), so an Edit-from-output caller gets true bytes rather
than a head+pointer.
Specs: `docs/specs/ANTS-2094-proactive-server-side-result-offload.md` (offload + byte paging). ANTS-3538
(`head_rows` preview) and ANTS-3545 (row mode) shipped without a spec of
their own — those bare ids are ROADMAP entries, not missing links.

## Trimmed descriptions + `tool_info` `detail` (ANTS-2079)

The seven largest tool descriptions (`roadmap_query`,
`model_switch_stats`, `roadmap_log`, `test_audit_partition`,
`changelog_log`, `workspace_search`, `verify_changes`) ship only a short
essentials `description` on the wire — load-bearing contract surface (op
set, refusal codes, `caller_cwd`, required args) plus a runtime-appended
`Full per-op detail via tool_info {name:"…"}` pointer. The encyclopedic
per-op prose lives in a `detail` field that is **stripped from
`tools/list`** and returned only by `tool_info {name:"<tool>"}` (alongside
`description`, `inputSchema`, `selection_hint`). So when a session needs a
trimmed verb's full per-op/per-arg reference, make one `tool_info` call —
the same call ANTS-1399 already prescribes before invoking a verb. Tools
that did not author a `detail` simply omit the key from `tool_info`.

`tool_info {name, op}` (ANTS-6829) returns one op's slice instead: the
sentences of `detail` and of the `op` argument that belong to that op, as
`op_detail`; the arguments whose description names that op or names none;
and `other_arguments`, the names left out. A sentence naming a quoted op
starts that op's run, and the sentences after it that name no op stay in
the run. An op the verb does not list refuses `unknown_op` with `ops[]`.

## Tool-search deferral exemption (ANTS-2158)

Claude Code defers MCP tool *schemas* (tool-search): a deferred verb
needs a `ToolSearch` round-trip before its first call, while built-in
Bash grep / Read / Edit are always loaded — a friction gradient that
nudges long sessions back to raw grep (Vestige Obs #18). The
`tools/list` builder marks a curated high-frequency set with
`"anthropic/alwaysLoad": true` in each tool's `_meta` object, which
Claude Code **v2.1.121+** honours (as of 2026-08) to keep those tools
always-loaded
(older clients ignore the field — graceful). The set
(`kEagerVerbs` in `claudeintegration.cpp`) is deliberately small — each
always-loaded tool costs context in every session — and covers the
verbs that most directly replace the always-loaded grep / Read:
`workspace_search`, `find_definition`, `file_outline`, `read_region`,
and `trace` where it is listed: `ants-mcpd` registers it and the
terminal's in-process server does not (ANTS-5734 § 2.8).
On the wire, three of those verbs list the arguments used in under 5% of
their calls by name and type only (ANTS-5725); `tool_info {name}` has
their full text. They stay listed because Claude Code's script mode
refuses an argument the wire schema leaves out (ANTS-7213). The deferred
`roadmap_log` and `roadmap_query` do the same (ANTS-6760).
`roadmap_log` and `changelog_log` are deferred like every other verb:
most sessions call them rarely, and one `ToolSearch` loads them. There
is **no** server-wide "eager-load the whole
server" lever; the only other knob is the client-side per-server
`"alwaysLoad": true` in `.mcp.json`, which a heavy user can set
themselves. Deferral itself is a Claude Code architectural choice, not
server-controllable beyond this per-tool hint.

## Concurrent calls to one verb (ANTS-5807)

`tool_info {catalog:true}` carries a `concurrency` note, because it is the
call made before dispatching verbs in parallel.

- **Within one server, calls to one verb run one at a time**, except the
  read lane's file readers (`workspace_search`, `cited_by`, `file_outline`,
  `read_log`, `read_region`, `read_regions`), which run up to three at once.
  Every other lane runs on one thread (`ClaudeIntegration::postWorkerJob`),
  so parallel calls to it queue.
- **`audit_run` replies later**, and a second call for a project it is
  sweeping refuses `already_running`.
- **Each client session runs its own `ants-mcpd`**, so two sessions' calls
  can overlap. A roadmap-store write is one transaction. A verb that
  rewrites a file, such as `apply_edits`, replaces it whole, so the last
  writer wins and an earlier session's edit can be lost.

## Read / incremental verbs

- **`trace` is served by `ants-mcpd` only** (ANTS-5734). It is registered
  by `mcp::registerMcpdOnlyVerbs`, not `registerProjectScopedVerbs`,
  because its parser library is linked into `ants-mcpd` and never into
  `ants-terminal`. So it is not in `terminalScopedVerbNames()`, and the
  terminal's own `tools/list` omits it. It runs on the Bulk lane. It
  pages under its own `max_bytes` with `next_offset`, so it is exempt
  from result offload (`mcp::offloadThresholdFor`). Matching is
  syntactic: two functions with one name share callers, and
  `precision:"syntactic"` says so. Contract:
  [`docs/specs/ANTS-5734-trace-verb.md`](../specs/ANTS-5734-trace-verb.md).
- **`request_secret` answers when the user does** (ANTS-7223). `ants-mcpd` only,
  like `trace`. It replies after up to five minutes, and holds no worker
  thread while it waits. Then it replies `status:"waiting"`; the same call
  again waits on. Do not ask again after `declined`. Contract:
  [`docs/specs/ANTS-7223-secret-box.md`](../specs/ANTS-7223-secret-box.md).

- **`function_sizes` measures only what `file_outline` calls a function**
  (ANTS-5787): its `func` symbols. A language `file_outline` does not
  outline, such as Lua, gives no rows and no `unmeasured` count;
  `scanned.files` still counts its files. A function with no brace body (a
  Ruby `def … end`, a Kotlin `fun f() = x`) or whose closing brace never
  balances is counted in `unmeasured`. Shell and Python code outside any
  function is ranked in `top_level` (ANTS-5800). Contract:
  [`tests/features/mcp_function_sizes/spec.md`](../../tests/features/mcp_function_sizes/spec.md).

- **`source_scrapes` follows a test's reads, not its build** (ANTS-5602). A
  definition counts wherever the root `CMakeLists.txt` sets it, whichever
  bundle that is, and `list(FILTER)` is not applied. A source-shaped literal
  in a file that names a directory definition reads the file it names when
  that file exists, so a fixture string naming a real file can show as a
  reader. A search by a variable is counted in
  `scanned.unresolved_anchors`, never reported as a row. A Python or shell
  test that runs a script counts as reading it (ANTS-6180). A JavaScript or
  TypeScript test's import is not a read (ANTS-8010). `notices` appears when
  no test file was read, or when most files under the test roots are in a
  language the verb does not read. `lost_since:"HEAD"` answers the check
  before a build, which searched text an edit removed (ANTS-6280). Contract:
  [`tests/features/mcp_source_scrapes/spec.md`](../../tests/features/mcp_source_scrapes/spec.md).

- **`comment_claims` reports a finding only where a lookup decides it**
  (ANTS-5786). A `see` naming a bare file name, a Qt or `std::` name, or an
  all-caps name is not looked up, and a symbol the capped walk never reached
  is counted in `scanned.symbols_unchecked`; a path the capped path index
  could not find, in `scanned.paths_unchecked`. Ticket ids are checked only for
  prefixes the roadmap's own items use. Contract:
  [`tests/features/mcp_comment_claims/spec.md`](../../tests/features/mcp_comment_claims/spec.md).

- **`duplicate_blocks` counts compared lines, not file lines** (ANTS-5785).
  Blank, comment, bracket-only and import lines are dropped before matching,
  so `lines` is smaller than a site's `end - start + 1`. A seed run found in
  more than 30 places is treated as boilerplate and skipped. Contract:
  [`tests/features/mcp_duplicate_blocks/spec.md`](../../tests/features/mcp_duplicate_blocks/spec.md).

- **`roadmap_query` `mode:"section_index"` — the counts of a LEVEL-2
  section are ROLLUPS of its level-3 children, so summing `sections[]`
  double-counts.** Measured 2026-08-21: `0.7.92 — indie-review #4` (level 2)
  reports `active_count` 67, and its nine level-3 children sum to exactly
  67 (3+2+31+1+15+1+4+2+8). Nothing in the envelope marks a row as a
  rollup — `level` is the only signal, and a caller has to know what it
  implies. Summing every row to answer "how many items are open under
  theme X" gave **204** where the true figure was **119**.
  **The `source` column is not the fallback**: it is populated on newer
  items only, so counting the same population by
  `source LIKE '%_Ants_MCP_Feedback.md%'` returned **48** — the opposite
  error, and the more dangerous one, because an undercount reads as
  progress.
  The reliable route is the store, and the join is not the obvious one:

  ```sql
  SELECT s.slug, SUM(i.status IN ('planned','in-progress')) AS active
  FROM item i
  JOIN element e ON e.item_pk = i.item_pk AND e.kind = 'item'
  JOIN section s ON s.section_id = e.section_id
  JOIN project p ON p.project_id = i.project_id
  WHERE p.export_slug = '<slug>' GROUP BY s.slug;
  ```

  `element` keys an item by **`item_pk`**, not `item_id` — `element.item_id`
  does not exist and the query refuses to parse. Sections are flat rows
  there, so the rollup problem cannot arise. Open the store read-only; it
  runs in WAL with a live Ants holding a connection.

- **`get_scrollback`** — since-cursor incremental mode (ANTS-1500).
  Returns at most `RemoteControl::kGetTextMaxLines` lines, the same cap as
  `get_text`, byte-trimmed to `kGetTextDefaultBytesCap` (ANTS-5219). A plain
  reply cut by the line cap starts with `<capped at L of R requested lines>`.
  The `since_cursor` envelope never carries that line; it reports a cut with
  `truncated`, plus `lines_dropped` and `bytes_dropped` when true. A cut
  reply's lines are not replayed by the next call.
- **`co_change_family`** (ANTS-3368) — every edit site of ONE settings
  field, grouped by file. Matches on the longest run of the stem's words
  **contiguous in both** the stem and the candidate, not on the name — so
  `setMcpEnabled` belongs to the `claudeMcpEnabled` family while
  `mcpTraceEnabled` does not. That is what reaches the affixed derived
  names (`setX`, `m_X`, `XChanged`) and the JSON string key, none of which
  `find_caller` can see: its anchor is `\b<sym>\s*\(`, so it matches call
  sites only and `_` being a word character excludes `m_…` outright.
  **`min_run` widens the SCAN, not just the filter** — at the default the
  rg pattern alternates adjacent word *pairs* and can never produce a
  one-word match, so `min_run:1` is what reaches a site sharing a single
  word (`audioLod` from `lodEnabled`), at the cost of near-full-text
  scanning on a common word. `role` is **lexical, never semantic** —
  `json_key|member|mutator|signal|type|reference` and nothing else; an
  "apply sink" is a mutator on a class that happens not to be the settings
  store, which needs type resolution this scanner does not have, so read
  the *path* for that. One row per `(path, line)`: a line matching several
  stems is emitted once, owned by the longest run. When `max_sites` binds,
  the sites kept are the highest `run_len` — never the first N in scan
  order — and `truncated` is set; `truncated` also covers an exhausted rg
  budget, while `rg_failed` is reserved for a scanner that did not run.
  **Scans the whole repo** (minus `.gitignore`), unlike `find_sources`,
  because a config key's `docs/` and `CLAUDE.md` mentions are co-change
  sites. Spec `docs/specs/ANTS-3368-co-change-family.md`.
- **`roadmap_query` `mode:"report"` (ANTS-4501)** — the roadmap's totals,
  lifecycle split and throughput per day / week / month / year, over the
  STORE and not the markdown. Read-only: it writes no row, no file, no
  migration and allocates no id, so it can never freshen the rows it
  summarises. **Every bucketed figure ships a `coverage` block over the same
  population, and reading it is not optional** — the period figures are
  computed from the `created` / `shipped` columns, which are stamped only
  from 2026-08-20 and are NULL on every row filed before that, so on a
  corpus that has not been backfilled a "closed this month" is a count over
  a few percent of the items and would otherwise read as a total.
  `roadmap_log op:"backfill_dates"` is what fills the rest. `open` is an
  ENUMERATION — planned + in-progress + considered — never
  `status != 'shipped'`: the schema admits a fifth value `dropped`, so the
  two disagree on any project that has one. A `dropped` item is published
  as 🚫 and is never open (ANTS-4977); `status:"dropped"` selects it on the
  list path. Every median carries the
  `sample` it was computed from, which is smaller than the population it
  looks like. `scope:"all"` sums every registered project — the one view no
  single ROADMAP.md can give. It applies no list filter, so `query`, `kind`,
  `source` and `status` refuse `bad_mode_combo` (ANTS-6734).
- **`roadmap_query` `from_review` and `priority`** filter the item lists,
  `section` and `version` reads included, and what `mode:"sources"` counts. Every
  other mode, `id` and `ids` refuse them with `bad_mode_combo` (ANTS-8038,
  ANTS-8039).
- **`roadmap_query`** — recognises ants-v1 / github-task-list /
  pass-headings formats (ANTS-1530). `mode:"bundles"` (ANTS-1922)
  groups the active subset (📋/🚧, id-bearing) into thematic
  work-bundles by a denoised headline-token edge (union-find /
  transitive closure) — the one-call "next bundle of related to-dos?"
  view. **ANTS-2155 reworked the edge** (the original Jaccard ≥ 0.50
  divided by the union, so long vocabulary-varied headlines never
  cleared the bar and the real roadmap produced all-singletons):
  clustering tokens are now DENOISED first — stop-words, length ≤ 2,
  pure numbers (`6162`), and file/path/qualified identifiers
  (`auditdialog.cpp`) are dropped, plus corpus-ubiquitous tokens
  (document frequency > max(8, 40 %) — a TF-style filter). The edge is
  then length-insensitive: ≥ 2 shared denoised tokens AND (overlap
  coefficient |∩|/min ≥ 0.5 OR ≥ 3 shared tokens OR a shared lane). The
  envelope also carries `total_bundle_count` + `bundles_omitted`
  alongside the emitted `bundle_count` so a truncated response no longer
  reads as if clustering happened when it didn't. Active-only: a passed `status` is ignored;
  refuses `bad_mode_combo` with `section`/`id`/`ids`/`query`/`kind`/`source`
  (ANTS-6734). Each bundle:
  `{bundle_label, lanes, size, items[]}`; each item may carry
  `possibly_resolved_by`/`possibly_resolved_score` (a ✅ sibling at
  Jaccard ≥0.60 may already cover it) and `gate_note`/`blocked` (a
  body gate/blocker marker — `blocked by`, `until …lands/ships`, …;
  bare `blocks` is excluded). Byte-stable envelope (size-desc,
  id-asc); whole-bundle soft-cap truncation at
  `PaginationEngine::softCapBytes()` (no `next_offset` in v1). The
  builder is the pure static `RemoteControl::buildRoadmapBundlesEnvelope`
  (warm-cache, no re-parse). Spec `docs/specs/ANTS-1922-roadmap-query-mode-bundles-work.md`.
- **`downshifted` (ANTS-3543 `roadmap_query` + `workspace_search`;
  ANTS-3576 `changelog_query`)** —
  on the **auto-truncate path**, if a large list would drop
  its tail the server first projects the WHOLE list to its lean shape
  (`roadmap_query` → `{id, status, headline_oneline, section_slug}`;
  `workspace_search` → `{file, line, headline}` + `also_at`;
  `changelog_query` entries → `{version, category, ids, text_oneline}`) and
  re-measures, so a scanning caller keeps every row's identity instead of
  a silent cut-off. Emits truthy-only `downshifted:true`; the drop signals
  (`truncated`/`next_offset`/`results_dropped`) are **cleared** when the
  lean list is complete and only reappear if even the lean list overflows.
  `workspace_search` also sets `headline_only:true` — so it can appear on a
  response the caller did **not** request (meaning widens from "you asked
  for lean rows" to "rows were leaned to fit"). Pure helpers:
  `PaginationEngine::pageBullets`'s `RowProjector` arg and
  `RemoteControl::downshiftMatches` (both socket-free unit-tested).
  **The opt-out is per verb and the argument names are not shared** — one
  sentence in this verb's vocabulary would be wrong for the other two:
  `roadmap_query` turns the projector off under `mode:"headline_only"` or
  `include_body`, and an explicit `limit` selects fat paging;
  `changelog_query` likewise under `headline_only` or `include_body`;
  `workspace_search` only under `headline_only:true` — it has no `limit`,
  `include_body` or `mode` argument at all, so its lean-row flag is the
  whole opt-out. Spec `docs/specs/ANTS-3543-auto-downshift-would-truncated-list.md`.
  **ANTS-4837 adds a third `roadmap_query` opt-out: `bullet_fields`.** A
  caller-chosen row shape is one the downshift must not replace, since
  swapping it for the fixed four-key shape would silently discard the
  projection that was asked for.
- **`roadmap_query` `bullet_fields`** (ANTS-4837) — the PER-ROW counterpart
  of `fields`, which reaches top-level envelope keys only. It closes two
  shapes neither argument could express: `mode:"headline_only"` has a
  four-key contract (ANTS-4699) that cannot carry `kind`, and the wide shape
  a caller falls back to emits `headline` and `headline_oneline` as
  byte-identical strings on a single-line headline.
  A key no row carries is omitted rather than emitted null — these rows are
  already gated (`evidence`, `anchor`, `bold_id`, `headline_full`), so
  absence is the normal case. An unmatched name is reported in
  `bullet_fields_unmatched` beside `bullet_fields_available`, per ANTS-4930:
  one without the other cannot separate a misspelling from a key that is
  merely gated off on those rows.
  **Refused, never ignored**, on `headline_only` / `export` /
  `section_index` / `bundles` / `report`, each of which owns its row shape. An ignored
  projection returns full rows, which is the one result a caller cannot tell
  from an answer — the same reasoning behind the `filter` and `q` aliases.
  On the `ids` path `input_index` survives a projection that does not name
  it: results come back in DOCUMENT order, so zipping without it mis-pairs
  (ANTS-4712), and a lean shape is where that bug is most likely.
  Applied before pagination on the list paths, on ANTS-3577's reasoning —
  the soft-cap measure then weighs the rows actually emitted, so a narrow
  projection fits more rows per page.
  **ANTS-5703: a plain list is lean by default.** With neither
  `bullet_fields` nor `include_body`, list rows take the four-key shape
  before pagination, on both list paths. The wide row is one argument away,
  and an `id`/`ids` fetch keeps it. `bodies_omitted:true` marks the
  withheld case.
  Contract: `tests/features/roadmap_query_bullet_fields/spec.md`.
- **`read_log`** — filters a log file (the Ants debug log or a
  `caller_cwd` path) to matching lines via the pure `ReadLog::filter`
  helper; streaming drop-oldest byte cap + `since_cursor` incremental
  tailing (ANTS-1855).
- **`read_region`** — returns an exact line range or a named symbol's
  body (resolved via the flat `file_outline` scanner — class /
  `Class::method` forms) from a project file via the pure
  `ReadRegion::extract` helper; ETag-304 free re-read + head-anchored
  incremental byte cap; caller_cwd-Required (ANTS-2021). Its
  `call_sequence:true` facet has its own bullet further down this section
  (ANTS-2157) — this bullet is not the whole `read_region` entry.
- **`max_line_bytes` (ANTS-4700)** — optional PER-LINE clip, using the same
  payload-prefix + U+2026 marker as `workspace_search`'s `max_match_bytes`
  and the same [50, 10000] clamp (one shared `ReadRegion::clipToBytes`, so
  the two cannot drift on a marker callers strip or grep for). **Applied
  before `max_bytes` is charged**, so it makes room for more LINES rather
  than competing with the cap — which is the point on a region whose weight
  sits in a few very long lines, where a head-keeping cap returns neither
  the structure nor the tail. Off unless asked: this verb's job is to return
  the bytes that are there, and a default clip would silently change what a
  re-read returns. When set, the envelope echoes `max_line_bytes` and
  `lines_clipped` (+ `line_cap_clamped` on an out-of-range value); a
  `lines_clipped:0` says nothing was long enough to clip, which is not the
  same as the argument having been ignored. Pairs with `file_outline`
  `sizes:true`, which answers WHERE the weight is.
- **`tail_lines` (ANTS-5281)** — with `section`, returns that section's last N
  lines, for the newest rows of a long append-only log. Refuses `bad_args`
  without `section`. `section_end_line` appears with it and on any truncated
  section read, because `end_line` there is where the byte cap stopped.
- **`raw:true` (ANTS-2218)** — opt-in verbatim framing, honoured by
  `read_region` / `read_regions` / `workspace_search`
  (`mcp::isRawEligible`). The default frame neutralises any literal
  `</ants_mcp_data>` close-tag and `<!--`/`-->` comment markers in the
  returned bytes (lossy, to stop hostile content forging the response
  frame — ANTS-1294/1670/1996). That corrupts an `Edit`/`apply_edits`
  built from a file that *itself* contains those tokens (this MCP source,
  a spec, HTML/markdown with comments). `raw:true` instead emits the bytes
  byte-for-byte inside an **unforgeable nonce frame**
  (`<ants_mcp_data_raw__<nonce> …>…</ants_mcp_data_raw__<nonce>>`, the
  nonce a content-hash verified absent from the payload), and suppresses
  the ANTS-2094 offload so the agent gets true bytes, not a head+pointer.
  Set it when you will Edit from the output; omit otherwise. The default
  scrub is deliberately NOT made reversible — any escaping a good agent
  could invert, a hostile normalising tokeniser could invert too.
- **`codebase_index`** — serves a pre-computed project structural map
  (symbols-per-file + lane→files) so a session stops re-deriving shape
  with grep / `file_outline` / CLAUDE.md reads. One verb, selectors
  `symbol` / `lane` / `file_path` / `topic` / none→summary (≥2 →
  `bad_args`; a miss is `ok:true,found:false`, never a code). **`topic`
  (ANTS-4914)** finds files by what they are for: each file's `purpose` is
  the first sentence of the comment it opens with
  (`src/filepurpose.h`), and the reply lists the files holding the most of
  the topic's words. Lazy disk cache at
  `~/.cache/ants-terminal/codebase-index/<cwdHash>.json` (cold-built on
  absent / unparseable / version|root-mismatch, mtime-incremental
  refresh); reuses `FileOutline` + `SubsystemMap`; ETag-304 + `fields`;
  caller_cwd-Required (ANTS-1637). **Layout override (ANTS-2160):** a
  repo-committed `<root>/.ants/project.json` may declare
  `source_roots`/`test_roots` (arrays of dirs); when present the walk
  uses them instead of the default `src/`+`tests/` (each must be an
  existing dir; an all-dropped key falls back). **An empty summary says WHY
  (ANTS-4419):** alongside `empty:true`, an `empty_reason` of
  `project_not_registered` (indexable source exists but not under the walked
  roots, and no `.ants/project.json` declares where it lives) /
  `declared_roots_hold_no_source` / `no_indexable_source`, plus an
  `empty_hint` and an `empty_detail` carrying `ProjectSettings::detect()`'s
  measured per-directory counts. On the first two reasons the index is
  INAPPLICABLE rather than authoritative — ANTS-2148's bare boolean was read
  as "no code here" and answered with a grep fallback. A non-empty summary
  gains none of these fields. The same file's
  `docs_dir` / `roadmap` / `changelog` / `specs_dir` keys redirect
  `docs_index` / `roadmap_query`+`roadmap_log` / `changelog_log` /
  `spec_query`+`spec_log`+`session_orient` / `project_layout`
  respectively. Pure loader `ProjectSettings::load`
  (`src/projectsettings.cpp`); paths validated under root via
  `PathValidation::isInsideProject`; absent file / key ⟹ today's
  heuristic (zero regression). Spec `docs/specs/ANTS-2160-per-project-ants-settings-file.md`.
- **`docs_index`** — the documentation-map sibling of `codebase_index`:
  serves a pre-computed, **project-agnostic** map of every doc so a
  session finds the right doc in one call instead of grep / `Read` across
  an unfamiliar layout. Walks `<root>/*.md` (non-recursive) +
  `<root>/docs/**/*.md` (recursive); per doc captures the heading outline,
  first-H1 title, best-effort `**Status:**`, and the outbound relative-`.md`
  link graph. Selectors `topic` (title×3 / path×2 / heading×1 scored) /
  `doc_path` (one doc's outline + `linked_from` reverse edges) / `id`
  (filename stem) / none→summary (≥2 → `bad_args`; a miss is
  `ok:true,found:false`). Indexes headings/title/path, **not** full body
  prose. Lazy disk cache at `~/.cache/ants-terminal/docs-index/<cwdHash>.json`
  (cold-built on absent / unparseable / version|root-mismatch,
  mtime-incremental refresh); ETag-304 + `fields`; caller_cwd-Required.
  Complements `spec_query` (the deep per-spec reader) — `docs_index` is the
  shallow cross-doc discovery layer over all doc types (ANTS-2139).

- **`doc_integrity`** — a `path` or `paths` entry that does not exist
  refuses `not_found`, as `spec_lint`, `doc_lint`, `doc_symbols`,
  `doc_dedup` and `doc_citations` do for `path` (ANTS-5554). A root-escaping path refuses
  `bad_path`. A directory
  walks recursively for `*.md` alone, and **docs past
  `Options::maxDocsPerRun` are skipped silently**: no `truncated` flag is
  emitted, so again a short `checked_docs[]` is the only signal (INV-14).
  `kinds` narrows `findings[]` and `counts{}` **together** — an excluded
  kind's key is omitted from `counts` entirely rather than reported as
  zero (INV-18). And a cross-document anchor is checked only where the
  target doc is itself in scope, so narrowing `path` quietly narrows
  anchor coverage rather than reporting reduced coverage. Kinds are
  `dead_anchor`, `broken_link`, `toc_gap`, `heading_sequence`,
  `ungranted_tool`, `list_count`, `table_columns`. The engine caches nothing (`DocIntegrity::check` is
  pure); the ETag-304 is made content-sensitive by `docs_digest` over the
  checked set's paths, sizes and mtimes. Spec: `docs/specs/ANTS-3601-deterministic-doc-integrity-check.md`.

- **`similar_code`** — `include_bodies:true` (ANTS-2156) makes each
  (top-N, score-ranked) match additionally carry the FULL enclosing
  definition — `symbol`, `body` lines, `body_start_line`/`body_end_line`,
  `body_truncated`, and `redacted` when secrets were blanked — extracted via
  `ReadRegion::extract` and cut at `max_body_bytes` (default 8192, ANTS-5234;
  `find_definition` and `find_caller` share it), so a session
  copying an in-repo idiom gets the complete exemplar in ONE call instead
  of N follow-up Reads. A match whose signature doesn't resolve to an
  outline symbol carries `body_unavailable:true` (file:line still given).
  Pair with a small `max_results` (default 3). Ranking is the existing
  structural-similarity score; richer canonical-ness signals
  (call-count / recency) are a deferred follow-on.
- **`read_region`** — `call_sequence:true` (ANTS-2157) is the
  integration-brief view: alongside the symbol's body it returns
  `call_sequence` (the body's call-expressions in source order — a
  pipeline's STAGES, each `{line, callee}`, with the line as the
  insertion point; the signature line is skipped, scanning stops at the
  symbol's end) and `accessors` (the distinct `m_` members + `get`/`is`/
  `has` getters referenced — the helpers a new stage usually needs).
  Answers "where do I hook into this pipeline, in order, and what does a
  new step touch?" in one call. Best paired with a `symbol` naming the
  driver function. Opt-in (back-compat when absent); a heuristic line
  scan over the region read_region already slices. v1 is one-function
  scoped (cross-method pipeline mapping is a follow-on).
- **`workspace_search match_wrapped:true` (ANTS-4547)** — matches a
  quotation that is HARD-WRAPPED in the file. A run of whitespace in
  `pattern` matches a run of whitespace *and markdown blockquote markers*
  in the text; `line` reports where the matched span STARTS and each
  row's `text` is folded to one line. Off by default, and LITERAL only —
  with `regex:true` it refuses `bad_args`, because re-flowing a caller's
  regex changes what their own pattern means. Why it exists: prose here
  wraps at ~70 columns, so a line-oriented search misses text that is
  present and exact, and a review gate that DISMISSES a finding whose
  quote it cannot locate then ships the real defect. Normalisation is
  TWO-SIDED — paste the quotation with its own newlines, indentation and
  `>` markers and it still matches unmarked text; normalising only the
  file was the bug that sat in the hand-rolled `sed | tr | grep` version
  of this for months. The rule itself is `src/wrapmatch.{h,cpp}`, shared
  with `roadmap_log op:"amend_body"` (ANTS-4550) so the two verbs cannot
  answer one quotation differently.
- **`workspace_search` timeout fallback (ANTS-6245)** — a literal search
  the wall budget stopped is run once more, leaving out the tracked files
  git has proved cannot hold the text. A completed fallback replies as an
  uncut scan does and adds `timeout_fallback:"git_index"`. A timeout reply
  whose fallback did not complete carries `timeout_fallback_skipped` with
  the reason: `regex`, `control_char`, `budget`, `short_needle`,
  `git_failed`, `no_gain` or `scan_failed`. The rule that picks the skipped
  files is `src/searchprefilter.{h,cpp}`; the design is
  `docs/specs/ANTS-6245-search-timeout-git-fallback.md`.

## Write / edit verbs

**A verb family is documented in one section, so a few read verbs live in
this one** — `feedback_query` shares a bullet with `feedback_log`,
`spec_query`'s list mode sits beside `spec_log` because half its contract
is what `spec_log` refuses, and `project_query` follows `project_settings`
as the other half of the project surface. Look a verb up by name, not by
which heading you expect it under.

- **`apply_edits`** — applies N `{path, old, new}` edits across M project
  files in one atomic-per-file call (pure `ApplyEdits::applyToContent` +
  `QSaveFile` + `fsyncParentDir`); per-edit `skipped[]` (not_found /
  ambiguous / too_large / commit_failed; concurrent_edit when the file
  changed between the read and the write, ANTS-6467; not_utf8 when the
  file is not valid UTF-8, which is never rewritten, ANTS-6534;
  not_regular_file for a FIFO or device, which is never opened, ANTS-6642);
  fail-closed `bad_path` on root
  escape; caller_cwd-Required (ANTS-2022). **Near miss on `not_found`
  (ANTS-4418):** when the file's text differs from `old` only in spacing, the
  skip row also carries `candidates:[{line,text}]`, `near_miss_line` and a
  `hint` — the same field names `read_region` section-mode and `roadmap_log`'s
  bullet locators already use, so one caller path handles all three. Bare
  `not_found` is equally consistent with "the text is gone", "wrong file" and
  "you are one space out", and this is the verb where the third is commonest.
  Reported only on a UNIQUE whitespace-class miss for a SINGLE-LINE `old`: two
  candidates cannot say which to retry, and a multi-line alignment would be a
  confident guess. Retry with the reported `text` verbatim, or with the
  `start_line`/`end_line` form for that line.
- **`project_settings`** — detect a non-standard layout + create/update
  `<root>/.ants/project.json` (the ANTS-2160 reader's source). Ops:
  `detect` (read-only — `{present, suggestion:{source_roots?, reason,
  counts_computed, default_source_count?, total_source_count?,
  would_use_roots?, excluded?}}`; the two counts are OMITTED, not zeroed,
  when `present:true` short-circuits before the walk (ANTS-4648) — a 0 there
  read as a measurement and had a ~3000-line project reported as holding no
  source, so absent now means not-taken and `counts_computed` says which;
  its bounded shallow walk reuses `CodebaseIndex::isIndexableFile` so
  counts agree with what the index admits, and discounts vendored /
  third-party trees — `*-deps`, `*-prefix`, `third_party`, `external`,
  `deps`, `vendor`, … — so a bundled-dependency dir is never ranked as a
  `source_root` nor counted in `total_source_count`, ANTS-3357. On a "miss"
  (default `src/`+`tests/` walk indexes < half the source) it now suggests
  ALL first-party source subdirs sorted count-desc/name-asc — not a
  dominant-cover subset — so a spread src-less layout or a low-count
  entry-point dir like `app/` is covered, not dropped; `reason` is ALWAYS
  non-empty (nullopt `source_roots`, not an empty reason, is the
  "no suggestion" signal); `would_use_roots` echoes the roots already in
  effect (declared on `present:true`, else the default roots that hold
  source) and `excluded` lists the skipped noise/vendored dirs — ANTS-3369),
  `init` (write the detected/explicit keys; refuses
  `settings_exists` on an existing file — no clobber; `written:false`
  when nothing to suggest), `set` (create-or-update; raw-JSON merge
  preserving unknown keys; a `null` value clears a key; refuses
  `bad_args` when no key is supplied, `unrecognised_format` on a
  malformed existing file). Both writes refuse `settings_linked` when
  `.ants` or the file is a link (ANTS-8105). Validation is **STRICT at write-time**
  (`bad_path` on an escaping / non-existent / wrong-type declared path) —
  deliberately unlike the ANTS-2160 reader's lenient read-time drop. The
  file is written **world-readable 0644** by design (NOT
  `setOwnerOnlyPerms`). Pure helpers `ProjectSettings::detect` /
  `applyWrite`; handler `cmdProjectSettings`. `session_orient` surfaces a
  `project_settings_suggestion` block when no settings file exists AND
  `codebase_index.file_count` is below a low-water mark (= 5), so a
  standard project never pays for the detector walk (ANTS-2161).
- **`project_query`** — run an agent-supplied **read-only** Lua snippet
  server-side and return only its marshalled result (the code-execution
  token-saver; ANTS-2093). Args `caller_cwd` + `code` (the snippet, which
  must `return` a value). Host surface is the `project.*` table only:
  `read(relpath)` / `list(subdir?)` / `root()` — plus the
  `string`/`table`/`math`/`utf8` stdlib. **None** of the plugin `ants.*`
  write callbacks are installed; `os`/`io`/`load`/`require`/`debug` stay
  unloaded. Confinement: every `project.*` path runs through
  `PathValidation::validatePath` against the canonical `caller_cwd`
  (canonical anchor — a `..`/absolute/symlink escape raises). Caps: VM
  10 MiB + 100k-instruction hook (inherited), plus a wall-clock and an
  output cap — `claude.mcp_project_query_timeout_ms` and
  `claude.mcp_project_query_result_cap_bytes`, whose defaults and clamps
  are owned by [`mcp-config-keys.md`](mcp-config-keys.md) and deliberately
  not restated here. Threading: each call runs on a **fresh ephemeral
  worker thread** with a bounded join (timeout + 250 ms grace); a snippet
  stuck in an uninterruptible C call is **detached** (returns
  `query_timeout`, worker held as a zombie until process exit) so the GUI
  is never frozen beyond the budget. Marshalling (§2.4): nil→null, bool,
  number (integer subtype preserved; non-finite → `query_error`), string
  (invalid UTF-8 → `query_error`), array-like table → array, string-keyed
  table → object (both recursive, ≤ 32 levels — the bound also catches a
  circular table); function/userdata/thread/non-string-key → `query_error`.
  Feature-gated by `claude.mcp_project_query_enabled` (off →
  `query_disabled`, checked before arg validation; the default is in
  [`mcp-config-keys.md`](mcp-config-keys.md)); under the master
  `claude.mcp_enabled` gate (off → `mcp_disabled`, takes precedence).
  A large result spills via the ANTS-2094 offload path (in
  `isOffloadEligible`). Refusal codes: `query_error` / `query_timeout` /
  `query_oom` / `result_too_large` (mcp-error-codes.md § 6) /
  `query_disabled` (§ 5). Compiled out under `-DANTS_LUA_PLUGINS=OFF`
  (verb unregistered; absent from the catalogue). Pure entry point
  `LuaEngine::projectQueryVerb`; the provider lambda lives in
  `mainwindow.cpp` (the core-lib `RemoteControl` can't see `LuaEngine`).
- **`feedback_query` / `feedback_log`** — read/write the
  `*_Ants_MCP_Feedback.md` files via the pure `FeedbackFile` module
  (delta parse + block render; ANTS-1961/1962); suffix-guarded on
  `_Ants_MCP_Feedback.md`; append-only at EOF. ANTS-4513: the text lives in
  the roadmap store and the file is a read-only export. Both verbs import a
  file on first touch, refuse `store_failed` when the store does not open,
  and never fall back to the file. A hand-edited file makes every write
  refuse `export_drift` until `op:"reimport"` with `confirm: true`; six
  file-tidying ops refuse `retired`.
- **`spec_log`** — writes a spec's Status line / cold-eyes loop log /
  `INV-N` via the pure `SpecLog` module (`op:"set_status"` /
  `"append_status"` / `"append_loop"` / `"append_inv"`), never renumbering.
  `set_status` adds a Status line the spec lacks and answers `inserted:true`
  (ANTS-5690). It reuses
  `spec_query`'s id routing (ANTS-1963). Shared id routing accepts any
  `<PREFIX>-NNNN` id (e.g. `DOOM-0009`, not just `ANTS-NNNN`) and resolves
  the file via `resolveSpecRelForId` — exact `<id>.md`, then a `<id>-*.md`
  glob for topic-suffixed specs (`DOOM-0009-path-tracer.md`), ANTS-3356.
  A file it finds that resolves outside the project root refuses `bad_path`
  (ANTS-6434).
- **`spec_query` list mode (ANTS-3360)** — called with neither `id` nor
  `path`, enumerates the specs dir → `{mode:"list", specs_dir,
  specs:[{id, title, status, path, size_bytes, mtime_ms}], count,
  truncated}` (bounded at 500, filename order) — the spec-side analogue of
  `roadmap_query mode:section_index` for spec discovery. `spec_log` with
  neither id nor path still refuses `bad_id` (it has no list semantics).
- **`roadmap_log` on pass-headings (`#### Pass N.M`) roadmaps** —
  append/append_batch/flip/flip_batch/annotate now WRITE the heading
  format via the pure `PassHeadingWrite` module (ANTS-2126), routed
  before the GFM counter/field guards. `op:"append"` needs a `pass` arg
  (`"43.5"`/`"43.5.B"`); status required, kind/source ignored,
  `.roadmap-counter` untouched. Flip/annotate locate by the synthesised
  `PASS-N-M` id or `headline`; a missing required arg is `bad_args`. The
  other three ops each answer differently, and only one of them refuses
  `format_mismatch` (ANTS-3837): `op:"create_section"` refuses
  `format_mismatch` (`rcPassHeadingsWriteRefusal`); `op:"amend_body"`
  refuses `unsupported_format` (ANTS-3406 — the distinction between the two
  codes is [`mcp-error-codes.md`](mcp-error-codes.md)'s to state, and is
  not restated here); and `op:"bundle_row"` **writes normally** — it appends to a
  Markdown table under a named section and never parses bullets, so the
  roadmap's bullet format never reaches it (ANTS-1691).
- **`roadmap_log op:"flip_batch"` locators and statuses** — a bullet is
  written once per call. A later locator naming a bullet an earlier one
  claimed (the same id, or the same bullet by headline) lands in
  `skipped[]` as `duplicate_locator`, its `error` naming the earlier
  locator index. Where every locator names one bullet,
  `flipped_count + skipped_count` equals the locator count; a `line_range`
  counts each bullet it flips, and is a duplicate only when it matched
  nothing new. `annotate_batch` shares the rule, with `annotated_count`. Both the
  call-level and per-locator `to_status` take `op:"flip"`'s synonyms
  (`rlCanonicalToStatus`: done/complete/completed, wip/in_progress,
  todo/open, maybe/idea) besides the five words and their emoji; anything
  else is `bad_status`.
- **A `note` is prose (ANTS-4549)** — under `op:"annotate"`, `op:"flip"`
  and `op:"flip_batch"` a note may name a trailer key only with the label
  first on its line, the shape the render writes a declaration in.
  Mid-line it refuses `body_shadowed`. The note is appended to the body
  and § 2.6 re-derives every trailer column from that new body, so a bare
  `Kind:` in a sentence was read as a declaration and its following words
  written to the column — caught on AI_Prompts/AIPR-0033 only because the
  store's CHECK constraint refused an invalid kind, which is luck rather
  than a guard: an accepted kind would have written silently, and the
  other four columns have no CHECK at all. Position rather than
  `op:"append"`'s value comparison, because a note supplies no column to
  compare against and blanket-refusing would close § 2.6's own remediation
  route — a `Layman:` note is the only way to fill that column on a
  migrated item, and the render gates on it.
- **`roadmap_log op:"amend_body"` matches across a hard wrap (ANTS-4550)** —
  `old_text` is exact apart from its whitespace runs, which span a
  line break, so a phrase straddling the ~70-col wrap is amended in ONE
  call rather than by N single-line calls whose joint result is checked by
  nothing (the hazard ANTS-4097 could only echo). The wrapped pass runs
  ONLY after the exact pass finds nothing, so no previously-succeeding
  call changed; `body_match_ambiguous` is enforced on whichever pass
  matched. A wrapped match re-flows the lines it spanned into one and the
  envelope carries `wrapped_match:true`. Both the markdown and the store
  path go through `WrapMatch::patchOnce`, differing only in indent policy:
  markdown keeps ANTS-3752's continuation indent for a multi-line
  `new_text`, the store does not, because it holds the body as an
  unindented residual the render indents on the way out.
- **`roadmap_query include_body` returns the continuation block, not the
  rendered bullet (ANTS-4557 / ANTS-4558, 2026-08-20)** — two projects
  measured opposite things in one week and both were right. The store's
  `item.body` COLUMN holds prose; the verb's `body` FIELD is the bullet's
  continuation lines, dedented by their common indent — the head is already
  `headline` / `headline_oneline`, and the indentation below the common edge
  is the author's structure. The trailer lines stay: they are continuation
  lines on both backends. `Layman:` text is carried by no other field the
  list emits, so dropping the trailers would blind the `query=` filter to it.
  **`Source:` no longer belongs in that sentence** — ANTS-4985 made it a
  field of its own beside `kind` and `lanes`, so it is readable without
  parsing the body. The trailer line stays regardless: it is what the render
  writes, and `composed_trailers` reports when the render composed it rather
  than an author writing it.
- **An ABSENT `Source:` reports the empty string, not the `planned` default
  (ANTS-4985, 2026-09-09)** — and which you get depends on the BACKEND, which
  is the part no schema can tell you. On a file-parsed bullet nothing invents
  the value, so `source` comes back empty and a `source:"planned"` filter does
  not collect it: `roadmap-format.md` § 3.5.3's `planned` default is a
  CLASSIFICATION rule for a reader, and § 3.10.2's adapter contract is the one
  describing the envelope. Migration into the store materialises it — that
  column is `NOT NULL` — so a store-migrated project's pre-v1.2 items DO
  collect under that filter. The consequence for a conformance sweep: do not
  look for an empty `source`. It finds every missing bullet on a file-backed
  project and none on a migrated one. Locked by
  `tests/features/roadmap_query_source_filter` INV-7.
- **The store record is still rendered and re-parsed, and a trailer line can
  be COMPOSED (ANTS-4599, 2026-08-20)** — ANTS-4557 dropped the head line
  from the field, not the round trip: `RoadmapSource::appendRecord()` still
  builds each record by parsing `RoadmapRender::bulletText(item)`, which
  emits a trailer line for every column whose key the stored prose does not
  declare at a line start (INV-12). So a body that never wrote `Lanes:` reads
  back carrying one. Measured on ANTS-3722: stored body no `Lanes:` line,
  `lanes` column `["y"]`, returned body ends `Lanes: y.`. The field answers
  *what does this bullet say in `ROADMAP.md`* — truthfully, since the file is
  generated from the store. It does not answer *does the stored body declare
  this field*, and it cannot be made to: nothing marks a composed line, and
  the markdown backend parses the rendered file with no way to know which
  lines a renderer wrote, so marking one backend would diverge the two. Ask
  the `item.body` column when the divergence is the question — which is
  ANTS-4585 phase 2's job, and the reason this is written down.
- **`roadmap_log op:"repair_trailers"` (ANTS-4585 phase 2)** — the other
  ONE-OFF, and the sibling of `backfill_dates` in shape: per project via
  `caller_cwd`, `dry_run`-able, store-only, never a side effect of a read. It
  recovers the `layman` / `source` / `lanes` values migration cut short at a
  hard line wrap (ANTS-4542) or at the full stop inside `e.g.` / `config.yaml`
  (ANTS-4596, ANTS-4597). Those causes are fixed; the short values are still
  stored. **The repair is a re-parse**, because the legacy inline run was never
  stripped from those items' bodies, so the author's full text survives in the
  item's own prose and the current parser reads it correctly. The bullet is
  rebuilt from its head line and its STORED body only, never from the render —
  `bulletText()` composes a trailer line for every column the prose does not
  declare (ANTS-4599), so re-parsing that hands the column straight back and
  the pass becomes a no-op reporting success. **A value is written only where
  the stored one is a strict prefix of the re-parse**, `lanes` compared
  element-wise; everything else is skipped and counted. That guard is the
  design rather than caution: measured across 16 projects, seven items hold a
  column NEWER than its prose because a later `roadmap_log` write updated it
  and left the legacy run alone, and an unguarded re-parse reverts those to
  superseded text with no second copy to check against. Provenance stays
  `asserted` — the recovered text is the author's own adjacent prose and the
  guard only ever extends an already-asserted value, so it recovers an
  assertion rather than inventing one. Idempotent. It CANNOT repair an item
  whose prose no longer carries the run; that text is gone, and no pass
  recovers it. **`strip_runs:true` (ANTS-4507)** removes the other legacy
  shape: a body stored before ANTS-4506 that still ENDS in a trailer run,
  which keeps `roadmap_migrate`'s `items_updated` from reaching zero. The run
  is what `RoadmapParse::stripTrailingTrailerLines()` removes, and it goes
  only where every value it carries equals its column and the prose left
  behind declares none of those keys. Any other trailing run stays and is
  listed in `strip_skipped_ids`, because the render shows the run's value
  today; so does one on an item whose columns the same pass repairs. Each
  removed run is a history row, as `set_body` writes one.
  **`clear_placeholder_source:true` (ANTS-4595)** blanks a `source` of
  `planned` that is `asserted` and has no `created` date. That is the
  placeholder the ANTS-1129 backfill wrote. It touches the caller's project
  only, and also removes a body line declaring only that source. A
  `defaulted` `planned` is the format's default and stays.
- **`roadmap_log op:"backfill_dates"` (ANTS-4501)** — a ONE-OFF that walks
  the project's git history and fills the `created` / `shipped` columns for
  the rows predating forward stamping. Not a `roadmap_query` mode, and
  deliberately: it writes, and that verb's report is pinned read-only. Per
  project (`caller_cwd`, like `roadmap_migrate`), because it needs that
  project's repository while the store is machine-global. Dates come from
  each commit's AUTHOR date — the committer date moves under every rebase,
  so a rewritten history would otherwise change every figure downstream.
  **It never overwrites a non-NULL date**, so it is re-runnable and a hand
  correction survives; it never invents one for an id no commit showed (those
  are counted in `undated_count`); it skips the `shipped` COLUMN for any id
  whose current status is not shipped, so a reopened item is not silently
  re-closed from the ✅ still sitting in its history; and it does not touch
  `last_modified` at all. `dry_run` reports the counts the real run would
  write. The walk stops once no date is missing and says `stopped_early`
  (ANTS-7950). Measured on Ants Terminal 2026-08-20: 1525 revisions in 3.9 s,
  2179 of 2179 items dated, 0 undated. Refusals: `not_a_git_repo`,
  `project_not_registered`, `git_failed`.
- **`roadmap_log op:"place_by_release"` (ANTS-5315)** — a ONE-OFF that files
  each SHIPPED item under the release it shipped in. Contract:
  [`ANTS-5315-release-sections-migration.md`](../specs/ANTS-5315-release-sections-migration.md).
  Store-only and per project, like `backfill_dates`.
  - **Dry run first is enforced.** A direct apply refuses `bad_args`; only
    the `plan_id` of its own dry run applies. `cmdRoadmapLog()` strips the
    internal `_plan_apply` mark from every caller request and sets it on the
    plan's re-dispatch.
  - **The release** comes from the first source that names one (ANTS-6725
    added the first and the fallbacks). (1) The highest released version in
    the leading clause of the item's status text (`extras.source_status`,
    then `resolution`). (2) The lowest changelog entry citing the id: a
    Markdown `## [X.Y.Z]`, or a `- version: X.Y.Z` entry when the changelog
    file is `.yaml` or `.yml`. (3) The lowest stable tag (`X.Y.Z` or
    `vX.Y.Z`; a suffixed tag is not a release) holding a commit whose subject
    begins with the whole id; with none, one citing it anywhere in its
    subject (`source:"mention"`). A citation is a real item id, literal
    (`PASS-43-5`) or spelled with the project's prefix (`Pass 43.2/43.3`).
    `commit_evidence:false` turns off (3); an untagged commit still makes
    its item `unreleased`, and tags still mark versions released.
  - **What stays put.** Open, considered and dropped items never move. A
    shipped item with no release stays and is listed in `unplaced` with a
    reason: `unreleased` (cited under `[Unreleased]`, or a commit on any ref,
    `git log --all`, that no stable tag holds), `no_evidence`, or
    `human_placed`. With `unknown_section:"<title>"`, `no_evidence` items
    move to that level-2 section instead, created when missing.
  - **Sections.** It reuses one section per release, or creates
    `X.Y.Z — released <date>` placed by ANTS-1878 § 2.3a. Any other section
    titled with a released version is retitled so the version moves to the
    end: `<rest> (X.Y.Z wave)`. A slug collision refuses `bad_args` and
    writes nothing.
  - **The marker.** Each move writes a `section` history row and a
    `placed_by` row. An item someone moves after that is `human_placed` and
    stays. Where those rows would exceed the history cap, the apply refuses
    `store_failed` rather than drop the marker.
  - **The reply** carries every count uncapped, the full section lists
    (`sections_created`, `_reused`, `_retitled`, `_emptied`) and sampled
    rows (`moved`, `unplaced`, `disagreements.sample`). `sample_limit`
    (1–200, default 50) caps each sample; a capped one sets `*_truncated`.
  - Git reads share a 50 s budget; over it, or on a git error, it refuses
    `git_failed`. A project that is not a git repository gets no tag
    evidence and no error.
- **`roadmap_log` on a store-migrated project (ANTS-3809)** — all eight ops
  (`append`, `append_batch`, `flip`, `flip_batch`, `annotate`,
  `amend_body`, `create_section`, `bundle_row`) **mutate the store and
  re-render** instead of splicing markdown; `RoadmapRender::render()`
  writes every byte of the roadmap files. "Store-migrated" is the pair
  ANTS-3793's `RoadmapSource::migratedProject()` tests — a store row *and*
  a roadmap in a dialect the store serves, `ants-v1` or pass-headings
  ([`roadmap-data-model.md`](roadmap-data-model.md) INV-3). A project with a
  store row but a GFM roadmap keeps the GFM splice path. On a pass-headings
  one, the ops with a store route write through it and the rest refuse
  `unsupported_format` (ANTS-5334, ANTS-5641). A project with no store row
  is unaffected. Differences a
  caller sees:
  - **The render owns the WHOLE file, and every write now says what that
    cost.** A hand-edit the store does not model — the preamble above the
    first heading is the case with no verb at all — is reverted by the next
    op, and used to be reverted in silence under an `ok:true` envelope
    (ANTS-4465). `items_rendered` reads as reassurance and is not: it counts
    items, not content, so a store that has fallen behind the file passes it
    exactly as a fresh one does (ANTS-4462). So `commitAndRender()` renders
    the store as it stood **before** the mutation and diffs that against the
    file, reporting `publish_overwrote_file_text` (bool) plus
    `discarded_edit_lines` on the true arm — `would_*` on a dry run, per
    ANTS-4463's tense rule. The check measures a divergence and cannot tell
    a hand edit from a stale render. Both are **absent** when nothing measured the
    file, which is not the same as clean. Three things the shape rules out:
    diffing the *post*-mutation render instead (it differs from the file by
    the change the call was made to write, so every healthy write reports);
    comparing mtimes (the sequence writes the store and *then* the file, so
    the file is always newer and every project reads stale); and refusing on
    drift (one hand-edit anywhere would brick every op, which is the
    `render_gate_unmet` shape both items were filed against). Expect one true
    report per project on the **first** write after a migration: the file
    still carries the author's bytes wherever the store keeps a canonical
    form — a table separator, say (ANTS-3832) — and that publish really does
    overwrite them.
  - **Envelope**: `line`, `lines`, `bytes` and `bytes_written` are all
    dropped, and `files_written` / `items_rendered` come from the render.
    On the markdown path `line` **would be** `firstLine + 1`, and ANTS-3793
    INV-2 declares `firstLine` / `lastLine` to be 0 on the store path — so
    every bullet would report line 1, which is why the field is dropped
    instead of sent meaningless.
    **ANTS-4844 adds `bullet` (`would_be_bullet` on a preview)** to
    `op:"flip"` and `op:"annotate"`: the bullet the render will emit for the
    item. **ANTS-5263 makes it opt-in** with `return:"full"`; by default the
    reply carries only `post_bullets` {id, status, headline}.
    **ANTS-4485 — on a store-backed ants-v1 project, `flip`, `annotate`,
    `flip_batch`, `annotate_batch`, `amend_body`, `amend_headline` and
    `set_body` locate an `id` or `headline` in the STORE**, so an item absent
    from `ROADMAP.md` is still writable. A locator found in the file and not
    the store refuses `bullet_not_found` naming the store and
    `roadmap_migrate`. Not-found suggestions come from the store. A lone
    `line_range` refuses `locator_unsupported` on all three handlers. `op:"append"` has echoed its would-be bullet since ANTS-2077, and
    flip EDITS an existing bullet rather than adding one — the higher-stakes
    of the two, with the weaker preview. It is not a substitute for the
    dropped `bytes`, and does not restore it: `bytes` measured different
    things on the two paths, so it could not be read as a change magnitude
    either way.
    The bullet is rendered INSIDE the write sequence, where the mutated row
    exists. Rendering it after `commitAndRender()` returns would show the
    PRE-write state, since a dry run has rolled back by then. Per dialect, so
    a pass-headings project is not shown an ants-v1 bullet its file will
    never contain. Capped for a batch, and a gate-refused dry run still
    returns none — it never reaches the echo.
  - **`dry_run` commits nothing on either path, but the store path can
    refuse instead of previewing.** The preview is produced by the same
    validating render, and the gate is checked *before* the dry-run return,
    so on a project with an unmet gate a `dry_run` call refuses
    `render_gate_unmet` and returns no would-be bullet — where the markdown
    path has no equivalent gate and previews whenever the op resolves at
    all. Otherwise the would-be result comes back and neither the store nor
    the file is touched.
  - **`line_range` has three outcomes, not one.** It exists only inside
    `flip_batch`'s `locators[]`, and it is last in locator precedence. A
    range that is the **effective** locator (no `id` / `anchor` /
    `headline` beside it) is refused `locator_unsupported`
    (ANTS-3809 § 2.4) — the store fills `firstLine`/`lastLine` with 0, so a
    range from line 1 would match *every* bullet. One accompanied by an
    `anchor` still refuses `bad_op_combo`, the `ants-v1` format refusal
    that runs ahead of the store dispatch. One accompanied by an `id` or
    `headline` is simply unused — those win on precedence. Both refusals
    are **per locator** and land in `skipped[]`, so the batch's other
    locators still apply.
  - **Trailer columns follow the body — for the columns the request did not
    itself supply.** `flip` / `annotate` / `amend_body` re-derive `kind` /
    `layman` / `source` / `lanes` / `evidence` from the body they just
    wrote (ANTS-3809 § 2.6 / INV-4); a column the request *did* supply
    keeps the supplied value and is not re-derived. `append` /
    `append_batch` instead refuse `body_shadowed` when a supplied column
    and the body in the same request disagree on that key's value
    (ANTS-3809 § 2.5). `append` refuses the call; `append_batch` refuses
    **per bullet**, dropping that one into `skipped[]` — evaluated before
    ids are assigned, so a dropped bullet leaves no gap in the batch's
    contiguous id run.
  - **Id allocation** reads the store's `id_high_water` row, still floored
    to the committed corpus ([`roadmap-format.md`](roadmap-format.md)
    § 3.5.1); `.roadmap-counter`
    is neither read nor written. `id_strategy:"stable_prefix"` consults
    neither carrier. This is the cutover's **interim** rule — ANTS-3794
    replaces the corpus floor with the published export.
  - **`bundle_row`** is a read-modify-write of the section's first
    `kind='table'` element's canonical-JSON payload (ANTS-3756 INV-24),
    creating exactly one when the section has none.
  - **New refusal codes** — `render_gate_unmet` (a public open item with no
    `Layman:` line blocks the render — scoped since ANTS-4628 to the items
    the write TOUCHES, so the caller's own bullet is always among them and
    the project's other uncured items do not refuse it), `render_failed` and
    `store_failed`, plus `locator_unsupported` and `body_shadowed` above,
    and `write_failed` reused for a committed store whose publishing
    render did not land. `render_gate_unmet`, `render_failed` and
    `store_failed` write nothing, rolling the transaction back wherever
    one had opened (ANTS-3809 INV-1);
    `write_failed` leaves the store committed and the file stale-behind,
    recoverable by re-running the render — any later successful op on that
    project does it, since every op re-renders the whole project.
    `render_gate_unmet`'s envelope carries `gate_failures[]` naming the
    offending ids, so the caller is not left guessing which items block it —
    and since ANTS-4628 each is one the same call can repair, because a note
    declaring the `Layman:` trailer first on its own line — any line, not
    only the note's first — sets the column. **ANTS-4141 adds `render_would_drop`** at the same seam and
    with the same write-nothing, roll-back semantics: the write path renders
    the store's whole document, which assumes the store is a superset of the
    file, and where that is false a bullet the store never imported is
    absent from the render's output and the publish deletes it. The dry
    render's id set is compared against the ids the files it would rewrite
    hold today, and the ids are named in `error` rather than an array —
    capped at 25 with a `+N more` tail, because the remedy is one import and
    not a per-id edit. Full entries in
    [`mcp-error-codes.md`](mcp-error-codes.md). Spec
    `docs/specs/ANTS-3809-roadmap-write-half.md`.

### `roadmap_migrate op:"reroot"` (ANTS-3857)

- **A real reroot queues a move of the terminal's saved state** (ANTS-7887):
  the project's token-savings history and Roadmap window layout in
  config.json follow it to the new root. The reply carries
  `config_move_queued: true`, or `false` with `config_move_error`; a failed
  queue does not fail the reroot. A dry run, a refusal or an `unchanged`
  reply carries neither. A reroot into a folder inside the old root, or the
  reverse, queues nothing and replies `false` with the reason. The running
  terminal applies the move; one queued
  while none runs applies at the next start. Audit trust stays at the old
  root. Spec `docs/specs/ANTS-7887-reroot-config-move.md`.

### `session_message` (ANTS-4622)

The contract is `docs/specs/ANTS-4622-cross-session-mailbox.md`.

- **A slug a project held before a rename still receives its mail**
  (ANTS-7888). The reply, the dry-run reply and a refusal then carry
  `alias_of`, the project's current slug. In a `to` list, that entry's
  object in `sent`, `refused` or `would_refuse` carries it. `to` echoes what
  was sent, and `op:"outbox"`'s `to` filter takes the current slug only.
- **`unacked_count` leaves out mail that is snoozed or has lapsed**
  (ANTS-6758); `snoozed_count` appears when there is any. `days` sets both:
  how long to snooze, or how long a sent message stays unread before it lapses.

### `colony` (ANTS-4908)

The contract is `docs/specs/ANTS-4908-colony-work-queue.md`.

- **The caller's folder decides its role.** A linked git worktree is a worker
  and its root is the claim's owner; any other folder is the orchestrator.
- **`claim` is safe to repeat.** The holder gets the same task back with
  `resumed:true`. `empty:true` means no work is left, never a failed write.
- **A claim does not touch the roadmap.** The item's status, history,
  `ROADMAP.md` and the export stay as they were.
- **A stale claim is shown, not handed on.** The orchestrator checks the worker
  is gone, then calls `release`.

### `colony_spawn` (ANTS-4909)

The contract is `docs/specs/ANTS-4909-colony-spawn.md`.

- **It starts a worker and claims nothing.** The task stays `queued` until the
  worker claims it. A worker that never starts leaves it there.
- **`cwd` names the worker later, not `index`.** A tab's index changes as tabs
  move or close.
- **Any shell in a worktree counts towards `colony_max_workers`**, a tab the user
  opened there included. Removing the worktree or closing the tab frees it.
- **It needs a running terminal.** `ants-mcpd` forwards it.

### `know_how` (ANTS-6310)

The contract is `docs/specs/ANTS-6310-know-how-store.md`.

- **Reads need only a `caller_cwd` that resolves.** A write also needs that
  folder inside a registered project, whose slug becomes `author`.
- **Only a committed row creates `knowhow.sqlite`.** A read, a refusal or a
  `dry_run` leaves an absent file absent, and the SessionStart hook relies on
  that.
- **`find` matches any token**, so a sentence works, and a topic, title or tag
  match outranks a body match.
- **`update` with no field records a check.** It moves `last_verified` and
  nothing else, and it makes a retired entry active again. `retire` on an
  entry already retired changes nothing.
- **`purge` erases from the live file only.** `file_scrubbed:false` means
  another connection is inside a transaction, so the text stays on disk until
  the last connection closes.

### `ci_report` (ANTS-6399)

The contract is `docs/specs/ANTS-6399-ci-report-verb.md`.

- **`source:"saved"` starts no process.** Nor does `session_orient`'s
  `ci_report` block, which reads the same saved file.
- **`op:"checks"` is a separate, small read** (ANTS-5706): one pull
  request's or ref's check counts and failing names, beside its base
  branch's. It saves nothing and does not touch the saved report.
- **`op:"gate"` reads this machine's push-gate timings** (ANTS-6701), from
  `ci-gate/history.jsonl` in the git common dir, with no `gh` call.
- **Only a whole default report is saved:** no `workflow`, the default
  `days`, and an empty `fetch_errors`. A narrower or partly failed run never
  replaces the warning `session_orient` shows.
- **A live call is bounded** at 120 s and 300 `gh` calls. The jobs calls
  stop with 30 calls or 30 s left, so cache usage, annotations and logs still
  run. A stopped fetch sets `truncated_reason` and still reports.
- **Budgets come from today's workflow files.** A value the reader cannot
  read is listed in `unread[]` and no check uses it.
- **One live run per project:** a second refuses `already_running` while the
  first holds its lock beside the saved report.
- **Log calls pass `--allow-escape-sequences`.** Without it `gh` refuses a
  job log holding terminal escape codes.

### `github_file` (ANTS-5347)

- **It reads GitHub through your own `gh` login, and only reads.** Each call
  asks again; nothing is cached.
- **`not_found` covers a missing repository, ref or path, and a private
  repository the login cannot read.** GitHub answers all four alike.
- **Slices are `read_region`'s**, secrets redacted the same way. Contract:
  [`tests/features/mcp_github_file/spec.md`](../../tests/features/mcp_github_file/spec.md).

## `model_switch_stats`

(ANTS-1735, extended by ANTS-1889, sharpened by ANTS-1891.) Required
`caller_cwd`; ETag + `fields` opt-in. Aggregates the model-switch ledger
into avoided/regret ratios and pending-record counts (the trust signal
that gates the default-ON flip of
[`docs/specs/ANTS-1735-autonomous-claude-code-model-switcher.md`](../specs/ANTS-1735-autonomous-claude-code-model-switcher.md) § 8 OQ-3; never writes
ledger/config).

This verb gets its own H2 rather than a bullet under § Read verbs because
its envelope has accreted six revisions' worth of contract; the shape is
deliberate, not an inconsistency.

- Envelope surfaces the live switcher config
  (`auto_model_switch_enabled`, `floor_tier`, `min_dwell_sec`) + `scope`
  echo so callers can tell "feature OFF" from "ON, no candidates yet"
  from "ON with measured outcomes"; accepts optional `scope:"project"`
  (default) or `"global"` to aggregate across all projects (ANTS-1889).
- ANTS-1891 — `regret_count` includes under-route harm;
  `measured_downgrades` excludes inconclusive 0-turn records (counted in
  new `inconclusive_count` instead); `clean_end_count` +
  `weighted_avoided` credit clean session-ends (no override / correction
  / under-route within ~10 min of session end) as ½ Opus turn avoided
  each, so end-of-task downgrades — the dominant ledger shape — are no
  longer invisible; headline withholds the ratio until a configurable
  floor of measured downgrades is reached and reads "calibrating (N/F
  measured)" below the floor (ANTS-1909 renamed the pre-floor phrase from
  "insufficient data"). Envelope readers should check
  `measured_downgrades > 0` before treating `regret_rate` as meaningful.
- ANTS-1894 (INV-12) — envelope additionally carries a slim
  `near_misses:{total_24h, dominant_blocker}` block (independent and
  meaningful from the first record); pass `mode:"near_misses"` for the
  full blocker breakdown.
- ANTS-1909 — the headline also carries the `dwell=Ns` parenthetical
  and, when the 24 h near-miss block is non-empty, appends "N near-misses
  in 24 h blocked by <dominant_blocker>" on both the no-switches and
  calibrating branches so the trust signal reads as "evaluating but
  blocked" rather than "feature did nothing".
- ANTS-1944 — `g.current` is actuator-anchored (repeat-suppression
  only): a pure `reconcileCurrentTier` helper in `modelautoswitch`
  overrides the stale transcript read with the actuator's last-injected
  tier, but ONLY when the clamped recommendation equals that tier
  (suppressing a re-fire, never reverting a user's manual `/model`).
  Provenance fields on `Result` (`currentModelFromCommand`,
  `currentModelTsMs`) let the helper distinguish a fresh command read
  (always wins) from an assistant-turn read that may be stale.
- ANTS-1941 — the trust signal counts only current-epoch records:
  `StatsConfig::minEpoch` is set to `kSwitcherEpoch` at both dispatch
  sites so pre-fix contamination is filtered out by the epoch boundary,
  not the age window (the age window can't evict recent pre-fix records).
  Envelope adds `min_epoch` + `excluded_pre_epoch_count` when
  epoch-filtered; callers reading `regret_rate` from the live MCP verb
  now measure only the current switcher behaviour. `statsForProject` /
  `statsEnvelope` and any `minEpoch=0` caller remain unaffected (all-time
  forensic view).

## Cold-eyes loop log

Moved to [`docs/reviews/mcp-behavioural-notes-review-log.md`](../reviews/mcp-behavioural-notes-review-log.md).
A standard carries rules; its review history is read far less often and
was the larger half of this file.
