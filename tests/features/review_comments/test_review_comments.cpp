// Contract: spec.md beside this file (ANTS-8110).

#include "claudetabtracker.h"
#include "config.h"
#include "diffcomments.h"
#include "diffviewer.h"
#include "mainwindow.h"
#include "terminalwidget.h"
#include "vtparser.h"

#include "../../_support/window_sandbox.h"

#include <gtest/gtest.h>

#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QDialog>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QTest>
#include <QTextBrowser>

#include <csignal>
#include <memory>

namespace {

// The window deletes itself when it closes.
bool isOpen(const QPointer<QDialog> &window) {
    const QDialog *there = window.data();
    return there && there->isVisible();
}

void expectLine(const QStringList &lines, qsizetype index, const QString &path,
                qint64 number, bool removed, const QString &code) {
    SCOPED_TRACE(QStringLiteral("display line %1: %2").arg(index).arg(lines.at(index)).toStdString());
    const auto line = diffcomments::lineAt(lines, index);
    ASSERT_TRUE(line.has_value()) << "expected a hunk location";
    EXPECT_EQ(line->path, path);
    EXPECT_EQ(line->number, number);
    EXPECT_EQ(line->removed, removed);
    EXPECT_EQ(line->code, code);
}

struct ReviewRepo {
    ants_test::WindowSandbox box;
    QString cwd;

    bool init() {
        if (!box.init()) return false;
        cwd = box.tmp.filePath("repo");
        if (!QDir().mkpath(cwd)) return false;
        return git({"init", "-q"}) && write("first\nsecond\n");
    }

    bool git(const QStringList &args) const {
        QProcess p;
        p.setWorkingDirectory(cwd);
        p.start("git", QStringList{"-c", "user.name=t", "-c", "user.email=t@example.com"} + args);
        return p.waitForFinished(10000) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
    }

    bool write(const QByteArray &text) const {
        QFile file(cwd + "/example.cpp");
        return file.open(QIODevice::WriteOnly) && file.write(text) == text.size() && file.flush();
    }
};

bool selectLine(QTextBrowser &viewer, const QString &line) {
    const QTextCursor cursor = viewer.document()->find(line);
    if (cursor.isNull()) return false;
    viewer.setTextCursor(cursor);
    viewer.ensureCursorVisible();
    return true;
}

bool commentOn(QDialog &review, const QString &line, const QString &comment, bool mouse = false) {
    auto *viewer = review.findChild<QTextBrowser *>();
    auto *editor = review.findChild<QPlainTextEdit *>("reviewCommentEditor");
    if (!viewer || !editor || !selectLine(*viewer, line)) return false;
    const QPoint at = viewer->cursorRect().center();
    QContextMenuEvent event(mouse ? QContextMenuEvent::Mouse : QContextMenuEvent::Keyboard,
                            at, viewer->viewport()->mapToGlobal(at));
    QCoreApplication::sendEvent(mouse ? viewer->viewport() : viewer, &event);
    auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
    if (!menu) return false;
    const auto actions = menu->actions();
    menu->close();
    if (actions.isEmpty() || actions.first()->text() != QStringLiteral("Comment on This Line…"))
        return false;
    actions.first()->trigger();
    if (!editor->isVisible()) return false;
    editor->setPlainText(comment);
    return true;
}

// A menu that closed can leave no window active, and then no shortcut works.
bool ctrlEnter(QPlainTextEdit *editor) {
    editor->window()->activateWindow();
    editor->setFocus();
    if (!ants_test::waitUntil([editor] { return editor->hasFocus(); })) return false;
    QTest::keyClick(editor, Qt::Key_Return, Qt::ControlModifier);
    return true;
}

struct ChatWindow {
    ReviewRepo repo;
    QByteArray sent;
    std::unique_ptr<MainWindow> window;
    TerminalWidget *pane = nullptr;
    ClaudeTabTracker *tracker = nullptr;
    QPointer<QDialog> review;
    pid_t claude = 0;

