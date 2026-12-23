// ANTS-5225 — feature-conformance test; see spec.md. INV-1, INV-2 and INV-6
// are behavioural on SessionManager; INV-3, INV-4, INV-5 and INV-7 scrape the
// MainWindow and RemoteControl sources; INV-8 (ANTS-7934) and INV-9
// (ANTS-5729) do both.

#include "sessionmanager.h"
#include "terminalgrid.h"
#include "vtparser.h"

#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include <string>
#include <vector>

namespace {

void feed(TerminalGrid &grid, const QByteArray &bytes) {
    VtParser parser([&grid](const VtAction &act) { grid.processAction(act); });
    parser.feed(bytes.constData(), bytes.size());
}

// A grid with scrollback, combining marks and an OSC 0 title.
QByteArray savedBlob(const QString &cwd, const QString &pin) {
    TerminalGrid grid(6, 20);
    feed(grid, "\x1b]0;saved-title\x07");
    for (int i = 0; i < 40; ++i)
        feed(grid, "line-" + QByteArray::number(i) + " e\xcc\x81\r\n");
    return SessionManager::serialize(&grid, cwd, pin);
}

// A legacy (unenveloped) blob built by hand in serializeStream()'s layout,
// so each field can be pushed past the cap restore() applies to it.
struct Stream {
    uint32_t magic = 0x414E5453;
    uint32_t version = 3;
    int32_t rows = 2, cols = 3;
    int32_t sbLines = 1;       // scrollback line count written
    int32_t sbCells = 3;       // cells per scrollback line
    int32_t combEntries = 1;   // combining entries per line
    int32_t marks = 1;         // marks per entry
    int32_t screenRows = -1;   // -1: rows
    bool writeLines = true;    // false: counts only, for an over-cap count
    QString title = QStringLiteral("hand-title");
    QString cwd = QStringLiteral("/hand/cwd");
    QString pin = QStringLiteral("hand-pin");
    bool withCwd = true, withPin = true;
    int truncateTo = -1;       // cut the stream to this many bytes

    QByteArray build() const {
        QByteArray raw;
        QDataStream out(&raw, QIODevice::WriteOnly);
        out.setVersion(QDataStream::Qt_6_0);
        out << magic << version << rows << cols << int32_t(0) << int32_t(0);
        auto line = [&](int32_t cells, bool wrapped) {
            out << cells;
            if (wrapped) out << false;
            for (int i = 0; i < cells; ++i)
                out << uint32_t('a') << QRgb(0) << QRgb(0) << uint8_t(0);
            out << combEntries;
            for (int j = 0; j < combEntries; ++j) {
                out << int32_t(j) << marks;
                for (int k = 0; k < marks; ++k) out << uint32_t(0x301);
            }
        };
        out << sbLines;
        if (writeLines)
            for (int i = 0; i < sbLines; ++i) line(sbCells, true);
        const int32_t screen = screenRows < 0 ? rows : screenRows;
        out << screen;
        if (writeLines)
            for (int r = 0; r < screen; ++r) line(cols, version >= 4);
        out << title;
        if (withCwd) out << cwd;
        if (withPin) out << pin;
        if (truncateTo >= 0) raw.truncate(truncateTo);
        return qCompress(raw, 6);
    }
};

struct Read { bool ok; QString title, cwd, pin; };

Read viaRestore(const QByteArray &data) {
    TerminalGrid grid(24, 80);
    Read r;
    r.ok = SessionManager::restore(&grid, data, &r.cwd, &r.pin);
    r.title = grid.windowTitle();
    return r;
}

Read viaPeek(const QByteArray &data) {
    SessionPeek p;
    const bool ok = SessionManager::peek(data, &p);
    return {ok, p.title, p.cwd, p.pinnedTitle};
}

// Envelope offsets: magic, version, SHA-256, payload length, payload.
constexpr int kEnvVersionAt = 4;
constexpr int kEnvLengthAt = 4 + 4 + 32;

QByteArray withByte(QByteArray b, int at, char v) { b[at] = v; return b; }

std::string mainWindow() { return ants_test::stripComments(ants_test::slurpMainWindow()); }

std::string body(const std::string &src, const char *sig) {
    return ants_test::slurpFunctionBody(src, sig);
}

QString cellsText(const std::vector<Cell> &cells) {
    QString s;
    for (const Cell &c : cells) s += QChar(char16_t(c.codepoint ? c.codepoint : ' '));
    return s.trimmed();
}

// What a tab's grid holds once `source` is saved, the app restarted and the
// tab woken.
void wakeInto(TerminalGrid &grid, const TerminalGrid &source, bool keepScreen = true) {
    ASSERT_TRUE(SessionManager::restore(
        &grid, SessionManager::serialize(&source, {}, {}, SessionManager::MAX_RESTORE_RAW_BYTES,
                                         SessionManager::MAX_RESTORE_FILE_BYTES, keepScreen)));
    grid.moveScreenToScrollback();
}

}  // namespace

