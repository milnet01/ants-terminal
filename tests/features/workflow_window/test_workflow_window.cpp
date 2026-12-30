// ANTS-1108 — the Workflow window. See this folder's spec.md.

#include <gtest/gtest.h>

#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <sys/wait.h>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <functional>
#include <memory>

#include "../../_support/testfiles.h"
#include "../../_support/xdg_guard.h"
#include "upkeepbox.h"
#include "workflowdialog.h"

#ifndef ANTS_MCPD_BIN
#  error "ANTS_MCPD_BIN compile definition required"
#endif

namespace {

using ants_test::slurpBytes;
using ants_test::writeFile;

class WorkflowWindow : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(base.isValid());
        guard.setTestMode(false);
        guard.setEnv("HOME", QFile::encodeName(base.path() + "/home"));
        guard.setEnv("XDG_CONFIG_HOME", QFile::encodeName(base.path() + "/config"));
        guard.setEnv("XDG_DATA_HOME", QFile::encodeName(base.path() + "/data"));
        guard.unsetEnv("CLAUDE_CONFIG_DIR");
        QDir().mkpath(base.path() + "/home");
        root = base.path() + "/project";
        QDir().mkpath(root);

        // Logs "verb arguments" and prints the first of these files there is:
        // <verb>-<gate>, <verb>. A "sleep" file makes every verify_changes hang
        // with a child of its own. Two checks at once leave a file "overlap".
        stub = base.path() + "/stub-mcpd";
        writeFile(stub, "#!/bin/sh\nverb=$2; args=$(cat)\ncd \"$STUB_DIR\"\n"
                        "echo \"$verb $args\" >> log\n"
                        "case $verb in verify_changes|version_check) mkdir busy || touch overlap; sleep 0.05; rmdir busy;; esac\n"
                        "gate=$(echo \"$args\" | sed -n 's/.*\"gates\":\\[\"\\([a-z]*\\)\".*/\\1/p')\n"
                        "if [ $verb = verify_changes ] && [ -e sleep ]; then\n"
                        "  (sleep 1; touch late) & touch started; wait\nfi\n"
                        "if [ $verb = changelog_log ] && [ -e slow ]; then touch started; sleep 1; touch saved; fi\n"
                        "cat $verb-$gate 2>/dev/null || cat $verb 2>/dev/null || echo '{\"ok\":true}'\n");
        QFile::setPermissions(stub, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        guard.setEnv("STUB_DIR", QFile::encodeName(base.path()));
    }
    // A step outlives its window by design; wait for it, or the sanitizer build
    // reports it as a leak when the test program exits first. Qt hears of a
    // program's end after the program is gone, so wait for its QProcess too.
    void TearDown() override {
        closeWindow();
        EXPECT_TRUE(until([this] {
            siginfo_t info;
            return ::waitid(P_ALL, 0, &info, WEXITED | WNOHANG | WNOWAIT) == -1 && errno == ECHILD
                && std::ranges::all_of(steps, &QPointer<QProcess>::isNull);
        })) << "a program the window started is still running";
    }

    void answer(const char *name, const QByteArray &json) { writeFile(base.path() + '/' + QLatin1String(name), json); }
    static QByteArray passed(const char *gate) {
        return QByteArray("{\"ok\":true,\"gates\":{\"") + gate
               + "\":{\"ran\":true,\"passed\":true,\"duration_sec\":1.5,\"passed_count\":7,\"total_count\":7}}}";
    }
    // A stand-in for `name`, found before the real one.
    void program(const char *name, const char *script) {
        const QString bin = base.path() + "/bin";
        writeFile(bin + '/' + QLatin1String(name), QByteArray("#!/bin/sh\n") + script + '\n');
        QFile::setPermissions(bin + '/' + QLatin1String(name),
                              QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        if (!qgetenv("PATH").startsWith(QFile::encodeName(bin) + ':'))
            guard.setEnv("PATH", QFile::encodeName(bin) + ':' + qgetenv("PATH"));
    }
    void run(const char *script) {
        QProcess p;
        p.setWorkingDirectory(root);
        p.start(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), QLatin1String(script)});
        ASSERT_TRUE(p.waitForFinished(20000));
        ASSERT_EQ(p.exitCode(), 0) << p.readAllStandardError().constData();
    }
    // Puts the project in git, where a user's own git settings decide nothing.
    void commitAll(const char *message) {
        guard.setEnv("GIT_CONFIG_GLOBAL", "/dev/null");
        guard.setEnv("GIT_CONFIG_NOSYSTEM", "1");
        run((QByteArray("git init -q && git add -A && git -c user.name=t -c user.email=t@example.invalid commit -q -m '")
             + message + '\'').constData());
    }
    void closeWindow() {
        if (dialog)
            for (QProcess *p : dialog->findChildren<QProcess *>()) steps << p;
        dialog.reset();
    }
    void open(const QString &mcpd) {
        dialog = std::make_unique<WorkflowDialog>(root, mcpd);
        dialog->show();
    }
    template <typename W> W *find(const char *name) const {
        W *w = dialog->findChild<W *>(QLatin1String(name));
        EXPECT_NE(w, nullptr) << name;
        return w;
    }
    std::string state(const char *key) const {
        return find<QLabel>((QByteArray("workflowCheck_") + key).constData())->text().toStdString();
    }
    // On a busy machine the real helper alone can take many seconds to start.
    static bool until(const std::function<bool()> &done, int ms = 60000) { return QTest::qWaitFor(done, ms); }
    void runChecks() {
        find<QPushButton>("workflowRun")->click();
        EXPECT_FALSE(find<QPushButton>("workflowRun")->isEnabled());
        EXPECT_TRUE(until([this] { return find<QPushButton>("workflowRun")->isEnabled(); }));
    }
    QList<QByteArray> checkCalls() const {
        QList<QByteArray> calls;
        for (const QByteArray &line : slurpBytes(base.path() + "/log").split('\n'))
            if (line.startsWith("verify_changes ") || line.startsWith("version_check ")) calls << line;
        return calls;
    }

    QTemporaryDir base;
    ants_test::XdgGuard guard;   // restored before `base` goes
    QString root, stub;
    std::unique_ptr<WorkflowDialog> dialog;
    QList<QPointer<QProcess>> steps;   // what a closed window left running
};

