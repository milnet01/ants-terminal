# ANTS-1422 — `token_usage` `no_claude_integration` diagnostic

**Status:** shipped 0.7.92 (2026-05-20). The fix removed the failing path; the root cause was never found.
**Kind:** fix.

## Problem

2026-05-16 live repro on a fresh Ants Terminal (PID 3152, built
00:39, includes ANTS-1404 + 1400): `mcp_trace`,
`caller_cwd_info`, `roadmap_query` all returned proper data,
but every `token_usage` call returned:

```json
{
  "ok": false,
  "error": "no_claude_integration",
  "message": "token_usage: claude integration unavailable"
}
```

The error envelope comes from
`remotecontrol_terminal.cpp::cmdTokenUsage`'s null check on
`m_main->claudeIntegration()`. Static analysis says reaching
that branch is structurally impossible from the MCP-lambda
dispatch path:

1. `m_claudeIntegration` is assigned once at `mainwindow.cpp:3598`
   (`new ClaudeIntegration(this)`) and never re-nulled — no
   `delete`, no `= nullptr`, no `reset`.
2. The MCP server is started at line 3750 on `m_claudeIntegration`
   itself — must be non-null at that point.
3. The `token_usage` lambda is registered AFTER the server
   starts, on the same `m_claudeIntegration` instance.
4. When the lambda fires, it calls
   `m_remoteControl->cmdTokenUsage(args)`. Inside cmdTokenUsage,
   `m_main` is the same `MainWindow` the lambda's `this` captured.
   `m_main->m_claudeIntegration` is the same memory location as
   the singleton serving the call — tautologically non-null.

Yet the null check fires. Hypotheses (in order of suspicion):

1. **Build-cache layout drift.** A header change (virtual function
   added, member reordered) compiled into one TU but not another,
   leaving `m_main->m_claudeIntegration` reading a different
   offset than the singleton's actual field.
2. **Stale RemoteControl::m_main.** RemoteControl was constructed
   with one MainWindow pointer that subsequently went stale (no
   evidence of this in source, but defensive).
3. **Inline getter mis-resolved.** LTO / linker pathology where
   `MainWindow::claudeIntegration()` resolved to an old definition.

The current source can't discriminate between these — the bug
needs runtime introspection.

## Goal v1 (this ticket)

**Diagnostic, not fix.** Surface pointer values in the response
envelope so a re-repro on the rebuilt binary yields actionable
data without an out-of-band stderr capture:

```json
{
  "ok": false,
  "error": "no_claude_integration",
  "code": "no_claude_integration",
  "message": "token_usage: claude integration unavailable",
  "debug": {
    "m_main_ptr": "<hex>",
    "this_rc_ptr": "<hex>",
    "ci_via_getter_null": true
  }
}
```

Pointer values are in hex without `0x` prefix (matching
`QString::number(p, 16)` output). Bypasses the
ANTS-1294 wrap so the diagnostic JSON reads cleanly.

## Goal v2 (follow-up ticket)

Once the root cause is identified from v1's diagnostic, the v2
fix:

- If hypothesis 1 (build-cache drift): full rebuild + a CMake
  guard that invalidates dependent TUs on header churn.
- If hypothesis 2 (stale m_main): tighten RemoteControl's
  lifecycle binding to MainWindow.
- If hypothesis 3 (LTO / linker pathology): force the getter
  out-of-line OR add an explicit anchor TU.

v2 is out of scope here; this ticket just unblocks diagnosis.

## Pull 2 (2026-05-16): production bypass

After pull 1 shipped, a fresh repro on the rebuilt binary
returned:

```json
{
  "code": "no_claude_integration",
  "debug": {
    "ci_via_getter_null": true,
    "m_main_ptr":  "7fff09517fe0",
    "this_rc_ptr": "1e51b0b0"
  }
}
```

`m_main_ptr` is in the main-thread stack range (0x7fff...) —
matches the expected location of `MainWindow window(quakeMode)`
in `main.cpp:393`. `this_rc_ptr` is a heap address — matches
the `new RemoteControl(this, this)` at `mainwindow.cpp:1092`.
So both pointers are valid; the getter genuinely returns null.

The root cause is still under investigation (the static
analysis says this branch is unreachable). Rather than block
`token_usage` on the diagnosis, pull 2 ships the production
bypass:

- `cmdTokenUsage` accepts an optional
  `ClaudeIntegration *explicitCi` parameter.
- The MCP-side lambda in `mainwindow.cpp` captures `this` (as
  it already did) and passes `m_claudeIntegration` directly to
  `cmdTokenUsage`. The `m_main->claudeIntegration()` lookup is
  retained as a fallback path for non-lambda callers
  (CLI / tests / future IPC routes) and surfaces the
  diagnostic envelope if it fails.