// INV-1 and INV-2 — peek accepts and refuses exactly what restore does, and
// on acceptance returns the same title, cwd and pin.
TEST(LazyTabRestore, Inv1Inv2PeekMatchesRestore) {
    const QByteArray real = savedBlob(QStringLiteral("/saved/cwd"),
                                      QStringLiteral("saved-pin"));
    Stream v2; v2.version = 2;                         // carries a trailing pin
    Stream v4; v4.version = 4;                         // screen rows carry a wrap flag
    Stream v1; v1.version = 1; v1.withCwd = false; v1.withPin = false;

    struct Case { const char *name; QByteArray data; bool accepted; };
    std::vector<Case> cases = {
        {"real V3 blob", real, true},
        {"real blob, no cwd or pin", savedBlob({}, {}), true},
        {"hand V3", Stream().build(), true},
        {"hand V4", v4.build(), true},
        {"hand V2 with trailing pin bytes", v2.build(), true},
        {"hand V1", v1.build(), true},
        {"envelope version", withByte(real, kEnvVersionAt + 3, 2), false},
        {"SHA mismatch", withByte(real, real.size() - 1, char(real.back() ^ 1)), false},
        {"envelope length", withByte(real, kEnvLengthAt + 3, char(real[kEnvLengthAt + 3] + 1)), false},
        {"envelope length past the file cap", withByte(real, kEnvLengthAt, char(0x7f)), false},
        {"payload under 4 bytes", QByteArray("ab"), false},
        {"claimed length past MAX_UNCOMPRESSED",
         QByteArray("\x7f\xff\xff\xff", 4) + QByteArray(64, 'x'), false},
        {"claimed length past the ratio bound",
         QByteArray("\x01\x00\x00\x00", 4) + QByteArray(64, 'x'), false},
        {"qUncompress fails", QByteArray("\x00\x00\x00\x10", 4) + QByteArray(64, 'x'), false},
    };
    auto add = [&](const char *name, const Stream &s) { cases.push_back({name, s.build(), false}); };
    { Stream s; s.magic = 0x12345678; add("wrong magic", s); }
    { Stream s; s.version = 5; add("newer version", s); }
    { Stream s; s.rows = 0; add("zero rows", s); }
    { Stream s; s.rows = 2001; s.writeLines = false; add("rows past cap", s); }
    { Stream s; s.cols = 4001; s.writeLines = false; add("cols past cap", s); }
    { Stream s; s.sbLines = -1; s.writeLines = false; add("negative scrollback", s); }
    { Stream s; s.sbLines = 1000001; s.writeLines = false; add("scrollback past cap", s); }
    { Stream s; s.sbCells = 10001; add("line cells past cap", s); }
    { Stream s; s.combEntries = 10001; add("combining entries past cap", s); }
    { Stream s; s.marks = 9; add("marks past cap", s); }
    { Stream s; s.screenRows = 2001; s.writeLines = false; add("screen rows past cap", s); }
    // Header 24 bytes, scrollback count 4, cell count 4, wrapped 1, then cells.
    { Stream s; s.truncateTo = 24 + 4 + 4 + 1 + 6; add("cut mid-cell", s); }
    // ...three 13-byte cells, combining count 4, column and mark count 8.
    { Stream s; s.truncateTo = 24 + 4 + 4 + 1 + 13 * 3 + 4 + 8 + 2; add("cut mid-mark", s); }
    { Stream s; s.withCwd = false; s.withPin = false; s.title.clear();
      QByteArray raw = qUncompress(s.build()); raw.chop(2);
      cases.push_back({"cut in title", qCompress(raw, 6), false}); }

    for (const Case &c : cases) {
        const Read r = viaRestore(c.data);
        const Read p = viaPeek(c.data);
        EXPECT_EQ(r.ok, c.accepted) << c.name << ": the corpus case is not what it claims";
        EXPECT_EQ(p.ok, r.ok) << c.name << ": peek and restore disagree on acceptance";
        if (!r.ok || !p.ok) continue;
        EXPECT_EQ(p.title, r.title) << c.name;
        EXPECT_EQ(p.cwd, r.cwd) << c.name;
        EXPECT_EQ(p.pin, r.pin) << c.name;
    }
    const Read realPeek = viaPeek(real);
    EXPECT_EQ(realPeek.title, QStringLiteral("saved-title"));
    EXPECT_EQ(realPeek.cwd, QStringLiteral("/saved/cwd"));
    EXPECT_EQ(realPeek.pin, QStringLiteral("saved-pin"));
    EXPECT_TRUE(viaPeek(v2.build()).pin.isEmpty()) << "a V2 stream has no pin";
}

