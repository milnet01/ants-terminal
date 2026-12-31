# ANTS-1252 — token-saving hook pack

**Status:** shipped in 0.7.87.
**Kind:** feature.
**Source:** user-2026-05-12 (token-reduction priority; user note:
"another CC session said hooks are free").
**Cold-eyes pass 2 hardening:**
- Settings-mutation install path: `lstat` symlink check + validate
  tmpfile **before** rename (S1252-1, S1252-5).
- `sessionId` regex-validated before any filesystem interpolation
  (S1252-2).
- Drift-check refuses to write outside a sane project root
  (S1252-3).
- bash-veto payload parse is `jq -r` only, never raw-regex
  (S1252-4).
- Per-project hook gate (X-cross-spec finding: hooks installed
  user-globally must detect "is this an ants repo?" and exit silent
  otherwise — S1252-7).
- INV-6 rewritten to sentinel-key uninstall (M6: marker comments
  don't survive `jq`).
- Token-math reframed: ~110 K/week claim double-counted ANTS-1247;
  reduced to a calibrated range with explicit dependency notes
  (Token-C1).

**Siblings:** ANTS-1247, 1248, 1249, 1250, 1251.

## 0. "Are hooks free?" — calibrated answer

Mostly yes, with a clear boundary. Per the Claude Code hooks docs
(fetched 2026-05-12 from `docs.claude.com/en/docs/claude-code/hooks`):

| Event | Stdout cost | Mechanism |
|-------|------------:|-----------|
| **UserPromptSubmit** | text size in tokens | Prepended to user prompt before model sees it. |
| **PreToolUse** (`decision: "approve"` / no decision) | 0 | Tool runs as if no hook. |
| **PreToolUse** (`decision: "block"` + `reason`) | reason size, once | Reason injected back to model; counts once per block. |
| **PostToolUse** | text size, once per tool run | Appended to tool result. |
| **Stop** | 0 (output ignored) | Side-effect-only event. |
| **PreCompact** | 0 (output ignored) | Same. |
| **SessionStart** | text size, once per session | Prepended like UserPromptSubmit. |

So *truly free*: Stop, PreCompact, and any PreToolUse/UserPromptSubmit
that exits silently. *Cheap-per-fire*: PreToolUse block reasons,
PostToolUse augmentations. *Per-session*: SessionStart and
UserPromptSubmit injections.

## 1. The pack

| # | Event | Script | Cost class |
|---|-------|--------|-----------|
| 1 | **SessionStart** | `ants-session-preamble.sh` | per-session injection |
| 2 | **PreToolUse** (Bash) | `ants-bash-veto.sh` | per-veto |
| 3 | **PreToolUse** (Read) | `ants-read-roadmap-veto.sh` | per-veto |
| 4 | **Stop** | none: the drift check is removed (§ 1.4) | — |
| 5 | **PreCompact** | none: the snapshot is removed (§ 1.5) | — |
| 6 | **SessionStart**, **UserPromptSubmit**, **PostToolUse** | `ants-inbox-notice.sh` (ANTS-5553, ANTS-5619) | a notice while session_message mail is unread; on PostToolUse only when new mail arrived |
| 7 | **SessionStart** | `ants-know-how-notice.sh` (ANTS-6310) | one `[ants:know-how]` line, only while the know-how store file exists |
| 8 | **PreToolUse** (Bash, Read, Grep) | `ants-env-guard.sh` (ANTS-7224) | per-refusal |
| 9 | **UserPromptSubmit** | `ants-turn-snapshot.sh` (ANTS-5171) | none: it prints nothing |

Scripts live in `hooks/` at repo root. Install via
`tools/install-hooks.sh`.

**Per-project gate (INV-9 names the exceptions).** Every other hook ascends
from `$PWD` looking for a `.ants-project` marker file (committed to
repo root), bailing at the user's home directory. **No `git
rev-parse` fork** — a sentinel-only ascent is one `stat` per
ancestor (typically 1-3) at < 1 ms total, vs `git rev-parse`'s
~5-15 ms cold fork. INV-9 codifies this and lists belt-and-braces
rejected roots (`/`, `/home`, `/root`, `/tmp`, `$HOME`) the marker
must NOT be at. Hooks installed user-globally only fire when an
`.ants-project` marker is reachable from the cwd — non-ants sessions
pay a sub-millisecond stat, never tokens.

**Threat model on the marker** (loop-3 S1252-9 / S1252-10): the
`.ants-project` file is a **UX gate, not a security boundary**.
Same-UID write is already game-over for any shell hook on the
system; the marker commits the policy "hooks run only where I've
opted in" but does NOT defend against a malicious clone that ships
its own marker — that's the user's job to review in `git diff`
after clone. The marker is committed (visible in `git status`) so
review is straightforward.

### 1.1 `ants-session-preamble.sh` — SessionStart

Emits a compact orientation block once per session:

```
[ants:project] branch=main ahead=2 behind=0 last="ANTS-1246: …"
[ants:next-up] ANTS-1247 (status filter); ANTS-1248 (workspace_search)
```

The commit subject comes from the repository, so it is printed as one JSON
string: a quote inside cannot end it early (ANTS-7899).

Cap: **≤ 500 bytes total stdout** (INV-3).

### 1.2 `ants-bash-veto.sh` — PreToolUse(Bash)

- Reads the proposed command via `jq -r '.tool_input.command // empty'`
  from stdin (INV-7: never regex on raw JSON).
- Decoded value pattern-matched against:
  - `grep -r`/`rg`/project `find` → **soft-warn** toward `workspace_search`
    (ANTS-2141 changed this from a hard block to a non-blocking nudge)
  - `git status`, `git log --oneline` → **tip** toward `git_state`
    (`op:"status"` / `op:"log"`); `git diff --stat` → tip toward
    `git_state op:"diff"`. The command runs (ANTS-7229 changed both from
    a block).
  - `cat ROADMAP.md | grep` → block, suggest `roadmap_query`
- Each of the four tips (raw source search, source read-dump, the `--stat`
  diff, status/log) shows **once per session**, then stays silent. Each has
  its own stamp (ANTS-2141 §2.3). The block is not limited.
- Block reason ≤ 200 bytes (INV-4).
- **Override: a `# ants-bypass` comment anywhere in the command** —
  the veto lets the command through untouched, before testing any
  pattern; bash reads the token as a comment. Compare
  with the earlier-considered `ANTS_BYPASS=1` env-var prefix
  (rejected in loop 3 — too easily exfiltrated as a reusable
  sentinel; if Claude memorises it the veto loses its function).
  Comment form keeps the bypass intentional, and no block-reason
  text the model sees names the token (INV-12).
- **Security framing (loop-3 S1252-8):** the bypass is a **UX
  affordance, not a security boundary**. Hooks do not defend against
  prompt injection that relays a bypassed bash command; the security
  boundary remains the UID gate + UDS perms (ANTS-1132). Stated
  explicitly so future readers don't assume otherwise.

### 1.3 `ants-read-roadmap-veto.sh` — PreToolUse(Read)

Read target ≡ project-root `ROADMAP.md` and file size > 50 KiB →
block with reason "use `mcp__ants__roadmap_query` (status=active
saves ~10× tokens)".

