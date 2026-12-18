// roadmap_log keeps one copy of each shared rule — see spec.md. ANTS-7400.

#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QString>

#include <gtest/gtest.h>

namespace {

QString source(const char *rel) {
    QFile f(QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
            + QStringLiteral("/../../../src/") + QString::fromUtf8(rel));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    return QString::fromUtf8(f.readAll());
}

// Both roadmap_log translation units, concatenated.
QString logSources() {
    return source("remotecontrol_roadmap_log.cpp")
         + source("remotecontrol_roadmap_log_batch.cpp");
}

}  // namespace

// INV-1
TEST(RoadmapLogSharedRules, OneBatchCap) {
    const QString s = logSources();
    ASSERT_FALSE(s.isEmpty());
    EXPECT_FALSE(s.contains(QRegularExpression(QStringLiteral("size\\(\\) > 500\\b"))))
        << "a batch limit is a literal again, not kRlBatchCap";
    EXPECT_TRUE(source("remotecontrol_internal.h")
                    .contains(QStringLiteral("constexpr qsizetype kRlBatchCap = 500;")));
}

// INV-2
TEST(RoadmapLogSharedRules, OneCounterPath) {
    const QString s = logSources();
    ASSERT_FALSE(s.isEmpty());
    EXPECT_FALSE(s.contains(QStringLiteral("QStringLiteral(\".roadmap-counter\")")))
        << "roadmap_log builds the counter path by hand again";
    EXPECT_EQ(source("roadmapfoldin.cpp").count(QStringLiteral("\".roadmap-counter\")")), 1)
        << "roadmapfoldin.cpp joins the counter name outside counterPathIn()";
}

// INV-3
TEST(RoadmapLogSharedRules, OneWriteTargetBlock) {
    const QString s = logSources();
    ASSERT_FALSE(s.isEmpty());
    EXPECT_FALSE(s.contains(QStringLiteral("roadmapWriteTarget(callerCanonical")))
        << "a write op resolves its target without writeTargetOrRefusal()";
    EXPECT_FALSE(s.contains(QStringLiteral("rcRoadmapSourceRefused(")))
        << "a write op maps the read refusal itself again";
    EXPECT_TRUE(s.contains(QStringLiteral("writeTargetOrRefusal(")));
}

// INV-4
TEST(RoadmapLogSharedRules, FlipAntsV1SuggestionsUseTheHelper) {
    const QString s = source("remotecontrol_roadmap_log.cpp");
    ASSERT_FALSE(s.isEmpty());
    EXPECT_TRUE(s.contains(QStringLiteral(
        "rlFileSuggestions(v1bullets, v1matches, locId, locHeadline)")))
        << "flip's ants-v1 path builds its suggestions inline again";
}

// INV-5
TEST(RoadmapLogSharedRules, OneTrailerNameList) {
    const QString parse = source("roadmapparse.cpp");
    ASSERT_FALSE(parse.isEmpty());
    EXPECT_FALSE(parse.contains(QStringLiteral("QStringLiteral(\"Evidence:\")")))
        << "lineBeginsTrailerDecl spells the trailer keys by hand again";
    EXPECT_TRUE(source("remotecontrol_roadmap_log.cpp")
                    .contains(QStringLiteral("kEditable = RoadmapParse::trailerFields();")))
        << "amend_field keeps its own list of trailer names again";
}

// INV-6
TEST(RoadmapLogSharedRules, OneTakenIdFloor) {
    const QString s = logSources();
    ASSERT_FALSE(s.isEmpty());
    EXPECT_EQ(s.count(QStringLiteral("->allocationFloor(")), 1)
        << "the store floor is taken outside rlTakenIdFloor()";
    EXPECT_EQ(s.count(QStringLiteral("::corpusHighWater(")), 1)
        << "the corpus floor is taken outside rlTakenIdFloor()";
    EXPECT_EQ(s.count(QStringLiteral("rlTakenIdFloor(")), 3)   // definition + two callers
        << "op:append or op:append_batch no longer takes the shared floor";
}
