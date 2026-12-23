// ANTS-5131 — feature-conformance test; see spec.md. Behavioural against
// SessionManager and TerminalGrid, plus source-scrapes.

#include "sessionmanager.h"
#include "terminalgrid.h"
#include "vtparser.h"

#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QThread>

#include <sys/stat.h>

namespace {

void feed(TerminalGrid &grid, const QByteArray &bytes) {
    VtParser parser([&grid](const VtAction &act) {
        grid.processAction(act);
    });
    parser.feed(bytes.constData(), bytes.size());
}

QByteArray numberedLines(const QByteArray &tag, int n) {
    QByteArray out;
    for (int i = 0; i < n; ++i)
        out += tag + '-' + QByteArray::number(i) + "\r\n";
    return out;
}

QString rowText(const std::vector<Cell> &cells) {
    QString out;
    for (const Cell &c : cells)
        out += QChar(static_cast<char16_t>(c.codepoint ? c.codepoint : ' '));
    return out.trimmed();
}

QString lastScrollbackRow(const TerminalGrid &g) {
    return g.scrollbackSize() > 0
        ? rowText(g.scrollbackLine(g.scrollbackSize() - 1)) : QString();
}

void removeMatching(QDir dir, const QString &stem) {
    for (const QString &f : dir.entryList({stem + QStringLiteral("*")}, QDir::Files))
        dir.remove(f);
}

QString source(const char *rel) {
    QFile f(QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
            + QStringLiteral("/../../../src/") + QString::fromLatin1(rel));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    return QString::fromUtf8(f.readAll());
}

QString body(const QString &src, const QString &signature) {
    const int start = src.indexOf(signature);
    if (start < 0) return QString();
    const int end = src.indexOf(QStringLiteral("\n}\n"), start);
    return end < 0 ? QString() : src.mid(start, end - start);
}

// A session id under a private test-mode directory, cleared on both ends.
struct Session {
    explicit Session(const char *id) : id(QString::fromLatin1(id)) {
        xdg.setTestMode(true);
        path = SessionManager::sessionPath(this->id);
        dir = QFileInfo(path).absoluteDir();
        stem = QFileInfo(path).fileName();
        removeMatching(dir, stem);
    }
    ~Session() {
        SessionManager::waitForPendingSaves();
        removeMatching(dir, stem);
    }
    ants_test::XdgGuard xdg;
    QString id, path, stem;
    QDir dir;
};

// Holds every async save long enough for the next call to overlap it.
struct HoldWorker {
    HoldWorker() {
        g_saveWorkerHoldForTest = [] { QThread::msleep(300); };
    }
    ~HoldWorker() {
        SessionManager::waitForPendingSaves();
        g_saveWorkerHoldForTest = nullptr;
    }
};

}  // namespace

// INV-1
TEST(SessionSaveWorker, Inv1AsyncSaveRoundTrips) {
    Session s("ants-5131-roundtrip");
    TerminalGrid grid(10, 80);
    feed(grid, numberedLines("async", 500));
    SessionManager::saveSessionAsync(s.id, &grid, QStringLiteral("/tmp/cwd"),
                                     QStringLiteral("pinned"));
    SessionManager::waitForPendingSaves();

    TerminalGrid back(10, 80);
    QString cwd, pinned;
    ASSERT_TRUE(SessionManager::loadSession(s.id, &back, &cwd, &pinned));
    EXPECT_EQ(back.scrollbackSize(), grid.scrollbackSize());
    EXPECT_EQ(lastScrollbackRow(back), lastScrollbackRow(grid));
    EXPECT_EQ(cwd, QStringLiteral("/tmp/cwd"));
    EXPECT_EQ(pinned, QStringLiteral("pinned"));
}

// ANTS-5225 INV-12 — both saves honour keepScreen: false saves every
// scrollback line and a blank screen.
TEST(SessionSaveWorker, BothSavesHonourKeepScreen) {
    Session s("ants-5729-keep-screen");
    TerminalGrid grid(10, 80);
    feed(grid, numberedLines("kept", 50));
    ASSERT_NE(grid.cellAt(0, 0).codepoint, uint32_t{' '});
    for (const bool async : {false, true}) {
        for (const bool keep : {false, true}) {
            if (async)
                SessionManager::saveSessionAsync(s.id, &grid, {}, {},
                                                 SessionManager::MAX_RESTORE_FILE_BYTES, keep);
            else
                SessionManager::saveSession(s.id, &grid, {}, {}, keep);
            SessionManager::waitForPendingSaves();
            TerminalGrid back(10, 80);
            ASSERT_TRUE(SessionManager::loadSession(s.id, &back));
            EXPECT_EQ(back.scrollbackSize(), grid.scrollbackSize()) << async << keep;
            EXPECT_EQ(back.cellAt(0, 0).codepoint == grid.cellAt(0, 0).codepoint, keep)
                << "async " << async << ", keepScreen " << keep;
        }
    }
}

