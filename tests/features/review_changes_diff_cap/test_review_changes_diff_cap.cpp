// Feature-conformance test for spec.md (ANTS-5059) — the Review Changes
// diff has no size cap and is rebuilt/rendered as HTML on the GUI thread
// on every change burst.
//
// Three RED invariants (defect still live as of this test's authoring) and
// one GUARD (must already hold and must keep holding):
//   INV-1 (RED, behavioural)   — a multi-MiB rewrite of a tracked file is
//                                 capped and the render says so.
//   INV-2 (RED, behavioural)   — the probe QProcesses are children of the
//                                 dialog, not of the caller's widget.
//   INV-3 (RED, source-scrape) — a generation/round counter gates a stale
//                                 refresh's render.
//   INV-4 (GUARD, behavioural) — an ordinary small diff still renders in
//                                 full, with no truncation notice.
//
// A fifth, separately-reported RED invariant (ANTS-5128, still live):
//   INV-5 (RED, behavioural)   — closing the dialog must cancel its probe
//                                 QProcesses before they are destroyed, so
//                                 none is destroyed while still running and
//                                 no probe handler runs against a dialog
//                                 mid-teardown.
//
// See spec.md for the full contract, rationale, and why each check is
// shaped the way it is.

#include "diffviewer.h"

#include "../../_support/srcgrep.h"
#include "../../_support/heapfill.h"
#include "../../_support/xdg_guard.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDialog>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFont>
#include <QPointer>
#include <QLabel>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSet>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QTextDocument>
#include <QTextStream>
#include <QThread>
#include <QThreadPool>
#include <QUrl>
#include <QWidget>

#include <cstdio>
#include <optional>
#include <regex>
#include <string>
#include <utility>

#include <gtest/gtest.h>
#include "../../_support/testfiles.h"

#ifdef __GLIBC__
#include <malloc.h>
#endif

#ifndef SRC_DIFFVIEWER_CPP_PATH
#  error "SRC_DIFFVIEWER_CPP_PATH compile definition required"
#endif

namespace {

bool gitOnPath() {
    return !QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty();
}

// Run a git subcommand in `cwd`; true on exit 0. Mirrors
// tests/features/roadmap_inprogress_age's runGit() helper.
bool runGit(const QString &cwd, const QStringList &args) {
    QProcess p;
    p.setWorkingDirectory(cwd);
    p.start(QStringLiteral("git"), args);
    if (!p.waitForStarted(5000)) return false;
    if (!p.waitForFinished(60000)) {
        p.kill();
        return false;
    }
    return p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
}

bool writeTextFile(const QString &path, const QString &content) {
    return ants_test::writeFile(path, content);
}

// git init + local identity + first commit of `relPath` == `content1`.
// A LOCAL identity (not global) so the fixture never depends on — or
// touches — the host's git config.
bool makeRepoAndCommit(const QString &dir, const QString &relPath,
                       const QString &content1) {
    if (!runGit(dir, {QStringLiteral("init"), QStringLiteral("-q")})) return false;
    if (!runGit(dir, {QStringLiteral("config"), QStringLiteral("user.name"),
                      QStringLiteral("Test")})) return false;
    if (!runGit(dir, {QStringLiteral("config"), QStringLiteral("user.email"),
                      QStringLiteral("test@example.com")})) return false;
    if (!writeTextFile(dir + QLatin1Char('/') + relPath, content1)) return false;
    if (!runGit(dir, {QStringLiteral("add"), relPath})) return false;
    if (!runGit(dir, {QStringLiteral("commit"), QStringLiteral("-q"),
                      QStringLiteral("-m"), QStringLiteral("initial")})) return false;
    return true;
}

// Pump the event loop until `pred()` is true or `budgetMs` elapses. The
// diffviewer's probes are async QProcess callbacks, so this is how the
// test observes finalize() having run — same shape as
// tests/features/tree_watcher's pumpUntil().
template <typename Pred>
bool pumpUntil(Pred pred, int budgetMs) {
    QElapsedTimer t;
    t.start();
    while (!pred() && t.elapsed() < budgetMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    }
    return pred();
}

// The dialog starts with a "Loading git status..." placeholder (see
// diffviewer.cpp) and replaces it wholesale once every probe has
// finished and finalize() has rendered. Its disappearance is the signal
// that the async round is done, regardless of how big the real diff is.
bool waitForRealRender(QTextBrowser *viewer, int budgetMs) {
    return pumpUntil([viewer] {
        return !viewer->toPlainText().contains(QStringLiteral("Loading git status"));
    }, budgetMs);
}

// Extract the refresh code (struct ReviewView through diffviewer::show) from the RAW (uncommented) source, so
// the end anchor `}  // namespace diffviewer` — itself a comment — still
// matches. Comments are stripped from the EXTRACTED substring afterward,
// by the one caller that needs a comment-free search space (INV-3).
std::string showBodyRaw(const std::string &src) {
    const std::string sig = "struct ReviewView {";
    const auto start = src.find(sig);
    if (start == std::string::npos) return {};
    const auto end = src.find("}  // namespace diffviewer", start);
    return src.substr(start, end == std::string::npos ? std::string::npos
                                                       : end - start);
}

// Sink for Qt's own warnings during the close-while-running window.
// qInstallMessageHandler takes a plain function pointer, so the captured
// text has to live at file scope.
QStringList g_qtMessages;
bool g_capturing = false;

void captureQtMessage(QtMsgType type, const QMessageLogContext &ctx,
                      const QString &msg) {
    if (g_capturing) g_qtMessages << msg;
    Q_UNUSED(type);
    Q_UNUSED(ctx);
}

}  // namespace

