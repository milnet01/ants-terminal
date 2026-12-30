// ANTS-1258 — IndieReviewDialog feature test (GUI bundle).
//
// Exercises the non-GUI composition / corroboration / synthesis / fold-in
// paths of IndieReviewDialog : ReviewDialogBase. INV-1..7 drive the engine
// + brief + fold-in logic directly; INV-8 is a construction smoke
// assertion. See tests/features/indie_review_dialog/spec.md +
// docs/specs/ANTS-1258-indiereviewdialog-native-app-independent.md.

#include "config.h"
#include "indiereviewdialog.h"
#include "indiereviewengine.h"
#include "reviewdialogbase.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QPushButton>
#include <QDate>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QPlainTextEdit>
#include <QSet>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <functional>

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

// Subclass exposing the protected ReviewDialogBase hooks the tests drive,
// plus a counter that proves the synthesis follow-up never re-enters
// onAllReportsCollected (INV-5).
class Dlg : public IndieReviewDialog {
public:
    using IndieReviewDialog::IndieReviewDialog;
    using IndieReviewDialog::composeBrief;
    using IndieReviewDialog::derivePartition;
    using IndieReviewDialog::dispatchSynthesis;
    using IndieReviewDialog::performFoldIn;
    using IndieReviewDialog::redispatch;
    using IndieReviewDialog::reports;
    using IndieReviewDialog::setJobRunner;
    using IndieReviewDialog::startDispatch;

    int onAllCalls = 0;
    // Public on purpose: the tests call it directly, as the using-lines
    // above widen the other protected members.
    // NOLINTNEXTLINE(misc-override-with-different-visibility)
    void onAllReportsCollected(const QHash<QString, QString> &r) override {
        ++onAllCalls;
        IndieReviewDialog::onAllReportsCollected(r);
    }
    using IndieReviewDialog::backgroundWorkPending;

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
};

using ants_test::writeFile;

// A src tree whose CLAUDE.md module map yields a "foo" and a "bar" lane.
// foo.cpp / bar.cpp exist so report citations resolve
// (extractFileLineCitations rejects citations to files not on disk).
void buildProject(const QString &root) {
    writeFile(root + "/CLAUDE.md",
              "# CLAUDE\n\n## Module map (src/)\n\n"
              "- `foo` \xe2\x80\x94 does foo things\n"
              "- `bar` \xe2\x80\x94 does bar things\n\n"
              "## Other\n");
    writeFile(root + "/src/foo.h", "int foo();\n");
    writeFile(root + "/src/foo.cpp", "int foo() { return 0; } // FOOBODY\n");
    writeFile(root + "/src/bar.h", "int bar();\n");
    writeFile(root + "/src/bar.cpp", "int bar() { return 1; }\n");
    writeFile(root + "/ROADMAP.md", "# Roadmap\n");
}

ReviewLane laneById(const QList<ReviewLane> &lanes, const QString &id) {
    for (const ReviewLane &l : lanes)
        if (l.id == id) return l;
    return {};
}

const IndieReviewEngine::Lane *engLane(const QList<IndieReviewEngine::Lane> &v,
                                       const QString &name) {
    for (const auto &l : v)
        if (l.name == name) return &l;
    return nullptr;
}

// ANTS-7340 — a fold-in writes on a worker; this waits for its result.
template <class Dialog>
void foldInAndWait(Dialog &dlg) {
    QSignalSpy done(&dlg, &ReviewDialogBase::foldInFinished);
    dlg.performFoldIn();
    ASSERT_TRUE(done.wait(5000)) << "the fold-in never finished";
}

}  // namespace

