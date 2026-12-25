// ANTS-3585 — feature-conformance test for audit_run's incompleteness
// detail (incompleteToolsDetail helper), cppcheck per-file parse-failure
// surface (parseWithSuppression → parseFailureFiles + the byTool union),
// the raised time ceilings, and the two envelope surfaces.

#include "auditrunner.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <string>

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringList>

namespace {


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

AuditRunner::ToolResult tr(const QString &tool, const QString &status,
                           qint64 elapsedMs = 0) {
    AuditRunner::ToolResult t;
    t.tool      = tool;
    t.status    = status;
    t.elapsedMs = elapsedMs;
    return t;
}

}  // namespace

// INV-1 — incompleteToolsDetail: one {tool,status,elapsed_ms,truncated}
// object per non-ok tool, sorted by name; truncated for timed_out (INV-11
// covers output_too_large).
TEST(AuditRunIncompleteDetail, Inv1DetailShapeAndTruncatedFlag) {
    QHash<QString, AuditRunner::ToolResult> byTool;
    byTool["semgrep"]  = tr("semgrep", "timed_out", 60000);
    byTool["cppcheck"] = tr("cppcheck", "crashed", 512);
    byTool["ruff"]     = tr("ruff", "ok", 40);
    const QJsonArray d =
        AuditRunner::internal::incompleteToolsDetail(byTool);
    ASSERT_EQ(d.size(), 2);
    // sorted by tool name: cppcheck before semgrep; ruff (ok) excluded.
    const QJsonObject a = d.at(0).toObject();
    EXPECT_EQ(a.value("tool").toString(), QStringLiteral("cppcheck"));
    EXPECT_EQ(a.value("status").toString(), QStringLiteral("crashed"));
    EXPECT_EQ(a.value("elapsed_ms").toInt(), 512);
    EXPECT_FALSE(a.value("truncated").toBool());  // crashed ≠ truncated
    const QJsonObject b = d.at(1).toObject();
    EXPECT_EQ(b.value("tool").toString(), QStringLiteral("semgrep"));
    EXPECT_EQ(b.value("status").toString(), QStringLiteral("timed_out"));
    EXPECT_EQ(b.value("elapsed_ms").toInt(), 60000);
    EXPECT_TRUE(b.value("truncated").toBool());   // timed_out ⇒ truncated
}

// INV-11 (ANTS-5085) — a tool stopped at the output cap is truncated too.
TEST(AuditRunIncompleteDetail, Inv11OutputTooLargeIsTruncated) {
    QHash<QString, AuditRunner::ToolResult> byTool;
    byTool["semgrep"] = tr("semgrep", "output_too_large", 900);
    const QJsonArray d = AuditRunner::internal::incompleteToolsDetail(byTool);
    ASSERT_EQ(d.size(), 1);
    EXPECT_EQ(d.at(0).toObject().value("status").toString(),
              QStringLiteral("output_too_large"));
    EXPECT_TRUE(d.at(0).toObject().value("truncated").toBool());
}

// INV-1b — an all-ok map yields an empty detail array.
TEST(AuditRunIncompleteDetail, Inv1AllOkEmpty) {
    QHash<QString, AuditRunner::ToolResult> byTool;
    byTool["ruff"]   = tr("ruff", "ok");
    byTool["bandit"] = tr("bandit", "ok");
    EXPECT_TRUE(
        AuditRunner::internal::incompleteToolsDetail(byTool).isEmpty());
}

