// Feature-conformance test for spec.md (ANTS-6620) — the Review Changes
// dialog reads git's quoted status paths, and a new probe round cancels the
// one still running.
//
//   INV-1 — a quoted or octal-escaped status path is read as the real path.
//   INV-2 — Refresh cancels the round in flight instead of adding to it.
//   INV-3 — opened in a subfolder, Status paths link to their diff hunks.
//   INV-4 — a path holding " b/" keys its diff header right.

#include "diffviewer.h"

#include <QCoreApplication>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QProcess>
#include <QPushButton>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QWidget>

#include <gtest/gtest.h>

namespace {

bool gitOnPath() {
    return !QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty();
}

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

bool writeBytes(const QString &path, const QByteArray &bytes) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           f.write(bytes) == bytes.size();
}

// git init + a LOCAL identity (never the host's config) + one commit of
// `relPath`.
bool makeRepoAndCommit(const QString &dir, const QString &relPath,
                       const QByteArray &content) {
    return runGit(dir, {QStringLiteral("init"), QStringLiteral("-q")})
        && runGit(dir, {QStringLiteral("config"), QStringLiteral("user.name"),
                        QStringLiteral("Test")})
        && runGit(dir, {QStringLiteral("config"), QStringLiteral("user.email"),
                        QStringLiteral("test@example.com")})
        && writeBytes(dir + QLatin1Char('/') + relPath, content)
        && runGit(dir, {QStringLiteral("add"), relPath})
        && runGit(dir, {QStringLiteral("commit"), QStringLiteral("-q"),
                        QStringLiteral("-m"), QStringLiteral("initial")});
}

// The dialog shows a "Loading git status" placeholder until every probe of
// the first round has finished and finalize() has rendered. `asHtml` returns
// the rendered HTML, so the links can be counted.
QString renderOnce(const QString &dir, bool asHtml = false) {
    QWidget host;
    QDialog *dialog = diffviewer::show(&host, dir, QStringLiteral("Dark"));
    if (!dialog) return {};
    auto *viewer = dialog->findChild<QTextBrowser *>();
    QString text;
    if (viewer) {
        QElapsedTimer t;
        t.start();
        while (viewer->toPlainText().contains(QStringLiteral("Loading git status"))
               && t.elapsed() < 60000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        text = asHtml ? viewer->toHtml() : viewer->toPlainText();
    }
    dialog->close();
    QCoreApplication::processEvents();
    return text;
}

}  // namespace

// INV-1 — git quotes a path holding a space and, by default, escapes a
// non-ASCII one as octal bytes. Read raw, `"a b.txt"` named no file.
TEST(ReviewChangesProbeRounds, Ants6620QuotedStatusPathsResolve) {
    if (!gitOnPath()) GTEST_SKIP() << "git not in PATH";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(makeRepoAndCommit(tmp.path(), QStringLiteral("c d.txt"),
                                  "one\n"));
    ASSERT_TRUE(writeBytes(tmp.filePath(QStringLiteral("c d.txt")),
                           "one\ntwo\nthree\n"));
    ASSERT_TRUE(writeBytes(tmp.filePath(QStringLiteral("a b.txt")),
                           "spaced-content\n"));
    ASSERT_TRUE(writeBytes(tmp.filePath(QString::fromUtf8("\xc3\xa9.txt")),
                           "accent-content\n"));

    const QString text = renderOnce(tmp.path());
    ASSERT_FALSE(text.isEmpty()) << "the dialog never rendered";
    EXPECT_TRUE(text.contains(QStringLiteral("+spaced-content")))
        << "an untracked file with a space in its name must show its content";
    EXPECT_TRUE(text.contains(QStringLiteral("+accent-content")))
        << "an untracked file with a non-ASCII name must show its content";
    EXPECT_FALSE(text.contains(QStringLiteral("(unreadable)")))
        << "no New-files entry may read as unreadable; got:\n" << text.toStdString();
    EXPECT_TRUE(text.contains(QStringLiteral("(3 lines)")))
        << "a modified file with a space in its name must get its line count";
}

// INV-2 — each refresh used to start five more git processes beside the
// ones still running, so a change burst longer than a probe piled them up.
TEST(ReviewChangesProbeRounds, Ants6620RefreshCancelsTheRunningRound) {
    if (!gitOnPath()) GTEST_SKIP() << "git not in PATH";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(makeRepoAndCommit(tmp.path(), QStringLiteral("f.txt"), "v1\n"));

    QWidget host;
    QDialog *dialog = diffviewer::show(&host, tmp.path(), QStringLiteral("Dark"));
    ASSERT_NE(dialog, nullptr);
    auto *refresh = dialog->findChild<QPushButton *>(QStringLiteral("reviewRefreshBtn"));
    ASSERT_NE(refresh, nullptr) << "no Refresh button (objectName reviewRefreshBtn)";

    // No event processing in between: a probe's exit is only noticed by the
    // event loop, so every round's processes still count as running unless
    // the dialog itself stopped them.
    refresh->click();
    refresh->click();
    int runningStatus = 0;
    for (QProcess *p : dialog->findChildren<QProcess *>())
        if (p->arguments().contains(QStringLiteral("status")) &&
            p->state() != QProcess::NotRunning)
            ++runningStatus;
    EXPECT_EQ(runningStatus, 1)
        << "after the open and two refreshes, only the newest round's "
           "git status may still run";

    dialog->close();
    QCoreApplication::processEvents();
}

