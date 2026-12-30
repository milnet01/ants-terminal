// ANTS-1727 — ReviewDialogBase feature test (GUI bundle).
//
// INV-12 endpointDispatchable predicate.
// INV-13 allocateFoldInIds returns [] + reason on counter failure, no write.
// INV-29 (ANTS-7259) an unwritable counter is not reported as contention.
// INV-15 dispatchOne fires its callback without onAllReportsCollected.
// INV-20 a failed job is not stored in reports(); status names it.
// INV-21 Dispatch button disabled for the duration of a round.
// INV-22 startDispatch with no lanes starts no round.
// INV-23 (ANTS-5010) plaintext-prompt-warning label from both dispatch
//        entry points; cleared on switch to https/loopback/keyed.
// INV-26 (ANTS-5624) a brief is built on a worker; apply runs on the GUI
//        thread before the job is sent.
// INV-27 (ANTS-5624) a dialog closed mid-build drops the job.
// INV-28 (ANTS-6655) a failed brief fails its lane and is never sent.

#include "reviewdialogbase.h"

#include "config.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QLabel>
#include <QPushButton>
#include <QSemaphore>
#include <QString>
#include <QTabWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTextEdit>
#include <QTemporaryDir>
#include <QThread>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <atomic>
#include <functional>
#include <memory>
#include <vector>

#include "../../_support/testfiles.h"

namespace {

// Minimal concrete subclass exposing the protected services the test
// drives. derivePartition/briefWork are trivial; onAllReportsCollected
// records its call count so INV-15/INV-22 can assert it (never) fires.
class TestReviewDialog : public ReviewDialogBase {
public:
    using ReviewDialogBase::ReviewDialogBase;  // inherit (cwd, parent, config)

    using ReviewDialogBase::ComposedBrief;
    using ReviewDialogBase::allocateFoldInIds;
    using ReviewDialogBase::answeredLanes;
    using ReviewDialogBase::dispatchOne;
    using ReviewDialogBase::foldInFindings;
    using ReviewDialogBase::lastFoldInError;
    using ReviewDialogBase::redispatch;
    using ReviewDialogBase::reports;
    using ReviewDialogBase::setJobRunner;
    using ReviewDialogBase::setLanes;
    using ReviewDialogBase::runOffGuiThread;
    using ReviewDialogBase::startDispatch;
    using ReviewDialogBase::statusLabel;

    int allCollectedCalls = 0;
    int composeCalls = 0;   // INV-25
    // INV-26/INV-27 — when set, the brief work every lane gets.
    BriefWork work;
    // INV-29 — when set, prepareDispatch keeps its proceed step here.
    bool holdPrepare = false;
    std::function<void()> heldProceed;
    int foldInCalls = 0;   // INV-30
    std::function<void()> roundEnd;   // INV-35 — what collecting the results does

protected:
    void prepareDispatch(const std::function<void()> &proceed) override {
        if (holdPrepare) heldProceed = proceed;
        else proceed();
    }
    QList<ReviewLane> derivePartition() override { return {}; }
    BriefWork briefWork(const ReviewLane &) override {
        ++composeCalls;
        if (work) return work;
        return [] { return ComposedBrief{}; };
    }
    void onAllReportsCollected(const QHash<QString, QString> &) override {
        ++allCollectedCalls;
        if (roundEnd) roundEnd();
    }
    void performFoldIn() override { ++foldInCalls; }
};

// INV-21/INV-22 — the "Dispatch to AI" button has no dedicated accessor;
// find it by its label, as both new tests need to.
QPushButton *findDispatchButton(QWidget *w) {
    for (QPushButton *b : w->findChildren<QPushButton *>()) {
        if (b->text() == QStringLiteral("Dispatch to AI")) return b;
    }
    return nullptr;
}

QPushButton *findStopButton(QWidget *w) {
    for (QPushButton *b : w->findChildren<QPushButton *>())
        if (b->text() == QStringLiteral("Stop")) return b;
    return nullptr;
}

QString laneTabText(QWidget *w, int lane) {
    const auto *tabs = w->findChild<QTabWidget *>();
    const auto *view = tabs ? qobject_cast<QTextEdit *>(tabs->widget(lane)) : nullptr;
    return view ? view->toPlainText() : QString();
}

LlmResult answer(const char *text) {
    LlmResult r;
    r.ok = true;
    r.text = QString::fromUtf8(text);
    return r;
}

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

using ants_test::writeFile;

}  // namespace

// INV-12 — dispatchable iff non-empty AND http/https.
TEST(ReviewDialogBase, INV12_EndpointDispatchable) {
    EXPECT_TRUE(ReviewDialogBase::endpointDispatchable(
        QStringLiteral("https://api.openai.com/v1/chat/completions")));
    EXPECT_TRUE(ReviewDialogBase::endpointDispatchable(
        QStringLiteral("http://localhost:11434/v1")));
    EXPECT_FALSE(ReviewDialogBase::endpointDispatchable(QString()));
    EXPECT_FALSE(ReviewDialogBase::endpointDispatchable(QStringLiteral("file:///x")));
    EXPECT_FALSE(ReviewDialogBase::endpointDispatchable(QStringLiteral("ftp://h/x")));
}

// INV-13 — corrupt counter → empty IDs, reason surfaced, file untouched.
TEST(ReviewDialogBase, INV13_AllocateFoldInIdsCounterFailure) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString counter = tmp.path() + QStringLiteral("/.roadmap-counter");
    ASSERT_TRUE(writeFile(counter, QStringLiteral("not-a-number\n")));

    QString reason;
    const QList<int> ids = TestReviewDialog::allocateFoldInIds(tmp.path(), 2, &reason);
    EXPECT_TRUE(ids.isEmpty());
    EXPECT_TRUE(reason.contains(QStringLiteral("corrupt"))
                && reason.contains(QStringLiteral("not-a-number")))
        << "not the corrupt-counter reason: " << reason.toStdString();
    // No write: corrupt counter is left intact.
    EXPECT_EQ(ants_test::slurpQString(counter), QStringLiteral("not-a-number\n"));
}