// INV-2 — cppcheck parse-failure extraction: a finding whose trailing [id]
// is a parse-failure id records its file; a normal [nullPointer] finding
// does not; the same file failing twice appears once.
TEST(AuditRunIncompleteDetail, Inv2CppcheckParseFailureFiles) {
    const QString raw = QStringLiteral(
        "src/r_vulkan.cpp:100:1: error: Code 'x' is invalid C++ code. "
        "[syntaxError]\n"
        "src/r_vulkan.cpp:250:3: error: Analysis failed. [internalError]\n"
        "src/good.cpp:12:5: error: Null pointer dereference. [nullPointer]\n");
    const AuditRunner::internal::ParsedCounts c =
        AuditRunner::internal::parseWithSuppression(
            QStringLiteral("cppcheck"), raw, 10, {});
    // r_vulkan.cpp (deduped across syntaxError + internalError) is the only
    // parse failure; good.cpp's nullPointer is a real finding, not a failure.
    ASSERT_EQ(c.parseFailureFiles.size(), 1);
    EXPECT_EQ(c.parseFailureFiles.at(0), QStringLiteral("src/r_vulkan.cpp"));
}

// INV-3 — parseFailureFiles(byTool) unions every tool's parseFailureFiles,
// deduped + sorted.
TEST(AuditRunIncompleteDetail, Inv3ByToolUnionSorted) {
    QHash<QString, AuditRunner::ToolResult> byTool;
    AuditRunner::ToolResult cc = tr("cppcheck", "ok");
    cc.parseFailureFiles = {QStringLiteral("src/b.cpp"),
                            QStringLiteral("src/a.cpp")};
    AuditRunner::ToolResult cz = tr("clazy", "ok");
    cz.parseFailureFiles = {QStringLiteral("src/a.cpp")};  // dup across tools
    byTool["cppcheck"] = cc;
    byTool["clazy"]    = cz;
    const QStringList u =
        AuditRunner::internal::parseFailureFiles(byTool);
    ASSERT_EQ(u.size(), 2);
    EXPECT_EQ(u.at(0), QStringLiteral("src/a.cpp"));  // sorted, deduped
    EXPECT_EQ(u.at(1), QStringLiteral("src/b.cpp"));
}

// INV-7 (ANTS-3706) — the reason is captured alongside the file: check-id
// plus the diagnostic text, and the FIRST diagnostic wins (later lines on the
// same TU are cascade noise). A bare path cannot tell a fixable missing
// include path from a frontend limitation; this can.
TEST(AuditRunIncompleteDetail, Inv7ParseFailureReasonCaptured) {
    const QString raw = QStringLiteral(
        "src/r_vulkan.cpp:100:1: error: There is an unknown macro here "
        "somewhere. Configuration is required. If VK_KHR is a macro then "
        "please configure it. [unknownMacro]\n"
        "src/r_vulkan.cpp:12:10: error: Include file: \"SDL.h\" not found. "
        "[preprocessorErrorDirective]\n"
        "src/r_vulkan.cpp:250:3: error: Analysis failed. [internalError]\n");
    const AuditRunner::internal::ParsedCounts c =
        AuditRunner::internal::parseWithSuppression(
            QStringLiteral("cppcheck"), raw, 10, {});
    ASSERT_EQ(c.parseFailureFiles.size(), 1);
    const QString reason =
        c.parseFailureReasons.value(QStringLiteral("src/r_vulkan.cpp"));
    // [unknownMacro] is not a parse-failure id, so the FIRST recorded reason
    // is the preprocessor one — and it names the missing header, which is the
    // whole point of the field.
    EXPECT_TRUE(reason.startsWith(QStringLiteral("preprocessorErrorDirective: ")))
        << "reason was: " << reason.toStdString();
    EXPECT_TRUE(reason.contains(QStringLiteral("SDL.h")))
        << "reason was: " << reason.toStdString();

    // A long diagnostic is cut to at most 200 characters.
    const AuditRunner::internal::ParsedCounts l =
        AuditRunner::internal::parseWithSuppression(
            QStringLiteral("cppcheck"),
            QStringLiteral("src/l.cpp:1:1: error: %1 [syntaxError]\n")
                .arg(QString(500, QLatin1Char('x'))),
            10, {});
    const QString capped =
        l.parseFailureReasons.value(QStringLiteral("src/l.cpp"));
    EXPECT_GT(capped.size(), 100);
    EXPECT_LE(capped.size(), 200);
}

