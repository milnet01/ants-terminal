// ANTS-1397 v1 — source-scrape regression test for the
// test_audit_* MCP trio.

#include "../../_support/expect.h"
#include "claudeintegration.h"   // ANTS-3628 — INV-5 asserts the real contract
#include "testauditengine.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>

#include <string>

ANTS_TEST_SCOPE();

namespace {


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

}  // namespace

// INV-1 — partition is pure data, no QProcess.
TEST(mcp_test_audit_trio, Inv1PartitionNoShell) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_TESTAUDITENGINE_CPP_PATH);
    expect(!contains(cpp, "QProcess"),
           "INV-1: testauditengine.cpp must not spawn QProcess");
    EXPECT_EQ(0, expect_failures());
}

// INV-2 — a brief carries paths, never the chunk files' bodies.
TEST(mcp_test_audit_trio, Inv2BriefIsPathOnly) {
    const std::string cpp = ants_test::stripComments(
        ants_test::slurpFile(SRC_TESTAUDITENGINE_CPP_PATH));
    const std::string body = ants_test::slurpFunctionBody(
        cpp, "BriefResult brief(const BriefRequest &req)");
    ASSERT_FALSE(body.empty()) << "INV-2: brief() not found";
    for (const char *read : {"readAll", "readLine", ".read(", "QFile"}) {
        EXPECT_EQ(body.find(read), std::string::npos)
            << "INV-2: brief() reads a file (" << read << ")";
    }
}

// INV-3 — fold-in delegates to RoadmapFoldIn (single batched).
TEST(mcp_test_audit_trio, Inv3FoldInBatchedDelegate) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_TESTAUDITENGINE_CPP_PATH);
    expect(contains(cpp, "RoadmapFoldIn::allocateIds(canon, n,"),
           "INV-3: single batched allocateIds(canon, n) call");
    expect(contains(cpp, "RoadmapFoldIn::insertBlock(canon"),
           "INV-3: insertBlock delegated call");
    expect(!contains(cpp, "QSaveFile"),
           "INV-3: engine must not re-implement QSaveFile write");
    expect(!contains(cpp, ".roadmap-counter"),
           "INV-3: engine must not touch .roadmap-counter directly");
    EXPECT_EQ(0, expect_failures());
}

// INV-4 — partition_token via qHash (NOT SHA-256).
TEST(mcp_test_audit_trio, Inv4TokenViaQHash) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_TESTAUDITENGINE_CPP_PATH);
    expect(contains(cpp, "qHash(callerCwd)"),
           "INV-4: token mixes qHash(callerCwd)");
    expect(contains(cpp, "qHash(scope)"),
           "INV-4: token mixes qHash(scope)");
    expect(!contains(cpp, "QCryptographicHash::Sha256"),
           "INV-4: token MUST NOT use SHA-256 (cargo-cult per "
           "user decision 2026-05-17)");
    EXPECT_EQ(0, expect_failures());
}

// INV-5 — every test_audit_* verb is Required (ANTS-3628).
//
// This test used to be `Inv5OptionalContract` and asserted the exact
// INVERSE: that none of the verbs appeared in the Required branch. All
// five have registered CallerCwdContract::Required since they shipped,
// so the assertion was false — it passed only because its scrape window
// (between the "Required — refuse with caller_cwd_required" and
// "TabSpecific —" comments, src lines ~11414-11489) sits well above the
// test_audit_* branches at ~11598-11602. The window never contained the
// lines it claimed to check, so the negative assertions were vacuously
// true, and a real regression to Optional would not have been caught.
//
// Rewritten as a VALUE assertion against callerCwdContractFor rather
// than a byte-window scrape of its source: window drift is what made the
// original test lie, and calling the function cannot drift. (Same move
// ANTS-3611 made for the aggregate-cap constant.) These verbs read under
// the caller's project root, so Required is the security-relevant
// classification, not a stylistic one.
TEST(mcp_test_audit_trio, Inv5RequiredContract) {
    for (const QString &name : {QStringLiteral("test_audit_partition"),
                                QStringLiteral("test_audit_brief")}) {
        EXPECT_EQ(ClaudeIntegration::callerCwdContractFor(name),
                  ClaudeIntegration::CallerCwdContract::Required)
            << "INV-5: " << name.toStdString()
            << " must be Required — it resolves paths under the caller's "
               "project root";
    }
}