// INV-29 (ANTS-7259) — a counter that reads fine but cannot be written is
// not reported as lock contention: no other writer held the lock.
TEST(ReviewDialogBase, INV29_UnwritableCounterIsNotContention) {
    if (::geteuid() == 0) GTEST_SKIP() << "root writes a read-only folder";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString counter = tmp.path() + QStringLiteral("/.roadmap-counter");
    ASSERT_TRUE(writeFile(counter, QStringLiteral("5\n")));
    // The counter is rewritten through a temporary file beside it, so a
    // read-only folder fails the write while the lock and the read succeed.
    const auto dirPerms = QFile::permissions(tmp.path());
    ASSERT_TRUE(QFile::setPermissions(
        tmp.path(), QFileDevice::ReadOwner | QFileDevice::ExeOwner));

    QString reason;
    const QList<int> ids = TestReviewDialog::allocateFoldInIds(tmp.path(), 2, &reason);
    QFile::setPermissions(tmp.path(), dirPerms);

    EXPECT_TRUE(ids.isEmpty());
    EXPECT_FALSE(reason.isEmpty()) << "reason not surfaced";
    EXPECT_FALSE(reason.contains(QStringLiteral("contention"))) << reason.toStdString();
    EXPECT_EQ(ants_test::slurpQString(counter), QStringLiteral("5\n"));
}

// INV-31 (ANTS-7340) — a fold-in's id allocation and roadmap write run on a
// worker. With the counter lock held elsewhere, foldInFindings returns at
// once, and the busy reason arrives when the worker's ~1 s wait ends.
TEST(ReviewDialogBase, INV31_FoldInDoesNotWaitOnTheGuiThread) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString counter = tmp.path() + QStringLiteral("/.roadmap-counter");
    ASSERT_TRUE(writeFile(counter, QStringLiteral("5\n")));
    ASSERT_TRUE(writeFile(tmp.path() + QStringLiteral("/ROADMAP.md"),
                          QStringLiteral("# Roadmap\n\n## 0.1.0\n\n- item\n")));
    const int held = ::open(counter.toUtf8().constData(), O_RDWR);
    ASSERT_GE(held, 0);
    ASSERT_EQ(::flock(held, LOCK_EX | LOCK_NB), 0);

    TestReviewDialog dlg(tmp.path(), nullptr, nullptr);
    QElapsedTimer t;
    t.start();
    dlg.foldInFindings(
        1, [](const QString &) { return QString(); },
        [](const QList<int> &, const QString &) { return QStringLiteral("- x\n"); });
    const qint64 waited = t.elapsed();
    EXPECT_LT(waited, 300) << "the fold-in held the GUI thread for " << waited << " ms";
    EXPECT_TRUE(pumpUntil([&] { return !dlg.lastFoldInError().isEmpty(); }))
        << "no reason after the lock wait";
    EXPECT_TRUE(dlg.lastFoldInError().contains(QStringLiteral("busy")))
        << dlg.lastFoldInError().toStdString();
    ::flock(held, LOCK_UN);
    ::close(held);
    EXPECT_EQ(ants_test::slurpQString(counter), QStringLiteral("5\n"));
}

// INV-15 — dispatchOne invokes its callback once and never enters
// onAllReportsCollected.
TEST(ReviewDialogBase, INV15_DispatchOneBypassesBatchComplete) {
    TestReviewDialog dlg(QString(), nullptr, nullptr);
    dlg.setJobRunner([](const LlmJob &,
                        const std::function<void(const LlmResult &)> &done) {
        LlmResult r;
        r.ok = true;
        r.text = QStringLiteral("synth-result");
        done(r);
    });

    int cbCalls = 0;
    LlmJob job;
    job.id = QStringLiteral("synthesis");
    dlg.dispatchOne(job, [&](const LlmResult &r) {
        ++cbCalls;
        EXPECT_EQ(r.text, QStringLiteral("synth-result"));
    });

    EXPECT_EQ(cbCalls, 1);
    EXPECT_EQ(dlg.allCollectedCalls, 0)
        << "dispatchOne must not re-enter onAllReportsCollected";
}

// INV-16 (ANTS-1843) — setLanes preserves already-collected reports for
// lanes that survive a re-partition / lane toggle, and only drops reports
// whose lane is gone.
TEST(ReviewDialogBase, INV16_SetLanesPreservesSurvivingReports) {
    TestReviewDialog dlg(QString(), nullptr, nullptr);
    // Synchronous runner so redispatch fills reports() before it returns.
    dlg.setJobRunner([](const LlmJob &job,
                        const std::function<void(const LlmResult &)> &done) {
        LlmResult r; r.ok = true;
        r.text = QStringLiteral("R:") + job.id;
        done(r);
    });

    dlg.setLanes({ {"A", "A", ""}, {"B", "B", ""}, {"C", "C", ""} });
    dlg.redispatch({ "A", "B", "C" });
    ASSERT_TRUE(pumpUntil([&] { return dlg.allCollectedCalls == 1; }));
    ASSERT_EQ(dlg.reports().size(), 3) << "all three lanes collected";

    // Toggle: keep A and C, drop B.
    dlg.setLanes({ {"A", "A", ""}, {"C", "C", ""} });
    EXPECT_EQ(dlg.reports().size(), 2);
    EXPECT_TRUE(dlg.reports().contains(QStringLiteral("A")));
    EXPECT_TRUE(dlg.reports().contains(QStringLiteral("C")));
    EXPECT_FALSE(dlg.reports().contains(QStringLiteral("B")))
        << "removed lane's report must be dropped";
    EXPECT_EQ(dlg.reports().value(QStringLiteral("A")), QStringLiteral("R:A"))
        << "surviving lane keeps its collected text";
}

