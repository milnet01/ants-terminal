# Audit run reads each JSON tool's own fields (ANTS-7414, ANTS-5857)

`audit_run` parses the JSON that ruff, bandit, semgrep, gitleaks and
shellcheck print. Each tool names a finding's fields its own way; the
runner reads them through one per-tool table.

**INV-1 — every field arrives.** For each of those tools, a finding in the
tool's own JSON shape keeps its file, line, rule, message and (where the
tool reports one) severity in the parsed sample. A numeric shellcheck code
becomes `SC<code>`.

**INV-2 — generic shapes still parse.** A field a tool's own name does not
hold falls back to the generic names (`filename`/`path`/`File`,
`message`/`Description`, `check_id`, `line_number`/`start.line`,
`severity`); trivy reaches the parser in that generic shape
(`AuditEngine::flattenTrivyResults`).

**INV-3 — gitleaks prints its report (ANTS-7983).** Its argv carries
`--report-path -`: with no report path, gitleaks logs `leaks found: N` and
prints no JSON, so no secret reached the reply.

The shapes were captured on 2026-12-18 by running each tool with the
runner's own flags (`toolArgv`) on a small project.
