# Feature: a learned false positive is actually hidden

**Status:** shipped (ANTS-4444)

Marking a finding as a false positive writes a line-independent content
fingerprint to the learned-FP ledger, and
`AuditEngine::applyLearnedFpSuppressions` sets `suppressed` on any finding
matching one.

Every render and export path filtered on the dedup key instead,
which consults the suppressed-**key** set and never the fingerprint set. So
a learned false positive was still listed in the results pane, counted in
the summary, written to HTML and SARIF, offered to the ROADMAP fold, and —
because the engine leaves `aiVerdict` empty — re-sent to the AI on every
triage click.

Two places *did* honour the cached flag (auto-fix and the quality tracker),
so the two halves of the system disagreed about what was suppressed.

The fix keeps the deliberate **live-lookup** design that SARIF export
documents: a suppression added mid-session must take effect without
re-running the audit, which a flag cached at parse time cannot express. So
the fingerprint set is consulted live too, rather than the paths switching
to `f.suppressed`.

## Invariants

**INV-1 — `isSuppressed` consults the learned-FP ledger.**
Source-grep against `src/auditdialog.cpp`: `isSuppressed(const Finding &)`
must call `m_learnedFps.hides`.

**INV-2 — it delegates to the key lookup rather than duplicating it.**
Source-grep: its body must call `isKeySuppressed(f)`, so the legacy
16-character prefix match keeps working for learned findings too, and there
is one definition of "suppressed by key".

**INV-3 — every render and export filter asks `isSuppressed`.**
Source-grep: no `if (isKeySuppressed(`. Asking the key lookup alone is what
made the ledger invisible.

**INV-4 — the parse-time cache still primes from the key set.**
Source-grep: the parse path assigns `f.suppressed = isKeySuppressed(f)`.
It runs *before* `applyLearnedFpSuppressions`, which is
what sets the flag for learned findings; routing it through `isSuppressed`
would compute a fingerprint for nothing. This invariant exists
because a bulk edit of INV-3's spelling silently rewrites this line too.

**INV-5 — the empty ledger costs nothing.** `Ledger::hides`
returns before hashing when it holds no dismissal. The filters run per
finding on every render, and the fingerprint is a SHA-256.

**INV-6 — a `.audit_suppress` entry with a `context` lapses when the code
changes** (ANTS-7976). One without a `context` never does.
*Test:* `AuditStateFileCaps.SuppressionLapsesWhenItsCodeChanges`.

**INV-7 — a finding keeps the code the scan saw** (ANTS-7976). Source-grep:
the parse path sets `Finding::context` before it asks whether the finding is
suppressed. A dismissal clicked after a later edit then covers the code that
was reported.