TEST_F(WorkflowWindow, Inv1ChecksRunInTurn) {
    for (const char *gate : {"build", "tests", "lint"})
        answer((QByteArray("verify_changes-") + gate).constData(), passed(gate));
    answer("version_check", R"({"ok":true,"recipe_present":true,"version":"1.2.3","files":[
        {"path":"a","status":"ok"},{"path":"b","status":"not_checked"},{"path":"c","status":"ok"}],"findings":[
        {"kind":"unlisted_version_file","file":"old.txt","message":"holds 1.2.3"}]})");
    open(stub);
    EXPECT_FALSE(find<QPushButton>("workflowStop")->isEnabled());
    runChecks();
    const auto calls = checkCalls();
    ASSERT_EQ(calls.size(), 4);
    const char *wanted[] = {"\"gates\":[\"build\"]", "\"gates\":[\"tests\"]", "\"gates\":[\"lint\"]", "version_check"};
    for (int i = 0; i < 4; ++i) {
        EXPECT_TRUE(calls[i].contains(wanted[i])) << calls[i].constData();
        EXPECT_TRUE(calls[i].contains(QFile::encodeName(root))) << calls[i].constData();
    }
    for (const char *gate : {"build", "tests", "lint"}) EXPECT_EQ(state(gate), "✓ 7 of 7 passed in 1.5 s");
    EXPECT_EQ(state("versions"), "✓ 2 file(s) say 1.2.3");
    EXPECT_FALSE(QFileInfo::exists(base.path() + "/overlap")) << "a check began before the last had ended";
    EXPECT_FALSE(find<QPlainTextEdit>("workflowOutput")->isVisible());
}

TEST_F(WorkflowWindow, Inv1FailedBuildEndsTheRun) {
    answer("verify_changes-build",
           R"({"ok":true,"gates":{"build":{"ran":true,"passed":false,"duration_sec":2,"log_tail":"a.cpp:1: error"}}})");
    open(stub);
    runChecks();
    EXPECT_EQ(checkCalls().size(), 1);
    EXPECT_EQ(state("build"), "✗ Failed after 2.0 s");
    EXPECT_EQ(state("tests"), "Not run");
    EXPECT_TRUE(find<QPlainTextEdit>("workflowOutput")->toPlainText().contains(QStringLiteral("a.cpp:1: error")));
}

TEST_F(WorkflowWindow, Inv2NotRunIsNotPassed) {
    const auto says = [this](const char *key, const char *words) {
        EXPECT_NE(state(key).find(words), std::string::npos) << key << ": " << state(key);
    };
    answer("verify_changes-build",
           R"({"ok":true,"gates":{"build":{"ran":false,"passed":false,"skipped_reason":"no command configured"}}})");
    answer("verify_changes-tests",
           R"({"ok":true,"gates":{"tests":{"ran":false,"passed":false,"skipped_reason":"no tests were found"}}})");
    answer("verify_changes-lint", R"({"ok":false,"error":"no <b>thanks</b>"})");
    answer("version_check", R"({"ok":true,"recipe_present":false,"findings":[]})");
    open(stub);
    runChecks();
    says("build", "Nothing to run");
    says("tests", "no tests were found");
    says("lint", "no <b>thanks</b>");
    EXPECT_EQ(find<QLabel>("workflowCheck_lint")->textFormat(), Qt::PlainText);
    says("versions", "Nothing to compare");

    answer("version_check", R"({"ok":true,"recipe_present":true,"version":"1.0.0","files":[
        {"path":"a","status":"not_checked"}],"findings":[]})");
    answer("verify_changes-tests",
           R"({"ok":true,"tool_timed_out":true,"gates":{"tests":{"ran":true,"passed":false,"duration_sec":840}}})");
    runChecks();
    says("tests", "Not finished");
    says("versions", "Nothing to compare");

    // Refused, Ants runs a guess in place of the project's own commands.
    answer("verify_changes-build", R"({"ok":true,"verify_untrusted":true,"gates":{"build":{"ran":true,"passed":true}}})");
    runChecks();
    says("build", "not allowed");
    EXPECT_EQ(state("tests"), "Not run") << "it would ask the same question again";

    answer("verify_changes-build", "\n");
    runChecks();
    says("build", "gave no answer");
    EXPECT_EQ(state("tests"), "Not run") << "of a program that may not have been built";

    open(base.path() + "/no-such-program");
    runChecks();
    says("build", "did not start");
    open(QString());
    EXPECT_FALSE(find<QPushButton>("workflowRun")->isEnabled());
}