// INV-6 — dimension list canonical (kDimensions).
TEST(mcp_test_audit_trio, Inv6KDimensions) {
    expect_reset();
    expect(!TestAuditEngine::kDimensions().isEmpty(),
           "INV-6: kDimensions exposes non-empty canonical list");
    expect(TestAuditEngine::kDimensions().size() == 18,
           "INV-6: 18 dimensions per spec");
    expect(TestAuditEngine::kDimensions().contains(
        QStringLiteral("flakiness")),
        "INV-6: 'flakiness' in canonical list");
    expect(TestAuditEngine::kDimensions().contains(
        QStringLiteral("security")),
        "INV-6: 'security' in canonical list");
    EXPECT_EQ(0, expect_failures());
}

// INV-7 — pre-pass per-chunk cap 20.
TEST(mcp_test_audit_trio, Inv7PrePassCap) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_TESTAUDITENGINE_CPP_PATH);
    expect(contains(cpp, "kPrePassPerChunkCap = 20"),
           "INV-7: cap = 20 per chunk");
    EXPECT_EQ(0, expect_failures());
}

// INV-8 — synth fences per-chunk reports.
TEST(mcp_test_audit_trio, Inv8SynthFence) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_TESTAUDITENGINE_CPP_PATH);
    expect(contains(cpp, "<chunk_report file="),
           "INV-8: fence opening tag present in synth output");
    expect(contains(cpp, "</chunk_report>"),
           "INV-8: fence closing tag present");
    expect(contains(cpp, "&lt;/chunk_report&gt;"),
           "INV-8: nested fence markers escaped");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-4404 — the Findings(JSON) state machine pairs its opener with a
// CommonMark closer instead of "any line starting with three backticks".
// A findings body is JSON, and a finding that quotes fenced markdown puts
// such a line inside it; the old test ended the block there, truncating the
// JSON so every finding in it was lost with no error.
//
// A scrape: driving synthesize() needs a whole lane-report corpus, and what
// changed is which predicate decides the block's extent.
TEST(mcp_test_audit_trio, Ants4404FindingsJsonUsesSharedFenceRules) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_TESTAUDITENGINE_CPP_PATH);
    expect(contains(cpp, "MarkdownScan::fenceCloses(line, jsonFenceChar, jsonFenceRun)"),
           "ANTS-4404: the Findings(JSON) closer must match the opener's "
           "character AND run length (CommonMark 4.5), not any ``` line");
    expect(contains(cpp, "MarkdownScan::fenceOpenerChar(line, 3, &openRun)"),
           "ANTS-4404: the opener must use the shared rule, which bounds the "
           "indent at three spaces, rejects a tab and rejects a backtick in a "
           "backtick fence's info string");
    expect(!contains(cpp, "line.trimmed().startsWith(QStringLiteral(\"```\"))"),
           "ANTS-4404: the hand-rolled fence predicate is back. It was wrong "
           "three ways and the shared rule exists so it cannot drift again");
    EXPECT_EQ(0, expect_failures());
}

// INV-9 — chunk-size clamp constants.
TEST(mcp_test_audit_trio, Inv9ChunkSizeClamp) {
    expect_reset();
    // The constants live in the engine header, beside the .cpp.
    std::string hdrPath = SRC_TESTAUDITENGINE_CPP_PATH;
    hdrPath.replace(hdrPath.size() - 4, 4, ".h");
    const std::string hdr = ants_test::slurpFile(hdrPath.c_str());
    expect(contains(hdr, "kChunkSizeMin = 4"),
           "INV-9: min = 4");
    expect(contains(hdr, "kChunkSizeMax = 30"),
           "INV-9: max = 30");
    EXPECT_EQ(0, expect_failures());
}

