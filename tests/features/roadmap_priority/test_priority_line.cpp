// ANTS-8039 — which line is a priority line, and what a trailer strip does with
// one. Contract: spec.md beside this file.
#include "roadmapparse.h"
#include "roadmaprender.h"

#include <gtest/gtest.h>

#include <QString>

using RoadmapParse::Priority;
using RoadmapParse::priorityIn;
using RoadmapParse::PriorityLines;
using RoadmapParse::stripTrailingTrailerLines;
using RoadmapParse::withoutPriorityLines;

TEST(RoadmapPriorityLine, Inv11ReadsOnlyADigitLineOfItsOwn) {
    const struct { const char *body; int band; const char *reason; } kCases[] = {
        {"Priority: 1", 1, ""},
        {"  Priority: 5.  ", 5, ""},
        {"**Priority:** 2.", 2, ""},
        {"Prose.\nPriority: 2 — often met.\nMore.", 2, "often met"},
        {"Priority: 2 - often met", 2, "often met"},
        {"Priority: 2 — is it safe?", 2, "is it safe?"},
        {"Priority: 2.\nPriority: 4 — later wins.", 4, "later wins"},
        {"Priority: LOW", 0, ""},
        {"Priority: medium — rare.", 0, ""},
        {"Priority: 0", 0, ""},
        {"Priority: 6.", 0, ""},
        {"Priority: 12", 0, ""},
        {"Priority: 2.5", 0, ""},
        {"Priority: 1-3", 0, ""},
        {"Priority: 2 of 5", 0, ""},
        {"The Priority: 2 line", 0, ""},
        {"priority: 2", 0, ""},
        {"Priority: 2 — see Kind: fix.", 0, ""},
        {"`Priority: 2`", 0, ""},
        {"```\nPriority: 2\n```", 0, ""},
        {"", 0, ""},
    };
    for (const auto &c : kCases) {
        const Priority p = priorityIn(QString::fromUtf8(c.body));
        EXPECT_EQ(p.band, c.band) << c.body;
        EXPECT_EQ(p.reason, QString::fromUtf8(c.reason)) << c.body;
    }
}

TEST(RoadmapPriorityLine, Inv11RenderedLineReadsBack) {
    for (const Priority &p : {Priority{1, {}}, Priority{3, QStringLiteral("often met")},
                              Priority{4, QStringLiteral("is it safe?")}})
        EXPECT_EQ(priorityIn(RoadmapRender::priorityLine(p)), p)
            << RoadmapRender::priorityLine(p).toStdString();
}

TEST(RoadmapPriorityLine, Inv11LinesComeOut) {
    EXPECT_FALSE(withoutPriorityLines(QStringLiteral("A.\nPriority: 2.\nB.")).has_value());
    EXPECT_FALSE(withoutPriorityLines(QStringLiteral("Priority: 2 — a reason that\nwraps.")).has_value());
    EXPECT_EQ(withoutPriorityLines(QStringLiteral("A.\n\nPriority: 2.")), QStringLiteral("A."));
    EXPECT_EQ(withoutPriorityLines(QStringLiteral("A.\nPriority: LOW.\n")),
              QStringLiteral("A.\nPriority: LOW.\n"));
    // A line that was a paragraph takes one of its two blank lines with it.
    EXPECT_EQ(withoutPriorityLines(QStringLiteral("A.\n\nPriority: 2.\n\nB.")),
              QStringLiteral("A.\n\nB."));
    EXPECT_EQ(withoutPriorityLines(QStringLiteral("A.\nPriority: 2.\nKind: fix.")),
              QStringLiteral("A.\nKind: fix."));
}

TEST(RoadmapPriorityLine, Inv11TrailerStripTakesItOnlyWhenAsked) {
    const QString body = QStringLiteral("Prose.\nKind: fix.\nPriority: 2.\nLanes: a.");
    EXPECT_EQ(stripTrailingTrailerLines(body), QStringLiteral("Prose.\nKind: fix.\nPriority: 2."));
    EXPECT_EQ(stripTrailingTrailerLines(body, PriorityLines::Strip), QStringLiteral("Prose."));
    // A line that is quoted, by a span opened above it or by a fence, is never
    // taken, and does not count as a second declaration.
    const QString span = QStringLiteral("See `the line\nPriority: 2 — often met`");
    EXPECT_EQ(stripTrailingTrailerLines(span, PriorityLines::Strip), span);
    const QString fenced = QStringLiteral("Prose.\n```\nPriority: 2 — often met.\n```");
    EXPECT_EQ(stripTrailingTrailerLines(
                  fenced + QStringLiteral("\nKind: fix.\nPriority: 2 — often met."),
                  PriorityLines::Strip),
              fenced);
    // A trailer value above a priority line does not run into it.
    const auto rec = RoadmapParse::trailerValuesIn(QStringLiteral("Layman: A thing.\nPriority: 2."));
    EXPECT_EQ(rec.layman.value, QStringLiteral("A thing"));
}
