# MCP schema enums follow the writers' lists — ANTS-7426

## Contract

The `tools/list` enums that name a roadmap kind or a changelog category are
built from the lists the writers validate against, so a value added to one
list reaches the schema without a second edit.

| # | Statement | Test |
|---|-----------|------|
| 1 | `roadmap_log`'s `kind` enum holds exactly `RoadmapParse::canonicalKinds()`, sorted. | `McpSchemaCanonicalEnums.Inv1RoadmapLogKind` |
| 2 | `changelog_log`'s and `changelog_query`'s `category` enums are `ChangelogLog::canonicalCategories()`, in its order. | `McpSchemaCanonicalEnums.Inv2ChangelogCategory` |

## How it was shown red

Before the change, a value added to both lists left the schema enums behind,
and INV-1 and INV-2 failed. After it, the same added value passed both.

## Test

`test_mcp_schema_canonical_enums.cpp` sends `tools/list` through
`ClaudeIntegration::handleMcpLine` and reads the enums from the reply.
Bundle: `test_claude`.
