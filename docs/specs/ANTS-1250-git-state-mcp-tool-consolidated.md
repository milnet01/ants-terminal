# ANTS-1250 — `git_state` MCP tool (consolidated; status / log / diff)

**Status:** shipped in 0.7.87 (2026-05-13).
**Kind:** feature.
**Source:** user-2026-05-12 (token-reduction priority).
**Cold-eyes pass 2 decisions** (2026-05-12):
- **Collapsed three verbs into one tool** (`git_state(op, …)`) per
  user pick — saves ~120 permanent schema tokens vs three separate
  registrations, reduces dispatch/setter/test boilerplate ~70%.
- Hardened argv handling per security lane findings.
- Realigned latency budgets (index-cold vs index-warm) per perf lane.

**Siblings:** ANTS-1247, 1248, 1249, 1251, 1252.

## 1. Problem

Claude calls `git status`, `git log`, `git diff` dozens of times per
session for orientation. Bash output is human-formatted (column
alignment, color codes stripped client-side, trailing newlines).
Per-call samples on this repo (2026-05-12):

| Bash today | Bytes | ~Tokens |
|------------|------:|--------:|
| `git status --porcelain=v1 -b` | 177 | ~44 |
| `git log --oneline -n 10` | 661 | ~165 |
| `git diff --stat HEAD~5..HEAD` | 1 753 | ~438 |

A single `git_state(op, …)` MCP tool collapses framing across all
three and skips downstream parsing.

## 2. Surface — one tool, three ops

| Field | Type | Default | Notes |
|-------|------|---------|-------|
| `op`    | string | required | `"status"` / `"log"` / `"diff"`. |
| `n`     | int    | `10`     | Used by `op:"log"` only. Server-clamp to `[1, 100]`. `limit` is an alias; both together refuse `bad_op_combo`. |
| `path`  | string | `""`     | Used by `op:"log"` and `op:"diff"`. Canonical-startswith guard via shared `PathValidation::validatePath()` helper. |
| `range` | string | `""`     | Used by `op:"diff"` only. Required for diff. **Stricter regex below.** |
| `body`  | bool   | `false`  | Used by `op:"log"` only. When `true`, include full commit body (each body capped at 1 KiB per INV-3). |

### 2.1 Response — `op:"status"`

```jsonc
{
  "ok": true,
  "op": "status",
  "branch": "main",
  "upstream": "origin/main",
  "ahead": 2,
  "behind": 0,
  "files": [
    {"path":"src/foo.cpp", "index":"M", "worktree":" "},
    {"path":"docs/specs/ANTS-1247-status-filter-roadmap-query-mcp.md", "index":"A", "worktree":" "}
  ],
  "untracked": ["tests/features/scrollback_spinner_dedup/"]
}
```

### 2.2 Response — `op:"log"`

```jsonc
{
  "ok": true,
  "op": "log",
  "commits": [
    {"sha":"cb766ea", "subject":"ANTS-1246: Tasks chip…", "date":"2026-05-12"},
    ...
  ],
  "truncated": false
}
```

`truncated: true` iff a commit exists beyond `n` that we did not
return (i.e. the project has ≥ n+1 reachable commits matching the
path filter).

### 2.3 Response — `op:"diff"`

```jsonc
{
  "ok": true,
  "op": "diff",
  "range": "HEAD~5..HEAD",
  "files": [
    {"path":"src/claudetasklist.cpp", "added": 41, "removed": 6}
  ],
  "totals": {"added": 59, "removed": 10, "files": 2}
}
```

## 3. Implementation

- One helper `gitwrap.{h,cpp}` wrapping `QProcess::start("git",
  argv)` (shell-less argv list, never `bash -c`). Shared by all
  three ops + by ANTS-1251's `subsystem.recent_changes`.
- All three ops are a single public method `cmdGitState(const
  QJsonObject &req)` on `RemoteControl`. Internal dispatch on
  `op` field; one MCP tools/list entry; one tools/call dispatch
  case; one provider lambda; one setter.
- Output read whole — `GitWrap::run` waits with `waitForFinished`,
  then reads stdout once with `readAllStandardOutput`. Each op parses
  that buffer.
- **No libgit2 dep** — shelling to `git` is a ~30-line wrapper
  vs. ~500 lines of bindings.

## 4. Invariants