// INV-10 — pagination fields in envelope.
TEST(mcp_test_audit_trio, Inv10PaginationFields) {
    expect_reset();
    const std::string mw = ants_test::slurpMainWindow();
    expect(contains(mw, "env[\"offset\"]    = r.offset"),
           "INV-10: offset echoed in envelope");
    expect(contains(mw, "env[\"truncated\"] = r.truncated"),
           "INV-10: truncated flag");
    expect(contains(mw, "env[\"next_offset\"]"),
           "INV-10: next_offset emitted when truncated");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-7871 — pre_pass_omitted is set on every partition reply, not only when
// the map was left out.
TEST(mcp_test_audit_trio, Ants7871PrePassOmittedIsAlwaysPresent) {
    expect_reset();
    const std::string mw = ants_test::slurpMainWindow();
    expect(contains(mw, "env[\"pre_pass_omitted\"] = prePassOmittedBySize;"),
           "ANTS-7871: pre_pass_omitted emitted false as well as true");
    EXPECT_EQ(0, expect_failures());
}

// INV-13 — pre_pass_findings JSON shape carries no matched text.
TEST(mcp_test_audit_trio, Inv13PrePassNoMatchedText) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_TESTAUDITENGINE_CPP_PATH);
    // Scan the prePassFile body for any "matched" / "text" /
    // "line_content" field assignment. The struct only sets file,
    // line, pattern_id, dimension.
    const auto fnStart = cpp.find("QJsonArray prePassFile(");
    const auto fnEnd   = cpp.find("\n}\n", fnStart);
    ASSERT_NE(fnStart, std::string::npos);
    const std::string body = cpp.substr(fnStart, fnEnd - fnStart);
    expect(contains(body, "o[\"file\"]"),
           "INV-13: file field set");
    expect(contains(body, "o[\"line\"]"),
           "INV-13: line field set");
    expect(contains(body, "o[\"pattern_id\"]"),
           "INV-13: pattern_id field set");
    expect(contains(body, "o[\"dimension\"]"),
           "INV-13: dimension field set");
    expect(!contains(body, "o[\"matched\""),
           "INV-13: NO matched text emission");
    expect(!contains(body, "o[\"line_content\""),
           "INV-13: NO line_content emission");
    EXPECT_EQ(0, expect_failures());
}

// INV-14 (ANTS-6973) — a caller_cwd that is not a directory refuses cwd_bad
// (ANTS-7170, the code every verb gives for it), with the same message from
// all four verbs: the verb, the path, the reason. fold_in's used to leave out
// the path.
TEST(mcp_test_audit_trio, Inv14BadCallerCwdNamesThePath) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString missing = tmp.path() + QStringLiteral("/no-such-dir");
    const auto expected = [&](const char *verb) {
        return QStringLiteral("%1: caller_cwd \"%2\" does not canonicalise to "
                              "an existing directory")
            .arg(QLatin1String(verb), missing);
    };
    TestAuditEngine::PartitionRequest pq;  pq.callerCwd = missing;
    TestAuditEngine::BriefRequest bq;      bq.callerCwd = missing;
    TestAuditEngine::SynthRequest sq;      sq.callerCwd = missing;
    TestAuditEngine::FoldInRequest fq;     fq.callerCwd = missing;
    const auto p = TestAuditEngine::partition(pq);
    const auto b = TestAuditEngine::brief(bq);
    const auto s = TestAuditEngine::synthesize(sq);
    const auto f = TestAuditEngine::foldIn(fq);
    EXPECT_FALSE(p.ok); EXPECT_EQ(p.code, QStringLiteral("cwd_bad"));
    EXPECT_FALSE(b.ok); EXPECT_EQ(b.code, QStringLiteral("cwd_bad"));
    EXPECT_FALSE(s.ok); EXPECT_EQ(s.code, QStringLiteral("cwd_bad"));
    EXPECT_FALSE(f.ok); EXPECT_EQ(f.code, QStringLiteral("cwd_bad"));
    EXPECT_EQ(p.error, expected("test_audit_partition"));
    EXPECT_EQ(b.error, expected("test_audit_brief"));
    EXPECT_EQ(s.error, expected("test_audit_synthesis_prompt"));
    EXPECT_EQ(f.error, expected("test_audit_fold_in"));
}

// INV-16 (ANTS-7026) — ids that would pass INT_MAX refuse id_space_exhausted,
// not id_counter_failed with a lock-contention hint: the counter is healthy.
TEST(mcp_test_audit_trio, Inv16IdsPastIntMaxNameTheirOwnCode) {
    ants_test::XdgGuard guard;   // the store floor must not read the real store
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_DATA_HOME",
                 QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());
    const QString proj = QDir(tmp.path()).filePath(QStringLiteral("proj"));
    ASSERT_TRUE(QDir().mkpath(proj));
    QFile counter(QDir(proj).filePath(QStringLiteral(".roadmap-counter")));
    ASSERT_TRUE(counter.open(QIODevice::WriteOnly));
    counter.write("2147483647\n");
    counter.close();

    TestAuditEngine::FoldInRequest fq;
    fq.callerCwd = proj;
    fq.dryRun = true;   // peekIds: nothing is written
    fq.actionable.append(QJsonObject{{QStringLiteral("summary"), QStringLiteral("x")}});
    const auto f = TestAuditEngine::foldIn(fq);
    EXPECT_FALSE(f.ok);
    EXPECT_EQ(f.code, QStringLiteral("id_space_exhausted"));
    EXPECT_TRUE(f.error.contains(QStringLiteral("2147483647"))) << f.error.toStdString();
    EXPECT_FALSE(f.counterPath.isEmpty());
}

