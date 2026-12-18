// Cold-eyes and indie-review share one copy of each partition rule — see
// spec.md. ANTS-7401.

#include "coldeyesengine.h"
#include "indiereviewengine.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <gtest/gtest.h>

namespace {

QString source(const char *rel) {
    QFile f(QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
            + QStringLiteral("/../../../src/") + QString::fromUtf8(rel));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    return QString::fromUtf8(f.readAll());
}

bool writeRel(const QString &root, const QString &rel, const QByteArray &body) {
    const QString abs = root + QLatin1Char('/') + rel;
    QDir().mkpath(QFileInfo(abs).absolutePath());
    QFile f(abs);
    return f.open(QIODevice::WriteOnly) && f.write(body) == body.size();
}

// One kept entry, then one of each kind both readers must drop.
const char kEntries[] =
    "[\"docs/kept.md\",\"/etc/passwd\",\"../outside.md\","
    "\"docs/../../etc/passwd\",\".git/config\",\".git\"]";

}  // namespace

// INV-1
TEST(ReviewOverrideSharedRules, BothReadersDropTheSameEntries) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();
    ASSERT_TRUE(writeRel(root, "docs/kept.md", "# kept\n"));
    ASSERT_TRUE(writeRel(root, ".git/config", "[core]\n"));
    ASSERT_TRUE(writeRel(root, ".cold-eyes/partition.json",
        QByteArray("{\"version\":1,\"lanes\":[{\"name\":\"l\",\"summary\":\"s\","
                   "\"doc_paths\":") + kEntries + "}]}"));
    ASSERT_TRUE(writeRel(root, ".indie-review/partition.json",
        QByteArray("{\"version\":1,\"lanes\":[{\"name\":\"l\",\"summary\":\"s\","
                   "\"sourcePaths\":") + kEntries + "}]}"));

    const auto cold = ColdEyesEngine::derivePartition(root);
    ASSERT_EQ(cold.overridePath, QStringLiteral(".cold-eyes/partition.json"))
        << cold.overrideWarning.toStdString();
    ASSERT_EQ(cold.lanes.size(), 1);
    EXPECT_EQ(cold.lanes[0].docPaths, QStringList{QStringLiteral("docs/kept.md")})
        << "cold-eyes kept: " << cold.lanes[0].docPaths.join(", ").toStdString();

    const auto indie = IndieReviewEngine::derivePartition(root);
    ASSERT_EQ(indie.size(), 1);
    EXPECT_EQ(indie[0].sourcePaths, QStringList{QStringLiteral("docs/kept.md")})
        << "indie-review kept: " << indie[0].sourcePaths.join(", ").toStdString();

    EXPECT_TRUE(source("coldeyesengine.cpp")
                    .contains(QStringLiteral("PathValidation::isSafeOverrideEntry(")));
    EXPECT_TRUE(source("indiereviewengine.cpp")
                    .contains(QStringLiteral("PathValidation::isSafeOverrideEntry(")));
}

// INV-2
TEST(ReviewOverrideSharedRules, OneLaneCountCap) {
    const QString s = source("indiereviewengine.cpp");
    ASSERT_FALSE(s.isEmpty());
    EXPECT_EQ(s.count(QStringLiteral("kLaneCountCap = 5000;")), 1);
    EXPECT_FALSE(s.contains(QStringLiteral("kCountCap = 5000")))
        << "a lane count declares its own cap again";
    EXPECT_FALSE(s.contains(QStringLiteral("&files, 5000)")))
        << "laneLineCount passes a bare 5000 again";
}

// INV-3
TEST(ReviewOverrideSharedRules, OneStandardsWalk) {
    const QString cold = source("coldeyesengine.cpp");
    ASSERT_FALSE(cold.isEmpty());
    EXPECT_FALSE(cold.contains(QStringLiteral("standardsNameRegex()")))
        << "cold-eyes walks docs/ for standards by name itself again";
    EXPECT_TRUE(cold.contains(
        QStringLiteral("ProjectLayoutEngine::standardsByNameFallback(")));
}
