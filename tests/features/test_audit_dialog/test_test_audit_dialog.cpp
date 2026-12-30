// ANTS-1722 — TestAuditDialog feature test (GUI bundle).
//
// Exercises the non-GUI partition / brief / synthesis / fold-in / resume
// paths of TestAuditDialog : ReviewDialogBase. INV-8 is a construction
// smoke. See tests/features/test_audit_dialog/spec.md + ANTS-1722-testauditdialog-native-app-test-suite.md.

#include "config.h"
#include "testauditdialog.h"
#include "testauditengine.h"
#include "reviewdialogbase.h"
#include "sessionmemoryengine.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QSignalSpy>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <sys/time.h>

#include "../../_support/testfiles.h"

namespace {

// ANTS-5624 — a brief is built on a worker, so a round's jobs start once the
// event loop delivers it. Pump until `pred()` holds or `budgetMs` elapses.
template <typename Pred>
bool pumpUntil(Pred pred, int budgetMs = 5000) {
    QElapsedTimer t;
    t.start();
    while (!pred() && t.elapsed() < budgetMs)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    return pred();
}

class Dlg : public TestAuditDialog {
public:
    using TestAuditDialog::TestAuditDialog;
    using TestAuditDialog::assembleCappedPrompt;
    using TestAuditDialog::briefWork;
    using TestAuditDialog::composeBrief;
    using TestAuditDialog::derivePartition;
    using TestAuditDialog::onAllReportsCollected;
    using TestAuditDialog::performFoldIn;
    using TestAuditDialog::prepareDispatch;
    using ReviewDialogBase::statusLabel;   // ANTS-2114 — observe resume hint
    using ReviewDialogBase::backgroundWorkPending;
    using ReviewDialogBase::setJobRunner;
    using ReviewDialogBase::startDispatch;

    // ANTS-7320 — round-end work runs on a worker: check it was handed off,
    // then wait for its GUI-thread step.
    void collect(const QHash<QString, QString> &reports) {
        onAllReportsCollected(reports);
        EXPECT_EQ(backgroundWorkPending(), 1) << "round-end work must run on a worker";
        settle();
    }
    void settle() {
        EXPECT_TRUE(pumpUntil([this] { return backgroundWorkPending() == 0; }));
    }

    // ANTS-7320 — the dispatch partition runs on a worker too.
    void prepare() {
        prepareDispatch([] {});
        EXPECT_EQ(backgroundWorkPending(), 1) << "the dispatch partition must run on a worker";
        settle();
    }
};

using ants_test::writeFile;

// Minimal pytest-shaped suite so partition detects a framework. The
// pyproject.toml is the framework signal file (without it the engine
// returns no_tests_found).
void buildSuite(const QString &root) {
    writeFile(root + "/pyproject.toml", "[tool.pytest.ini_options]\n");
    writeFile(root + "/tests/test_a.py",
              "def test_a():\n    assert True  # UNIQUEBODYMARKER\n");
    writeFile(root + "/tests/test_b.py",
              "def test_b():\n    assert 1 == 1\n");
}

// More files than one chunk holds, so there is a second chunk.
void buildBigSuite(const QString &root) {
    buildSuite(root);
    for (int i = 0; i < 13; ++i)
        writeFile(root + QStringLiteral("/tests/test_more_%1.py").arg(i),
                  "def test_more():\n    assert True\n");
}

// ANTS-7340 — a fold-in writes on a worker; this waits for its result.
template <class Dialog>
void foldInAndWait(Dialog &dlg) {
    QSignalSpy done(&dlg, &ReviewDialogBase::foldInFinished);
    dlg.performFoldIn();
    ASSERT_TRUE(done.wait(5000)) << "the fold-in never finished";
}

}  // namespace