    bool init(bool bracketed = true, const QByteArray &contents = "first\nsecond\n") {
        if (!repo.init() || !repo.write(contents)) return false;
        repo.box.guard.unsetEnv("CLAUDE_CONFIG_DIR");
        repo.box.guard.unsetEnv("ANTS_OSC133_KEY");
        {
            Config config;
            config.setConfirmCloseWithProcesses(false);
            config.setClaudeMcpRedactSecrets(true);
            config.setConfirmDangerousPaste(true);
            config.setWelcomeShown(true);
            config.setLastSeenVersion("9999");
        }
        const QString program = repo.box.tmp.filePath("claude");
        if (!QFile::link("/bin/sh", program)) return false;
        window = std::make_unique<MainWindow>();
        window->show();
        pane = window->findChild<TerminalWidget *>();
        tracker = window->findChild<ClaudeTabTracker *>();
        if (!pane || !tracker || !ants_test::waitUntil([this] { return pane->shellPid() > 0; }))
            return false;
        pane->writeCommand(QStringLiteral("cd '%1' && '%2' -c 'sleep 600 & wait'").arg(repo.cwd, program));
        if (!ants_test::waitUntil([this] {
                claude = tracker->claudePid(pane->shellPid());
                return claude > 0 && pane->shellCwd() == repo.cwd;
            })) return false;

        pane->setPtyCaptureForTest([this](const QByteArray &bytes) { sent += bytes; });
        auto batch = std::make_shared<VtBatch>();
        VtParser parser([&batch](const VtAction &action) { batch->actions.push_back(action); });
        batch->rawBytes = bracketed ? "\x1b[?2004h" : "\x1b[?2004l";
        parser.feed(batch->rawBytes.constData(), static_cast<int>(batch->rawBytes.size()));
        if (!QMetaObject::invokeMethod(pane, "onVtBatch", Qt::DirectConnection,
                                       Q_ARG(VtBatchPtr, VtBatchPtr(batch)))) return false;

        for (auto *action : window->findChildren<QAction *>()) {
            if (action->text() != "&Review Changes...") continue;
            action->trigger();
            review = window->findChild<QDialog *>("reviewChangesDialog");
            break;
        }
        auto *viewer = review ? review->findChild<QTextBrowser *>() : nullptr;
        const QString first = QLatin1Char('+') + QString::fromUtf8(contents.left(5));
        return viewer && ants_test::waitUntil([viewer, first] { return selectLine(*viewer, first); });
    }

    ~ChatWindow() {
        if (claude > 0) ::kill(-claude, SIGKILL);
    }
};

}  // namespace

TEST(ReviewComments, FindsBothSidesAndNewFiles) {
    const QStringList lines = {"diff --git a/src/a.cpp b/src/a.cpp", "--- a/src/a.cpp",
        "+++ b/src/a.cpp", "@@ -4,2 +10,2 @@ void f()", " context", "-old", "+new",
        "@@ -20 +26 @@", "-one", "+two", "", "━━ New files ━━",
        "diff --git a/new file.cpp b/new file.cpp", "--- /dev/null", "+++ b/new file.cpp",
        "@@ -0,0 +1,2 @@ (truncated at 200 KB)", "+first", "+second"};
    expectLine(lines, 4, "src/a.cpp", 10, false, "context");
    expectLine(lines, 5, "src/a.cpp", 5, true, "old");
    expectLine(lines, 6, "src/a.cpp", 11, false, "new");
    expectLine(lines, 9, "src/a.cpp", 26, false, "two");
    expectLine(lines, 17, "new file.cpp", 2, false, "second");

    const QStringList renamed = {"diff --git a/old.cpp b/new.cpp", "similarity index 90%",
        "rename from old.cpp", "rename to new.cpp", "--- a/old.cpp", "+++ b/new.cpp",
        "@@ -3 +3 @@", "-was", "+is"};
    expectLine(renamed, 7, "old.cpp", 3, true, "was");
    expectLine(renamed, 8, "new.cpp", 3, false, "is");
}