// ---------------------------------------------------------------------
// INV-1 (RED, behavioural) — the patch has no byte cap.
// ---------------------------------------------------------------------
TEST(ReviewChangesDiffCap, LargeDiffIsCappedAndTruncated) {
    if (!gitOnPath()) GTEST_SKIP() << "git not in PATH";

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dir = tmp.path();

    ASSERT_TRUE(makeRepoAndCommit(dir, QStringLiteral("big.txt"),
        QStringLiteral("line one\nline two\nline three\nline four\nline five\n")))
        << "git fixture setup failed";

    // Rewrite the TRACKED file with ~100,000 distinct lines, uncommitted —
    // the ANTS-5059 scenario (a lockfile / minified bundle / regenerated
    // ROADMAP.md rewrite): `git diff --stat --patch HEAD` renders the
    // whole thing, several MiB, as one HTML string built on the GUI
    // thread.
    QString big;
    constexpr int kLines = 100000;
    big.reserve(qsizetype{kLines} * 28);
    for (int i = 0; i < kLines; ++i) {
        big += QStringLiteral("line %1 xxxxxxxxxxxxxxxxxxxxx\n")
                   .arg(i, 6, 10, QLatin1Char('0'));
    }
    ASSERT_TRUE(writeTextFile(dir + QStringLiteral("/big.txt"), big));
    const qint64 rawApproxBytes = big.toUtf8().size();
    ASSERT_GT(rawApproxBytes, 2 * 1024 * 1024)
        << "fixture diff should be several MiB; got only " << rawApproxBytes
        << " bytes — widen the fixture before trusting this test's result";

    // A real parent: before ANTS-5059, show() used it as the context object
    // of every probe callback, and Qt refuses a null context, so with
    // nullptr no probe would ever report back.
    QWidget host;
    QDialog *dialog = diffviewer::show(&host, dir, QStringLiteral("Dark"));
    ASSERT_NE(dialog, nullptr);
    auto *viewer = dialog->findChild<QTextBrowser *>();
    ASSERT_NE(viewer, nullptr)
        << "Review Changes dialog has no QTextBrowser child — widget "
           "topology changed, test harness needs updating";

    // Generous: pre-fix, this is exactly the multi-second-to-tens-of-
    // seconds GUI-thread freeze ANTS-5059 describes; it must still
    // finish, just slowly.
    const bool rendered = waitForRealRender(viewer, 120000);
    ASSERT_TRUE(rendered)
        << "diff viewer never replaced its loading placeholder within "
           "120s of a large-diff refresh";

    const QString text = viewer->toPlainText();
    // Generous bound (2 MiB) against the intended ~1 MiB cap, well below
    // the several-MiB raw diff, and matching wording containing
    // "truncated" the way the existing New-files 200 KB cap already
    // does (see diffviewer.cpp's "(truncated at 200 KB)").
    EXPECT_LT(text.size(), 2 * 1024 * 1024)
        << "viewer text is " << text.size() << " bytes (raw diff fixture "
           "was " << rawApproxBytes << " bytes) — the diff patch has no "
           "byte cap (ANTS-5059)";
    EXPECT_TRUE(text.contains(QStringLiteral("truncated")))
        << "viewer text does not mention truncation for a multi-MiB diff "
           "(ANTS-5059 — the patch is rendered in full, uncapped). Viewer "
           "text size: " << text.size() << " bytes";

    dialog->close();
    QCoreApplication::processEvents();
}

// ---------------------------------------------------------------------
// INV-2 (RED, behavioural) — probe QProcesses are children of the
// caller's widget, not of the dialog, so closing the dialog cannot kill
// them.
// ---------------------------------------------------------------------
TEST(ReviewChangesDiffCap, ProbeProcessesParentedToDialog) {
    if (!gitOnPath()) GTEST_SKIP() << "git not in PATH";

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dir = tmp.path();
    ASSERT_TRUE(makeRepoAndCommit(dir, QStringLiteral("f.txt"),
                                  QStringLiteral("v1\n")))
        << "git fixture setup failed";
    ASSERT_TRUE(writeTextFile(dir + QStringLiteral("/f.txt"),
                              QStringLiteral("v2\n")));

    // Stand-in for MainWindow, the real-world `parent` argument.
    QWidget callerStandIn;

    QDialog *dialog = diffviewer::show(&callerStandIn, dir, QStringLiteral("Dark"));
    ASSERT_NE(dialog, nullptr);

    // Checked IMMEDIATELY after show() returns, with no processEvents()
    // in between: runProbes() constructs and starts all five git
    // QProcess objects synchronously inside show() (QProcess::start() is
    // async — it does not run or finish within the call), so they are
    // still alive as children of whatever they were parented to at this
    // point.
    //
    // This checks the dialog side only (not "callerStandIn has zero
    // QProcess children"): show() also spawns a `rev-parse` / `ls-files`
    // pair via reseed()/enumerate() for the live-refresh watcher, and the
    // fix's own scope note ("Fix: cap the patch bytes ... and cancel
    // superseded probes with a generation counter") only commits to
    // reparenting "the probe QProcesses" — not necessarily every process
    // the dialog ever spawns. Asserting the caller ends up with zero
    // QProcess children would bind this test to an implementation
    // decision the roadmap item doesn't make. Asserting the dialog gets
    // at least one is the part every reading of the fix agrees on, and it
    // is false today.
    // Probes only: the watcher's rev-parse is also parented inside the
    // dialog, so a bare child count would not see a probe move out.
    int dialogProbes = 0;
    for (QProcess *p : dialog->findChildren<QProcess *>())
        if (p->arguments().contains(QStringLiteral("status"))
            || p->arguments().contains(QStringLiteral("diff")))
            ++dialogProbes;
    EXPECT_GT(dialogProbes, 0)
        << "no status or diff probe is parented to the Review Changes dialog right "
           "after show() returns — the probe processes are parented to "
           "the caller's widget instead, so closing the dialog cannot "
           "kill them (ANTS-5059)";

    dialog->close();
    QCoreApplication::processEvents();
}

