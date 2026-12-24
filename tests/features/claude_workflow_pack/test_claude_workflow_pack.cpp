// ANTS-5570 — the Settings switch that installs the Claude Code workflow pack
// Ants carries. See this folder's spec.md.
//
// A fake claude first on PATH logs each command; HOME and the XDG folders are
// throwaway, so neither the real Claude Code nor the real data folder is
// touched.

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>

#include <unistd.h>

#include <functional>
#include <tuple>
#include <utility>

#include "../../_support/xdg_guard.h"
#include "config.h"
#include "workflowpack.h"

#ifndef ANTS_SOURCE_DIR
#  error "ANTS_SOURCE_DIR compile definition required"
#endif

namespace {

const QString kPlugin = QStringLiteral("ants-workflow@ants-workflow");

bool writeFile(const QString &path, const QByteArray &text) {
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write(text);
    return true;
}

// Throwaway HOME and XDG folders, a fake pack, and a fake claude.
class Box {
public:
    Box() {
        guard.setEnv("HOME", QFile::encodeName(base.path()));
        guard.setEnv("XDG_DATA_HOME", QFile::encodeName(base.path() + "/data"));
        guard.setEnv("XDG_CONFIG_HOME", QFile::encodeName(base.path() + "/config"));
        pack = base.path() + "/share/ants-terminal/claude-workflow";
        writeFile(pack + "/.claude-plugin/marketplace.json", R"({"name":"ants-workflow"})");
        writeFile(pack + "/plugins/ants-workflow/tools/run.sh", "#!/bin/sh\n");
        QFile::setPermissions(pack + "/plugins/ants-workflow/tools/run.sh",
                              QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                  QFileDevice::ExeOwner);
        writeFile(pack + "/plugins/ants-workflow/skeleton/.gitignore", "build/\n");

        log = base.path() + "/claude.log";
        const QString bin = base.path() + "/bin";
        writeFile(bin + "/claude",
            "#!/bin/sh\n"
            "echo \"$*\" >> \"$FAKE_CLAUDE_LOG\"\n"
            "case \"$*\" in \"plugin uninstall\"*) pwd -P >> \"$FAKE_CLAUDE_LOG.cwd\";; esac\n"
            "if [ -n \"$FAKE_CLAUDE_FAIL\" ]; then case \"$*\" in *\"$FAKE_CLAUDE_FAIL\"*) "
            "echo \"failed: $*\" >&2; exit 1;; esac; fi\n"
            "case \"$*\" in\n"
            "  \"plugin marketplace list --json\") printf '%s\\n' \"$FAKE_MKT_JSON\";;\n"
            "  \"plugin list --json\") printf '%s\\n' \"$FAKE_LIST_JSON\";;\n"
            "esac\n"
            "exit 0\n");
        QFile::setPermissions(bin + "/claude", QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                                   QFileDevice::ExeOwner);
        guard.setEnv("PATH", QFile::encodeName(bin) + ":" + qgetenv("PATH"));
        guard.setEnv("FAKE_CLAUDE_LOG", QFile::encodeName(log));
        guard.setEnv("FAKE_CLAUDE_FAIL", "");
        guard.setEnv("FAKE_MKT_JSON", "[]");
        guard.setEnv("FAKE_LIST_JSON", "[]");
    }

    QStringList calls() const {
        QFile f(log);
        if (!f.open(QIODevice::ReadOnly)) return {};
        return QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts);
    }
    void reset() { QFile::remove(log); }
    QString cacheDir() const { return base.path() + "/.claude/plugins/cache/ants-workflow"; }
    // What `marketplace list --json` prints: an ants-workflow marketplace at `at`.
    void listMarketplaceAt(const QString &at) {
        guard.setEnv("FAKE_MKT_JSON",
                     QStringLiteral(R"([{"name":"ants-workflow","installLocation":"%1"}])")
                         .arg(at).toUtf8());
    }

    QTemporaryDir base;
    ants_test::XdgGuard guard;
    QString pack, log;
};

