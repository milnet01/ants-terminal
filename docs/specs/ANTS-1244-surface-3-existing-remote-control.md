# ANTS-1244 — Surface 3 existing remote-control verbs as MCP tools (`roadmap_query`, `tab_list`, `get_text`)

**Status:** shipped 0.7.86 (2026-05-12).
**Kind:** implement (additive; surfaces logic that already exists.

- **Source:** user-2026-05-12 (token-reduction priority per memory
  `project_focus_claude_integration`).
- **Lanes:** `claudeintegration` (MCP `tools/list` + `tools/call`
  dispatch + 3 new provider hooks), `mainwindow`
  (`setupClaudeMcpProviders` wires the new lambdas), `remotecontrol`
  (promote 3 private cmd handlers to public — body unchanged).
  in a different transport).

## 0. Table of contents

- § 1 — Problem
- § 2 — Mechanism
- § 3 — Surface area (files touched)
- § 4 — Invariants (regression-locked)
- § 5 — Acceptance tests
- § 6 — Cross-references
- § 7 — Memory + token-saving budget
- § 8 — Re-open conditions
- § 9 — Out of scope
- § 10 — Verification log

## 1. Problem

The in-process MCP server in `src/claudeintegration.cpp:1054-1292`
already exposes 6 tools (`get_scrollback`, `get_cwd`,
`get_session_info`, `get_last_command`, `get_git_status`,
`get_environment`) over a per-Ants Unix socket
(`$TMPDIR/ants-terminal-mcp-<pid>`). Claude Code sessions running
inside Ants tabs can register that socket in
`~/.claude/settings.json`'s `mcpServers` block and use the tools
directly via JSON-RPC `tools/call` — no shell dancing required.

Three of the most useful pieces of state a Claude session typically
wants are **not** in that set:

| Want | Today | Cost (tokens per session that needs this) |
|---|---|---|
| "What's on the project's roadmap?" | `Read ROADMAP.md` (482 KiB file → ~123 K tokens at 4 chars/token) | 123 K |
| "What other tabs are open in this Ants instance?" | `Bash` shells out to `ants-terminal --remote tab-list` and parses the JSON | bash-glue Claude composes (~30-100 tokens) on top of envelope cost both paths share |
| "What did tab N print recently?" | `Bash` → `--remote get-text --tab N --lines 50` | same shape — ~30-100 tokens of bash-glue on top of shared envelope |

The "saving" headline below applies **only to sessions that
actually need the data**. CLAUDE.md autoloads at session start
(13 KiB / ~3.5 K tokens, project convention); ROADMAP.md does
not — Claude pulls it on-demand for planning / triage / status
work. No telemetry today, so the per-session probability isn't
quantified; this tool exists so the *common* path becomes the
cheap path without having to estimate that probability up front.
ANTS-1245 (roadmapped 2026-05-12) will close that telemetry gap
by tracking real per-session token usage.

All three are already implemented as `RemoteControl::cmdRoadmapQuery`
(now `src/remotecontrol_roadmap_query.cpp`), `cmdTabList`, and `cmdGetText`
(`:331`). They return structured JSON, are peer-cred-gated +
mtime-cached (in the roadmap case), and have a test corpus pinning
their semantics.

Surfacing them as MCP tools eliminates the file Read entirely for
`roadmap_query` and the bash-glue token cost for the other two.
For a session that *would have* read ROADMAP.md, the saving is
~110 K tokens (123 K Read cost → ~13 K structured response,
measured per § 7 below). For `tab_list` / `get_text`, per-call
saving is ~30-100 tokens of bash-glue Claude no longer has to
compose, on top of envelope cost that's shared by both transports.

The fix is mechanical: register 3 entries in `tools/list`, add 3
cases to `tools/call`, wire 3 provider lambdas in
`setupClaudeMcpProviders` that delegate to the existing
RemoteControl cmd handlers. No behavior in the IPC transport
changes; no new business logic. Promote the 3 cmd handlers from
`private` to `public` in `remotecontrol.h` so the MCP layer can
call them through the existing `MainWindow::m_remoteControl`.

## 2. Mechanism

### 2.a Delegate vs duplicate

Two paths to share logic between the two transports:

