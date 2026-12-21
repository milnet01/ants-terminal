// The roadmap code keeps one copy of each shared rule — see spec.md. ANTS-7417.

#include <QFile>
#include <QFileInfo>
#include <QString>

#include <gtest/gtest.h>

#include "roadmapindex.h"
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
                    + source("remotecontrol_roadmap_shared.cpp");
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

// INV-4
TEST(RoadmapSharedRules, OneSectionWalk) {
    const QString parse = source("roadmapparse.cpp");
    const QString dialog = source("roadmapdialog.cpp");
    const QString index = source("roadmapindex.cpp");
    ASSERT_FALSE(parse.isEmpty() || dialog.isEmpty() || index.isEmpty());
    EXPECT_FALSE(parse.contains(QStringLiteral("uniqueSlug(")))
        << "a bullet parser slugs sections outside RoadmapIndex::SectionWalk again";
    EXPECT_FALSE(parse.contains(QStringLiteral("quotedLineMask(")))
        << "a bullet parser skips quoted lines outside RoadmapIndex::SectionWalk again";
    EXPECT_FALSE(dialog.contains(QStringLiteral("uniqueSlug(seen, text)")))
        << "headingSlugsInWalkOrder slugs sections outside RoadmapIndex::SectionWalk again";
    EXPECT_FALSE(index.contains(QStringLiteral("if (quoted[i])")))
        << "buildIndex walks sections outside RoadmapIndex::SectionWalk again";

    const QStringList lines = QStringLiteral(
        "# Title\n## A\n```\n## Fenced\n```\n### A\n## B\n#### Pass 1.1 x\n").split('\n');
    RoadmapIndex::SectionWalk walk(lines);
    EXPECT_TRUE(walk.heading().isEmpty());
    EXPECT_EQ(walk.level(), 0);
    QStringList slugs;
    for (int i = 0; i < lines.size(); ++i) {
        const int level = walk.step(i);
        if (i == 3) {
            EXPECT_EQ(level, -1) << "a fenced heading is quoted";
        }
        if (RoadmapIndex::isSectionLevel(level)) slugs << walk.slug();
    }
    EXPECT_EQ(walk.heading(), QStringLiteral("B")) << "an H4 is not a section";
    EXPECT_EQ(walk.level(), 2);
    QStringList indexed;
    for (const RoadmapIndex::Section &s : RoadmapIndex::buildIndex(lines.join('\n')))
        indexed << s.slug;
    EXPECT_EQ(slugs, indexed);
    EXPECT_EQ(slugs.size(), 3);
    EXPECT_NE(slugs.at(0), slugs.at(1)) << "a repeated heading gets its own slug";
}

// INV-5
TEST(RoadmapSharedRules, OneDialectLookup) {
    const QString s = source("roadmapwrite.cpp") + source("roadmapsource.cpp");
    ASSERT_FALSE(s.isEmpty());
    EXPECT_FALSE(s.contains(QStringLiteral("->sourceFormat;")))
        << "a project's dialect is read outside RoadmapRender::dialectOf again";
}

// INV-6
TEST(RoadmapSharedRules, OneTrailerKeyList) {
    const QString s = source("roadmapparse.cpp");
    ASSERT_FALSE(s.isEmpty());
    EXPECT_FALSE(s.contains(QStringLiteral("Kind|")))
        << "a pattern spells the trailer keys by hand again, not trailerKeyAlternation()";
    EXPECT_FALSE(s.contains(QStringLiteral("|Evidence")))
        << "a pattern spells the trailer keys by hand again, not trailerKeyAlternation()";
}