// Runs the switch one way and waits for it: {on afterwards, status}.
std::pair<bool, QString> flip(Config &config, const QStringList &packDirs, bool on) {
    WorkflowPackSwitch sw(&config, packDirs, nullptr);
    QSignalSpy done(&sw, &WorkflowPackSwitch::finished);
    if (on) sw.turnOn();
    else sw.turnOff();
    QElapsedTimer clock;
    clock.start();
    while (done.isEmpty() && clock.elapsed() < 20000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    if (done.isEmpty()) return {!on, QStringLiteral("no finished signal")};
    return {done.first().at(0).toBool(), done.first().at(1).toString()};
}

}  // namespace

TEST(ClaudeWorkflowPack, Inv1OnCopiesAddsAndInstalls) {
    Box box;
    Config config;
    const auto [on, status] = flip(config, {box.pack}, true);
    const QString copy = WorkflowPackSwitch::userCopyDir();
    EXPECT_TRUE(on) << status.toStdString();
    EXPECT_EQ(copy, box.base.path() + "/data/ants-terminal/claude-workflow");
    EXPECT_EQ(box.calls(), (QStringList{"plugin marketplace list --json",
                                        "plugin marketplace add " + copy,
                                        "plugin list --json",
                                        "plugin install " + kPlugin + " --scope user"}));
    EXPECT_TRUE(QFileInfo::exists(copy + "/.claude-plugin/marketplace.json"));
    EXPECT_TRUE(QFileInfo::exists(copy + "/plugins/ants-workflow/skeleton/.gitignore"));
    EXPECT_TRUE(QFileInfo(copy + "/plugins/ants-workflow/tools/run.sh").isExecutable());
    EXPECT_TRUE(config.claudeWorkflowPackEnabled());
}