// INV-1 — lanes mirror the engine; a deselected lane drops out.
TEST(IndieReviewDialog, INV1_PartitionMirrorsEngineAndHonoursDeselect) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    buildProject(tmp.path());

    Dlg dlg(tmp.path(), nullptr, nullptr);

    const auto engine = IndieReviewEngine::derivePartition(tmp.path());
    QSet<QString> engineNames;
    for (const auto &l : engine) engineNames.insert(l.name);

    QSet<QString> dialogNames;
    for (const ReviewLane &l : dlg.derivePartition()) dialogNames.insert(l.id);
    EXPECT_EQ(dialogNames, engineNames) << "lane set must match the engine";
    ASSERT_TRUE(engineNames.contains("foo"))
        << "fixture should produce a foo lane";

    dlg.setLaneSelected(QStringLiteral("foo"), false);
    QSet<QString> afterDeselect;
    for (const ReviewLane &l : dlg.derivePartition()) afterDeselect.insert(l.id);
    EXPECT_FALSE(afterDeselect.contains("foo"))
        << "deselected lane must not be dispatched";
    EXPECT_TRUE(afterDeselect.contains("bar")) << "other lanes remain";
}

// INV-2 — brief reuses assembleBriefForDispatch: fenced bodies, inlined
// standards, exactly one prior-FP block.
TEST(IndieReviewDialog, INV2_BriefReusesDispatchBriefSingleFp) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    buildProject(tmp.path());
    writeFile(tmp.path() + "/docs/standards/coding.md",
              "# Coding standard\n\nUSE_SPACES_MARKER\n");
    // Seed an indie-review / foo-lane false positive.
    writeFile(tmp.path() + "/.ants_review_falsepos.jsonl",
              "{\"review_kind\":\"indie-review\",\"lane\":\"foo\","
              "\"claim\":\"UNIQUEFPCLAIM in foo.cpp\","
              "\"rationale\":\"intentional per ADR\","
              "\"timestamp\":\"2026-05-20\"}\n");

    Dlg dlg(tmp.path(), nullptr, nullptr);
    const ReviewLane foo =
        laneById(dlg.derivePartition(), QStringLiteral("foo"));
    ASSERT_FALSE(foo.id.isEmpty());

    const LlmRequest req = dlg.composeBrief(foo);
    const QString &p = req.userPrompt;
    EXPECT_TRUE(p.contains("FOOBODY")) << "source body must be inlined";
    EXPECT_TRUE(p.contains("````")) << "source body must be 4-backtick fenced";
    EXPECT_TRUE(p.contains("USE_SPACES_MARKER"))
        << "standards docs must be inlined";
    EXPECT_EQ(p.count(QStringLiteral("UNIQUEFPCLAIM")), 1)
        << "prior-FP block present exactly once (not duplicated by dialog)";
}

// INV-3 — prompt sum-capped with a marker; small lane passes through.
TEST(IndieReviewDialog, INV3_PromptCapped) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    buildProject(tmp.path());

    Dlg dlg(tmp.path(), nullptr, nullptr);

    // Small lane: byte-identical to assembleBriefForDispatch.
    {
        const ReviewLane bar =
            laneById(dlg.derivePartition(), QStringLiteral("bar"));
        ASSERT_FALSE(bar.id.isEmpty());
        const auto eng = IndieReviewEngine::derivePartition(tmp.path());
        const IndieReviewEngine::Lane *el = engLane(eng, QStringLiteral("bar"));
        ASSERT_NE(el, nullptr);
        const QString direct =
            IndieReviewEngine::assembleBriefForDispatch(tmp.path(), *el);
        const LlmRequest req = dlg.composeBrief(bar);
        EXPECT_EQ(req.userPrompt, direct)
            << "small lane prompt must be unmodified";
    }

    // Oversize lane: a single >200 KiB source body trips the cap.
    {
        const QString big = QString(250 * 1024, QChar('a'));
        writeFile(tmp.path() + "/src/foo.cpp",
                  "int foo() { /* " + big + " */ return 0; }\n");
        const ReviewLane foo =
            laneById(dlg.derivePartition(), QStringLiteral("foo"));
        ASSERT_FALSE(foo.id.isEmpty());
        const LlmRequest req = dlg.composeBrief(foo);
        EXPECT_LE(req.userPrompt.toUtf8().size(),
                  IndieReviewDialog::kPromptCapBytes)
            << "prompt must respect the 200 KiB sum cap";
        EXPECT_TRUE(req.userPrompt.contains("truncated"))
            << "a truncation marker must be present";
    }
}

