// Feature-conformance test for the 2026-05-19 test_audit MCP fold-in
// bundle: ANTS-1615 (fold_in headline accept-or-refuse),
// ANTS-1616 (pre-pass regex widening to C/C++/Qt smells),
// ANTS-1617 (synthesise parser recognises heading-finding and
// `## Findings (JSON)` shapes).

#include <gtest/gtest.h>

#include "testauditengine.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>
#include <QTextStream>

namespace {

bool writeFile(const QString &path, const QString &body) {
    QFileInfo fi(path);
    QDir().mkpath(fi.absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    QTextStream ts(&f); ts << body;
    return true;
}

// Build a minimal ROADMAP + counter so foldIn() can write into a real
// project. The release-heading regex requires either a `(target: YYYY-N)`
// in-flight marker or a `\d+\.\d+\s*—` shipped heading.
void scaffoldRoadmap(const QString &root) {
    const QString rm =
        QStringLiteral("# Test ROADMAP\n\n"
                       "## 0.7.99 — bundle audit (target: 2026-05)\n\n"
                       "Existing body.\n");
    writeFile(root + "/ROADMAP.md", rm);
    writeFile(root + "/.roadmap-counter", QStringLiteral("100\n"));
}

QJsonObject mkActionable(const QString &headlineField,
                         const QString &headlineValue,
                         const QString &file = QStringLiteral("tests/x.cpp"),
                         int line = 42) {
    QJsonObject o;
    o["dimension"] = "flakiness";
    o["severity"]  = "HIGH";
    o["file"]      = file;
    o["line"]      = line;
    o["fix"]       = "Use a virtual clock";
    if (!headlineField.isEmpty()) o[headlineField] = headlineValue;
    return o;
}

}  // namespace

// ── ANTS-1615 ────────────────────────────────────────────────────────

TEST(TestAuditBundle201926519, Ants1615RefusesEmptyHeadline) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    scaffoldRoadmap(tmp.path());

    TestAuditEngine::FoldInRequest req;
    req.callerCwd = tmp.path();
    req.framework = "ctest";
    QJsonArray arr;
    arr.append(mkActionable(QString(), QString()));  // no headline field
    req.actionable = arr;

    const auto r = TestAuditEngine::foldIn(req);
    EXPECT_FALSE(r.ok);
    EXPECT_EQ(r.code, QStringLiteral("bad_actionable"));
    EXPECT_TRUE(r.error.contains(QStringLiteral("headline")));
    EXPECT_TRUE(r.error.contains(QStringLiteral("summary")));
    EXPECT_TRUE(r.error.contains(QStringLiteral("claim")));
}

TEST(TestAuditBundle201926519, Ants1615AcceptsHeadlineField) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    scaffoldRoadmap(tmp.path());

    TestAuditEngine::FoldInRequest req;
    req.callerCwd = tmp.path();
    req.framework = "ctest";
    QJsonArray arr;
    arr.append(mkActionable("headline", "Sleep call in flaky test"));
    req.actionable = arr;

    const auto r = TestAuditEngine::foldIn(req);
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_TRUE(r.block.contains(QStringLiteral("Sleep call in flaky test")));
    // No empty `**.**` rendering.
    EXPECT_FALSE(r.block.contains(QStringLiteral("**.**")));
}

// ANTS-6655 — a caller-supplied field is one line in ROADMAP.md: a newline
// in `fix` or the headline wrote a `## ` heading of its own.
TEST(TestAuditBundle201926519, Ants6655FieldsCannotInjectLines) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    scaffoldRoadmap(tmp.path());

    TestAuditEngine::FoldInRequest req;
    req.callerCwd = tmp.path();
    req.framework = "ctest\n## 9.9.9 — injected framework";
    QJsonObject o = mkActionable("headline", "Sleep\n## 9.9.9 — injected headline");
    o["fix"] = "Use a clock\n## 9.9.9 — injected fix";
    QJsonArray arr;
    arr.append(o);
    req.actionable = arr;

    const auto r = TestAuditEngine::foldIn(req);
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_FALSE(r.block.contains(QStringLiteral("\n## ")))
        << r.block.toStdString();
    EXPECT_TRUE(r.block.contains(QStringLiteral("  - Fix: Use a clock ## 9.9.9")))
        << r.block.toStdString();
}

