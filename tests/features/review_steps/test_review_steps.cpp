#include "changesteps.h"
#include "claudetranscriptwalker.h"
#include "claudetranscriptwatch.h"
#include "config.h"
#include "diffviewer.h"
#include "gitsafety.h"

#include "../../_support/testfiles.h"
#include "../../_support/window_sandbox.h"

#include <gtest/gtest.h>

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QDialog>
#include <QMenu>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTextBrowser>
#include <QTimer>

#include <memory>

namespace {

using namespace changesteps;
using SessionDigest::Call;
using SessionDigest::Step;
using ants_test::writeFile;

TEST(ReviewSteps, NewestSuccessfulStep) {
    const Call edit{Call::Edit, "/repo/a"};
    const QList<Step> steps{
        {"first", 10, {edit, edit, {Call::Edit, "/repo/b"}}},
        {"again", 20, {edit}},
        {"last", 30, {edit, {Call::Edit, "/repo/c", 0, 0, true}, {Call::Edit, "/repo-other/d"}}}};
    const auto groups = group("/repo", steps, {{"a", "/repo/a"}, {"b", "/repo/b"},
        {"c", "/repo/c"}, {"loose", "/repo/loose"}, {"link", "/repo-other/d"}});
    ASSERT_EQ(groups.size(), 3);
    EXPECT_EQ(groups[0].prompt, "last");
    EXPECT_EQ(groups[0].startedMs, 30);
    ASSERT_EQ(groups[0].files.size(), 1);
    EXPECT_EQ(groups[0].files[0].path, "a");
    EXPECT_EQ(groups[0].files[0].earlier, 2);
    EXPECT_EQ(groups[1].prompt, "first");
    ASSERT_EQ(groups[1].files.size(), 1);
    EXPECT_EQ(groups[1].files[0].path, "b");
    EXPECT_TRUE(groups[2].prompt.isEmpty());
    ASSERT_EQ(groups[2].files.size(), 3);
    EXPECT_EQ(groups[2].files[0].path, "c");
    EXPECT_EQ(groups[2].files[1].path, "loose");
    EXPECT_EQ(groups[2].files[2].path, "link");
}

TEST(ReviewSteps, TimedCallsAndLaterEdit) {
    const QList<Step> steps{
        {"run", 10, {{Call::Edit, "/repo/c"}, {Call::Command, {}, 2000, 3000}}},
        {"delegate", 20, {{Call::Helper, {}, 6000, 7000}}},
        {"edit", 30, {{Call::Edit, "/repo/c", 9000}}}};
    const auto groups = group("/repo", steps, {{"a", "/repo/a", 1000}, {"b", "/repo/b", 8000},
        {"c", "/repo/c", 3000}, {"early", "/repo/early", 999}, {"late", "/repo/late", 8001}});
    ASSERT_EQ(groups.size(), 4);
    ASSERT_EQ(groups[0].files.size(), 1);
    EXPECT_EQ(groups[0].files[0].path, "c");
    EXPECT_EQ(groups[0].files[0].kind, Call::Edit);
    EXPECT_EQ(groups[0].files[0].earlier, 1);
    ASSERT_EQ(groups[1].files.size(), 1);
    EXPECT_EQ(groups[1].files[0].path, "b");
    EXPECT_EQ(groups[1].files[0].kind, Call::Helper);
    ASSERT_EQ(groups[2].files.size(), 1);
    EXPECT_EQ(groups[2].files[0].path, "a");
    EXPECT_EQ(groups[2].files[0].kind, Call::Command);
    ASSERT_EQ(groups[3].files.size(), 2);
    EXPECT_EQ(groups[3].files[0].path, "early");
    EXPECT_EQ(groups[3].files[1].path, "late");
}

const QByteArray transcript = R"({"type":"user","timestamp":"2026-01-02T12:00:00Z","message":{"content":"Fix <b>this</b>\nnow"}}
{"type":"user","message":{"content":"<task-notification>ignore"}}
{"type":"user","isMeta":true,"message":{"content":"ignore"}}
{"type":"assistant","message":{"content":[{"type":"tool_use","name":"Write","id":"w","input":{"file_path":"z"}}]}}
{"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"w"}]}}
)";

TEST(ReviewSteps, BoundedChat) {
    QTemporaryDir dir;
    const auto path = dir.filePath("chat");
    const auto root = dir.filePath("repo");
    ASSERT_TRUE(writeFile(root + "/sub/z", "x") && QFile::link(root + "/sub", root + "/alias"));
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly) && file.resize(ClaudeTranscript::kMaxWalkBytes)
                && file.seek(file.size()));
    const auto prompt = QByteArray("Fix <b>this</b>\\nnow ghp_") + QByteArray(40, 'X') + ' ' + QByteArray(100, 'p');
    auto data = transcript;
    data.replace("Fix <b>this</b>\\nnow", prompt);
    data.replace("\"name\":\"Write\"", "\"name\":\"NotebookEdit\"").replace("file_path", "notebook_path");
    data.prepend("\n{\"type\":\"system\",\"cwd\":\"" + root.toUtf8() + "/alias\"}\n");
    data += R"({"type":"assistant","timestamp":"2026-01-02T12:00:02Z","message":{"content":[{"type":"tool_use","name":"Bash","id":"b"},{"type":"tool_use","name":"Task","id":"t"},{"type":"tool_use","name":"MultiEdit","id":"m","input":{"file_path":"z"}}]}}
{"type":"user","timestamp":"2026-01-02T12:00:03Z","message":{"content":[{"type":"tool_result","tool_use_id":"m","is_error":true},{"type":"tool_result","tool_use_id":"t"},{"type":"tool_result","tool_use_id":"b"}]}}
{"type":"assistant","message":{"content":[{"type":"tool_use","name":"Edit","id":"refused","input":{"file_path":"z"}}]}}
{"type":"user","permissionDecision":{"decision":"reject"},"message":{"content":[{"type":"tool_result","tool_use_id":"refused"}]}}
{"type":"assistant","message":{"content":[{"type":"tool_use","name":"Edit","id":"unfinished","input":{"file_path":"z"}}]}}
)";
    ASSERT_EQ(file.write(data), data.size());
    file.close();
    const auto chat = SessionDigest::readSteps(path, root);
    EXPECT_TRUE(chat.cut);
    ASSERT_EQ(chat.steps.size(), 1);
    const auto &step = chat.steps.first();
    EXPECT_TRUE(step.prompt.startsWith("Fix <b>this</b> now"));
    EXPECT_TRUE(step.prompt.contains("REDACTED"));
    EXPECT_FALSE(step.prompt.contains("XXXX"));
    EXPECT_LE(step.prompt.size(), 80);
    ASSERT_EQ(step.calls.size(), 4);
    EXPECT_EQ(step.calls[0].path, QFileInfo(root + "/sub/z").canonicalFilePath());
    EXPECT_EQ(step.calls[1].kind, Call::Command);
    EXPECT_EQ(step.calls[1].startedMs, step.startedMs + 2000);
    EXPECT_EQ(step.calls[1].endedMs, step.startedMs + 3000);
    EXPECT_EQ(step.calls[2].kind, Call::Helper);
    EXPECT_TRUE(step.calls[3].failed);
}

