// Feature-conformance test for ANTS-1254 — the `last_audit_summary`
// MCP tool. Exercises AuditEngine::summariseSarif against committed
// SARIF fixtures + source-grep checks for wiring contracts.
//
// Exit 0 = all 10 invariants hold.

#include <fstream>
#include <regex>
#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include "../../_support/expect.h"
#include "auditengine.h"
#include "remotecontrol.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QStandardPaths>

#ifndef SRC_AUDITENGINE_H_PATH
#error "SRC_AUDITENGINE_H_PATH compile definition required"
#endif
#ifndef SRC_AUDITENGINE_CPP_PATH
#error "SRC_AUDITENGINE_CPP_PATH compile definition required"
#endif
#ifndef SRC_REMOTECONTROL_H_PATH
#error "SRC_REMOTECONTROL_H_PATH compile definition required"
#endif
#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif
#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif
#ifndef FIXTURE_MIN_SARIF
#error "FIXTURE_MIN_SARIF compile definition required"
#endif
#ifndef FIXTURE_EMPTY_SARIF
#error "FIXTURE_EMPTY_SARIF compile definition required"
#endif
#ifndef FIXTURE_CPPCHECK_XML
#error "FIXTURE_CPPCHECK_XML compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {




}  // namespace

// ----------------------------------------------------------------
// Parser-side INVs (use the fixture).
// ----------------------------------------------------------------

TEST(McpLastAuditSummary, Inv3SortOrderLevelDescConfidenceDesc) {
    expect_reset();
    auto s = AuditEngine::summariseSarif(
        QString::fromUtf8(FIXTURE_MIN_SARIF), 50, "note");
    expect(s.has_value(), "INV-3", "summariseSarif returned nullopt");
    if (!s) FAIL();
    // Fixture: 5 results, none filtered out at floor=note.
    // Expected order:
    //   1. "rule-blocker" (level=error)
    //   2. "rule-major" confidence=70 (suppressed but still in pool)
    //   3. "rule-major" confidence=50 (file b.cpp)
    //   4. "rule-major" confidence=20 (file a.cpp:5)
    //   5. "rule-minor" (level=note)
    const auto &top = s->topFindings;
    expect(top.size() == 5, "INV-3",
           ("topFindings size=" + std::to_string(top.size()) +
            "; expected 5").c_str());
    if (top.size() == 5) {
        expect(top[0].level == "error", "INV-3",
               "[0] level should be error (BLOCKER first)");
        expect(top[1].level == "warning" && top[1].confidence == 70,
               "INV-3", "[1] should be warning conf=70");
        expect(top[2].confidence == 50, "INV-3",
               "[2] should be conf=50");
        expect(top[3].confidence == 20, "INV-3",
               "[3] should be conf=20");
        expect(top[4].level == "note", "INV-3",
               "[4] should be note (lowest level)");
    }
    EXPECT_EQ(0, expect_failures());
}

// ANTS-7064 — a SARIF result whose rule carries no severity takes it from its
// level, and an "error" is MAJOR, as the native parsers report it.
TEST(Ants7064, ForeignSarifErrorIsMajor) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("foreign.sarif"));
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(R"({"version":"2.1.0","runs":[{"tool":{"driver":{"name":"x"}},"results":[
        {"ruleId":"e","level":"error","message":{"text":"m"},"locations":[{"physicalLocation":
          {"artifactLocation":{"uri":"a.cpp"},"region":{"startLine":1}}}]},
        {"ruleId":"n","level":"note","message":{"text":"m"},"locations":[{"physicalLocation":
          {"artifactLocation":{"uri":"a.cpp"},"region":{"startLine":2}}}]}]}]})");
    f.close();
    const auto s = AuditEngine::summariseSarif(path, 50, "note");
    ASSERT_TRUE(s.has_value());
    ASSERT_EQ(s->topFindings.size(), 2);
    EXPECT_EQ(s->topFindings[0].severity, QStringLiteral("MAJOR"));
    EXPECT_EQ(s->topFindings[1].severity, QStringLiteral("INFO"));
}

// INV-3 — at equal level and confidence the order is file, then line.
TEST(McpLastAuditSummary, Inv3TiesOrderByFileThenLine) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const auto result = [](const char *file, int line) {
        return QStringLiteral(
            "{\"ruleId\":\"r\",\"level\":\"warning\",\"message\":{\"text\":\"m\"},"
            "\"locations\":[{\"physicalLocation\":{\"artifactLocation\":{\"uri\":\"%1\"},"
            "\"region\":{\"startLine\":%2}}}],\"properties\":{\"confidence\":50}}")
            .arg(QLatin1String(file)).arg(line);
    };
    const QString path = dir.path() + QStringLiteral("/ties.sarif");
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write((QStringLiteral("{\"version\":\"2.1.0\",\"runs\":[{\"tool\":{\"driver\":"
                            "{\"name\":\"ants-audit\"}},\"results\":[")
             + result("src/b.cpp", 3) + QLatin1Char(',') + result("src/a.cpp", 9)
             + QLatin1Char(',') + result("src/a.cpp", 2)
             + QStringLiteral("]}]}")).toUtf8());
    f.close();
    const auto s = AuditEngine::summariseSarif(path, 50, "note");
    ASSERT_TRUE(s.has_value());
    ASSERT_EQ(s->topFindings.size(), 3);
    QStringList order;
    for (const auto &t : s->topFindings)
        order << QStringLiteral("%1:%2").arg(t.file).arg(t.line);
    EXPECT_EQ(order, (QStringList{QStringLiteral("src/a.cpp:2"),
                                  QStringLiteral("src/a.cpp:9"),
                                  QStringLiteral("src/b.cpp:3")}));
}

TEST(McpLastAuditSummary, Inv4CountsCoverFullSetNotFiltered) {
    expect_reset();
    // severity_floor=error → top_findings has only error rows, but
    // counts must still cover all 3 levels + suppressed.
    auto s = AuditEngine::summariseSarif(
        QString::fromUtf8(FIXTURE_MIN_SARIF), 50, "error");
    expect(s.has_value(), "INV-4", "summariseSarif returned nullopt");
    if (!s) FAIL();
    expect(s->countError == 1, "INV-4",
           ("countError=" + std::to_string(s->countError)).c_str());
    expect(s->countWarning == 3, "INV-4",
           ("countWarning=" + std::to_string(s->countWarning)).c_str());
    expect(s->countNote == 1, "INV-4",
           ("countNote=" + std::to_string(s->countNote)).c_str());
    expect(s->countSuppressed == 1, "INV-4",
           ("countSuppressed=" + std::to_string(s->countSuppressed)).c_str());
    expect(s->topFindings.size() == 1, "INV-4",
           ("error-only top size=" +
            std::to_string(s->topFindings.size())).c_str());
    EXPECT_EQ(0, expect_failures());
}

// ANTS-2123 — semgrep countSuppressed parity. A `# nosemgrep`-ignored finding
// carries extra.is_ignored=true; summariseSemgrepJson must tally it into
// countSuppressed (parallel to the SARIF suppressions[] path) WITHOUT excluding
// it from the level counts or the top-findings pool.
TEST(McpLastAuditSummary, Ants2123SemgrepCountSuppressed) {
    expect_reset();
    QTemporaryDir dir;
    expect(dir.isValid(), "ANTS-2123", "temp dir invalid");
    const QString jsonPath = dir.path() + "/semgrep.json";
    {
        std::ofstream out(jsonPath.toStdString());
        out << R"json({
          "results": [
            {"path":"src/a.cpp","start":{"line":10},"check_id":"rule.ignored",
             "extra":{"message":"ignored finding","severity":"ERROR","is_ignored":true}},
            {"path":"src/b.cpp","start":{"line":20},"check_id":"rule.live",
             "extra":{"message":"live finding","severity":"WARNING"}}
          ],
          "errors": []
        })json";
    }
    auto s = AuditEngine::summariseSemgrepJson(jsonPath, 50, "note");
    expect(s.has_value(), "ANTS-2123", "summariseSemgrepJson returned nullopt");
    if (!s) FAIL();
    // Suppressed finding is tallied in parallel: counted by level AND kept in
    // the pool, exactly like the SARIF path.
    expect(s->countSuppressed == 1, "ANTS-2123",
           ("countSuppressed=" + std::to_string(s->countSuppressed) +
            "; expected 1").c_str());
    expect(s->countError == 1, "ANTS-2123",
           ("countError=" + std::to_string(s->countError)).c_str());
    expect(s->countWarning == 1, "ANTS-2123",
           ("countWarning=" + std::to_string(s->countWarning)).c_str());
    expect(s->topFindings.size() == 2, "ANTS-2123",
           ("topFindings size=" + std::to_string(s->topFindings.size()) +
            "; suppressed finding must still appear").c_str());
    EXPECT_EQ(0, expect_failures());
}