TEST(TestAuditBundle201926519, Ants1615AcceptsSummaryFallback) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    scaffoldRoadmap(tmp.path());

    TestAuditEngine::FoldInRequest req;
    req.callerCwd = tmp.path();
    QJsonArray arr;
    arr.append(mkActionable("summary", "Summary text fallback"));
    req.actionable = arr;

    const auto r = TestAuditEngine::foldIn(req);
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_TRUE(r.block.contains(QStringLiteral("Summary text fallback")));
}

TEST(TestAuditBundle201926519, Ants1615AcceptsClaimFallback) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    scaffoldRoadmap(tmp.path());

    TestAuditEngine::FoldInRequest req;
    req.callerCwd = tmp.path();
    QJsonArray arr;
    arr.append(mkActionable("claim", "Claim text fallback"));
    req.actionable = arr;

    const auto r = TestAuditEngine::foldIn(req);
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_TRUE(r.block.contains(QStringLiteral("Claim text fallback")));
}

TEST(TestAuditBundle201926519, Ants1615TruncatesLongHeadline) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    scaffoldRoadmap(tmp.path());

    TestAuditEngine::FoldInRequest req;
    req.callerCwd = tmp.path();
    QJsonArray arr;
    const QString longText = QString(200, QChar('A'));
    arr.append(mkActionable("headline", longText));
    req.actionable = arr;

    const auto r = TestAuditEngine::foldIn(req);
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    // The bullet should carry the truncated form with the ellipsis
    // marker, not the full 200-char headline.
    const QString cut = QString(120, QChar('A')) + QString::fromUtf8(" \xE2\x80\xA6.**");
    EXPECT_TRUE(r.block.contains(cut)) << r.block.toStdString();
    EXPECT_FALSE(r.block.contains(QString(121, QChar('A')))) << r.block.toStdString();
}

// ── ANTS-1616 ────────────────────────────────────────────────────────
//
// The pre-pass pattern set must hit common C/C++/Qt test smells; v1
// was Python-only and produced a 0-hit rate. We exercise the public
// `partition` entry by laying down a tiny ctest fixture.

TEST(TestAuditBundle201926519, Ants1616PrePassHitsCppQtSmells) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    // Set up a ctest framework signal so detectFramework picks "ctest".
    writeFile(tmp.path() + "/CMakeLists.txt",
              QStringLiteral("project(t)\nenable_testing()\n"));
    // Test fixture pattern: ctest's test globs include
    // `tests/**/test_*.cpp` and `tests/**/test_*.py`.
    writeFile(tmp.path() + "/tests/test_smells.cpp",
              QStringLiteral(
                  "#include <thread>\n"
                  "#include <cstdlib>\n"
                  "#include <cstdio>\n"
                  "void f() {\n"
                  "    QThread::msleep(100);\n"
                  "    std::this_thread::sleep_for(std::chrono::seconds(1));\n"
                  "    std::exit(2);\n"
                  "    std::fprintf(stderr, \"FAIL: oops\\n\");\n"
                  "    qputenv(\"XDG_CONFIG_HOME\", \"/tmp\");\n"
                  "}\n"));

    TestAuditEngine::PartitionRequest preq;
    preq.callerCwd = tmp.path();
    preq.scope = QStringLiteral("auto");
    preq.dimensions = QStringLiteral("auto");
    preq.chunkSize = 12;

    const auto pr = TestAuditEngine::partition(preq);
    ASSERT_TRUE(pr.ok) << pr.error.toStdString();
    ASSERT_FALSE(pr.chunks.isEmpty());

    // Walk every chunk's findings, accumulating pattern_ids hit.
    QStringList hitPatternIds;
    for (const auto &c : pr.chunks) {
        const QJsonArray arr = pr.prePassFindingsByChunk.value(c.id);
        for (const QJsonValue &v : arr) {
            hitPatternIds.append(v.toObject()
                .value(QStringLiteral("pattern_id")).toString());
        }
    }
    // Expect at least these 5 from the widened set.
    EXPECT_TRUE(hitPatternIds.contains("qt_msleep"))
        << "hit ids: " << hitPatternIds.join(",").toStdString();
    EXPECT_TRUE(hitPatternIds.contains("cpp_sleep_for"));
    EXPECT_TRUE(hitPatternIds.contains("cpp_exit"));
    EXPECT_TRUE(hitPatternIds.contains("stderr_fail_print"));
    EXPECT_TRUE(hitPatternIds.contains("qputenv_call"));
}