// The reply's names are the verb's: the same window over the real ants-mcpd.
TEST_F(WorkflowWindow, Inv2RealChecksAreRead) {
    writeFile(root + "/CMakeLists.txt", "# never read\n");
    writeFile(root + "/version.txt", "VERSION 1.2.3\n");
    writeFile(root + "/README.md", "Version 1.2.2\n");
    writeFile(root + "/.claude/bump.json", R"~({"version_source":"version.txt","version_pattern":"VERSION ([0-9.]+)",
        "files":[{"path":"README.md","pattern":"Version {OLD}","replace":"Version {NEW}"}]})~");
    QDir().mkpath(root + "/build");
    program("cmake", "exit 0");
    program("ctest", "printf '50%% tests passed, 1 tests failed out of 2\\n\\nThe following tests FAILED:\\n"
                     "\\t  2 - Alpha (Failed)\\nErrors while running CTest\\n'; exit 8");
    open(QStringLiteral(ANTS_MCPD_BIN));
    runChecks();
    EXPECT_NE(state("build").find("✓ Passed in"), std::string::npos) << state("build");
    EXPECT_NE(state("tests").find("1 test(s) failed: Alpha"), std::string::npos) << state("tests");
    EXPECT_NE(state("lint").find("Nothing to run"), std::string::npos) << state("lint");
    EXPECT_NE(state("versions").find("1 file(s) out of step with 1.2.3"), std::string::npos) << state("versions");
    const QString said = find<QPlainTextEdit>("workflowOutput")->toPlainText();
    EXPECT_TRUE(said.contains(QStringLiteral("Errors while running CTest"))) << said.toStdString();
    EXPECT_TRUE(said.contains(QStringLiteral("README.md: holds 1.2.2"))) << said.toStdString();
}

TEST_F(WorkflowWindow, Inv3ShowsWhatFailed) {
    answer("verify_changes-build", passed("build"));
    answer("verify_changes-tests", R"({"ok":true,"gates":{"tests":{"ran":true,"passed":false,"duration_sec":3,
        "failing_tests":["Alpha","Beta"],"log_tail":"Alpha: 1 != 2"}}})");
    answer("version_check", R"({"ok":true,"recipe_present":true,"version":"2.0.0","files":[
        {"path":"README.md","status":"version_drift"}],"findings":[
        {"kind":"version_drift","file":"README.md","message":"holds 1.9.0 where 2.0.0 is expected"}]})");
    open(stub);
    runChecks();
    EXPECT_NE(state("tests").find("2 test(s) failed: Alpha, Beta"), std::string::npos) << state("tests");
    EXPECT_EQ(state("versions"), "✗ 1 file(s) out of step with 2.0.0");
    const QString said = find<QPlainTextEdit>("workflowOutput")->toPlainText();
    EXPECT_TRUE(said.contains(QStringLiteral("Alpha: 1 != 2")));
    EXPECT_TRUE(said.contains(QStringLiteral("README.md: holds 1.9.0")));
}

TEST_F(WorkflowWindow, Inv4StopEndsTheCheck) {
    answer("sleep", "");
    open(stub);
    find<QPushButton>("workflowRun")->click();
    ASSERT_TRUE(until([this] { return QFileInfo::exists(base.path() + "/started"); }));
    find<QPushButton>("workflowStop")->click();
    ASSERT_TRUE(until([this] { return find<QPushButton>("workflowRun")->isEnabled(); }));
    EXPECT_EQ(state("build"), "Stopped");
    EXPECT_EQ(state("tests"), "Not run");
    QTest::qWait(1300);
    EXPECT_FALSE(QFileInfo::exists(base.path() + "/late")) << "what the check started is ended too";
}

TEST_F(WorkflowWindow, Inv4ClosingEndsTheCheck) {
    answer("sleep", "");
    open(stub);
    find<QPushButton>("workflowRun")->click();
    ASSERT_TRUE(until([this] { return QFileInfo::exists(base.path() + "/started"); }));
    closeWindow();
    QTest::qWait(1300);
    EXPECT_FALSE(QFileInfo::exists(base.path() + "/late"));
}

TEST_F(WorkflowWindow, Inv4ClosingKeepsASave) {
    answer("slow", "");
    open(stub);
    find<QLineEdit>("workflowLineText")->setText(QStringLiteral("Mine"));
    find<QPushButton>("workflowLineAdd")->click();
    ASSERT_TRUE(until([this] { return QFileInfo::exists(base.path() + "/started"); }));
    QElapsedTimer clock;
    clock.start();
    closeWindow();
    EXPECT_LT(clock.elapsed(), 700) << "closing waited for the save";
    EXPECT_TRUE(until([this] { return QFileInfo::exists(base.path() + "/saved"); }, 5000));
}

TEST_F(WorkflowWindow, Inv5RealCheckIsEndedWhole) {
    // Found with no .ants/verify.json, so nobody has to allow it.
    writeFile(root + "/CMakeLists.txt", "# never read\n");
    QDir().mkpath(root + "/build");
    program("cmake", "(sleep 2; touch \"$STUB_DIR/late\") &\ntouch \"$STUB_DIR/started\"\nwait");
    QProcess p;
    p.setWorkingDirectory(root);   // as the window does; ants-mcpd refuses another project's folder
    p.start(QStringLiteral(ANTS_MCPD_BIN), {QStringLiteral("--call"), QStringLiteral("verify_changes"),
        QStringLiteral("{\"caller_cwd\":\"%1\",\"gates\":[\"build\"]}").arg(root)});
    ASSERT_TRUE(until([this] { return QFileInfo::exists(base.path() + "/started"); }))
        << p.readAllStandardOutput().constData() << p.readAllStandardError().constData();
    ::kill(static_cast<pid_t>(p.processId()), SIGTERM);
    ASSERT_TRUE(p.waitForFinished(10000));
    QTest::qWait(2300);
    EXPECT_FALSE(QFileInfo::exists(base.path() + "/late")) << "the build outlived the call that ran it";
}

