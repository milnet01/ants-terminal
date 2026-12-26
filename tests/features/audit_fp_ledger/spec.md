# Fingerprint-keyed learned-FP ledger (ANTS-1708)

The line-grain `.audit_suppress` (keyed by `Finding::dedupKey`, which hashes
`file:line:checkId:title`) loses its suppression the moment code above a finding
shifts its line number. ANTS-1708 adds a parallel, **drift-resilient** ledger
keyed by a line-independent content fingerprint so a learned false positive
stays hidden across edits.

## Surface

- `ants::auditfp::computeFingerprint(file, checkId, message)` — 16-hex,
  line-independent. Strips a leading `<path>:<line>[:<col>]:` prefix from the
  message before hashing.
- `ants::auditfp::loadEntries(projectPath)` — reads
  `<root>/.audit_cache/learned-fp.jsonl` (JSONL).
- `ants::auditfp::Ledger` — the dismissals in force: `load(projectPath)`,
  `hides(file, checkId, message, context)`, `contextAt(file, line)`. The dialog
  and the runner both filter through it.
- `ants::auditfp::appendEntry(projectPath, entry)` — atomic-ish append, 0600,
  mkpath, dedup.
- `AuditEngine::applyLearnedFpSuppressions(findings, ledger)` — marks matching
  `Finding` objects `suppressed = true` (does not drop — surfaces in SARIF
  `suppressions[]`, mirroring `.audit_suppress`). Consumed by the GUI dialog,
  which produces `Finding` lists.
- The headless `audit_run` runner (`AuditRunner`) does not materialise `Finding`
  objects (v1 heuristic counter), so it asks the same `Ledger` directly: a learned FP recorded in the GUI is
  dropped from the runner's count + samples on every MCP/CI sweep (ANTS-1820).
  Cross-path matching holds for the line-based tools (cppcheck / clazy / mypy /
  shellcheck), whose check id is the tool name — equal to the GUI's
  `Finding::checkId`. JSON tools (semgrep / bandit / ruff / gitleaks / trivy)
  key on the tool's own `check_id`, a different namespace, so they don't
  cross-match (the same v1 limitation under which the runner does no other
  per-finding filtering).

## Invariants

- **INV-1** `computeFingerprint` is line-independent: two findings that differ
  only in their line number (in both the location prefix and nowhere else)
  produce the same fingerprint.
- **INV-2** `computeFingerprint` differs when `file`, `checkId`, or the
  descriptive (location-stripped) message differs.
- **INV-3** `appendEntry` then `loadEntries` round-trips an entry.
- **INV-4** `loadEntries` on a missing file returns empty; a malformed JSONL
  line is skipped without discarding valid neighbours.
- **INV-5** `appendEntry` dedups: a second append of the same fingerprint is a
  no-op that leaves exactly one data row on disk.
- **INV-6** `applyLearnedFpSuppressions` marks a finding the ledger hides
  as `suppressed`, leaves non-matching findings untouched, and records a
  "learned false positive" note in `aiReasoning` when it was empty.
- **INV-7** (ANTS-1820) The headless runner drops learned FPs: given a non-empty
  ledger, a line-based tool's matching finding is excluded from
  `afterFilterCount` and from `samples`, while `rawCount` keeps the tool's raw
  total. With an empty ledger nothing is suppressed. Cross-path matching holds
  because `computeFingerprint` strips the location prefix, so the GUI's
  full-line `Finding::message` and the runner's already-stripped message hash to
  the same value.
- **INV-8** (ANTS-5603) A later row for a fingerprint supersedes the earlier one
  in `loadEntries`, which keeps the first row's place. The file stays
  append-only, so the earlier reason survives on disk.
- **INV-9** (ANTS-6586) The GUI's `parseFindings` and the headless runner read
  a `file:line[:col]: message` line with one parser,
  `AuditEngine::parseLocatedLine`. A false positive learned in the GUI on a
  path containing a space, or on an indented line, suppresses the same
  finding in the runner.
- **INV-10** (ANTS-5410) A row with `"revoked":true` removes its fingerprint
  from `loadEntries`, and so from the GUI's and the runner's filter, until a
  later row records it again. One that matches no earlier row is ignored.
- **INV-11** (ANTS-7976) An entry may hold `contexts`, one per place dismissed.
  `Ledger::hides` is true when the entry has none, or when one of them is the
  finding's own. A dismissal at a new place joins the contexts held for its
  fingerprint. One with no contexts leaves them as they are. The stored reason
  stays unless `replaceReason` is set.
- **INV-12** (ANTS-7976) `Ledger::contextAt` hashes the line and one either
  side, each trimmed. A change to any of the three changes it; an edit
  elsewhere in the file, or a re-indent, does not. It is empty for a line that
  cannot be read, for three blank lines and for a file outside the project.

## Out of scope (v1)

The `audit_dismiss` MCP verb (record a verdict from a Claude Code session) is
deferred to a follow-up — see ANTS-1713. Recording in v1 is via the GUI
suppress action, which writes both `.audit_suppress` and this ledger. This
mirrors the sibling `falseposledger`'s read-only-v1 / shell-append posture.