// ---------------------------------------------------------------------
// INV-3 (RED, source-scrape) — a generation/round counter gates a stale
// refresh's render.
// ---------------------------------------------------------------------
TEST(ReviewChangesDiffCap, GenerationCheckGatesStaleRender) {
    const std::string raw = ants_test::slurpFile(SRC_DIFFVIEWER_CPP_PATH);
    ASSERT_FALSE(raw.empty()) << "cannot read " << SRC_DIFFVIEWER_CPP_PATH;

    const std::string bodyRaw = showBodyRaw(raw);
    ASSERT_FALSE(bodyRaw.empty())
        << "cannot locate `struct ReviewView {` in "
        << SRC_DIFFVIEWER_CPP_PATH << " — signature changed, test needs "
           "updating";
    // Comments stripped so a rationale comment naming "generation" (as
    // this very test's own comments do, describing the fix) can never
    // satisfy the check in place of real code.
    const std::string body = ants_test::stripComments(bodyRaw);

    int failures = 0;
    auto fail = [&](const char *what) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    };

    // Spelling-tolerant needles: an identifier containing "generation",
    // "epoch", "sequence", or "seq" (case-insensitive). "generation" is
    // this codebase's existing convention for exactly this shape —
    // `m_sendGeneration` / `++m_sendGeneration` in src/llmclient.cpp,
    // `autoProfileRulesGeneration()` in src/config.h — so it is the most
    // likely spelling; the others are accepted so a differently-named
    // but equivalent counter still passes.
    static const std::regex reBump(
        R"(\+\+\s*(?:[A-Za-z0-9_]+(?:\.|->))*[A-Za-z0-9_]*(generation|epoch|sequence|seq)[A-Za-z0-9_]*\b)"
        R"(|\b[A-Za-z0-9_]*(generation|epoch|sequence|seq)[A-Za-z0-9_]*\s*\+\+)",
        std::regex::icase);
    if (!std::regex_search(body, reBump))
        fail("no `++` bump on a generation/epoch/sequence/seq-named counter "
             "found in diffviewer::show — a refresh round that isn't "
             "tagged as a new generation can't be told apart from a "
             "superseded one (ANTS-5059)");

    // A comparison that gates an early return — e.g.
    // `if (state->generation != *currentGeneration) return;`, mirroring
    // the `if (gen != m_sendGeneration) return;` shape in
    // src/llmclient.cpp's emitDeferredError().
    static const std::regex reGate(
        R"(if\s*\([^)]*\b[A-Za-z0-9_]*(generation|epoch|sequence|seq)[A-Za-z0-9_]*\b[^)]*(!=|==)[^)]*\)\s*\{?\s*return)",
        std::regex::icase);
    std::smatch gateMatch;
    const bool hasGate = std::regex_search(body, gateMatch, reGate);
    if (!hasGate)
        fail("no `if (...generation/epoch/sequence/seq... != ...) return` "
             "(or `==`) guard found — finalize has no way to refuse "
             "rendering a round that is no longer the newest, so an older "
             "slow diff can overwrite a newer view (ANTS-5059)");

    const auto setHtmlPos = body.find("view.viewer->setHtml(");
    if (setHtmlPos == std::string::npos) {
        fail("cannot locate `view.viewer->setHtml(` anchor in the "
             "comment-stripped function body");
    } else if (hasGate) {
        const auto gatePos =
            static_cast<std::string::size_type>(gateMatch.position(0));
        if (gatePos >= setHtmlPos)
            fail("the generation/epoch/sequence/seq guard appears AFTER "
                 "`view.viewer->setHtml(` — it must gate the render, not "
                 "follow it (ANTS-5059)");
    }

    if (failures > 0) {
        std::fprintf(stderr,
            "\n%d invariant(s) failed — see spec.md INV-3\n", failures);
        FAIL();
    }
}