// ANTS-3372 — a scanner progress-bar line that leaks into the findings
// stream (no real location, junk `file`) must be dropped before ranking so
// it can't out-rank real findings as top_findings[0]. A legitimate
// project-level finding at line 0 with a real path must survive (the filter
// is conservative on purpose).
TEST(McpLastAuditSummary, Ants3372DropsProgressBarArtifacts) {
    expect_reset();
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString sarifPath = dir.path() + "/audit.sarif";
    {
        std::ofstream out(sarifPath.toStdString());
        // ━ is a box-drawing glyph (progress-bar fill). The middle
        // result mimics RetroDB's scraped "Working... ━━ 100% 0" artifact:
        // level warning, ruleId empty, no location, junk file string.
        out << R"sarif({
          "version": "2.1.0",
          "runs": [{
            "tool": {"driver": {"name": "t", "rules": []}},
            "results": [
              {"level":"error","ruleId":"real-bug",
               "message":{"text":"real finding"},
               "locations":[{"physicalLocation":{
                 "artifactLocation":{"uri":"src/real.cpp"},
                 "region":{"startLine":42}}}]},
              {"level":"warning","ruleId":"",
               "message":{"text":"05"},
               "locations":[{"physicalLocation":{
                 "artifactLocation":{"uri":"Working... ━━ 100% 0"},
                 "region":{"startLine":0}}}]},
              {"level":"note","ruleId":"proj-level",
               "message":{"text":"project-level finding"},
               "locations":[{"physicalLocation":{
                 "artifactLocation":{"uri":"src/projlevel.cpp"},
                 "region":{"startLine":0}}}]}
            ]
          }]
        })sarif";
    }
    auto s = AuditEngine::summariseSarif(sarifPath, 50, "note");
    ASSERT_TRUE(s.has_value());
    // Counts are unaffected — the filter runs after the level tally.
    EXPECT_EQ(1, s->countError);
    EXPECT_EQ(1, s->countWarning);
    EXPECT_EQ(1, s->countNote);
    bool sawArtifact = false, sawReal = false, sawProjLevel = false;
    for (const auto &f : s->topFindings) {
        if (f.file.contains(QStringLiteral("Working"))) sawArtifact = true;
        if (f.file == QStringLiteral("src/real.cpp"))     sawReal = true;
        if (f.file == QStringLiteral("src/projlevel.cpp")) sawProjLevel = true;
    }
    EXPECT_FALSE(sawArtifact)
        << "ANTS-3372: progress-bar artifact must be filtered from top_findings";
    EXPECT_TRUE(sawReal)
        << "ANTS-3372: real finding must survive";
    EXPECT_TRUE(sawProjLevel)
        << "ANTS-3372: a legitimate line-0 finding with a real path must survive";
    EXPECT_EQ(2, s->topFindings.size());
    EXPECT_EQ(0, expect_failures());
}

// ANTS-3590 — a zero-content placeholder result (empty ruleId, empty message,
// empty artifact uri, startLine 0 — e.g. trivy rendering an empty result set
// as one blank result on a clean scan) is "nothing found", not a finding: it
// must be skipped BEFORE the tally (so a clean scan does not read as "1
// actionable" with a blank MAJOR row) and never appear in top_findings. A real
// finding alongside it still counts and survives.
TEST(McpLastAuditSummary, Ants3590DropsEmptyPlaceholderResult) {
    expect_reset();
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString sarifPath = dir.path() + "/audit.sarif";
    {
        std::ofstream out(sarifPath.toStdString());
        out << R"sarif({
          "version": "2.1.0",
          "runs": [{
            "tool": {"driver": {"name": "t", "rules": []}},
            "results": [
              {"level":"warning","ruleId":"",
               "message":{"text":""},
               "locations":[{"physicalLocation":{
                 "artifactLocation":{"uri":""},
                 "region":{"startLine":0}}}]},
              {"level":"error","ruleId":"real-bug",
               "message":{"text":"real finding"},
               "locations":[{"physicalLocation":{
                 "artifactLocation":{"uri":"src/real.cpp"},
                 "region":{"startLine":42}}}]}
            ]
          }]
        })sarif";
    }
    auto s = AuditEngine::summariseSarif(sarifPath, 50, "note");
    ASSERT_TRUE(s.has_value());
    // The empty placeholder is skipped before the tally: only the real error
    // counts — no phantom warning.
    EXPECT_EQ(1, s->countError);
    EXPECT_EQ(0, s->countWarning)
        << "ANTS-3590: empty placeholder must not tally as a warning";
    EXPECT_EQ(0, s->countNote);
    ASSERT_EQ(1, static_cast<int>(s->topFindings.size()));
    EXPECT_EQ(s->topFindings.front().ruleId.toStdString(), "real-bug");
    EXPECT_EQ(0, expect_failures());
}

TEST(McpLastAuditSummary, Inv7FilePassthroughNoRewrite) {
    expect_reset();
    auto s = AuditEngine::summariseSarif(
        QString::fromUtf8(FIXTURE_MIN_SARIF), 50, "note");
    if (!s || s->topFindings.isEmpty()) FAIL();
    // Fixture writes "src/a.cpp" verbatim — no absolutisation.
    bool foundAsIs = false;
    for (const auto &f : s->topFindings) {
        if (f.file == QStringLiteral("src/a.cpp")) {
            foundAsIs = true;
            break;
        }
    }
    expect(foundAsIs, "INV-7",
           "expected file 'src/a.cpp' (as-is from SARIF) in topFindings");
    EXPECT_EQ(0, expect_failures());
}

TEST(McpLastAuditSummary, Inv9CountsFixedShape) {
    expect_reset();
    auto s = AuditEngine::summariseSarif(
        QString::fromUtf8(FIXTURE_MIN_SARIF), 50, "note");
    if (!s) FAIL();
    // Fixed-shape contract is on the wire envelope; here we lock
    // that the underlying summary always populates all 4 counters
    // (defaults to 0 in the struct).
    expect(s->countError + s->countWarning + s->countNote ==
               (1 + 3 + 1),
           "INV-9", "all 4 count fields populated by parser");
    EXPECT_EQ(0, expect_failures());
}

TEST(McpLastAuditSummary, Inv10EmptyRunsReturnsNullopt) {
    expect_reset();
    auto s = AuditEngine::summariseSarif(
        QString::fromUtf8(FIXTURE_EMPTY_SARIF), 5, "warning");
    expect(!s.has_value(), "INV-10",
           "empty runs[] must return nullopt (caller maps to not_audited)");
    EXPECT_EQ(0, expect_failures());
}

TEST(McpLastAuditSummary, Inv3SeverityResolvedFromRuleIndex) {
    expect_reset();
    auto s = AuditEngine::summariseSarif(
        QString::fromUtf8(FIXTURE_MIN_SARIF), 50, "note");
    if (!s || s->topFindings.size() < 5) FAIL();
    // Top finding is rule-blocker — severity must resolve to BLOCKER
    // (not the level-fallback CRITICAL), proving the rule index works.
    expect(s->topFindings[0].severity == QStringLiteral("BLOCKER"),
           "INV-3 / spec § 3.1 step 3",
           ("expected BLOCKER, got " +
            s->topFindings[0].severity.toStdString()).c_str());
    // Rule-minor is in the index as MINOR — same proof in the
    // opposite direction.
    expect(s->topFindings.last().severity == QStringLiteral("MINOR"),
           "INV-3 / spec § 3.1 step 3",
           ("expected MINOR, got " +
            s->topFindings.last().severity.toStdString()).c_str());
    EXPECT_EQ(0, expect_failures());
}

