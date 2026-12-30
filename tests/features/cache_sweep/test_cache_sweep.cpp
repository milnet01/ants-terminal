// Contract: spec.md beside this file.

#include "../../_support/xdg_guard.h"
#include "cachesweep.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <gtest/gtest.h>

// INV-1, INV-2
TEST(CacheSweep, OnlyOldRebuildableFilesGo) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_CACHE_HOME", tmp.path().toUtf8());
    const QString base = tmp.path() + QStringLiteral("/ants-terminal/");
    const auto make = [&base](const QString &name, int daysOld) {
        const QString path = base + name;
        QDir().mkpath(QFileInfo(path).path());
        QFile f(path);
        return f.open(QIODevice::WriteOnly) && f.write("{}") == 2 && f.flush()
            && f.setFileTime(QDateTime::currentDateTimeUtc().addDays(-daysOld),
                             QFileDevice::FileModificationTime);
    };
    const QStringList old{QStringLiteral("codebase-index/a.json"), QStringLiteral("docs-index/a.json"),
                          QStringLiteral("ci-report/a.json"), QStringLiteral("ci-report/a.jobs.json"),
                          QStringLiteral("codebase-index/a.json.AbCdEf")};
    for (const QString &name : old) ASSERT_TRUE(make(name, 31)) << name.toStdString();
    ASSERT_TRUE(make(QStringLiteral("codebase-index/b.json"), 29));
    ASSERT_TRUE(make(QStringLiteral("ci-report/a.json.lock"), 400));
    ASSERT_TRUE(make(QStringLiteral("mcp-state/a.json"), 400));

    CacheSweep::sweepDerivedProjectCaches();

    for (const QString &name : old) EXPECT_FALSE(QFile::exists(base + name)) << name.toStdString();
    EXPECT_TRUE(QFile::exists(base + QStringLiteral("codebase-index/b.json")));
    EXPECT_TRUE(QFile::exists(base + QStringLiteral("ci-report/a.json.lock")));
    EXPECT_TRUE(QFile::exists(base + QStringLiteral("mcp-state/a.json")));
}
