// ANTS-7882 — open a commit or a roadmap item from terminal text.
// Contract: spec.md beside this file.

#include "config.h"
#include "diffviewer.h"
#include "roadmapdialog.h"
#include "terminalgrid.h"
#include "terminalref.h"
#include "terminalwidget.h"
#include "vtparser.h"

#include "../../_support/xdg_guard.h"

#include <QCheckBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMouseEvent>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextBrowser>

#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <string>

namespace {

using terminalref::Reference;

template <typename Pred>
bool pumpUntil(Pred pred, int budgetMs) {
    QElapsedTimer t;
    t.start();
    while (!pred() && t.elapsed() < budgetMs)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    return pred();
}

bool writeFile(const QString &path, const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(data) == data.size();
}

// Runs git in `dir`; its output, or nothing when it failed.
std::optional<QString> git(const QString &dir, const QStringList &args) {
    QProcess p;
    p.setWorkingDirectory(dir);
    p.start(QStringLiteral("git"), args);
    if (!p.waitForFinished(30000) || p.exitCode() != 0) return std::nullopt;
    return QString::fromUtf8(p.readAllStandardOutput()).trimmed();
}

// The reference at the first letter of `word` in `line`, as "C:text" for a
// commit, "R:text" for an item, or "-".
std::string at(const char *line, const char *word) {
    const QString s = QString::fromUtf8(line);
    const auto r = terminalref::referenceAt(s, s.indexOf(QString::fromUtf8(word)));
    if (!r) return "-";
    return (r->kind == Reference::Kind::Commit ? "C:" : "R:") + r->text.toStdString();
}

}  // namespace

TEST(TerminalReferences, Inv1OnlyAWordStandingAlone) {
    EXPECT_EQ(at("f43ae2178 ROADMAP, CHANGELOG", "f43"), "C:f43ae2178");
    EXPECT_EQ(at("[main 09dc650] Tests", "dc6"), "C:09dc650");
    EXPECT_EQ(at("fixed in 09dc65049.", "09dc"), "C:09dc65049");
    EXPECT_EQ(at("9a9d19d..f43ae21", "9a9"), "C:9a9d19d") << "a range's first commit";
    EXPECT_EQ(at("9a9d19d..f43ae21", "f43"), "C:f43ae21") << "a range's last commit";
    EXPECT_EQ(at("ANTS-7882: open it", "ANTS"), "R:ANTS-7882");
    EXPECT_EQ(at("(see HRTH-0174, please)", "0174"), "R:HRTH-0174");

    EXPECT_EQ(at("f43ae2178 ROADMAP", "ROAD"), "-");
    EXPECT_EQ(at("abc123", "abc"), "-") << "six digits are too few";
    EXPECT_EQ(at("the wall was defaced", "defaced"), "-") << "a word with no digit";
    EXPECT_EQ(at("7f3c2a10-5fd7-46c4-ad7f-09e90ba7aebb", "09e9"), "-") << "a UUID";
    EXPECT_EQ(at("build/f43ae2178/out", "f43"), "-") << "a path";
    EXPECT_EQ(at("f43ae2178.log", "f43"), "-") << "a file name";
    EXPECT_EQ(at("0xf43ae2178", "f43"), "-");
    EXPECT_EQ(at("core.f43ae2178", "f43"), "-") << "a file name's end";
    EXPECT_EQ(at("lane/ANTS-7882", "ANTS"), "-") << "a branch";
    EXPECT_EQ(at("CVE-2026-1234", "CVE"), "-");
}

TEST(TerminalReferences, Inv2CtrlClickReportsIt) {
    TerminalWidget w;
    w.resize(w.sizeForGrid(60, 6));
    w.show();
    QCoreApplication::processEvents();
    w.forceRecalcSize();
    VtParser parser{[&w](const VtAction &a) { w.grid()->processAction(a); }};
    // The wide character puts the hash's column past its place in the text.
    const std::string text = "\xE4\xB8\xAD f43ae2178 fix\r\nANTS-7882 done";
    parser.feed(text.data(), static_cast<int>(text.size()));

    std::string got;
    QObject::connect(&w, &TerminalWidget::referenceActivated, &w, [&got](const Reference &r) {
        got = (r.kind == Reference::Kind::Commit ? "C:" : "R:") + r.text.toStdString();
    });
    const QSize cell = w.sizeForGrid(1, 1) - w.sizeForGrid(0, 0);
    const auto click = [&](int row, int col, Qt::KeyboardModifiers mods) {
        got.clear();
        const QPointF pos(w.padding() + col * cell.width() + cell.width() / 2.0,
                          w.padding() + row * cell.height() + cell.height() / 2.0);
        for (const auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            QMouseEvent e(type, pos, w.mapToGlobal(pos), Qt::LeftButton,
                          type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, mods);
            QCoreApplication::sendEvent(&w, &e);
        }
        return got;
    };
    EXPECT_EQ(click(0, 3, Qt::ControlModifier), "C:f43ae2178");
    EXPECT_EQ(click(0, 11, Qt::ControlModifier), "C:f43ae2178") << "its last digit";
    EXPECT_EQ(click(0, 13, Qt::ControlModifier), "") << "the word after it";
    EXPECT_EQ(click(1, 2, Qt::ControlModifier), "R:ANTS-7882");
    EXPECT_EQ(click(0, 3, Qt::NoModifier), "") << "a plain click opened it";
}