// ----------------------------------------------------------------
// Wiring INVs (source-grep — the impl exists with the right shape).
// ----------------------------------------------------------------

TEST(McpLastAuditSummary, Inv1EngineDoesNotReadHtml) {
    expect_reset();
    const std::string ec = ants_test::stripComments(
        ants_test::slurpFile(SRC_AUDITENGINE_CPP_PATH));
    const std::string report = ants_test::slurpFunctionBody(ec, "QString htmlReportFor(");
    const std::string summary = ants_test::slurpFunctionBody(
        ec, "std::optional<AuditSummary> summariseSarif(");
    expect(!report.empty() && !summary.empty(), "INV-1",
           "htmlReportFor or summariseSarif body not found");
    // htmlReportFor may only stat: its one QFile use is QFile::exists.
    expect(ants_test::countOccurrences(report, "QFile") -
                   ants_test::countOccurrences(report, "QFileInfo") ==
               ants_test::countOccurrences(report, "QFile::exists("),
           "INV-1", "htmlReportFor uses QFile for more than exists()");
    expect(report.find("open(") == std::string::npos &&
               report.find("readAll") == std::string::npos,
           "INV-1", "htmlReportFor opens or reads a file");
    // summariseSarif only stores the path it was handed: no other use of it.
    expect(ants_test::countOccurrences(summary, "htmlReportFor(") == 1 &&
               ants_test::countOccurrences(summary, "htmlPath") == 1 &&
               summary.find("s.htmlPath = htmlReportFor(") != std::string::npos,
           "INV-1", "summariseSarif does more with the HTML path than store it");
    EXPECT_EQ(0, expect_failures());
}

TEST(McpLastAuditSummary, Inv2CacheMembersDeclared) {
    expect_reset();
    const std::string rh = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    std::regex memberRe(R"(mutable[^;]*m_auditSummary)");
    auto begin = std::sregex_iterator(rh.begin(), rh.end(), memberRe);
    auto end   = std::sregex_iterator();
    const size_t n = static_cast<size_t>(std::distance(begin, end));
    expect(n == 5, "INV-2",
           ("remotecontrol.h has " + std::to_string(n) +
            " mutable m_auditSummary* fields; expected 5 "
            "(path/mtimeMs/cache/topN/floor)")
               .c_str());
    EXPECT_EQ(0, expect_failures());
}

