// Contract: spec.md beside this file (ANTS-5185). What the add-on does with the
// notes is in test_notes.mjs.

#include "claudenotespage.h"
#include "claudepanel.h"
#include "config.h"
#include "mainwindow.h"

#include "../../_support/testfiles.h"
#include "../../_support/window_sandbox.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QPlainTextEdit>
#include <QTabWidget>

namespace {

QByteArray readAll(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("(none)");
}

struct Page {
    ants_test::WindowSandbox box;
    QString project = QStringLiteral("/p/one");
    ClaudeNotesPage page{[this] { return project; }};
    QPlainTextEdit *text = page.findChild<QPlainTextEdit *>();

    bool shows(const QString &part) const {
        for (const QLabel *label : page.findChildren<QLabel *>())
            if (label->text().contains(part)) return true;
        return false;
    }
};

}  // namespace

// INV-1
TEST(ClaudeNotes, EachProjectKeepsItsOwn) {
    Page p;
    ASSERT_TRUE(p.box.init());
    p.page.refresh();
    EXPECT_TRUE(p.shows("one"));
    p.text->insertPlainText("Run the tests");
    const QString one = ClaudeNotesPage::fileOf("/p/one"), two = ClaudeNotesPage::fileOf("/p/two");
    EXPECT_TRUE(ants_test::waitUntil([&] { return readAll(one) == "Run the tests"; }));
    EXPECT_FALSE(QFile::permissions(one) & (QFile::ReadGroup | QFile::ReadOther));

    p.text->insertPlainText(" twice");
    p.project = "/p/two";   // before it was saved
    p.page.refresh();
    EXPECT_EQ(readAll(one), "Run the tests twice");
    EXPECT_TRUE(p.text->toPlainText().isEmpty());
    EXPECT_FALSE(QFileInfo::exists(two)) << "nothing was typed for it";
    p.project = "/p/one";
    p.page.refresh();
    EXPECT_EQ(p.text->toPlainText(), "Run the tests twice");

    {
        ClaudeNotesPage closing([] { return QStringLiteral("/p/two"); });
        closing.refresh();
        closing.findChild<QPlainTextEdit *>()->insertPlainText("Two");
    }
    EXPECT_EQ(readAll(two), "Two");
}

// INV-2
TEST(ClaudeNotes, UnsavedTextStays) {
    Page p;
    ASSERT_TRUE(p.box.init());
    const QString dir = QFileInfo(ClaudeNotesPage::fileOf("/p/one")).path();
    ASSERT_TRUE(QDir().mkpath(QFileInfo(dir).path()));
    ants_test::writeFile(dir, "a file where the folder goes");
    p.page.refresh();
    p.text->insertPlainText("Keep me");
    p.project = "/p/two";
    p.page.refresh();
    EXPECT_EQ(p.text->toPlainText(), "Keep me");
    EXPECT_TRUE(p.shows("could not be saved"));
    ASSERT_TRUE(QFile::remove(dir));
    p.page.refresh();
    EXPECT_TRUE(p.text->toPlainText().isEmpty());
    EXPECT_FALSE(p.shows("could not be saved"));
    EXPECT_EQ(readAll(ClaudeNotesPage::fileOf("/p/one")), "Keep me");
}

// INV-3
TEST(ClaudeNotes, AChangeElsewhereShows) {
    Page p;
    ASSERT_TRUE(p.box.init());
    p.page.refresh();
    const QString file = ClaudeNotesPage::fileOf(p.project);
    ASSERT_TRUE(QDir().mkpath(QFileInfo(file).path()));
    ants_test::writeFile(file, "From another window");
    p.page.refresh();
    EXPECT_EQ(p.text->toPlainText(), "From another window");
    p.text->moveCursor(QTextCursor::End);
    p.page.refresh();
    EXPECT_TRUE(p.text->textCursor().atEnd()) << "the cursor jumped";
    p.text->insertPlainText(" and mine");
    ants_test::writeFile(file, "Again");
    p.page.refresh();
    EXPECT_EQ(p.text->toPlainText(), "From another window and mine");
    ASSERT_TRUE(ants_test::waitUntil([&] { return readAll(file) == "From another window and mine"; }));
    ants_test::writeFile(file, "Later");
    p.page.refresh();
    EXPECT_EQ(p.text->toPlainText(), "Later");
}

// INV-4
TEST(ClaudeNotes, LongNotesAreSaidToBeCut) {
    Page p;
    ASSERT_TRUE(p.box.init());
    p.page.refresh();
    p.text->setPlainText(QString(8000, 'a'));
    EXPECT_FALSE(p.shows("only the first"));
    p.text->insertPlainText("a");
    EXPECT_TRUE(p.shows("only the first"));
}

// INV-6
TEST(ClaudeNotes, TheFileIsWhereTheAddOnLooks) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    EXPECT_EQ(ClaudeNotesPage::fileOf("/home/u/My App"),
              box.tmp.filePath("data/ants-terminal/notes/home/u/My App/notes.md"));
}

// INV-1, for a long path with letters that take more than one byte each.
TEST(ClaudeNotes, ALongPathIsNoProblem) {
    Page p;
    ASSERT_TRUE(p.box.init());
    p.project = "/p";
    for (int i = 0; i < 12; ++i) p.project += '/' + QString(30, QChar(0x0416));
    p.page.refresh();
    p.text->insertPlainText("Kept");
    EXPECT_TRUE(ants_test::waitUntil([&] { return readAll(ClaudeNotesPage::fileOf(p.project)) == "Kept"; }));
}

// The page is in the panel, for the tab's project.
TEST(ClaudeNotes, ThePanelHasThePage) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    {
        Config config;
        config.setConfirmCloseWithProcesses(false);
        config.setWelcomeShown(true);
        config.setLastSeenVersion("9999");
        config.setClaudePanel(true);
    }
    MainWindow window;
    window.show();
    auto *page = window.findChild<ClaudeNotesPage *>();
    ASSERT_NE(page, nullptr);
    auto *panel = window.findChild<ClaudePanel *>();
    ASSERT_NE(panel, nullptr);
    panel->findChild<QTabWidget *>()->setCurrentWidget(page);
    page->refresh();
    EXPECT_TRUE(page->findChild<QLabel *>()->text().startsWith("Notes for Claude: "));
}