TEST_F(WorkflowWindow, Inv6RealRecordSteps) {
    writeFile(root + "/ROADMAP.md", "# Roadmap\n\n## Later\n\n## Next steps\n\n- 📋 [SMP-0001] **First thing.**\n"
                                    "  **Layman:** A first thing.\n  Kind: implement.\n");
    writeFile(root + "/.roadmap-counter", "2\n");
    writeFile(root + "/CHANGELOG.md", "# Changelog\n\n## [Unreleased]\n");
    open(QStringLiteral(ANTS_MCPD_BIN));
    auto *sections = find<QComboBox>("workflowItemSection");
    auto *items = find<QComboBox>("workflowOpenItems");
    ASSERT_TRUE(until([&] { return sections->count() == 2 && items->count() == 1; }))
        << find<QLabel>("workflowItemSaid")->text().toStdString();

    auto *add = find<QPushButton>("workflowItemAdd");
    find<QLineEdit>("workflowItemTitle")->setText(QStringLiteral("Second “thing” <b>"));
    EXPECT_FALSE(add->isEnabled()) << "the plain-words line is needed too";
    find<QLineEdit>("workflowItemPlain")->setText(QStringLiteral("A second thing."));
    sections->setEditText(QStringLiteral("Next"));
    EXPECT_FALSE(add->isEnabled()) << "half a section's name";
    sections->setCurrentIndex(sections->findText(QStringLiteral("Next steps")));
    add->click();
    EXPECT_FALSE(find<QLineEdit>("workflowItemTitle")->isEnabled()) << "no typing into an item being saved";
    EXPECT_FALSE(add->isEnabled());
    ASSERT_TRUE(until([&] { return items->count() == 2; })) << find<QLabel>("workflowItemSaid")->text().toStdString();
    const QString id = QGuiApplication::clipboard()->text();
    EXPECT_TRUE(id.startsWith(QStringLiteral("SMP-"))) << id.toStdString();
    QString roadmap = QString::fromUtf8(slurpBytes(root + "/ROADMAP.md"));
    EXPECT_GT(roadmap.indexOf(QStringLiteral("📋 [%1] **Second “thing” <b>").arg(id)),
              roadmap.indexOf(QStringLiteral("## Next steps"))) << roadmap.toStdString();
    EXPECT_TRUE(find<QLineEdit>("workflowItemTitle")->text().isEmpty());

    auto *done = find<QPushButton>("workflowItemDone");
    items->setEditText(QStringLiteral("SMP-0001"));
    EXPECT_FALSE(done->isEnabled()) << "half a row";
    items->setCurrentIndex(items->findData(QStringLiteral("SMP-0001")));
    ASSERT_TRUE(done->isEnabled());
    done->click();
    ASSERT_TRUE(until([&] { return items->count() == 1; })) << find<QLabel>("workflowDoneSaid")->text().toStdString();
    roadmap = QString::fromUtf8(slurpBytes(root + "/ROADMAP.md"));
    EXPECT_TRUE(roadmap.contains(QStringLiteral("✅ [SMP-0001]"))) << roadmap.toStdString();

    find<QComboBox>("workflowLineKind")->setCurrentIndex(2);
    find<QLineEdit>("workflowLineText")->setText(QStringLiteral("It works now"));
    find<QPushButton>("workflowLineAdd")->click();
    ASSERT_TRUE(until([&] { return find<QLineEdit>("workflowLineText")->text().isEmpty(); }))
        << find<QLabel>("workflowLineSaid")->text().toStdString();
    const QByteArray changelog = slurpBytes(root + "/CHANGELOG.md");
    EXPECT_GT(changelog.indexOf("It works now"), changelog.indexOf("### Fixed")) << changelog.constData();
    EXPECT_GE(changelog.indexOf("### Fixed"), 0);
}

TEST_F(WorkflowWindow, Inv6RefusalKeepsTheText) {
    answer("changelog_log", R"({"ok":false,"error":"no changelog here"})");
    open(stub);
    find<QLineEdit>("workflowLineText")->setText(QStringLiteral("Mine"));
    find<QPushButton>("workflowLineAdd")->click();
    ASSERT_TRUE(until([&] { return find<QLabel>("workflowLineSaid")->text().contains(QStringLiteral("no changelog here")); }));
    EXPECT_EQ(find<QLineEdit>("workflowLineText")->text(), QStringLiteral("Mine"));
    EXPECT_TRUE(find<QPushButton>("workflowLineAdd")->isEnabled());

    answer("roadmap_query", R"({"ok":true,"sections":[{"headline":"Next","slug":"next"}],
        "bullets":[{"id":"SMP-1","headline_oneline":"One"}]})");
    answer("roadmap_log", R"({"ok":false,"error":"roadmap is busy"})");
    open(stub);
    auto *items = find<QComboBox>("workflowOpenItems");
    auto *sections = find<QComboBox>("workflowItemSection");
    ASSERT_TRUE(until([&] { return items->count() == 1 && sections->count() == 1; }));
    find<QLineEdit>("workflowItemTitle")->setText(QStringLiteral("Mine"));
    find<QLineEdit>("workflowItemPlain")->setText(QStringLiteral("Mine too"));
    sections->setCurrentIndex(0);
    find<QPushButton>("workflowItemAdd")->click();
    ASSERT_TRUE(until([&] { return find<QLabel>("workflowItemSaid")->text().contains(QStringLiteral("is busy")); }));
    EXPECT_EQ(find<QLineEdit>("workflowItemTitle")->text(), QStringLiteral("Mine"));
    EXPECT_TRUE(find<QPushButton>("workflowItemAdd")->isEnabled());
    items->setCurrentIndex(0);
    find<QPushButton>("workflowItemDone")->click();
    ASSERT_TRUE(until([&] { return find<QLabel>("workflowDoneSaid")->text().contains(QStringLiteral("is busy")); }));
    EXPECT_TRUE(find<QPushButton>("workflowItemDone")->isEnabled());

    answer("roadmap_query", R"({"ok":false,"error":"no roadmap here"})");
    open(stub);
    ASSERT_TRUE(until([&] { return find<QLabel>("workflowItemSaid")->text().contains(QStringLiteral("no roadmap here")); }));
    EXPECT_FALSE(find<QLineEdit>("workflowItemTitle")->isEnabled());
    EXPECT_TRUE(until([&] { return find<QLabel>("workflowDoneSaid")->text().contains(QStringLiteral("no roadmap here")); }));
}