// INV-4 — corroboration at minLanes=2; single-lane cites kept separately.
TEST(IndieReviewDialog, INV4_CorroborationAndUncorroborated) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    buildProject(tmp.path());
    Dlg dlg(tmp.path(), nullptr, nullptr);

    QHash<QString, QString> reports;
    reports.insert(QStringLiteral("foo"),
                   QStringLiteral("- [HIGH] src/foo.cpp:42 — drift\n"));
    reports.insert(QStringLiteral("bar"),
                   QStringLiteral("- [HIGH] src/foo.cpp:42 — same drift\n"
                                  "- [LOW] src/bar.cpp:7 — only here\n"));
    dlg.collect(reports);

    bool corrFoo = false;
    for (const auto &f : dlg.results().corroborated)
        if (f.file.contains("foo.cpp") && f.line == 42) corrFoo = true;
    EXPECT_TRUE(corrFoo) << "two lanes citing foo.cpp:42 → corroborated";

    bool uncorrBar = false;
    for (const auto &f : dlg.results().uncorroborated)
        if (f.file.contains("bar.cpp") && f.line == 7) uncorrBar = true;
    EXPECT_TRUE(uncorrBar)
        << "single-lane bar.cpp:7 → uncorroborated, not dropped";
}

// INV-4b — ANTS-6646. Each results row shows the per-lane context
// (ANTS-1258 §2.3), not only file:line and the citing lanes.
TEST(IndieReviewDialog, INV4b_ResultsRowsShowPerLaneContext) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    buildProject(tmp.path());
    Dlg dlg(tmp.path(), nullptr, nullptr);

    QHash<QString, QString> reports;
    reports.insert(QStringLiteral("foo"),
                   QStringLiteral("- [HIGH] src/foo.cpp:42 — FOOCONTEXTMARK\n"));
    reports.insert(QStringLiteral("bar"),
                   QStringLiteral("- [HIGH] src/foo.cpp:42 — BARCONTEXTMARK\n"));
    dlg.collect(reports);
    ASSERT_EQ(dlg.results().corroborated.size(), 1);

    QString shown;
    for (QPlainTextEdit *edit : dlg.findChildren<QPlainTextEdit *>())
        shown += edit->toPlainText();
    EXPECT_TRUE(shown.contains(QStringLiteral("FOOCONTEXTMARK")))
        << shown.toStdString();
    EXPECT_TRUE(shown.contains(QStringLiteral("BARCONTEXTMARK")))
        << shown.toStdString();
}

// INV-5 — synthesis runs via dispatchOne and never re-enters
// onAllReportsCollected.
TEST(IndieReviewDialog, INV5_SynthesisViaDispatchOneNoReentry) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    buildProject(tmp.path());
    Dlg dlg(tmp.path(), nullptr, nullptr);
    dlg.setJobRunner([](const LlmJob &,
                        const std::function<void(const LlmResult &)> &done) {
        LlmResult r;
        r.ok = true;
        r.text = QStringLiteral("SYNTH-SUMMARY");
        done(r);
    });

    QHash<QString, QString> reports;
    reports.insert(QStringLiteral("foo"),
                   QStringLiteral("- [HIGH] src/foo.cpp:1 — x\n"));
    reports.insert(QStringLiteral("bar"),
                   QStringLiteral("- [HIGH] src/foo.cpp:1 — x\n"));
    dlg.collect(reports);   // null config → no auto synthesis
    ASSERT_EQ(dlg.onAllCalls, 1);

    dlg.dispatchSynthesis();              // explicit, with stub runner
    EXPECT_EQ(dlg.synthesisText(), QStringLiteral("SYNTH-SUMMARY"))
        << "synthesis result must be captured";
    EXPECT_EQ(dlg.onAllCalls, 1)
        << "synthesis must not re-enter onAllReportsCollected";
}