- **INV-1.** `cmdGitState` dispatches on `op` ∈ {"status", "log",
  "diff", "rename_sweep", "hooks"}; anything else →
  `{ok:false, code:"bad_mode"}` (ANTS-6771).
  `"hooks"`'s contract: `tests/features/git_hooks_report/spec.md`.
  `"rename_sweep"`'s, and log's `grep`/`stat` and diff's `paths`/added
  lines: `tests/features/git_state_filters/spec.md`; its vendored skip
  (ANTS-7160): `tests/features/git_state_vendored/spec.md`.
- **INV-2.** `op:"status"` parses `--porcelain=v1 -b` output; the
  `## branch...origin/branch [ahead N, behind M]` header line is
  parsed into `branch`/`upstream`/`ahead`/`behind`. A repository with linked
  worktrees adds `worktrees[]` (ANTS-1495):
  `tests/features/mcp_git_state/spec.md`.
- **INV-3.** `op:"log"`: `n` server-clamped to `[1, 100]`; when
  `body:true`, each per-commit body capped at 1 KiB (truncate with
  `…` suffix).
- **INV-4.** `op:"diff"`: `range` is regex-validated against the
  **stricter** pattern: `^[a-zA-Z0-9._/^~][a-zA-Z0-9._/^~\-]*(\.\.\.?[a-zA-Z0-9._/^~][a-zA-Z0-9._/^~\-]*)?$`.
  First char of each rev-component **excludes `-`** (closes the
  cold-eyes S1250-1 leading-`-` flag-injection). Failure →
  `{ok:false, code:"bad_range"}`.
- **INV-5.** **Argv-separator INV.** Every git invocation places
  `--` between options and user-derived positional arguments (range,
  path). Paths beginning with `-` are additionally prefixed with
  `./`. Per `docs/standards/coding.md` argv-injection rule.
- **INV-6.** Shell-less `QProcess::start("git", QStringList args)`
  (the StringList overload, not the single-string overload). Test
  asserts no `bash -c`, `/bin/sh`, `system(`, `popen(` in
  `gitwrap.cpp`.
- **INV-7.** Stderr capture capped at 4 KiB; populated only in the
  `ok:false` branch.
- **INV-8.** `path` (when non-empty) is canonical-startswith
  validated via shared `PathValidation::validatePath()` helper. Bytes < 0x20
  rejected with `code:"bad_path"`.
- **INV-9.** `git` not on PATH → `{ok:false, code:"git_missing"}`
  at call time (tools/list still exposes the tool).
- **INV-10.** Non-zero git exit → `{ok:false, code:"git_failed",
  stderr:"…"}` with stderr capped per INV-7.
- **INV-11.** Not a git repo → `{ok:false, code:"not_git_repo"}`
  (`not_a_repo` not built; follows the
  `not_<thing>` pattern, per cold-eyes M1/M2 error-code naming).
- **INV-12.** Wall-clock kill: `waitForFinished(kWallBudgetMs)` (5 s)
  times out, then `terminate()`; 200 ms grace then `kill()`. Two-tier kill mirrors
  ANTS-1248 INV-5.
- **INV-13.** Reachability gate inherits from UDS + MCP socket
  (per ANTS-1132); no new auth surface.

## 5. Memory & perf

- **Memory:** per-call O(output bytes). `git log --oneline` cap at
  100 commits × ~70 B + 1 KiB body × 100 = ~107 KiB worst-case
  with `body:true`. `git diff --stat` for long ranges is bounded
  by `git`'s own output, stream-parsed.
- **Per-call latency**:
  - Index-warm: ≤ 30 ms p50 (fork + parse).
  - Index-cold (first call after large checkout / rebase): ≤ 200 ms
    p95 (git index read; calibrated against 9k-line ROADMAP repo).
  - Hard kill at 5 s + 200 ms grace (INV-12).
- **No cache** — git state changes too fast for safe caching at
  this layer.

**MCP inputSchema (sketch, to verify the ~120 token claim):**

```jsonc
{
  "name": "git_state",
  "description": "Query git repo state (status / log / diff) as structured JSON. Replaces multiple Bash invocations.",
  "inputSchema": {
    "type": "object",
    "required": ["op"],
    "properties": {
      "op":    {"type": "string", "enum": ["status", "log", "diff"]},
      "n":     {"type": "integer", "minimum": 1, "maximum": 100, "default": 10, "description": "log only"},
      "path":  {"type": "string", "description": "log/diff: filter to this repo-relative path"},
      "range": {"type": "string", "description": "diff: e.g. HEAD~5..HEAD"},
      "body":  {"type": "boolean", "default": false, "description": "log: include commit body"}
    }
  }
}
```