// INV-1 through the file readers the startup path uses.
TEST(LazyTabRestore, Inv1PeekSessionMatchesLoadSession) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard xdg;
    xdg.setTestMode(false);
    xdg.setEnv("XDG_DATA_HOME", tmp.path().toUtf8());

    const QString id = QStringLiteral("ants-5225-peek");
    TerminalGrid source(6, 20);
    feed(source, "\x1b]0;file-title\x07hello\r\n");
    SessionManager::saveSession(id, &source, QStringLiteral("/file/cwd"),
                                QStringLiteral("file-pin"));

    SessionPeek peeked;
    ASSERT_TRUE(SessionManager::peekSession(id, &peeked));
    TerminalGrid target(24, 80);
    QString cwd, pin;
    ASSERT_TRUE(SessionManager::loadSession(id, &target, &cwd, &pin));
    EXPECT_EQ(peeked.title, target.windowTitle());
    EXPECT_EQ(peeked.cwd, cwd);
    EXPECT_EQ(peeked.pinnedTitle, pin);
    EXPECT_EQ(peeked.pinnedTitle, QStringLiteral("file-pin"));
}

// INV-8 — a tab switch and startup read a sleeping tab's history on a worker;
// the read gives what loadSession puts on a grid.
TEST(LazyTabRestore, Inv8WakeReadsHistoryOffTheGuiThread) {
    const std::string src = mainWindow();
    for (const char *fn : {"void MainWindow::onTabChanged(",
                           "void MainWindow::restoreSessions("}) {
        const std::string b = body(src, fn);
        ASSERT_FALSE(b.empty()) << fn;
        EXPECT_NE(b.find("beginTabWake("), std::string::npos) << fn;
        EXPECT_EQ(b.find("wakeRestoredTab("), std::string::npos)
            << fn << " decodes a tab's history on the GUI thread";
    }
    EXPECT_NE(body(src, "void MainWindow::beginTabWake(").find("readSessionAsync("),
              std::string::npos);

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard xdg;
    xdg.setTestMode(false);
    xdg.setEnv("XDG_DATA_HOME", tmp.path().toUtf8());

    const QString id = QStringLiteral("ants-7934-async");
    TerminalGrid source(6, 20);
    feed(source, "\x1b]0;async-title\x07");
    for (int i = 0; i < 40; ++i)
        feed(source, "line-" + QByteArray::number(i) + "\r\n");
    SessionManager::saveSession(id, &source, QStringLiteral("/async/cwd"),
                                QStringLiteral("async-pin"));

    TerminalGrid loaded(24, 80);
    QString loadCwd, loadPin;
    ASSERT_TRUE(SessionManager::loadSession(id, &loaded, &loadCwd, &loadPin));

    SessionManager::Decoded decoded = SessionManager::readSessionAsync(id).result();
    ASSERT_TRUE(decoded);
    TerminalGrid woken(24, 80);
    QString cwd, pin;
    SessionManager::commit(&woken, std::move(decoded), &cwd, &pin);
    EXPECT_EQ(cwd, loadCwd);
    EXPECT_EQ(pin, loadPin);
    EXPECT_EQ(woken.windowTitle(), loaded.windowTitle());
    ASSERT_EQ(woken.scrollbackSize(), loaded.scrollbackSize());
    ASSERT_GT(woken.scrollbackSize(), 0);
    for (int i = 0; i < woken.scrollbackSize(); ++i) {
        const std::vector<Cell> &a = woken.scrollbackLine(i), &b = loaded.scrollbackLine(i);
        ASSERT_EQ(a.size(), b.size()) << "line " << i;
        for (size_t c = 0; c < a.size(); ++c)
            EXPECT_EQ(a[c].codepoint, b[c].codepoint) << "line " << i << " col " << c;
    }

    EXPECT_FALSE(SessionManager::readSessionAsync(QStringLiteral("ants-7934-none")).result())
        << "a tab with no file decoded to a session";

    // A refused file decodes to nothing and is copied aside, as loadSession's is.
    const QString refused = QStringLiteral("ants-7934-refused");
    {
        QFile f(SessionManager::sessionPath(refused));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("not a session");
    }
    EXPECT_FALSE(SessionManager::readSessionAsync(refused).result())
        << "a refused file decoded to a session";
    const QFileInfo refusedFile(SessionManager::sessionPath(refused));
    const QStringList aside = refusedFile.dir().entryList(
        {refusedFile.fileName() + QStringLiteral(".corrupt-*")});
    EXPECT_EQ(aside.size(), 1) << "the refused file was not copied aside";
}