// INV-1 — chunks mirror the engine; the token routes through brief.
TEST(TestAuditDialog, INV1_PartitionMirrorsEngineAndTokenRoutes) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    QTemporaryDir mem; ASSERT_TRUE(mem.isValid());
    buildSuite(tmp.path());

    Dlg dlg(tmp.path(), nullptr, nullptr);
    dlg.setSessionMemBaseDir(mem.path());

    TestAuditEngine::PartitionRequest preq;
    preq.callerCwd = tmp.path();
    const auto engine = TestAuditEngine::partition(preq);
    ASSERT_TRUE(engine.ok) << engine.error.toStdString();

    QSet<QString> engineIds, dialogIds;
    for (const auto &c : engine.chunks) engineIds.insert(c.id);
    for (const auto &c : dlg.chunks()) dialogIds.insert(c.id);
    EXPECT_EQ(dialogIds, engineIds);
    EXPECT_FALSE(dlg.partitionToken().isEmpty());

    ASSERT_FALSE(dlg.chunks().isEmpty());
    const auto b = dlg.briefFor(dlg.chunks().first().id);
    EXPECT_TRUE(b.ok) << "brief with the stored token must succeed: "
                      << b.code.toStdString();
    EXPECT_EQ(b.chunkId, dlg.chunks().first().id);
}

// INV-2 — full active dimensions + fenced source bodies in the prompt.
TEST(TestAuditDialog, INV2_BriefSeedsDimensionsAndInlinesBodies) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    QTemporaryDir mem; ASSERT_TRUE(mem.isValid());
    buildSuite(tmp.path());

    Dlg dlg(tmp.path(), nullptr, nullptr);
    dlg.setSessionMemBaseDir(mem.path());
    const auto lanes = dlg.derivePartition();
    ASSERT_FALSE(lanes.isEmpty());

    const LlmRequest req = dlg.composeBrief(lanes.first());
    ASSERT_FALSE(dlg.dimensionsActive().isEmpty());
    for (const QString &d : dlg.dimensionsActive())
        EXPECT_TRUE(req.userPrompt.contains(d))
            << "missing active dimension: " << d.toStdString();
    EXPECT_TRUE(req.userPrompt.contains("UNIQUEBODYMARKER"))
        << "chunk source body must be inlined";
}

// INV-3 — reports written under the token dir; synth reads them all.
TEST(TestAuditDialog, INV3_ReportsWrittenAndSynthesized) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    QTemporaryDir mem; ASSERT_TRUE(mem.isValid());
    buildSuite(tmp.path());

    Dlg dlg(tmp.path(), nullptr, nullptr);
    dlg.setSessionMemBaseDir(mem.path());
    ASSERT_FALSE(dlg.chunks().isEmpty());

    QHash<QString, QString> reports;
    for (const auto &c : dlg.chunks())
        reports.insert(c.id,
                       QStringLiteral("## flakiness\n- [HIGH] tests/test_a.py:1 — x\n"));
    dlg.collect(reports);

    const QString relDir = QStringLiteral(".audit_cache/test_audit_")
                           + dlg.partitionToken();
    const QString absDir = tmp.path() + QChar('/') + relDir;
    EXPECT_TRUE(QFileInfo(absDir).isDir()) << "token reports dir must exist";
    for (const auto &c : dlg.chunks())
        EXPECT_TRUE(QFileInfo(absDir + QChar('/') + c.id + ".md").exists())
            << "report file missing for " << c.id.toStdString();
    EXPECT_TRUE(dlg.lastSynth().ok) << dlg.lastSynth().code.toStdString();
    EXPECT_EQ(dlg.lastSynth().reportsCovered, dlg.chunks().size());
}

// INV-4 — prompt capped with a marker when bodies exceed the budget.
TEST(TestAuditDialog, INV4_PromptCapped) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    QTemporaryDir mem; ASSERT_TRUE(mem.isValid());
    // Four big test files (each clamped to 64 KiB) ⇒ ~256 KiB of bodies
    // in one chunk, over the 200 KiB sum cap.
    writeFile(tmp.path() + "/pyproject.toml", "[tool.pytest.ini_options]\n");
    const QString big = QString(70000, QChar('a'));
    for (int i = 0; i < 4; ++i)
        writeFile(tmp.path() + QStringLiteral("/tests/test_big_%1.py").arg(i),
                  "def test():\n    x = '" + big + "'\n");

    Dlg dlg(tmp.path(), nullptr, nullptr);
    dlg.setSessionMemBaseDir(mem.path());
    const auto lanes = dlg.derivePartition();
    ASSERT_FALSE(lanes.isEmpty());

    const LlmRequest req = dlg.composeBrief(lanes.first());
    EXPECT_LE(req.userPrompt.toUtf8().size(), TestAuditDialog::kPromptCapBytes);
    EXPECT_TRUE(req.userPrompt.contains("truncated"))
        << "a truncation marker must be present";

    // Chunks are cut far below the cap, so hand the assembler an over-budget
    // brief to see it capped and marked.
    TestAuditEngine::BriefResult over;
    over.chunkId = QStringLiteral("over");
    over.prePassFindings.append(QJsonObject{
        {QStringLiteral("file"), QString(300 * 1024, QLatin1Char('p'))}});
    const QString capped = Dlg::assembleCappedPrompt(
        tmp.path(), {QStringLiteral("flakiness")}, over);
    EXPECT_LE(capped.toUtf8().size(), TestAuditDialog::kPromptCapBytes);
    EXPECT_TRUE(capped.contains(QStringLiteral("[brief truncated —")))
        << capped.left(200).toStdString();
}