// ANTS-7305 (MCP-14) — a CMake project registers shell and Python scripts with
// add_test as well as compiled tests; the partition lists them. A helper
// script that is not named as a test stays out.
TEST(TestAuditBundle201926519, Ants7305CtestListsRegisteredScripts) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path() + "/CMakeLists.txt",
              QStringLiteral("project(t)\nenable_testing()\n"));
    writeFile(tmp.path() + "/tests/test_a.cpp", QStringLiteral("int a;\n"));
    writeFile(tmp.path() + "/tests/features/hooks/test_hooks.sh", QStringLiteral("exit 0\n"));
    writeFile(tmp.path() + "/tests/audit_self_test.sh", QStringLiteral("exit 0\n"));
    writeFile(tmp.path() + "/tests/features/pins/test_pins.py", QStringLiteral("pass\n"));
    writeFile(tmp.path() + "/tests/features/pins/helper.sh", QStringLiteral("exit 0\n"));

    TestAuditEngine::PartitionRequest preq;
    preq.callerCwd = tmp.path();
    preq.scope = QStringLiteral("auto");
    preq.dimensions = QStringLiteral("auto");
    const auto pr = TestAuditEngine::partition(preq);
    ASSERT_TRUE(pr.ok) << pr.error.toStdString();

    QStringList listed;
    for (const auto &c : pr.chunks)
        for (const QString &p : c.paths)
            listed << QDir(tmp.path()).relativeFilePath(p);
    listed.sort();
    EXPECT_EQ(listed, (QStringList{"tests/audit_self_test.sh",
                                   "tests/features/hooks/test_hooks.sh",
                                   "tests/features/pins/test_pins.py",
                                   "tests/test_a.cpp"}))
        << listed.join(",").toStdString();
}

// ANTS-7305 (MCP-14) — a chunk holds about 96 KiB of tests: two 40 KiB files
// share one, and a third still starts the next (ANTS-4113's bound holds).
TEST(TestAuditBundle201926519, Ants7305ChunkHoldsTwoMidSizeFiles) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path() + "/CMakeLists.txt",
              QStringLiteral("project(t)\nenable_testing()\n"));
    const QString body = QString(40 * 1024, QLatin1Char('x'));
    for (const char *n : {"a", "b", "c"})
        writeFile(tmp.path() + QStringLiteral("/tests/test_%1.cpp").arg(QLatin1String(n)), body);

    TestAuditEngine::PartitionRequest preq;
    preq.callerCwd = tmp.path();
    preq.scope = QStringLiteral("auto");
    preq.dimensions = QStringLiteral("auto");
    const auto pr = TestAuditEngine::partition(preq);
    ASSERT_TRUE(pr.ok) << pr.error.toStdString();
    ASSERT_EQ(pr.chunks.size(), 2);
    EXPECT_EQ(pr.chunks.at(0).paths.size(), 2);
    EXPECT_EQ(pr.chunks.at(1).paths.size(), 1);
}