TEST(ReviewSteps, DirectEditWinsInEitherOrder) {
    const Call edit{Call::Edit, "/repo/z"};
    for (auto kind : {Call::Command, Call::Helper}) {
        const Call timed{kind, {}, 1000, 2000};
        for (const auto &calls : {QList<Call>{edit, timed}, QList<Call>{timed, edit}}) {
            const auto groups = group("/repo", {{"change", 1, calls}}, {{"z", "/repo/z", 1500}});
            ASSERT_EQ(groups.size(), 1);
            EXPECT_EQ(groups.first().prompt, "change");
            ASSERT_EQ(groups.first().files.size(), 1);
            EXPECT_EQ(groups.first().files.first().kind, Call::Edit);
            EXPECT_EQ(groups.first().files.first().earlier, 0);
        }
    }
}

void checkNewStep(const QByteArray &message, const QString &title) {
    QTemporaryDir dir;
    const auto path = dir.filePath("chat");
    ASSERT_TRUE(writeFile(dir.filePath("z"), "x"));
    const auto edit = transcript.mid(transcript.indexOf("{\"type\":\"assistant\""));
    ASSERT_TRUE(writeFile(path, transcript + message + '\n' + edit));
    const auto chat = SessionDigest::readSteps(path, dir.path());
    ASSERT_EQ(chat.steps.size(), 2);
    EXPECT_EQ(chat.steps.last().prompt, title);
    ASSERT_EQ(chat.steps.last().calls.size(), 1);
    EXPECT_EQ(chat.steps.last().calls.first().path, QFileInfo(dir.filePath("z")).canonicalFilePath());
}