// INV-17 (ANTS-1843) — startDispatch refreshes the partition once up-front
// (so per-lane briefFor can't re-partition mid-loop) via the prepareDispatch
// hook. Source-scrape: wiring is GUI-bound and not worth a live dispatch.
TEST(ReviewDialogBase, INV17_StartDispatchCallsPrepareDispatch) {
    QFile f(QStringLiteral(SRC_REVIEWDIALOGBASE_CPP_PATH));
    ASSERT_TRUE(f.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString src = QString::fromUtf8(f.readAll());
    const int s = src.indexOf(QStringLiteral("void ReviewDialogBase::startDispatch("));
    ASSERT_GE(s, 0);
    const int e = src.indexOf(QStringLiteral("m_dispatcher->enqueue"), s);
    ASSERT_GT(e, s);
    EXPECT_TRUE(src.mid(s, e - s).contains(QStringLiteral("prepareDispatch(")))
        << "startDispatch must call prepareDispatch() before enqueuing jobs";
}

// INV-18 (ANTS-1843) — the Dispatch button re-evaluates on window
// re-activation, so fixing ai_endpoint in config.json re-enables it without
// a reopen. Source-scrape (window activation is unreliable offscreen).
TEST(ReviewDialogBase, INV18_ChangeEventRechecksDispatch) {
    QFile f(QStringLiteral(SRC_REVIEWDIALOGBASE_CPP_PATH));
    ASSERT_TRUE(f.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString src = QString::fromUtf8(f.readAll());
    const int s = src.indexOf(QStringLiteral("void ReviewDialogBase::changeEvent("));
    ASSERT_GE(s, 0) << "changeEvent override missing";
    const int e = src.indexOf(QStringLiteral("\n}"), s);  // end of function
    ASSERT_GT(e, s);
    const QString body = src.mid(s, e - s);
    EXPECT_TRUE(body.contains(QStringLiteral("ActivationChange")));
    EXPECT_TRUE(body.contains(QStringLiteral("updateDispatchEnabled()")));
}

// INV-19 (ANTS-2111) — the runner tracks its spawned LlmClients and the
// destructor aborts them BEFORE m_dispatcher->cancelAll(), closing the
// close-mid-review UAF. Source-scrape: the race needs a live QNetworkReply
// in flight, which is not reproducible offscreen without real network I/O.
TEST(ReviewDialogBase, INV19_DtorAbortsOwnClientsBeforeCancelAll) {
    QFile f(QStringLiteral(SRC_REVIEWDIALOGBASE_CPP_PATH));
    ASSERT_TRUE(f.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString src = QString::fromUtf8(f.readAll());

    // The runner must register each new client for teardown.
    const int rs = src.indexOf(QStringLiteral("m_runner = ["));
    ASSERT_GE(rs, 0) << "runner lambda missing";
    const int re = src.indexOf(QStringLiteral("m_dispatcher->setRunner"), rs);
    ASSERT_GT(re, rs);
    EXPECT_TRUE(src.mid(rs, re - rs)
                    .contains(QStringLiteral("m_activeClients.append(client)")))
        << "runner must track spawned clients for dtor abort";

    // The destructor must abort tracked clients before cancelAll. Anchor on
    // the actual call statements (c->abort() / m_dispatcher->cancelAll()) so
    // explanatory comments mentioning abort/cancelAll don't skew the order.
    const int ds = src.indexOf(QStringLiteral("ReviewDialogBase::~ReviewDialogBase("));
    ASSERT_GE(ds, 0) << "destructor missing";
    const int abortPos = src.indexOf(QStringLiteral("abortClients();"), ds);
    const int cancelPos = src.indexOf(QStringLiteral("m_dispatcher->cancelAll();"), ds);
    ASSERT_GE(abortPos, 0) << "destructor must abort its own clients";
    ASSERT_GE(cancelPos, 0) << "destructor must still cancelAll the dispatcher";
    EXPECT_LT(abortPos, cancelPos)
        << "own-client abort must precede dispatcher cancelAll";
    const int body = src.indexOf(QStringLiteral("void ReviewDialogBase::abortClients()"));
    ASSERT_GE(body, 0);
    const int cut = src.indexOf(QStringLiteral("disconnect(c, nullptr, this, nullptr);"), body);
    ASSERT_GE(cut, 0) << "a client must be disconnected first";
    EXPECT_GT(src.indexOf(QStringLiteral("c->abort();"), body), cut);
}

// INV-20 (regression) — onJobFinished must not store a failed job's
// result.text in reports() (nor leave a stale one behind from a prior
// success), and the status label must name the failed lane(s). Pre-fix
// onJobFinished stored result.text unconditionally, so a failed lane
// became an empty "clean" report — indistinguishable from a lane that
// genuinely had nothing to say — and test-audit's resume logic then
// treated it as reviewed and never retried it.
TEST(ReviewDialogBase, INV20_FailedJobNotStoredStatusNamesFailure) {
    TestReviewDialog dlg(QString(), nullptr, nullptr);
    bool bravoSucceeds = false;
    dlg.setJobRunner([&](const LlmJob &job,
                        const std::function<void(const LlmResult &)> &done) {
        LlmResult r;
        if (job.id == QStringLiteral("lane-alpha")) {
            r.ok = true;
            r.text = QStringLiteral("REPORT-A");
        } else if (bravoSucceeds) {
            r.ok = true;
            r.text = QStringLiteral("REPORT-B");
        } else {
            r.ok = false;
            r.error = QStringLiteral("connection refused");
        }
        done(r);
    });

    dlg.setLanes({ ReviewLane{"lane-alpha", "lane-alpha", ""},
                   ReviewLane{"lane-bravo", "lane-bravo", ""} });
    dlg.redispatch({ "lane-alpha", "lane-bravo" });
    ASSERT_TRUE(pumpUntil([&] { return dlg.allCollectedCalls == 1; }));

    ASSERT_TRUE(dlg.reports().contains(QStringLiteral("lane-alpha")));
    EXPECT_EQ(dlg.reports().value(QStringLiteral("lane-alpha")), QStringLiteral("REPORT-A"));
    EXPECT_FALSE(dlg.reports().contains(QStringLiteral("lane-bravo")))
        << "a failed job must not leave a (possibly empty) report behind";
    ASSERT_NE(dlg.statusLabel(), nullptr);
    const QString status1 = dlg.statusLabel()->text();
    EXPECT_TRUE(status1.contains(QStringLiteral("lane-bravo"))) << status1.toStdString();
    EXPECT_TRUE(status1.contains(QStringLiteral("failed"), Qt::CaseInsensitive))
        << status1.toStdString();

    // A later round where lane-bravo succeeds must populate its report.
    bravoSucceeds = true;
    dlg.redispatch({ "lane-bravo" });
    ASSERT_TRUE(pumpUntil([&] { return dlg.allCollectedCalls == 2; }));
    ASSERT_TRUE(dlg.reports().contains(QStringLiteral("lane-bravo")));
    EXPECT_EQ(dlg.reports().value(QStringLiteral("lane-bravo")), QStringLiteral("REPORT-B"));

    // And a stale success must not survive a later failure — "(a stale
    // report for that lane is removed too)" in the fix's own description.
    bravoSucceeds = false;
    dlg.redispatch({ "lane-bravo" });
    ASSERT_TRUE(pumpUntil([&] { return dlg.allCollectedCalls == 3; }));
    EXPECT_FALSE(dlg.reports().contains(QStringLiteral("lane-bravo")))
        << "a stale report from a prior success must be dropped on failure";
}

// INV-29 (ANTS-7320) — a dispatch whose preparation is still running keeps
// the Dispatch button off and starts no job until the preparation proceeds.
TEST(ReviewDialogBase, INV29_DispatchWaitsForPreparation) {
    Config cfg;
    cfg.setAiEndpoint(QStringLiteral("http://127.0.0.1:9/v1/chat/completions"));
    TestReviewDialog dlg(QString(), nullptr, &cfg);
    int started = 0;
    dlg.setJobRunner([&](const LlmJob &, std::function<void(const LlmResult &)>) {
        ++started;
    });
    dlg.setLanes({ ReviewLane{"a", "a", ""} });
    QPushButton *dispatchBtn = findDispatchButton(&dlg);
    ASSERT_NE(dispatchBtn, nullptr) << "Dispatch to AI button not found";

    dlg.holdPrepare = true;
    dlg.startDispatch();
    ASSERT_TRUE(dlg.heldProceed);
    EXPECT_FALSE(dispatchBtn->isEnabled())
        << "Dispatch must stay off while the preparation runs";
    QCoreApplication::processEvents();
    EXPECT_EQ(dlg.composeCalls, 0) << "no job may start before the preparation proceeds";

    dlg.heldProceed();
    EXPECT_TRUE(pumpUntil([&] { return started == 1; }))
        << "the preparation's proceed step must start the round";
}

// INV-30 (ANTS-7320) — while a round's results are still being prepared,
// Dispatch is off, Re-review is refused and Fold-in does nothing; all three
// come back once the results are in.
TEST(ReviewDialogBase, INV30_BusyUntilResultsApplied) {
    Config cfg;
    cfg.setAiEndpoint(QStringLiteral("http://127.0.0.1:9/v1/chat/completions"));
    TestReviewDialog dlg(QString(), nullptr, &cfg);
    int started = 0;
    dlg.setJobRunner([&](const LlmJob &, std::function<void(const LlmResult &)>) {
        ++started;
    });
    dlg.setLanes({ ReviewLane{"a", "a", ""} });
    QPushButton *dispatchBtn = findDispatchButton(&dlg);
    ASSERT_NE(dispatchBtn, nullptr) << "Dispatch to AI button not found";
    QPushButton *foldBtn = nullptr;
    for (QPushButton *b : dlg.findChildren<QPushButton *>())
        if (b->text() == QStringLiteral("Fold into ROADMAP")) foldBtn = b;
    ASSERT_NE(foldBtn, nullptr) << "Fold into ROADMAP button not found";

    bool applied = false;
    dlg.runOffGuiThread([&applied]() -> std::function<void()> {
        return [&applied] { applied = true; };
    });
    EXPECT_FALSE(dispatchBtn->isEnabled()) << "Dispatch must be off while results are applied";
    dlg.redispatch({ QStringLiteral("a") });
    foldBtn->click();
    EXPECT_EQ(dlg.foldInCalls, 0) << "Fold-in must wait for the results";

    ASSERT_TRUE(pumpUntil([&] { return applied; }));
    QCoreApplication::processEvents();
    EXPECT_EQ(started, 0) << "Re-review must be refused while results are applied";
    EXPECT_TRUE(dispatchBtn->isEnabled());
    foldBtn->click();
    EXPECT_EQ(dlg.foldInCalls, 1);
}

// INV-21 (regression) — starting a dispatch round disables the "Dispatch
// to AI" button so a second click cannot re-run startDispatch mid-round
// (which would clear m_reports and pay for every lane twice); the button
// re-enables once the round finishes (endpoint still dispatchable).
TEST(ReviewDialogBase, INV21_DispatchButtonDisabledDuringRound) {
    Config cfg;
    cfg.setAiEndpoint(QStringLiteral("http://127.0.0.1:9/v1/chat/completions"));
    TestReviewDialog dlg(QString(), nullptr, &cfg);

    std::vector<std::function<void(const LlmResult &)>> pending;
    dlg.setJobRunner([&](const LlmJob &,
                        std::function<void(const LlmResult &)> done) {
        pending.push_back(std::move(done));
    });
    dlg.setLanes({ ReviewLane{"a", "a", ""}, ReviewLane{"b", "b", ""} });

    QPushButton *dispatchBtn = findDispatchButton(&dlg);
    ASSERT_NE(dispatchBtn, nullptr) << "Dispatch to AI button not found";
    ASSERT_TRUE(dispatchBtn->isEnabled());

    dlg.startDispatch();
    EXPECT_FALSE(dispatchBtn->isEnabled())
        << "Dispatch must be disabled once a round is in flight";

    ASSERT_TRUE(pumpUntil([&] { return pending.size() == 2u; }));
    for (auto &done : pending) {
        LlmResult r;
        r.ok = true;
        r.text = QStringLiteral("ok");
        done(r);
    }
    EXPECT_TRUE(dispatchBtn->isEnabled())
        << "Dispatch must re-enable once the round finishes";

    // A Re-review round does the same, also when one of its lanes fails.
    pending.clear();
    dlg.redispatch({ "a", "b" });
    EXPECT_FALSE(dispatchBtn->isEnabled())
        << "Dispatch must be disabled during a redispatch round";
    ASSERT_TRUE(pumpUntil([&] { return pending.size() == 2u; }));
    LlmResult failed;
    failed.ok = false;
    failed.error = QStringLiteral("connection refused");
    LlmResult fine;
    fine.ok = true;
    fine.text = QStringLiteral("ok");
    pending[0](failed);
    EXPECT_FALSE(dispatchBtn->isEnabled())
        << "Dispatch re-enabled with a lane still running";
    pending[1](fine);
    EXPECT_TRUE(dispatchBtn->isEnabled())
        << "Dispatch must re-enable after a round with a failed lane";
}

// INV-22 (regression) — startDispatch with no lanes must not start a
// round at all. LlmDispatcher::enqueue({}) used to run pump()
// unconditionally and emit allFinished for a batch that never existed;
// redispatch already guards on `!jobs.isEmpty()` (see INV-15 in
// tests/features/llm_dispatcher/spec.md) but startDispatch did not.
TEST(ReviewDialogBase, INV22_StartDispatchNoLanesStartsNoRound) {
    Config cfg;
    cfg.setAiEndpoint(QStringLiteral("http://127.0.0.1:9/v1/chat/completions"));
    TestReviewDialog dlg(QString(), nullptr, &cfg);
    dlg.setJobRunner([](const LlmJob &, const std::function<void(const LlmResult &)>&) {
        FAIL() << "no lane means no job should ever be run";
    });
    // No setLanes call: m_lanes stays empty.

    QPushButton *dispatchBtn = findDispatchButton(&dlg);
    ASSERT_NE(dispatchBtn, nullptr) << "Dispatch to AI button not found";

    dlg.startDispatch();

    EXPECT_EQ(dlg.allCollectedCalls, 0);
    EXPECT_TRUE(dispatchBtn->isEnabled())
        << "no round started; Dispatch must stay enabled";
}

namespace {
// A synchronous "every job succeeds" runner — shared by the two INV-23
// cases below. Records how many jobs it ran so a test can assert the
// round still executed despite (or without) the warning.
LlmDispatcher::JobRunner countingOkRunner(int *calls) {
    return [calls](const LlmJob &, const std::function<void(const LlmResult &)> &done) {
        ++*calls;
        LlmResult r;
        r.ok = true;
        r.text = QStringLiteral("ok");
        done(r);
    };
}
}  // namespace

// ANTS-5010 — INV-23: startDispatch/redispatch with a keyless remote
// plain-http endpoint show LlmClient::plaintextPromptWarning's text on
// statusLabel(), from BOTH dispatch entry points, and the round still
// runs. The warning must not survive a live switch to https (MainWindow
// reloads Config in place while the dialog is open). Stub source-first:
// beginRound() does not yet call plaintextPromptWarning at all, so this
// test is expected to fail RED against src/reviewdialogbase.cpp.
TEST(ReviewDialogBase, INV23_PlaintextPromptWarningLabelBothEntryPoints) {
    Config cfg;
    const QString host = QStringLiteral("192.0.2.1");   // TEST-NET-1
    cfg.setAiEndpoint(QStringLiteral("http://%1/v1/chat/completions").arg(host));
    // Config persists to the bundle's sandboxed config.json, so a key an
    // earlier test set (the keyed case below) would otherwise be read here.
    cfg.setAiApiKey(QString());
    TestReviewDialog dlg(QString(), nullptr, &cfg);

    int calls = 0;
    dlg.setJobRunner(countingOkRunner(&calls));
    dlg.setLanes({ ReviewLane{"a", "a", ""} });

    const QString expected = QStringLiteral(
        "Not encrypted: this request goes to %1 over plain http, so anyone "
        "on the network path can read it. Use https:// to protect it.")
        .arg(host);

    // Entry point 1: startDispatch.
    dlg.startDispatch();
    ASSERT_TRUE(pumpUntil([&] { return dlg.allCollectedCalls == 1; }));
    ASSERT_NE(dlg.statusLabel(), nullptr);
    EXPECT_EQ(dlg.statusLabel()->text(), expected)
        << "INV-23: startDispatch must show the plaintext-prompt warning; "
           "got: " << dlg.statusLabel()->text().toStdString();
    EXPECT_EQ(calls, 1) << "INV-23: the round must still run despite the warning";

    // Entry point 2: redispatch. Reset the label first so a stale value
    // from the previous round can't make this assertion pass vacuously.
    calls = 0;
    dlg.statusLabel()->clear();
    dlg.redispatch({ "a" });
    ASSERT_TRUE(pumpUntil([&] { return dlg.allCollectedCalls == 2; }));
    EXPECT_EQ(dlg.statusLabel()->text(), expected)
        << "INV-23: redispatch must show the same warning as startDispatch";
    EXPECT_EQ(calls, 1);

    // Live switch to https between rounds (MainWindow reloads Config in
    // place while the dialog is open) — the warning from the earlier
    // plain-http round must not survive.
    cfg.setAiEndpoint(QStringLiteral("https://%1/v1/chat/completions").arg(host));
    calls = 0;
    dlg.redispatch({ "a" });
    ASSERT_TRUE(pumpUntil([&] { return dlg.allCollectedCalls == 3; }));
    EXPECT_NE(dlg.statusLabel()->text(), expected)
        << "INV-23: a stale plaintext warning from an earlier plain-http "
           "round must not survive a switch to https";
    EXPECT_EQ(calls, 1) << "INV-23: the https round must still run";
}

// ANTS-5010 — INV-23 (negative cases): a loopback endpoint and a keyed
// endpoint must never show the warning, even though both are otherwise
// dispatchable.
TEST(ReviewDialogBase, INV23_NoWarningForLoopbackOrKeyedEndpoint) {
    const QString expectedSubstring = QStringLiteral("Not encrypted");

    {
        Config cfg;
        // Loopback, port nothing listens on — no request ever reaches a
        // server, per the spec's § 6 test-endpoint convention.
        cfg.setAiEndpoint(QStringLiteral("http://127.0.0.1:9/v1/chat/completions"));
        TestReviewDialog dlg(QString(), nullptr, &cfg);
        int calls = 0;
        dlg.setJobRunner(countingOkRunner(&calls));
        dlg.setLanes({ ReviewLane{"a", "a", ""} });
        dlg.startDispatch();
        ASSERT_TRUE(pumpUntil([&] { return dlg.allCollectedCalls == 1; }));
        ASSERT_NE(dlg.statusLabel(), nullptr);
        EXPECT_FALSE(dlg.statusLabel()->text().contains(expectedSubstring))
            << "INV-23: a loopback endpoint must not warn; got: "
            << dlg.statusLabel()->text().toStdString();
        EXPECT_EQ(calls, 1);
    }
    {
        Config cfg;
        cfg.setAiEndpoint(QStringLiteral("http://192.0.2.1/v1/chat/completions"));
        cfg.setAiApiKey(QStringLiteral("sk-secret"));
        TestReviewDialog dlg(QString(), nullptr, &cfg);
        int calls = 0;
        dlg.setJobRunner(countingOkRunner(&calls));
        dlg.setLanes({ ReviewLane{"a", "a", ""} });
        dlg.startDispatch();
        ASSERT_TRUE(pumpUntil([&] { return dlg.allCollectedCalls == 1; }));
        ASSERT_NE(dlg.statusLabel(), nullptr);
        EXPECT_FALSE(dlg.statusLabel()->text().contains(expectedSubstring))
            << "INV-23: a keyed endpoint must not warn; got: "
            << dlg.statusLabel()->text().toStdString();
        EXPECT_EQ(calls, 1);
    }
}

// INV-24 (ANTS-5082) — redispatch and setLanes are ignored while a round is
// in flight, so a mid-round click cannot clear the round's failures, queue a
// second job, or swap the lanes out from under it.
TEST(ReviewDialogBase, INV24_MidRoundRedispatchAndSetLanesIgnored) {
    TestReviewDialog dlg(QString(), nullptr, nullptr);
    std::vector<std::function<void(const LlmResult &)>> pending;
    int runs = 0;
    dlg.setJobRunner([&](const LlmJob &, std::function<void(const LlmResult &)> done) {
        ++runs;
        pending.push_back(std::move(done));
    });
    dlg.setLanes({ ReviewLane{"A", "A", ""}, ReviewLane{"B", "B", ""} });
    dlg.redispatch({ "A" });
    ASSERT_TRUE(pumpUntil([&] { return runs == 1; })) << "round A did not start";

    // Mid-round: both calls must be no-ops.
    dlg.redispatch({ "B" });
    // Read at once: the queued-job check below is a timed negative.
    ASSERT_NE(dlg.statusLabel(), nullptr);
    EXPECT_EQ(dlg.statusLabel()->text(), QStringLiteral("A review round is still running."))
        << "a mid-round redispatch was not refused";
    dlg.setLanes({ ReviewLane{"C", "C", ""} });

    LlmResult ok;
    ok.ok = true;
    ok.text = QStringLiteral("REPORT-A");
    ASSERT_FALSE(pending.empty());
    {
        auto done = std::move(pending.front());
        pending.erase(pending.begin());
        done(ok);
    }
    EXPECT_FALSE(pumpUntil([&] { return runs > 1; }, 200))
        << "a mid-round redispatch queued a second job";
    EXPECT_TRUE(dlg.reports().contains(QStringLiteral("A")));

    // After the round, lane B must still exist: setLanes did not swap lanes.
    dlg.redispatch({ "B" });
    EXPECT_TRUE(pumpUntil([&] { return runs == 2; }))
        << "lane B is gone: setLanes replaced the lanes mid-round";
    while (!pending.empty()) {
        auto done = std::move(pending.front());
        pending.erase(pending.begin());
        done(ok);
    }
}

// INV-25 (ANTS-5082) — a lane's brief is composed when its job starts, not when
// the round is queued, so no more briefs are held than jobs run at once. A
// dialog with no config runs two jobs at a time.
TEST(ReviewDialogBase, INV25_BriefComposedWhenJobStarts) {
    TestReviewDialog dlg(QString(), nullptr, nullptr);
    std::vector<std::function<void(const LlmResult &)>> pending;
    dlg.setJobRunner([&](const LlmJob &, std::function<void(const LlmResult &)> done) {
        pending.push_back(std::move(done));
    });
    QList<ReviewLane> lanes;
    QStringList ids;
    for (int i = 0; i < 5; ++i) {
        const QString id = QString::number(i);
        lanes << ReviewLane{ id, id, QString() };
        ids << id;
    }
    dlg.setLanes(lanes);
    dlg.redispatch(ids);
    EXPECT_EQ(dlg.composeCalls, 2)
        << "INV-25: every brief was composed when the round was queued";

    LlmResult ok;
    ok.ok = true;
    ok.text = QStringLiteral("r");
    ASSERT_TRUE(pumpUntil([&] { return !pending.empty(); }))
        << "setup: no job started";
    {
        auto done = std::move(pending.front());
        pending.erase(pending.begin());
        done(ok);
    }
    EXPECT_EQ(dlg.composeCalls, 3)
        << "INV-25: finishing a job did not compose the next lane's brief";

    for (int finished = 1; finished < 5; ++finished) {
        ASSERT_TRUE(pumpUntil([&] { return !pending.empty(); }))
            << "INV-25: job " << finished + 1 << " never started";
        auto done = std::move(pending.front());
        pending.erase(pending.begin());
        done(ok);
    }
    EXPECT_EQ(dlg.composeCalls, 5) << "INV-25: some lane was never composed";
    EXPECT_EQ(dlg.allCollectedCalls, 1);
}

// INV-26 (ANTS-5624) — a lane's brief is built on a worker thread, so a large
// lane does not freeze the dialog, and its apply step runs on the GUI thread
// before the job is sent.
TEST(ReviewDialogBase, INV26_BriefBuiltOnWorkerApplyBeforeSend) {
    TestReviewDialog dlg(QString(), nullptr, nullptr);
    QThread *const gui = QThread::currentThread();
    auto workThread = std::make_shared<std::atomic<QThread *>>(nullptr);
    QThread *applyThread = nullptr;
    bool appliedBeforeSend = false;
    dlg.work = [workThread, &applyThread] {
        workThread->store(QThread::currentThread());
        return TestReviewDialog::ComposedBrief{
            LlmRequest{}, [&applyThread] { applyThread = QThread::currentThread(); } };
    };
    dlg.setJobRunner([&](const LlmJob &, const std::function<void(const LlmResult &)> &done) {
        appliedBeforeSend = applyThread != nullptr;
        LlmResult r;
        r.ok = true;
        done(r);
    });
    dlg.setLanes({ ReviewLane{"a", "a", ""} });
    dlg.redispatch({ "a" });
    ASSERT_TRUE(pumpUntil([&] { return dlg.allCollectedCalls == 1; }));

    ASSERT_NE(workThread->load(), nullptr) << "INV-26: the brief work never ran";
    EXPECT_NE(workThread->load(), gui) << "INV-26: the brief was built on the GUI thread";
    EXPECT_EQ(applyThread, gui) << "INV-26: apply must run on the GUI thread";
    EXPECT_TRUE(appliedBeforeSend) << "INV-26: the job was sent before apply ran";
}

// INV-28 (ANTS-6655) — a brief that could not be built fails its lane with
// its own text; the runner is never called, so no model sees a stub prompt.
TEST(ReviewDialogBase, INV28_FailedBriefFailsLaneWithoutSending) {
    TestReviewDialog dlg(QString(), nullptr, nullptr);
    int sent = 0;
    dlg.work = [] {
        TestReviewDialog::ComposedBrief b;
        b.failure = QStringLiteral("brief broke");
        return b;
    };
    dlg.setJobRunner([&](const LlmJob &, const std::function<void(const LlmResult &)> &done) {
        ++sent;
        LlmResult r;
        r.ok = true;
        r.text = QStringLiteral("REPORT");
        done(r);
    });
    dlg.setLanes({ ReviewLane{"a", "a", ""} });
    dlg.redispatch({ "a" });
    ASSERT_TRUE(pumpUntil([&] { return dlg.allCollectedCalls == 1; }));

    EXPECT_EQ(sent, 0) << "INV-28: a failed brief was sent";
    EXPECT_FALSE(dlg.reports().contains(QStringLiteral("a")));
    ASSERT_NE(dlg.statusLabel(), nullptr);
    const QString status = dlg.statusLabel()->text();
    EXPECT_TRUE(status.contains(QStringLiteral("brief broke"))) << status.toStdString();
}

// INV-27 (ANTS-5624) — a dialog closed while a brief is being built drops
// the job: neither apply nor the runner runs on the destroyed dialog.
TEST(ReviewDialogBase, INV27_DialogClosedMidBuildDropsJob) {
    struct Shared {
        QSemaphore entered, release;
        std::atomic<bool> finished{false};
        int applied = 0;
        int sent = 0;
    };
    auto st = std::make_shared<Shared>();
    auto *dlg = new TestReviewDialog(QString(), nullptr, nullptr);
    dlg->work = [st] {
        st->entered.release();
        st->release.acquire();
        st->finished = true;
        return TestReviewDialog::ComposedBrief{ LlmRequest{}, [st] { ++st->applied; } };
    };
    dlg->setJobRunner([st](const LlmJob &, const std::function<void(const LlmResult &)> &) {
        ++st->sent;
    });
    dlg->setLanes({ ReviewLane{"a", "a", ""} });
    dlg->redispatch({ "a" });
    ASSERT_TRUE(st->entered.tryAcquire(1, 5000)) << "setup: the brief work never started";

    delete dlg;
    st->release.release();
    ASSERT_TRUE(pumpUntil([&] { return st->finished.load(); }));
    // Give a wrongly delivered completion every chance to land.
    pumpUntil([] { return false; }, 200);
    EXPECT_EQ(st->applied, 0) << "INV-27: apply ran after the dialog closed";
    EXPECT_EQ(st->sent, 0) << "INV-27: a job was sent after the dialog closed";
}

// INV-32 (ANTS-7014) — Stop ends a round: what was answered is collected, and
// nothing more is sent.
TEST(ReviewDialogBase, INV32_StopEndsTheRoundAndKeepsItsAnswers) {
    Config cfg;
    cfg.setAiEndpoint(QStringLiteral("http://127.0.0.1:9/v1/chat/completions"));
    TestReviewDialog dlg(QString(), nullptr, &cfg);
    QHash<QString, std::function<void(const LlmResult &)>> out;
    dlg.setJobRunner([&](const LlmJob &job, std::function<void(const LlmResult &)> done) {
        out.insert(job.id, std::move(done));
    });
    dlg.setLanes({ ReviewLane{"a", "a", ""}, ReviewLane{"b", "b", "about b"}, ReviewLane{"c", "c", ""},
                   ReviewLane{"d", "d", ""} });
    QPushButton *stop = findStopButton(&dlg);
    ASSERT_NE(stop, nullptr);
    EXPECT_FALSE(stop->isEnabled()) << "nothing runs";

    dlg.startDispatch();
    EXPECT_TRUE(stop->isEnabled());
    ASSERT_TRUE(pumpUntil([&] { return out.contains("a") && out.contains("b"); }));
    out.value("a")(answer("REPORT-A"));
    ASSERT_TRUE(pumpUntil([&] { return out.contains("c"); }));
    ASSERT_EQ(dlg.allCollectedCalls, 0);

    stop->click();
    EXPECT_EQ(dlg.allCollectedCalls, 1) << "a stopped round never ends";
    EXPECT_FALSE(stop->isEnabled());
    EXPECT_TRUE(findDispatchButton(&dlg)->isEnabled());
    EXPECT_EQ(dlg.reports(), (QHash<QString, QString>{{"a", "REPORT-A"}}));
    EXPECT_EQ(dlg.statusLabel()->text(), "Stopped with 1 of 4 lanes answered. The results leave out the rest.");
    EXPECT_EQ(dlg.answeredLanes(), QSet<QString>{"a"});
    EXPECT_EQ(laneTabText(&dlg, 0), "REPORT-A");
    for (const int lane : {1, 2, 3})
        EXPECT_EQ(laneTabText(&dlg, lane), "[Stopped before this lane was reviewed]") << lane;

    // An answer that comes after all changes nothing, and the follow-up to the
    // round is not sent.
    out.value("b")(answer("LATE"));
    QCoreApplication::processEvents();
    EXPECT_FALSE(dlg.reports().contains("b"));
    int followUps = 0;
    dlg.dispatchOne(LlmJob{"synthesis", {}}, [&followUps](const LlmResult &r) { followUps += r.ok ? 10 : 1; });
    EXPECT_EQ(followUps, 1);
    pumpUntil([] { return false; }, 100);
    EXPECT_FALSE(out.contains("d") || out.contains("synthesis")) << "sent after the stop";
    EXPECT_EQ(dlg.allCollectedCalls, 1);

    // A stopped re-review leaves the earlier answers standing.
    out.clear();
    dlg.redispatch({"a"});
    EXPECT_TRUE(dlg.statusLabel()->text().isEmpty());
    ASSERT_TRUE(pumpUntil([&] { return out.contains("a"); }));
    stop->click();
    EXPECT_EQ(dlg.reports().value("a"), "REPORT-A");
    EXPECT_EQ(laneTabText(&dlg, 0), "REPORT-A");
    EXPECT_EQ(dlg.statusLabel()->text(), "Stopped with 0 of 1 lanes answered. The rest keep their earlier answers.");

    // The next round runs as ever.
    out.clear();
    dlg.redispatch({"b"});
    ASSERT_TRUE(pumpUntil([&] { return out.contains("b"); }));
    out.value("b")(answer("REPORT-B"));
    EXPECT_EQ(dlg.reports().value("b"), "REPORT-B");
    EXPECT_TRUE(dlg.statusLabel()->text().isEmpty()) << dlg.statusLabel()->text().toStdString();
}

// INV-32 — a stop names the lanes that failed before it.
TEST(ReviewDialogBase, INV32_StopStillNamesAFailedLane) {
    Config cfg;
    cfg.setAiEndpoint(QStringLiteral("http://127.0.0.1:9/v1/chat/completions"));
    TestReviewDialog dlg(QString(), nullptr, &cfg);
    QHash<QString, std::function<void(const LlmResult &)>> out;
    dlg.setJobRunner([&](const LlmJob &job, std::function<void(const LlmResult &)> done) {
        out.insert(job.id, std::move(done));
    });
    dlg.setLanes({ ReviewLane{"a", "a", ""}, ReviewLane{"b", "b", ""} });
    dlg.startDispatch();
    ASSERT_TRUE(pumpUntil([&] { return out.size() == 2; }));
    LlmResult failed;
    failed.error = "HTTP 500";
    out.value("a")(failed);
    findStopButton(&dlg)->click();
    const QString failure = "AI request failed for a (HTTP 500) — those lanes are missing from the results.";
    EXPECT_EQ(dlg.statusLabel()->text(),
              "Stopped with 0 of 2 lanes answered. The results leave out the rest.\n" + failure);
    EXPECT_TRUE(laneTabText(&dlg, 0).contains("HTTP 500"));

    // So does one of the follow-up.
    out.clear();
    dlg.startDispatch();
    ASSERT_TRUE(pumpUntil([&] { return out.size() == 2; }));
    out.value("a")(failed);
    out.value("b")(answer("REPORT-B"));
    ASSERT_EQ(dlg.allCollectedCalls, 2);
    EXPECT_FALSE(findStopButton(&dlg)->isEnabled()) << "the round is over";
    dlg.dispatchOne(LlmJob{"synthesis", {}}, [](const LlmResult &) {});
    findStopButton(&dlg)->click();
    const QString stopped = "Stopped before a new summary was written.\n" + failure;
    EXPECT_EQ(dlg.statusLabel()->text(), stopped);

    // The hint about a missing address gives the message back.
    cfg.setAiEndpoint(QString());
    dlg.startDispatch();
    EXPECT_NE(dlg.statusLabel()->text(), stopped);
    cfg.setAiEndpoint(QStringLiteral("http://127.0.0.1:9/v1/chat/completions"));
    dlg.show();
    dlg.activateWindow();
    EXPECT_TRUE(pumpUntil([&] { return dlg.statusLabel()->text() == stopped; })) << dlg.statusLabel()->text().toStdString();
}

// INV-35 (ANTS-7014) — while the results are put together, a stop keeps the
// follow-up from being sent.
TEST(ReviewDialogBase, INV35_StopWhileTheResultsArePutTogether) {
    Config cfg;
    cfg.setAiEndpoint(QStringLiteral("http://127.0.0.1:9/v1/chat/completions"));
    TestReviewDialog dlg(QString(), nullptr, &cfg);
    QStringList sent;
    dlg.setJobRunner([&](const LlmJob &job, const std::function<void(const LlmResult &)> &done) {
        sent << job.id;
        done(answer("REPORT"));
    });
    dlg.setLanes({ ReviewLane{"a", "a", ""} });
    QPushButton *stop = findStopButton(&dlg);
    QSemaphore collect;
    int followUps = 0;
    dlg.roundEnd = [&] {
        dlg.runOffGuiThread([&]() -> std::function<void()> {
            collect.acquire();
            return [&] {
                dlg.dispatchOne(LlmJob{"synthesis", {}}, [&](const LlmResult &r) { followUps += r.ok ? 10 : 1; });
            };
        });
    };
    dlg.startDispatch();
    ASSERT_TRUE(pumpUntil([&] { return dlg.allCollectedCalls == 1; }));
    EXPECT_TRUE(stop->isEnabled());
    stop->click();
    EXPECT_EQ(dlg.statusLabel()->text(), "Stopped before a new summary was written.");
    collect.release();
    EXPECT_TRUE(pumpUntil([&] { return followUps > 0; }));
    EXPECT_EQ(followUps, 1);
    EXPECT_EQ(sent, QStringList{"a"});

    // Not stopped, it goes out, and Stop is off once it is answered.
    dlg.startDispatch();
    collect.release();
    EXPECT_TRUE(pumpUntil([&] { return followUps > 1; }));
    EXPECT_EQ(followUps, 11);
    EXPECT_TRUE(pumpUntil([&] { return !stop->isEnabled(); }));
}

// INV-33 (ANTS-7014) — a stop before a request is out: while the round is
// prepared, and while a lane's brief is built.
TEST(ReviewDialogBase, INV33_StopBeforeAnythingIsSent) {
    Config cfg;
    cfg.setAiEndpoint(QStringLiteral("http://127.0.0.1:9/v1/chat/completions"));
    TestReviewDialog dlg(QString(), nullptr, &cfg);
    int sent = 0;
    dlg.setJobRunner([&](const LlmJob &, const std::function<void(const LlmResult &)> &) { ++sent; });
    dlg.setLanes({ ReviewLane{"a", "a", ""} });
    QPushButton *stop = findStopButton(&dlg);

    dlg.holdPrepare = true;
    dlg.startDispatch();
    EXPECT_TRUE(stop->isEnabled());
    stop->click();
    EXPECT_FALSE(stop->isEnabled());
    dlg.heldProceed();
    EXPECT_EQ(dlg.composeCalls, 0);
    EXPECT_EQ(dlg.statusLabel()->text(), "Stopped before anything was sent.");
    EXPECT_TRUE(findDispatchButton(&dlg)->isEnabled());

    dlg.holdPrepare = false;
    QSemaphore entered, release;
    std::atomic<int> applied{0};
    dlg.work = [&] {
        entered.release();
        release.acquire();
        return TestReviewDialog::ComposedBrief{ LlmRequest{}, [&applied] { ++applied; } };
    };
    dlg.startDispatch();
    const bool building = entered.tryAcquire(1, 5000);
    stop->click();
    EXPECT_EQ(dlg.statusLabel()->text(), "Stopping the review…");
    EXPECT_FALSE(findDispatchButton(&dlg)->isEnabled()) << "the round has yet to end";
    release.release();
    ASSERT_TRUE(building);
    EXPECT_TRUE(pumpUntil([&] { return dlg.allCollectedCalls == 1; }));
    EXPECT_EQ(sent, 0);
    EXPECT_EQ(applied, 0);
    EXPECT_TRUE(pumpUntil([&] { return findDispatchButton(&dlg)->isEnabled(); }));
}

// INV-34 (ANTS-7014) — the follow-up can be stopped, and a stop hangs up: the
// service sees that nobody waits for the answer.
TEST(ReviewDialogBase, INV34_StopHangsUp) {
    QTcpServer service;
    ASSERT_TRUE(service.listen(QHostAddress::LocalHost));
    LlmJob job;
    job.id = QStringLiteral("synthesis");
    job.request.endpoint = QStringLiteral("http://127.0.0.1:%1/v1/chat/completions").arg(service.serverPort());
    TestReviewDialog dlg(QString(), nullptr, nullptr);
    int answers = 0;
    dlg.dispatchOne(job, [&answers](const LlmResult &r) { answers += r.ok ? 10 : 1; });
    ASSERT_TRUE(pumpUntil([&] { return service.hasPendingConnections(); }));
    QTcpSocket *call = service.nextPendingConnection();
    ASSERT_TRUE(pumpUntil([&] { return call->bytesAvailable() > 0; }));

    QPushButton *stop = findStopButton(&dlg);
    ASSERT_TRUE(stop->isEnabled());
    stop->click();
    EXPECT_EQ(answers, 1);
    EXPECT_EQ(dlg.statusLabel()->text(), "Stopped before a new summary was written.");
    EXPECT_TRUE(pumpUntil([&] { return call->state() == QAbstractSocket::UnconnectedState; }));
    EXPECT_EQ(answers, 1);
    EXPECT_FALSE(stop->isEnabled());
}