TEST(TerminalReferences, Inv3AnItemIsFoundByItsOwnLine) {
    QTemporaryDir dir;
    const QString live = dir.filePath(QStringLiteral("ROADMAP.md"));
    const QString archive = dir.filePath(QStringLiteral("docs/roadmap"));
    ASSERT_TRUE(writeFile(live, "## Now\n\n- \xF0\x9F\x93\x8B [ANTS-0001] **One.** After [ANTS-0003].\n"
                                "  Needs [ANTS-0004].\n"));
    ASSERT_TRUE(writeFile(archive + QStringLiteral("/0.6.md"),
                          "- \xE2\x9C\x85 [ANTS-0002] **Two.**\n"));
    EXPECT_TRUE(terminalref::roadmapHasItem(live, archive, QStringLiteral("ANTS-0001")));
    EXPECT_TRUE(terminalref::roadmapHasItem(live, archive, QStringLiteral("ANTS-0002")));
    EXPECT_FALSE(terminalref::roadmapHasItem(live, QString(), QStringLiteral("ANTS-0002")));
    EXPECT_FALSE(terminalref::roadmapHasItem(live, archive, QStringLiteral("ANTS-0003")));
    EXPECT_FALSE(terminalref::roadmapHasItem(live, archive, QStringLiteral("ANTS-0004")));
    EXPECT_FALSE(terminalref::roadmapHasItem(live, archive, QStringLiteral("ANTS-000")));
}

TEST(TerminalReferences, Inv4TheCommitWindowShowsOneCommit) {
    if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty())
        GTEST_SKIP() << "git not in PATH";
    QTemporaryDir tmp;
    const QString dir = tmp.path();
    const QString ran = dir + QStringLiteral("/external-ran");
    ASSERT_TRUE(git(dir, {"init", "-q"}));
    ASSERT_TRUE(git(dir, {"config", "user.name", "Test"}));
    ASSERT_TRUE(git(dir, {"config", "user.email", "test@example.com"}));
    ASSERT_TRUE(writeFile(dir + QStringLiteral("/a.txt"), "first\n"));
    ASSERT_TRUE(git(dir, {"add", "a.txt"}));
    ASSERT_TRUE(git(dir, {"commit", "-q", "-m", "The first commit"}));
    ASSERT_TRUE(writeFile(dir + QStringLiteral("/a.txt"), "first\nsecond\n"));
    ASSERT_TRUE(git(dir, {"commit", "-q", "-a", "-m", "The second commit"}));
    const auto hash = git(dir, {"rev-parse", "HEAD"});
    ASSERT_TRUE(hash);
    ASSERT_TRUE(writeFile(dir + QStringLiteral("/a.txt"), "first\nsecond\nnot committed\n"));
    ASSERT_TRUE(writeFile(dir + QStringLiteral("/.gitattributes"), "a.txt diff=own\n"));
    ASSERT_TRUE(git(dir, {"config", "diff.own.textconv", QStringLiteral("touch %1; cat").arg(ran)}));

    QWidget host;
    QDialog *dialog = diffviewer::showCommit(&host, dir, *hash, QStringLiteral("Dark"));
    auto *viewer = dialog->findChild<QTextBrowser *>();
    ASSERT_NE(viewer, nullptr);
    ASSERT_TRUE(pumpUntil([&] {
        return viewer->toPlainText().contains(QStringLiteral("+second"));
    }, 30000)) << viewer->toPlainText().toStdString();
    const QString text = viewer->toPlainText();
    EXPECT_TRUE(text.contains(QStringLiteral("The second commit")));
    EXPECT_TRUE(text.contains(QStringLiteral("a.txt")));
    EXPECT_FALSE(text.contains(QStringLiteral("The first commit")));
    EXPECT_FALSE(text.contains(QStringLiteral("not committed")));
    EXPECT_FALSE(QFile::exists(ran)) << "a program the repository names ran";
}

TEST(TerminalReferences, Inv5TheItemShowsWhateverFiltersWereSaved) {
    ants_test::XdgGuard guard;
    QTemporaryDir dir;
    guard.setTestMode(false);
    guard.setEnv("XDG_CONFIG_HOME", dir.filePath(QStringLiteral("config")).toUtf8());
    guard.setEnv("XDG_DATA_HOME", dir.filePath(QStringLiteral("data")).toUtf8());
    const QString path =
        QFileInfo(dir.path()).canonicalFilePath() + QStringLiteral("/ROADMAP.md");
    ASSERT_TRUE(writeFile(path, "# ROADMAP\n\n## Now\n\n"
        "- \xF0\x9F\x93\x8B [ANTS-0001] **A planned thing.**\n  Kind: fix.\n"
        "- \xF0\x9F\x93\x8B [ANTS-0002] **Another thing.**\n  Kind: fix.\n"));
    Config cfg;
    const auto docOnly = [](RoadmapDialog &dlg) {
        return dlg.findChild<QCheckBox *>(QStringLiteral("roadmap-filter-kind-doc"));
    };
    const auto text = [](RoadmapDialog &dlg) {
        return dlg.findChild<QTextBrowser *>()->toPlainText();
    };
    {
        RoadmapDialog dlg(path, QStringLiteral("light"), nullptr, &cfg);
        ASSERT_NE(docOnly(dlg), nullptr);
        docOnly(dlg)->setChecked(true);   // hides both items
    }
    {
        RoadmapDialog dlg(path, QStringLiteral("light"), nullptr, &cfg);
        ASSERT_TRUE(docOnly(dlg)->isChecked()) << "the filter was not saved";
        dlg.showItem(QStringLiteral("ANTS-0001"));
        EXPECT_TRUE(pumpUntil([&] {
            return text(dlg).contains(QStringLiteral("A planned thing"))
                && !text(dlg).contains(QStringLiteral("Another thing"));
        }, 10000)) << text(dlg).toStdString();
    }
    RoadmapDialog dlg(path, QStringLiteral("light"), nullptr, &cfg);
    EXPECT_TRUE(docOnly(dlg)->isChecked()) << "the saved filter was changed";
}