// INV-7 (ANTS-8084) — ESLint's reason names its tool, as the compilers' name
// their check.
TEST(AuditRunIncompleteDetail, Inv7EslintReasonNamesItsTool) {
    const auto c = AuditRunner::internal::parseWithSuppression(
        QStringLiteral("eslint"),
        QStringLiteral(R"([{"filePath":"src/a.js","messages":[)"
                       R"({"ruleId":null,"fatal":true,"severity":2,"message":"Parsing error","line":1}]}])"),
        10, {});
    EXPECT_EQ(c.parseFailureReasons.value(QStringLiteral("src/a.js")),
              QStringLiteral("eslint: Parsing error"));
}

// INV-8 (ANTS-3706) — parseFailureDetails(byTool) emits one {file, tool,
// reason} row per (file, tool), sorted by file then tool. A file two tools
// both failed on yields TWO rows (the reasons differ), unlike the deduped
// parseFailureFiles union.
TEST(AuditRunIncompleteDetail, Inv8ParseFailureDetailsShape) {
    QHash<QString, AuditRunner::ToolResult> byTool;
    AuditRunner::ToolResult cc = tr("cppcheck", "ok");
    cc.parseFailureFiles = {QStringLiteral("src/b.cpp"),
                            QStringLiteral("src/a.cpp")};
    cc.parseFailureReasons.insert(QStringLiteral("src/a.cpp"),
                                  QStringLiteral("syntaxError: bad"));
    AuditRunner::ToolResult cz = tr("clazy", "ok");
    cz.parseFailureFiles = {QStringLiteral("src/a.cpp")};
    byTool["cppcheck"] = cc;
    byTool["clazy"]    = cz;

    const QJsonArray d = AuditRunner::internal::parseFailureDetails(byTool);
    ASSERT_EQ(d.size(), 3);
    // (file, tool) ascending: a.cpp/clazy, a.cpp/cppcheck, b.cpp/cppcheck.
    EXPECT_EQ(d.at(0).toObject().value("file").toString(),
              QStringLiteral("src/a.cpp"));
    EXPECT_EQ(d.at(0).toObject().value("tool").toString(),
              QStringLiteral("clazy"));
    EXPECT_EQ(d.at(1).toObject().value("tool").toString(),
              QStringLiteral("cppcheck"));
    EXPECT_EQ(d.at(1).toObject().value("reason").toString(),
              QStringLiteral("syntaxError: bad"));
    EXPECT_EQ(d.at(2).toObject().value("file").toString(),
              QStringLiteral("src/b.cpp"));
    // No reason recorded for that row — the key is omitted, not empty.
    EXPECT_FALSE(d.at(2).toObject().contains(QStringLiteral("reason")));
}

// INV-9 (ANTS-3706) — the reply carries the detail sibling, and
// parse_failures[] keeps its bare-path shape (no consumer break). Both
// replies build from doneEnvelope; McpAuditRunAsync.Inv3DoneCarriesTheSyncFields
// holds the poll to it.
TEST(AuditRunIncompleteDetail, Inv9BothProvidersEmitDetail) {
    AuditRunner::RunResult r;
    r.parseFailures = {QStringLiteral("src/a.cpp")};
    r.parseFailuresDetail.append(QJsonObject{{QStringLiteral("file"), QStringLiteral("src/a.cpp")}});
    const QJsonObject env = AuditRunner::doneEnvelope(r);
    EXPECT_EQ(env.value(QStringLiteral("parse_failures_detail")).toArray(),
              r.parseFailuresDetail)
        << "INV-9: the reply carries parse_failures_detail";
    EXPECT_EQ(env.value(QStringLiteral("parse_failures")).toArray(),
              QJsonArray{QStringLiteral("src/a.cpp")})
        << "INV-9: parse_failures[] stays a list of bare paths";
}