TEST(ReviewComments, UsesHunkCounts) {
    const QStringList lines = {"━━ Status ━━", " M x", "commit abc", "x | 5 ++-",
        "diff --git a/x b/x", "--- a/x", "+++ b/x", "@@ -5,3 +8,4 @@", "--- a/fake",
        "\\ No newline at end of file", "+++ b/fake", " @@ -1 +1 @@", "+diff --git a/y b/y",
        " tail", "+outside", "diff --cc conflict", "@@@ -1 -1 +1 @@@", "++conflict"};
    expectLine(lines, 8, "x", 5, true, "-- a/fake");
    expectLine(lines, 10, "x", 8, false, "++ b/fake");
    expectLine(lines, 11, "x", 9, false, "@@ -1 +1 @@");
    expectLine(lines, 12, "x", 10, false, "diff --git a/y b/y");
    expectLine(lines, 13, "x", 11, false, "tail");
    for (int index : {0, 1, 2, 3, 4, 5, 6, 7, 9, 14, 15, 16, 17})
        EXPECT_FALSE(diffcomments::lineAt(lines, index).has_value())
            << "display line " << index << ": " << lines.at(index).toStdString();
}

TEST(ReviewComments, FormatsTheDraft) {
    const auto asIs = [](const QString &text) { return text; };
    const QString longCode(130, QLatin1Char('x'));
    const QList<diffcomments::Comment> comments = {
        {{"src/foo.cpp", 42, false, "   int x = 1;  "}, "This should be zero."},
        {{"src/bar.cpp", 7, true, longCode}, "Why did this go?\nPlease check."}};
    EXPECT_EQ(diffcomments::message(comments, asIs),
        QStringLiteral("My comments on the uncommitted changes:\n\n"
                       "src/foo.cpp:42  `int x = 1;`\nThis should be zero.\n\n"
                       "src/bar.cpp:7 (removed line)  `%1…`\nWhy did this go?\nPlease check.")
            .arg(longCode.left(119)));

    const QString symbol = QStringLiteral("🙂");
    EXPECT_TRUE(diffcomments::message({{{"emoji.txt", 1, false, symbol.repeated(121)}, "Keep"}}, asIs)
        .endsWith(QStringLiteral("`%1…`\nKeep").arg(symbol.repeated(119))))
        << "quote budget should count a Unicode character once";
}

// Hidden after the quote is cut, or over the whole message, a secret could show
// in part or take the other comments with it.
TEST(ReviewComments, CleansEachPartBeforeCuttingIt) {
    QStringList cleaned;
    const auto clean = [&cleaned](const QString &text) {
        cleaned << text;
        return text.contains(QLatin1String("KEY")) ? QStringLiteral("[hidden]") : text;
    };
    const QString code = QString(110, QLatin1Char('x')) + QStringLiteral("KEY") + QString(20, QLatin1Char('y'));
    const QString message = diffcomments::message(
        {{{"a.txt", 1, false, code}, "One"}, {{"b.txt", 2, false, "two"}, "KEY"}}, clean);
    EXPECT_TRUE(cleaned.contains(code)) << "the line was cut before it was cleaned";
    EXPECT_TRUE(cleaned.contains("a.txt")) << "a file name was not cleaned";
    EXPECT_EQ(message, "My comments on the uncommitted changes:\n\na.txt:1  `[hidden]`\nOne"
                       "\n\nb.txt:2  `two`\n[hidden]");
}