// ANTS-7814, ANTS-7839 — the byte budget is the caller's to set: three
// 40 KiB files fill one chunk under a 128 KiB budget and three under the
// minimum, the default still closes one chunk on bytes and says so, a chunk
// closed by its file count is not counted as the budget's, and the budget is
// clamped to its bounds.
TEST(TestAuditBundle201926519, Ants7814ChunkByteBudgetIsTheCallers) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path() + "/CMakeLists.txt",
              QStringLiteral("project(t)\nenable_testing()\n"));
    const QString body = QString(40 * 1024, QLatin1Char('x'));
    for (const char *n : {"a", "b", "c"})
        writeFile(tmp.path() + QStringLiteral("/tests/test_%1.cpp").arg(QLatin1String(n)), body);

    TestAuditEngine::PartitionRequest preq;
    preq.callerCwd = tmp.path();
    preq.scope = QStringLiteral("auto");
    preq.dimensions = QStringLiteral("auto");
    preq.prePass = false;

    const auto def = TestAuditEngine::partition(preq);
    ASSERT_TRUE(def.ok) << def.error.toStdString();
    EXPECT_EQ(def.chunks.size(), 2);
    EXPECT_EQ(def.chunkByteBudget, TestAuditEngine::kChunkByteBudgetDefault);
    EXPECT_EQ(def.chunksClosedByBytes, 1);

    preq.chunkByteBudget = 128 * 1024;
    const auto big = TestAuditEngine::partition(preq);
    ASSERT_TRUE(big.ok) << big.error.toStdString();
    ASSERT_EQ(big.chunks.size(), 1);
    EXPECT_EQ(big.chunks.at(0).paths.size(), 3);
    EXPECT_EQ(big.chunkByteBudget, 128 * 1024);
    EXPECT_EQ(big.chunksClosedByBytes, 0);
    // Another packing of the same files is another cached partition: it
    // must not replace the one a holder of def's token still briefs from.
    EXPECT_NE(big.partitionToken, def.partitionToken);

    preq.chunkByteBudget = 1;
    const auto low = TestAuditEngine::partition(preq);
    ASSERT_TRUE(low.ok) << low.error.toStdString();
    EXPECT_EQ(low.chunkByteBudget, TestAuditEngine::kChunkByteBudgetMin);
    EXPECT_EQ(low.chunks.size(), 3);
    EXPECT_EQ(low.chunksClosedByBytes, 2);

    preq.chunkByteBudget = qint64(1) << 40;
    const auto high = TestAuditEngine::partition(preq);
    ASSERT_TRUE(high.ok) << high.error.toStdString();
    EXPECT_EQ(high.chunkByteBudget, TestAuditEngine::kChunkByteBudgetMax);

    // Two more small files: under the minimum chunk_size the file count
    // closes the first chunk, and the budget is not blamed for it.
    for (const char *n : {"d", "e"})
        writeFile(tmp.path() + QStringLiteral("/tests/test_%1.cpp").arg(QLatin1String(n)),
                  QStringLiteral("int x;\n"));
    preq.chunkSize = TestAuditEngine::kChunkSizeMin;
    const auto byCount = TestAuditEngine::partition(preq);
    ASSERT_TRUE(byCount.ok) << byCount.error.toStdString();
    EXPECT_EQ(byCount.chunks.size(), 2);
    EXPECT_EQ(byCount.chunksClosedByBytes, 0);
}

// ANTS-7284 (LD698) — a raw string whose body ends in ')' closes, and so does
// one where a ')' restarts a partial delimiter match; the hit after each is
// still scanned.
TEST(TestAuditBundle201926519, Ants7284RawStringEndingInParenCloses) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path() + "/CMakeLists.txt",
              QStringLiteral("project(t)\nenable_testing()\n"));
    writeFile(tmp.path() + "/tests/test_paren.cpp",
              QStringLiteral("void f() {\n"
                             "    auto a = R\"(f(x))\";\n"
                             "    QThread::msleep(100);\n"
                             "}\n"));
    writeFile(tmp.path() + "/tests/test_delim.cpp",
              QStringLiteral("void g() {\n"
                             "    auto b = R\"ab(x)a)ab\";\n"
                             "    std::exit(2);\n"
                             "}\n"));

    TestAuditEngine::PartitionRequest preq;
    preq.callerCwd = tmp.path();
    preq.scope = QStringLiteral("auto");
    preq.dimensions = QStringLiteral("auto");
    const auto pr = TestAuditEngine::partition(preq);
    ASSERT_TRUE(pr.ok) << pr.error.toStdString();

    QStringList hits;
    for (const auto &c : pr.chunks)
        for (const QJsonValue &v : pr.prePassFindingsByChunk.value(c.id))
            hits << v.toObject().value(QStringLiteral("pattern_id")).toString();
    EXPECT_TRUE(hits.contains("qt_msleep"))
        << "R\"(f(x))\" left the rest of the file blanked; hits: "
        << hits.join(",").toStdString();
    EXPECT_TRUE(hits.contains("cpp_exit"))
        << "R\"ab(x)a)ab\" left the rest of the file blanked; hits: "
        << hits.join(",").toStdString();
}

