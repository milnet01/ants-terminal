// ANTS-1057 — a project made from a template folder without Claude. See this
// folder's spec.md. HOME, the data folder and git's identity are throwaway.

#include <gtest/gtest.h>

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QProcess>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <filesystem>
#include <memory>
#include <utility>

#include "../../_support/testfiles.h"
#include "../../_support/xdg_guard.h"
#include "config.h"
#include "newprojectdialog.h"
#include "projecttemplate.h"

#ifndef ANTS_MCPD_BIN
#  error "ANTS_MCPD_BIN compile definition required"
#endif

namespace {

using ants_test::slurpBytes;
using ants_test::writeFile;

void makeExecutable(const QString &path) {
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
}

// Throwaway HOME and data folder, a small template with a hook, and a stub
// ants-mcpd that logs its arguments and answers $STUB_REPLY.
class NewProject : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(base.isValid());
        guard.setTestMode(false);
        guard.setEnv("HOME", QFile::encodeName(base.path() + "/home"));
        guard.setEnv("XDG_CONFIG_HOME", QFile::encodeName(base.path() + "/config"));
        guard.setEnv("XDG_DATA_HOME", QFile::encodeName(base.path() + "/data"));
        guard.unsetEnv("CLAUDE_CONFIG_DIR");
        for (const char *who : {"GIT_AUTHOR_NAME", "GIT_COMMITTER_NAME"}) guard.setEnv(who, "Test Person");
        for (const char *mail : {"GIT_AUTHOR_EMAIL", "GIT_COMMITTER_EMAIL"}) guard.setEnv(mail, "test@example.com");
        QDir().mkpath(base.path() + "/home");
        QDir().mkpath(base.path() + "/work");

        log = base.path() + "/mcpd.log";
        stub = base.path() + "/stub-mcpd";
        writeFile(stub, "#!/bin/sh\necho \"$*\" >> \"$STUB_LOG\"\n"
                        "case \"$*\" in *\"$STUB_REFUSES\"*) echo '{\"ok\":false,\"error\":\"no thanks\"}';; "
                        "*) echo '{\"ok\":true}';; esac\n");
        makeExecutable(stub);
        guard.setEnv("STUB_LOG", QFile::encodeName(log));
        guard.setEnv("STUB_REFUSES", "nothing-is-refused");

        tpl = base.path() + "/template";
        writeFile(tpl + "/README.md", "# {{PROJECT_NAME}}\n{{MOTTO}} {{UNKNOWN}} ${{ github.ref }}\n");
        writeFile(tpl + "/.hidden", "{{ID_PREFIX}}-0001 {{PROJECT_NAME_LOWER}}\n");
        writeFile(tpl + "/src/{{PROJECT_NAME}}.txt", "x\n");
        writeFile(tpl + "/image.bin", QByteArray("\0{{PROJECT_NAME}}\xff", 18));
        writeFile(tpl + "/ROADMAP.md", "# Roadmap\n");
        writeFile(tpl + "/.git/config", "not yours\n");
        writeFile(tpl + "/.githooks/pre-commit", "#!/bin/sh\ntouch .git/hook-ran\n");
        makeExecutable(tpl + "/.githooks/pre-commit");
        writeFile(tpl + "/scripts/setup-hooks.sh", "#!/bin/sh\ngit config core.hooksPath .githooks\n");
        makeExecutable(tpl + "/scripts/setup-hooks.sh");
    }

    ProjectTemplate::Request request() const {
        ProjectTemplate::Request r;
        r.templateDir = tpl;
        r.targetDir = base.path() + "/work/Demo";
        r.name = QStringLiteral("Demo");
        r.idPrefix = QStringLiteral("DEMO");
        r.blanks = {{QStringLiteral("MOTTO"), QStringLiteral("{{YEAR}} & | /é")}};
        r.mcpd = stub;
        return r;
    }

    static QByteArray git(const QString &dir, const QStringList &args) {
        QProcess p;
        p.setWorkingDirectory(dir);
        p.start(QStringLiteral("git"), args);
        p.waitForFinished(20000);
        return p.readAllStandardOutput().trimmed();
    }

    QTemporaryDir base;
    ants_test::XdgGuard guard;   // restored before `base` goes
    QString tpl, stub, log;
};