**No env-var override** — same loop-3 H1 concern as §1.2 (a stable
sentinel token can be memorised and leaked). The Read tool input
shape is just a `file_path`, so there's no in-band comment-form
analogue to `# ants-bypass`. **Escape path:** Read with `offset`
and `limit` (built into the Read tool) for a partial slice — the
veto only fires on full-file reads. Callers that genuinely need the
full ROADMAP (release-notes generation, etc.) can call
`roadmap_query` with `status: "all"` for the same content at
~12 K tokens (vs. ~123 K for the Read).

### 1.4 `ants-drift-check.sh` — removed

Removed (ANTS-7309). Its one output, the
`.ants-audit-pending` marker, had no reader. The version check it ran,
`packaging/check-version-drift.sh`, still runs from the CMakeLists-edit hook
(`packaging/hook-on-cmakelists-edit.sh`), the bump recipe's `post_check` and
CI. Both installers delete an installed copy and its settings entry:
`retired_scripts` in `tools/install-hooks.sh` and `kRetiredScripts` in
`src/claudesetup.cpp`. Tests: `HookPackInstall.RetiredHookIsRemoved`, and
`tests/features/hook_pack/test_hooks.sh`'s ANTS-7309 case.

### 1.5 `ants-precompact-snapshot.sh` — removed

Removed (ANTS-8009). Claude Code sessions make no TodoWrite call, so it wrote
no snapshot for the preamble to read back. Both installers delete an installed
copy and its settings entry, as for § 1.4. Tests:
`HookPackInstall.RetiredHookIsRemoved`, and
`tests/features/hook_pack/test_hooks.sh`'s ANTS-7309 case.

### 1.6 `ants-env-guard.sh` — PreToolUse(Bash, Read, Grep)

