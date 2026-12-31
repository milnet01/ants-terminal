// ANTS-4919 — the helpers more than one claudeintegration translation unit
// uses, in `namespace claudeintegrationdetail`. The rules are ANTS-3833
// § 2.3's, applied by docs/specs/ANTS-1677-large-file-decomposition.md § 2.4:
//
//  1. A definition stays in a .cpp. The test tree scrapes the claudeintegration
//     sources for helper text, and anything whose text leaves those files
//     disappears from every such assertion silently.
//  2. A constant is declared `extern const`, never bare `const`: a bare
//     namespace-scope const has internal linkage and links clean anyway.
//
// INV-11: included ONLY by the files listed in ANTS_CLAUDEINTEGRATION_SOURCES.

#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

#include <initializer_list>

namespace claudeintegrationdetail {

// The monotonic clock the rate limits, the read-cache TTL and the in-flight
// and audit-job reapers share (ANTS-5090). Defined beside s_rateLimitClock.
qint64 monotonicNowMs();

// tools/list schema-property helpers, shared by its descriptor pieces.
QJsonObject makeCallerCwdReadProp();
QString     callerCwdSuffix();
QJsonObject makeEtagMatchProp();
QJsonObject makeSymbolLangProp();
QJsonObject makeBodyCapProp();
QJsonObject makeFieldsProp();
QJsonObject makeCompactProp();
QJsonObject makeRawProp();
QJsonObject makeWalkCallerCwdProp();
QJsonObject makeWalkPathsProp(const QString &description);
QJsonObject makeWalkExcludeProp();
QJsonObject makeWalkIncludeProp(const QString &files);
QJsonObject makeDryRunProp();
QJsonObject makeEncodingProp();
QJsonObject makeOffloadProp();

// ANTS-6887 — closes a tools/list descriptor: `required` onto schema, schema
// onto tool as its inputSchema. decorateToolDescriptors adds the universal
// props, caller_cwd in required[] and additionalProperties:false afterwards.
void setInputSchema(QJsonObject &tool, QJsonObject schema,
                    std::initializer_list<const char *> required);

// tools/list descriptor pieces (ANTS-1677 § 2.2 kind B). Each appends one
// contiguous run of today's descriptor order; mcpToolsList calls them in
// this order. Trace and RequestSecret sit between Store and Reports, each
// called only when the process registered it (ClaudeIntegration::m_toolProviders).
void appendToolSchemasTerminal(QJsonArray &tools);     // get_scrollback .. last_selection
void appendToolSchemasCodeNav(QJsonArray &tools);      // find_sources .. apply_edits
void appendToolSchemasDocs(QJsonArray &tools);         // codebase_index .. last_audit_summary
void appendToolSchemasOrientation(QJsonArray &tools);  // session_orient .. caller_cwd_info
void appendToolSchemasStore(QJsonArray &tools);        // roadmap_log .. session_cost
void appendToolSchemasTrace(QJsonArray &tools);        // trace (ANTS-5734)
void appendToolSchemasRequestSecret(QJsonArray &tools);  // request_secret (ANTS-7223)
void appendToolSchemasProcesses(QJsonArray &tools);      // processes (ANTS-5172)
void appendToolSchemasReports(QJsonArray &tools);      // dependency_inventory .. session_memory

}  // namespace claudeintegrationdetail
