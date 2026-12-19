// The roadmap code keeps one copy of each shared rule — see spec.md. ANTS-7417.

#include <QFile>
#include <QFileInfo>
#include <QString>

#include <gtest/gtest.h>

#include "roadmaplinks.h"
#include "roadmapparse.h"
#include "roadmaprender.h"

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

// INV-2
TEST(RoadmapSharedRules, LinkKeysComeFromTheType) {
    const QString s = source("roadmaplinks.cpp");
    ASSERT_FALSE(s.isEmpty());
    EXPECT_FALSE(s.contains(QStringLiteral("\"blocked_by\"")))
        << "keyFor spells a forward key by hand again";
    // The keys toJson reports, as the hand-written list gave them.
    const struct { const char *type; const char *fwd; const char *rev; } rows[] = {
        {"splits-from", "splits_from", "parts"},
        {"blocked-by", "blocked_by", "blocks"},
        {"duplicate-of", "duplicate_of", "duplicated_by"},
        {"supersedes", "supersedes", "superseded_by"},
        {"relates-to", "relates_to", "relates_to"},
        {"specified-by", "specified_by", "specified_by"},
        {"bogus", "", ""}};
    for (const auto &r : rows) {
        const QString t = QString::fromLatin1(r.type);
        EXPECT_EQ(RoadmapLinks::keyFor(t, false), QString::fromLatin1(r.fwd)) << r.type;
        EXPECT_EQ(RoadmapLinks::keyFor(t, true), QString::fromLatin1(r.rev)) << r.type;
    }
    for (const QString &t : RoadmapParse::authoredLinkTypes())
        EXPECT_NE(RoadmapLinks::keyFor(t, true), RoadmapLinks::keyFor(t, false))
            << qPrintable(t) << ": an authored type has no reverse name in keyFor";
}

// INV-3
TEST(RoadmapSharedRules, OneDialectTest) {
    const QString s = source("roadmaprender.cpp") + source("roadmapwrite.cpp")
                    + source("roadmapsource.cpp");
    ASSERT_FALSE(s.isEmpty());
    EXPECT_EQ(s.count(QStringLiteral("== QLatin1String(\"pass-headings\")")), 1)
        << "the pass-headings dialect is tested outside RoadmapRender::isPassHeadings";
    EXPECT_EQ(s.count(QStringLiteral("? passBlockText(")), 1)
        << "an item's emitter is chosen outside RoadmapRender::itemText";
    EXPECT_FALSE(s.contains(QStringLiteral("? RoadmapRender::passBlockText(")))
        << "an item's emitter is chosen outside RoadmapRender::itemText";
    RoadmapStore::ItemWrite it;
    it.id = QStringLiteral("PASS-3-1");
    it.headline = QStringLiteral("A pass");
    it.status = QStringLiteral("planned");
    EXPECT_EQ(RoadmapRender::itemText(it, QStringLiteral("pass-headings")),
              RoadmapRender::passBlockText(it));
    EXPECT_EQ(RoadmapRender::itemText(it, QStringLiteral("ants-v1")),
              RoadmapRender::bulletText(it));
    EXPECT_EQ(RoadmapRender::itemText(it, QString()), RoadmapRender::bulletText(it));
}
