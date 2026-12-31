// ANTS-5171 — Go Back to Before a Step, and the hook's program behind it.
// Contract: spec.md. Real git, throwaway projects.

#include "config.h"
#include "diffviewer.h"
#include "gitsafety.h"
#include "mainwindow.h"
#include "settingsdialog.h"
#include "turnstore.h"
#include "turnundodialog.h"

#include "../../_support/testfiles.h"
#include "../../_support/window_sandbox.h"
#include "../../support/testspawn.h"

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QTimeZone>
#include <QTreeWidget>

#include <gtest/gtest.h>

#include <fcntl.h>
#include <memory>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

using ants_test::waitUntil;
using ants_test::writeFile;
using SessionDigest::Call;
using turnsnapshot::Change;

QByteArray content(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("(none)");
}

class TurnUndo : public ::testing::Test {
protected:
    void SetUp() override {
        if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty()) GTEST_SKIP() << "no git";
        ASSERT_TRUE(m_box.init());
        m_box.guard.setTestMode(false);
        for (const QString &name : GitSafety::repositoryEnvVars()) m_box.guard.unsetEnv(name.toUtf8());
        m_box.guard.setEnv("GIT_CONFIG_NOSYSTEM", "1");
        m_box.guard.setEnv("GIT_CONFIG_GLOBAL", "/dev/null");
        ASSERT_TRUE(QDir().mkpath(m_root));
        sh("git init -q .; git config user.name n; git config user.email a@b.c;"
           "echo 1 > edited; git add .; git commit -qm one; echo mine > deleted");
    }

    void sh(const QString &script) const {
        QProcess p;
        p.setWorkingDirectory(m_root);
        p.start(QStringLiteral("bash"), {QStringLiteral("-ec"), script});
        ASSERT_TRUE(ants_test::waitForHelper(p));
        ASSERT_EQ(p.exitCode(), 0) << p.readAllStandardError().toStdString();
    }

    void copy(qint64 ms) const {
        ASSERT_EQ(turnsnapshot::take({m_root, QStringLiteral("chat"), ms, 60000}).taken, turnsnapshot::Taken::Yes);
    }

    static QByteArray stamp(qint64 ms) {
        return QDateTime::fromMSecsSinceEpoch(ms, QTimeZone::utc()).toString(Qt::ISODateWithMs).toUtf8();
    }

    // A step of the chat with one shell command, run from `from` to `to`.
    void step(const QByteArray &prompt, qint64 ms, qint64 from, qint64 to) {
        const QByteArray id = "t" + QByteArray::number(ms);
        m_chat += R"({"type":"user","timestamp":")" + stamp(ms) + R"(","message":{"content":")" + prompt + "\"}}\n"
            + R"({"type":"assistant","timestamp":")" + stamp(from)
            + R"(","message":{"content":[{"type":"tool_use","name":"Bash","id":")" + id + "\"}]}}\n"
            + R"({"type":"user","timestamp":")" + stamp(to)
            + R"(","message":{"content":[{"type":"tool_result","tool_use_id":")" + id + "\"}]}}\n";
        ASSERT_TRUE(writeFile(chat(), m_chat));
    }
    QString chat() const { return m_box.tmp.filePath(QStringLiteral("chat.jsonl")); }

    struct Window {
        std::unique_ptr<TurnUndoDialog> dialog;
        template <typename T> T *part(const char *name) const { return dialog->findChild<T *>(QLatin1String(name)); }
        QListWidget *steps() const { return part<QListWidget>("turnUndoSteps"); }
        QTreeWidget *files() const { return part<QTreeWidget>("turnUndoFiles"); }
        QPushButton *go() const { return part<QPushButton>("turnUndoGo"); }
        QPushButton *putBack() const { return part<QPushButton>("turnUndoPutBack"); }
        QString text(const char *name) const { return part<QLabel>(name)->text(); }
        // "[x] file: what" per row, sorted.
        QStringList rows() const {
            QStringList out;
            for (int i = 0; i < files()->topLevelItemCount(); ++i) {
                const QTreeWidgetItem *item = files()->topLevelItem(i);
                const QVariant box = item->data(0, Qt::CheckStateRole);
                out << (!box.isValid() ? "    " : box.toInt() == Qt::Checked ? "[x] " : "[ ] ") + item->text(0)
                           + ": " + item->text(1);
            }
            out.sort();
            return out;
        }
        bool ready() const {
            return waitUntil([this] { return steps()->isEnabled() && text("turnUndoFilesNote") != "Comparing the files…"; });
        }
        QStringList lines() const {
            QStringList out;
            for (int i = 0; i < steps()->count(); ++i) out << steps()->item(i)->text().section("  ", 1);
            return out;
        }
        // Presses Go Back or Put It Back, checks the question, and presses `button` in it.
        void answer(const QString &question, const QString &button, QPushButton *first = nullptr) const {
            (first ? first : go())->click();
            ASSERT_TRUE(waitUntil([this] { return dialog->findChild<QMessageBox *>(); }));
            auto *box = dialog->findChild<QMessageBox *>();
            ASSERT_NE(box, nullptr);
            EXPECT_EQ(box->text(), question);
            for (QAbstractButton *b : box->buttons())
                if (b->text().remove('&') == button) return b->click();
            FAIL() << "no button " << button.toStdString();
        }
    };
    Window open(const QString &transcript) const {
        Window w{std::make_unique<TurnUndoDialog>(m_root, transcript, QString(), nullptr)};
        w.dialog->setAttribute(Qt::WA_DeleteOnClose, false);
        w.dialog->show();
        EXPECT_TRUE(w.ready());
        return w;
    }

    Window open() const { return open(chat()); }

    ants_test::WindowSandbox m_box;
    QString m_root = m_box.tmp.filePath(QStringLiteral("project"));
    QByteArray m_chat;
};

TEST_F(TurnUndo, AStepGoesBackAndCanBePutBackLater) {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    step("Before copies were kept", now - 100000, now - 99000, now - 98000);
    copy(now);
    sh("echo 2 > edited; rm deleted; echo new > made");
    step("Tidy up", now, now, now + 20000);

    Window w = open();
    ASSERT_EQ(w.steps()->count(), 2);
    EXPECT_TRUE(w.steps()->item(0)->text().endsWith("Tidy up"));
    EXPECT_EQ(w.steps()->currentRow(), 0);
    EXPECT_TRUE(w.steps()->item(1)->text().endsWith("Before copies were kept\nNo copy was kept before this step"));
    EXPECT_FALSE(w.steps()->item(1)->flags().testFlag(Qt::ItemIsSelectable));
    EXPECT_EQ(w.rows(), QStringList({"[x] deleted: comes back", "[x] edited: changes back", "[x] made: is removed"}));
    EXPECT_TRUE(w.putBack()->isHidden());

    const QString question = "Put back 2 files and remove 1 file made since? A copy of how they are now is kept for 7 days.";
    w.answer(question, "Cancel");
    EXPECT_EQ(content(m_root + "/edited"), "2\n");
    ASSERT_TRUE(waitUntil([&] { return !w.dialog->findChild<QMessageBox *>(); }));
    w.answer(question, "Go Back");
    w.dialog->reject();
    EXPECT_TRUE(w.dialog->isVisible()) << "it stays open while files are written";
    ASSERT_TRUE(waitUntil([&] { return w.text("turnUndoNotice") == "Put back 2 files and removed 1 file."; }))
        << w.text("turnUndoNotice").toStdString();
    ASSERT_TRUE(w.ready());
    EXPECT_EQ(content(m_root + "/edited"), "1\n");
    EXPECT_EQ(content(m_root + "/deleted"), "mine\n");
    EXPECT_FALSE(QFileInfo::exists(m_root + "/made"));
    EXPECT_EQ(w.rows(), QStringList());
    EXPECT_FALSE(w.go()->isEnabled());
    EXPECT_FALSE(w.putBack()->isHidden());

    // In a window opened later.
    w = open();
    EXPECT_TRUE(w.text("turnUndoNotice").startsWith("Files went back at "));
    EXPECT_EQ(w.lines(), QStringList({"Before files went back", "Tidy up",
                                      "Before copies were kept\nNo copy was kept before this step"}));
    w.answer(question, "Go Back", w.putBack());
    ASSERT_TRUE(waitUntil([&] { return w.text("turnUndoNotice") == "Put back 2 files and removed 1 file."; }));
    ASSERT_TRUE(w.ready());
    EXPECT_EQ(content(m_root + "/edited"), "2\n");
    EXPECT_FALSE(QFileInfo::exists(m_root + "/deleted"));
    EXPECT_EQ(content(m_root + "/made"), "new\n");
    EXPECT_TRUE(w.putBack()->isHidden()) << "it would only undo that";
    w = open();
    EXPECT_TRUE(w.putBack()->isHidden());
    EXPECT_EQ(w.lines().size(), 4) << "but the list has it";

    // Work done after going back is not written over unasked.
    w.answer(question, "Go Back");
    ASSERT_TRUE(waitUntil([&] { return !w.putBack()->isHidden(); }));
    ASSERT_TRUE(w.ready());
    sh("echo 5 > edited");
    w.putBack()->click();
    ASSERT_TRUE(waitUntil([&] { return w.dialog->findChild<QMessageBox *>(); }));
    EXPECT_EQ(w.rows(), QStringList({"[ ] edited: changes back (changed since then)", "[x] deleted: is removed",
                                     "[x] made: comes back"}));
}

TEST_F(TurnUndo, TheChatIsFoundWithoutItsTab) {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    copy(now);
    sh("echo 2 > edited");
    step("Tidy up", now, now, now + 20000);
    const QString projects = m_box.tmp.filePath("claude/projects/any");
    ASSERT_TRUE(QDir().mkpath(projects));
    ASSERT_TRUE(QFile::rename(chat(), projects + "/chat.jsonl"));
    m_box.guard.setEnv("CLAUDE_CONFIG_DIR", m_box.tmp.filePath("claude").toUtf8());

    // Claude ended.
    Window w = open(QString());
    EXPECT_EQ(w.lines(), QStringList{"Tidy up"});
    EXPECT_EQ(w.rows(), QStringList{"[x] edited: changes back"});
    auto *chats = w.part<QComboBox>("turnUndoChat");
    EXPECT_TRUE(chats->isHidden()) << "there is one";

    // The tab has a newer chat.
    m_chat.clear();
    step("Something else", now + 30000, now + 30000, now + 31000);
    const QString newer = m_box.tmp.filePath("newer.jsonl");
    ASSERT_TRUE(QFile::rename(chat(), newer));
    w = open(newer);
    chats = w.part<QComboBox>("turnUndoChat");
    EXPECT_EQ(w.lines(), QStringList{"Something else\nNo copy was kept before this step"});
    EXPECT_TRUE(w.text("turnUndoAbout").contains("No copy was kept in this chat yet."));
    ASSERT_FALSE(chats->isHidden());
    ASSERT_EQ(chats->count(), 2);
    chats->setCurrentIndex(1);
    emit chats->activated(1);
    ASSERT_TRUE(w.ready());
    EXPECT_EQ(w.lines(), QStringList{"Tidy up"});
    EXPECT_TRUE(w.go()->isEnabled());
}

TEST_F(TurnUndo, SaysWhyThereIsNothing) {
    step("Hello", 1000, 1000, 2000);
    Config().setClaudeTurnSnapshots(false);
    EXPECT_TRUE(open().text("turnUndoAbout").contains("Keeping copies is turned off"));
    ASSERT_TRUE(QDir(m_root + "/.git").removeRecursively());
    EXPECT_TRUE(open().text("turnUndoAbout").contains("not in a Git project"));
    EXPECT_TRUE(open().text("turnUndoAbout").contains(m_root));
}

TEST_F(TurnUndo, WhatTheChatDidNotChangeStartsUnticked) {
    sh("truncate -s 21M big");
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    copy(now);
    sh("echo 2 > edited; rm deleted big; echo new > made; git commit -qam two");
    // The step's command ran at another time than these changes.
    step("Other work", now, now + 60000, now + 61000);
    const Window w = open();
    EXPECT_EQ(w.rows(), QStringList({"    big: cannot come back: too big to keep a copy",
                                     "[ ] edited: changes back (not changed by this chat)",
                                     "[ ] made: is removed (not changed by this chat)",
                                     "[x] deleted: comes back"}));
    EXPECT_EQ(w.text("turnUndoFilesNote"), "Commits stay as they are now. The files that go back will show as changes.");
    w.files()->findItems("deleted", Qt::MatchExactly).first()->setCheckState(0, Qt::Unchecked);
    EXPECT_FALSE(w.go()->isEnabled());
}

TEST_F(TurnUndo, AFileNoCopyCoversSaysWhy) {
    sh("head -c 100 /dev/zero > big");
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    copy(now - 5000);
    sh("truncate -s 21M big; echo .cache > .gitignore; touch .cache; mkdir -m 0 shut");
    sh("cp big neverCopied; cp big stillThere");
    copy(now);
    sh("rm big neverCopied .cache; echo x >> stillThere; chmod 700 shut");
    step("Drop the big ones", now, now, now + 20000);
    const Window w = open();
    EXPECT_EQ(w.rows(), QStringList({"    big: cannot come back: too big to keep a copy",
                                     "    neverCopied: cannot come back: too big to keep a copy"}));
    EXPECT_FALSE(w.go()->isEnabled());
}

TEST_F(TurnUndo, TicksFollowTheTimesAndTheEdits) {
    sh("echo x > written; echo x > moved0; touch -d 2001-01-01 written moved0; mv moved0 moved; echo x > direct; ln -s nowhere link");
    const auto row = [](const char *path, Change change, const char *why = "") {
        return turnsnapshot::Row{path, change, why};
    };
    turnsnapshot::Plan plan;
    plan.root = QFileInfo(m_root).canonicalFilePath();
    plan.rows = {row("moved", Change::IsRemoved), row("direct", Change::ChangesBack), row("link", Change::IsRemoved),
                 row("gone", Change::ComesBack), row("goneButSkipped", Change::ComesBack, "size")};
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const auto with = [&](const QList<Call> &calls) { return TurnUndoDialog::ticked(plan, {{"p", 5, calls}}); };
    EXPECT_EQ(with({}), QSet<QString>{"gone"});
    EXPECT_EQ(with({{Call::Command, {}, now - 10000, now + 1000}}), (QSet<QString>{"gone", "moved", "direct", "link"}))
        << "mv keeps the write time, and a link counts as itself";
    EXPECT_EQ(with({{Call::Edit, plan.root + "/direct", 1, 2}}), (QSet<QString>{"gone", "direct"}));

    // A folder that is moved gives its files no new time.
    sh("mkdir old; echo x > old/in; sleep 2.1; mv old new; echo x > new/later");
    struct stat moved, in;
    ASSERT_EQ(::stat(QFile::encodeName(plan.root + "/new").constData(), &moved), 0);
    ASSERT_EQ(::stat(QFile::encodeName(plan.root + "/new/in").constData(), &in), 0);
    plan.rows = {row("new/in", Change::IsRemoved)};
    plan.from.ms = 1000 * (qint64(in.st_ctim.tv_sec) + 1);
    const qint64 at = 1000 * qint64(moved.st_ctim.tv_sec);
    EXPECT_EQ(with({{Call::Command, {}, at, at + 1000}}), QSet<QString>{"new/in"});
    plan.from.ms = 0;
    EXPECT_EQ(with({{Call::Command, {}, at, at + 1000}}), QSet<QString>()) << "made after the copy, by someone else";
}

TEST_F(TurnUndo, OpensFromTheMenuAndFromReviewChanges) {
    int asked = 0;
    const std::unique_ptr<QDialog> review(
        diffviewer::show(nullptr, m_root, {}, {}, {}, {}, nullptr, [&asked] { ++asked; }));
    review->setAttribute(Qt::WA_DeleteOnClose, false);
    auto *button = review->findChild<QPushButton *>("reviewGoBack");
    ASSERT_NE(button, nullptr);
    button->click();
    EXPECT_EQ(asked, 1);

    Config().setConfirmCloseWithProcesses(false);
    MainWindow window;
    QAction *action = nullptr;
    for (QAction *a : window.findChildren<QAction *>())
        if (a->text() == "Go Back to Before a Step…") action = a;
    ASSERT_NE(action, nullptr);
    ASSERT_TRUE(waitUntil([&] {
        action->trigger();
        return window.findChild<TurnUndoDialog *>() != nullptr;
    }));
}

TEST_F(TurnUndo, TheHooksProgramKeepsQuiet) {
    const auto run = [this](const QByteArray &more = {}) {
        QProcess p;
        p.start(QStringLiteral(ANTS_MCPD_BIN), {QStringLiteral("--snapshot-turn")});
        p.write(R"({"session_id":"chat","cwd":")" + m_root.toUtf8() + '"' + more + '}');
        p.closeWriteChannel();
        EXPECT_TRUE(ants_test::waitForHelper(p));
        EXPECT_EQ(p.exitCode(), 0);
        EXPECT_EQ(p.readAllStandardOutput(), "");
        return turnsnapshot::kept(m_root, 0).steps.size();
    };
    EXPECT_EQ(run(), 1);
    EXPECT_EQ(run(R"(,"agent_id":"a")"), 1) << "a helper's prompt";

    // The switch, as Settings writes it.
    Config config;
    SettingsDialog settings(&config);
    auto *box = settings.findChild<QCheckBox *>("claudeTurnSnapshots");
    ASSERT_NE(box, nullptr);
    EXPECT_TRUE(box->isChecked());
    box->setChecked(false);
    settings.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Apply)->click();
    EXPECT_EQ(run(), 1) << "switched off";
    Config().setClaudeTurnSnapshots(true);
    EXPECT_EQ(run(), 2);

    const QString store = turnsnapshot::storeFolder(QFileInfo(m_root).canonicalFilePath());
    const int fd = ::open(QFile::encodeName(store + "/lock").constData(), O_RDWR | O_CLOEXEC);
    ASSERT_GE(fd, 0);
    ASSERT_EQ(::flock(fd, LOCK_EX), 0);
    QElapsedTimer spent;
    spent.start();
    QProcess p;
    p.start(QStringLiteral(ANTS_MCPD_BIN), {QStringLiteral("--snapshot-turn")});
    p.write(R"({"session_id":"chat","cwd":")" + m_root.toUtf8() + "\"}");
    p.closeWriteChannel();
    EXPECT_TRUE(ants_test::waitForHelper(p));
    ::close(fd);
    EXPECT_EQ(p.exitCode(), 0);
    EXPECT_EQ(p.readAllStandardOutput(), "");
    EXPECT_GE(spent.elapsed(), 3500) << "it waited for the lock";

    m_box.guard.setEnv("XDG_DATA_HOME", "/proc/nowhere");
    EXPECT_EQ(run(), 0) << "no room for a store";
    m_box.guard.setEnv("XDG_DATA_HOME", m_box.tmp.filePath("data").toUtf8());
    ASSERT_TRUE(writeFile(m_root + "/.git/HEAD", "nonsense"));
    EXPECT_EQ(run(), 0) << "a broken repository";
}

}  // namespace