// ---------------------------------------------------------------------
// INV-4 (GUARD, behavioural) — an ordinary small diff still renders in
// full, with no truncation notice. Must hold before AND after the fix.
// ---------------------------------------------------------------------
TEST(ReviewChangesDiffCap, SmallDiffRendersFullyNoTruncationNotice) {
    if (!gitOnPath()) GTEST_SKIP() << "git not in PATH";

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dir = tmp.path();
    ASSERT_TRUE(makeRepoAndCommit(dir, QStringLiteral("small.txt"),
        QStringLiteral("alpha\nbeta\ngamma\n")))
        << "git fixture setup failed";
    ASSERT_TRUE(writeTextFile(dir + QStringLiteral("/small.txt"),
        QStringLiteral("alpha\nUNIQUE_MARKER_ANTS5059\ngamma\n")));

    // A real parent: before ANTS-5059, show() used it as the context object
    // of every probe callback, and Qt refuses a null context, so with
    // nullptr no probe would ever report back.
    QWidget host;
    QDialog *dialog = diffviewer::show(&host, dir, QStringLiteral("Dark"));
    ASSERT_NE(dialog, nullptr);
    auto *viewer = dialog->findChild<QTextBrowser *>();
    ASSERT_NE(viewer, nullptr);

    const bool rendered = waitForRealRender(viewer, 30000);
    ASSERT_TRUE(rendered)
        << "diff viewer never replaced its loading placeholder within "
           "30s of an ordinary small-diff refresh";

    const QString text = viewer->toPlainText();
    EXPECT_TRUE(text.contains(QStringLiteral("UNIQUE_MARKER_ANTS5059")))
        << "an ordinary small diff did not render its own added line — "
           "viewer text was:\n" << text.left(2000).toStdString();
    EXPECT_FALSE(text.contains(QStringLiteral("truncated")))
        << "an ordinary small diff carries a truncation notice it should "
           "not — viewer text was:\n" << text.left(2000).toStdString();

    dialog->close();
    QCoreApplication::processEvents();
}

// ---------------------------------------------------------------------
// INV-5 (RED, behavioural — ANTS-5128) — closing the dialog while its
// probe QProcesses are still running must not block the GUI thread in
// ~QProcess::waitForFinished(), and must not re-enter a probe's
// finished/errorOccurred handler against a dialog mid-teardown.
// ---------------------------------------------------------------------
TEST(ReviewChangesDiffCap, ClosingDoesNotDestroyRunningProbes) {
    if (!gitOnPath()) GTEST_SKIP() << "git not in PATH";

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dir = tmp.path();
    // Built with the REAL git — runGit()/makeRepoAndCommit() resolve "git"
    // via the untouched process PATH, before the slow shim below exists.
    ASSERT_TRUE(makeRepoAndCommit(dir, QStringLiteral("f.txt"),
                                  QStringLiteral("v1\n")))
        << "git fixture setup failed";
    ASSERT_TRUE(writeTextFile(dir + QStringLiteral("/f.txt"),
                              QStringLiteral("v2\n")));

    // A slow `git` shim, first on PATH, so every probe is still running
    // when the dialog closes. A real probe on a one-file repo finishes in
    // milliseconds, which is why this defect reached main: it is only
    // reachable while a probe is in flight, and only a loaded CI runner
    // was slow enough to get there.
    QTemporaryDir shimDir;
    ASSERT_TRUE(shimDir.isValid());
    const QString shimPath = shimDir.path() + QStringLiteral("/git");
    ASSERT_TRUE(writeTextFile(shimPath, QStringLiteral("#!/bin/sh\nsleep 6\n")))
        << "could not write the slow git shim";
    ASSERT_TRUE(QFile::setPermissions(shimPath,
        QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner |
        QFile::ReadGroup | QFile::ExeGroup | QFile::ReadOther | QFile::ExeOther))
        << "could not make the slow git shim executable";

    std::optional<ants_test::XdgGuard> env(std::in_place);
    env->setEnv("PATH", shimDir.path().toUtf8() + ":" + qgetenv("PATH"));

    QWidget host;
    QDialog *dialog = diffviewer::show(&host, dir, QStringLiteral("Dark"));

    // Every QProcess show() starts is launched synchronously inside that
    // call, so the real PATH goes back now — before any assertion that
    // could return early and leave a later test in this binary running
    // against the shim.
    env.reset();

    ASSERT_NE(dialog, nullptr);
    QPointer<QDialog> guard(dialog);

    const auto probes = dialog->findChildren<QProcess *>();
    ASSERT_FALSE(probes.isEmpty())
        << "no QProcess is parented to the dialog right after show() — "
           "cannot exercise the close-while-running path (fixture or "
           "parentage regressed)";

    // The probes must be RUNNING, not merely Starting. ~QProcess takes a
    // different path for a process that never reached Running: it emits
    // nothing, so closing during Starting exercises none of this and the
    // test would pass while the defect is live. Measured 2026-09-12.
    ASSERT_TRUE(pumpUntil([&probes] {
        for (QProcess *p : probes)
            if (p->state() != QProcess::Running) return false;
        return true;
    }, 10000))
        << "the probe processes never reached Running — the slow-git shim "
           "did not take effect, so this run cannot discriminate the defect";

    g_qtMessages.clear();
    g_capturing = true;
    QtMessageHandler previous = qInstallMessageHandler(captureQtMessage);
    dialog->close();
    const bool destroyed = pumpUntil([&guard] { return guard.isNull(); }, 20000);
    g_capturing = false;
    qInstallMessageHandler(previous);

    ASSERT_TRUE(destroyed)
        << "the dialog was not destroyed after close() while its git probes "
           "were still running (ANTS-5128)";

    // Qt warns whenever a QProcess is destroyed in a running state — which
    // is the defect itself: the dialog's destructor deletes its running
    // probe children, and ~QProcess then re-emits finished() into a handler
    // that dereferences QPointer<QDialog> on a dialog already degraded to
    // QWidget (UBSan: "downcast of address ... object is of type QWidget").
    // Closing must cancel the probes BEFORE they are destroyed, so no probe
    // is ever destroyed while running.
    QStringList destroyedWhileRunning;
    for (const QString &m : std::as_const(g_qtMessages)) {
        if (m.contains(QStringLiteral("Destroyed while process")))
            destroyedWhileRunning << m;
    }
    EXPECT_TRUE(destroyedWhileRunning.isEmpty())
        << "closing the dialog destroyed " << destroyedWhileRunning.size()
        << " still-running probe process(es) of " << probes.size()
        << "; Qt reported: "
        << destroyedWhileRunning.join(QStringLiteral(" | ")).toStdString()
        << " (ANTS-5128)";
}