- The lambda also passes `reinterpret_cast<quintptr>(this)`
  as `lambdaThisPtr` so the diagnostic envelope can compare
  it with `m_main_ptr`. If they differ, the bug is "two
  MainWindow instances"; if they match, the bug is in the
  inline getter resolution.

Pull 2 makes `token_usage` work in production without solving
the underlying mystery. Pull 3 (follow-on) lands the actual
root-cause fix once the diagnostic from this bypassed path
yields data.

## Invariants

- **INV-1.** When the `no_claude_integration` branch fires, the
  envelope carries a `debug` object with `m_main_ptr`,
  `this_rc_ptr`, and `ci_via_getter_null:true`.
- **INV-2.** When the `no_main` branch fires, the envelope
  carries a `debug` object with the same pointer fields
  (`m_main_ptr:"0x0"`) so the two failure modes are
  distinguishable.
- **INV-3.** The legacy `tuErr` helper (removed) is retired — both error
  branches use inline envelope construction. Anchor: the
  retirement comment block at the cmdTokenUsage definition.
- **INV-4.** Successful path is unchanged — no diagnostic
  pollution, no `debug` field.
- **INV-5.** The error `code` field matches `error` (both
  `"no_claude_integration"` or both `"no_main"`).

## Test

`tests/features/token_usage_no_ci_diagnostic/` — directory name
retained from pulls 1+2 for CMake target stability; contents
reflect the post-pull-3 contract.

1. **INV-1 (source-scrape).** `cmdTokenUsage` signature line
   takes a single mandatory `ClaudeIntegration *ci`. No default,
   no `lambdaThisPtr`, no `explicitCi` synonym.
2. **INV-2 (source-scrape).** Diagnostic envelopes retired —
   no `m_main_ptr`, `ci_via_getter_null`, or `env["debug"]`
   assignments inside the cmdTokenUsage body.
3. **INV-3 (source-scrape).** `m_main->claudeIntegration()`
   fallback retired. The `no_claude_integration` and `no_main`
   literals are also gone (no entry path can reach them).
4. **INV-4 (source-scrape).** Success path unchanged: no
   `debug` field assigned in the `env["ok"] = true` block;
   `env["calls"]` still present.
5. **INV-5 (source-scrape).** MCP lambda passes
   `m_claudeIntegration` directly; no `reinterpret_cast<quintptr>
   (this)` lambdaThisPtr forwarding.

Label `features;fast`. Source-scrape only — the contract is
the simplified signature; the integration path is exercised by
every other MCP test that goes through the lambda.

## Pull 3 (2026-05-16): production close-out

The bypass shipped in pull 2 (lambda passes `explicitCi`
directly, fallback retained) has been the canonical path for
every MCP `token_usage` call since landing. The fallback
through `m_main->claudeIntegration()` was never exercised in
practice — its diagnostic envelope never re-fired, no
hypothesis-discriminating data ever surfaced, and after
multi-day soak the original failure mode is unreproducible.

Pull 3 retires the unreached code:

1. **Signature simplifies.** `cmdTokenUsage(req, ci)` — `ci`
   mandatory, no `lambdaThisPtr`. Header comment block
   abbreviates pull-1/2 history.
2. **Fallback deleted.** The `if (!ci) { ... m_main->
   claudeIntegration() ... }` block in `cmdTokenUsage` is
   removed. The function now opens with the existing snapshot
   logic against `ci`.
3. **Diagnostic envelopes deleted.** Both `no_claude_integration`
   and `no_main` envelopes are gone. They cannot fire — `ci`
   is mandatory, supplied at the call site.
4. **Lambda simplifies.** `mainwindow.cpp`'s `token_usage`
   provider drops the `reinterpret_cast<quintptr>(this)`
   lambdaThisPtr argument.

Root-cause investigation parks here. The bug class (a non-virtual
inline getter returning null when the field was non-null)
remains unexplained from source alone; the pragmatic close is
to delete the path that observed it rather than indefinitely
maintain a diagnostic-only branch. If the same shape ever
appears on a different MCP tool, the new ANTS-1427 audit-trail
logging will surface it at the per-dispatch granularity that
pulls 1+2 lacked.

## Migration

Wire shape simplifies — error envelopes never fire because the
only error precondition (`ci == nullptr`) cannot occur at the
single call site. Existing successful-call shape is unchanged.

## RAM budget

Trivial. Removed two inline `QJsonObject` builders that were
never instantiated in practice.

## Build cost

Pull 3 net diff: ~50 LoC removed (fallback branch + two
diagnostic envelopes), ~10 LoC added (slimmed comment block,
ANTS-1427 cmd-enter log line). Headers shrink by one parameter.