TEST(ReviewComments, RefreshKeepsCommentsAndDraft) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init()) << "could not create review repository";
    QString delivered;
    QPointer<QDialog> dialog = diffviewer::show(nullptr, repo.cwd, QString(), QString(),
        [&delivered](const QList<diffcomments::Comment> &comments) {
            delivered = diffcomments::message(comments, [](const QString &text) { return text; });
            return QString();
        });
    auto *viewer = dialog->findChild<QTextBrowser *>();
    auto *editor = dialog->findChild<QPlainTextEdit *>("reviewCommentEditor");
    auto *list = dialog->findChild<QListWidget *>("reviewCommentsList");
    auto *refresh = dialog->findChild<QPushButton *>("reviewRefreshBtn");
    auto *give = dialog->findChild<QPushButton *>("reviewGiveCommentsBtn");
    ASSERT_TRUE(viewer && editor && list && refresh && give) << "review widgets missing";
    ASSERT_TRUE(ants_test::waitUntil([viewer] { return selectLine(*viewer, "+first"); }))
        << "first new-file line missing";
    ASSERT_TRUE(commentOn(*dialog, "+first", "Saved comment", true)) << "mouse menu did not open editor";
    ASSERT_TRUE(ctrlEnter(editor));
    ASSERT_EQ(list->count(), 1) << "Ctrl+Enter did not add the first comment";
    ASSERT_TRUE(commentOn(*dialog, "+second", "Still writing")) << "keyboard menu did not open editor";
    ASSERT_TRUE(repo.write("replaced\n")) << "could not change the new file";
    refresh->click();
    ASSERT_TRUE(ants_test::waitUntil([viewer] { return selectLine(*viewer, "+replaced"); }))
        << "review did not show refreshed contents";
    ASSERT_EQ(list->count(), 1) << "refresh lost the saved comment";
    EXPECT_EQ(list->item(0)->text(), QStringLiteral("example.cpp:1 — Saved comment"));
    EXPECT_EQ(editor->toPlainText(), "Still writing");
    ASSERT_TRUE(ctrlEnter(editor));
    give->click();
    EXPECT_EQ(delivered,
        "My comments on the uncommitted changes:\n\nexample.cpp:1  `first`\nSaved comment"
        "\n\nexample.cpp:2  `second`\nStill writing");
    EXPECT_FALSE(isOpen(dialog)) << "review still open after delivery";
}

TEST(ReviewComments, GivesOneRedactedDraftWithoutEnter) {
    ChatWindow chat;
    ASSERT_TRUE(chat.init()) << "could not open Review Changes from the Claude pane";
    const QString planted = QStringLiteral("ghp_") + QString(36, QLatin1Char('x'));
    ASSERT_TRUE(commentOn(*chat.review, "+first", planted + QStringLiteral("\nCheck \x1b[201~this\x1b.")))
        << "could not open comment editor on the first line";
    auto *editor = chat.review->findChild<QPlainTextEdit *>("reviewCommentEditor");
    auto *give = chat.review->findChild<QPushButton *>("reviewGiveCommentsBtn");
    ASSERT_TRUE(editor && give) << "editor or Give button missing";
    ASSERT_TRUE(ctrlEnter(editor));
    give->click();
    EXPECT_TRUE(chat.sent.startsWith("\x1b[200~My comments on the uncommitted changes:\n\n"
                                    "example.cpp:1  `first`\n"))
        << "missing draft start, bytes: " << chat.sent.toHex().toStdString();
    EXPECT_TRUE(chat.sent.endsWith("Check [201~this.\x1b[201~"))
        << "missing draft end, bytes: " << chat.sent.toHex().toStdString();
    EXPECT_EQ(chat.sent.count('\x1b'), 2) << "expected one start and one end marker";
    EXPECT_EQ(chat.sent.count("My comments on the uncommitted changes:"), 1);
    EXPECT_FALSE(chat.sent.contains('\r')) << "unexpected Enter in the PTY write";
    EXPECT_FALSE(chat.sent.contains(planted.toUtf8())) << "planted token was pasted";
    EXPECT_FALSE(isOpen(chat.review)) << "review still open after paste";
}