namespace {

// How many links in `html` point at `repoRelPath`'s jump target. The id is
// diffviewer's fileAnchorId: "f-" + the path's UTF-8 bytes in hex.
int linksTo(const QString &html, const QString &repoRelPath) {
    const QString id = QStringLiteral("f-") + QString::fromLatin1(repoRelPath.toUtf8().toHex());
    return int(html.count(QStringLiteral("href=\"#%1\"").arg(id)));
}

}  // namespace

// INV-3 — git status printed paths relative to the folder the dialog opened
// in (`x.txt`, `../top.txt`), the diff relative to the repo root
// (`sub/x.txt`, `top.txt`), so no Status entry linked to its hunk. The
// diffstat row links either way, so a fixed Status entry makes two links.
TEST(ReviewChangesProbeRounds, Ants6983SubfolderStatusLinksToItsHunk) {
    if (!gitOnPath()) GTEST_SKIP() << "git not in PATH";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(QDir().mkpath(tmp.filePath(QStringLiteral("sub"))));
    ASSERT_TRUE(makeRepoAndCommit(tmp.path(), QStringLiteral("top.txt"), "t1\n"));
    ASSERT_TRUE(writeBytes(tmp.filePath(QStringLiteral("sub/x.txt")), "x1\n"));
    ASSERT_TRUE(runGit(tmp.path(), {QStringLiteral("add"), QStringLiteral("sub/x.txt")}));
    ASSERT_TRUE(runGit(tmp.path(), {QStringLiteral("commit"), QStringLiteral("-q"),
                                    QStringLiteral("-m"), QStringLiteral("sub")}));
    ASSERT_TRUE(writeBytes(tmp.filePath(QStringLiteral("top.txt")), "t1\nt2\n"));
    ASSERT_TRUE(writeBytes(tmp.filePath(QStringLiteral("sub/x.txt")), "x1\nx2\n"));
    ASSERT_TRUE(writeBytes(tmp.filePath(QStringLiteral("sub/new.txt")),
                           "sub-new-content\n"));

    const QString html = renderOnce(tmp.filePath(QStringLiteral("sub")), true);
    ASSERT_FALSE(html.isEmpty()) << "the dialog never rendered";
    EXPECT_EQ(linksTo(html, QStringLiteral("sub/x.txt")), 2)
        << "a file inside the subfolder must link from Status and diffstat";
    EXPECT_EQ(linksTo(html, QStringLiteral("top.txt")), 2)
        << "a file outside the subfolder must link from Status and diffstat";
    EXPECT_TRUE(html.contains(QStringLiteral("+sub-new-content")))
        << "an untracked file must still be read from the repo root";
    EXPECT_FALSE(html.contains(QStringLiteral("(unreadable)")));
}

// ANTS-7117 — git quotes a header path holding a non-ASCII byte (octal) or
// a quote, so the hunk had no key and its Status entry no link.
TEST(ReviewChangesProbeRounds, Ants7117QuotedHeaderPathKeysItsHunk) {
    if (!gitOnPath()) GTEST_SKIP() << "git not in PATH";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString name = QString::fromUtf8("q\"\xc3\xa9.txt");
    ASSERT_TRUE(makeRepoAndCommit(tmp.path(), name, "one\n"));
    ASSERT_TRUE(writeBytes(tmp.filePath(name), "one\ntwo\n"));

    const QString html = renderOnce(tmp.path(), true);
    ASSERT_FALSE(html.isEmpty()) << "the dialog never rendered";
    EXPECT_GE(linksTo(html, name), 1)
        << "the Status entry must link to its hunk";
    EXPECT_TRUE(html.contains(QStringLiteral("name=\"f-%1\"").arg(
                    QString::fromLatin1(name.toUtf8().toHex()))) ||
                html.contains(QStringLiteral("name='f-%1'").arg(
                    QString::fromLatin1(name.toUtf8().toHex()))))
        << "the hunk must carry the anchor the link names";
}

// INV-4 — `diff --git a/x b/y.txt b/x b/y.txt` was split on its first " b/",
// keying the hunk as `y.txt b/x b/y.txt`, so the file got no link at all.
TEST(ReviewChangesProbeRounds, Ants6983HeaderPathHoldingSpaceBSlashKeysRight) {
    if (!gitOnPath()) GTEST_SKIP() << "git not in PATH";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(QDir().mkpath(tmp.filePath(QStringLiteral("x b"))));
    ASSERT_TRUE(makeRepoAndCommit(tmp.path(), QStringLiteral("x b/y.txt"), "one\n"));
    ASSERT_TRUE(writeBytes(tmp.filePath(QStringLiteral("x b/y.txt")), "one\ntwo\n"));

    const QString html = renderOnce(tmp.path(), true);
    ASSERT_FALSE(html.isEmpty()) << "the dialog never rendered";
    EXPECT_EQ(linksTo(html, QStringLiteral("x b/y.txt")), 2)
        << "the file must link from Status and diffstat to its hunk";
}
