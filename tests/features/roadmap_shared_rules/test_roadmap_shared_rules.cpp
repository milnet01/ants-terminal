// The roadmap code keeps one copy of each shared rule — see spec.md. ANTS-7417.

#include <QFile>
#include <QFileInfo>
#include <QString>

#include <gtest/gtest.h>

namespace {

QString source(const char *rel) {
    QFile f(QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
            + QStringLiteral("/../../../src/") + QString::fromUtf8(rel));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    return QString::fromUtf8(f.readAll());
}

}  // namespace

// INV-1
TEST(RoadmapSharedRules, OnePassDesignatorPattern) {
    const QString s = source("roadmapparse.cpp") + source("passheadingwrite.cpp")
                    + source("remotecontrol_roadmap_query.cpp");
    ASSERT_FALSE(s.isEmpty());
    EXPECT_EQ(s.count(QStringLiteral("[A-Za-z][A-Za-z0-9]*")), 1)
        << "a pass designator pattern is spelled outside passDesignatorRegex() again";
}