// INV-9 — the saved screen becomes the newest scrollback, and the new shell's
// prompt starts a line of its own on a blank screen.
TEST(LazyTabRestore, Inv9SavedScreenStaysAboveTheNewShell) {
    const auto scrollbackText = [](const TerminalGrid &g, int i) {
        QString s;
        for (const Cell &c : g.scrollbackLine(i)) s += QChar(char16_t(c.codepoint));
        return s.trimmed();
    };
    const auto screenText = [](const TerminalGrid &g, int row) {
        QString s;
        for (int c = 0; c < g.cols(); ++c) s += QChar(char16_t(g.cellAt(row, c).codepoint));
        return s.trimmed();
    };
    TerminalGrid source(6, 20);
    feed(source, "one\r\n\r\nthree\r\n$ ");
    ASSERT_EQ(source.scrollbackSize(), 0) << "the fixture must fit on the screen";

    TerminalGrid grid(24, 80);
    ASSERT_TRUE(SessionManager::restore(&grid, SessionManager::serialize(&source, {}, {}),
                                        nullptr, nullptr));
    grid.moveScreenToScrollback();
    ASSERT_EQ(grid.scrollbackSize(), 4) << "rows down to the last with text, no more";
    EXPECT_EQ(scrollbackText(grid, 0), QStringLiteral("one"));
    EXPECT_EQ(scrollbackText(grid, 1), QString());
    EXPECT_EQ(scrollbackText(grid, 2), QStringLiteral("three"));
    EXPECT_EQ(scrollbackText(grid, 3), QStringLiteral("$"));
    EXPECT_EQ(grid.cursorRow(), 0);
    EXPECT_EQ(grid.cursorCol(), 0);
    for (int r = 0; r < grid.rows(); ++r)
        EXPECT_EQ(screenText(grid, r), QString()) << "row " << r << " still holds old text";

    // A wrapped line at the end of the history must not swallow the prompt.
    TermLine wrapped;
    for (char ch : std::string("wrapped-line-of-20ch")) {
        Cell c;
        c.codepoint = uint32_t(ch);
        wrapped.cells.push_back(c);
    }
    wrapped.softWrapped = true;
    grid.pushScrollbackLine(std::move(wrapped));
    grid.moveScreenToScrollback();
    feed(grid, "new-prompt");
    EXPECT_EQ(screenText(grid, 0), QStringLiteral("new-prompt"));
    EXPECT_EQ(scrollbackText(grid, grid.scrollbackSize() - 1),
              QStringLiteral("wrapped-line-of-20ch"));
    EXPECT_FALSE(grid.scrollbackLineWrapped(grid.scrollbackSize() - 1));

    const std::string wake = body(mainWindow(), "void MainWindow::wakeRestoredTab(");
    ASSERT_FALSE(wake.empty());
    const size_t load = wake.find("SessionManager::commit(");
    const size_t move = wake.find("moveScreenToScrollback(");
    const size_t size = wake.find("forceRecalcSize(");
    ASSERT_NE(load, std::string::npos);
    ASSERT_NE(move, std::string::npos) << "a woken tab no longer keeps its saved screen";
    ASSERT_NE(size, std::string::npos);
    EXPECT_LT(load, move);
    EXPECT_LT(move, size);
}

