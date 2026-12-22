// Feature-conformance test for ANTS-1319 — cold_eyes_* MCP wiring.
// See tests/features/mcp_cold_eyes/spec.md.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include "remotecontrol.h"
#include "rootprovider.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>

#include <string>

// The rcdetail helper REG-5 drives. remotecontrol_internal.h is for the
// remotecontrol sources only (RcTuSplit INV-5); the linker checks the
// signature.
namespace rcdetail {
QString sanitiseEcho(const QString &raw, int cap);
}  // namespace rcdetail

#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif
#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif
#ifndef SRC_REMOTECONTROL_H_PATH
#error "SRC_REMOTECONTROL_H_PATH compile definition required"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif

namespace {


// Region end for the `// ANTS-1319` cold-eyes registration block: the
// `tools.append(t);` closing cold_eyes_brief, the block's last descriptor.
// ANTS-4919 — the block now sits in a descriptor piece, after the handler
// code that holds the old end marker, `// ANTS-1284 — hoist`.
size_t coldEyesBlockEnd(const std::string &ci, size_t start) {
    const size_t brief = ci.find("t[\"name\"] = \"cold_eyes_brief\"", start);
    return brief == std::string::npos ? brief : ci.find("tools.append(t);", brief);
}

}  // namespace

// REG-1
TEST(McpColdEyes, ToolNamesRegisteredWithAnchor) {
    const std::string ci = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(ci.empty());
    const auto pos = ci.find("// ANTS-1319");
    ASSERT_NE(pos, std::string::npos)
        << "// ANTS-1319 anchor missing from claudeintegration.cpp";
    const auto end = coldEyesBlockEnd(ci, pos);
    ASSERT_NE(end, std::string::npos);
    const std::string region = ci.substr(pos, end - pos);
    for (const std::string name : {"cold_eyes_partition",
                                   "cold_eyes_brief"}) {
        EXPECT_NE(region.find("t[\"name\"] = \"" + name + "\""),
                  std::string::npos)
            << name << " registration missing under ANTS-1319 anchor";
    }
}

// REG-2
TEST(McpColdEyes, SchemaRequiredArraysMatchInv10) {
    const std::string ci = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(ci.empty());
    const auto pos = ci.find("// ANTS-1319");
    ASSERT_NE(pos, std::string::npos);
    const auto end = coldEyesBlockEnd(ci, pos);
    ASSERT_NE(end, std::string::npos);
    const std::string region = ci.substr(pos, end - pos);

    // brief's setInputSchema call lists lane as required.
    EXPECT_TRUE(ants_test::mcpRequiresArg(region, "lane"))
        << "cold_eyes_brief should require lane";
    // partition: no `required` (scope is optional). Negative check —
    // look for the partition block specifically. Its block runs from
    // `t["name"] = "cold_eyes_partition"` to the next `tools.append(t);`.
    const auto pPart = region.find("t[\"name\"] = \"cold_eyes_partition\"");
    ASSERT_NE(pPart, std::string::npos);
    const auto pEnd  = region.find("tools.append(t);", pPart);
    ASSERT_NE(pEnd, std::string::npos);
    const std::string partRegion = region.substr(pPart, pEnd - pPart);
    EXPECT_EQ(partRegion.find("schema[\"required\"]"), std::string::npos)
        << "cold_eyes_partition unexpectedly sets a required array";
}

// REG-3
TEST(McpColdEyes, CmdColdEyesExtractsAllArgs) {
    const std::string rc = ants_test::slurpRemoteControl();
    ASSERT_FALSE(rc.empty());
    const std::string partition = ants_test::stripComments(
        ants_test::slurpFunctionBody(rc, "RemoteControl::cmdColdEyesPartition"));
    EXPECT_NE(partition.find("req.value(QStringLiteral(\"scope\")).toString()"),
              std::string::npos)
        << "scope arg not extracted in cmdColdEyesPartition";
    const std::string brief = ants_test::stripComments(
        ants_test::slurpFunctionBody(rc, "RemoteControl::cmdColdEyesBrief"));
    EXPECT_NE(brief.find("req.value(QStringLiteral(\"lane\")).toString()"),
              std::string::npos)
        << "lane arg not extracted in cmdColdEyesBrief";
}