Refuses a call that would print a `.env` file into the conversation or put one
into git (ANTS-7224). `hooks/README.md` says what it covers and what it does
not. It splits a command with `_common.sh`'s `ants_command_segments`, as
`ants-bash-veto.sh` does. Tests: `tests/features/hook_pack/test_hooks.sh`'s
ANTS-7224 case.

## 2. Install path

`tools/install-hooks.sh`:

1. **lstat target** (`~/.claude/settings.json`). If it is a symlink (`[ -L "$target" ]` in the script),
   abort with a clear "settings.json is a symlink — resolve
   manually before installing" (INV-5 — closes S1252-1).
2. **Backup with `cp --no-dereference`** to
   `settings.json.ants-backup` (preserves symlink semantics; doesn't
   accidentally follow a malicious link target).
3. Read settings; splice in our config under sentinel key
   `"ants_hooks_pack_v1": true` plus one entry per hook script (each
   pointing at `~/.claude/hooks/ants-*.sh`). Marker fences via
   JSON-key sentinel — **not** `// BEGIN/END` comments, because
   `jq` strips JSON comments (M6 / INV-6).
4. Write to **tmpfile** (`mktemp "${target}.XXXXXX"` in same dir for
   atomic-rename guarantees).
5. **Validate the tmpfile BEFORE rename**: `jq -e 'type == "object"'
   "$tmp"` (non-zero on a parse failure or an empty file;
   ANTS-6488). The existing settings.json passes the same check before
   any merge runs. If validation
   fails, leave settings.json untouched and abort (INV-8 — closes
   S1252-5).
6. `rename(tmpfile, settings.json)` only after validation succeeds.
7. Copy `hooks/*.sh` to `~/.claude/hooks/`, but **skip if existing
   target is a symlink** or has identical contents.
8. Print summary of actions.

Idempotent: re-running detects sentinel key + unchanged scripts and
registrations, no-op writes (INV-1). A registration that differs from the
pack's is written again.

Uninstall (`--uninstall`): remove sentinel key + the named hook
entries; remove `~/.claude/hooks/ants-*.sh`. Marker fence via key
removal — not text-fence (key removal is robust to `jq`
re-serialisation).

## 3. Invariants

- **INV-1.** Every hook exits 0 on the no-op path. Test runs
  each with `printf '{}\n'` as stdin and asserts exit 0.
- **INV-2.** `sessionId` (inbox notice and tip stamps) validated
  against `^[a-zA-Z0-9_-]{1,64}$`, as one whole string (an id with a
  line break fails), before any filesystem
  interpolation. Failure → exit 0 silent. (Closes S1252-2.)
- **INV-3.** `ants-session-preamble.sh` stdout ≤ 500 bytes.
- **INV-4.** `ants-bash-veto.sh` block reason ≤ 200 bytes. *(ANTS-2141 split:
  this ≤ 200 B cap now governs only the git/roadmap BLOCK branches; the
  grep/find branch became a non-blocking soft-warn whose `additionalContext`
  is capped at ≤ 400 B by ANTS-2141 INV-1/INV-3.)*
- **INV-5.** Install script aborts if `settings.json` is a symlink
  (`lstat` check). (Closes S1252-1.)
- **INV-6.** Install / uninstall use sentinel-key fencing
  (`ants_hooks_pack_v1` JSON key), not text-fence comments. Marker
  surface is `jq`-stable.
- **INV-7.** Hooks parse payloads via `jq -r '<path>'` only, never
  regex on raw JSON. `ants-env-guard.sh` tests the raw payload once, only to
  leave before starting `jq`; no refusal rests on that test. Test fixture asserts the bash-veto script
  uses `jq` (source-grep). (Closes S1252-4.)
- **INV-8.** Install script checks that both the existing
  `settings.json` and the tmpfile hold a JSON object **before** any
  rename; failure leaves `settings.json` untouched (ANTS-6488).
  (Closes S1252-5.)
- **INV-9.** Per-project gate: every hook script but the ones below
  aborts (exit 0 silent) unless the sentinel ascent from `$PWD` (§ 1, no `git
  rev-parse` fork) finds a `.ants-project` marker file. The marker
  is never accepted at `/`, `/home`, `/root`, `/tmp` or `$HOME`:
  the ascent stops there. (Closes S1252-3
  and S1252-7.) **Exceptions.** `ants-inbox-notice.sh` (ANTS-5553)
  gates on registration in the roadmap store instead, because the
  mailbox serves every registered project. `ants-mcpd` refuses an
  unregistered cwd and the hook then prints nothing.
  `ants-know-how-notice.sh` (ANTS-6310) has no project gate, because
  the know-how store serves every project: it prints its one line only
  while the store file exists. `ants-env-guard.sh` (ANTS-7224) has none
  either, because any project can hold a `.env`. `ants-turn-snapshot.sh`
  (ANTS-5171) runs in every git repository, since a step can go wrong in any.