// ANTS-6901 — pytest's monkeypatch.setenv undoes itself at teardown, so
// setenv_call skips it; a bare os.putenv still leaks and still hits.
TEST(TestAuditBundle201926519, Ants6901SetenvSkipsPytestMonkeypatch) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path() + "/pytest.ini", QStringLiteral("[pytest]\n"));
    writeFile(tmp.path() + "/tests/test_env.py",
              QStringLiteral(
                  "def test_env(monkeypatch):\n"
                  "    monkeypatch.setenv(\"HOME\", \"/x\")\n"
                  "    monkeypatch.delenv(\"PATH\")\n"
                  "    os.putenv(\"LEAK\", \"1\")\n"));

    TestAuditEngine::PartitionRequest preq;
    preq.callerCwd = tmp.path();
    preq.scope = QStringLiteral("auto");
    preq.dimensions = QStringLiteral("auto");
    preq.chunkSize = 12;

    const auto pr = TestAuditEngine::partition(preq);
    ASSERT_TRUE(pr.ok) << pr.error.toStdString();
    ASSERT_FALSE(pr.chunks.isEmpty());

    QList<int> setenvLines;
    for (const auto &c : pr.chunks) {
        for (const QJsonValue &v : pr.prePassFindingsByChunk.value(c.id)) {
            const QJsonObject o = v.toObject();
            if (o.value(QStringLiteral("pattern_id")).toString()
                == QStringLiteral("setenv_call"))
                setenvLines.append(o.value(QStringLiteral("line")).toInt());
        }
    }
    EXPECT_EQ(setenvLines, QList<int>{4});
}

// ── ANTS-1617 ────────────────────────────────────────────────────────

TEST(TestAuditBundle201926519, Ants1617SynthRecognisesHeadingFindingForm) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    // synthesize() reads from a reports dir UNDER the project, so we
    // need both project root and reports subdir.
    const QString reportsDir = tmp.path() + "/reports";
    QDir().mkpath(reportsDir);

    // RetroDB convention: `### [SEV] dimension: <name> — <file>:<line>`.
    const QString c1 =
        QStringLiteral(
            "# c-001 report\n\n"
            "### [HIGH] dimension: flakiness — tests/a.cpp:12\n"
            "Body of finding 1.\n\n"
            "### [CRITICAL] dimension: security — tests/b.cpp:30\n"
            "Body of finding 2.\n\n"
            "### [MEDIUM] dimension: assertions — tests/c.cpp:8\n"
            "Body of finding 3.\n");
    writeFile(reportsDir + "/c-001.md", c1);

    TestAuditEngine::SynthRequest sreq;
    sreq.callerCwd = tmp.path();
    sreq.reportsDir = QStringLiteral("reports");
    sreq.mode = QStringLiteral("summary");
    // synthesize() requires a partitionToken from a partition() cache
    // hit. The pre-1617 path didn't gate on token presence for
    // reports-dir reads; we re-derive a token by calling partition()
    // first against the same caller_cwd.
    writeFile(tmp.path() + "/CMakeLists.txt",
              QStringLiteral("project(t)\nenable_testing()\n"));
    writeFile(tmp.path() + "/tests/test_a.cpp", QStringLiteral("int main(){}"));
    TestAuditEngine::PartitionRequest preq;
    preq.callerCwd = tmp.path();
    preq.scope = QStringLiteral("auto");
    preq.dimensions = QStringLiteral("auto");
    const auto pr = TestAuditEngine::partition(preq);
    ASSERT_TRUE(pr.ok) << pr.error.toStdString();
    sreq.partitionToken = pr.partitionToken;

    const auto sr = TestAuditEngine::synthesize(sreq);
    ASSERT_TRUE(sr.ok) << sr.error.toStdString();
    // severity_histograms must now have flakiness/HIGH, security/CRIT,
    // assertions/MEDIUM filled in (was {} pre-1617).
    EXPECT_TRUE(sr.severityHistograms.contains("flakiness"));
    EXPECT_TRUE(sr.severityHistograms.contains("security"));
    EXPECT_TRUE(sr.severityHistograms.contains("assertions"));
    EXPECT_EQ(sr.severityHistograms.value("flakiness")
                  .toObject().value("high").toInt(), 1);
    EXPECT_EQ(sr.severityHistograms.value("security")
                  .toObject().value("crit").toInt(), 1);
    EXPECT_EQ(sr.severityHistograms.value("assertions")
                  .toObject().value("med").toInt(), 1);
}