// REG-4
TEST(McpColdEyes, BadScopeErrorCodePresent) {
    const std::string rc = ants_test::slurpRemoteControl();
    ASSERT_FALSE(rc.empty());
    EXPECT_NE(rc.find("\"bad_scope\""), std::string::npos)
        << "bad_scope error code not emitted on unknown scope arg";
}

// REG-5 — the shared echo scrub (ANTS-1319 INV-11), which every
// roadmap_query echo uses too (ANTS-6240): cut to the cap, 64 by default,
// and control characters become '?'.
TEST(McpColdEyes, EchoHygieneMatchesInv11) {
    const QString longText(100, QLatin1Char('a'));
    EXPECT_EQ(rcdetail::sanitiseEcho(longText, 64).size(), 64);
    EXPECT_EQ(rcdetail::sanitiseEcho(longText, 200).size(), 100);
    EXPECT_EQ(rcdetail::sanitiseEcho(QStringLiteral("a\x1b[31mb\nc"), 64),
              QStringLiteral("a?[31mb?c"));
}

// REG-6
TEST(McpColdEyes, CacheMembersDeclaredInHeader) {
    const std::string rh = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    ASSERT_FALSE(rh.empty());
    EXPECT_NE(rh.find("m_coldEyesCache"), std::string::npos)
        << "m_coldEyesCache member missing from remotecontrol.h";
    EXPECT_NE(rh.find("m_coldEyesCacheStampMs"), std::string::npos)
        << "m_coldEyesCacheStampMs member missing";
    EXPECT_NE(rh.find("kColdEyesCacheTtlMs"), std::string::npos)
        << "kColdEyesCacheTtlMs constant missing";
    EXPECT_NE(rh.find("ColdEyesEngine::PartitionResult"), std::string::npos)
        << "PartitionResult type-signature on cache member missing";
}

// REG-7
TEST(McpColdEyes, ProviderLambdasForwardArgs) {
    const std::string mw = ants_test::slurpMainWindow();
    ASSERT_FALSE(mw.empty());
    // ANTS-1782 — these are pure RC-delegate shims registered via the
    // rcDelegate(rc, &RemoteControl::cmd*) factory, which forwards `args`
    // wholesale. Assert the verb reference rather than the old inline
    // `cmd(args)` call shape.
    for (const std::string cmd : {"cmdColdEyesPartition",
                                  "cmdColdEyesBrief"}) {
        EXPECT_NE(mw.find(cmd), std::string::npos)
            << cmd << " not wired in mainwindow.cpp";
    }
    EXPECT_NE(mw.find("registerToolProvider(\"cold_eyes_partition\""),
              std::string::npos);
    EXPECT_NE(mw.find("registerToolProvider(\"cold_eyes_brief\""),
              std::string::npos);
}

// ANTS-1634 INV-1 + INV-2 — sparse_partition_hint mentions both
// escape hatches: ANTS-1508 (lane-agnostic cold_eyes_brief) and
// ANTS-1412 (`.cold-eyes/partition.json` override). The hint is the
// caller's first inroad when a default-scope partition comes back
// near-empty; surfacing both workarounds inline prevents the
// "give up and skip the verb" pattern observed in cross-session reports.
TEST(McpColdEyes, Ants1634SparsePartitionHintMentionsBriefAndOverride) {
    const std::string rc = ants_test::slurpRemoteControl();
    ASSERT_FALSE(rc.empty());
    // ANTS-3567 added a second sparse_partition_hint in cmdIndieReviewPartition
    // (earlier in the file), so scope the lookup to cmdColdEyesPartition's body
    // rather than the global first occurrence.
    const std::string fn =
        ants_test::slurpFunctionBody(rc, "RemoteControl::cmdColdEyesPartition");
    ASSERT_FALSE(fn.empty())
        << "cmdColdEyesPartition body not found in remotecontrol.cpp";
    // ANTS-3681 — the hint literal alone: from the field name to the
    // `.arg(` that closes it, so next_step_hint (which also names
    // cold_eyes_brief and ANTS-1508) cannot satisfy these rows.
    const std::string window =
        ants_test::regionBetween(fn, "sparse_partition_hint", ".arg(");
    ASSERT_FALSE(window.empty())
        << "sparse_partition_hint emission missing from remotecontrol.cpp";
    EXPECT_NE(window.find("cold_eyes_brief"), std::string::npos)
        << "INV-1: hint should point at cold_eyes_brief";
    EXPECT_NE(window.find("ANTS-1508"), std::string::npos)
        << "INV-1: hint should cite ANTS-1508";
    EXPECT_NE(window.find(".cold-eyes/partition.json"), std::string::npos)
        << "INV-2: hint should point at the override file";
    EXPECT_NE(window.find("ANTS-1412"), std::string::npos)
        << "INV-2: hint should cite ANTS-1412";
}