// INV-10 — a full-screen program's frame is never saved; the shell's text under
// it is.
TEST(LazyTabRestore, Inv10AltScreenSavesTheMainScreen) {
    TerminalGrid source(6, 20);
    feed(source, "shell text\r\n$ vim\x1b[?1049hVIM FRAME");
    ASSERT_TRUE(source.altScreenActive());
    TerminalGrid grid(24, 80);
    wakeInto(grid, source);
    ASSERT_EQ(grid.scrollbackSize(), 2);
    EXPECT_EQ(cellsText(grid.scrollbackLine(0)), QStringLiteral("shell text"));
    EXPECT_EQ(cellsText(grid.scrollbackLine(1)), QStringLiteral("$ vim"));
}

// INV-11 — a wrapped line on the saved screen comes back as one line.
TEST(LazyTabRestore, Inv11WrappedScreenRowStaysOneLine) {
    TerminalGrid source(6, 20);
    feed(source, "abcdefghijklmnopqrstuvwxyz0123\r\n$");
    ASSERT_TRUE(source.screenLineWrapped(0));
    TerminalGrid grid(24, 80);
    wakeInto(grid, source);
    ASSERT_EQ(grid.scrollbackSize(), 3);
    EXPECT_TRUE(grid.scrollbackLineWrapped(0));
    EXPECT_FALSE(grid.scrollbackLineWrapped(1));
    grid.resize(6, 40);
    ASSERT_EQ(grid.scrollbackSize(), 2) << "the two halves were not rejoined";
    EXPECT_EQ(cellsText(grid.scrollbackLine(0)),
              QStringLiteral("abcdefghijklmnopqrstuvwxyz0123"));
}

// INV-12 — a tab nobody has used saves its scrollback and a blank screen, so
// its prompt is not added to the history on each relaunch.
TEST(LazyTabRestore, Inv12UnusedTabDoesNotSaveItsScreen) {
    TerminalGrid source(6, 20);
    for (int i = 0; i < 8; ++i) feed(source, "line-" + QByteArray::number(i) + "\r\n");
    feed(source, "$ ");
    const int history = source.scrollbackSize();
    ASSERT_GT(history, 0);
    TerminalGrid grid(24, 80);
    wakeInto(grid, source, /*keepScreen=*/false);
    EXPECT_EQ(grid.scrollbackSize(), history) << "an unused tab's screen joined its history";

    const std::string save = body(mainWindow(), "void MainWindow::saveAllSessions(");
    const size_t key = save.find("key.screenUsed = t->screenUsed()");
    const size_t skip = save.find("*seen == key");
    ASSERT_NE(key, std::string::npos);
    ASSERT_NE(skip, std::string::npos);
    EXPECT_LT(save.find("m_sleepingTabs.contains(t)"), key)
        << "a tab still asleep must be passed over before its file is decided";
    EXPECT_LT(key, skip);
    EXPECT_NE(save.find("pinnedTitle, key.screenUsed)"), std::string::npos)
        << "the forced save ignores whether the tab was used";
    EXPECT_NE(save.find("key.screenUsed)", save.find("saveSessionAsync(")), std::string::npos)
        << "the timer save ignores whether the tab was used";
}