// INV-2
TEST(SessionSaveWorker, Inv2LaterSyncSaveWins) {
    Session s("ants-5131-order");
    const HoldWorker hold;
    TerminalGrid older(10, 80), newer(10, 80);
    older.setMaxScrollback(50000);
    feed(older, numberedLines("older", 40000));  // slow enough to overlap
    feed(newer, numberedLines("newer", 50));
    SessionManager::saveSessionAsync(s.id, &older);
    SessionManager::saveSession(s.id, &newer);
    SessionManager::waitForPendingSaves();

    TerminalGrid back(10, 80);
    ASSERT_TRUE(SessionManager::loadSession(s.id, &back));
    EXPECT_EQ(lastScrollbackRow(back), lastScrollbackRow(newer))
        << "an earlier async save landed after a later synchronous one";
}

// INV-3
TEST(SessionSaveWorker, Inv3RemovedSessionStaysRemoved) {
    Session s("ants-5131-remove");
    const HoldWorker hold;
    TerminalGrid grid(10, 80);
    grid.setMaxScrollback(50000);
    feed(grid, numberedLines("gone", 40000));
    SessionManager::saveSessionAsync(s.id, &grid);
    SessionManager::removeSession(s.id);
    SessionManager::waitForPendingSaves();
    EXPECT_FALSE(QFile::exists(s.path))
        << "an async save in flight put a removed session back";
}

// INV-4
TEST(SessionSaveWorker, Inv4OvershootWritesNothingAndIsReportedOnce) {
    Session s("ants-5131-overshoot");
    TerminalGrid prior(10, 80), big(10, 80);
    feed(prior, numberedLines("prior", 20));
    SessionManager::saveSession(s.id, &prior);
    ASSERT_TRUE(QFile::exists(s.path));

    feed(big, numberedLines("big", 500));
    ASSERT_GT(big.scrollbackSize(), 0);
    SessionManager::saveSessionAsync(s.id, &big, {}, {}, /*maxFileBytes=*/64);
    SessionManager::waitForPendingSaves();

    TerminalGrid back(10, 80);
    ASSERT_TRUE(SessionManager::loadSession(s.id, &back));
    EXPECT_EQ(lastScrollbackRow(back), lastScrollbackRow(prior))
        << "an overshooting async save replaced the prior blob";
    EXPECT_TRUE(SessionManager::takeOvershoot(s.id));
    EXPECT_FALSE(SessionManager::takeOvershoot(s.id)) << "reported twice";
}

// INV-4 — ANTS-7323: a failed write is reported the same way.
TEST(SessionSaveWorker, Inv4FailedWriteIsReportedOnce) {
    Session s("ants-7323-failed-write");
    // A directory where the temp file goes makes the write fail.
    const QString tmp = s.path + QStringLiteral(".%1.tmp").arg(QCoreApplication::applicationPid());
    ASSERT_TRUE(QDir().mkpath(tmp));
    TerminalGrid grid(10, 80);
    feed(grid, numberedLines("fail", 20));
    SessionManager::saveSessionAsync(s.id, &grid);
    SessionManager::waitForPendingSaves();
    EXPECT_FALSE(QFile::exists(s.path));
    EXPECT_TRUE(SessionManager::takeOvershoot(s.id)) << "a failed write went unreported";
    EXPECT_FALSE(SessionManager::takeOvershoot(s.id)) << "reported twice";
    QDir().rmdir(tmp);
}

// INV-5
TEST(SessionSaveWorker, Inv5BlobIsPrivateAndUmaskUntouched) {
    Session s("ants-5131-perms");
    const mode_t before = ::umask(0022);
    TerminalGrid grid(10, 80);
    feed(grid, numberedLines("perms", 50));
    SessionManager::saveSessionAsync(s.id, &grid);
    SessionManager::waitForPendingSaves();
    const mode_t during = ::umask(before);
    EXPECT_EQ(during, mode_t(0022)) << "a save changed the process umask";

    struct stat st {};
    ASSERT_EQ(::stat(QFile::encodeName(s.path).constData(), &st), 0);
    EXPECT_EQ(st.st_mode & 0777, mode_t(0600));
}