// INV-8
TEST(RoadmapSharedRules, FileHeadOrder) {
    const QString mark = QStringLiteral("<!-- ants-roadmap-id-high-water: ANTS=7 -->");
    const QStringList live = RoadmapRender::assembleFile(
        QStringLiteral("## Section"), {false, false, true, mark}).split('\n');
    ASSERT_GE(live.size(), 4);
    EXPECT_TRUE(live.at(0).contains(RoadmapParse::kFormatMarkerName)) << "marker first";
    EXPECT_EQ(live.at(1), RoadmapRender::generatedNotice()) << "notice under the marker";
    EXPECT_EQ(live.at(2), mark) << "id mark under the notice";
    EXPECT_TRUE(live.last().isEmpty()) << "the file ends in a newline";

    const QString archive = RoadmapRender::assembleFile(
        QStringLiteral("## Section"), {false, false, false, mark});
    EXPECT_FALSE(archive.contains(mark)) << "an archive carries no id mark";

    const QStringList pass = RoadmapRender::assembleFile(
        QStringLiteral("#### Pass 1.1 x"), {true, false, true, mark}).split('\n');
    EXPECT_EQ(pass.at(0), RoadmapRender::generatedNotice()) << "notice at the top";
    EXPECT_FALSE(pass.join('\n').contains(RoadmapParse::kFormatMarkerName));
    EXPECT_FALSE(pass.join('\n').contains(mark));
}

// INV-7
TEST(RoadmapSharedRules, OneHeadWindowScan) {
    const QString s = source("roadmaprender.cpp") + source("roadmapparse.cpp");
    ASSERT_FALSE(s.isEmpty());
    EXPECT_EQ(s.count(QStringLiteral("kGeneratedNoticeWindow, int(lines.size())")), 1)
        << "a file's head is scanned outside RoadmapParse::headLineWith again";
    const QStringList head = QStringLiteral("a\nb\nc\nd\ne\nneedle\nneedle").split('\n');
    EXPECT_EQ(RoadmapParse::headLineWith(head, QLatin1String("needle")),
              RoadmapParse::kGeneratedNoticeWindow - 1);
    EXPECT_EQ(RoadmapParse::headLineWith(head, QLatin1String("c")), 2);
    const QStringList late = QStringLiteral("a\nb\nc\nd\ne\nf\nneedle").split('\n');
    EXPECT_EQ(RoadmapParse::headLineWith(late, QLatin1String("needle")), -1)
        << "a line past the window is not the head";
    EXPECT_EQ(RoadmapParse::headLineWith(QStringList(), QLatin1String("x")), -1);
}

// INV-9
TEST(RoadmapSharedRules, DialogStatusGlyphsComeFromTheParser) {
    const QString s = source("roadmapdialog.cpp");
    ASSERT_FALSE(s.isEmpty());
    for (const char *glyph : {"✅", "🚧", "📋", "💭", "🚫"}) {
        const QString g = QString::fromUtf8(glyph);
        EXPECT_FALSE(s.contains(QStringLiteral("QStringLiteral(\"") + g))
            << glyph << " is typed into roadmapdialog.cpp code, not read from kEmoji*";
        EXPECT_FALSE(s.contains(QStringLiteral("[-*] ") + g))
            << glyph << " is typed into a roadmapdialog.cpp pattern, not read from kEmoji*";
    }
}

// INV-10
TEST(RoadmapSharedRules, DialogBlameWalkUsesTheBlockEnd) {
    const QString s = source("roadmapdialog.cpp");
    ASSERT_FALSE(s.isEmpty());
    EXPECT_FALSE(s.contains(QStringLiteral("int peek")))
        << "lastTouchFromBlame walks a bullet's block by hand, not with bulletBlockEnd";
}

// INV-11
TEST(RoadmapSharedRules, OneTabTable) {
    const QString s = source("roadmapdialog.cpp");
    ASSERT_FALSE(s.isEmpty());
    EXPECT_FALSE(s.contains(QStringLiteral("addTab(tr(\"")))
        << "a tab is added by hand, not from kTabs";
    EXPECT_FALSE(s.contains(QStringLiteral("Preset order[]")))
        << "the tab click maps index to preset outside kTabs";
    EXPECT_FALSE(s.contains(QStringLiteral("const int idx = static_cast<int>(p);")))
        << "applyPreset maps preset to tab index outside kTabs";
}