namespace {
// Opens the dialog on `dir`, waits for its first render, and returns the
// viewer's text (its HTML when `asHtml`); empty if it never rendered.
QString renderOnce(const QString &dir, int budgetMs = 120000, bool asHtml = false) {
    QWidget host;
    QDialog *dialog = diffviewer::show(&host, dir, QStringLiteral("Dark"));
    if (!dialog) return {};
    auto *viewer = dialog->findChild<QTextBrowser *>();
    QString text;
    if (viewer && waitForRealRender(viewer, budgetMs))
        text = asHtml ? viewer->toHtml() : viewer->toPlainText();
    dialog->close();
    QCoreApplication::processEvents();
    return text;
}

// /proc/self/status field in KiB, or -1.
long procStatusKiB(const char *field) {
    QFile f(QStringLiteral("/proc/self/status"));
    if (!f.open(QIODevice::ReadOnly)) return -1;
    const QByteArray key = QByteArray(field) + ':';
    for (const QByteArray &line : f.readAll().split('\n'))
        if (line.startsWith(key)) return line.mid(key.size()).trimmed().split(' ').value(0).toLong();
    return -1;
}
}  // namespace

// ---------------------------------------------------------------------
// INV-6 (ANTS-6514) — New files has a budget: at most kMaxNewFiles files
// and about 1 MiB of content, then one line saying how many are left.
// ---------------------------------------------------------------------
TEST(ReviewChangesDiffCap, Ants6514NewFilesHaveABudget) {
    if (!gitOnPath()) GTEST_SKIP() << "git not in PATH";
    {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        ASSERT_TRUE(makeRepoAndCommit(tmp.path(), QStringLiteral("f.txt"),
                                      QStringLiteral("v1\n")));
        for (int i = 0; i < 200; ++i)
            ASSERT_TRUE(writeTextFile(tmp.filePath(QStringLiteral("n%1.txt").arg(i, 3, 10, QLatin1Char('0'))),
                                      QStringLiteral("x\n")));
        const QString text = renderOnce(tmp.path());
        ASSERT_FALSE(text.isEmpty()) << "the dialog never rendered";
        EXPECT_TRUE(text.contains(QStringLiteral("150 more new files")))
            << "200 untracked files did not stop at 50 with a count of the rest";
    }
    {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        ASSERT_TRUE(makeRepoAndCommit(tmp.path(), QStringLiteral("f.txt"),
                                      QStringLiteral("v1\n")));
        const QString body = QString(QStringLiteral("y").repeated(63) + QLatin1Char('\n')).repeated(480);
        for (int i = 0; i < 80; ++i)   // 80 files of 30 KiB: 2.4 MiB
            ASSERT_TRUE(writeTextFile(tmp.filePath(QStringLiteral("b%1.txt").arg(i, 2, 10, QLatin1Char('0'))), body));
        const QString text = renderOnce(tmp.path());
        ASSERT_FALSE(text.isEmpty()) << "the dialog never rendered";
        EXPECT_LT(text.size(), 3 * 512 * 1024)
            << "2.4 MiB of new files rendered as " << text.size() << " characters";
        EXPECT_TRUE(text.contains(QStringLiteral("more new files")));
    }
}

// ---------------------------------------------------------------------
// INV-7 (ANTS-6515) — the diff probe's output is read as git writes it
// and kept to the 1 MiB cap, so a huge diff never sits whole in memory.
// ---------------------------------------------------------------------
namespace {

constexpr int kRenderBudgetMs = 20000;

// Let the dialog's last pool work, the hand-back of freed memory, finish.
void settleMemory() {
    for (int i = 0; i < 3; ++i) {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
        QThreadPool::globalInstance()->waitForDone();
    }
}

// A repository whose one tracked file changed to `mib` MiB of new lines.
bool makeBigDiff(const QTemporaryDir &tmp, int mib) {
    if (!makeRepoAndCommit(tmp.path(), QStringLiteral("big.txt"), QStringLiteral("one\ntwo\n")))
        return false;
    QByteArray block;
    for (int i = 0; i < 32768; ++i)   // 1 MiB of 32-byte lines
        block += QByteArray::number(i).rightJustified(8, '0') + QByteArray(23, 'z') + '\n';
    QFile f(tmp.filePath(QStringLiteral("big.txt")));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    for (int r = 0; r < mib; ++r)
        if (f.write(block) != block.size()) return false;
    return true;
}

// How far one render raises peak memory, in MiB, or -1 where the peak cannot
// be reset.
long peakGrowthMiB(const QString &dir) {
    settleMemory();
    QFile clear(QStringLiteral("/proc/self/clear_refs"));
    if (!clear.open(QIODevice::WriteOnly) || clear.write("5") != 1) return -1;
    clear.close();
    const long before = procStatusKiB("VmRSS");
    const bool shown = !renderOnce(dir, kRenderBudgetMs).isEmpty();
    EXPECT_TRUE(shown) << "the dialog never rendered";
    return (procStatusKiB("VmHWM") - before) / 1024;
}

}  // namespace