- **INV-10.** Withdrawn with the PreCompact snapshot hook (§ 1.5, ANTS-8009).
- **INV-11.** Withdrawn with the drift-check hook (§ 1.4, ANTS-7309).
- **INV-12.** Bash-veto block-reason text MUST NOT contain the
  literal bypass token. The override mechanism is documented in
  `hooks/README` only; reason text references it by description
  ("see hooks/README for override"). Closes loop-3 H1 leakable-
  bypass-token concern.

## 4. Memory & perf

- **Per-hook latency** (after dropping `git rev-parse` from the gate,
  loop-3 Perf-H1 fix):
  - SessionStart: ≤ 50 ms hot, ≤ 150 ms cold (bash + jq + git
    status for preamble content, not for the gate).
  - PreToolUse hooks: ≤ 20 ms p99 cold, ≤ 8 ms p50 hot. The gate
    is sentinel-only (1-3 `stat` calls); cold bash+jq spawn is
    ~5-15 ms.
- **Non-ants session overhead** (hooks installed user-globally fire
  but exit silently per INV-9): ~3-8 ms stat-ascent per PreToolUse
  fire (no fork). On a 50-Bash-call non-ants session: ~250 ms of
  cumulative gate overhead, 0 tokens. Acceptable given user-global
  install convenience.
- **Memory:** all under 5 MiB resident (bash + jq).

User-visible latency note: PreToolUse hooks **block Claude's tool
call** during their window. The 20 ms p99 budget is the worst
single-tool-call user-perceptible delay.

## 5. Token math — calibrated

### 5.0 Pack-wide permanent schema cost (loop 3 fix — Token-C1)

The full token-reduction pack (ANTS-1247..1252) registers 4 new MCP
tools on top of the existing 8. Approximate permanent per-session
schema cost (resent on every session start when Claude bootstraps
`tools/list`):

| Tool | Spec | Schema delta (tokens) |
|------|------|----------------------:|
| `roadmap_query` (status arg) | ANTS-1247 | +80-120 |
| `workspace_search`           | ANTS-1248 | ~150 |
| `file_outline`               | ANTS-1249 | ~120 |
| `git_state` (3 ops, 1 tool)  | ANTS-1250 | ~120 |
| `subsystem` (3 ops, 1 tool)  | ANTS-1251 | ~120 |
| **Pack total**               |           | **~590-630** |