// INV-6
TEST(SessionSaveWorker, Inv6DurabilityOrderUnchanged) {
    const QString src = source("sessionmanager.cpp");
    ASSERT_FALSE(src.isEmpty());
    const QString blob = body(src, QStringLiteral("bool SessionManager::writeBlob("));
    ASSERT_FALSE(blob.isEmpty());
    EXPECT_TRUE(blob.contains(QStringLiteral("writeFileAtomicOwnerOnly(")));
    const QString w = body(source("secureio.h"),
                           QStringLiteral("inline bool writeFileAtomicOwnerOnly("));
    ASSERT_FALSE(w.isEmpty());
    const int fsyncAt = w.indexOf(QStringLiteral("::fsync(file.handle())"));
    const int renameAt = w.indexOf(QStringLiteral("std::rename("));
    const int chmodAt = w.indexOf(QStringLiteral("setOwnerOnlyPerms(path)"));
    const int dirAt = w.indexOf(QStringLiteral("fsyncParentDir(path)"));
    ASSERT_GE(fsyncAt, 0);
    EXPECT_LT(fsyncAt, renameAt) << "the temp file is renamed before it is fsynced";
    EXPECT_LT(renameAt, chmodAt);
    EXPECT_LT(chmodAt, dirAt);

    const QString a = body(src, QStringLiteral("void SessionManager::saveSessionAsync("));
    ASSERT_FALSE(a.isEmpty());
    EXPECT_TRUE(a.contains(QStringLiteral("writeBlob(")));
    EXPECT_TRUE(a.contains(QStringLiteral("seal(")));
    EXPECT_FALSE(a.contains(QStringLiteral("::umask("))) << "the umask is process-wide";
    EXPECT_FALSE(w.contains(QStringLiteral("::umask("))) << "the umask is process-wide";
}

// INV-7
TEST(SessionSaveWorker, Inv7ForcedSaveStaysSynchronous) {
    // ANTS-1677 INV-3 — MainWindow spans its source list, not one file.
    const QString b = body(QString::fromStdString(ants_test::slurpMainWindow()),
                           QStringLiteral("void MainWindow::saveAllSessions("));
    ASSERT_FALSE(b.isEmpty());
    const int branch = b.indexOf(QStringLiteral("if (force || overshot)"));
    const int sync = b.indexOf(QStringLiteral("SessionManager::saveSession("));
    const int async = b.indexOf(QStringLiteral("SessionManager::saveSessionAsync("));
    ASSERT_GE(branch, 0) << "the forced save no longer picks the synchronous path";
    EXPECT_LT(branch, sync);
    EXPECT_LT(sync, async);
}

// INV-9 — ANTS-7323: the forced save skips an unchanged tab only after the
// queued saves have finished and reported anything they did not write.
TEST(SessionSaveWorker, Inv9ForcedSaveSkipsUnchangedTabsAfterTheQueue) {
    const QString b = body(QString::fromStdString(ants_test::slurpMainWindow()),
                           QStringLiteral("void MainWindow::saveAllSessions("));
    ASSERT_FALSE(b.isEmpty());
    const int wait = b.indexOf(QStringLiteral("if (force) SessionManager::waitForPendingSaves();"));
    const int loop = b.indexOf(QStringLiteral("for (int i = 0;"));
    const int taken = b.indexOf(QStringLiteral("SessionManager::takeOvershoot(tabId)"));
    const int skip = b.indexOf(QStringLiteral("if (!overshot && seen != m_sessionSaveKeys.cend() && *seen == key)"));
    ASSERT_GE(wait, 0) << "the forced save no longer waits for queued saves first";
    EXPECT_LT(wait, loop);
    ASSERT_GE(skip, 0) << "the unchanged-tab skip no longer applies to the forced save";
    EXPECT_LT(taken, skip);
}

// ANTS-7323 — serializeStream writes a line's cells as one raw block. The
// bytes must equal the field-by-field QDataStream layout of stream V4.
namespace {
void refCell(QDataStream &out, const Cell &c) {
    uint8_t flags = 0;
    if (c.attrs.bold) flags |= 0x01;
    if (c.attrs.italic) flags |= 0x02;
    if (c.attrs.underline) flags |= 0x04;
    if (c.attrs.inverse) flags |= 0x08;
    if (c.attrs.dim) flags |= 0x10;
    if (c.attrs.strikethrough) flags |= 0x20;
    if (c.isWideChar) flags |= 0x40;
    if (c.isWideCont) flags |= 0x80;
    out << c.codepoint << c.attrs.fg.rgba() << c.attrs.bg.rgba() << flags;
}
void refCombining(QDataStream &out, const CombiningMap::Map &m) {
    out << static_cast<int32_t>(m.size());
    for (const auto &[col, cps] : m) {
        out << static_cast<int32_t>(col) << static_cast<int32_t>(cps.size());
        for (uint32_t cp : cps) out << cp;
    }
}
}  // namespace