TEST(ReviewChangesDiffCap, Ants6515DiffProbeMemoryIsBounded) {
#if defined(__SANITIZE_ADDRESS__)
    GTEST_SKIP() << "ASan keeps freed blocks resident, so the peak measures its quarantine";
#endif
    if (!gitOnPath()) GTEST_SKIP() << "git not in PATH";
    ants_test::stopHeapFill();   // ANTS-6915
    QTemporaryDir justOverCap, huge;
    ASSERT_TRUE(makeBigDiff(justOverCap, 2));
    ASSERT_TRUE(makeBigDiff(huge, 30));
    // Warm: first-call allocations, fonts, styles. Timed, because the probe
    // renders three times inside ctest's 60 s hang limit. Memory is the subject, not speed.
    QElapsedTimer warm;
    warm.start();
    if (renderOnce(huge.path(), kRenderBudgetMs).isEmpty() || warm.elapsed() > kRenderBudgetMs / 2)
        GTEST_SKIP() << "this host took over " << kRenderBudgetMs / 2000
                     << " s to render the diff; three renders could pass ctest's 60 s limit";

    // Both show the same 1 MiB, so what the 30 MiB one adds is what the
    // probe kept past its cap.
    const long small = peakGrowthMiB(justOverCap.path());
    const long big = peakGrowthMiB(huge.path());
    if (small < 0 || big < 0) GTEST_SKIP() << "cannot reset the peak (/proc/self/clear_refs)";
    std::fprintf(stderr, "Ants6515: peak growth %ld MiB for 2 MiB, %ld MiB for 30 MiB\n", small, big);
    EXPECT_LT(big - small, 20) << "a 30 MiB diff raised peak memory " << big
                               << " MiB, a 2 MiB one " << small << " MiB";
}

// INV-11 (ANTS-7956) — closing a large view gives its memory back.
TEST(ReviewChangesDiffCap, Ants7956ClosingGivesTheMemoryBack) {
#if defined(__SANITIZE_ADDRESS__)
    GTEST_SKIP() << "ASan keeps freed blocks resident";
#elif !defined(__GLIBC__)
    GTEST_SKIP() << "only glibc has malloc_trim";
#endif
    if (!gitOnPath()) GTEST_SKIP() << "git not in PATH";
    ants_test::stopHeapFill();   // ANTS-6915 — over 60 s with it on openSUSE
    QTemporaryDir tmp;
    ASSERT_TRUE(makeBigDiff(tmp, 2));
#ifdef __GLIBC__
    malloc_trim(0);   // what earlier tests freed is not this test's
#endif
    const long before = procStatusKiB("VmRSS");
    for (int i = 0; i < 3; ++i) {
        if (renderOnce(tmp.path(), kRenderBudgetMs / 2).isEmpty())
            GTEST_SKIP() << "this host is too slow to render the diff three times";
        settleMemory();
    }
    const long keptMiB = (procStatusKiB("VmRSS") - before) / 1024;
    std::fprintf(stderr, "Ants7956: %ld MiB kept after three views\n", keptMiB);
    EXPECT_LT(keptMiB, 50) << "three closed views left " << keptMiB << " MiB resident";
}

// ---------------------------------------------------------------------
// INV-8 (ANTS-6925) — every file link has a target: an untracked file
// past the New-files budget is listed under Status as plain text, not as
// a link to an anchor New files never rendered.
// ---------------------------------------------------------------------
TEST(ReviewChangesDiffCap, Ants6925NoLinkWithoutATarget) {
    if (!gitOnPath()) GTEST_SKIP() << "git not in PATH";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(makeRepoAndCommit(tmp.path(), QStringLiteral("f.txt"),
                                  QStringLiteral("v1\n")));
    for (int i = 0; i < 200; ++i)
        ASSERT_TRUE(writeTextFile(tmp.filePath(QStringLiteral("n%1.txt").arg(i, 3, 10, QLatin1Char('0'))),
                                  QStringLiteral("x\n")));
    const QString html = renderOnce(tmp.path(), 120000, /*asHtml=*/true);
    ASSERT_FALSE(html.isEmpty()) << "the dialog never rendered";
    auto ids = [&html](const QString &re) {
        QSet<QString> out;
        auto it = QRegularExpression(re).globalMatch(html);
        while (it.hasNext()) out.insert(it.next().captured(1));
        return out;
    };
    const QSet<QString> links = ids(QStringLiteral(R"(href=["']#(f-[0-9a-f]+)["'])"));
    const QSet<QString> targets = ids(QStringLiteral(R"(name=["'](f-[0-9a-f]+)["'])"));
    ASSERT_FALSE(links.isEmpty()) << "no file links rendered at all";
    ASSERT_FALSE(targets.isEmpty()) << "no file anchors rendered at all";
    const QSet<QString> dead = QSet<QString>(links).subtract(targets);
    EXPECT_TRUE(dead.isEmpty())
        << dead.size() << " of " << links.size()
        << " file links have no anchor to land on";
}