// INV-15 — mtime recheck rate-limit constant.
TEST(mcp_test_audit_trio, Inv15RecheckRateLimit) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_TESTAUDITENGINE_CPP_PATH);
    expect(contains(cpp, "kMtimeRecheckRateLimitMs = 5'000"),
           "INV-15: 5 s recheck rate-limit constant");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-1461 — file_index aggregation dedups by basename so a chunk
// that cites the same file inconsistently (e.g. `test_X.py` and
// `tests/test_X.py`) is counted once, not twice. Source-grep on
// the two-pass merge in testauditengine.cpp::synthesisPrompt.
TEST(mcp_test_audit_trio, Ants1461FileIndexBasenameDedup) {
    expect_reset();
    const std::string cpp = ants_test::slurpFile(SRC_TESTAUDITENGINE_CPP_PATH);
    // The merge keeps the longest path per basename (the
    // directory-prefixed form is the canonical display key) and
    // sums counts under that key.
    expect(contains(cpp, "canonicalByBase"),
           "ANTS-1461: file_index aggregation must build a "
           "canonicalByBase map keyed on basename");
    expect(contains(cpp, "mergedRefCount"),
           "ANTS-1461: counts must be summed into a mergedRefCount "
           "table keyed on the canonical (longest) path");
    expect(contains(cpp,
               ".section('/', -1)"),
           "ANTS-1461: basename extraction must use "
           "QString::section('/', -1)");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-1461 + ANTS-1487 — test_audit_partition descriptor names what
// pre_pass_dimensions[] actually reflects (pre-pass regex hits, not
// finding density). The field was renamed from dimension_hints to
// pre_pass_dimensions in ANTS-1487 to make the source explicit on
// the name itself. Source-grep on the description string in
// claudeintegration.cpp.
TEST(mcp_test_audit_trio, Ants1461DimensionHintsClarified) {
    expect_reset();
    const std::string ci = ants_test::slurpClaudeIntegration();
    // Locate the test_audit_partition descriptor region and
    // confirm the clarifier sentence is present.
    // ANTS-3681 — the descriptor block: from the name up to its own
    // tools.append(t), not a byte window.
    const std::string region = ants_test::regionBetween(
        ci, "t[\"name\"] = \"test_audit_partition\"", "tools.append(t)");
    ASSERT_FALSE(region.empty())
        << "test_audit_partition descriptor missing";
    // The clarifier sentence is wrapped across two source lines —
    // C++ concatenates "NOT a " + "finding-density predictor", but
    // grep sees them with the wrap. Search for the intact tail.
    expect(contains(region, "finding-density predictor"),
           "ANTS-1461: descriptor must warn that pre_pass_dimensions "
           "reflects pre-pass regex hits, NOT finding density");
    expect(contains(region, "pre_pass_dimensions"),
           "ANTS-1487: descriptor must name the pre_pass_dimensions "
           "output field (renamed from dimension_hints)");
    EXPECT_EQ(0, expect_failures());
}

// Schema/dispatch — both verbs registered (ANTS-5485 removed
// test_audit_synthesis_prompt, _fold_in and _recheck).
TEST(mcp_test_audit_trio, AllVerbsRegistered) {
    expect_reset();
    const std::string mw = ants_test::slurpMainWindow();
    expect(contains(mw, "registerToolProvider(\"test_audit_partition\""),
           "dispatch: test_audit_partition registered");
    expect(contains(mw, "registerToolProvider(\"test_audit_brief\""),
           "dispatch: test_audit_brief registered");
    const std::string ci = ants_test::slurpClaudeIntegration();
    expect(contains(ci, "t[\"name\"] = \"test_audit_partition\""),
           "schema: test_audit_partition descriptor");
    expect(contains(ci, "t[\"name\"] = \"test_audit_brief\""),
           "schema: test_audit_brief descriptor");
    EXPECT_EQ(0, expect_failures());
}