// INV-5 — fold-in ID allocation: narrative none, per-finding one per item.
TEST(TestAuditDialog, INV5_FoldInIdAllocation) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    QTemporaryDir mem; ASSERT_TRUE(mem.isValid());
    buildSuite(tmp.path());
    writeFile(tmp.path() + "/.roadmap-counter", "100\n");
    writeFile(tmp.path() + "/ROADMAP.md",
              "# Roadmap\n\n## 0.7.90 — current (target: 2026-05)\n\n"
              "### Existing\n- bullet\n");

    Dlg dlg(tmp.path(), nullptr, nullptr);
    dlg.setSessionMemBaseDir(mem.path());

    // Narrative → counter untouched.
    dlg.setFoldInMode(TestAuditDialog::FoldInMode::Narrative);
    dlg.setNarrativeText(QStringLiteral("## Closed inline\n- fixed flake\n"));
    foldInAndWait(dlg);
    EXPECT_EQ(ants_test::slurpQString(tmp.path() + "/.roadmap-counter").trimmed(),
              QStringLiteral("100"));
    EXPECT_TRUE(ants_test::slurpQString(tmp.path() + "/ROADMAP.md")
                    .contains(QStringLiteral("fixed flake")))
        << "the narrative text did not reach ROADMAP.md";

    // Per-finding with 2 actionable items → counter advances by 2.
    QJsonArray actionable;
    for (int i = 0; i < 2; ++i) {
        QJsonObject o;
        o["dimension"] = "flakiness";
        o["severity"]  = "HIGH";
        o["file"]      = "tests/test_a.py";
        o["line"]      = i + 1;
        o["summary"]   = "issue";
        o["fix"]       = "fix it";
        actionable.append(o);
    }
    dlg.setActionable(actionable);
    dlg.setFoldInMode(TestAuditDialog::FoldInMode::PerFinding);
    foldInAndWait(dlg);
    EXPECT_EQ(ants_test::slurpQString(tmp.path() + "/.roadmap-counter").trimmed(),
              QStringLiteral("102"));
}

// INV-15 (ANTS-6655) — a resumed round holds only this session's reports;
// per-finding fold-in also reads the earlier ones from the partition's
// report folder, as the synthesis does.
TEST(TestAuditDialog, Inv15ResumedFoldInReadsReportsOnDisk) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    QTemporaryDir mem; ASSERT_TRUE(mem.isValid());
    buildSuite(tmp.path());
    writeFile(tmp.path() + "/.roadmap-counter", "100\n");
    writeFile(tmp.path() + "/ROADMAP.md",
              "# Roadmap\n\n## 0.7.90 — current (target: 2026-05)\n\n"
              "### Existing\n- bullet\n");

    Dlg dlg(tmp.path(), nullptr, nullptr);
    dlg.setSessionMemBaseDir(mem.path());
    ASSERT_FALSE(dlg.chunks().isEmpty());
    ASSERT_TRUE(writeFile(tmp.path() + "/.audit_cache/test_audit_"
                              + dlg.partitionToken() + QChar('/')
                              + dlg.chunks().first().id + ".md",
                          "## flakiness\n- [HIGH] tests/test_a.py:1 — sleeps\n"));
    ASSERT_TRUE(dlg.collectedReports().isEmpty());

    dlg.setFoldInMode(TestAuditDialog::FoldInMode::PerFinding);
    foldInAndWait(dlg);
    EXPECT_EQ(ants_test::slurpQString(tmp.path() + "/.roadmap-counter").trimmed(),
              QStringLiteral("101"))
        << "the report from the earlier session must be folded in";
}