// ANTS-1634(b) INV-11 — claudeintegration.cpp's cold_eyes_brief
// registration block declares the `prior_loop_fixes` array prop with
// `{title, summary}` item objects. Schema-shape source-grep so a
// future rename / signature drift is caught at test time, before any
// orchestrator that depends on the field hits an `unknown_arg`-shape
// refusal.
TEST(McpColdEyes, Ants1634PriorLoopFixesSchemaDeclared) {
    const std::string ci = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(ci.empty());
    // Scope to the cold_eyes_brief block: starts at the name literal,
    // ends at the next `tools.append(t);`.
    const auto pos = ci.find("t[\"name\"] = \"cold_eyes_brief\"");
    ASSERT_NE(pos, std::string::npos);
    const auto end = ci.find("tools.append(t);", pos);
    ASSERT_NE(end, std::string::npos);
    const std::string region = ci.substr(pos, end - pos);

    EXPECT_NE(region.find("props[\"prior_loop_fixes\"]"), std::string::npos)
        << "INV-11: prior_loop_fixes prop not added to cold_eyes_brief schema";
    EXPECT_NE(region.find("priorFixesItemProps[\"title\"]"),
              std::string::npos)
        << "INV-11: item schema missing `title` property";
    EXPECT_NE(region.find("priorFixesItemProps[\"summary\"]"),
              std::string::npos)
        << "INV-11: item schema missing `summary` property";
}

// ANTS-1634(b) INV-12 — cmdColdEyesBrief extracts the
// `prior_loop_fixes` array from the request and forwards it to
// ColdEyesEngine::assembleBriefManifest as a third arg. Source-grep
// only — the wiring's behavioural correctness is covered by the
// engine tests under `cold_eyes_engine`.
TEST(McpColdEyes, Ants1634PriorLoopFixesExtractedInHandler) {
    const std::string rc = ants_test::slurpRemoteControl();
    ASSERT_FALSE(rc.empty());
    const auto pos = rc.find(
        "QJsonDocument RemoteControl::cmdColdEyesBrief");
    ASSERT_NE(pos, std::string::npos);
    const auto end = rc.find("\n}\n", pos);
    ASSERT_NE(end, std::string::npos);
    const std::string body = rc.substr(pos, end - pos);

    EXPECT_NE(body.find("\"prior_loop_fixes\""), std::string::npos)
        << "INV-12: cmdColdEyesBrief must read the prior_loop_fixes field";
    EXPECT_NE(body.find("ColdEyesEngine::PriorLoopFix"), std::string::npos)
        << "INV-12: handler must construct engine PriorLoopFix records";
    // Whitespace-tolerant: assert the engine call and the priorFixes
    // identifier both appear in the handler body. A formatter that
    // breaks the call across more lines must still pass this gate.
    EXPECT_NE(body.find("assembleBriefManifest"), std::string::npos)
        << "INV-12: handler must call assembleBriefManifest";
    EXPECT_NE(body.find("priorFixes"), std::string::npos)
        << "INV-12: handler must forward priorFixes";
}