// ---------------------------------------------------------------------
// review_changes_nav INV-10 — a file link scrolls to that file's hunk, and
// the Top button, shown once scrolled, returns to the top.
// ---------------------------------------------------------------------
TEST(ReviewChangesDiffCap, Ants3355LinkClickScrollsAndTopReturns) {
    if (!gitOnPath()) GTEST_SKIP() << "git not in PATH";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(makeRepoAndCommit(tmp.path(), QStringLiteral("a.txt"),
                                  QStringLiteral("v1\n")));
    ASSERT_TRUE(writeTextFile(tmp.filePath(QStringLiteral("z.txt")), QStringLiteral("v1\n")));
    ASSERT_TRUE(runGit(tmp.path(), {QStringLiteral("add"), QStringLiteral("z.txt")}));
    ASSERT_TRUE(runGit(tmp.path(), {QStringLiteral("commit"), QStringLiteral("-q"),
                                    QStringLiteral("-m"), QStringLiteral("z")}));
    // a.txt's hunk fills several screens above and z.txt's below it.
    ASSERT_TRUE(writeTextFile(tmp.filePath(QStringLiteral("a.txt")),
                              QStringLiteral("a line\n").repeated(300)));
    ASSERT_TRUE(writeTextFile(tmp.filePath(QStringLiteral("z.txt")),
                              QStringLiteral("z line\n").repeated(300)));

    QWidget host;
    QDialog *dialog = diffviewer::show(&host, tmp.path(), QStringLiteral("Dark"));
    ASSERT_NE(dialog, nullptr);
    auto *viewer = dialog->findChild<QTextBrowser *>();
    ASSERT_NE(viewer, nullptr);
    ASSERT_TRUE(waitForRealRender(viewer, 60000));
    auto *top = viewer->findChild<QPushButton *>(QStringLiteral("reviewBackToTopBtn"));
    ASSERT_NE(top, nullptr);
    QScrollBar *bar = viewer->verticalScrollBar();
    ASSERT_TRUE(pumpUntil([bar] { return bar->maximum() > 0; }, 10000));
    EXPECT_TRUE(top->isHidden()) << "Top shows before any scrolling";

    const auto jump = [viewer, bar](const QByteArray &path) {
        bar->setValue(0);
        emit viewer->anchorClicked(QUrl(QStringLiteral("#f-")
                                        + QString::fromLatin1(path.toHex())));
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        return bar->value();
    };
    const int atA = jump("a.txt");
    const int atZ = jump("z.txt");
    EXPECT_GT(atA, 0) << "a.txt's link did not scroll";
    EXPECT_GT(atZ, atA) << "z.txt's link did not land below a.txt's hunk";
    EXPECT_FALSE(top->isHidden());

    top->click();
    EXPECT_EQ(bar->value(), 0);
    EXPECT_TRUE(top->isHidden());

    dialog->close();
    QCoreApplication::processEvents();
}

// ---------------------------------------------------------------------
// INV-9 (ANTS-7377) — an untracked file no longer forces a rebuild on
// every refresh: one whose size and mtime are unchanged is not re-read,
// and one that changed is.
// ---------------------------------------------------------------------
namespace {
// Click Refresh and wait until the round has been shown: the look-up that
// ends it (ANTS-5179) runs after the last git process.
bool refreshAndSettle(QDialog *dialog) {
    auto *btn = dialog->findChild<QPushButton *>(QStringLiteral("reviewRefreshBtn"));
    if (!btn) return false;
    btn->click();
    auto *status = dialog->findChild<QLabel *>(QStringLiteral("reviewLiveStatus"));
    const bool done = status && pumpUntil([status] {
        return status->text().startsWith(QStringLiteral("● live"));
    }, 60000);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
    return done;
}
}  // namespace

TEST(ReviewChangesDiffCap, Ants7377UnchangedUntrackedFileIsNotReRead) {
    if (!gitOnPath()) GTEST_SKIP() << "git not in PATH";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(makeRepoAndCommit(tmp.path(), QStringLiteral("f.txt"), QStringLiteral("v1\n")));
    const QString u = tmp.filePath(QStringLiteral("u.txt"));
    ASSERT_TRUE(writeTextFile(u, QStringLiteral("first\n")));
    QWidget host;
    QDialog *dialog = diffviewer::show(&host, tmp.path(), QStringLiteral("Dark"));
    ASSERT_NE(dialog, nullptr);
    auto *viewer = dialog->findChild<QTextBrowser *>();
    ASSERT_NE(viewer, nullptr);
    ASSERT_TRUE(waitForRealRender(viewer, 120000));
    ASSERT_TRUE(pumpUntil([viewer] {
        return viewer->toPlainText().contains(QStringLiteral("+first"));
    }, 30000));

    // Same size, same mtime: the round finds nothing changed and keeps the
    // render it has, so the new bytes do not show.
    QFile uf(u);
    ASSERT_TRUE(uf.open(QIODevice::ReadWrite));
    const QDateTime mtime = uf.fileTime(QFileDevice::FileModificationTime);
    uf.close();
    ASSERT_TRUE(writeTextFile(u, QStringLiteral("other\n")));
    ASSERT_TRUE(uf.open(QIODevice::ReadWrite));
    ASSERT_TRUE(uf.setFileTime(mtime, QFileDevice::FileModificationTime));
    uf.close();
    ASSERT_TRUE(refreshAndSettle(dialog));
    EXPECT_TRUE(viewer->toPlainText().contains(QStringLiteral("+first")))
        << "a refresh re-read an untracked file whose size and mtime had not changed";

    // A real edit moves the mtime, so it shows.
    ASSERT_TRUE(uf.open(QIODevice::ReadWrite));
    ASSERT_TRUE(uf.setFileTime(mtime.addSecs(5), QFileDevice::FileModificationTime));
    uf.close();
    ASSERT_TRUE(refreshAndSettle(dialog));
    EXPECT_TRUE(viewer->toPlainText().contains(QStringLiteral("+other")))
        << "an edited untracked file was not shown after a refresh";
    dialog->close();
    QCoreApplication::processEvents();
}