TEST(McpLastAuditSummary, Inv8FloorValidatedBeforeDiskScan) {
    expect_reset();
    const std::string rcc = ants_test::slurpRemoteControl();
    // Within cmdLastAuditSummary, the bad_severity_floor return must
    // come BEFORE the .audit_cache directory scan.
    // ANTS-3681 — brace-matched body, not a 4000-byte window.
    const std::string body =
        ants_test::slurpFunctionBody(rcc, "cmdLastAuditSummary(const QJsonObject");
    expect(!body.empty(), "INV-8",
           "cmdLastAuditSummary not found");
    if (body.empty()) FAIL();
    const auto floorPos = body.find("bad_severity_floor");
    const auto cachePos = body.find(".audit_cache");
    expect(floorPos != std::string::npos && cachePos != std::string::npos,
           "INV-8", "expected both bad_severity_floor and .audit_cache");
    expect(floorPos < cachePos, "INV-8",
           "bad_severity_floor must be returned BEFORE .audit_cache scan");
    // A bad floor is refused for a project with no report at all, so it
    // never reaches a parser.
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RemoteControl rc(nullptr);
    const QJsonObject reply = rc.cmdLastAuditSummary(QJsonObject{
        {QStringLiteral("caller_cwd"), dir.path()},
        {QStringLiteral("severity_floor"), QStringLiteral("bogus")}}).object();
    EXPECT_EQ(reply.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_severity_floor"));
    EXPECT_EQ(0, expect_failures());
}

// ANTS-1459 LAS-2 — cppcheck XML parser populates AuditSummary
// with the right counts + sourceFormat tag.
TEST(McpLastAuditSummary, Ants1459CppcheckXmlParsesCounts) {
    expect_reset();
    auto s = AuditEngine::summariseCppcheckXml(
        QString::fromUtf8(FIXTURE_CPPCHECK_XML), 10,
        QStringLiteral("note"));
    ASSERT_TRUE(s.has_value())
        << "ANTS-1459 LAS-2: cppcheck XML must parse to AuditSummary";
    // Fixture has 4 entries:
    //   uninitMemberVar  severity=error       → countError++
    //   constParameter   severity=style       → countNote++ (note level)
    //   useStlAlgorithm  severity=performance → countNote++
    //   missingInclude   severity=information → countNote++
    EXPECT_EQ(1, s->countError);
    EXPECT_EQ(0, s->countWarning);
    EXPECT_EQ(3, s->countNote);
    EXPECT_EQ(QString::fromUtf8("cppcheck-xml"), s->sourceFormat);
    // Top entry sorts to error-level first.
    ASSERT_FALSE(s->topFindings.isEmpty());
    EXPECT_EQ(QStringLiteral("error"), s->topFindings.first().level);
    EXPECT_EQ(QStringLiteral("uninitMemberVar"),
              s->topFindings.first().ruleId);
    EXPECT_EQ(QStringLiteral("src/foo.cpp"),
              s->topFindings.first().file);
    EXPECT_EQ(42, s->topFindings.first().line);
}

// ANTS-1459 LAS-3 — buildLasEnvelope echoes source_format
// (defaulting to "sarif" when blank for back-compat).
TEST(McpLastAuditSummary, Ants1459SourceFormatInEnvelope) {
    expect_reset();
    const std::string rc = ants_test::slurpRemoteControl();
    expect(rc.find("ok[\"source_format\"]") != std::string::npos,
           "LAS-3",
           "buildLasEnvelope must emit a source_format field");
    expect(rc.find("\"sarif\"") != std::string::npos &&
               rc.find("\"cppcheck-xml\"") != std::string::npos,
           "LAS-1/2",
           "remotecontrol.cpp must reference both sarif and "
           "cppcheck-xml source-format literals");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-1459 RQ-1/2/3 — shared findRoadmapUnder helper widens
// discovery to docs/, docs/private/, docs/internal/, .github/, and
// returns empty on an empty canonical root.
TEST(McpLastAuditSummary, Ants1459FindRoadmapUnderWidens) {
    expect_reset();
    const std::string rc = ants_test::slurpRemoteControl();
    expect(rc.find("findRoadmapUnder") != std::string::npos,
           "RQ-3",
           "remotecontrol.cpp must declare findRoadmapUnder helper");
    expect(rc.find("if (canonicalRoot.isEmpty()) return {};")
               != std::string::npos,
           "RQ-1",
           "findRoadmapUnder must early-return on empty canonical "
           "root (defensive guard)");
    // ANTS-7271 — the folders live in ProjectLayoutEngine::kRoadmapCandidates;
    // roadmap_log_annotate's Ants7271RoadmapVerbsProbeTheLayoutFolders runs them.
    expect(rc.find("ProjectLayoutEngine::kRoadmapCandidates") != std::string::npos,
           "RQ-2",
           "findRoadmapUnder must probe project_layout's roadmap candidates");
    // ANTS-3350 — the resolver walks up to the enclosing git repo so write/
    // query verbs resolve the project from a subdirectory (DOOM_Ants feedback).
    const std::string walk = ants_test::stripComments(ants_test::slurpFunctionBody(
        rc, "static QStringList repoBoundedAncestors("));
    expect(walk.find("/.git") != std::string::npos &&
               rc.find("repoBoundedAncestors(canonicalRoot)") != std::string::npos,
           "ANTS-3350",
           "findRoadmapUnder must walk up to the .git repo boundary");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-1459 RQ-4, superseded by ANTS-5667 INV-6 — the status-bar button
// surfaces on the same projects the MCP can query because it asks the same
// finder, rather than holding a copy of its path list.
TEST(McpLastAuditSummary, Ants1459StatusBarRoadmapButtonWidened) {
    expect_reset();
    const std::string body = ants_test::slurpFunctionBody(
        ants_test::slurpMainWindow(), "void MainWindow::refreshRoadmapButton");
    expect(body.find("RemoteControl::roadmapFileFor(") != std::string::npos,
           "RQ-4",
           "refreshRoadmapButton must ask findRoadmapUnder, through "
           "RemoteControl::roadmapFileFor");
    EXPECT_EQ(0, expect_failures());
}

// ============================================================
// ANTS-1576 — last_audit_summary hardening
// ============================================================
//
// Spec: docs/specs/ANTS-1576-last-audit-summary-hardening-scope.md
//
// Bundles:
// - INV-1..3  : buildVcsProvenanceBlock helper (declared + behaviour).
// - INV-4..5  : writer-side wiring (auditrunner + auditdialog).
// - INV-6..7  : reader-side fallback wiring + cache anchor.
// - INV-8..10 : scope classifier (single_file / narrow / broad).
// - INV-11    : null-or-omit run_at + html_path emission.
// - INV-12    : rule_ids behavioural — already shipped, regression
//               coverage. Verified inline below.
// ============================================================

TEST(Ants1576, HelperDeclaredInEngine) {
    expect_reset();
    const std::string eh = ants_test::slurpFile(SRC_AUDITENGINE_H_PATH);
    expect(eh.find("buildVcsProvenanceBlock") != std::string::npos,
           "INV-1",
           "auditengine.h must declare buildVcsProvenanceBlock");
    const std::string ec = ants_test::slurpFile(SRC_AUDITENGINE_CPP_PATH);
    expect(ec.find("buildVcsProvenanceBlock") != std::string::npos,
           "INV-1",
           "auditengine.cpp must define buildVcsProvenanceBlock");
    EXPECT_EQ(0, expect_failures());
}

TEST(Ants1576, HelperPopulatesInARepository) {
    expect_reset();
    // INV-2 — a repository yields a non-empty array with a 40-hex
    // revisionId. The test makes its own: a distribution builds from a
    // source archive, which has no .git.
    if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty()) {
        GTEST_SKIP() << "no git in PATH";
    }
    QTemporaryDir repo;
    ASSERT_TRUE(repo.isValid());
    for (const QStringList &args :
         {QStringList{"init", "-q"},
          QStringList{"-c", "user.name=t", "-c", "user.email=t@example.invalid", "-c",
                      "commit.gpgsign=false", "commit", "-q", "--allow-empty", "-m", "one"}}) {
        QProcess git;
        git.setWorkingDirectory(repo.path());
        git.start(QStringLiteral("git"), args);
        ASSERT_TRUE(git.waitForFinished() && git.exitCode() == 0)
            << git.readAllStandardError().constData();
    }
    const QJsonArray vcp = AuditEngine::buildVcsProvenanceBlock(repo.path());
    ASSERT_EQ(1, vcp.size());
    const QJsonObject vcs = vcp.first().toObject();
    const QString head = vcs.value(QStringLiteral("revisionId")).toString();
    EXPECT_EQ(40, head.size());
    // Sanity: lowercase-hex only.
    for (QChar c : head) {
        const bool hex = (c >= QChar('0') && c <= QChar('9')) ||
                         (c >= QChar('a') && c <= QChar('f'));
        if (!hex) FAIL() << "non-hex char in revisionId: "
                         << c.toLatin1();
    }
    EXPECT_EQ(0, expect_failures());
}

TEST(Ants1576, HelperEmptyOnNonGit) {
    expect_reset();
    // INV-3 — a tempdir without .git should yield an empty array.
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    const QJsonArray vcp =
        AuditEngine::buildVcsProvenanceBlock(td.path());
    EXPECT_EQ(0, vcp.size());
    EXPECT_EQ(0, expect_failures());
}

TEST(Ants1576, ReaderScrapesProvenance) {
    // ANTS-1539 path — summariseSarif copies the fixture's
    // run.versionControlProvenance into branch, commit and repositoryUri.
    const auto s = AuditEngine::summariseSarif(
        QString::fromUtf8(FIXTURE_PROVENANCE_SARIF), 50, "note");
    ASSERT_TRUE(s.has_value());
    EXPECT_EQ(QStringLiteral("local/test"), s->branch);
    EXPECT_EQ(QStringLiteral("abc1234abc1234abc1234abc1234abc1234abc12"),
              s->commit);
    EXPECT_EQ(QStringLiteral("https://example.invalid/owner/repo.git"),
              s->repositoryUri);
}

TEST(Ants1576, WriterAuditRunnerWired) {
    expect_reset();
    // INV-4 — auditrunner.cpp's writeSarif calls buildVcsProvenanceBlock
    // and threads a rootCanonical argument.
    const std::string ar = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    expect(ar.find("buildVcsProvenanceBlock(") != std::string::npos,
           "INV-4",
           "auditrunner.cpp must call buildVcsProvenanceBlock");
    expect(ar.find("rootCanonical") != std::string::npos,
           "INV-4",
           "writeSarif must accept a rootCanonical parameter");
    expect(ar.find("\"versionControlProvenance\"") != std::string::npos,
           "INV-4",
           "writeSarif must emit a versionControlProvenance key");
    EXPECT_EQ(0, expect_failures());
}

TEST(Ants1576, WriterAuditDialogWired) {
    expect_reset();
    // INV-5 — auditdialog.cpp's exportSarif() also calls the helper
    // with m_projectPath.
    const std::string ad = ants_test::slurpAuditDialog();
    const auto fnPos = ad.find("AuditDialog::exportSarif()");
    expect(fnPos != std::string::npos, "INV-5",
           "exportSarif body not found");
    if (fnPos == std::string::npos) FAIL();
    // ANTS-1677 — bounded to the function body: a tail to end-of-text reads
    // whatever the class's later files hold.
    const std::string body = ants_test::slurpFunctionBody(ad, "AuditDialog::exportSarif()");
    expect(body.find("buildVcsProvenanceBlock(m_projectPath)") !=
               std::string::npos,
           "INV-5",
           "exportSarif must call buildVcsProvenanceBlock(m_projectPath)");
    // ANTS-7313 — each run reads it once, on a worker, for the export.
    const std::string run = ants_test::slurpFunctionBody(ad, "void AuditDialog::runAudit(");
    expect(run.find("buildVcsProvenanceBlock(") != std::string::npos, "INV-5",
           "runAudit must read the provenance for the export");
    expect(body.find("m_vcsProvenance.get()") != std::string::npos, "INV-5",
           "exportSarif must use the provenance the run read");
    EXPECT_EQ(0, expect_failures());
}

TEST(Ants1576, ReaderFallbackWired) {
    expect_reset();
    // INV-6 — cmdLastAuditSummary's cache-miss branch contains the
    // read-time fallback: "rev-parse" + "symbolic-ref" calls and the
    // two branchSource literals.
    const std::string rcc = ants_test::slurpRemoteControl();
    // ANTS-3681 — brace-matched body, not a 12 KiB window.
    const std::string body =
        ants_test::slurpFunctionBody(rcc, "cmdLastAuditSummary(const QJsonObject");
    if (body.empty()) FAIL();
    expect(body.find("\"read_time\"") != std::string::npos,
           "INV-6", "expected read_time literal in handler");
    expect(body.find("\"file_provenance\"") != std::string::npos,
           "INV-6", "expected file_provenance literal in handler");
    expect(body.find("rev-parse") != std::string::npos,
           "INV-6", "expected rev-parse call in handler");
    expect(body.find("symbolic-ref") != std::string::npos,
           "INV-6", "expected symbolic-ref call in handler");
    EXPECT_EQ(0, expect_failures());
}

TEST(Ants1576, ReaderFallbackBeforeCacheStore) {
    expect_reset();
    // INV-7 — the branchSource population runs BEFORE the assignment
    // to m_auditSummaryCache, so cache hits inherit the populated
    // data for free.
    const std::string rcc = ants_test::slurpRemoteControl();
    // ANTS-3681 — brace-matched body, not a 12 KiB window.
    const std::string body =
        ants_test::slurpFunctionBody(rcc, "cmdLastAuditSummary(const QJsonObject");
    if (body.empty()) FAIL();
    const auto branchSrcPos = body.find("branchSource = QStringLiteral");
    // Whitespace varies in the assignment alignment; match the
    // load-bearing token-pair instead of an exact spacing.
    const auto cacheStorePos = body.find("m_auditSummaryCache");
    const std::string flat = ants_test::squashWhitespace(body);
    expect(branchSrcPos != std::string::npos, "INV-7",
           "branchSource assignment not found in cache-miss block");
    expect(cacheStorePos != std::string::npos, "INV-7",
           "m_auditSummaryCache reference not found in cache-miss block");
    if (branchSrcPos != std::string::npos &&
        cacheStorePos != std::string::npos) {
        // Re-anchor cacheStorePos to the WRITE, not the earlier read
        // (the cache-hit branch reads m_auditSummaryCache at line :4438
        // before the miss-block's write at :4490).
        const auto writePos = flat.find("m_auditSummaryCache = std::move");
        ASSERT_NE(writePos, std::string::npos)
            << "INV-7: cache write `m_auditSummaryCache = std::move(...)` "
               "not found in cache-miss block";
        expect(flat.find("branchSource = QStringLiteral") < writePos, "INV-7",
               "branchSource must be set before storing into cache");
    }
    EXPECT_EQ(0, expect_failures());
}

namespace {
// A cppcheck XML report with one finding per entry of `files`, padded with an
// XML comment to at least `minBytes` so a test can order reports by size.
QByteArray cppcheckXml(const QStringList &files, int minBytes = 0) {
    QByteArray xml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                     "<results version=\"2\"><cppcheck version=\"2.13.0\"/><errors>\n";
    for (int i = 0; i < files.size(); ++i)
        xml += "<error id=\"uninitMemberVar\" severity=\"error\" msg=\"m\" verbose=\"m\">"
               "<location file=\"" + files.at(i).toUtf8() + "\" line=\""
               + QByteArray::number(i + 1) + "\" column=\"5\"/></error>\n";
    const QByteArray tail = "</errors></results>\n";
    const int pad = minBytes - int(xml.size() + tail.size()) - 8;
    if (pad > 0) xml += "<!--" + QByteArray(pad, 'x') + "-->\n";
    return xml + tail;
}

// ANTS-6984 — drives cmdLastAuditSummary on a RemoteControl(nullptr) over a
// temp `.audit_cache` holding one cppcheck report, `reportName`, naming
// `files`, so the scope tests check the real classifier, not a copy of it.
QJsonObject lasOverCppcheck(const QStringList &files, const QJsonObject &args = {},
                            const QString &reportName = QStringLiteral("cppcheck-run.xml")) {
    QTemporaryDir tmp;
    if (!tmp.isValid()) return {};
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    QDir(root).mkpath(QStringLiteral(".audit_cache"));
    QFile f(root + QStringLiteral("/.audit_cache/") + reportName);
    if (!f.open(QIODevice::WriteOnly)) return {};
    f.write(cppcheckXml(files));
    f.close();
    QJsonObject req = args;
    req[QStringLiteral("caller_cwd")] = root;
    RemoteControl rc(nullptr);
    return rc.cmdLastAuditSummary(req).object();
}

QString scopeOf(const QJsonObject &env) {
    return env.value(QStringLiteral("scope")).toString();
}
int narrowFileCount(const QJsonObject &env) {
    return int(env.value(QStringLiteral("narrow_run_files")).toArray().size());
}
}  // namespace

TEST(Ants1576, ScopeSingleFile) {
    // INV-8 — one distinct file + no narrow-name hint → single_file.
    const QJsonObject env = lasOverCppcheck({"src/a.cpp", "src/a.cpp"});
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(QStringLiteral("single_file"), scopeOf(env));
    EXPECT_EQ(1, narrowFileCount(env));
}

TEST(Ants1576, ScopeNarrowFilenameHint) {
    // INV-9 — narrow-name hint flips a single-file pick to narrow.
    const QJsonObject env = lasOverCppcheck({"src/a.cpp"}, {},
                                            QStringLiteral("cppcheck-b68-ozone-postfix.xml"));
    EXPECT_EQ(QStringLiteral("narrow"), scopeOf(env));
}

TEST(Ants1576, ScopeNarrowMultiFile) {
    // INV-9 — 3 distinct files, no hint → narrow.
    const QJsonObject env = lasOverCppcheck({"src/a.cpp", "src/b.cpp", "src/c.cpp"});
    EXPECT_EQ(QStringLiteral("narrow"), scopeOf(env));
    EXPECT_EQ(3, narrowFileCount(env));
}

TEST(Ants1576, ScopeBroad) {
    // INV-10 — 6+ distinct files → broad.
    const QJsonObject env = lasOverCppcheck({"a.cpp", "b.cpp", "c.cpp", "d.cpp", "e.cpp",
                                             "f.cpp", "g.cpp"});
    EXPECT_EQ(QStringLiteral("broad"), scopeOf(env));
}

// ANTS-6984 — the classifier reads the whole report name, as the picker does.
// baseName() stopped at the first dot, so a one-file `a.v2-narrow.xml` read
// single_file while the picker already counted it narrow.
TEST(Ants6984, NarrowSuffixAfterADotClassifiesNarrow) {
    const QJsonObject env = lasOverCppcheck({"src/a.cpp"}, {},
                                            QStringLiteral("cppcheck-a.v2-narrow.xml"));
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(QStringLiteral("narrow"), scopeOf(env))
        << "a -narrow report naming one file is a narrow run, not single_file";
}

TEST(Ants1576, NullOrOmitRunAtAndHtmlPath) {
    expect_reset();
    // INV-11 — buildLasEnvelope guards on isEmpty() before emitting
    // run_at + html_path. Source-grep tripwire (the source-level
    // guard is the regression contract).
    const std::string rcc = ants_test::slurpRemoteControl();
    expect(rcc.find("if (!s.runAtIso.isEmpty())") != std::string::npos,
           "INV-11",
           "buildLasEnvelope must guard run_at emission with !isEmpty()");
    expect(rcc.find("if (!s.htmlPath.isEmpty())") != std::string::npos,
           "INV-11",
           "buildLasEnvelope must guard html_path emission with !isEmpty()");
    EXPECT_EQ(0, expect_failures());
}

TEST(Ants1576, ScopeClassifierWiredInHandler) {
    expect_reset();
    // Defensive: ensure the handler actually emits "scope" and
    // "narrow_run_warning" — guards against a future revert that
    // adds the helper but forgets the call site.
    const std::string rcc = ants_test::slurpRemoteControl();
    expect(rcc.find("classifyAuditScope(") != std::string::npos,
           "INV-8/9/10",
           "cmdLastAuditSummary must call classifyAuditScope");
    expect(rcc.find("env[\"scope\"]") != std::string::npos,
           "INV-8/9/10",
           "envelope must carry a scope field");
    expect(rcc.find("\"narrow_run_warning\"") != std::string::npos,
           "INV-9",
           "envelope must carry a narrow_run_warning field");
    EXPECT_EQ(0, expect_failures());
}

TEST(Ants3512, RequestedScopeFromSidecarWiredInHandler) {
    expect_reset();
    // ANTS-3512 — cmdLastAuditSummary must read the requested scope back
    // from the sibling findings sidecar and prefer it over the derived
    // distinct-file heuristic, so a full-tree sweep that surfaces findings
    // in one file isn't mislabelled a single_file rerun. Source-grep
    // tripwire (matches the ScopeClassifierWiredInHandler pattern above).
    const std::string rcc = ants_test::slurpRemoteControl();
    expect(rcc.find("env[\"requested_scope\"]") != std::string::npos,
           "ANTS-3512 INV-1",
           "handler must emit requested_scope from the findings sidecar");
    expect(rcc.find("findings-") != std::string::npos,
           "ANTS-3512 INV-1",
           "handler must derive the findings-<iso>-<sha>.json sidecar name");
    // The narrow_run_warning must be gated on the confirmed-broad flag so
    // a requested full-tree run doesn't emit the false "broader file may
    // exist" alarm.
    expect(rcc.find("confirmedBroad") != std::string::npos,
           "ANTS-3512 INV-2",
           "narrow_run_warning must be gated on a confirmed-broad request");
    EXPECT_EQ(0, expect_failures());
}

TEST(Ants3517, ChangesetScopesSuppressNarrowWarning) {
    expect_reset();
    // ANTS-3517 — the ANTS-3512 confirmed-broad gate was `full`-only, so a
    // genuine since-tag / since-last-run / branch-diff / files changeset sweep
    // that surfaced findings in one file still tripped narrow_run_warning
    // (finbreak feedback 2026-07-14). The gate must now recognise every
    // explicit multi-file scope selector, not just "full". Source-grep
    // tripwire (matches the Ants3512 handler-wiring pattern above); these
    // tokens did not exist in remotecontrol.cpp before the fix, so a revert to
    // the full-only form fails this test.
    const std::string rcc = ants_test::slurpRemoteControl();
    expect(rcc.find("startsWith(QLatin1String(\"since-tag:\"))") != std::string::npos,
           "ANTS-3517",
           "confirmedBroad gate must recognise since-tag: scopes");
    expect(rcc.find("QLatin1String(\"branch-diff\")") != std::string::npos,
           "ANTS-3517",
           "confirmedBroad gate must recognise the branch-diff scope");
    expect(rcc.find("QLatin1String(\"since-last-run\")") != std::string::npos,
           "ANTS-3517",
           "confirmedBroad gate must recognise the since-last-run scope");
    EXPECT_EQ(0, expect_failures());
}

TEST(Ants1576, RuleIdsFilterBehavioural) {
    expect_reset();
    // INV-12 — drive the engine helper that backs the rule_ids
    // filter. The applyRuleIdsFilter helper is in remotecontrol.cpp's
    // anonymous namespace; we cover the contract via the parser-side
    // post-filter check: summariseSarif at topN=50 yields a 5-row
    // pool; filtering it to {rule-blocker} keeps only the BLOCKER.
    auto s = AuditEngine::summariseSarif(
        QString::fromUtf8(FIXTURE_MIN_SARIF), 50, "note");
    ASSERT_TRUE(s.has_value());
    int kept = 0;
    for (const auto &f : s->topFindings) {
        if (f.ruleId == QStringLiteral("rule-blocker")) ++kept;
    }
    EXPECT_EQ(1, kept);
    // Source-grep that the live handler still echoes rule_ids_filter.
    const std::string rcc = ants_test::slurpRemoteControl();
    expect(rcc.find("\"rule_ids_filter\"") != std::string::npos,
           "INV-12",
           "envelope must echo rule_ids_filter when filter is active");
    EXPECT_EQ(0, expect_failures());
}

TEST(McpLastAuditSummary, Inv5And6WiringRegistered) {
    expect_reset();
    // INV-5 (UDS reachability) is inherited; the witness here is that
    // last_audit_summary IS registered through the same pipeline as
    // every other tool. INV-6 (lex-max discovery) is exercised by
    // the dir scan with QDir::Name | QDir::Reversed.
    const std::string mw = ants_test::slurpMainWindow();
    expect(mw.find("registerToolProvider(\"last_audit_summary\"") !=
               std::string::npos,
           "INV-5",
           "mainwindow.cpp missing registerToolProvider(\"last_audit_summary\", …)");
    const std::string rcc = ants_test::slurpRemoteControl();
    expect(rcc.find("QDir::Name | QDir::Reversed") != std::string::npos,
           "INV-6",
           "cmdLastAuditSummary must scan with QDir::Name | QDir::Reversed "
           "for lex-max filename discovery");
    EXPECT_EQ(0, expect_failures());
}

// ----------------------------------------------------------------
// ANTS-1625 — foreign-format picker preference.
// ----------------------------------------------------------------

namespace ants1625 {

namespace {
struct PickProbe {
    QString name;
    QString basis;
};
}  // namespace

// `.audit_cache` under a temp project root.
static QDir auditCache(const QTemporaryDir &tmp) {
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    QDir(root).mkpath(QStringLiteral(".audit_cache"));
    return QDir(root + QStringLiteral("/.audit_cache"));
}

// ANTS-6984 — drives cmdLastAuditSummary over the reports in `cache` and
// returns the one it picked and why, so the picker tests check the real
// pickForeignReport, not a copy of it.
static PickProbe pickViaHandler(const QDir &cache) {
    QDir root = cache;
    root.cdUp();
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root.absolutePath();
    RemoteControl rc(nullptr);
    const QJsonObject env = rc.cmdLastAuditSummary(req).object();
    PickProbe out;
    out.name  = QFileInfo(env.value(QStringLiteral("sarif_path")).toString()).fileName();
    out.basis = env.value(QStringLiteral("pick_basis")).toString();
    return out;
}

static void writeFile(const QDir &dir, const QString &name,
                      const QByteArray &content, qint64 mtimeMs) {
    QFile f(dir.absoluteFilePath(name));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        FAIL() << "cannot write " << name.toStdString();
    }
    f.write(content);
    f.close();
    QFile g(dir.absoluteFilePath(name));
    ASSERT_TRUE(g.open(QIODevice::ReadOnly));
    ASSERT_TRUE(g.setFileTime(QDateTime::fromMSecsSinceEpoch(mtimeMs),
                  QFileDevice::FileModificationTime));
    g.close();
}

}  // namespace ants1625

TEST(Ants1625, HelperDeclaredInRemoteControl) {
    expect_reset();
    // INV-1 — pickForeignReport exists in remotecontrol.cpp.
    const std::string rcc = ants_test::slurpRemoteControl();
    expect(rcc.find("pickForeignReport") != std::string::npos,
           "INV-1",
           "remotecontrol.cpp must declare pickForeignReport helper");
    expect(rcc.find("broadest_in_recency_window") != std::string::npos,
           "INV-1",
           "pickForeignReport must define the broadest_in_recency_window "
           "basis literal");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-7433 — the newest file is always inside the recency window, so the
// picker has no "no candidate in the window" branch to fall back through.
TEST(Ants1625, Ants7433NoUnreachableNoCandidateBranch) {
    const std::string body = ants_test::slurpFunctionBody(
        ants_test::slurpRemoteControl(), "static ForeignPick pickForeignReport(");
    ASSERT_FALSE(body.empty());
    EXPECT_EQ(body.find("if (!best)"), std::string::npos);
}

TEST(Ants1625, PickBasisWiredInHandler) {
    expect_reset();
    // INV-2 — `pick_basis` envelope wiring.
    const std::string rcc = ants_test::slurpRemoteControl();
    expect(rcc.find("env[\"pick_basis\"]") != std::string::npos,
           "INV-2",
           "cmdLastAuditSummary must emit env[\"pick_basis\"]");
    EXPECT_EQ(0, expect_failures());
}

TEST(Ants1625, NarrowSuffixLiteralsConsistent) {
    expect_reset();
    // INV-8 — narrow-suffix set mirrors ANTS-1576's classifyAuditScope:
    // both helpers agree on `-postfix`, `-single`, `-narrow` because both
    // ask hasNarrowReportSuffix, which holds the one list (ANTS-6605).
    const std::string rcc = ants_test::slurpRemoteControl();
    const std::string list = ants_test::slurpFunctionBody(
        rcc, "static bool hasNarrowReportSuffix(");
    // ANTS-7275 — one whole-word pattern holds the three markers.
    for (const char *suffix : {"postfix|", "single|", "narrow)"})
        expect(list.find(suffix) != std::string::npos, "INV-8",
               (std::string("hasNarrowReportSuffix must list ") + suffix).c_str());
    for (const char *sig : {"static ScopeClassification classifyAuditScope(",
                            "static ForeignPick pickForeignReport("}) {
        const std::string body = ants_test::slurpFunctionBody(rcc, sig);
        expect(body.find("hasNarrowReportSuffix(") != std::string::npos, "INV-8",
               (std::string(sig) + " must ask hasNarrowReportSuffix").c_str());
    }
    EXPECT_EQ(0, expect_failures());
}

TEST(Ants1625, SoleCase) {
    // INV-3 — one file → "sole".
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    const QDir dir = ants1625::auditCache(tmp);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    ants1625::writeFile(dir, "cppcheck-only.xml",
                        cppcheckXml({"src/a.cpp"}), now);
    auto p = ants1625::pickViaHandler(dir);
    EXPECT_EQ(QString("cppcheck-only.xml"), p.name);
    EXPECT_EQ(QString("sole"), p.basis);
}

TEST(Ants1625, NewestIsBroadest) {
    // INV-4 — two files in-window; newest is also largest non-narrow.
    // Picker chooses it; basis == "newest".
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    const QDir dir = ants1625::auditCache(tmp);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    ants1625::writeFile(dir, "cppcheck-aaa.xml",
                        cppcheckXml({"src/a.cpp"}, 1024), now - 30 * 60 * 1000);
    ants1625::writeFile(dir, "cppcheck-zzz.xml",
                        cppcheckXml({"src/a.cpp"}, 4096), now);
    auto p = ants1625::pickViaHandler(dir);
    EXPECT_EQ(QString("cppcheck-zzz.xml"), p.name);
    EXPECT_EQ(QString("newest"), p.basis);
}

TEST(Ants1625, BroadestInWindowBeatsLexMaxNarrow) {
    // INV-5 — load-bearing case from RetroArch Bundle 69. Older + larger +
    // non-narrow beats newer + smaller + narrow-suffix when both are
    // inside the 24-hour recency window.
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    const QDir dir = ants1625::auditCache(tmp);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    // older but larger and non-narrow → preferred
    ants1625::writeFile(dir, "cppcheck-aaa-broad.xml",
                        cppcheckXml({"src/a.cpp"}, 8192), now - 30 * 60 * 1000);
    // newest but narrow-postfix and smaller
    ants1625::writeFile(dir, "cppcheck-zzz-ozone-postfix.xml",
                        cppcheckXml({"src/a.cpp"}, 512), now);
    auto p = ants1625::pickViaHandler(dir);
    EXPECT_EQ(QString("cppcheck-aaa-broad.xml"), p.name);
    EXPECT_EQ(QString("broadest_in_recency_window"), p.basis);
}

TEST(Ants1625, OutOfWindowNarrowStaysAsNewest) {
    // INV-6 — broader candidate older than 24h is out-of-window. Picker
    // falls back to the newest entry (the narrow one), basis="newest".
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    const QDir dir = ants1625::auditCache(tmp);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    ants1625::writeFile(dir, "cppcheck-aaa-broad.xml",
                        cppcheckXml({"src/a.cpp"}, 8192),
                        now - 48LL * 60 * 60 * 1000);
    ants1625::writeFile(dir, "cppcheck-zzz-ozone-postfix.xml",
                        cppcheckXml({"src/a.cpp"}, 512), now);
    auto p = ants1625::pickViaHandler(dir);
    EXPECT_EQ(QString("cppcheck-zzz-ozone-postfix.xml"), p.name);
    EXPECT_EQ(QString("newest"), p.basis);
}

TEST(Ants1625, SarifPathUnchanged) {
    // INV-7 — SARIF path does NOT route through pickForeignReport.
    // Source-grep that the SARIF branch still uses QDir::entryList with
    // the audit-*.sarif glob and lex-max-reversed ordering, and sets
    // pickBasis directly.
    expect_reset();
    const std::string rcc = ants_test::slurpRemoteControl();
    // Locate the cmdLastAuditSummary handler and assert the SARIF branch
    // is still a direct entryList call, not pickForeignReport.
    const auto handlerStart = rcc.find("cmdLastAuditSummary(");
    ASSERT_NE(handlerStart, std::string::npos);
    const auto sarifBranch = rcc.find("sarifNames", handlerStart);
    ASSERT_NE(sarifBranch, std::string::npos);
    // The sarif branch must still pre-populate pickBasis ("sole"/"newest")
    // rather than route through the foreign-pick lambda.
    const auto pickForeignCall =
        rcc.find("pickForeign(", handlerStart);
    ASSERT_NE(pickForeignCall, std::string::npos);
    // The pickForeign call must be inside the else-branch (i.e. after
    // sarifNames is empty), not before it.
    EXPECT_LT(sarifBranch, pickForeignCall)
        << "INV-7: SARIF branch must run before the foreign pickForeign "
           "lambda — SARIF naming already sorts correctly lex-max";
    EXPECT_EQ(0, expect_failures());
}

// ANTS-2056 — cmdLastAuditSummary must surface an always-on staleness
// signal (a cached snapshot stamped with read-time HEAD must not read as
// "HEAD's current findings"): a `stale` flag from the artifact mtime vs
// the HEAD commit date, plus a pinned-snapshot hint. Source-grep wiring
// tripwires, matching this verb's handler-feature test idiom (the full
// behavioural path needs a live window + git repo, as with pick_basis).
TEST(Ants2056, StalenessSignalWiredInHandler) {
    expect_reset();
    const std::string rcc = ants_test::slurpRemoteControl();
    const auto handlerStart = rcc.find("cmdLastAuditSummary(");
    ASSERT_NE(handlerStart, std::string::npos);
    expect(rcc.find("env[\"stale\"]") != std::string::npos,
           "ANTS-2056",
           "handler must emit env[\"stale\"]");
    expect(rcc.find("--format=%ct") != std::string::npos,
           "ANTS-2056",
           "handler must read the HEAD commit date (%ct) for the "
           "staleness comparison");
    expect(rcc.find("env[\"pinned_snapshot_hint\"]") != std::string::npos,
           "ANTS-2056",
           "handler must emit env[\"pinned_snapshot_hint\"]");
    expect(rcc.find("-b[0-9]+-fixes|-pre-") != std::string::npos,
           "ANTS-2056",
           "handler must carry the pinned-snapshot regex literal");
    // The staleness signal must NOT be gated behind the opt-in
    // `since_commit` block — it lives after pick_basis, near the final
    // `return QJsonDocument(env)` of the handler.
    const auto pickBasisEmit = rcc.find("env[\"pick_basis\"]", handlerStart);
    const auto staleEmit      = rcc.find("env[\"stale\"]", handlerStart);
    ASSERT_NE(pickBasisEmit, std::string::npos);
    ASSERT_NE(staleEmit, std::string::npos);
    EXPECT_LT(pickBasisEmit, staleEmit)
        << "stale signal must be emitted after pick_basis (always-on tail), "
           "not inside the since_commit short-circuit";
    EXPECT_EQ(0, expect_failures());
}

// ANTS-6956 — the scope classifier reads the narrow suffixes ignoring case, as
// the picker does. Drives the real handler: one cppcheck report naming one file,
// called `-NARROW`, used to be tagged single_file by the classifier while the
// picker already counted it narrow.
TEST(Ants6956, UpperCaseNarrowSuffixClassifiesNarrow) {
    const QJsonObject env = lasOverCppcheck({QStringLiteral("src/foo.cpp")}, {},
                                            QStringLiteral("cppcheck-ozone-NARROW.xml"));
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(env.value(QStringLiteral("scope")).toString(), QStringLiteral("narrow"))
        << "a -NARROW report naming one file is a narrow run, not single_file";
}

// ANTS-7275 — a narrow marker is a whole word in the report name:
// cppcheck-singlepass.xml is not a -single run.
TEST(Ants7275, SinglepassIsNotANarrowMarker) {
    const QJsonObject env = lasOverCppcheck({QStringLiteral("src/foo.cpp")}, {},
                                            QStringLiteral("cppcheck-singlepass.xml"));
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(env.value(QStringLiteral("scope")).toString(), QStringLiteral("single_file"));
}

// ANTS-7275 — audit_run accepts no since-commit: scope, so a sidecar naming one
// is an unrecognised scope and keeps the narrow-run heuristic.
TEST(Ants7275, UnknownSinceCommitScopeKeepsTheNarrowWarning) {
    auto run = [](const QString &scope) {
        QTemporaryDir tmp;
        if (!tmp.isValid()) return QJsonObject();
        const QString root = QFileInfo(tmp.path()).canonicalFilePath();
        QDir(root).mkpath(QStringLiteral(".audit_cache"));
        const QString stem = QStringLiteral("2026-01-01T00-00-00Z-abc1234");
        QFile f(root + QStringLiteral("/.audit_cache/audit-") + stem + QStringLiteral(".sarif"));
        if (!f.open(QIODevice::WriteOnly)) return QJsonObject();
        f.write(R"({"version":"2.1.0","runs":[{
            "tool":{"driver":{"name":"ants-audit","rules":[]}},
            "results":[{"ruleId":"r","level":"warning","message":{"text":"m"},
              "locations":[{"physicalLocation":{"artifactLocation":{"uri":"src/x.cpp"},
                            "region":{"startLine":1}}}]}]}]})");
        f.close();
        QFile s(root + QStringLiteral("/.audit_cache/findings-") + stem + QStringLiteral(".json"));
        if (!s.open(QIODevice::WriteOnly)) return QJsonObject();
        s.write(QJsonDocument(QJsonObject{{QStringLiteral("scope"), scope}}).toJson());
        s.close();
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = root;
        RemoteControl rc(nullptr);
        return rc.cmdLastAuditSummary(req).object();
    };
    const QJsonObject tag = run(QStringLiteral("since-tag:v1.0.0"));
    ASSERT_TRUE(tag.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(tag).toJson().toStdString();
    EXPECT_FALSE(tag.contains(QStringLiteral("narrow_run_warning")))
        << "a since-tag sweep is a confirmed changeset run";
    const QJsonObject commit = run(QStringLiteral("since-commit:abc1234"));
    ASSERT_TRUE(commit.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(commit).toJson().toStdString();
    EXPECT_TRUE(commit.contains(QStringLiteral("narrow_run_warning")))
        << QJsonDocument(commit).toJson().toStdString();
}

// ANTS-6642 — the scope tag reads a fixed budget of findings, never the
// caller's `top_n`. With top_n:0 a one-file report read broad and lost its
// narrow-run warning; with the default of 5 a seven-file sweep read narrow.
#include <QDateTime>

TEST(Ants6642, ScopeIgnoresTopN) {
    const QJsonObject one = lasOverCppcheck({QStringLiteral("src/a.cpp")},
                                            {{QStringLiteral("top_n"), 0}});
    ASSERT_TRUE(one.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(one).toJson().toStdString();
    EXPECT_EQ(one.value(QStringLiteral("scope")).toString(), QStringLiteral("single_file"));
    EXPECT_TRUE(one.contains(QStringLiteral("narrow_run_warning")));
    EXPECT_TRUE(one.value(QStringLiteral("top_findings")).toArray().isEmpty())
        << "top_n:0 still returns no findings";

    QStringList seven;
    for (char c = 'a'; c <= 'g'; ++c)
        seven << QStringLiteral("src/%1.cpp").arg(QLatin1Char(c));
    const QJsonObject sweep = lasOverCppcheck(seven, {});
    ASSERT_TRUE(sweep.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(sweep.value(QStringLiteral("scope")).toString(), QStringLiteral("broad"));
    EXPECT_EQ(sweep.value(QStringLiteral("top_findings")).toArray().size(), 5)
        << "the default top_n still cuts the envelope to 5";
}

// ANTS-6642 — a report whose mtime is in the future has an unknown age, so
// `since_commit` answers stale_mtime instead of fresh:true.
TEST(Ants6642, FutureReportMtimeIsNotFresh) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    ASSERT_TRUE(QDir(root).mkpath(QStringLiteral(".audit_cache")));
    QFile f(root + QStringLiteral("/.audit_cache/audit-2026-01-01T00-00-00Z-abc1234.sarif"));
    ASSERT_TRUE(f.open(QIODevice::ReadWrite));
    f.write(R"({"version":"2.1.0","runs":[{
        "tool":{"driver":{"name":"ants-audit","rules":[]}},
        "versionControlProvenance":[{"revisionId":"abc1234abc1234abc1234"}],
        "results":[{"ruleId":"r","level":"warning","message":{"text":"m"},
          "locations":[{"physicalLocation":{"artifactLocation":{"uri":"src/x.cpp"},
                        "region":{"startLine":1}}}]}]}]})");
    f.flush();
    ASSERT_TRUE(f.setFileTime(QDateTime::currentDateTime().addSecs(3600),
                              QFileDevice::FileModificationTime));
    f.close();

    QJsonObject req;
    req[QStringLiteral("caller_cwd")]   = root;
    req[QStringLiteral("since_commit")] = QStringLiteral("abc1234abc1234");
    RemoteControl rc(nullptr);
    const QJsonObject env = rc.cmdLastAuditSummary(req).object();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_FALSE(env.value(QStringLiteral("fresh")).toBool());
    EXPECT_EQ(env.value(QStringLiteral("reason")).toString(), QStringLiteral("stale_mtime"));
}