TEST_F(NewProject, Inv1CopiesAndFillsBlanks) {
    const auto r = request();
    const auto made = ProjectTemplate::create(r);
    ASSERT_TRUE(made.error.isEmpty()) << made.error.toStdString();
    EXPECT_EQ(slurpBytes(r.targetDir + "/README.md"),
              QByteArray("# Demo\n{{YEAR}} & | /é {{UNKNOWN}} ${{ github.ref }}\n"));
    EXPECT_EQ(slurpBytes(r.targetDir + "/.hidden"), QByteArray("DEMO-0001 demo\n"));
    EXPECT_TRUE(QFileInfo::exists(r.targetDir + "/src/Demo.txt"));
    EXPECT_EQ(slurpBytes(r.targetDir + "/image.bin"), slurpBytes(tpl + "/image.bin"));
    EXPECT_TRUE(QFileInfo(r.targetDir + "/.githooks/pre-commit").isExecutable());
    EXPECT_FALSE(QFileInfo(r.targetDir + "/README.md").isExecutable());
    EXPECT_FALSE(slurpBytes(r.targetDir + "/.git/config").contains("not yours"));
}

TEST_F(NewProject, Inv1LinksStayLinks) {
    writeFile(base.path() + "/private.txt", "{{MOTTO}} not yours\n");
    ASSERT_TRUE(QFile::link(base.path() + "/private.txt", tpl + "/out.txt"));
    ASSERT_TRUE(QFile::link(QStringLiteral("src"), tpl + "/folder"));
    ASSERT_TRUE(QFile::link(QStringLiteral("gone"), tpl + "/broken"));
    const auto r = request();
    const auto made = ProjectTemplate::create(r);
    ASSERT_TRUE(made.error.isEmpty()) << made.error.toStdString();
    for (const char *name : {"/out.txt", "/folder", "/broken"}) {
        const QFileInfo link(r.targetDir + QLatin1String(name));
        EXPECT_TRUE(link.isSymLink()) << name;
        EXPECT_EQ(std::filesystem::read_symlink(link.filePath().toStdString()),
                  std::filesystem::read_symlink((tpl + QLatin1String(name)).toStdString())) << name;
    }
}

TEST_F(NewProject, Inv2RefusesWhatItWouldSpoil) {
    auto r = request();
    writeFile(r.targetDir + "/.keep", "mine\n");
    EXPECT_TRUE(ProjectTemplate::create(r).error.contains(QStringLiteral("not empty")));
    EXPECT_EQ(QDir(r.targetDir).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
              QStringList{QStringLiteral(".keep")});

    r = request();
    r.targetDir = tpl + "/inside";
    EXPECT_TRUE(ProjectTemplate::create(r).error.contains(QStringLiteral("inside its template")));
    EXPECT_FALSE(QFileInfo::exists(r.targetDir));

    writeFile(tpl + "/{{MOTTO}}/x.txt", "x\n");
    r = request();
    r.targetDir = base.path() + "/work/Escape";
    r.blanks = {{QStringLiteral("MOTTO"), QStringLiteral("../..")}};
    EXPECT_TRUE(ProjectTemplate::create(r).error.contains(QStringLiteral("outside the project")));
    EXPECT_FALSE(QFileInfo::exists(base.path() + "/x.txt"));
    EXPECT_EQ(QDir(base.path() + "/work").entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
              QStringList{QStringLiteral("Demo")}) << "a copy that failed leaves nothing";
}