1. **Duplicate** the body of each cmd handler into a lambda in
   `setupClaudeMcpProviders`. Pro: zero header churn. Con: the
   roadmap-query path has a 100 ms mtime cache (`m_roadmapCacheMtimeMs`,
   INV-10 on the IPC verb's spec) — duplicating means each transport
   keeps its own cache, doubling cache-miss latency on the first call
   after an edit.
2. **Promote + delegate.** Make the 3 cmd handlers public on
   `RemoteControl`; provider lambdas call them on the existing
   `MainWindow::m_remoteControl`. Pro: cache is shared, INV-10
   latency budget covers both transports, no body duplication, easy
   regression test (one impl, two transports). Con: small header
   churn (3 lines moved from `private:` to `public:`).

**Chosen: 2 (promote + delegate).** The cache-share alone is worth
the header churn, and it keeps the two transports semantically
identical — a regression-pin in `roadmap-query`'s feature test
covers both transports for free.

### 2.b MCP tool schemas

JSON-RPC `tools/list` payloads for the 3 new tools:

```json
{
  "name": "roadmap_query",
  "description": "Query the active tab's ROADMAP.md as structured bullets. Each bullet returns {id, status, headline, kind, lanes}. Envelope: {ok:true, bullets:[…], path, count} on success or {ok:false, error, code} when the active tab's project has no ROADMAP.md. The full bullet set is returned — narrow client-side by status or substring. Future enhancement (out of scope here, see § 9): optional `status` parameter to gate to active items, cutting payload ~8×."
}
```

```json
{
  "name": "tab_list",
  "description": "List all open terminal tabs in this Ants instance. Each tab object: index, title, cwd, shell_pid, claude_running (bool), color (hex string or empty). Returns {ok:true, tabs:[…]}."
}
```

```json
{
  "name": "get_text",
  "description": "Read trailing scrollback lines from a tab. Optional `tab` (integer, default = active tab) and `lines` (integer, default 100, capped at 10000). Returns {ok, text, lines, bytes} or {ok:false, error} when the tab index is out of range.",
  "inputSchema": {
    "type": "object",
    "properties": {
      "tab":   {"type": "integer"},
      "lines": {"type": "integer", "default": 100}
    }
  }
}
```

The first two take no parameters; `roadmap_query` always queries the
*active* tab (matching the IPC verb's contract — `cmdRoadmapQuery`
calls `m_main->roadmapPathForRemote()` which takes no tab argument).
A Claude session in tab A asking `roadmap_query` therefore gets tab
A's project roadmap; querying tab B's project roadmap is out of scope
for this commit and would require an IPC-verb signature extension
first. `tab_list` is inherently global. `get_text` has the same `tab`
/ `lines` shape as the IPC verb at `remotecontrol.cpp:331-378`.

### 2.c Result envelope

MCP `tools/call` result envelope per the existing pattern (see the
6 current tools at `claudeintegration.cpp:1226-1258`):

```json
{
  "content": [{"type": "text", "text": "<compact-json>"}]
}
```

The JSON returned by the cmd handler is serialised compactly and
wrapped in a single text-content block. Claude sees structured data
inside an MCP tool result.

### 2.d Provider plumbing

Three new `ClaudeIntegration` setters, mirroring the existing 5
provider lambdas (`setScrollbackProvider`, `setCwdProvider`,
`setLastCommandProvider`, `setGitStatusProvider`,
`setEnvironmentProvider`; all removed, these tools now register through
`registerToolProvider` in `src/mainwindow_mcp.cpp`). Five providers but six tools — the sixth,
`get_session_info`, reads `ClaudeIntegration` member state directly
(`m_state`, `m_activeSessionId`, etc.) without a provider lambda.
The new three each need a provider because the source of truth is
`m_remoteControl` on the MainWindow.

```cpp
void setRoadmapQueryProvider(std::function<QString()> provider);
void setTabListProvider(std::function<QString()> provider);
void setGetTextProvider(std::function<QString(int tab, int lines)> provider);
```

Each provider returns the **already-serialised JSON string** (compact
form) so the MCP dispatcher just wraps it in a content block without
re-parsing. `setGetTextProvider` (removed; `get_text` registers through
`registerToolProvider` and its handler reads `tab` and `lines` from the
argument object) took `tab` and `lines` ints; a
caller passes `-1` for tab to mean "active tab" and `0` for lines to
mean "default 100" — matching the IPC verb's defaults.

In `MainWindow::setupClaudeMcpProviders`:

```cpp
m_claudeIntegration->setRoadmapQueryProvider([this]() -> QString {
    return QString::fromUtf8(
        m_remoteControl->cmdRoadmapQuery().toJson(QJsonDocument::Compact));
});
m_claudeIntegration->setTabListProvider([this]() -> QString {
    return QString::fromUtf8(
        m_remoteControl->cmdTabList().toJson(QJsonDocument::Compact));
});
m_claudeIntegration->setGetTextProvider(
    // tab < 0 → omit (active tab); lines <= 0 → omit (default 100).
    [this](int tab, int lines) -> QString {
        QJsonObject req;
        if (tab   >= 0) req["tab"]   = tab;
        if (lines >  0) req["lines"] = lines;
        return QString::fromUtf8(
            m_remoteControl->cmdGetText(req).toJson(QJsonDocument::Compact));
    });
```

`m_remoteControl` is created at `mainwindow.cpp:1058` (before
`setupClaudeMcpProviders` at `:3494`). Always non-null; `start()`
failure leaves the object alive and addressable, the socket
listener just doesn't bind. The cmd handlers themselves don't
require the socket to be live — they only read `m_main` state.

### 2.e Dispatcher edit

In `tools/list` add 3 entries. In `tools/call` add 3 `else if`
clauses, each guard-checking the provider before invoking. Tool
description text matches § 2.b. Same `makeTextContent` helper
(removed; now `ClaudeIntegration::toolCallResult`) already in place. No JSON-RPC envelope changes (`reqId`,
`haveResult`/`error`, `disconnectFromServer` flow is unchanged).

The `get_text` case extracts the two optional MCP arguments
explicitly via `isDouble()`, applying the "-1 = active tab" /
"0 = default lines" sentinels that the provider lambda reads
(per INV-9). The pre-existing `get_scrollback` MCP case uses
`.toInt(50)` (default-fallback overload) at
`claudeintegration.cpp:1227-1228` — fine when "argument absent"
and "argument == 0" are interchangeable. `get_text` cannot use
that overload because `tab=0` is a valid index distinct from
"tab omitted", so the dispatcher adopts the IPC verb's
`isDouble()` predicate (`remotecontrol.cpp:347`):

```cpp
QJsonObject args = params.value("arguments").toObject();
const QJsonValue tabVal   = args.value("tab");
const QJsonValue linesVal = args.value("lines");
int tab   = tabVal.isDouble()   ? tabVal.toInt()   : -1;
int lines = linesVal.isDouble() ? linesVal.toInt() :  0;
result["content"] = makeTextContent(m_getTextProvider(tab, lines));
toolHandled = true;
```

Both transports now apply identical semantics for the
omitted-vs-zero distinction.

## 3. Surface area (files touched)

| File | Change | LoC |
|---|---|---|
| `src/remotecontrol.h` | Move 3 method decls from `private:` to `public:` | 3 |
| `src/claudeintegration.h` | Add 3 setter decls + 3 member vars | ~6 |
| `src/claudeintegration.cpp` | 3 setter bodies (assignments), 3 `tools/list` entries, 3 `tools/call` cases | ~50 |
| `src/mainwindow.cpp` | 3 lambda wires in `setupClaudeMcpProviders` | ~14 |
| `tests/features/mcp_extra_tools/spec.md` | New | ~120 |
| `tests/features/mcp_extra_tools/test_mcp_extra_tools.cpp` | New, drives MCP socket directly | ~150 |
| `CMakeLists.txt` wire-in | Append `tests/features/mcp_extra_tools/test_mcp_extra_tools.cpp` to the `SOURCES` block of `ants_add_gui_bundle(test_claude …)` at top-level `CMakeLists.txt` ~line 752 (the bundle that already drives `claudeintegration` tests). No per-feature CMakeLists.txt — the bundle pattern doesn't use them. | ~2 |

Total: ~350 LoC across 4 source files + 2 test files + 1 CMake
wire-in.

## 4. Invariants (regression-locked)

| # | Lane | Statement |
|---|---|---|
| 1 | mcp/protocol | `tools/list` returns **9** entries (6 existing + 3 new), tested as set-membership not array-order (Claude treats the list as a set). The 3 new tool descriptors carry the exact `name` strings `roadmap_query`, `tab_list`, `get_text`. |
| 2 | mcp/protocol | `tools/call` with name `roadmap_query` returns `{result:{content:[{type:"text",text:<compact-json>}]}}` envelope. Parsing the inner `text` yields a JSON object matching the IPC verb's shape (`{ok, bullets[]}` on success or `{ok:false, error, code:"no_roadmap_loaded"}`). |
| 3 | mcp/protocol | `tools/call` with name `tab_list` returns the same envelope shape, inner JSON `{ok:true, tabs:[…]}`. |
| 4 | mcp/protocol | `tools/call` with name `get_text` accepts optional `tab` + `lines` arguments under `params.arguments`. With both absent, returns the active tab's last 100 lines. With `lines=10` returns ≤10 lines. With out-of-range `tab` returns `{ok:false, error:"get-text: no tab at index …"}`. |
| 5 | mcp/protocol | The 6 pre-existing MCP tools (`get_scrollback`, `get_cwd`, `get_session_info`, `get_last_command`, `get_git_status`, `get_environment`) continue to function. Same `tools/list` and `tools/call` smoke-test passes against each. |
| 6 | parity | The JSON returned by `roadmap_query` / `tab_list` / `get_text` MCP tools is **byte-identical** to the JSON returned by the corresponding `--remote` verb against the same Ants instance state. The two transports share the implementation, not a copy. |
| 7 | cache | The roadmap-query 100 ms mtime cache (`m_roadmapCacheMtimeMs` declared in `remotecontrol.h:134`, read in the freshness check in `src/remotecontrol_roadmap_query.cpp`) is hit by both transports — successive `roadmap_query` MCP calls within 100 ms return the same `m_roadmapCacheBullets` content without re-parsing the file. Because the cache lives on the `RemoteControl` instance the IPC verb already drives, the existing `remote_control_roadmap_query` feature test covers the shared cache for both transports; this spec's test asserts only that the MCP transport invokes the same `cmdRoadmapQuery` (parity / INV-6), not the cache-internal state. |
| 8 | auth | The MCP socket's existing `SO_PEERCRED` UID check at `claudeintegration.cpp:1116-1126` continues to gate every connection. Adding 3 tools does not relax authentication. |
| 9 | tab-zero | `get_text` with `"tab": 0` (a valid tab index, distinct from "tab omitted") routes to tab 0 — the IPC verb's `tabVal.isDouble()` guard at `remotecontrol.cpp:347` distinguishes omitted-from-zero. To preserve that distinction across the MCP transport: the dispatcher passes `tab = -1` when `params.arguments.tab` is absent, `tab = <int>` when present (including 0); the provider lambda writes `req["tab"]` only when `tab >= 0`. The IPC verb then sees a JSON object whose `tab` field is present iff the caller supplied one. |

## 5. Acceptance tests

`tests/features/mcp_extra_tools/test_mcp_extra_tools.cpp` — GUI-free,
links `ClaudeIntegration` + `RemoteControl` + `MainWindow` minimum
deps. Drives the MCP socket directly with `QLocalSocket` (no Claude
Code in the loop). Test cases:

1. **T1 — tools/list count.** `initialize` → `tools/list` → expect
   array length == 9. Asserts INV-1.
2. **T2 — roadmap_query no roadmap.** Run against a tab whose cwd
   has no ROADMAP.md. `tools/call` `roadmap_query` → parse inner
   text → `{ok:false, code:"no_roadmap_loaded"}`. Asserts INV-2
   error path.
3. **T3 — roadmap_query happy path.** Stage a tiny `ROADMAP.md` in
   a tmp cwd, point an Ants tab at it, call. Inner JSON has
   `ok:true, bullets[]` with at least one entry. Asserts INV-2
   success path.
4. **T4 — tab_list.** With 2 tabs open, call `tab_list`. Inner JSON
   `ok:true, tabs[]` has length 2 with valid index/title/cwd fields.
   Asserts INV-3.
5. **T5 — get_text default.** Synthetic PTY output → `get_text` no
   args → returns the trailing lines (≤100). Asserts INV-4 happy.
6. **T6 — get_text tab=N.** Same with explicit `arguments:{tab:1}`
   → returns tab 1's text not tab 0's. Asserts INV-9 (zero is
   distinct).
7. **T7 — get_text out-of-range.** `arguments:{tab:99}` → inner
   `{ok:false, error}`. Asserts INV-4 error.
8. **T8 — parity with IPC.** Compare `roadmap_query` MCP response
   inner text against `RemoteControl::cmdRoadmapQuery()` direct call
   — byte-identical. Asserts INV-6.

CMake: append the test source to the existing
`ants_add_gui_bundle(test_claude …)` block in top-level
`CMakeLists.txt` (~line 752 — the bundle that already pulls in
`claudeintegration` via `ants_claude_lib` + `Qt6::Network`). The
per-feature directory ships `spec.md` + `test_*.cpp` only; the
bundle pattern doesn't use per-directory CMakeLists.txt files.

## 6. Cross-references

- **ANTS-1117** (`docs/specs/ANTS-1117-claude-code-running-ants-gui.md`) — the `roadmap-query`,
  `tab-list`, `get-text` IPC verbs themselves. This spec extends
  their reach to MCP; the verbs' contract is unchanged.
- **ANTS-1162** (ROADMAP-only, line 5514 — no per-spec file yet) —
  Claude Code integration platform (parent initiative). This is a
  P0 down-payment on sub-item (4) — "MCP server companion binary";
  we land the *richer tool set* on the *existing in-process* MCP
  server first, then the standalone binary follows in a later
  phase if/when stdio MCP is needed.
- **ANTS-1151** (shipped — see `CHANGELOG.md:1767` "Hook + MCP
  socket SO_PEERCRED + idle timeout") — `SO_PEERCRED` UID gate on
  the MCP socket. INV-8 pins it.
- **`docs/standards/roadmap-format.md`** — bullet schema returned
  by `roadmap_query`. Spec unchanged; the new transport returns
  the same JSON.

## 7. Memory + token-saving budget

**Memory:** zero new allocations beyond the 3 `std::function`
slots in `ClaudeIntegration` (~24 B each on x86-64). No buffers,
no caches, no threads.

**Token saving per Claude Code session in an Ants tab** (ROADMAP.md
sized at 8 947 lines / 482 KiB / ~123 K tokens; **397 status-emoji
bullets** today: 309 ✅ + 54 📋 + 31 💭 + 3 🚧, 2026-05-12):

| Workflow | Before | After | Saving |
|---|---|---|---|
| Session-with-roadmap-need: Claude wants project roadmap | `Read ROADMAP.md` (482 KiB → ~123 K tokens) | `roadmap_query` (~52 KiB JSON → ~13 K tokens, 397 bullets × ~133 B/bullet measured from 7 spot-checked rows) | **~110 K tokens** |
| Claude wants to see other tabs | `Bash --remote tab-list` (~30-100 tokens of glue + shared envelope) | `tab_list` direct (envelope only) | ~30-100 tokens (just the glue Claude doesn't write) |
| Claude wants tab N's last 50 lines | `Bash --remote get-text` (~30-100 tokens of glue + shared envelope) | `get_text` direct (envelope only) | ~30-100 tokens |

**Caveat on `roadmap_query` numbers.** Today's `cmdRoadmapQuery`
emits **all** status-emoji bullets including ✅ (309 of the 397
are already-shipped items most Claude queries don't need). A
session that only cares about active work (📋 + 🚧 = 57 bullets ≈
~7.7 KiB JSON ≈ ~1.9 K tokens) pays ~7× more than necessary today.
That's the highest-leverage open enhancement on this surface — see
§ 9 for the `status` filter follow-up that would cut typical-query
output from ~13 K to ~1.9 K tokens.

**`tab_list` / `get_text` numbers.** The headline saving here is
smaller than naively expected. Both `Bash` and MCP `tools/call`
carry comparable JSON-RPC envelope cost in Claude's transcript.
The real differential is the bash-glue Claude composes itself
(`ants-terminal --remote get-text --tab 3 --lines 50 | jq …` →
roughly 30-100 input tokens per call). The MCP tools' *real win*
is removing a category of errors (Claude mis-typing the bash) and
giving the tools a fixed schema Claude can introspect — not the
per-call token count.

The roadmap saving alone pays for the spec + impl in roughly two
sessions; the per-call savings are pure ongoing dividend.

## 8. Re-open conditions

- **MCP `tools/list` count drifts.** If a future change adds a 10th
  tool without updating INV-1, T1 catches it — refresh the
  invariant + test.
- **IPC verb contract changes.** If `cmdRoadmapQuery` / `cmdTabList`
  / `cmdGetText` change their response shape, T2/T3/T4 also change
  — they share the implementation, so the IPC-verb feature test
  flags it first. Update both in lockstep.
- **MCP stdio transport added.** If we later ship a standalone
  `ants-mcp-server` (not built under that name; shipped as `ants-mcpd`, ANTS-4932) binary that speaks stdio MCP (per
  ANTS-1162 sub-(4)), it should expose the *same* 9-tool surface.
  This spec then becomes the parity baseline.

## 9. Out of scope

- Standalone `ants-mcp-server` (not built under that name; shipped as `ants-mcpd`, ANTS-4932) binary (stdio transport). Different
  transport, different shape — covered by ANTS-1162 sub-(4).
- **Optional `status` filter on `roadmap_query`.** Highest-leverage
  open follow-up: an optional `arguments.status: "active"` / `"all"`
  / `"shipped"` parameter that gates the returned bullet set. Active-
  only (📋 + 🚧, 57 bullets today) cuts typical-query payload from
  ~13 K to ~1.9 K tokens — additional ~11 K token saving per
  query, on top of this spec's ~110 K. Requires extending
  `cmdRoadmapQuery` to accept the param (~10 LoC) — out of scope
  here because (a) it's an IPC-verb contract change that touches
  ANTS-1117's invariants, (b) we want to ship the wiring first and
  validate the surface before reshaping the verb. Follow-up ANTS
  ID at impl time of that work.
- **Schema enrichment of `cmdRoadmapQuery`.** Today's output omits
  per-bullet `source`, `layman`, and `summary` fields that exist on
  `BulletRecord` and would help Claude prioritise. Adding them
  roughly doubles JSON size (~26 K tokens at current bullet count),
  net-neutral with the `status` filter above but cumulative without
  it. Out of scope; same reasoning as the filter follow-up.
- **New MCP tools without a backing IPC verb** (e.g. a
  `roadmap_search` substring-search tool). Not blocked, just not
  in this commit.
- **Write verbs** (`roadmap-status`, `roadmap-allocate-id`, etc.) —
  this commit ships read-only tools; write-verbs follow in a
  separate ANTS ID once the read surface is validated.
- **Cross-machine MCP.** Unix-domain socket only; no TCP listener.

## 10. Verification log

- 2026-05-12 — first draft, pre-cold-eyes.
- 2026-05-12 — /cold-eyes pass 1 (--quick): 3 HIGH, 4 MEDIUM, 3 LOW
  surfaced; all verified, all fixed. HIGH: CMake guidance pointed
  at non-existent per-feature CMakeLists files (real pattern is
  `ants_add_gui_bundle(test_claude …)` in top-level
  CMakeLists.txt); 5-provider-vs-6-tool count discrepancy
  unexplained. MEDIUM: ROADMAP.md size understated (250 KiB → real
  490 KiB / ~120 K tokens, savings re-quoted as ~119 K); cache
  citation pointed at read site, not declaration; INV-9 phrasing
  ambiguous; INV-1 didn't pin set-membership vs array-order. LOW:
  ANTS-1151 / ANTS-1162 cross-refs implied per-spec files that
  don't exist (annotated as ROADMAP-only). Open question (1)
  about cross-tab `roadmap_query` resolved by adding active-tab-
  only clarification to § 2.b; open question (2) on INV-7
  verifiability resolved by adjusting the INV to lean on the
  shared `RemoteControl` instance + existing IPC verb feature
  test rather than instrument the cache directly.
- 2026-05-12 — /cold-eyes pass 2: 1 MEDIUM, 2 LOW surfaced; all
  verified, all fixed. MEDIUM: pass-1 fix mis-annotated ANTS-1151
  as ROADMAP-only — actually shipped (CHANGELOG.md:1767); corrected.
  LOW: § 2.e dispatcher edit didn't show the `params.arguments` →
  `(tab, lines)` extraction that INV-9 implies — added the
  snippet. LOW: `setGetTextProvider` inline lambda missed a
  one-line sentinel comment — added.
- 2026-05-12 — /cold-eyes pass 3: 2 MEDIUM, 1 LOW surfaced; all
  verified, all fixed. MEDIUM: § 2.b `tab_list` description
  invented a `focused` field that doesn't exist — corrected
  against `tabsAsJson` (real fields: index, title, cwd,
  shell_pid, claude_running, color). MEDIUM: § 2.e pass-2 snippet
  claimed `get_scrollback` already used `isDouble()` — it actually
  uses `.toInt(50)`; recast as "get_text adopts the IPC verb's
  predicate; get_scrollback's overload is fine for its case but
  loses the omitted-vs-zero distinction get_text needs". LOW: § 3
  total miscounted file kinds (2 test files + 1 CMake wire-in,
  not 3 test files).
- 2026-05-12 — /cold-eyes pass 4: clean pass (0 verified findings;
  3 INFO entries were just citation confirmations).
- 2026-05-12 — /cold-eyes pass 5 (sharpened angle on token-math
  accuracy + MCP protocol + missed wins): 2 CRITICAL, 3 HIGH,
  3 MEDIUM, 2 LOW surfaced; all verified, all fixed. CRITICAL:
  `roadmap_query` description listed fields (`source`, `layman`,
  `summary`) the IPC verb does not emit — corrected against
  `remotecontrol.cpp:553-562` (real fields: `id, status, headline,
  kind, lanes`). CRITICAL: spec claimed `roadmap_query` returns
  "~2 KiB / ~500 tokens" — actual is much larger; loop 5 estimated
  ~71 KiB / ~18 K tokens at 180 B/bullet [superseded by loop 6 to
  ~52 KiB / ~13 K tokens at 133 B/bullet — see the loop-6 entry
  below for current numbers].
  HIGH: headline saving, `tab_list`/`get_text` bash-glue framing,
  per-session realism. MEDIUM: status-filter / schema-enrichment
  follow-ups. LOW: KiB consistency, bullet-count anchored to grep.
- 2026-05-12 — /cold-eyes pass 6 (re-verification of loop 5 token
  math after spec edits): 2 CRITICAL, 1 HIGH, 1 MEDIUM, 3 LOW
  surfaced; all verified, all fixed. CRITICAL: bullet count
  drifted from 396 → 397 (53 → 54 📋, 56 → 57 active) because the
  spec landing prompted adding ANTS-1245 to ROADMAP — refreshed.
  CRITICAL: per-bullet JSON estimate of 180 B was high; reviewer
  spot-checked 7 random rows and measured 133 B average (range
  115-151 B) — full payload re-computed to ~52 KiB / ~13 K tokens;
  saving re-quoted as ~107 K (was ~102 K). HIGH: "empirically
  30-50 % of sessions" was estimation not telemetry — softened
  and explicitly cross-ref'd ANTS-1245 (the new token-tracking
  roadmap item) as the future telemetry source. MEDIUM: 6× ratio
  was off — corrected to 7×. LOW: schema-enrichment doubling
  cascade (~36 K → ~26 K); cache-cite range (537-541 → 537-540);
  ANTS-1162 line drift (5450 → 5514, also from ANTS-1245
  insertion).
- 2026-05-12 — /cold-eyes pass 7: 1 MEDIUM, 3 INFO surfaced;
  MEDIUM fixed (loop-5 log entry annotated as superseded by
  loop 6 so future readers don't mistake the obsolete numbers
  for current). 3 INFO were rounding-tolerance refresh
  opportunities — applied: ROADMAP.md grew to 8 947 lines /
  482 KiB / ~123 K tokens; saving cascaded to ~110 K (was ~107 K
  from rounded 120 K). Internal arithmetic re-verified consistent
  (123 K − 13 K = 110 K; 13 K / 1.9 K ≈ 7×; 1.9 K + 11 K ≈ 13 K).
  Reviewer recommendation: "clean pass, ship." Ship gate reached.
