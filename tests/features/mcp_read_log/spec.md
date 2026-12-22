# Feature test: `read_log` MCP tool (ANTS-1855)

Test contract for the `read_log` MCP verb. Full design:
[`docs/specs/ANTS-1855-read-log-mcp-tool-filter.md`](../../../docs/specs/ANTS-1855-read-log-mcp-tool-filter.md).

The filtering logic lives in the pure `ReadLog::filter` helper
(`src/readlog.{h,cpp}`, Qt6::Core-only in `ants_core_lib`) so the
behavioural invariants are testable without `RemoteControl` /
`MainWindow`. The thin `cmdReadLog` wrapper + tools/list schema +
dispatch are locked by source-scrape.

## Invariants (mirror docs/specs/ANTS-1855-read-log-mcp-tool-filter.md)

- **W1 (INV-1/2/3)** — wiring: `cmdReadLog` declared in
  `remotecontrol.h`; the IPC dispatcher routes `read_log`/`read-log`;
  `callerCwdContractFor` returns `Required` for `read_log`; the handler
  calls `PathValidation::validatePath` (→ `bad_path`).
- **W2 (INV-11)** — `read_log` is in mcpprojection's compaction table
  (`mcpprojection.cpp`) and the tools/list schema registers `read_log`
  with `path`/`include`/`exclude`/`contains`/`since`/`tail`/`max_bytes`/
  `since_cursor`/`include_input_pty`/`fields` + `registerToolProvider("read_log", …Required…)`
  in `mcptoolregistry.cpp`.
- **B-INV-4** — `include`/`exclude` regex: a line is kept iff it matches
  `include` and not `exclude`; invalid regex → `bad_args`.
- **B-INV-5** — `contains:S` keeps only lines containing literal S.
- **B-INV-6** — `since:T` keeps lines whose `[..]` prefix is lexically
  `>= T`; no-prefix lines dropped when `since` set.
- **B-INV-7** — `tail:N` clamped (N>10000→10000, N<=0→no tail); returns
  the last N survivors; `matched` is the full pre-tail count.
- **B-INV-8** — byte cap drops the **oldest** survivors (newest kept),
  sets `truncated` + `lines_dropped`; over-ceiling sets
  `bytes_cap_clamped`.
- **B-INV-9** — envelope carries `matched` + `scanned`.
- **B-INV-10** — `since_cursor` reads only appended bytes + returns a
  fresh `cursor`; a rotated/garbage cursor soft-falls-back to
  `cursor_stale:true` + full re-read (never a refusal).
- **B-INV-11** — a line longer than `max_bytes` is never held whole: it is
  skipped, counted in `lines_oversize_skipped` with `truncated:true`, and the
  cursor passes it; one with no newline yet holds the cursor at its first byte.
  A line of exactly `max_bytes` is not oversized (ANTS-6632).
- **B-INV-12** — a line's cost against `max_bytes` counts its JSON
  escapes, not only its raw bytes (ANTS-5110).
- **B-INV-13** — a scan past its wall-clock budget stops between lines with
  `time_budget_exhausted:true`, and its `cursor` resumes the scan
  (ANTS-1855 INV-13). The budget is checked after every line, so lines an
  `include` regex is slow to reject cannot run on past it (ANTS-6632).
  Within one line, an `include` or `exclude` pattern runs under PCRE2's
  match limit (`(*LIMIT_MATCH=100000)`): a match that hits it counts as no
  match. A pattern longer than `kMaxPatternChars` refuses with `bad_args`
  (ANTS-6988).
  One oversized line is drained to its end first, so it can overrun the
  budget (ANTS-6632).
- **B-INV-14** — with `redactSecrets` on (the default), each returned line
  is `SecretRedact::scrub` of the raw line, and `redacted` sums the
  replacements. A kept line inside a private-key block, including one in a
  `since_cursor` slice that starts mid-block, returns as
  `[REDACTED:private_key]`. A skipped oversized line's markers still open
  and close blocks, a marker split across its pieces whatever its length
  (ANTS-7136). An armoured PGP key's `PRIVATE KEY BLOCK` markers count
  as key-block markers (ANTS-6632). A marker inside a markdown inline code
  span (an odd number of backticks before it on the line and one after it)
  is prose: it neither opens nor closes a block, nor settles a
  `since_cursor` slice (ANTS-7138). A line's last marker decides whether
  a block is open after it, on a short, an oversized or a slice-settling
  line: BEGIN..END..BEGIN leaves one open, END..BEGIN..END closed
  (ANTS-7146). Both hold on a skipped oversized line (ANTS-7147).
  Finding a line's first unquoted marker is one pass over
  the line, so a line of 30,000 quoted markers takes well under a second
  (ANTS-7153). An oversized line keeps at most three of its markers, so a
  32 MiB line packed with them raises peak memory by at most 16 MiB
  (ANTS-7152). The byte cap counts the scrubbed text.
  `cmdReadLog` sets the option from `claude.mcp_redact_secrets` on each
  call (ANTS-1855 INV-14, ANTS-5707).
- **B-INV-15** — on the debug log, lines of the `input` and `pty`
  categories (which can hold typed passwords) are left out and counted in
  `input_pty_omitted`; a line that only mentions "input" is kept, and
  `include_input_pty:true` returns them. Checked on `ReadLog::filter` and
  through `RemoteControl::cmdReadLog` with an isolated `XDG_DATA_HOME`
  (ANTS-6632), and on lines `DebugLog::write` itself wrote (ANTS-8022).
- **B-INV-16** — when the default debug log is not a regular file,
  `cmdReadLog` refuses `bad_path` with an error naming the log's path
  (ANTS-6642).
- **B-not_found** — an unopenable path → `{ok:false, code:"not_found"}`.

## Test plan

Behavioural invariants exercise `ReadLog::filter` against fixture logs
in a `QTemporaryDir`; B-INV-15 and B-INV-16 also call `cmdReadLog`. Wiring invariants source-scrape
`remotecontrol.h` and every RemoteControl source / `claudeintegration.cpp`
/ `mcpprojection.cpp` / the MainWindow sources plus
`mcptoolregistry.cpp`. Label `features;fast`. Verify the suite fails against
the stub helper + un-wired sources before implementing.