TEST_F(NewProject, Inv3CommitsWithHooksOn) {
    const auto r = request();
    const auto made = ProjectTemplate::create(r);
    ASSERT_TRUE(made.error.isEmpty() && made.notes.isEmpty())
        << made.error.toStdString() << made.notes.join('\n').toStdString();
    EXPECT_EQ(git(r.targetDir, {"branch", "--show-current"}), QByteArray("main"));
    EXPECT_EQ(git(r.targetDir, {"rev-list", "--count", "HEAD"}), QByteArray("1"));
    EXPECT_EQ(git(r.targetDir, {"status", "--porcelain"}), QByteArray());
    EXPECT_EQ(git(r.targetDir, {"config", "--get", "core.hooksPath"}), QByteArray(".githooks"));
    EXPECT_TRUE(QFileInfo::exists(r.targetDir + "/.git/hook-ran")) << "the commit ran the template's hook";
}

TEST_F(NewProject, Inv3IgnoresAnotherRepositoryInTheEnvironment) {
    const QString other = base.path() + "/other-repo";
    QDir().mkpath(other);
    git(other, {"init", "-q"});
    guard.setEnv("GIT_DIR", QFile::encodeName(other + "/.git"));
    const auto r = request();
    const auto made = ProjectTemplate::create(r);
    guard.unsetEnv("GIT_DIR");
    EXPECT_TRUE(made.notes.isEmpty()) << made.notes.join('\n').toStdString();
    EXPECT_EQ(git(r.targetDir, {"rev-list", "--count", "HEAD"}), QByteArray("1"));
    EXPECT_EQ(git(other, {"rev-list", "--count", "--all"}), QByteArray("0"));
}

TEST_F(NewProject, Inv4RegistersThenCommits) {
    auto r = request();
    ASSERT_TRUE(ProjectTemplate::create(r).notes.isEmpty());
    const QList<QByteArray> calls = slurpBytes(log).trimmed().split('\n');
    ASSERT_EQ(calls.size(), 4) << slurpBytes(log).constData();
    EXPECT_TRUE(calls[0].startsWith("--call project_settings") && calls[0].contains("\"op\":\"init\""));
    EXPECT_TRUE(calls[1].startsWith("--call project_settings") && calls[1].contains("\"prefix\":\"DEMO\""));
    EXPECT_TRUE(calls[2].startsWith("--call roadmap_migrate") && calls[2].contains("\"project_name\":\"Demo\""));
    EXPECT_TRUE(calls[3].startsWith("--call roadmap_log") && calls[3].contains("\"op\":\"render\""));
    for (const QByteArray &call : calls) EXPECT_TRUE(call.contains(QFile::encodeName(r.targetDir)));

    QFile::remove(log);
    guard.setEnv("STUB_REFUSES", "roadmap_migrate");
    r.targetDir = base.path() + "/work/Refused";
    const auto refused = ProjectTemplate::create(r);
    ASSERT_EQ(refused.notes.size(), 1);
    EXPECT_TRUE(refused.notes[0].contains(QStringLiteral("no thanks")));
    EXPECT_EQ(slurpBytes(log).trimmed().split('\n').size(), 3);
    EXPECT_EQ(git(r.targetDir, {"rev-list", "--count", "HEAD"}), QByteArray("1"));

    QFile::remove(log);
    guard.setEnv("STUB_REFUSES", "\"op\":\"init\"");
    writeFile(tpl + "/.ants/project.json", "{}\n");
    r.targetDir = base.path() + "/work/HasSettings";
    EXPECT_TRUE(ProjectTemplate::create(r).notes.isEmpty()) << "the template's own settings are kept";
    EXPECT_EQ(slurpBytes(log).trimmed().split('\n').size(), 3);
    QFile::remove(tpl + "/.ants/project.json");

    QFile::remove(log);
    guard.setEnv("STUB_REFUSES", "nothing-is-refused");
    QFile::remove(tpl + "/ROADMAP.md");
    r.targetDir = base.path() + "/work/NoRoadmap";
    ASSERT_TRUE(ProjectTemplate::create(r).notes.isEmpty());
    EXPECT_EQ(slurpBytes(log).trimmed().split('\n').size(), 2) << "no roadmap, so none is registered";
}