// INV-16 (ANTS-6655) — a brief that cannot be built fails its lane rather
// than going to the model as a "brief failed" prompt.
TEST(TestAuditDialog, Inv16FailedBriefFailsTheLane) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    QTemporaryDir mem; ASSERT_TRUE(mem.isValid());
    buildSuite(tmp.path());

    Dlg dlg(tmp.path(), nullptr, nullptr);
    dlg.setSessionMemBaseDir(mem.path());
    const auto b = dlg.briefWork(ReviewLane{"no-such-chunk", "no-such-chunk", ""})();
    EXPECT_TRUE(b.failure.contains(QStringLiteral("bad_chunk_id")))
        << b.failure.toStdString();
    EXPECT_TRUE(b.request.userPrompt.isEmpty())
        << b.request.userPrompt.left(200).toStdString();
}

// INV-6 — stale token → re-partition, no crash, collected reports kept.
TEST(TestAuditDialog, INV6_StaleTokenRepartitions) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    QTemporaryDir mem; ASSERT_TRUE(mem.isValid());
    buildSuite(tmp.path());

    Dlg dlg(tmp.path(), nullptr, nullptr);
    dlg.setSessionMemBaseDir(mem.path());
    ASSERT_FALSE(dlg.chunks().isEmpty());

    QHash<QString, QString> reports;
    reports.insert(dlg.chunks().first().id, QStringLiteral("## finding\n"));
    dlg.collect(reports);
    ASSERT_FALSE(dlg.collectedReports().isEmpty());

    dlg.setPartitionTokenForTest(QStringLiteral("garbage-token-xyz"));
    const auto b = dlg.briefFor(dlg.chunks().first().id);
    EXPECT_TRUE(b.ok) << "stale token must re-partition + retry: "
                      << b.code.toStdString();
    EXPECT_NE(dlg.partitionToken(), QStringLiteral("garbage-token-xyz"));
    EXPECT_FALSE(dlg.collectedReports().isEmpty())
        << "collected reports must survive the re-partition";
}

// INV-14 (ANTS-5624) — the brief work recovers from a stale token too: it
// re-partitions on its worker and hands the new partition back, so the
// dialog holds the fresh token once the brief is applied, and the brief is
// a real one rather than a "brief failed" stub.
TEST(TestAuditDialog, Inv14BriefWorkRecoversStaleToken) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    QTemporaryDir mem; ASSERT_TRUE(mem.isValid());
    buildSuite(tmp.path());

    Dlg dlg(tmp.path(), nullptr, nullptr);
    dlg.setSessionMemBaseDir(mem.path());
    const auto lanes = dlg.derivePartition();
    ASSERT_FALSE(lanes.isEmpty());

    dlg.setPartitionTokenForTest(QStringLiteral("garbage-token-xyz"));
    const LlmRequest req = dlg.composeBrief(lanes.first());
    EXPECT_FALSE(req.userPrompt.contains(QStringLiteral("brief failed")))
        << req.userPrompt.left(200).toStdString();
    EXPECT_TRUE(req.userPrompt.contains("UNIQUEBODYMARKER"))
        << "the retried brief must inline the chunk's body";
    EXPECT_NE(dlg.partitionToken(), QStringLiteral("garbage-token-xyz"))
        << "the re-partition was not applied to the dialog";
    EXPECT_FALSE(dlg.partitionToken().isEmpty());
}