// INV-13 (ANTS-8094) — thousands of unparsable files do not take the reply past
// its size cap, and it says how many there were.
TEST(AuditRunIncompleteDetail, Inv13ParseFailureListsAreBounded) {
    AuditRunner::RunResult r;
    for (int i = 0; i < 2000; ++i) {
        const QString f = QStringLiteral("src/file%1.cpp").arg(i);
        r.parseFailures.append(f);
        r.parseFailuresDetail.append(QJsonObject{
            {QStringLiteral("file"), f}, {QStringLiteral("reason"), QString(200, QLatin1Char('r'))}});
    }
    const QJsonObject env = AuditRunner::doneEnvelope(r);
    EXPECT_LT(QJsonDocument(env).toJson(QJsonDocument::Compact).size(), 10 * 1024);
    EXPECT_GT(env.value(QStringLiteral("parse_failures")).toArray().size(), 50);
    EXPECT_GT(env.value(QStringLiteral("parse_failures_detail")).toArray().size(), 5);
    EXPECT_EQ(env.value(QStringLiteral("parse_failures_total")).toInt(), 2000);
    r.parseFailures = {QStringLiteral("src/a.cpp")};
    EXPECT_FALSE(AuditRunner::doneEnvelope(r).contains(QStringLiteral("parse_failures_total")));
}

// INV-4 — extraction is cppcheck-gated: the same [syntaxError] line under a
// non-cppcheck tool yields no parse failures (different id namespace).
TEST(AuditRunIncompleteDetail, Inv4NonCppcheckToolGated) {
    const QString raw = QStringLiteral(
        "src/foo.cpp:1:1: warning: something [syntaxError]\n");
    const AuditRunner::internal::ParsedCounts c =
        AuditRunner::internal::parseWithSuppression(
            QStringLiteral("clazy"), raw, 10, {});
    EXPECT_TRUE(c.parseFailureFiles.isEmpty());
}

// INV-5 — the time ceilings are raised above the old 60 s / 240 s so a long
// async sweep can finish; the RunRequest default stays 30 s.
TEST(AuditRunIncompleteDetail, Inv5RaisedCeilings) {
    const std::string rn = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    EXPECT_TRUE(contains(rn, "kCapPerToolMax             = 300"))
        << "INV-5: per-tool cap ceiling raised to 300 s";
    // ANTS-3611 moved kAggregateCapMs to auditrunner.h — assert the real
    // value instead of scraping the .cpp for a byte-exact literal.
    EXPECT_EQ(AuditRunner::kAggregateCapMs, 900'000)
        << "INV-5: aggregate cap ceiling raised to 900 s";
    // Default per-tool cap unchanged (30 s) — the high cap is opt-in.
    const std::string hdr = ants_test::slurpFile(SRC_AUDITRUNNER_H_PATH);
    EXPECT_TRUE(contains(hdr, "capPerToolSeconds = 30"))
        << "INV-5: default per-tool cap unchanged at 30 s";
}

// INV-6 — the reply both surfaces share serialises the new fields, and omits
// each when empty.
TEST(AuditRunIncompleteDetail, Inv6EnvelopeSurfaces) {
    AuditRunner::RunResult r;
    r.incompleteToolsDetail.append(QJsonObject{{QStringLiteral("tool"), QStringLiteral("semgrep")}});
    r.parseFailures = {QStringLiteral("src/b.cpp")};
    const QJsonObject env = AuditRunner::doneEnvelope(r);
    EXPECT_EQ(env.value(QStringLiteral("incomplete_tools_detail")).toArray(),
              r.incompleteToolsDetail)
        << "INV-6: the reply carries incomplete_tools_detail";
    EXPECT_TRUE(env.contains(QStringLiteral("parse_failures")))
        << "INV-6: the reply carries parse_failures";
    const QJsonObject empty = AuditRunner::doneEnvelope(AuditRunner::RunResult{});
    EXPECT_FALSE(empty.contains(QStringLiteral("incomplete_tools_detail")));
    EXPECT_FALSE(empty.contains(QStringLiteral("parse_failures")));
}

// INV-10 (ANTS-5044) — a tool the per-tool cap killed is timed_out, not
// crashed. The cap's SIGTERM surfaces as CrashExit, whose handlers used to
// record `crashed` before the grace timer's `timed_out` could land.
TEST(AuditRunIncompleteDetail, Inv10CapKillIsTimedOut) {
    using AuditRunner::internal::toolExitStatus;
    EXPECT_EQ(toolExitStatus(/*timedOut=*/true, /*crashExit=*/true),
              QStringLiteral("timed_out"));
    EXPECT_EQ(toolExitStatus(/*timedOut=*/true, /*crashExit=*/false),
              QStringLiteral("timed_out"));
    EXPECT_EQ(toolExitStatus(/*timedOut=*/false, /*crashExit=*/true),
              QStringLiteral("crashed"));
    EXPECT_EQ(toolExitStatus(/*timedOut=*/false, /*crashExit=*/false),
              QStringLiteral("ok"));

    // Wiring: the cap marks the tool before it signals it, and both process
    // handlers ask toolExitStatus.
    const std::string rn = ants_test::stripComments(
        ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH));
    const size_t mark = rn.find("timedOut.insert(tool);");
    const size_t term = rn.find("proc->terminate();");
    ASSERT_NE(term, std::string::npos) << "the per-tool cap's SIGTERM moved";
    ASSERT_NE(mark, std::string::npos) << "the cap must mark the tool timed out";
    EXPECT_LT(mark, term) << "the mark must precede the SIGTERM";
    EXPECT_EQ(ants_test::countOccurrences(rn, "settle("), 2u)
        << "the finished and errorOccurred handlers must both end through settle";
    EXPECT_NE(ants_test::slurpFunctionBody(rn, "ToolEnd toolEnd(").find("toolExitStatus("),
              std::string::npos);
}