TEST(ClaudeWorkflowPack, Inv8AFailedCopyKeepsTheLiveOne) {
    if (::geteuid() == 0) GTEST_SKIP() << "root reads a mode-000 file";
    Box box;
    Config config;
    ASSERT_TRUE(flip(config, {box.pack}, true).first);
    const QString copy = WorkflowPackSwitch::userCopyDir();
    box.listMarketplaceAt(copy);
    const QString script = box.pack + "/plugins/ants-workflow/tools/run.sh";
    ASSERT_TRUE(QFile::setPermissions(script, QFileDevice::Permissions()));
    const auto [on, status] = flip(config, {box.pack}, true);
    QFile::setPermissions(script, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    EXPECT_TRUE(status.startsWith("Off")) << status.toStdString();
    EXPECT_TRUE(QFileInfo::exists(copy + "/plugins/ants-workflow/tools/run.sh"));
    EXPECT_FALSE(QFileInfo::exists(copy + ".new"));
}

TEST(ClaudeWorkflowPack, Inv2NoPackRunsNothing) {
    Box box;
    Config config;
    const auto [on, status] = flip(config, {box.base.path() + "/nowhere"}, true);
    EXPECT_FALSE(on);
    EXPECT_TRUE(status.startsWith("Off")) << status.toStdString();
    EXPECT_TRUE(box.calls().isEmpty());
    EXPECT_FALSE(config.claudeWorkflowPackEnabled());
}

TEST(ClaudeWorkflowPack, Inv3AFailingStepStopsThere) {
    Box box;
    Config config;
    // Each failing step: the switch stays off and runs nothing after it.
    const struct { const char *fail; int calls; } steps[] = {
        {"marketplace list", 1}, {"marketplace add", 2}, {"plugin install", 4}};
    for (const auto &step : steps) {
        box.reset();
        box.guard.setEnv("FAKE_CLAUDE_FAIL", step.fail);
        const auto [on, status] = flip(config, {box.pack}, true);
        EXPECT_FALSE(on) << step.fail;
        EXPECT_TRUE(status.startsWith("Off")) << status.toStdString();
        EXPECT_EQ(box.calls().size(), step.calls) << box.calls().join(" | ").toStdString();
        EXPECT_FALSE(config.claudeWorkflowPackEnabled()) << step.fail;
    }
    // A failed add leaves no copy behind.
    box.guard.setEnv("FAKE_CLAUDE_FAIL", "marketplace add");
    flip(config, {box.pack}, true);
    EXPECT_FALSE(QFileInfo::exists(WorkflowPackSwitch::userCopyDir()));
}

TEST(ClaudeWorkflowPack, Inv4OffRemovesOnlyAntsOwnMarketplace) {
    Box box;
    Config config;
    const QString copy = WorkflowPackSwitch::userCopyDir();
    const QString installed = R"([{"id":"ants-workflow@ants-workflow","enabled":true}])";

    // Ants' own (listed at the copy): off removes it, its cache and the copy.
    flip(config, {box.pack}, true);
    QDir().mkpath(box.cacheDir());
    box.reset();
    box.listMarketplaceAt(copy);
    box.guard.setEnv("FAKE_LIST_JSON", installed.toUtf8());
    auto [on, status] = flip(config, {box.pack}, false);
    EXPECT_FALSE(on) << status.toStdString();
    EXPECT_EQ(box.calls(), (QStringList{"plugin list --json",
                                        "plugin uninstall " + kPlugin + " --scope user",
                                        "plugin marketplace list --json",
                                        "plugin marketplace remove ants-workflow"}));
    EXPECT_FALSE(QFileInfo::exists(box.cacheDir()));
    EXPECT_FALSE(QFileInfo::exists(copy));
    EXPECT_FALSE(config.claudeWorkflowPackEnabled());

    // Ants' own, left listed by an earlier run (an add that timed out): on
    // re-copies the pack and refreshes it.
    box.reset();
    box.guard.setEnv("FAKE_LIST_JSON", "[]");
    std::tie(on, status) = flip(config, {box.pack}, true);
    EXPECT_TRUE(on) << status.toStdString();
    EXPECT_EQ(box.calls().value(1), QStringLiteral("plugin marketplace update ants-workflow"));
    EXPECT_TRUE(QFileInfo::exists(copy + "/.claude-plugin/marketplace.json"));
    QDir(copy).removeRecursively();

    // The user's own, elsewhere: refreshed, never copied over, and kept off.
    box.reset();
    box.listMarketplaceAt(box.base.path() + "/elsewhere");
    std::tie(on, status) = flip(config, {box.pack}, true);
    EXPECT_TRUE(on) << status.toStdString();
    EXPECT_EQ(box.calls().value(1), QStringLiteral("plugin marketplace update ants-workflow"));
    EXPECT_FALSE(QFileInfo::exists(copy));

    box.reset();
    QDir().mkpath(box.cacheDir());
    box.guard.setEnv("FAKE_LIST_JSON", installed.toUtf8());
    std::tie(on, status) = flip(config, {box.pack}, false);
    EXPECT_FALSE(on);
    EXPECT_EQ(box.calls(), (QStringList{"plugin list --json",
                                        "plugin uninstall " + kPlugin + " --scope user",
                                        "plugin marketplace list --json"}));
    EXPECT_TRUE(QFileInfo::exists(box.cacheDir()));
}

// INV-6 (ANTS-7971) — claude uninstalls a project or local install only at that
// scope and from that project's folder.
TEST(ClaudeWorkflowPack, Inv6OffUninstallsAtEachListedScope) {
    Box box;
    Config config;
    const QString one = box.base.path() + "/one", two = box.base.path() + "/two";
    ASSERT_TRUE(QDir().mkpath(one) && QDir().mkpath(two));
    const QString entry =
        QStringLiteral(R"({"id":"ants-workflow@ants-workflow","scope":"%1","projectPath":"%2"})");
    box.guard.setEnv("FAKE_LIST_JSON",
        ("[" + entry.arg("project", one) + "," + entry.arg("local", two) + "," +
         entry.arg("local", box.base.path() + "/deleted") +
         R"(,{"id":"ants-workflow@ants-workflow","scope":"user"}])").toUtf8());

    const auto [on, status] = flip(config, {box.pack}, false);
    EXPECT_FALSE(on) << status.toStdString();
    EXPECT_EQ(box.calls(), (QStringList{"plugin list --json",
                                        "plugin uninstall " + kPlugin + " --scope project",
                                        "plugin uninstall " + kPlugin + " --scope local",
                                        "plugin uninstall " + kPlugin + " --scope user",
                                        "plugin marketplace list --json"}));
    QFile cwds(box.log + ".cwd");
    ASSERT_TRUE(cwds.open(QIODevice::ReadOnly));
    EXPECT_EQ(QString::fromUtf8(cwds.readAll()).split('\n').mid(0, 2),
              (QStringList{QDir(one).canonicalPath(), QDir(two).canonicalPath()}));

    // One that fails leaves the switch on and stops there.
    box.reset();
    box.guard.setEnv("FAKE_CLAUDE_FAIL", "--scope local");
    const auto [stillOn, why] = flip(config, {box.pack}, false);
    EXPECT_TRUE(stillOn);
    EXPECT_TRUE(why.startsWith("Still on")) << why.toStdString();
    EXPECT_EQ(box.calls().size(), 3) << box.calls().join(" | ").toStdString();
}

// INV-7 (ANTS-8023) — a project's own install is not the user's.
TEST(ClaudeWorkflowPack, Inv7OnCountsOnlyAUserInstall) {
    Box box;
    Config config;
    const QString project = QStringLiteral(
        R"({"id":"ants-workflow@ants-workflow","enabled":true,"scope":"project","projectPath":"/x"})");

    box.guard.setEnv("FAKE_LIST_JSON", ("[" + project + "]").toUtf8());
    auto [on, status] = flip(config, {box.pack}, true);
    EXPECT_TRUE(on) << status.toStdString();
    EXPECT_EQ(box.calls().last(), "plugin install " + kPlugin + " --scope user");

    // A disabled user install beside it is enabled, at user scope.
    box.reset();
    box.guard.setEnv("FAKE_LIST_JSON",
        ("[" + project +
         R"(,{"id":"ants-workflow@ants-workflow","enabled":false,"scope":"user"}])").toUtf8());
    std::tie(on, status) = flip(config, {box.pack}, true);
    EXPECT_TRUE(on) << status.toStdString();
    EXPECT_EQ(box.calls().last(), "plugin enable " + kPlugin + " --scope user");
}

TEST(ClaudeWorkflowPack, Inv5ShippedPackNamesNoMachineFolder) {
    const QString pack = QStringLiteral(ANTS_SOURCE_DIR "/share/ants-terminal/claude-workflow");
    ASSERT_EQ(WorkflowPackSwitch::findPack({pack}), pack);
    QFile mkt(pack + "/.claude-plugin/marketplace.json");
    ASSERT_TRUE(mkt.open(QIODevice::ReadOnly));
    EXPECT_TRUE(mkt.readAll().contains("\"name\": \"ants-workflow\""));

    const QRegularExpression machine(QStringLiteral("/home/[a-z]|/mnt/[A-Z]"));
    QStringList named;
    int files = 0;
    QDirIterator it(pack, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        QFile f(it.next());
        ++files;
        if (f.open(QIODevice::ReadOnly) &&
            machine.match(QString::fromUtf8(f.readAll())).hasMatch())
            named << QDir(pack).relativeFilePath(f.fileName());
    }
    EXPECT_GT(files, 1);
    EXPECT_TRUE(named.isEmpty()) << named.join(", ").toStdString();
}

// ANTS-8073 — on updates a plugin Claude Code already lists.
TEST(ClaudeWorkflowPack, Ants8073OnUpdatesAListedPlugin) {
    Box box;
    Config config;
    box.guard.setEnv("FAKE_LIST_JSON",
        R"([{"id":"ants-workflow@ants-workflow","enabled":true}])");
    const auto [on, status] = flip(config, {box.pack}, true);
    EXPECT_TRUE(on) << status.toStdString();
    EXPECT_EQ(box.calls().last(), "plugin update " + kPlugin + " --scope user");
}