TEST(TestAuditBundle201926519, Ants1617SynthRecognisesFindingsJsonBlock) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString reportsDir = tmp.path() + "/reports";
    QDir().mkpath(reportsDir);

    // 3D Engine convention: `## Findings (JSON)` + fenced JSON array.
    const QString c1 =
        QStringLiteral(
            "# c-001 report\n\n"
            "Some prose.\n\n"
            "## Findings (JSON)\n"
            "```json\n"
            "[\n"
            "  {\"severity\":\"HIGH\",\"dimension\":\"isolation\","
            "\"file\":\"tests/a.cpp\",\"line\":3},\n"
            "  {\"severity\":\"LOW\",\"dimension\":\"verbosity\","
            "\"file\":\"tests/b.cpp\",\"line\":7}\n"
            "]\n"
            "```\n\n"
            // No "dimension" of its own: the section above it supplies it.
            "## assertions\n\n"
            "## Findings (JSON)\n"
            "```json\n"
            "[{\"severity\":\"MEDIUM\",\"file\":\"tests/c.cpp\",\"line\":9}]\n"
            "```\n");
    writeFile(reportsDir + "/c-001.md", c1);

    writeFile(tmp.path() + "/CMakeLists.txt",
              QStringLiteral("project(t)\nenable_testing()\n"));
    writeFile(tmp.path() + "/tests/test_a.cpp", QStringLiteral("int main(){}"));

    TestAuditEngine::PartitionRequest preq;
    preq.callerCwd = tmp.path();
    preq.scope = QStringLiteral("auto");
    preq.dimensions = QStringLiteral("auto");
    const auto pr = TestAuditEngine::partition(preq);
    ASSERT_TRUE(pr.ok) << pr.error.toStdString();

    TestAuditEngine::SynthRequest sreq;
    sreq.callerCwd = tmp.path();
    sreq.reportsDir = QStringLiteral("reports");
    sreq.mode = QStringLiteral("summary");
    sreq.partitionToken = pr.partitionToken;

    const auto sr = TestAuditEngine::synthesize(sreq);
    ASSERT_TRUE(sr.ok) << sr.error.toStdString();
    EXPECT_TRUE(sr.severityHistograms.contains("isolation"));
    EXPECT_TRUE(sr.severityHistograms.contains("verbosity"));
    EXPECT_EQ(sr.severityHistograms.value("assertions")
                  .toObject().value("med").toInt(), 1);
    EXPECT_EQ(sr.severityHistograms.value("isolation")
                  .toObject().value("high").toInt(), 1);
    EXPECT_EQ(sr.severityHistograms.value("verbosity")
                  .toObject().value("low").toInt(), 1);
}

// ── ANTS-1689 ────────────────────────────────────────────────────────
//
// Music_Production /test-audit 2026-05-19: chunk reports that emit prose
// markdown with inline `[SEVERITY]` tags (neither `- [SEV]` bullets,
// `### [SEV]` headings, nor a `## Findings (JSON)` block) came back as
// `0 findings` + empty severity_histograms. The last-resort inline
// fallback only fires when the structured passes found nothing, so it
// must not double-count the shapes ANTS-1617 already handles.
TEST(TestAuditBundle201926519, Ants1689SynthRecognisesInlineSeverityProse) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString reportsDir = tmp.path() + "/reports";
    QDir().mkpath(reportsDir);

    // Prose convention: dimension section header + findings written as
    // free-text lines carrying an inline `[HIGH]` / `[MEDIUM]` tag.
    const QString c1 =
        QStringLiteral(
            "# c-001 report\n\n"
            "## flakiness\n\n"
            "The timing assertion at tests/a.cpp:12 is **[HIGH]** risk "
            "because the sleep is unbounded.\n\n"
            "A second concern, **[MEDIUM]**, lives at tests/b.cpp:30.\n");
    writeFile(reportsDir + "/c-001.md", c1);

    writeFile(tmp.path() + "/CMakeLists.txt",
              QStringLiteral("project(t)\nenable_testing()\n"));
    writeFile(tmp.path() + "/tests/test_a.cpp", QStringLiteral("int main(){}"));

    TestAuditEngine::PartitionRequest preq;
    preq.callerCwd = tmp.path();
    preq.scope = QStringLiteral("auto");
    preq.dimensions = QStringLiteral("auto");
    const auto pr = TestAuditEngine::partition(preq);
    ASSERT_TRUE(pr.ok) << pr.error.toStdString();

    TestAuditEngine::SynthRequest sreq;
    sreq.callerCwd = tmp.path();
    sreq.reportsDir = QStringLiteral("reports");
    sreq.mode = QStringLiteral("summary");
    sreq.partitionToken = pr.partitionToken;

    const auto sr = TestAuditEngine::synthesize(sreq);
    ASSERT_TRUE(sr.ok) << sr.error.toStdString();
    // Was {} pre-1689; the inline fallback now attributes both tags to
    // the flakiness bucket.
    EXPECT_TRUE(sr.severityHistograms.contains("flakiness"));
    EXPECT_EQ(sr.severityHistograms.value("flakiness")
                  .toObject().value("high").toInt(), 1);
    EXPECT_EQ(sr.severityHistograms.value("flakiness")
                  .toObject().value("med").toInt(), 1);
}