TEST_F(WorkflowWindow, Inv6ListsAreReadWhole) {
    // Every page but the first is the last.
    writeFile(stub, "#!/bin/sh\nargs=$(cat)\ncase $args in *'\"offset\":0'*) next=',\"next_offset\":2'; n=1;; *) n=3;; esac\n"
                    "echo '{\"ok\":true,\"sections\":[{\"headline\":\"Same\",\"slug\":\"s'$n'\"},"
                    "{\"headline\":\"Same\",\"slug\":\"t'$n'\"}],"
                    "\"bullets\":[{\"id\":\"SMP-'$n'\",\"headline_oneline\":\"x\"}]'\"$next\"'}'\n");
    open(stub);
    auto *sections = find<QComboBox>("workflowItemSection");
    auto *items = find<QComboBox>("workflowOpenItems");
    ASSERT_TRUE(until([&] { return sections->count() == 4 && items->count() == 2; }));
    QTest::qWait(200);
    EXPECT_EQ(sections->count(), 4) << "and no page twice";
    EXPECT_EQ(sections->currentText(), QString()) << "nobody chose one";
    EXPECT_EQ(items->itemData(1).toString(), QStringLiteral("SMP-3"));
}

TEST_F(WorkflowWindow, Inv8RealVersionChange) {
    writeFile(root + "/version.txt", "VERSION 1.2.3\n");
    writeFile(root + "/.claude/bump.json", R"~({"version_source":"version.txt","version_pattern":"VERSION ([0-9.]+)",
        "files":[{"path":"version.txt","pattern":"VERSION {OLD}","replace":"VERSION {NEW}"}],
        "todos":["Write notes for {NEW}"]})~");
    open(QStringLiteral(ANTS_MCPD_BIN));
    auto *version = find<QLineEdit>("workflowVersion");
    auto *set = find<QPushButton>("workflowVersionSet");
    const auto said = [this] { return find<QLabel>("workflowVersionSaid")->text().toStdString(); };
    EXPECT_FALSE(set->isEnabled());
    version->setText(QStringLiteral("1.2.3"));
    set->click();
    EXPECT_FALSE(version->isEnabled());
    ASSERT_TRUE(until([&] { return version->isEnabled(); }));
    EXPECT_NE(said().find("Not changed"), std::string::npos) << said();
    EXPECT_EQ(version->text(), QStringLiteral("1.2.3")) << "kept, to be put right";
    version->setText(QStringLiteral("1.3.0"));
    set->click();
    ASSERT_TRUE(until([&] { return version->isEnabled(); }));
    EXPECT_NE(said().find("from 1.2.3 to 1.3.0 in 1 file(s)"), std::string::npos) << said();
    EXPECT_NE(said().find("Write notes for 1.3.0"), std::string::npos) << said();
    EXPECT_EQ(slurpBytes(root + "/version.txt"), "VERSION 1.3.0\n");
}

TEST_F(WorkflowWindow, Inv7MenuAndButtons) {
    const QByteArray menus = slurpBytes(QStringLiteral(ANTS_SOURCE_DIR "/src/mainwindow_menus.cpp"));
    const auto tools = menus.indexOf("addMenu(\"&Tools\")");
    ASSERT_GT(tools, 0);
    EXPECT_GT(menus.indexOf("toolsWorkflowAction", tools), tools);
    EXPECT_GT(menus.indexOf("showWorkflow(openAudit, openReview)", tools), tools);
    const QByteArray show = slurpBytes(QStringLiteral(ANTS_SOURCE_DIR "/src/mainwindow_repo.cpp"));
    EXPECT_TRUE(show.contains("&WorkflowDialog::auditRequested, this, [openAudit, root] { openAudit(root); }"));
    EXPECT_TRUE(show.contains("&WorkflowDialog::reviewRequested, this, [openReview, root] { openReview(root); }"));
    open(stub);
    QSignalSpy audit(dialog.get(), &WorkflowDialog::auditRequested);
    QSignalSpy review(dialog.get(), &WorkflowDialog::reviewRequested);
    for (auto *b : dialog->findChildren<QPushButton *>())
        if (b->text().contains(QStringLiteral("Audit")) || b->text().contains(QStringLiteral("Review"))) b->click();
    EXPECT_EQ(audit.size(), 1);
    EXPECT_EQ(review.size(), 1);
    for (const auto *label : dialog->findChildren<QLabel *>())
        EXPECT_TRUE(!label->text().contains(QLatin1Char('&')) || label->buddy()) << label->text().toStdString();
    // Two controls of one letter: Alt and the letter then press neither.
    static const QRegularExpression letter(QStringLiteral("&([^&])"));
    QStringList letters;
    for (const auto *label : dialog->findChildren<QLabel *>())
        if (label->buddy()) letters << letter.match(label->text()).captured(1).toLower();
    for (const auto *button : dialog->findChildren<QPushButton *>())
        letters << letter.match(button->text()).captured(1).toLower();
    letters.removeAll(QString());
    EXPECT_GT(letters.size(), 10);
    EXPECT_EQ(QSet<QString>(letters.cbegin(), letters.cend()).size(), letters.size()) << letters.join(' ').toStdString();
}

