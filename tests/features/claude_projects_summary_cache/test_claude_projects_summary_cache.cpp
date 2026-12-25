// ANTS-5092 — the Projects dialog reads a lazily loaded session summary
// once. See tests/features/claude_projects_summary_cache/spec.md.

#include <gtest/gtest.h>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QComboBox>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QLocale>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QThread>
#include <QTreeWidget>

#include <cstdlib>
#include <utime.h>

#include "../../_support/xdg_guard.h"
#include "claudeintegration.h"
#include "claudeprojects.h"
#include "config.h"

namespace {

bool writeSession(const QString &path, const QString &cwd, const QString &text,
                  qint64 mtimeSec) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write(QStringLiteral(
        R"({"type":"user","cwd":"%1","message":{"role":"user","content":"%2"}})"
        "\n").arg(cwd, text).toUtf8());
    f.close();
    struct utimbuf t{};
    t.actime = t.modtime = static_cast<time_t>(mtimeSec);
    return ::utime(QFile::encodeName(path).constData(), &t) == 0;
}

void selectOnly(QTreeWidget *tree, QTreeWidgetItem *item) {
    tree->clearSelection();
    item->setSelected(true);
}

// ANTS-7343 — the dialog loads on workers; deliver their results.
template <typename Done>
bool waitFor(Done done) {
    const QDeadlineTimer deadline(5000);
    while (!done() && !deadline.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    return done();
}

struct Trees {
    QTreeWidget *projects = nullptr;
    QTreeWidget *sessions = nullptr;
};

// The trees are told apart by their first header label. Waits for the
// project list to load.
Trees treesOf(ClaudeProjectsDialog &dlg) {
    Trees t;
    for (QTreeWidget *w : dlg.findChildren<QTreeWidget *>()) {
        const QString head = w->headerItem()->text(0);
        if (head == QStringLiteral("Project")) t.projects = w;
        if (head == QStringLiteral("Summary")) t.sessions = w;
    }
    if (t.projects)
        waitFor([&] { return t.projects->topLevelItemCount() > 0 &&
                             t.projects->topLevelItem(0)->flags() != Qt::NoItemFlags; });
    return t;
}

}  // namespace

// INV-1
TEST(ClaudeProjectsSummaryCache, Inv1LazySummaryIsKept) {
    QTemporaryDir home;
    ASSERT_TRUE(home.isValid());
    ants_test::XdgGuard envGuard;
    envGuard.setEnv("HOME", home.path().toLocal8Bit());

    const QString cwd = home.path() + QStringLiteral("/proj");
    ASSERT_TRUE(QDir().mkpath(cwd));
    const QString dir = home.path() + QStringLiteral("/.claude/projects/") +
                        ClaudeIntegration::encodeProjectPath(cwd);
    ASSERT_TRUE(QDir().mkpath(dir));
    // Newest first: session 1 is the newest, session 6 the oldest, so
    // discoverProjects preloads 1..5 and leaves 6 to the dialog.
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    QString sixth;
    for (int i = 1; i <= 6; ++i) {
        const QString path = dir + QStringLiteral("/s%1.jsonl").arg(i);
        ASSERT_TRUE(writeSession(path, cwd, QStringLiteral("hello %1").arg(i),
                                 now - i * 60));
        if (i == 6) sixth = path;
    }

    ClaudeIntegration ci;
    // The sixth is the one the preload leaves to the dialog.
    const auto found = ClaudeIntegration::discoverProjects();
    ASSERT_EQ(found.size(), 1);
    ASSERT_EQ(found[0].sessions.size(), 6);
    ASSERT_TRUE(found[0].sessions[5].firstMessage.isEmpty());
    ASSERT_FALSE(found[0].sessions[5].summaryLoaded);
    Config cfg;
    ClaudeProjectsDialog dlg(&ci, &cfg);
    const auto [projects, sessions] = treesOf(dlg);
    ASSERT_TRUE(projects && sessions);
    ASSERT_EQ(projects->topLevelItemCount(), 1);

    selectOnly(projects, projects->topLevelItem(0));
    ASSERT_EQ(sessions->topLevelItemCount(), 6);
    ASSERT_TRUE(waitFor([&] {
        return sessions->topLevelItem(5)->text(0) == QStringLiteral("hello 6");
    })) << sessions->topLevelItem(5)->text(0).toStdString();

    ASSERT_TRUE(QFile::remove(sixth));
    projects->clearSelection();
    selectOnly(projects, projects->topLevelItem(0));
    ASSERT_EQ(sessions->topLevelItemCount(), 6);
    EXPECT_EQ(sessions->topLevelItem(5)->text(0), QStringLiteral("hello 6"))
        << "INV-1: the summary was re-read from disk";
}

