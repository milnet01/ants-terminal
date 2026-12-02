# Ants Terminal Claude Code hook pack

The scripts here are installed user-globally into `~/.claude/settings.json` by
[`tools/install-hooks.sh`](../tools/install-hooks.sh) and gated per-project by an
`.ants-project` marker (so they fire only inside an Ants repo, costing a
sub-millisecond `stat` and zero tokens elsewhere).

Design contract: [`docs/specs/ANTS-1252-token-saving-hook-pack.md`](../docs/specs/ANTS-1252-token-saving-hook-pack.md)
(the pack) and [`docs/specs/ANTS-2141-soft-warn-grep-find-over.md`](../docs/specs/ANTS-2141-soft-warn-grep-find-over.md)
(the grep/find soft-warn). Conformance test:
[`tests/features/hook_pack/`](../tests/features/hook_pack/).

| Script | Event | What it does |
|---|---|---|
| `ants-session-preamble.sh` | SessionStart | One compact orientation block (≤ 500 B). |
| `ants-bash-veto.sh` | PreToolUse(Bash) | Soft-warn + block routing (below). |
| `ants-read-roadmap-veto.sh` | PreToolUse(Read) | Blocks a full Read of a large `ROADMAP.md` → `roadmap_query`. |
| `ants-drift-check.sh` | Stop | Side-effect-only drift check. |
| `ants-precompact-snapshot.sh` | PreCompact | Saves a resume snapshot. |
| `ants-know-how-notice.sh` | SessionStart | One line naming `know_how` once the machine-wide know-how store exists (ANTS-6310). Tests for the file and nothing else. Runs in every project; silent until some session has written. |
| `ants-inbox-notice.sh` | SessionStart, UserPromptSubmit, PostToolUse | A notice, shown to the user and to Claude, when the project has unread `session_message` mail (ANTS-5553); mid-session only when new mail arrives, checked at most every 30 s (ANTS-5619). Runs in every project the roadmap store knows, not only Ants repos; silent elsewhere. |
| `_common.sh` | — | Shared helpers (sourced, not executed). |

## `ants-bash-veto.sh` — two routing classes

**Soft-warn (ANTS-2141, non-blocking).** A *raw source search* — `grep -r`/`-R`,
`rg`/`ag`/`ack` (recursive by default), `git grep`, or a `find` under
`./`/`src`/`tests`/`include` with a `-name`/`-path` primary whose output is
piped into `xargs grep` (or `rg`/`ag`/`ack`) — gets a PreToolUse
`additionalContext` reminder to prefer the indexed MCP verbs
(`mcp__ants__workspace_search` / `find_definition` / `find_sources`). **The
command still runs** — nothing is blocked. It is **not** warned when:

- piped from another command (`cmake … | grep error`),
- a single-file / non-recursive grep (`grep foo file.txt`),
- over a non-source location (`/tmp`, `/var`, `build/`, `node_modules`, a
  `*.log` file, an absolute path outside the repo …),
- a destructive/exec `find` (`-delete`, `-exec`, …),
- a `find` that only lists names (`find src -name '*.py' | sort`),
- carrying `--help`/`--version`,
- or carrying the `# ants-bypass` override (below).

**Soft-warn (ANTS-2023, non-blocking).** A *source read-dump* — `cat`/`head`/
`tail`/`bat` of a **code file** (a path under `src`/`tests`/`include`, or one
ending `.cpp`/`.cc`/`.cxx`/`.c`/`.h`/`.hpp`/`.hh`/`.lua`) — gets a PreToolUse
reminder to prefer `mcp__ants__file_outline` (symbols/structure) or
`mcp__ants__read_region` (a line range) instead of streaming the whole file back.
**The command still runs.** It is **not** warned when piped (`cat x | grep` —
that's processing), redirected/heredoc (`> bar`, `<< EOF` — writing/feeding),
over a non-source location or `.log`, for markdown/config/text (`cat README.md` —
out of scope; `ROADMAP.md` has its own routing), or carrying `--help` /
`# ants-bypass`. It shares the same anti-nag throttle as the search nudge below
(at most one prefer-MCP reminder per window, search *or* read).

**Git tips** (ANTS-7229). `git status` / `git log --oneline` run, with a tip
toward `git_state` (`op:"status"` / `op:"log"`); `git diff --stat` runs, with
a tip toward `git_state op:"diff"`. The tip is a PreToolUse `additionalContext`
and is not throttled.

**Block (precise veto).** `cat ROADMAP.md | grep` → `roadmap_query`.
It emits a PreToolUse `hookSpecificOutput` with `permissionDecision:"deny"`
and a `permissionDecisionReason` of at most 200 B.

### The `# ants-bypass` override

Append `# ants-bypass` to any Bash command to suppress **all** veto/warn
behaviour for that one command:

```bash
grep -r foo src/ # ants-bypass
```

The marker works anywhere in the command, is tested before any pattern, and is
never echoed back to the model. It is a **UX affordance, not a security boundary** (a shell hook cannot
defend against prompt-injected commands; the security boundary is the UID gate +
UDS perms, ANTS-1132).

## Throttle + observability (ANTS-2141)

To avoid nagging (and spending the tokens the warn exists to save), the nudge is
emitted at most once per `ANTS_GREP_NUDGE_THROTTLE_SEC` (default 600) per Claude
process. Tuning env vars:

- `ANTS_GREP_NUDGE_THROTTLE_SEC` — window in seconds (default 600).
- `ANTS_GREP_NUDGE_KEY` — throttle key (default `$PPID`); a seam for a future
  session-id key.

Every eligible search or read — warned, throttle-suppressed or silenced by
`# ants-bypass` — is tallied to
`~/.cache/ants-terminal/grep-nudge/count.jsonl` (bounded to ≤ 500 lines). Each
row names the Claude process (`ppid`), so `token_usage`'s `raw_side` block shows
one session's raw searches beside its verb calls (ANTS-5776).
[`tools/grep-vs-index.sh`](../tools/grep-vs-index.sh) prints the whole tally.

A broken cache never silences the warn — the throttle **fails open** (emits).