// INV-13 — a saved row's blank tail takes the theme it is restored under; a
// tail with a background of its own is kept.
TEST(LazyTabRestore, Inv13BlankTailTakesTheNewTheme) {
    TerminalGrid source(6, 20);
    source.setDefaultColours(QColor(Qt::black), QColor(Qt::yellow));
    feed(source, "plain\r\n\x1b[44mbar\x1b[K\x1b[0m\r\n$");
    ASSERT_EQ(source.cellAt(0, 19).attrs.bg.rgba(), QColor(Qt::yellow).rgba());

    TerminalGrid grid(24, 80);
    grid.setDefaultColours(QColor(Qt::white), QColor(Qt::darkGray));
    wakeInto(grid, source);
    ASSERT_EQ(grid.scrollbackSize(), 3);
    EXPECT_EQ(grid.scrollbackLine(0).size(), 5u) << "a bar in the old theme's background is left";
    EXPECT_EQ(cellsText(grid.scrollbackLine(1)), QStringLiteral("bar"));
    EXPECT_EQ(grid.scrollbackLine(1).size(), 20u) << "the program's own colour bar was cut";

    // A V3 row is full width and does not say which theme coloured its tail.
    QByteArray raw;
    QDataStream out(&raw, QIODevice::WriteOnly);
    out.setVersion(QDataStream::Qt_6_0);
    out << uint32_t(0x414E5453) << uint32_t(3) << int32_t(1) << int32_t(5)
        << int32_t(0) << int32_t(0) << int32_t(0) << int32_t(1) << int32_t(5);
    for (char ch : {'a', ' ', ' ', ' ', ' '})
        out << uint32_t(ch) << QColor(Qt::black).rgba() << QColor(Qt::yellow).rgba() << uint8_t(0);
    out << int32_t(0) << QString() << QString() << QString();
    TerminalGrid old(24, 80);
    ASSERT_TRUE(SessionManager::restore(&old, qCompress(raw, 6)));
    old.moveScreenToScrollback();
    ASSERT_EQ(old.scrollbackSize(), 1);
    EXPECT_EQ(old.scrollbackLine(0).size(), 1u);
}

// INV-6 — a file tab_order.txt names never ages out; an unlisted one does.
TEST(LazyTabRestore, Inv6ListedFilesNeverAgeOut) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard xdg;
    xdg.setTestMode(false);
    xdg.setEnv("XDG_DATA_HOME", tmp.path().toUtf8());

    const QString listed = SessionManager::sessionPath(QStringLiteral("ants-5225-listed"));
    const QString unlisted = SessionManager::sessionPath(QStringLiteral("ants-5225-unlisted"));
    for (const QString &p : {listed, unlisted}) {
        QFile f(p);
        ASSERT_TRUE(f.open(QIODevice::ReadWrite)) << qPrintable(p);
        f.write("blob");
        ASSERT_TRUE(f.flush());  // a write flushed at close would reset the mtime
        ASSERT_TRUE(f.setFileTime(QDateTime::currentDateTime().addDays(-40),
                                  QFileDevice::FileModificationTime));
    }
    SessionManager::saveTabOrder({QStringLiteral("ants-5225-listed")}, 0);

    SessionManager::cleanupOldSessions(30);
    EXPECT_TRUE(QFile::exists(listed)) << "a file tab_order.txt names was aged out";
    EXPECT_FALSE(QFile::exists(unlisted)) << "an unlisted 40-day-old file was kept";
}

