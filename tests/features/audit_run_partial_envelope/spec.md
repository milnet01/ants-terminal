# ANTS-2032 — audit_run surfaces partiality + SARIF-before-reply

## Background

One RetroDB `audit_run` (ruff+bandit+semgrep+gitleaks, top_findings=60)
returned "empty reply from Ants MCP" + a terminal relaunch — filed LOW
and most likely a symptom of the crash, not an audit_run fault. The
bullet asks for two defensive guarantees regardless of root cause:
(1) write the SARIF artifact to `.audit_cache/` BEFORE serialising the
inline reply, so a too-big/failed reply still leaves an artifact for
`last_audit_summary`; (2) return a partial envelope with whatever tools
completed rather than all-or-nothing empty when one tool blows a budget.

Investigation found both already structurally true: `writeSarif` runs
inside `runAudit` before it returns, and the caller serialises the
envelope only after `runAudit` returns (guarantee 1); each tool runs
under a per-tool wall-clock cap that records `timed_out`/`crashed`
status without aborting the others, and `runAudit` returns whatever
completed (guarantee 2). The missing piece was that partiality was not
surfaced explicitly — a caller had to scan `by_tool[].status`.

ANTS-2032 adds a first-class `partial` flag + `incomplete_tools[]` list.

## Invariants

### INV-1 — incompleteToolNames lists non-ok tools, sorted

`AuditRunner::internal::incompleteToolNames(byTool)` returns the names
of tools whose `status != "ok"` (timed_out / crashed), ascending. A map
of all-ok tools yields an empty list.

### INV-2 — partial ⟺ a tool did not finish ok

A run with at least one timed_out/crashed tool is partial; an all-ok
run is not. (Derivation: `partial = !incompleteTools.isEmpty()`.)

### INV-3 — envelope serialises the partial surface

`AuditRunner::doneEnvelope` writes `partial` (always) and
`incomplete_tools` (when non-empty) onto the reply, and the
descriptor advertises them.

### INV-4 — SARIF is written before the reply is serialised

`writeSarif` is invoked inside `runAudit`, through `writeArtifacts`
(`runAudit` returns the struct the caller then serialises) — verified by
source order so the
"artifact-before-reply" guarantee can't silently regress.

### INV-5 — a failed SARIF write is reported (ANTS-6981)

When the cache write and the fallback write both fail, `runAudit` stays
`ok` with its findings, the reply omits `sarif_path`, and `sarif_error`
names both paths tried and why each failed. The test makes `.audit_cache`
a plain file and the XDG fallback directory read-only. It fails before the
fix: the reply had no `sarif_error`.

### INV-6 — a failed HTML write is reported (ANTS-6984)

When `formats` asks for HTML and its write fails, the reply omits
`html_path` and `html_error` names the path tried and why the write
failed (ANTS-7121). INV-5's run also asks for HTML, which then lands in the
same read-only fallback directory. It fails before the fix: the reply had no
`html_error`.

## Test plan

INV-1/INV-2 are behavioural over the pure helper (synthetic ToolResult
maps). INV-3 is behavioural over `AuditRunner::doneEnvelope`, with a
source check that the descriptor names the fields. INV-4 is source-anchored
against auditrunner.cpp (`writeArtifacts` holds the writeSarif call, and
`runAudit` calls it before its last `return r`).