(Without the 1250/1251 collapse this would have been ~860; the
collapse saves ~240 permanent tokens — see those specs' §6.)

**Break-even:** ~600 tokens permanent vs estimated 30-100 K/week
saving. Recouped after first useful call in any session.

`docs/standards/mcp-errors.md` (~600 tokens) is implementer-only —
never enters per-session model context.

### 5.1 Per-hook scenarios

Saving depends on whether ANTS-1247 has shipped:

#### 5.1.a. With ANTS-1247 shipped (target end-state)

| Hook | Token cost | Saving signal | Net |
|------|-----------:|--------------:|----:|
| SessionStart preamble | ~80 / session | ~600-800 (4-5 Bash calls avoided) | **+520-720 / session** |
| Bash veto (per fire) | ~30 | ~300-2 000 (avoided grep output) | **+270-1 970 / fire** |
| Read-ROADMAP veto | ~30 | ~13 000 redirect → `roadmap_query` returns ~12 200 first time; thereafter `status=active` returns ~1 750 | **+30 / fire** (the veto signal); the saving lives in 1247 already |

**Estimate** (5 sessions/week × 4-6 bash-vetos × 2 roadmap-vetos):
**~30-40 K tokens/week** — the Read-ROADMAP saving is owned by 1247,
not double-counted here.

#### 5.1.b. Standalone (1247 NOT yet shipped)

Read-ROADMAP veto's reason text is the same (~30), but the
alternative path (Read ROADMAP.md vs Bash-grep) burns ~30 K tokens
unredirected. Standalone saving on read-ROADMAP-veto: **~25 K /
fire**, but only one fire/session before model adapts. With 1248
+ 1252 only (no 1247): **~80-100 K / week**.

The pack's **actual headline saving** depends on which siblings
ship first. Recommended ship order: 1247 → 1248 → 1252 (so the
hook pack acts as the safety net once the canonical tools exist).

## 6. Files touched

| File | Change | Est. LoC |
|------|--------|---------:|
| `hooks/ants-session-preamble.sh` (new) | bash + jq + git | ~80 |
| `hooks/ants-bash-veto.sh` (new) | bash + jq + regex | ~55 |
| `hooks/ants-read-roadmap-veto.sh` (new) | bash + jq | ~35 |
| `hooks/ants-drift-check.sh` (new; removed, § 1.4) | bash + flock | ~50 |
| `hooks/ants-precompact-snapshot.sh` (new; removed, § 1.5) | bash + jq | ~50 |
| `hooks/_common.sh` (new) | Shared per-project gate + sessionId validator | ~40 |
| `tools/install-hooks.sh` (new) | bash + jq with all hardening | ~150 |
| `.ants-project` (new, repo root, empty) | Project-root marker file | 1 |
| `tests/features/hook_pack/` (new) | Shell-driven test harness (audit_self_test.sh pattern per L4) — no C++ QProcess wrapper | ~140 |
| `CMakeLists.txt` | wire test via `add_test` invoking the shell script | ~3 |
| `README.md` | Section under "Claude Code integration" | ~20 |
| `ROADMAP.md` / `CHANGELOG.md` | ✅ + line | ~25 |
| **Total** | | **~649 LoC** |

## 7. Risks / mitigations

| Risk | Mitigation |
|------|-----------|
| Hook breaks Claude (exit non-zero, hangs) | INV-1 (exit 0); 5 s `timeout` wrapper on every hook invocation. |
| Install script corrupts settings.json | Validate-before-rename (INV-8); lstat symlink check (INV-5); `cp --no-dereference` backup. |
| Cross-project pollution (hooks fire in non-ants sessions) | Per-project gate (INV-9): `.ants-project` marker + sane-toplevel check. |
| `sessionId` path-traversal | Regex `^[a-zA-Z0-9_-]{1,64}$` (INV-2). |
| jq missing on user host | All hooks degrade silently (exit 0 on `jq` failure) — INV-7's parse fails → script silently no-ops. |
| Bash-veto JSON-injection | `jq -r` only (INV-7); pattern-match against decoded value, never raw JSON. |
| Veto blocks legitimate Bash | A `# ants-bypass` comment anywhere in the command lets Claude opt out per command (§1.2). No block reason names the token — no token leakage (INV-12). |
| Veto blocks legitimate full Read of ROADMAP | Use `roadmap_query` with `status: "all"` (same content, ~12 K vs ~123 K) or Read with `offset`/`limit` for slices (§1.3). |

## 8. Out of scope (V1)

- **Hook editor UI** — defer to ANTS-1162's wizard. Per-spec wizards
  for hooks would duplicate effort.
- **Per-project hook scoping at install time** — V1 hooks are
  user-global with a project-root gate (INV-9). Scoping at install
  time would require an Ants-specific `.claude/` overlay; out of
  scope.
- **Non-bash hook implementations** (Python, Lua) — bash + jq is
  the minimum portable surface.
- **Telemetry** (counts of vetos fired) — useful but not first-cut;
  add when the pack matures.

## 9. step → verify plan

1. Write each hook script + `hooks/_common.sh`.
   → verify: `for f in hooks/ants-*.sh; do printf '{}\n' | bash "$f"
   >/dev/null 2>&1 && echo "$f: OK" || echo "$f: FAIL"; done` shows
   all OK (INV-1).
2. `tools/install-hooks.sh` with `--dry-run` flag → lists planned
   changes; real run → settings.json passes `jq empty`.
   → verify: re-run produces no diff (idempotent — INV-1, INV-6).
3. Symlink test: `ln -s /etc/shadow ~/.claude/settings.json &&
   bash tools/install-hooks.sh` → aborts with "is a symlink"
   message (INV-5). Restore real file after test.
4. Shell-driven feature test harness following `audit_self_test.sh`
   pattern: assert exit codes + stdout sizes for each hook + INV
   coverage.
   → verify: pre-fix red (test asserts the bash-veto uses jq);
   post-fix green.
5. README section + ROADMAP / CHANGELOG entries land.
6. Manual smoke: install, open Claude in this repo, see preamble in
   next session; open Claude in a non-ants repo, no preamble.