TEST_F(WorkflowWindow, Inv10RealLeftovers) {
    // Not under /tmp: roadmap_migrate refuses a project there.
    QTemporaryDir durable(QDir::currentPath() + "/workflow-window-XXXXXX");
    ASSERT_TRUE(durable.isValid());
    root = QFileInfo(durable.path()).canonicalFilePath();
    writeFile(root + "/ROADMAP.md", "# Roadmap\n\n## Next steps\n\n"
        "- 📋 [SMP-0001] **First thing.**\n  **Layman:** A first thing.\n  Kind: implement.\n"
        "- 📋 [SMP-0002] **Second thing.**\n  **Layman:** A second thing.\n  Kind: implement.\n"
        "- ✅ [SMP-0003] **Third thing.**\n  **Layman:** A third thing.\n  Kind: implement.\n");
    writeFile(root + "/.roadmap-counter", "4\n");
    writeFile(root + "/src/a.cpp", "// See Gone::thing() for the reason.\nint a = 1;\n");
    QProcess p;   // the commits are compared with the store, not the file
    p.setWorkingDirectory(root);
    p.start(QStringLiteral(ANTS_MCPD_BIN), {QStringLiteral("--call"), QStringLiteral("roadmap_migrate"),
        QStringLiteral("{\"caller_cwd\":\"%1\",\"project_name\":\"Sample\"}").arg(root)});
    ASSERT_TRUE(p.waitForFinished(20000));
    const QByteArray migrated = p.readAllStandardOutput();
    ASSERT_TRUE(migrated.contains("\"ok\":true")) << migrated.constData();
    commitAll("SMP-0001 and SMP-0003: begin");
    open(QStringLiteral(ANTS_MCPD_BIN));
    auto *look = find<QPushButton>("workflowLook");
    look->click();
    EXPECT_FALSE(look->isEnabled());
    ASSERT_TRUE(until([&] { return look->isEnabled(); }));
    const QString found = find<QPlainTextEdit>("workflowUpkeepOutput")->toPlainText();
    const std::string said = find<QLabel>("workflowUpkeepSaid")->text().toStdString();
    EXPECT_TRUE(found.contains(QStringLiteral("SMP-0001  First thing"))) << found.toStdString() << said;
    EXPECT_FALSE(found.contains(QStringLiteral("SMP-0002"))) << "no commit names it";
    EXPECT_FALSE(found.contains(QStringLiteral("SMP-0003"))) << "it is done";
    EXPECT_TRUE(found.contains(QStringLiteral("src/a.cpp:1  "))) << found.toStdString();
    EXPECT_EQ(said, "Something is left over.");
}

TEST_F(WorkflowWindow, Inv10SaysWhatItCouldNotDo) {
    open(stub);
    const auto said = [this](const char *roadmap, const char *comments) {
        answer("roadmap_query", roadmap);
        answer("comment_claims", comments);
        auto *look = find<QPushButton>("workflowLook");
        look->click();
        EXPECT_TRUE(until([&] { return look->isEnabled(); }));
        return find<QLabel>("workflowUpkeepSaid")->text().toStdString();
    };
    const char *allRead = R"({"ok":true,"findings":[],"scanned":{"findings_total":0}})";
    EXPECT_EQ(said(R"({"ok":true,"cited_ids":[]})", allRead), "Nothing is left over.");
    // Each is something not done, so none may say that nothing is left over.
    EXPECT_EQ(said(R"({"ok":false,"error":"no roadmap here"})", allRead),
              "The commits were not compared with the roadmap: no roadmap here");
    EXPECT_EQ(said(R"({"ok":true,"commits_skipped":"git log failed"})", allRead),
              "The commits were not compared with the roadmap: git log failed");
    EXPECT_EQ(said(R"({"ok":true,"cited_ids":[],"commits_truncated":true,"commits_checked":500})", allRead),
              "Only the newest 500 commits were compared with the roadmap.");
    for (const char *part : {R"("truncated":true)", R"("symbols_unchecked":2)", R"("paths_unchecked":3)"})
        EXPECT_EQ(said(R"({"ok":true,"cited_ids":[]})",
                       (QByteArray(R"({"ok":true,"findings":[],"scanned":{)") + part + "}}").constData()),
                  "The project is too big for every comment to be checked.") << part;
}

TEST_F(WorkflowWindow, Inv11RealTestStarter) {
    writeFile(root + "/tests/features/side_door/spec.md",
              "# Side door\n\n## Invariants\n\n- **INV-1** — It opens.\n  Path C:\\\n  *Test:* `x`.\n"
              "- **INV-2** — It shuts.\n  *Test:* `y`.\n"
              "- **INV-3** — *withdrawn — the door is gone.*\n\n## Notes\n\nINV-9 is another door's.\n");
    writeFile(root + "/empty.md", "# Nothing\n");
    open(QStringLiteral(ANTS_MCPD_BIN));
    auto *start = find<QPushButton>("workflowTestStart");
    auto *spec = find<QLineEdit>("workflowSpec");
    EXPECT_FALSE(start->isEnabled()) << "no spec named yet";
    const auto starter = [&](const char *path) {
        spec->setText(QLatin1String(path));
        QGuiApplication::clipboard()->clear();
        start->click();
        EXPECT_TRUE(until([&] { return start->isEnabled(); }));
        return QGuiApplication::clipboard()->text();
    };
    const QString cpp = starter("tests/features/side_door/spec.md");
    EXPECT_TRUE(cpp.contains(QStringLiteral("// INV-1\n// It opens.\n// Path C:\\.\nTEST(SideDoor, Inv1) {\n    GTEST_SKIP()")))
        << cpp.toStdString() << find<QLabel>("workflowUpkeepSaid")->text().toStdString();
    EXPECT_EQ(cpp.count(QStringLiteral("TEST(")), 2) << "a withdrawn rule has nothing to test";
    EXPECT_TRUE(find<QLabel>("workflowUpkeepSaid")->text().contains(QStringLiteral("mentions 1 rule number")))
        << find<QLabel>("workflowUpkeepSaid")->text().toStdString();
    auto *language = find<QComboBox>("workflowTestLanguage");
    language->setCurrentIndex(language->findData(int(UpkeepBox::Language::Python)));
    const QString python = starter("tests/features/side_door/spec.md");
    EXPECT_TRUE(python.contains(QStringLiteral("# It shuts.\ndef test_inv_2():\n    pytest.skip("))) << python.toStdString();
    EXPECT_EQ(starter("empty.md"), QString());
    EXPECT_EQ(starter("gone.md"), QString());
    EXPECT_NE(find<QLabel>("workflowUpkeepSaid")->text().indexOf(QStringLiteral("No tests were started")), -1);
}