TEST(ReviewComments, KeepsCommentsWhileClaudeAsks) {
    ChatWindow chat;
    ASSERT_TRUE(chat.init()) << "could not open Review Changes from the Claude pane";
    ASSERT_TRUE(commentOn(*chat.review, "+first", "Look here")) << "could not open comment editor";
    auto *editor = chat.review->findChild<QPlainTextEdit *>("reviewCommentEditor");
    auto *give = chat.review->findChild<QPushButton *>("reviewGiveCommentsBtn");
    auto *refusal = chat.review->findChild<QLabel *>("reviewCommentsRefusal");
    auto *list = chat.review->findChild<QListWidget *>("reviewCommentsList");
    ASSERT_TRUE(editor && give && refusal && list) << "review widgets missing";
    ASSERT_TRUE(ctrlEnter(editor));
    chat.tracker->markShellAwaitingInput(chat.pane->shellPid(), true);
    give->click();
    EXPECT_TRUE(chat.sent.isEmpty()) << "pasted " << chat.sent.size() << " bytes during the question";
    ASSERT_TRUE(isOpen(chat.review)) << "review closed during the question";
    EXPECT_TRUE(refusal->isVisible());
    EXPECT_EQ(refusal->text(), "Answer Claude's question first, then try again");
    EXPECT_EQ(list->count(), 1) << "comment lost during the question";
    ASSERT_TRUE(commentOn(*chat.review, "+second", "More"));
    EXPECT_FALSE(refusal->isVisible()) << "an old reason stays on screen";
}

// The review window dies after the main window's own part is gone.
TEST(ReviewComments, AntsClosesWhileTheReviewIsOpen) {
    ChatWindow chat;
    ASSERT_TRUE(chat.init()) << "could not open Review Changes from the Claude pane";
    ASSERT_TRUE(isOpen(chat.review));
    chat.window.reset();
    EXPECT_TRUE(chat.review.isNull());
}

// The viewer's text goes through HTML, which can lose a line's leading space.
TEST(ReviewComments, AnUnchangedLineOfATrackedFileHasItsPlace) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init() && repo.write("one\n    two();\nthree\nfour\n")
                && repo.git({"add", "."}) && repo.git({"commit", "-qm", "x"})
                && repo.write("zero\none\n    two();\nfour\n")) << "could not prepare the repository";
    QPointer<QDialog> dialog = diffviewer::show(nullptr, repo.cwd, QString(), QString(),
                                                [](const QList<diffcomments::Comment> &) { return QString("no"); });
    auto *viewer = dialog->findChild<QTextBrowser *>();
    auto *place = dialog->findChild<QLabel *>("reviewCommentLocation");
    ASSERT_TRUE(viewer && place) << "review widgets missing";
    ASSERT_TRUE(ants_test::waitUntil([viewer] { return selectLine(*viewer, "-three"); })) << "no diff shown";
    // An editor left empty follows the line chosen last.
    const std::pair<const char *, const char *> places[] = {
        {"+zero", "example.cpp:1"}, {"two();", "example.cpp:3"}, {"-three", "example.cpp:3"}, {"four", "example.cpp:4"}};
    for (const auto &[line, expected] : places) {
        ASSERT_TRUE(commentOn(*dialog, line, QString())) << line << " offers no comment";
        EXPECT_EQ(place->text().toStdString(), expected) << line;
    }
    ASSERT_TRUE(commentOn(*dialog, "+zero", "about zero"));
    ASSERT_TRUE(selectLine(*viewer, "-three"));
    commentOn(*dialog, "-three", "about zero");
    EXPECT_EQ(place->text().toStdString(), "example.cpp:1") << "text written about one line moved to another";
    delete dialog;
}

TEST(ReviewComments, KeepsCommentsWhereALineBreakWouldSend) {
    ChatWindow chat;
    ASSERT_TRUE(chat.init(false)) << "could not open Review Changes with bracketed paste off";
    ASSERT_TRUE(commentOn(*chat.review, "+first", "Look here")) << "could not open comment editor";
    auto *editor = chat.review->findChild<QPlainTextEdit *>("reviewCommentEditor");
    auto *give = chat.review->findChild<QPushButton *>("reviewGiveCommentsBtn");
    auto *list = chat.review->findChild<QListWidget *>("reviewCommentsList");
    ASSERT_TRUE(editor && give && list) << "review widgets missing";
    ASSERT_TRUE(ctrlEnter(editor));
    give->click();
    EXPECT_TRUE(chat.sent.isEmpty()) << "pasted " << chat.sent.size() << " bytes";
    ASSERT_TRUE(isOpen(chat.review)) << "review closed";
    EXPECT_EQ(list->count(), 1) << "comment lost";
}