// INV-9 (ANTS-7014) — a stop with no answer yet leaves the summary where its
// reports stand, and takes it away with them.
TEST(IndieReviewDialog, INV9_AStoppedRoundKeepsTheSummaryOfItsReports) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    buildProject(tmp.path());
    Config cfg;
    cfg.setAiEndpoint(QStringLiteral("http://127.0.0.1:9/v1/chat/completions"));
    Dlg dlg(tmp.path(), nullptr, &cfg);
    QHash<QString, std::function<void(const LlmResult &)>> out;
    dlg.setJobRunner([&](const LlmJob &job, std::function<void(const LlmResult &)> done) {
        out.insert(job.id, std::move(done));
    });
    const auto answer = [&](const char *id, const char *text) {
        EXPECT_TRUE(pumpUntil([&] { return out.contains(id); })) << id;
        LlmResult r;
        r.ok = true;
        r.text = QString::fromUtf8(text);
        if (const auto done = out.take(id)) done(r);
    };
    QPushButton *stop = nullptr;
    for (QPushButton *b : dlg.findChildren<QPushButton *>())
        if (b->text() == QStringLiteral("Stop")) stop = b;
    ASSERT_NE(stop, nullptr);

    dlg.startDispatch();
    answer("foo", "- [HIGH] src/foo.cpp:1 — x\n");
    answer("bar", "");
    answer("synthesis", "SUMMARY");
    ASSERT_EQ(dlg.synthesisText(), "SUMMARY");

    dlg.redispatch({"foo"});
    ASSERT_TRUE(pumpUntil([&] { return out.contains("foo"); }));
    stop->click();
    dlg.settle();
    EXPECT_EQ(dlg.onAllCalls, 2);
    EXPECT_EQ(dlg.reports().size(), 2);
    EXPECT_EQ(dlg.synthesisText(), "SUMMARY");
    EXPECT_FALSE(out.contains("synthesis"));

    out.clear();
    dlg.startDispatch();
    ASSERT_TRUE(pumpUntil([&] { return out.size() == 2; }));
    stop->click();
    dlg.settle();
    EXPECT_EQ(dlg.onAllCalls, 3);
    EXPECT_TRUE(dlg.reports().isEmpty());
    EXPECT_TRUE(dlg.synthesisText().isEmpty()) << dlg.synthesisText().toStdString();
    for (const QPlainTextEdit *view : dlg.findChildren<QPlainTextEdit *>())
        EXPECT_FALSE(view->toPlainText().contains("SUMMARY"));
}

// INV-6 — re-review covers only finding lanes.
TEST(IndieReviewDialog, INV6_ReReviewSubset) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    buildProject(tmp.path());
    Dlg dlg(tmp.path(), nullptr, nullptr);

    QHash<QString, QString> reports;
    reports.insert(QStringLiteral("foo"),
                   QStringLiteral("- [HIGH] src/foo.cpp:42 — issue\n"));
    reports.insert(QStringLiteral("bar"), QString());  // clean
    dlg.collect(reports);

    const QStringList toRe = dlg.lanesToReReview();
    EXPECT_TRUE(toRe.contains("foo")) << "lane with findings re-reviewed";
    EXPECT_FALSE(toRe.contains("bar")) << "clean lane skipped";
}

