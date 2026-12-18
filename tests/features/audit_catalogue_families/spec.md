# Audit catalogue families (ANTS-7413)

The audit dialog's check catalogue reads as one function per family, and
each hand-built check names its trailing values.

**INV-1 — one function per family.** `AuditDialog::populateChecks` only
calls the family functions, in the order the dialog lists the checks; it
registers no check itself.

**INV-2 — every hand-built check labels its flags.** Each
`m_checks.append({...})` in the catalogue names its auto-select, available and toggle values
as `/*autoSelect=*/`, `/*available=*/` and `/*toggle=*/`.

**INV-3 — the path filter is named for what it drops.**
`isGeneratedOrAuditArtifact` drops generated source, build folders, and the
audit's own reports, cache and fixtures. Its fixture test is one
`/audit_fixtures/` segment.

Behaviour is unchanged: the catalogue registers the same checks in the same
order, which `audit_per_tool_timeout` and the audit feature tests lock.