// ANTS-7448 — one git-process factory, one cap constant per limit, no
// unused QTimer include.
TEST(ReviewChangesDiffCap, GitProcessFactoryAndCapConstantsAreSingle) {
    const std::string raw = ants_test::slurpFile(SRC_DIFFVIEWER_CPP_PATH);
    ASSERT_FALSE(raw.empty()) << "cannot read " << SRC_DIFFVIEWER_CPP_PATH;
    const std::string code = ants_test::stripComments(raw);
    EXPECT_EQ(ants_test::countOccurrences(code, "new QProcess("), 1u)
        << "git probes must be made by makeGitProcess alone";
    EXPECT_EQ(ants_test::countOccurrences(code, "kMaxProbeBytes = 1024LL * 1024"), 1u)
        << "the probe cap is defined once (kMaxNewFileBytes is a separate cap)";
    EXPECT_EQ(ants_test::countOccurrences(code, "200LL * 1024"), 1u);
    EXPECT_EQ(ants_test::countOccurrences(code, "1 MiB"), 1u)
        << "messages must use kMaxProbeLabel";
    EXPECT_EQ(ants_test::countOccurrences(code, "200 KB"), 1u)
        << "messages must use kNewFileCapLabel";
    EXPECT_NE(raw.find("#include <QTimer>"), std::string::npos);
    EXPECT_EQ(ants_test::countOccurrences(code, "new QTimer("), 1u)
        << "one timer coalesces chat changes";
}

namespace {

// `lines` numbered lines, each holding `tag`.
QString numberedLines(int lines, const QString &tag) {
    QString out;
    for (int i = 0; i < lines; ++i)
        out += QStringLiteral("%1 line %2 of a large file\n").arg(tag).arg(i);
    return out;
}

}  // namespace

// INV-10 (ANTS-7956) — a large view is parsed on a worker and swapped in, so
// the viewer gets a new document; setHtml on the GUI thread kept the old one.
TEST(ReviewChangesDiffCap, Ants7956LargeViewIsBuiltOnAWorker) {
    if (!gitOnPath()) GTEST_SKIP() << "git not in PATH";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.filePath(QStringLiteral("big.txt"));
    ASSERT_TRUE(makeRepoAndCommit(tmp.path(), QStringLiteral("big.txt"),
                                  QStringLiteral("x\n")));
    ASSERT_TRUE(writeTextFile(path, numberedLines(6000, QStringLiteral("first"))));

    QWidget host;
    QDialog *dialog = diffviewer::show(&host, tmp.path(), QStringLiteral("Dark"));
    ASSERT_NE(dialog, nullptr);
    auto *viewer = dialog->findChild<QTextBrowser *>();
    ASSERT_NE(viewer, nullptr);
    const QTextDocument *placeholder = viewer->document();
    const QFont font = placeholder->defaultFont();
    const QString css = placeholder->defaultStyleSheet();
    ASSERT_TRUE(waitForRealRender(viewer, 30000));

    const QPointer<QTextDocument> first = viewer->document();
    EXPECT_NE(first.data(), placeholder) << "the large view was parsed on the GUI thread";
    EXPECT_EQ(first->thread(), viewer->thread());
    EXPECT_EQ(first->defaultFont(), font);
    EXPECT_EQ(first->defaultStyleSheet(), css);
    EXPECT_TRUE(viewer->toPlainText().contains(QStringLiteral("+first line 5999 ")));

    // A second large render keeps the scroll position and frees the document
    // it replaces.
    viewer->verticalScrollBar()->setValue(500);
    ASSERT_EQ(viewer->verticalScrollBar()->value(), 500);
    ASSERT_TRUE(writeTextFile(path, numberedLines(6000, QStringLiteral("second"))));
    dialog->findChild<QPushButton *>(QStringLiteral("reviewRefreshBtn"))->click();
    ASSERT_TRUE(pumpUntil([viewer] {
        return viewer->toPlainText().contains(QStringLiteral("+second line 5999 "));
    }, 30000)) << "the second render never arrived";
    EXPECT_EQ(viewer->verticalScrollBar()->value(), 500);
    EXPECT_TRUE(first.isNull()) << "the replaced document was not freed";

    // Back to a small view, which setHtml puts in the document already there.
    ASSERT_TRUE(writeTextFile(path, QStringLiteral("x\nsmall again\n")));
    dialog->findChild<QPushButton *>(QStringLiteral("reviewRefreshBtn"))->click();
    EXPECT_TRUE(pumpUntil([viewer] {
        return viewer->toPlainText().contains(QStringLiteral("+small again"));
    }, 30000)) << "the small render never arrived";

    delete dialog;
}

// INV-10 — closing the dialog with a build in flight drops the build.
TEST(ReviewChangesDiffCap, Ants7956ClosingDuringABuildIsSafe) {
    if (!gitOnPath()) GTEST_SKIP() << "git not in PATH";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(makeRepoAndCommit(tmp.path(), QStringLiteral("big.txt"),
                                  QStringLiteral("x\n")));
    ASSERT_TRUE(writeTextFile(tmp.filePath(QStringLiteral("big.txt")),
                              numberedLines(6000, QStringLiteral("first"))));
    QWidget host;
    QDialog *dialog = diffviewer::show(&host, tmp.path(), QStringLiteral("Dark"));
    ASSERT_NE(dialog, nullptr);
    // The build is the only pool work this dialog starts: it has no roadmap.
    ASSERT_TRUE(pumpUntil([] {
        return QThreadPool::globalInstance()->activeThreadCount() > 0;
    }, 30000)) << "no build ever ran on the global pool";
    delete dialog;
    ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(30000));
    QCoreApplication::processEvents();
}