// INV-7 — narrative fold-in: no IDs; per-finding: one ID per finding.
TEST(IndieReviewDialog, INV7_FoldInIdAllocation) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    buildProject(tmp.path());
    writeFile(tmp.path() + "/.roadmap-counter", "100\n");
    writeFile(tmp.path() + "/ROADMAP.md",
              "# Roadmap\n\n## 0.7.90 — current (target: 2026-05)\n\n"
              "### Existing\n- bullet\n");

    Dlg dlg(tmp.path(), nullptr, nullptr);
    // Two corroborated findings (each cited by both lanes).
    QHash<QString, QString> reports;
    reports.insert(QStringLiteral("foo"),
                   QStringLiteral("- [HIGH] src/foo.cpp:1 — a\n"
                                  "- [MED] src/bar.cpp:2 — b\n"));
    reports.insert(QStringLiteral("bar"),
                   QStringLiteral("- [HIGH] src/foo.cpp:1 — a\n"
                                  "- [MED] src/bar.cpp:2 — b\n"));
    dlg.collect(reports);
    ASSERT_EQ(dlg.results().corroborated.size(), 2);

    // Narrative mode → counter untouched.
    dlg.setFoldInMode(IndieReviewDialog::FoldInMode::Narrative);
    dlg.setNarrativeText(QStringLiteral("## Closed inline\n- fixed in review\n"));
    foldInAndWait(dlg);
    EXPECT_EQ(ants_test::slurpQString(tmp.path() + "/.roadmap-counter").trimmed(),
              QStringLiteral("100"))
        << "narrative fold-in must not allocate IDs";

    // Per-finding mode → counter advances by N (2).
    dlg.setFoldInMode(IndieReviewDialog::FoldInMode::PerFinding);
    foldInAndWait(dlg);
    EXPECT_EQ(ants_test::slurpQString(tmp.path() + "/.roadmap-counter").trimmed(),
              QStringLiteral("102"))
        << "per-finding fold-in allocates one ID per finding";
}

// ANTS-6823 — both fold-in modes open with the engine's one heading; the
// narrative mode used to write `### 🔍 Indie-review <date>` of its own.
TEST(IndieReviewDialog, Ants6823BothModesShareTheEngineHeading) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    buildProject(tmp.path());
    writeFile(tmp.path() + "/.roadmap-counter", "100\n");
    writeFile(tmp.path() + "/ROADMAP.md",
              "# Roadmap\n\n## 0.7.90 — current (target: 2026-05)\n\n"
              "### Existing\n- bullet\n");
    Dlg dlg(tmp.path(), nullptr, nullptr);
    QHash<QString, QString> reports;
    reports.insert(QStringLiteral("foo"),
                   QStringLiteral("- [HIGH] src/foo.cpp:1 — a\n"));
    reports.insert(QStringLiteral("bar"),
                   QStringLiteral("- [HIGH] src/foo.cpp:1 — a\n"));
    dlg.collect(reports);
    ASSERT_EQ(dlg.results().corroborated.size(), 1);

    // The fold-in stamps its own date; a run across midnight uses either day.
    const QString before = QDate::currentDate().toString(Qt::ISODate);
    dlg.setFoldInMode(IndieReviewDialog::FoldInMode::Narrative);
    dlg.setNarrativeText(QStringLiteral("- fixed in review\n"));
    foldInAndWait(dlg);
    dlg.setFoldInMode(IndieReviewDialog::FoldInMode::PerFinding);
    foldInAndWait(dlg);

    const QString date = QDate::currentDate().toString(Qt::ISODate);
    const QString heading = IndieReviewEngine::foldInHeading(date);
    ASSERT_TRUE(heading.startsWith(QStringLiteral("### 🔍 Indie-review fold-in (")));
    const QString roadmap = ants_test::slurpQString(tmp.path() + "/ROADMAP.md");
    qsizetype headings = roadmap.count(heading);
    if (before != date)
        headings += roadmap.count(IndieReviewEngine::foldInHeading(before));
    EXPECT_EQ(headings, 2)
        << "both blocks must open with the engine's heading:\n"
        << roadmap.toStdString();
    EXPECT_FALSE(roadmap.contains(QStringLiteral("### 🔍 Indie-review ") + date))
        << roadmap.toStdString();
}

// INV-8 — smoke: unset endpoint → dispatch disabled; constructs cleanly.
TEST(IndieReviewDialog, INV8_DispatchDisabledSmoke) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    buildProject(tmp.path());
    EXPECT_FALSE(ReviewDialogBase::endpointDispatchable(QString()));
    Dlg dlg(tmp.path(), nullptr, nullptr);  // null config = no endpoint
    const QPushButton *dispatch = nullptr;
    for (const QPushButton *b : dlg.findChildren<QPushButton *>())
        if (b->text() == QStringLiteral("Dispatch to AI")) dispatch = b;
    ASSERT_NE(dispatch, nullptr) << "Dispatch to AI button not found";
    EXPECT_FALSE(dispatch->isEnabled());
}