// INV-3 — startup peeks; only wakeRestoredTab loads history and starts shells.
TEST(LazyTabRestore, Inv3RestoreLoadsNothingItself) {
    const std::string src = mainWindow();
    const std::string restore = body(src, "void MainWindow::restoreSessions(");
    ASSERT_FALSE(restore.empty());
    EXPECT_NE(restore.find("peekSession("), std::string::npos);
    EXPECT_NE(restore.find("beginTabWake("), std::string::npos);
    EXPECT_EQ(restore.find("loadSession("), std::string::npos)
        << "restoreSessions loads a tab's history itself";
    EXPECT_EQ(restore.find("startShell("), std::string::npos)
        << "restoreSessions starts a shell itself";

    const std::string wake = body(src, "void MainWindow::wakeRestoredTab(");
    ASSERT_FALSE(wake.empty());
    const size_t load = wake.find("SessionManager::commit(");
    const size_t start = wake.find("startShell(");
    const size_t track = wake.find("trackTerminalShell(");
    const size_t pid = wake.find("refreshStatusBarForActiveTab(");
    ASSERT_NE(load, std::string::npos);
    ASSERT_NE(start, std::string::npos);
    ASSERT_NE(track, std::string::npos);
    ASSERT_NE(pid, std::string::npos);
    EXPECT_LT(load, start);
    EXPECT_LT(start, track);
    EXPECT_LT(track, pid);
    EXPECT_NE(body(src, "void MainWindow::refreshStatusBarForActiveTab(")
                  .find("setShellPid(t->shellPid())"), std::string::npos)
        << "the wake's status-bar refresh no longer gives Claude the shell PID";
}

// INV-4 — a tab wakes when it becomes current, is renamed, or is named by
// index in a remote-control command.
TEST(LazyTabRestore, Inv4EveryNamedRouteWakes) {
    const std::string src = mainWindow();
    const std::string changed = body(src, "void MainWindow::onTabChanged(");
    ASSERT_FALSE(changed.empty());
    const size_t wake = changed.find("beginTabWake(");
    ASSERT_NE(wake, std::string::npos);
    const auto focused = changed.find("focusedTerminal()");
    ASSERT_NE(focused, std::string::npos);
    EXPECT_LT(wake, focused);

    const std::string rename = body(src, "bool MainWindow::setTabTitleForRemote(");
    ASSERT_FALSE(rename.empty());
    EXPECT_NE(rename.find("wakeRestoredTab("), std::string::npos);

    const std::string rc = ants_test::stripComments(ants_test::slurpRemoteControl());
    ASSERT_FALSE(rc.empty());
    EXPECT_NE(rc.find("wakeTerminalAtTab("), std::string::npos);
    EXPECT_EQ(rc.find("terminalAtTab("), std::string::npos)
        << "a RemoteControl command resolves a tab without waking it";
}

// INV-5 — a sleeping tab keeps its place in tab_order.txt and gets no blob.
TEST(LazyTabRestore, Inv5SaveSkipsSleepingTabsAfterOrdering) {
    const std::string save = body(mainWindow(), "void MainWindow::saveAllSessions(");
    ASSERT_FALSE(save.empty());
    const size_t ordered = save.find("tabOrder.append(");
    const size_t skipped = save.find("m_sleepingTabs");
    const size_t written = save.find("SessionManager::saveSession(");
    ASSERT_NE(ordered, std::string::npos);
    ASSERT_NE(skipped, std::string::npos);
    ASSERT_NE(written, std::string::npos);
    EXPECT_LT(ordered, skipped);
    EXPECT_LT(skipped, written);
}

// INV-7 — the 2 s title refresh leaves a sleeping tab's saved label alone.
TEST(LazyTabRestore, Inv7TitleRefreshSkipsSleepingTabs) {
    const std::string titles = body(mainWindow(), "void MainWindow::updateTabTitles(");
    ASSERT_FALSE(titles.empty());
    EXPECT_NE(titles.find("m_sleepingTabs"), std::string::npos);
}