// INV-17 (ANTS-7259) — a stale token re-partitions once per round: two jobs
// that both start on it share the first job's partition, so the second
// brief carries no partition of its own to apply.
TEST(TestAuditDialog, Inv17StaleTokenRepartitionsOncePerRound) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    QTemporaryDir mem; ASSERT_TRUE(mem.isValid());
    buildSuite(tmp.path());

    Dlg dlg(tmp.path(), nullptr, nullptr);
    dlg.setSessionMemBaseDir(mem.path());
    const auto lanes = dlg.derivePartition();
    ASSERT_FALSE(lanes.isEmpty());

    dlg.setPartitionTokenForTest(QStringLiteral("garbage-token-xyz"));
    // Both jobs copy the stale token before either brief runs, as two jobs
    // started together in one round do.
    auto first  = dlg.briefWork(lanes.first());
    auto second = dlg.briefWork(lanes.last());
    const auto b1 = first();
    const auto b2 = second();
    EXPECT_TRUE(b1.failure.isEmpty()) << b1.failure.toStdString();
    EXPECT_TRUE(b2.failure.isEmpty()) << b2.failure.toStdString();
    EXPECT_TRUE(static_cast<bool>(b1.apply)) << "the first job re-partitions";
    EXPECT_FALSE(static_cast<bool>(b2.apply))
        << "the second job re-partitioned again instead of sharing the first's";
}

// INV-12 (ANTS-5102) — a collected report survives a re-partition only while
// its chunk still covers the same files. INV-6 keeps reports across a
// same-tree token refresh; a changed tree must not carry a report for files
// its chunk id no longer names, or the fold-in files stale findings.
TEST(TestAuditDialog, INV12_ChangedTreeDropsStaleReports) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    QTemporaryDir mem; ASSERT_TRUE(mem.isValid());
    buildSuite(tmp.path());

    Dlg dlg(tmp.path(), nullptr, nullptr);
    dlg.setSessionMemBaseDir(mem.path());
    ASSERT_FALSE(dlg.chunks().isEmpty());
    const QString firstChunk = dlg.chunks().first().id;
    const QStringList before = dlg.chunks().first().paths;

    QHash<QString, QString> reports;
    reports.insert(firstChunk, QStringLiteral("## finding\n"));
    dlg.collect(reports);
    ASSERT_FALSE(dlg.collectedReports().isEmpty());

    // The tree changes under the same chunk id.
    ASSERT_TRUE(writeFile(tmp.path() + "/tests/test_0.py",
                          "def test_0():\n    assert True\n"));
    dlg.setDimensionsCsv(QString());   // re-partitions
    ASSERT_FALSE(dlg.chunks().isEmpty());
    ASSERT_EQ(dlg.chunks().first().id, firstChunk);
    ASSERT_NE(dlg.chunks().first().paths, before)
        << "setup: the new file must land in the first chunk";

    EXPECT_TRUE(dlg.collectedReports().isEmpty())
        << "INV-12: a report for files its chunk no longer covers is dropped";
}

// INV-7 — resume reloads collected ids; only un-reviewed chunks remain.
TEST(TestAuditDialog, INV7_ResumeDispatchesUnreviewedOnly) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    QTemporaryDir mem; ASSERT_TRUE(mem.isValid());
    buildBigSuite(tmp.path());

    Dlg dlg(tmp.path(), nullptr, nullptr);
    dlg.setSessionMemBaseDir(mem.path());
    ASSERT_GE(dlg.chunks().size(), 2) << "setup: nothing would stay pending";
    const QString firstChunk = dlg.chunks().first().id;

    // Seed session_memory directly with the first chunk already collected.
    QJsonObject o;
    o["partition_token"]    = dlg.partitionToken();
    o["dimensions"]         = QJsonArray::fromStringList(dlg.dimensionsActive());
    QJsonArray collected; collected.append(firstChunk);
    o["collected_chunk_ids"] = collected;
    const auto set = SessionMemoryEngine::execute(
        tmp.path(), SessionMemoryEngine::Op::Set,
        QStringLiteral("test_audit_resume"), o, mem.path());
    ASSERT_TRUE(set.ok) << set.code.toStdString();

    ASSERT_TRUE(dlg.loadResume());
    const QStringList unreviewed = dlg.unreviewedChunkIds();
    EXPECT_FALSE(unreviewed.contains(firstChunk))
        << "already-collected chunk must not be re-dispatched";
    // Every other chunk is still pending.
    for (const auto &c : dlg.chunks()) {
        if (c.id != firstChunk) {
            EXPECT_TRUE(unreviewed.contains(c.id));
        }
    }
}