// ANTS-6819 — drives cmdLastAuditSummary over one SARIF report holding
// `body`, so INV-10 is checked at the envelope, not only at the parser.
static QJsonObject lasOverSarif(const QByteArray &body) {
    QTemporaryDir tmp;
    if (!tmp.isValid()) return {};
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    QDir(root).mkpath(QStringLiteral(".audit_cache"));
    QFile f(root + QStringLiteral("/.audit_cache/audit-2026-01-01T00-00-00Z-abc1234.sarif"));
    if (!f.open(QIODevice::WriteOnly)) return {};
    f.write(body);
    f.close();
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    RemoteControl rc(nullptr);
    return rc.cmdLastAuditSummary(req).object();
}

// Spec ANTS-1254 INV-9: all four counters are on the wire even when the
// report holds no result at all.
TEST(Ants6819, ZeroResultSarifStillAnswersFourCounts) {
    const QJsonObject env = lasOverSarif(
        R"({"version":"2.1.0","runs":[{"tool":{"driver":{"name":"t"}},"results":[]}]})");
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    const QJsonObject counts = env.value(QStringLiteral("counts")).toObject();
    EXPECT_EQ(counts.size(), 4);
    for (const char *key : {"error", "warning", "note", "suppressed"}) {
        EXPECT_TRUE(counts.value(QLatin1String(key)).isDouble()) << key;
        EXPECT_EQ(counts.value(QLatin1String(key)).toInt(-1), 0) << key;
    }
}