// ANTS-1689 — the fallback is last-resort: when a chunk already parses
// findings via the structured shapes, inline `[SEVERITY]` tokens that
// happen to appear in finding bodies must NOT be double-counted.
TEST(TestAuditBundle201926519, Ants1689FallbackDoesNotDoubleCountStructured) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString reportsDir = tmp.path() + "/reports";
    QDir().mkpath(reportsDir);

    // A structured `### [SEV] dimension:` finding whose body prose also
    // mentions another `[LOW]` token. Only the heading-finding counts.
    const QString c1 =
        QStringLiteral(
            "# c-001 report\n\n"
            "### [HIGH] dimension: flakiness — tests/a.cpp:12\n"
            "Body mentions a separate **[LOW]** aside that is not a "
            "finding of its own.\n");
    writeFile(reportsDir + "/c-001.md", c1);

    writeFile(tmp.path() + "/CMakeLists.txt",
              QStringLiteral("project(t)\nenable_testing()\n"));
    writeFile(tmp.path() + "/tests/test_a.cpp", QStringLiteral("int main(){}"));

    TestAuditEngine::PartitionRequest preq;
    preq.callerCwd = tmp.path();
    preq.scope = QStringLiteral("auto");
    preq.dimensions = QStringLiteral("auto");
    const auto pr = TestAuditEngine::partition(preq);
    ASSERT_TRUE(pr.ok) << pr.error.toStdString();

    TestAuditEngine::SynthRequest sreq;
    sreq.callerCwd = tmp.path();
    sreq.reportsDir = QStringLiteral("reports");
    sreq.mode = QStringLiteral("summary");
    sreq.partitionToken = pr.partitionToken;

    const auto sr = TestAuditEngine::synthesize(sreq);
    ASSERT_TRUE(sr.ok) << sr.error.toStdString();
    // Exactly one finding (the HIGH heading); the body's [LOW] is not
    // promoted because the structured pass already counted >0.
    EXPECT_TRUE(sr.severityHistograms.contains("flakiness"));
    EXPECT_EQ(sr.severityHistograms.value("flakiness")
                  .toObject().value("high").toInt(), 1);
    EXPECT_EQ(sr.severityHistograms.value("flakiness")
                  .toObject().value("low").toInt(), 0);
}

// ── ANTS-1635 narrative_mode ─────────────────────────────────────────
//
// Music Production /test-audit 2026-05-18 surfaced the "structured
// per-finding shape doesn't fit a prose Closed-inline / Deferred /
// False-positives summary" friction. `narrative_mode=true` lets the
// caller insert pre-rendered markdown verbatim under the section
// heading, skipping ID allocation and bullet rendering.

// INV-1 — narrative_mode emits heading + narrative_md verbatim, no
// per-finding bullets and no .roadmap-counter touch.
TEST(TestAuditBundle201926519, Ants1635NarrativeModeEmitsVerbatimMarkdown) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    scaffoldRoadmap(tmp.path());
    // Record counter pre-state — narrative mode must NOT touch it.
    QFile c(tmp.path() + "/.roadmap-counter");
    ASSERT_TRUE(c.open(QIODevice::ReadOnly));
    const QString counterBefore = QString::fromUtf8(c.readAll());
    c.close();

    const QString narrative = QStringLiteral(
        "**Closed inline (3):**\n"
        "- Fix A — landed in src/foo.cpp.\n"
        "- Fix B — landed in src/bar.cpp.\n"
        "- Fix C — covered by existing test.\n\n"
        "**Deferred (1):**\n"
        "- Issue D — needs design pass.\n\n"
        "**False-positives (1):**\n"
        "- Issue E — see `.ants_review_falsepos.jsonl`.");

    TestAuditEngine::FoldInRequest req;
    req.callerCwd     = tmp.path();
    req.narrativeMode = true;
    req.narrativeMd   = narrative;

    const auto r = TestAuditEngine::foldIn(req);
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    // Heading + verbatim narrative present.
    EXPECT_TRUE(r.block.contains(QStringLiteral("### 🧪 Test Audit")));
    EXPECT_TRUE(r.block.contains(QStringLiteral("**Closed inline (3):**")));
    EXPECT_TRUE(r.block.contains(QStringLiteral("**Deferred (1):**")));
    EXPECT_TRUE(r.block.contains(QStringLiteral("**False-positives (1):**")));
    // No structured-mode preamble (Framework / Files scanned / Dimensions
    // / Raw / Actionable).
    EXPECT_FALSE(r.block.contains(QStringLiteral("Framework:")));
    EXPECT_FALSE(r.block.contains(QStringLiteral("Files scanned")));
    EXPECT_FALSE(r.block.contains(QStringLiteral("Actionable:")));
    // No per-finding bullet shape (`- 📋 [ANTS-NNNN]`).
    EXPECT_FALSE(r.block.contains(QStringLiteral("- 📋 [ANTS-")));
    EXPECT_TRUE(r.allocatedIds.isEmpty())
        << "narrative mode must NOT allocate any IDs";
    EXPECT_EQ(r.writtenCount, 0)
        << "narrative mode reports writtenCount=0 (no per-bullet count)";

    // Counter file untouched.
    QFile c2(tmp.path() + "/.roadmap-counter");
    ASSERT_TRUE(c2.open(QIODevice::ReadOnly));
    const QString counterAfter = QString::fromUtf8(c2.readAll());
    EXPECT_EQ(counterBefore, counterAfter)
        << "narrative mode must NOT touch .roadmap-counter";
}