// INV-12 (ANTS-7414) — one end-of-tool path: a crash and a clean exit with the
// same output give the same text; a capped tool's text is empty, and a timed-out
// one keeps the whole lines it printed.
TEST(AuditRunIncompleteDetail, Inv12OneToolEndPath) {
    using AuditRunner::internal::toolEnd;
    const QByteArray out = "a.cpp:1: from stdout\n";
    const QByteArray err = "b.cpp:2: from stderr\n";
    const auto clean = toolEnd(/*outputCapped=*/false, /*timedOut=*/false,
                               /*crashExit=*/false, out, err, /*lineOutput=*/true);
    const auto crash = toolEnd(false, false, /*crashExit=*/true, out, err, true);
    EXPECT_EQ(clean.status, QStringLiteral("ok"));
    EXPECT_EQ(crash.status, QStringLiteral("crashed"));
    EXPECT_EQ(clean.raw, crash.raw);
    EXPECT_TRUE(clean.raw.contains(QStringLiteral("a.cpp:1")));
    EXPECT_TRUE(clean.raw.contains(QStringLiteral("b.cpp:2")));
    for (const bool crashExit : {false, true}) {
        // ANTS-8024 — whole lines are kept; a cut last line and cut JSON are not.
        const auto cut = toolEnd(false, /*timedOut=*/true, crashExit, out + "c.cpp:3: ha",
                                 err, /*lineOutput=*/true);
        EXPECT_EQ(cut.status, QStringLiteral("timed_out"));
        EXPECT_EQ(cut.raw, clean.raw);
        const auto json = toolEnd(false, true, crashExit, "[{}", err, /*lineOutput=*/false);
        EXPECT_EQ(json.status, QStringLiteral("timed_out"));
        EXPECT_TRUE(json.raw.isEmpty());
        const auto capped = toolEnd(/*outputCapped=*/true, true, crashExit, out, err, true);
        EXPECT_EQ(capped.status, QStringLiteral("output_too_large"));
        EXPECT_TRUE(capped.raw.isEmpty());
    }
}