// Names a file cannot hold twice, or that are no name at all.
TEST_F(WorkflowWindow, Inv11NamesAreUsable) {
    const QJsonArray rules{QJsonObject{{"id", "INV-1"}, {"body", "a"}}, QJsonObject{{"id", "INV-1"}, {"body", "b"}}};
    const QString cpp = UpkeepBox::testStarter(QStringLiteral("docs/specs/2-x.md"), rules, UpkeepBox::Language::Cpp);
    EXPECT_TRUE(cpp.contains(QStringLiteral("TEST(Spec2X, Inv1) {"))) << cpp.toStdString();
    EXPECT_TRUE(cpp.contains(QStringLiteral("TEST(Spec2X, Inv1_again) {"))) << cpp.toStdString();
}

// ANTS-1108 phase 3. A project in git whose release script logs what it is asked.
class WorkflowRelease : public WorkflowWindow {
protected:
    void project(const char *settings) {
        writeFile(root + "/a.txt", "one\n");
        writeFile(root + "/.ants/project.json", settings);
        commitAll("one");
        run("git remote add origin https://user:hidden@example.invalid/demo.git"
            " && git remote add other other.invalid:x");
        open(stub);
    }
    std::string said() const { return find<QLabel>("workflowReleaseSaid")->text().toStdString(); }
    QMessageBox *question() const { return dialog->findChild<QMessageBox *>(QStringLiteral("workflowReleaseAsk")); }
    // Presses Rehearse and waits until that is over.
    void rehearse() {
        find<QPushButton>("workflowRehearse")->click();
        EXPECT_FALSE(find<QPushButton>("workflowRehearse")->isEnabled());
        EXPECT_FALSE(find<QPushButton>("workflowRelease")->isEnabled());
        EXPECT_TRUE(until([this] { return find<QPushButton>("workflowRehearse")->isEnabled(); }));
    }
    void ask() {
        find<QPushButton>("workflowRelease")->click();
        EXPECT_FALSE(find<QPushButton>("workflowRelease")->isEnabled()) << "one question at a time";
        EXPECT_FALSE(find<QPushButton>("workflowRehearse")->isEnabled());
        ASSERT_TRUE(until([this] { return question() && question()->isVisible(); }));
    }
    void sayYes() {
        for (auto *b : question()->buttons())
            if (question()->buttonRole(b) == QMessageBox::AcceptRole) return b->click();
    }
};

TEST_F(WorkflowRelease, Inv9NoCommandsNoRelease) {
    project(R"({"release":{"rehearse":"true"}})");
    EXPECT_EQ(dialog->findChild<QPushButton *>(QStringLiteral("workflowRelease")), nullptr);
}

TEST_F(WorkflowRelease, Inv9RehearsedThenAsked) {
    project(R"({"release":{"rehearse":"printf '\\033[32mbuilt %s\\033[0m\\n' {VERSION}; echo oops >&2; test ! -e \"$STUB_DIR/fail\"",
                           "publish":"./publish {VERSION}"}})");
    QSignalSpy wanted(dialog.get(), &WorkflowDialog::releaseRequested);
    auto *version = find<QLineEdit>("workflowReleaseVersion");
    auto *release = find<QPushButton>("workflowRelease");
    EXPECT_FALSE(find<QPushButton>("workflowRehearse")->isEnabled()) << "no version yet";
    QTest::keyClicks(version, QStringLiteral("2.0;x"));
    EXPECT_EQ(version->text(), QStringLiteral("2.0x")) << "it goes into a shell command";
    version->setText(QStringLiteral("2.0.0"));
    const QString shown = find<QLabel>("workflowReleaseCommand")->text();
    EXPECT_TRUE(shown.contains(QStringLiteral("./publish 2.0.0")) && shown.contains(QStringLiteral("built %s")))
        << shown.toStdString();

    writeFile(base.path() + "/fail", "");
    rehearse();
    EXPECT_NE(said().find("failed"), std::string::npos) << said();
    EXPECT_FALSE(release->isEnabled());
    QFile::remove(base.path() + "/fail");
    rehearse();
    EXPECT_NE(said().find("passed"), std::string::npos) << said();
    EXPECT_EQ(find<QPlainTextEdit>("workflowReleaseOutput")->toPlainText().trimmed(), QStringLiteral("built 2.0.0\noops"));
    EXPECT_TRUE(release->isEnabled());

    // Asked, and no is the default.
    ask();
    const QString text = question()->text();
    EXPECT_TRUE(text.contains(QStringLiteral("./publish 2.0.0"))) << text.toStdString();
    EXPECT_TRUE(text.contains(QStringLiteral("origin: https://example.invalid/demo.git"))) << text.toStdString();
    EXPECT_TRUE(text.contains(QStringLiteral("other: other.invalid:x"))) << text.toStdString();
    EXPECT_FALSE(text.contains(QStringLiteral("hidden"))) << "a token in the address is not shown";
    EXPECT_EQ(question()->defaultButton(), question()->button(QMessageBox::Cancel));
    question()->reject();
    ASSERT_TRUE(until([this] { return !question(); }));
    EXPECT_EQ(wanted.size(), 0);

    ASSERT_TRUE(release->isEnabled());
    ask();
    sayYes();
    ASSERT_TRUE(until([&] { return wanted.size() == 1; }));
    EXPECT_EQ(wanted.at(0).at(0).toString(), QStringLiteral("./publish 2.0.0"));
    EXPECT_FALSE(release->isEnabled()) << "one rehearsal, one release";
    const QByteArray show = slurpBytes(QStringLiteral(ANTS_SOURCE_DIR "/src/mainwindow_repo.cpp"));
    EXPECT_TRUE(show.contains("QStringLiteral(\" && /bin/sh -c \")\n                                      + shellQuote(command) + QLatin1Char('\\n'), &started)"));

    rehearse();
    ASSERT_TRUE(release->isEnabled());
    version->setText(QStringLiteral("2.0.1"));
    EXPECT_FALSE(release->isEnabled()) << "that version was not rehearsed";
}