// INV-9 (ANTS-1843) — prepareDispatch() refreshes a stale token ONCE before
// the dispatch loop, so briefFor() no longer re-partitions mid-loop. (The
// recovery in briefFor stays for direct callers — INV-6.)
TEST(TestAuditDialog, INV9_PrepareDispatchRefreshesStaleToken) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    QTemporaryDir mem; ASSERT_TRUE(mem.isValid());
    buildSuite(tmp.path());

    Dlg dlg(tmp.path(), nullptr, nullptr);
    dlg.setSessionMemBaseDir(mem.path());
    ASSERT_FALSE(dlg.chunks().isEmpty());
    const QString freshToken = dlg.partitionToken();
    ASSERT_FALSE(freshToken.isEmpty());

    dlg.setPartitionTokenForTest(QStringLiteral("garbage-token-xyz"));
    dlg.prepare();

    EXPECT_NE(dlg.partitionToken(), QStringLiteral("garbage-token-xyz"))
        << "prepareDispatch must re-derive a valid token before dispatch";
    EXPECT_EQ(dlg.partitionToken(), freshToken)
        << "deterministic partition → same token for the same file set";
    EXPECT_FALSE(dlg.chunks().isEmpty())
        << "chunks/lanes refreshed consistently with the token";
}

// INV-18 (ANTS-7320) — a dimensions edit while the dispatch partition runs
// on its worker wins: the dialog partitions again for the new dimensions
// before the round goes ahead.
TEST(TestAuditDialog, Inv18DimensionEditDuringPreparationWins) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    QTemporaryDir mem; ASSERT_TRUE(mem.isValid());
    buildSuite(tmp.path());

    Dlg dlg(tmp.path(), nullptr, nullptr);
    dlg.setSessionMemBaseDir(mem.path());
    int proceeded = 0;
    dlg.prepareDispatch([&proceeded] { ++proceeded; });
    dlg.setDimensionsCsv(QStringLiteral("flakiness"));
    dlg.settle();

    EXPECT_EQ(proceeded, 1) << "the round goes ahead once, after the edit";
    EXPECT_EQ(dlg.dimensionsActive(), QStringList{QStringLiteral("flakiness")})
        << "the partition the round uses is the edited one";
}

// INV-8 — smoke: unset endpoint → dispatch disabled; constructs cleanly.
TEST(TestAuditDialog, INV8_DispatchDisabledSmoke) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    QTemporaryDir mem; ASSERT_TRUE(mem.isValid());
    buildSuite(tmp.path());
    EXPECT_FALSE(ReviewDialogBase::endpointDispatchable(QString()));
    Dlg dlg(tmp.path(), nullptr, nullptr);
    dlg.setSessionMemBaseDir(mem.path());
    const QPushButton *dispatch = nullptr;
    for (const QPushButton *b : dlg.findChildren<QPushButton *>())
        if (b->text() == QStringLiteral("Dispatch to AI")) dispatch = b;
    ASSERT_NE(dispatch, nullptr) << "Dispatch to AI button not found";
    EXPECT_FALSE(dispatch->isEnabled());
}

// Seed session_memory with `collected` already reviewed under `token`.
static void seedResume(const QString &cwd, const QString &memDir,
                       const QString &token, const QStringList &collected) {
    QJsonObject o;
    o["partition_token"]     = token;
    o["dimensions"]          = QJsonArray();
    o["collected_chunk_ids"] = QJsonArray::fromStringList(collected);
    const auto set = SessionMemoryEngine::execute(
        cwd, SessionMemoryEngine::Op::Set,
        QStringLiteral("test_audit_resume"), o, memDir);
    ASSERT_TRUE(set.ok) << set.code.toStdString();
}

// ANTS-2114 (H1) — prepareDispatch() is the live production caller that wires
// resume into the dispatch path: with a token-matched persisted collection it
// re-reads progress (no explicit loadResume()) and surfaces a resume hint,
// proving the previously-zombie read-back now runs.
TEST(TestAuditDialog, INV10_PrepareDispatchResumesOnTokenMatch) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    QTemporaryDir mem; ASSERT_TRUE(mem.isValid());
    buildSuite(tmp.path());

    Dlg dlg(tmp.path(), nullptr, nullptr);
    dlg.setSessionMemBaseDir(mem.path());
    ASSERT_FALSE(dlg.chunks().isEmpty());
    ASSERT_NE(dlg.statusLabel(), nullptr);
    seedResume(tmp.path(), mem.path(), dlg.partitionToken(),
               {dlg.chunks().first().id});

    dlg.prepare();   // no explicit loadResume() — the wiring must
    EXPECT_TRUE(dlg.statusLabel()->text().contains(QStringLiteral("resuming")))
        << "token-matched resume must surface a hint via prepareDispatch; got: "
        << dlg.statusLabel()->text().toStdString();
}