TEST(SessionSaveWorker, Inv8StreamBytesKeepTheFieldLayout) {
    TerminalGrid grid(6, 20);
    grid.setMaxScrollback(100);
    feed(grid, "\x1b]0;title\x07\x1b[1;31mred\x1b[0m \x1b[3;4;7;2;9;42mall\x1b[0m "
               "\xe4\xb8\xad wide e\xcc\x81 mark\r\n"
               + numberedLines("line", 12)
               + "a long line that wraps past twenty columns\r\nlast");
    ASSERT_GT(grid.scrollbackSize(), 5);

    const QByteArray blob = SessionManager::serialize(&grid, QStringLiteral("/cwd"),
                                                      QStringLiteral("pin"));
    constexpr int kEnvelopeHeader = 4 + 4 + 32 + 4;  // sessionmanager.h ENVELOPE_HEADER_SIZE
    ASSERT_GT(blob.size(), kEnvelopeHeader);
    const QByteArray stream = qUncompress(blob.mid(kEnvelopeHeader));

    QByteArray ref;
    QDataStream out(&ref, QIODevice::WriteOnly);
    out.setVersion(QDataStream::Qt_6_0);
    out << uint32_t(0x414E5453) << uint32_t(4);  // MAGIC, VERSION
    out << int32_t(grid.rows()) << int32_t(grid.cols())
        << int32_t(grid.cursorRow()) << int32_t(grid.cursorCol());
    out << int32_t(grid.scrollbackSize());
    for (int i = 0; i < grid.scrollbackSize(); ++i) {
        const auto &cells = grid.scrollbackLine(i);
        out << int32_t(cells.size()) << grid.scrollbackLineWrapped(i);
        for (const Cell &c : cells) refCell(out, c);
        refCombining(out, grid.scrollbackCombining(i));
    }
    out << int32_t(grid.rows());
    for (int r = 0; r < grid.rows(); ++r) {
        const int used = grid.usedCells(grid.screenLine(r));
        out << int32_t(used) << grid.screenLineWrapped(r);
        for (int c = 0; c < used; ++c) refCell(out, grid.cellAt(r, c));
        refCombining(out, grid.screenCombining(r));
    }
    out << grid.windowTitle() << QStringLiteral("/cwd") << QStringLiteral("pin");

    EXPECT_EQ(stream.size(), ref.size());
    EXPECT_TRUE(stream == ref) << "the stream left the field-by-field layout";

    TerminalGrid back(6, 20);
    back.setMaxScrollback(100);
    ASSERT_TRUE(SessionManager::restore(&back, blob));
    EXPECT_TRUE(SessionManager::serialize(&back, QStringLiteral("/cwd"), QStringLiteral("pin")) == blob);
}

// INV-10 — ANTS-7323: a timer save puts a tab off instead of waiting for the
// worker, and queues one retry.
TEST(SessionSaveWorker, Inv10BusyWorkerDefersTheTimerSave) {
    Session s("ants-7323-in-flight");
    TerminalGrid grid(10, 80);
    feed(grid, numberedLines("busy", 200));
    SessionManager::saveSessionAsync(s.id, &grid);
    SessionManager::waitForPendingSaves();
    EXPECT_FALSE(SessionManager::saveInFlight()) << "a finished save still counts as in flight";

    const QString b = body(QString::fromStdString(ants_test::slurpMainWindow()),
                           QStringLiteral("void MainWindow::saveAllSessions("));
    ASSERT_FALSE(b.isEmpty());
    const int sync = b.indexOf(QStringLiteral("SessionManager::saveSession("));
    const int busy = b.indexOf(QStringLiteral("SessionManager::saveInFlight()"));
    const int async = b.indexOf(QStringLiteral("SessionManager::saveSessionAsync("));
    ASSERT_GE(busy, 0) << "the timer save no longer checks the worker before queuing";
    EXPECT_LT(sync, busy) << "the forced save must not be put off";
    EXPECT_LT(busy, async);
    EXPECT_TRUE(b.contains(QStringLiteral("QTimer::singleShot("))) << "a put-off tab has no retry";
}