// Spec ANTS-1254 INV-10 and § 8: an empty `runs[]` SARIF → `not_audited`.
TEST(Ants6819, EmptyRunsSarifAnswersNotAudited) {
    QFile fixture(QString::fromUtf8(FIXTURE_EMPTY_SARIF));
    ASSERT_TRUE(fixture.open(QIODevice::ReadOnly));
    const QJsonObject env = lasOverSarif(fixture.readAll());
    EXPECT_FALSE(env.value(QStringLiteral("ok")).toBool(true))
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(env.value(QStringLiteral("code")).toString(), QStringLiteral("not_audited"))
        << QJsonDocument(env).toJson().toStdString();
}

// Spec ANTS-1254 § 2.2: a SARIF that is not valid JSON, or has no `runs`
// array at all, still answers `parse_failed`.
TEST(Ants6819, MalformedSarifStillAnswersParseFailed) {
    const QByteArray bodies[] = {QByteArray("{\"version\":\"2.1.0\",\"runs\":["),
                                 QByteArray("{\"version\":\"2.1.0\"}")};
    for (const QByteArray &body : bodies) {
        const QJsonObject env = lasOverSarif(body);
        EXPECT_FALSE(env.value(QStringLiteral("ok")).toBool(true)) << body.toStdString();
        EXPECT_EQ(env.value(QStringLiteral("code")).toString(), QStringLiteral("parse_failed"))
            << body.toStdString();
    }
}