TEST_F(WorkflowRelease, Inv9OnlyWhatWasRehearsed) {
    project(R"({"release":{"rehearse":"true","publish":"./publish"}})");
    // A repository inside the project, which git status does not look into.
    run("mkdir inner && cd inner && git init -q && echo d > d.txt && git add d.txt"
        " && git -c user.name=t -c user.email=t@example.invalid commit -q -m d");
    QSignalSpy wanted(dialog.get(), &WorkflowDialog::releaseRequested);
    for (const char *change : {"echo two >> a.txt", "echo three >> a.txt", "mkdir new && echo b > new/b.txt",
                               "echo more >> new/b.txt", "echo c > new/c.txt",
                               "git checkout -q -b other", "echo d >> inner/d.txt",
                               "commit"}) {
        rehearse();
        ASSERT_TRUE(find<QPushButton>("workflowRelease")->isEnabled()) << said();
        ask();
        // While the question is open.
        if (change == QByteArray("commit")) commitAll("two");
        else run(change);
        sayYes();
        ASSERT_TRUE(until([this] { return said().find("Something changed") != std::string::npos; })) << change;
        EXPECT_FALSE(find<QPushButton>("workflowRelease")->isEnabled());
    }
    EXPECT_EQ(wanted.size(), 0);
}

TEST_F(WorkflowRelease, Inv9NoStateNoRelease) {
    project(R"({"release":{"rehearse":"echo made >> made.txt","publish":"./publish"}})");
    rehearse();
    EXPECT_NE(said().find("changed during the rehearsal"), std::string::npos) << said();
    EXPECT_FALSE(find<QPushButton>("workflowRelease")->isEnabled());
    writeFile(root + "/.git/HEAD", "ref: refs/heads/none\n");
    rehearse();
    EXPECT_NE(said().find("Git could not say"), std::string::npos) << said();
    EXPECT_FALSE(find<QPushButton>("workflowRelease")->isEnabled());
}

TEST_F(WorkflowRelease, Inv9StopAndCloseEndIt) {
    // Neither it nor its helper takes a plain request to stop.
    project(R"~({"release":{"rehearse":"trap '' TERM; (sleep 4; touch \"$STUB_DIR/late\") & touch \"$STUB_DIR/started\"; wait","publish":"./publish"}})~");
    const auto start = [this] {
        QFile::remove(base.path() + "/started");
        find<QPushButton>("workflowRehearse")->click();
        ASSERT_TRUE(until([this] { return QFileInfo::exists(base.path() + "/started"); }));
    };
    start();
    find<QPushButton>("workflowRehearseStop")->click();
    ASSERT_TRUE(until([this] { return find<QPushButton>("workflowRehearse")->isEnabled(); }));
    EXPECT_EQ(said(), "Stopped.");
    EXPECT_FALSE(find<QPushButton>("workflowRelease")->isEnabled());
    // At once, before the command has begun.
    QFile::remove(base.path() + "/started");
    find<QPushButton>("workflowRehearse")->click();
    find<QPushButton>("workflowRehearseStop")->click();
    EXPECT_EQ(said(), "Stopped.");
    QTest::qWait(500);
    EXPECT_FALSE(QFileInfo::exists(base.path() + "/started"));
    start();
    closeWindow();
    QTest::qWait(4500);
    EXPECT_FALSE(QFileInfo::exists(base.path() + "/late"));

    // Closed while git is still being asked.
    open(stub);
    find<QPushButton>("workflowRehearse")->click();
    closeWindow();
    QTest::qWait(500);
}

// What a passed rehearsal leaves running ends with it.
TEST_F(WorkflowRelease, Inv9HelpersEndWithTheRehearsal) {
    project(R"~({"release":{"rehearse":"(sleep 1; touch \"$STUB_DIR/late\") >/dev/null 2>&1 & true","publish":"./publish"}})~");
    rehearse();
    EXPECT_NE(said().find("passed"), std::string::npos) << said();
    QTest::qWait(1500);
    EXPECT_FALSE(QFileInfo::exists(base.path() + "/late"));
}

}  // namespace