// REG-8 (ANTS-6639) — doc_paths passed for a lane the partition already
// names are ignored, and the reply says so.
TEST(McpColdEyes, Ants6639DocPathsIgnoredOnAKnownLane) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const auto write = [&](const QString &rel, const QByteArray &body) {
        const QString p = QDir(tmp.path()).filePath(rel);
        QDir().mkpath(QFileInfo(p).absolutePath());
        QFile f(p);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(body);
    };
    write(QStringLiteral("docs/a.md"), "# A\n\nText.\n");
    write(QStringLiteral("docs/b.md"), "# B\n\nText.\n");
    write(QStringLiteral(".cold-eyes/partition.json"),
          R"({"version":1,"lanes":[{"name":"L","summary":"s",)"
          R"("doc_paths":["docs/a.md"]}]})");

    ants::ServerCwdRootProvider roots;
    RemoteControl rc(nullptr, nullptr, &roots);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("lane")]       = QStringLiteral("L");
    QJsonObject out = rc.cmdColdEyesBrief(req).object();
    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(out).toJson().toStdString();
    EXPECT_FALSE(out.contains(QStringLiteral("doc_paths_ignored")));

    req[QStringLiteral("doc_paths")] = QJsonArray{QStringLiteral("docs/b.md")};
    out = rc.cmdColdEyesBrief(req).object();
    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(out).toJson().toStdString();
    EXPECT_TRUE(out.contains(QStringLiteral("doc_paths_ignored")))
        << QJsonDocument(out).toJson().toStdString();
    EXPECT_EQ(out.value(QStringLiteral("doc_paths")).toArray(),
              QJsonArray{QStringLiteral("docs/a.md")})
        << "the lane keeps its own docs";
}

// REG-9 (ANTS-6991) — an ad-hoc lane's name and a rejected doc_paths entry
// echo back scrubbed of control characters, as the not_found echo does.
TEST(McpColdEyes, Ants6991AdHocLaneEchoesAreScrubbed) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString docPath =
        QDir(tmp.path()).filePath(QStringLiteral("docs/a.md"));
    QDir().mkpath(QFileInfo(docPath).absolutePath());
    QFile f(docPath);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("# A\n\nText.\n");
    f.close();

    ants::ServerCwdRootProvider roots;
    RemoteControl rc(nullptr, nullptr, &roots);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("lane")]       = QStringLiteral("ad\x1b[31mhoc");
    req[QStringLiteral("doc_paths")]  = QJsonArray{
        QStringLiteral("docs/a.md"), QStringLiteral("docs/no\x07pe.md")};
    const QJsonObject out = rc.cmdColdEyesBrief(req).object();
    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(out).toJson().toStdString();
    EXPECT_EQ(out.value(QStringLiteral("lane")).toString(),
              QStringLiteral("ad?[31mhoc"));
    EXPECT_FALSE(out.value(QStringLiteral("brief")).toString()
                     .contains(QChar(0x1b)))
        << "the brief's heading names the lane";
    const QJsonArray rejected =
        out.value(QStringLiteral("doc_paths_rejected")).toArray();
    ASSERT_EQ(rejected.size(), 1)
        << QJsonDocument(out).toJson().toStdString();
    EXPECT_EQ(
        rejected.at(0).toObject().value(QStringLiteral("path")).toString(),
        QStringLiteral("docs/no?pe.md"));
}

// ANTS-7277 — scope echoes the scope that ran: parseScope trims and
// lower-cases, so " DOCS_ONLY " runs docs_only and says so.
TEST(McpColdEyes, Ants7277ScopeEchoIsTheParsedScope) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants::ServerCwdRootProvider roots;
    RemoteControl rc(nullptr, nullptr, &roots);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("scope")]      = QStringLiteral(" DOCS_ONLY ");
    const QJsonObject out = rc.cmdColdEyesPartition(req).object();
    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(out).toJson().toStdString();
    EXPECT_EQ(out.value(QStringLiteral("scope")).toString(), QStringLiteral("docs_only"));
}