// INV-2 (ANTS-5887)
TEST(ClaudeProjectsSummaryCache, Inv2PreloadedEmptySummaryIsKept) {
    QTemporaryDir home;
    ASSERT_TRUE(home.isValid());
    ants_test::XdgGuard envGuard;
    envGuard.setEnv("HOME", home.path().toLocal8Bit());

    const QString cwd = home.path() + QStringLiteral("/proj");
    ASSERT_TRUE(QDir().mkpath(cwd));
    const QString dir = home.path() + QStringLiteral("/.claude/projects/") +
                        ClaudeIntegration::encodeProjectPath(cwd);
    ASSERT_TRUE(QDir().mkpath(dir));
    const QString path = dir + QStringLiteral("/s1.jsonl");
    {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(QStringLiteral(R"({"type":"summary","cwd":"%1"})" "\n").arg(cwd).toUtf8());
    }

    ClaudeIntegration ci;
    Config cfg;
    ClaudeProjectsDialog dlg(&ci, &cfg);
    const auto [projects, sessions] = treesOf(dlg);
    ASSERT_TRUE(projects && sessions);
    ASSERT_EQ(projects->topLevelItemCount(), 1);

    ASSERT_TRUE(writeSession(path, cwd, QStringLiteral("late"),
                             QDateTime::currentSecsSinceEpoch()));
    selectOnly(projects, projects->topLevelItem(0));
    ASSERT_EQ(sessions->topLevelItemCount(), 1);
    waitFor([] { return false; });   // let any summary load land
    EXPECT_EQ(sessions->topLevelItem(0)->text(0), QStringLiteral("(empty session)"))
        << "INV-2: the preloaded empty summary was read again";
}

// INV-3 (ANTS-7884)
TEST(ClaudeProjectsSummaryCache, Inv3ListIsSortedAsChosen) {
    // The order must not depend on the machine's language: the C locale, as on
    // a system with none set, compares letters and digits one by one.
    const QLocale machine;
    QLocale::setDefault(QLocale::c());
    const auto restore = qScopeGuard([&machine] { QLocale::setDefault(machine); });
    QTemporaryDir home;
    ASSERT_TRUE(home.isValid());
    ants_test::XdgGuard envGuard;
    envGuard.setEnv("HOME", home.path().toLocal8Bit());
    envGuard.setEnv("XDG_CONFIG_HOME", (home.path() + QStringLiteral("/config")).toLocal8Bit());

    // Name order: Alpha, beta, gamma 2, gamma 10. Newest first: beta,
    // gamma 10, Alpha, gamma 2.
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const QList<std::pair<QString, int>> ages{{QStringLiteral("gamma 2"), 400},
                                              {QStringLiteral("beta"), 100},
                                              {QStringLiteral("gamma 10"), 200},
                                              {QStringLiteral("Alpha"), 300}};
    for (const auto &[name, age] : ages) {
        const QString cwd = home.path() + QLatin1Char('/') + name;
        ASSERT_TRUE(QDir().mkpath(cwd));
        const QString dir = home.path() + QStringLiteral("/.claude/projects/") +
                            ClaudeIntegration::encodeProjectPath(cwd);
        ASSERT_TRUE(QDir().mkpath(dir));
        ASSERT_TRUE(writeSession(dir + QStringLiteral("/s1.jsonl"), cwd, name, now - age));
    }
    const auto names = [](const QTreeWidget *tree) {
        QStringList out;
        for (int i = 0; i < tree->topLevelItemCount(); ++i) out << tree->topLevelItem(i)->text(0);
        return out;
    };
    const QStringList byName{QStringLiteral("Alpha"), QStringLiteral("beta"),
                             QStringLiteral("gamma 2"), QStringLiteral("gamma 10")};
    const QStringList byUse{QStringLiteral("beta"), QStringLiteral("gamma 10"),
                            QStringLiteral("Alpha"), QStringLiteral("gamma 2")};
    ClaudeIntegration ci;
    {
        Config cfg;
        ClaudeProjectsDialog dlg(&ci, &cfg);
        const Trees t = treesOf(dlg);
        ASSERT_TRUE(t.projects);
        EXPECT_EQ(names(t.projects), byName) << "the default order";

        selectOnly(t.projects, t.projects->topLevelItem(2));
        QComboBox *sort = nullptr;
        for (QComboBox *c : dlg.findChildren<QComboBox *>())
            if (c->findData(QStringLiteral("recent")) >= 0) sort = c;
        ASSERT_TRUE(sort);
        const int recent = sort->findData(QStringLiteral("recent"));
        sort->setCurrentIndex(recent);
        emit sort->activated(recent);
        EXPECT_EQ(names(t.projects), byUse);
        ASSERT_EQ(t.projects->selectedItems().size(), 1) << "the selection was lost";
        EXPECT_EQ(t.projects->selectedItems().first()->text(0), QStringLiteral("gamma 2"));
    }
    Config cfg;
    EXPECT_EQ(cfg.claudeProjectSort(), QStringLiteral("recent"));
    cfg.setClaudeProjectSort(QStringLiteral("size"));
    EXPECT_EQ(cfg.claudeProjectSort(), QStringLiteral("recent")) << "an unknown order was stored";
    ClaudeProjectsDialog again(&ci, &cfg);
    const Trees t = treesOf(again);
    ASSERT_TRUE(t.projects);
    EXPECT_EQ(names(t.projects), byUse) << "the choice was not kept";
}