Estimated rendered size: ~480 chars = ~120 tokens. ~1/3 of the
three-tool design's permanent cost (per §1).

Error codes follow `docs/standards/mcp-error-codes.md`: `bad_mode`,
`bad_range`, `bad_path` (input); `git_failed`, `git_missing` (tool);
`not_git_repo` (state).

## 6. Token math

| Operation | Bash today | MCP `git_state` | Saving |
|-----------|-----------:|----------------:|-------:|
| `op:"status"`  | ~44 | ~30 | ~14 |
| `op:"log"` (n=10) | ~165 | ~110 | ~55 |
| `op:"diff"` (5 commits) | ~438 | ~140 | ~300 |
| Permanent schema (one tool vs three) | n/a | ~120 (was ~360 across 3 tools) | ~240 / session start |

Estimated session saving on a typical orientation pass:
**~0.4-1.0 K tokens** per call. Compounds over a session.
Permanent-schema-cost win vs the previous 3-tool design is
~240 tokens/session, recouped after ~3-5 calls.

## 7. Files touched

| File | Change | Est. LoC |
|------|--------|---------:|
| `src/gitwrap.h` (new) | API decl | ~20 |
| `src/gitwrap.cpp` (new) | QProcess wrapper + 3 op parsers | ~140 |
| `src/remotecontrol.h` | 1 public method `cmdGitState` | 1 |
| `src/remotecontrol.cpp` | 1 dispatch body (op-switch) | ~30 |
| `src/claudeintegration.h` | 1 setter + 1 member | 2 |
| `src/claudeintegration.cpp` | 1 tools/list entry + 1 tools/call case + setter | ~25 |
| `src/mainwindow.cpp` | 1 provider lambda | ~7 |
| `tests/features/mcp_git_state/` (new) | spec + test (covers all 3 ops) | ~180 |
| `CMakeLists.txt` | wire `gitwrap.cpp` + test | ~3 |
| `ROADMAP.md` / `CHANGELOG.md` | ✅ + line | ~25 |
| **Total** | | **~433 LoC** (was ~576 in 3-tool design — ~25 % LoC saving from collapse) |

*Provider/setter/member triple here will be subsumed by ANTS-1253
(consolidation sweep noted in ANTS-1247 §2).*

## 8. Risks / mitigations

| Risk | Mitigation |
|------|-----------|
| Argv injection via `range` or `path` | Strict regex + `--` separator + `./` prefix for `-`-leading paths (INV-4/5). |
| Worktrees / submodules | V1: pass through git's native handling; document. |
| `git status` of a non-git dir | INV-11 — return `not_git_repo` cleanly. |
| Output > 4 MiB | stdout streamed line-by-line; stderr capped at 4 KiB (INV-7). |
| Slow git on huge ranges | 5 s + 200 ms kill (INV-12). |
| Per-commit body unbounded | 1 KiB per-body cap (INV-3). |

## 9. Out of scope (V1)

- **File-level diff body** — not just stat. Defer: token cost much
  higher; most callers want stat first to decide which files to
  read in full.
- **`git blame`** — separate verb shape; not orientation use-case.
- **`git stash list`** — niche; defer until requested.
- **Submodule recursion** — defer; v1 treats submodules as files.
- **`git show <sha>`** — defer; can be composed via `read_file` +
  `op:"log"`.

## 10. step → verify plan

1. `gitwrap.{h,cpp}` skeleton + regex range validator + `--`
   separator enforcement.
   → verify: unit test asserts known-bad ranges (`'-upload-pack'`,
   `'; rm -rf'`, `'--no-verify'`, ranges with byte < 0x20) all
   rejected. `bash -c` does not appear in `gitwrap.cpp`.
2. `cmdGitState(req)` dispatch on `op` + INV anchors.
   → verify: `grep -c ANTS-1250-INV src/remotecontrol.cpp
   src/gitwrap.cpp` = 13 (sum across both files).
3. MCP wiring (1 tools/list entry + 1 tools/call case).
   → verify: `tools/list` response contains exactly one `git_state`
   entry; dispatch case extracts `op` first and rejects unknown ops.
4. Feature test pre-fix red (test asserts `op:"status"` returns
   parsed branch); post-fix green.
5. Build + ctest green.
6. ROADMAP / CHANGELOG entries land.