// INV-2 — narrative_mode=true + missing/empty narrative_md refuses with
// the dedicated `narrative_md_required` code (separate from
// `missing_field` so the orchestrator can distinguish "forgot the
// body" from "forgot the actionable list").
TEST(TestAuditBundle201926519, Ants1635NarrativeModeRequiresBody) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    scaffoldRoadmap(tmp.path());

    TestAuditEngine::FoldInRequest req;
    req.callerCwd     = tmp.path();
    req.narrativeMode = true;
    // narrative_md left empty.

    const auto r = TestAuditEngine::foldIn(req);
    EXPECT_FALSE(r.ok);
    EXPECT_EQ(r.code, QStringLiteral("narrative_md_required"));
    EXPECT_TRUE(r.error.contains(QStringLiteral("narrative_mode")));

    // Whitespace-only payload also refuses.
    req.narrativeMd = QStringLiteral("   \n  \t\n");
    const auto r2 = TestAuditEngine::foldIn(req);
    EXPECT_FALSE(r2.ok);
    EXPECT_EQ(r2.code, QStringLiteral("narrative_md_required"))
        << "whitespace-only narrative_md must refuse like empty";
}

// INV-3 — narrative_mode=false (default) keeps the old `actionable[]
// required` contract; the missing_field error names the narrative
// escape hatch so callers discover it.
TEST(TestAuditBundle201926519, Ants1635NonNarrativeStillRequiresActionable) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    scaffoldRoadmap(tmp.path());

    TestAuditEngine::FoldInRequest req;
    req.callerCwd = tmp.path();
    // narrative_mode defaults to false; actionable empty.

    const auto r = TestAuditEngine::foldIn(req);
    EXPECT_FALSE(r.ok);
    EXPECT_EQ(r.code, QStringLiteral("missing_field"));
    EXPECT_TRUE(r.error.contains(QStringLiteral("narrative_mode")))
        << "missing_field error must name the narrative escape hatch";
}

// INV-4 — narrative mode writes to the same release-heading slot as
// structured mode (RoadmapFoldIn::insertBlock). The
// `releaseBlockHeading` echo lets the caller confirm placement.
TEST(TestAuditBundle201926519, Ants1635NarrativeModeWritesToRoadmap) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    scaffoldRoadmap(tmp.path());

    TestAuditEngine::FoldInRequest req;
    req.callerCwd     = tmp.path();
    req.narrativeMode = true;
    req.narrativeMd   = QStringLiteral("Single-paragraph summary line.");

    const auto r = TestAuditEngine::foldIn(req);
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_FALSE(r.releaseBlockHeading.isEmpty())
        << "release heading must be reported back to the caller";
    EXPECT_FALSE(r.written.isEmpty());

    // ROADMAP.md actually carries the narrative + heading.
    QFile f(tmp.path() + "/ROADMAP.md");
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    const QString rm = QString::fromUtf8(f.readAll());
    EXPECT_TRUE(rm.contains(QStringLiteral("### 🧪 Test Audit")));
    EXPECT_TRUE(rm.contains(QStringLiteral("Single-paragraph summary line.")));
}