// ANTS-2114 (H2) — the persisted token GATES the collected set: a collection
// stamped with a different token (a changed test tree) is ignored, so the run
// is a full re-audit, not a partial resume against phantom chunk ids.
TEST(TestAuditDialog, INV11_StaleTokenIgnoresPersistedCollection) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    QTemporaryDir mem; ASSERT_TRUE(mem.isValid());
    buildSuite(tmp.path());

    Dlg dlg(tmp.path(), nullptr, nullptr);
    dlg.setSessionMemBaseDir(mem.path());
    ASSERT_FALSE(dlg.chunks().isEmpty());
    ASSERT_NE(dlg.statusLabel(), nullptr);
    seedResume(tmp.path(), mem.path(), QStringLiteral("stale-token-from-old-tree"),
               {dlg.chunks().first().id});

    dlg.prepare();
    EXPECT_FALSE(dlg.statusLabel()->text().contains(QStringLiteral("resuming")))
        << "a token mismatch must NOT resume; got: "
        << dlg.statusLabel()->text().toStdString();
}

// INV-11, the writing half — a round's persisted collection keeps the earlier
// ids only while the token matches.
TEST(TestAuditDialog, INV11_PersistUnionsOnlyOnTokenMatch) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    buildBigSuite(tmp.path());

    for (const bool sameToken : {true, false}) {
        QTemporaryDir mem; ASSERT_TRUE(mem.isValid());
        Dlg dlg(tmp.path(), nullptr, nullptr);
        dlg.setSessionMemBaseDir(mem.path());
        ASSERT_GE(dlg.chunks().size(), 2);
        const QString first = dlg.chunks().at(0).id;
        const QString second = dlg.chunks().at(1).id;
        seedResume(tmp.path(), mem.path(),
                   sameToken ? dlg.partitionToken() : QStringLiteral("old-tree"),
                   {second});
        dlg.prepare();
        dlg.collect({{first, QStringLiteral("## finding\n")}});

        const auto got = SessionMemoryEngine::execute(
            tmp.path(), SessionMemoryEngine::Op::Get,
            QStringLiteral("test_audit_resume"), QJsonValue(), mem.path());
        ASSERT_TRUE(got.ok && got.found) << got.code.toStdString();
        const QJsonArray ids = got.value.toObject()
            .value(QStringLiteral("collected_chunk_ids")).toArray();
        EXPECT_TRUE(ids.contains(first)) << "same token: " << sameToken;
        EXPECT_EQ(ids.contains(second), sameToken) << "same token: " << sameToken;
    }
}