TEST_F(NewProject, Inv5SaysWhenChecksAreOff) {
    auto r = request();
    writeFile(tpl + "/scripts/setup-hooks.sh", "#!/bin/sh\necho broken >&2\nexit 3\n");
    auto notes = ProjectTemplate::create(r).notes;
    ASSERT_EQ(notes.size(), 1);
    EXPECT_TRUE(notes[0].contains(QStringLiteral("checks are off")) && notes[0].contains(QStringLiteral("broken")));

    QFile::setPermissions(tpl + "/scripts/setup-hooks.sh", QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    r.targetDir = base.path() + "/work/NotRunnable";
    notes = ProjectTemplate::create(r).notes;
    ASSERT_EQ(notes.size(), 1);
    EXPECT_TRUE(notes[0].contains(QStringLiteral("set-up script failed"))) << notes[0].toStdString();

    QFile::remove(tpl + "/scripts/setup-hooks.sh");
    r.targetDir = base.path() + "/work/NoScript";
    notes = ProjectTemplate::create(r).notes;
    ASSERT_EQ(notes.size(), 1);
    EXPECT_TRUE(notes[0].contains(QStringLiteral(".githooks")));
}

TEST_F(NewProject, Inv5StuckStepIsStoppedWhole) {
    writeFile(tpl + "/scripts/setup-hooks.sh", "#!/bin/sh\n(sleep 1; touch late) &\nsleep 30\n");
    auto r = request();
    r.stepTimeoutMs = 400;
    r.mcpd.clear();
    const auto made = ProjectTemplate::create(r);
    ASSERT_FALSE(made.notes.isEmpty());
    EXPECT_TRUE(made.notes[0].contains(QStringLiteral("too long"))) << made.notes[0].toStdString();
    QTest::qWait(1200);
    EXPECT_FALSE(QFileInfo::exists(r.targetDir + "/late")) << "what the script started is stopped too";
}

TEST_F(NewProject, Inv6BlanksNamesAndPrefixes) {
    QString error;
    EXPECT_EQ(ProjectTemplate::blanksToAsk(tpl, &error),
              (QStringList{QStringLiteral("MOTTO"), QStringLiteral("UNKNOWN")}));
    EXPECT_TRUE(error.isEmpty());
    const QString other = base.path() + "/other";
    QDir().mkpath(other);
    EXPECT_TRUE(ProjectTemplate::blanksToAsk(other, &error).isEmpty());
    EXPECT_FALSE(error.isEmpty()) << "a folder with no files";
    for (int i = 0; i <= ProjectTemplate::kMaxFiles; ++i)
        writeFile(other + QStringLiteral("/%1").arg(i), "");
    error.clear();
    ProjectTemplate::blanksToAsk(other, &error);
    EXPECT_FALSE(error.isEmpty()) << "too many files";
    const QString heavy = base.path() + "/heavy";
    writeFile(heavy + "/a.bin", "x");
    ASSERT_TRUE(QFile::resize(heavy + "/a.bin", ProjectTemplate::kMaxBytes + 1));
    error.clear();
    ProjectTemplate::blanksToAsk(heavy, &error);
    EXPECT_FALSE(error.isEmpty()) << "too many bytes";

    for (const char *good : {"Demo", "My App", "café-2", "x", "a.b_c"})
        EXPECT_TRUE(ProjectTemplate::nameProblem(QString::fromUtf8(good)).isEmpty()) << good;
    for (const char *bad : {"", ".hidden", "-x", "a/b", "..", "tail ", "a\nb", "$(x)"})
        EXPECT_FALSE(ProjectTemplate::nameProblem(QString::fromUtf8(bad)).isEmpty()) << bad;
    for (const char *good : {"DEMO", "A", "2D", "a_b-c"})
        EXPECT_TRUE(ProjectTemplate::prefixProblem(QString::fromUtf8(good)).isEmpty()) << good;
    for (const char *bad : {"", "_FINB", "1234", "ABCDEFGHIJKLMNOPQ", "A B"})
        EXPECT_FALSE(ProjectTemplate::prefixProblem(QString::fromUtf8(bad)).isEmpty()) << bad;
    const QList<std::pair<QString, QString>> suggested = {
        {"LocalWebServer", "LWS"}, {"finbreak", "FINB"}, {"My App", "MA"},
        {"ABCDEFGHI", "ABCDEF"},   {"x", "X"},           {"2048", ""}};
    for (const auto &[name, prefix] : suggested)
        EXPECT_EQ(ProjectTemplate::suggestedPrefix(name), prefix) << name.toStdString();
}

TEST_F(NewProject, Inv7ShippedStarterProjectWorks) {
    const auto known = ProjectTemplate::known({QStringLiteral(ANTS_SOURCE_DIR "/share/ants-terminal/claude-workflow")});
    ASSERT_EQ(known.size(), 1);
    auto r = request();
    r.templateDir = known[0].dir;
    r.mcpd = QStringLiteral(ANTS_MCPD_BIN);
    // Not under /tmp: roadmap_migrate refuses a project there.
    QTemporaryDir durable(QDir::currentPath() + "/new-project-XXXXXX");
    ASSERT_TRUE(durable.isValid());
    r.targetDir = durable.path() + "/Demo";
    QString error;
    r.blanks.clear();
    for (const QString &blank : ProjectTemplate::blanksToAsk(r.templateDir, &error))
        r.blanks.insert(blank, QStringLiteral("Test Person"));
    const auto made = ProjectTemplate::create(r);
    EXPECT_TRUE(made.error.isEmpty() && made.notes.isEmpty())
        << made.error.toStdString() << made.notes.join('\n').toStdString();
    EXPECT_EQ(git(r.targetDir, {"rev-list", "--count", "HEAD"}), QByteArray("1"));
    EXPECT_EQ(git(r.targetDir, {"status", "--porcelain"}), QByteArray());
    EXPECT_TRUE(slurpBytes(r.targetDir + "/.ants/project.json").contains("DEMO"));
    EXPECT_TRUE(QFileInfo::exists(base.path() + "/data/ants-terminal/roadmap.sqlite"));
}

// The window over the fixture's template, with every process it runs a stub.
class NewProjectWindow : public NewProject {
protected:
    void SetUp() override {
        NewProject::SetUp();
        config = std::make_unique<Config>();
        config->setNewProjectTemplate(tpl);
        dialog = std::make_unique<NewProjectDialog>(config.get(), NewProjectDialog::Options{{}, stub});
        dialog->setParentFolder(base.path() + "/work");
        ready = std::make_unique<QSignalSpy>(dialog.get(), &NewProjectDialog::projectReady);
        dialog->show();
    }
    template <typename W> W *find(const char *name) const {
        W *w = dialog->findChild<W *>(QLatin1String(name));
        EXPECT_NE(w, nullptr) << name;
        return w;
    }
    QString status() const { return find<QLabel>("newProjectStatus")->text(); }

    std::unique_ptr<Config> config;
    std::unique_ptr<NewProjectDialog> dialog;
    std::unique_ptr<QSignalSpy> ready;
};

TEST_F(NewProjectWindow, Inv8WindowAsksForWhatIsMissing) {
    for (const auto *label : dialog->findChildren<QLabel *>())
        EXPECT_TRUE(!label->text().contains(QLatin1Char('&')) || label->buddy()) << label->text().toStdString();
    auto *createButton = find<QPushButton>("newProjectCreate");
    EXPECT_FALSE(createButton->isEnabled());
    find<QLineEdit>("newProjectName")->setText(QStringLiteral("DemoApp"));
    EXPECT_EQ(find<QLineEdit>("newProjectPrefix")->text(), QStringLiteral("DA"));
    EXPECT_FALSE(createButton->isEnabled());
    EXPECT_TRUE(status().contains(QStringLiteral("Motto"))) << status().toStdString();
    find<QLineEdit>("newProjectBlank_MOTTO")->setText(QStringLiteral("m"));
    find<QLineEdit>("newProjectBlank_UNKNOWN")->setText(QStringLiteral("u"));
    EXPECT_TRUE(createButton->isEnabled()) << status().toStdString();

    auto *prefix = find<QLineEdit>("newProjectPrefix");
    prefix->setText(QStringLiteral("_X"));
    EXPECT_FALSE(createButton->isEnabled());
    prefix->setText(QStringLiteral("MINE"));
    emit prefix->textEdited(prefix->text());
    find<QLineEdit>("newProjectName")->setText(QStringLiteral("Demo"));
    EXPECT_EQ(prefix->text(), QStringLiteral("MINE")) << "a typed prefix is kept";

    writeFile(base.path() + "/work/Taken/.hidden", "x\n");
    find<QLineEdit>("newProjectName")->setText(QStringLiteral("Taken"));
    EXPECT_FALSE(createButton->isEnabled()) << "a folder holding only a hidden file is not empty";
    find<QLineEdit>("newProjectName")->setText(QStringLiteral("Demo"));

    createButton->click();
    dialog->close();
    dialog->reject();
    EXPECT_TRUE(dialog->isVisible()) << "neither the close button nor Esc works while it is made";
    ASSERT_TRUE(ready->wait(30000)) << status().toStdString();
    EXPECT_EQ(ready->size(), 1);
    EXPECT_EQ(ready->at(0).at(0).toString(), base.path() + "/work/Demo");
    EXPECT_TRUE(ready->at(0).at(1).toBool());
    EXPECT_FALSE(dialog->isVisible());
    EXPECT_TRUE(slurpBytes(base.path() + "/work/Demo/.hidden").startsWith("MINE-0001"));
}

TEST_F(NewProjectWindow, Inv8EmptyFolder) {
    auto *templates = find<QComboBox>("newProjectTemplate");
    templates->setCurrentIndex(templates->findData(QStringLiteral("empty")));
    EXPECT_EQ(dialog->findChild<QLineEdit *>(QStringLiteral("newProjectBlank_MOTTO")), nullptr);
    EXPECT_FALSE(find<QLineEdit>("newProjectPrefix")->isVisible());
    find<QLineEdit>("newProjectName")->setText(QStringLiteral("Plain"));
    find<QCheckBox>("newProjectStartClaude")->setChecked(false);
    find<QPushButton>("newProjectCreate")->click();
    ASSERT_TRUE(ready->wait(30000)) << status().toStdString();
    EXPECT_FALSE(ready->at(0).at(1).toBool());
    EXPECT_TRUE(QDir(base.path() + "/work/Plain").isEmpty(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot));
}

TEST_F(NewProjectWindow, Inv9NotesAreShownBeforeOpening) {
    guard.setEnv("STUB_REFUSES", "project_settings");
    find<QLineEdit>("newProjectName")->setText(QStringLiteral("Demo"));
    for (const char *blank : {"newProjectBlank_MOTTO", "newProjectBlank_UNKNOWN"})
        find<QLineEdit>(blank)->setText(QStringLiteral("x"));
    auto *createButton = find<QPushButton>("newProjectCreate");
    createButton->click();
    for (int i = 0; i < 300 && !createButton->isEnabled(); ++i) QTest::qWait(100);
    EXPECT_TRUE(dialog->isVisible());
    EXPECT_EQ(ready->size(), 0);
    EXPECT_TRUE(status().contains(QStringLiteral("no thanks"))) << status().toStdString();
    createButton->click();
    EXPECT_EQ(ready->size(), 1);
}

}  // namespace