TEST(ReviewComments, HidesASecretInALongQuotedLine) {
    ChatWindow chat;
    const QString planted = QStringLiteral("ghp_") + QString(36, QLatin1Char('x'));
    const QByteArray line = QByteArray(100, 'a') + ' ' + planted.toUtf8();
    ASSERT_TRUE(chat.init(true, line + "\n-----END PRIVATE KEY-----\n"));
    ASSERT_TRUE(commentOn(*chat.review, "+aaa", "Long line"));
    auto *editor = chat.review->findChild<QPlainTextEdit *>("reviewCommentEditor");
    auto *give = chat.review->findChild<QPushButton *>("reviewGiveCommentsBtn");
    ASSERT_TRUE(editor && give) << "editor or Give button missing";
    ASSERT_TRUE(ctrlEnter(editor));
    ASSERT_TRUE(commentOn(*chat.review, "+-----END", "Why a key?"));
    ASSERT_TRUE(ctrlEnter(editor));
    give->click();
    EXPECT_FALSE(chat.sent.contains("ghp_")) << "a part of the planted token was pasted";
    EXPECT_TRUE(chat.sent.contains("Long line")) << "a key marker took the comment before it";
    EXPECT_TRUE(chat.sent.contains("Why a key?"));
}

TEST(ReviewComments, AsksBeforeDiscardingComments) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init()) << "could not create review repository";
    QPointer<QDialog> dialog = diffviewer::show(nullptr, repo.cwd, QString(), QString(),
                                                [](const QList<diffcomments::Comment> &) { return QString("no"); });
    auto *viewer = dialog->findChild<QTextBrowser *>();
    auto *editor = dialog->findChild<QPlainTextEdit *>("reviewCommentEditor");
    ASSERT_TRUE(viewer && editor) << "review widgets missing";
    ASSERT_TRUE(ants_test::waitUntil([viewer] { return selectLine(*viewer, "+second"); })) << "no diff shown";
    ASSERT_TRUE(commentOn(*dialog, "+first", "Keep me"));
    ASSERT_TRUE(ctrlEnter(editor));

    const auto closeAndAnswer = [&dialog](QMessageBox::StandardButton answer) {
        dialog->close();
        auto *box = dialog ? dialog->findChild<QMessageBox *>("reviewDiscardCommentsBox") : nullptr;
        if (!box || !isOpen(dialog)) return false;
        box->button(answer)->click();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        return true;
    };
    ASSERT_TRUE(closeAndAnswer(QMessageBox::Cancel)) << "closed without asking";
    ASSERT_TRUE(isOpen(dialog)) << "Cancel closed the window";
    EXPECT_EQ(dialog->findChild<QListWidget *>("reviewCommentsList")->count(), 1);
    ASSERT_TRUE(closeAndAnswer(QMessageBox::Discard)) << "closed without asking the second time";
    EXPECT_FALSE(isOpen(dialog)) << "Discard left the window open";
}

// A new file has as many lines as it has line breaks, whatever kind they are.
TEST(ReviewComments, ANewFileHasNoLineAfterItsLastLineBreak) {
    ReviewRepo repo;
    ASSERT_TRUE(repo.init() && repo.write("one\r\ntwo\r\n")) << "could not create review repository";
    QPointer<QDialog> dialog = diffviewer::show(nullptr, repo.cwd, QString(), QString(),
                                                [](const QList<diffcomments::Comment> &) { return QString("no"); });
    auto *viewer = dialog->findChild<QTextBrowser *>();
    auto *place = dialog->findChild<QLabel *>("reviewCommentLocation");
    ASSERT_TRUE(viewer && place) << "review widgets missing";
    ASSERT_TRUE(ants_test::waitUntil([viewer] { return selectLine(*viewer, "+two"); })) << "no diff shown";
    EXPECT_TRUE(viewer->toPlainText().contains("@@ -0,0 +1,2 @@")) << viewer->toPlainText().toStdString();
    ASSERT_TRUE(commentOn(*dialog, "+two", QString()));
    EXPECT_EQ(place->text().toStdString(), "example.cpp:2");
    delete dialog;
}