TEST(ReviewSteps, SlashStep) {
    checkNewStep(R"({"type":"user","message":{"content":"<command-name>/audit</command-name>\n<command-args>src\ntests</command-args>"}})",
                 "/audit src tests");
    checkNewStep(R"({"type":"user","message":{"content":"<command-message>audit</command-message>\n<command-name>/audit</command-name>"}})",
                 "/audit");
}

TEST(ReviewSteps, ImageStep) {
    checkNewStep(R"({"type":"user","message":{"content":[{"type":"image"}]}})", "Image");
}

TEST(ReviewSteps, QueuedStep) {
    checkNewStep(R"({"type":"attachment","attachment":{"type":"queued_command","prompt":"Also fix this"}})",
                 "Also fix this");
    checkNewStep(R"({"type":"attachment","attachment":{"type":"queued_command","prompt":"Explain <task-notification>"}})",
                 "Explain <task-notification>");
}

TEST(ReviewSteps, ApplyEdits) {
    QTemporaryDir dir;
    const auto path = dir.filePath("chat");
    ASSERT_TRUE(writeFile(dir.filePath("a"), "x") && writeFile(dir.filePath("b"), "y"));
    ASSERT_TRUE(writeFile(path, R"({"type":"user","message":{"content":"Update both"}}
{"type":"assistant","message":{"content":[{"type":"tool_use","name":"mcp__ants__apply_edits","id":"w","input":{"path":"a","edits":[{},{"path":"b"}]}}]}}
{"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"w"}]}}
{"type":"assistant","message":{"content":[{"type":"tool_use","name":"mcp__ants__apply_edits","id":"d","input":{"dry_run":true,"edits":[{"path":"a"}]}}]}}
{"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"d"}]}}
)"));
    const auto chat = SessionDigest::readSteps(path, dir.path());
    ASSERT_EQ(chat.steps.size(), 1);
    const auto &calls = chat.steps.first().calls;
    ASSERT_EQ(calls.size(), 2);
    EXPECT_EQ(calls[0].path, QFileInfo(dir.filePath("a")).canonicalFilePath());
    EXPECT_EQ(calls[1].path, QFileInfo(dir.filePath("b")).canonicalFilePath());
    EXPECT_EQ(SessionDigest::read(path, dir.path()).fileCount, 2);
}

TEST(ReviewSteps, ShellAndMcpCommands) {
    QTemporaryDir dir;
    const auto path = dir.filePath("chat");
    ASSERT_TRUE(writeFile(path, R"({"type":"user","message":{"content":"Run tools"}}
{"type":"assistant","timestamp":"2026-01-02T12:00:01Z","message":{"content":[{"type":"tool_use","name":"Shell","id":"s"},{"type":"tool_use","name":"mcp__other__run","id":"m"}]}}
{"type":"user","timestamp":"2026-01-02T12:00:04Z","message":{"content":[{"type":"tool_result","tool_use_id":"s"},{"type":"tool_result","tool_use_id":"m"}]}}
)"));
    const auto chat = SessionDigest::readSteps(path, dir.path());
    ASSERT_EQ(chat.steps.size(), 1);
    ASSERT_EQ(chat.steps.first().calls.size(), 2);
    for (const auto &call : chat.steps.first().calls) {
        EXPECT_EQ(call.kind, Call::Command);
        EXPECT_EQ(call.endedMs - call.startedMs, 3000);
    }
}

TEST(ReviewSteps, BackgroundEnds) {
    QTemporaryDir dir;
    const auto path = dir.filePath("chat");
    ASSERT_TRUE(writeFile(path, R"({"type":"user","message":{"content":"Delegate"}}
{"type":"assistant","timestamp":"2026-01-02T12:00:00Z","message":{"content":[{"type":"tool_use","name":"Agent","id":"a"},{"type":"tool_use","name":"Skill","id":"s"},{"type":"tool_use","name":"Bash","id":"b"},{"type":"tool_use","name":"Task","id":"t"}]}}
{"type":"user","timestamp":"2026-01-02T12:00:01Z","toolUseResult":{"status":"async_launched","agentId":"agent"},"message":{"content":[{"type":"tool_result","tool_use_id":"a"}]}}
{"type":"user","timestamp":"2026-01-02T12:00:02Z","toolUseResult":{"status":"forked","background":true,"agentId":"skill"},"message":{"content":[{"type":"tool_result","tool_use_id":"s"}]}}
{"type":"user","timestamp":"2026-01-02T12:00:03Z","toolUseResult":{"backgroundTaskId":"shell"},"message":{"content":[{"type":"tool_result","tool_use_id":"b"}]}}
{"type":"user","timestamp":"2026-01-02T12:00:04Z","toolUseResult":{"status":"async_launched","agentId":"running"},"message":{"content":[{"type":"tool_result","tool_use_id":"t"}]}}
{"type":"user","timestamp":"2026-01-02T12:00:05Z","isMeta":true,"message":{"content":[{"type":"text","text":"<task-notification><task-id>agent</task-id><status>completed</status></task-notification>"}]}}
{"type":"queue-operation","operation":"enqueue","timestamp":"2026-01-02T12:00:06Z","content":"<task-notification><tool-use-id>s</tool-use-id><status>completed</status></task-notification>"}
{"type":"attachment","timestamp":"2026-01-02T12:00:07Z","attachment":{"type":"queued_command","prompt":"<task-notification><task-id>shell</task-id><status>completed</status></task-notification>"}}
{"type":"system","timestamp":"2026-01-02T12:00:09Z"}
)"));
    const auto chat = SessionDigest::readSteps(path, dir.path());
    ASSERT_EQ(chat.steps.size(), 1);
    const auto &calls = chat.steps.first().calls;
    ASSERT_EQ(calls.size(), 4);
    EXPECT_EQ(calls[1].kind, Call::Helper);
    EXPECT_EQ(calls[0].endedMs - calls[0].startedMs, 5000);
    EXPECT_EQ(calls[1].endedMs - calls[1].startedMs, 6000);
    EXPECT_EQ(calls[2].endedMs - calls[2].startedMs, 7000);
    EXPECT_EQ(calls[3].endedMs - calls[3].startedMs, 9000);
}

struct Repo {
    ants_test::WindowSandbox box;
    QString root = box.tmp.filePath("repo");
    QString chat = box.tmp.filePath("chat");

    bool git(const QStringList &args) const {
        QProcess process;
        process.setWorkingDirectory(root);
        process.start("git", QStringList{"-c", "user.name=t", "-c", "user.email=t@example.com"} + args);
        return process.waitForFinished(10000) && process.exitStatus() == QProcess::NormalExit
            && process.exitCode() == 0;
    }

    bool init() {
        if (!box.init()) return false;
        box.guard.setTestMode(false);
        for (const auto &name : GitSafety::repositoryEnvVars()) box.guard.unsetEnv(name.toUtf8());
        box.guard.setEnv("GIT_CONFIG_NOSYSTEM", "1");
        box.guard.setEnv("GIT_CONFIG_GLOBAL", "/dev/null");
        return writeFile(chat, transcript) && writeFile(root + "/z", "old\n") && git({"init", "-q"});
    }
};

struct StepWindow {
    Config config;
    int rounds = 0;
    std::unique_ptr<QDialog> dialog;
    QTextBrowser *viewer;
    QTimer *delay;
    QPushButton *refresh;

    explicit StepWindow(Repo &repo) {
        config.setReviewByStep(true);
        dialog.reset(diffviewer::show(nullptr, repo.root, {}, {}, {}, [this, &repo] {
            ++rounds;
            return repo.chat;
        }, &config));
        viewer = dialog->findChild<QTextBrowser *>();
        delay = dialog->findChild<QTimer *>("reviewChatDelay");
        refresh = dialog->findChild<QPushButton *>("reviewRefreshBtn");
    }

    bool shows(const QString &text) const {
        return viewer && ants_test::waitUntil([&] { return viewer->toPlainText().contains(text); });
    }
};

void checkCommandWindow(bool background) {
    Repo repo;
    ASSERT_TRUE(repo.init());
    const auto modified = QFileInfo(repo.root + "/z").lastModified();
    ASSERT_TRUE(modified.isValid());
    const auto stamp = [&](int seconds) { return modified.addSecs(seconds).toString(Qt::ISODateWithMs); };
    QString chat = QString(R"({"type":"user","message":{"content":"Run generator"}}
{"type":"assistant","timestamp":"%1","message":{"content":[{"type":"tool_use","name":"Bash","id":"b"}]}}
{"type":"user","timestamp":"%2","toolUseResult":{%3},"message":{"content":[{"type":"tool_result","tool_use_id":"b"}]}}
{"type":"user","message":{"content":"Another prompt"}}
)").arg(stamp(-5), stamp(background ? -4 : 4), background ? "\"backgroundTaskId\":\"job\"" : "");
    if (background)
        chat += QString(R"({"type":"user","timestamp":"%1","message":{"content":"<task-notification><task-id>job</task-id><status>completed</status></task-notification>"}}
)").arg(stamp(4));
    ASSERT_TRUE(writeFile(repo.chat, chat));
    StepWindow window(repo);
    ASSERT_TRUE(window.shows("+old"));
    const auto text = window.viewer->toPlainText();
    const auto heading = text.indexOf("Run generator");
    ASSERT_GE(heading, 0);
    EXPECT_LT(heading, text.indexOf("NF z"));
    EXPECT_LT(text.indexOf("NF z"), text.indexOf("by a command"));
    EXPECT_FALSE(text.contains("No matching step"));
}

// ANTS-8152
TEST(ReviewSteps, AMovedFileAndALinkCountForTheirStep) {
    Repo repo;
    ASSERT_TRUE(repo.init());
    ASSERT_TRUE(writeFile(repo.root + "/before", "x"));
    {
        QFile f(repo.root + "/before");
        ASSERT_TRUE(f.open(QIODevice::ReadWrite));
        ASSERT_TRUE(f.setFileTime(QDateTime::fromSecsSinceEpoch(1000), QFileDevice::FileModificationTime));
    }
    const QString root = QFileInfo(repo.root).canonicalFilePath();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    ASSERT_TRUE(QFile::rename(root + "/before", root + "/moved"));
    ASSERT_TRUE(QFile::link("nowhere", root + "/link"));
    EXPECT_TRUE(onDisk(root, "before").canonical.isEmpty());
    const auto groups = group(root, {{"p", 5, {{Call::Command, {}, now, now + 5000}}}},
                              {onDisk(root, "moved"), onDisk(root, "link"), onDisk(root, "before")});
    ASSERT_EQ(groups.size(), 2);
    ASSERT_EQ(groups[0].files.size(), 2);
    EXPECT_EQ(groups[0].files[0].path, "moved");
    EXPECT_EQ(groups[0].files[1].path, "link");
    EXPECT_EQ(groups[1].files[0].path, "before");
}

TEST(ReviewSteps, BashWindow) {
    checkCommandWindow(false);
}

TEST(ReviewSteps, BackgroundBashWindow) {
    checkCommandWindow(true);
}

bool appendPrompt(const QString &path, const QByteArray &title) {
    auto data = transcript;
    data.replace("Fix <b>this</b>\\nnow", title);
    QFile file(path);
    return file.open(QIODevice::Append) && file.write(data) == data.size();
}

TEST(ReviewSteps, AppendDuringRound) {
    Repo repo;
    ASSERT_TRUE(repo.init());
    StepWindow window(repo);
    ASSERT_TRUE(appendPrompt(repo.chat, "In flight"));
    // Deliver the change and its timeout before the first probe can finish.
    auto &watch = ClaudeTranscriptWatch::instance();
    watch.changed(repo.chat);
    ASSERT_TRUE(window.delay && window.delay->isActive());
    const QSignalBlocker block(&watch);
    window.delay->stop();
    ASSERT_TRUE(QMetaObject::invokeMethod(window.delay, "timeout"));
    EXPECT_EQ(window.rounds, 1);
    ASSERT_TRUE(ants_test::waitUntil([&] { return window.rounds == 2; }));
    EXPECT_TRUE(window.shows("In flight"));
}

TEST(ReviewSteps, ChatBurst) {
    Repo repo;
    ASSERT_TRUE(repo.init());
    StepWindow window(repo);
    ASSERT_TRUE(window.shows("+old"));
    auto &watch = ClaudeTranscriptWatch::instance();
    const int before = window.rounds;
    for (const auto &title : {"First", "Second", "Third"}) {
        ASSERT_TRUE(appendPrompt(repo.chat, title));
        watch.changed(repo.chat);
    }
    const QSignalBlocker block(&watch);
    EXPECT_EQ(window.rounds, before);
    ASSERT_TRUE(window.delay && window.delay->isActive());
    EXPECT_TRUE(window.delay->isSingleShot());
    EXPECT_EQ(window.delay->interval(), 2000);
    ASSERT_TRUE(window.shows("Third"));
    EXPECT_EQ(window.rounds, before + 1);
    EXPECT_FALSE(window.delay->isActive());
}

TEST(ReviewSteps, FollowNewChat) {
    Repo repo;
    ASSERT_TRUE(repo.init());
    StepWindow window(repo);
    ASSERT_TRUE(window.shows("Fix <b>this</b> now"));
    auto &watch = ClaudeTranscriptWatch::instance();
    const auto old = repo.chat;
    EXPECT_EQ(watch.subscribers(old), 1);
    watch.changed(old);
    repo.chat = repo.box.tmp.filePath("new-chat");
    ASSERT_TRUE(appendPrompt(repo.chat, "New chat"));
    ASSERT_TRUE(window.refresh && window.delay && window.delay->isActive());
    const int before = window.rounds;
    window.refresh->click();
    EXPECT_EQ(window.rounds, before + 1);
    EXPECT_FALSE(window.delay->isActive());
    EXPECT_EQ(watch.subscribers(old), 0);
    EXPECT_EQ(watch.subscribers(repo.chat), 1);
    ASSERT_TRUE(window.shows("New chat"));
    EXPECT_FALSE(window.viewer->toPlainText().contains("Fix <b>this</b> now"));
}

TEST(ReviewSteps, CutBanner) {
    Repo repo;
    ASSERT_TRUE(repo.init());
    QFile chat(repo.chat);
    ASSERT_TRUE(chat.open(QIODevice::WriteOnly) && chat.resize(ClaudeTranscript::kMaxWalkBytes)
                && chat.seek(chat.size()) && chat.write("\n") == 1);
    chat.close();
    ASSERT_TRUE(appendPrompt(repo.chat, "Recent step"));
    StepWindow window(repo);
    ASSERT_TRUE(window.shows("Recent step"));
    EXPECT_TRUE(window.viewer->toPlainText().contains("Earlier steps are not shown"));
}

TEST(ReviewSteps, GitStatePreservesDiff) {
    Repo repo;
    ASSERT_TRUE(repo.init());
    ASSERT_TRUE(repo.git({"add", "z"}) && repo.git({"commit", "-qm", "base"}));
    const QString line = "example\t<ghp_" + QString(40, 'X') + ">";
    ASSERT_TRUE(writeFile(repo.root + "/z", line + "\n"));
    ASSERT_TRUE(writeFile(repo.root + "/folder/file", "nested\n"));
    std::unique_ptr<QDialog> dialog(diffviewer::show(nullptr, repo.root, {}, {}, {}, [&repo] { return repo.chat; }));
    auto *viewer = dialog->findChild<QTextBrowser *>();
    ASSERT_TRUE(viewer && ants_test::waitUntil([&] { return viewer->toPlainText().contains("+example"); }));
    const auto lines = viewer->toPlainText().split('\n');
    EXPECT_EQ(lines.value(lines.indexOf("-old") + 1), "+" + line);
    EXPECT_TRUE(lines.contains("NF folder/"));
    EXPECT_FALSE(lines.contains("+nested"));
    auto *choice = dialog->findChild<QComboBox *>("reviewGrouping");
    ASSERT_NE(choice, nullptr);
    choice->setCurrentText("Claude's steps");
    ASSERT_TRUE(ants_test::waitUntil([&] { return viewer->toPlainText().contains("+nested"); }));
    EXPECT_TRUE(viewer->toPlainText().contains("+" + line));
}

TEST(ReviewSteps, SwitchAndRemember) {
    Repo repo;
    ASSERT_TRUE(repo.init());
    Config config;
    ASSERT_TRUE(repo.git({"add", "z"}) && repo.git({"commit", "-qm", "base"}));
    ASSERT_TRUE(writeFile(repo.root + "/z", "new\n"));
    ASSERT_TRUE(writeFile(repo.root + "/a", "loose\n-----BEGIN " "PRIVATE KEY-----\n"
                          "placeholder data\n-----END " "PRIVATE KEY-----\n"));
    std::unique_ptr<QDialog> dialog(diffviewer::show(nullptr, repo.root, {}, {},
        [](const auto &) { return QString(); }, [&repo] { return repo.chat; }, &config));
    auto *viewer = dialog->findChild<QTextBrowser *>();
    auto *choice = dialog->findChild<QComboBox *>("reviewGrouping");
    ASSERT_TRUE(choice && viewer && ants_test::waitUntil([&] {
        return choice->isEnabled() && viewer->toPlainText().contains("+loose");
    }));
    EXPECT_EQ(choice->currentText(), "Git state");
    const auto checkFiles = [&] {
        const auto text = viewer->toPlainText();
        EXPECT_EQ(text.count("diff --git a/z b/z"), 1);
        EXPECT_EQ(text.count("diff --git a/a b/a"), 1);
        EXPECT_EQ(text.count("+new"), 1);
        EXPECT_EQ(text.count("+loose"), 1);
        EXPECT_EQ(text.count("+placeholder data"), 1);
        EXPECT_EQ(viewer->document()->find("Keep").charFormat().anchorHref(), "keep:0");
    };
    checkFiles();
    viewer->setTextCursor(viewer->document()->find("+new"));
    QContextMenuEvent event(QContextMenuEvent::Keyboard, {}, {});
    QApplication::sendEvent(viewer, &event);
    auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
    ASSERT_TRUE(menu && !menu->actions().isEmpty());
    menu->actions().first()->trigger();
    menu->close();
    auto *editor = dialog->findChild<QPlainTextEdit *>("reviewCommentEditor");
    ASSERT_TRUE(editor && editor->isVisible());
    editor->setPlainText("draft");
    choice->setCurrentText("Claude's steps");
    EXPECT_TRUE(config.reviewByStep());
    const QString other = "No matching step found in this chat";
    ASSERT_TRUE(ants_test::waitUntil([&] { return viewer->toPlainText().contains(other); }));
    checkFiles();
    const auto text = viewer->toPlainText();
    ASSERT_GE(text.indexOf("Fix <b>this</b> now"), 0);
    EXPECT_LT(text.indexOf("Fix <b>this</b> now"), text.indexOf("+new"));
    EXPECT_LT(text.indexOf("+new"), text.indexOf(other));
    EXPECT_LT(text.indexOf(other), text.indexOf("+loose"));
    EXPECT_EQ(editor->toPlainText(), "draft");
    const auto again = QByteArray(R"({"type":"user","message":{"content":"Update again"}}
{"type":"assistant","message":{"content":[{"type":"tool_use","name":"Edit","id":"edit","input":{"file_path":"z"}}]}}
{"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"edit"}]}}
)");
    QFile chat(repo.chat);
    ASSERT_TRUE(chat.open(QIODevice::Append) && chat.write(again) == again.size());
    chat.close();
    ASSERT_TRUE(ants_test::waitUntil([&] { return viewer->toPlainText().contains("Update again"); }));
    EXPECT_TRUE(viewer->toPlainText().contains("Also changed in 1 earlier step"));
    checkFiles();
    EXPECT_EQ(editor->toPlainText(), "draft");
    dialog.reset(diffviewer::show(nullptr, repo.root, {}, {}, {}, [&repo] { return repo.chat; }, &config));
    choice = dialog->findChild<QComboBox *>("reviewGrouping");
    viewer = dialog->findChild<QTextBrowser *>();
    ASSERT_TRUE(choice && viewer && ants_test::waitUntil([&] { return viewer->toPlainText().contains(other); }));
    EXPECT_EQ(choice->currentText(), "Claude's steps");
    choice->setCurrentIndex(0);
    EXPECT_FALSE(config.reviewByStep());
    ASSERT_TRUE(ants_test::waitUntil([&] { return viewer->toPlainText().contains("━━ Status"); }));
    checkFiles();
}

TEST(ReviewSteps, MissingChatOrRepository) {
    Repo repo;
    ASSERT_TRUE(repo.init());
    std::unique_ptr<QDialog> dialog(diffviewer::show(nullptr, repo.root, {}));
    auto *choice = dialog->findChild<QComboBox *>("reviewGrouping");
    auto *viewer = dialog->findChild<QTextBrowser *>();
    ASSERT_TRUE(viewer && ants_test::waitUntil([&] { return viewer->toPlainText().contains("━━ Status"); }));
    ASSERT_NE(choice, nullptr);
    EXPECT_FALSE(choice->isEnabled());
    EXPECT_TRUE(choice->toolTip().contains("chat"));
    dialog.reset(diffviewer::show(nullptr, repo.box.tmp.path(), {}, {}, {}, [&repo] { return repo.chat; }));
    choice = dialog->findChild<QComboBox *>("reviewGrouping");
    ASSERT_TRUE(choice && ants_test::waitUntil([&] { return choice->toolTip().contains("Git folder"); }));
    EXPECT_FALSE(choice->isEnabled());
}

}  // namespace