// INV-19 (ANTS-7014) — a stopped audit says what its results hold, keeps the
// summary when nothing was answered, and is resumed by the next Dispatch.
TEST(TestAuditDialog, Inv19AStoppedAuditIsResumed) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    QTemporaryDir mem; ASSERT_TRUE(mem.isValid());
    buildBigSuite(tmp.path());
    Config cfg;
    cfg.setAiEndpoint(QStringLiteral("http://127.0.0.1:9/v1/chat/completions"));
    Dlg dlg(tmp.path(), nullptr, &cfg);
    dlg.setSessionMemBaseDir(mem.path());
    const int chunks = int(dlg.chunks().size());
    ASSERT_GE(chunks, 2);
    int answers = 0;   // how many requests get one
    QStringList sent;
    dlg.setJobRunner([&](const LlmJob &job, const std::function<void(const LlmResult &)> &done) {
        sent << job.id;
        if (sent.size() > answers) return;
        LlmResult r;
        r.ok = true;
        r.text = job.id == "synthesis" ? "SUMMARY" : "- [HIGH] tests/test_a.py:1 — x\n";
        done(r);
    });
    QPushButton *stop = nullptr;
    for (QPushButton *b : dlg.findChildren<QPushButton *>())
        if (b->text() == QStringLiteral("Stop")) stop = b;
    ASSERT_NE(stop, nullptr);
    const auto shows = [&](const char *text) {
        for (const QPlainTextEdit *view : dlg.findChildren<QPlainTextEdit *>())
            if (view->toPlainText().contains(text)) return true;
        return false;
    };
    const auto runAndStop = [&](int answered) {
        answers = answered;
        sent.clear();
        dlg.startDispatch();
        EXPECT_TRUE(pumpUntil([&] { return sent.size() > answered; }));
        stop->click();
        EXPECT_TRUE(pumpUntil([&] { return dlg.backgroundWorkPending() == 0; }));
    };
    const auto stoppedWith = [chunks](int answered, const char *rest) {
        return QStringLiteral("Stopped with %1 of %2 lanes answered. ").arg(answered).arg(chunks) + rest;
    };

    runAndStop(0);
    EXPECT_EQ(dlg.statusLabel()->text(), stoppedWith(0, "The results leave out the rest."));
    EXPECT_FALSE(shows("Synthesis")) << "nothing was read, so nothing failed";

    answers = 100;
    sent.clear();
    dlg.startDispatch();
    ASSERT_TRUE(pumpUntil([&] { return shows("SUMMARY"); }));
    ASSERT_EQ(sent.size(), chunks + 1);

    runAndStop(0);
    EXPECT_EQ(dlg.statusLabel()->text(), stoppedWith(0, "The rest keep their earlier answers."));
    EXPECT_TRUE(shows("SUMMARY"));

    runAndStop(1);
    EXPECT_EQ(dlg.statusLabel()->text(), stoppedWith(1, "The rest keep their earlier answers."));
    EXPECT_FALSE(sent.contains("synthesis"));
    const QString done = sent.first();

    answers = 100;
    sent.clear();
    dlg.startDispatch();
    ASSERT_TRUE(pumpUntil([&] { return sent.contains("synthesis"); }));
    EXPECT_EQ(sent.size(), chunks) << "the answered chunk was paid for again";
    EXPECT_FALSE(sent.contains(done));
}

// INV-13 (ANTS-5102) — old report folders are pruned when a round writes its
// own: the newest kKeepReportDirs survive, the current round's folder always
// survives however old (a resumed round reuses it), and nothing that is not a
// real test_audit_* directory is touched.
TEST(TestAuditDialog, Inv13PrunesOldReportFolders) {
    QTemporaryDir d;
    ASSERT_TRUE(d.isValid());
    const QString cache = d.path() + QStringLiteral("/.audit_cache");
    ASSERT_TRUE(QDir().mkpath(cache));
    const auto ageDir = [&](const QString &name, int ageSeconds) {
        const QString p = cache + QChar('/') + name;
        QDir().mkpath(p);
        QFile f(p + QStringLiteral("/r.md"));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly)) << qPrintable(f.fileName());
        f.write("x");
        f.close();
        struct timeval tv[2];
        ::gettimeofday(&tv[0], nullptr);
        tv[0].tv_sec -= ageSeconds;
        tv[1] = tv[0];
        ::utimes(p.toUtf8().constData(), tv);
    };
    // Seven rounds, a..g, g newest; plus the CURRENT round, oldest of all.
    const QStringList names{"a", "b", "c", "d", "e", "f", "g"};
    for (int i = 0; i < names.size(); ++i)
        ageDir(QStringLiteral("test_audit_") + names[i], (names.size() - i) * 100);
    ageDir(QStringLiteral("test_audit_current"), 100000);
    ageDir(QStringLiteral("other_dir"), 100000);
    {
        QFile stray(cache + QStringLiteral("/test_audit_file"));
        ASSERT_TRUE(stray.open(QIODevice::WriteOnly));
    }

    const int removed = TestAuditEngine::pruneReportDirs(
        d.path(), QStringLiteral("test_audit_current"));

    QStringList left = QDir(cache).entryList(
        QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
    EXPECT_EQ(removed, 3) << left.join(',').toStdString();
    EXPECT_EQ(left, (QStringList{"other_dir", "test_audit_current",
                                 "test_audit_d", "test_audit_e",
                                 "test_audit_f", "test_audit_file",
                                 "test_audit_g"}))
        << left.join(',').toStdString();
}
