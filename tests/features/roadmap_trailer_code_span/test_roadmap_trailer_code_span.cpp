// Feature-conformance test for ANTS-4504 — a trailer key inside an inline code
// span is a mention, not a declaration.
// Contract and invariant table: tests/features/roadmap_trailer_code_span/spec.md.
//
// Drives RoadmapParse::trailerValuesIn() directly, which is where the guard
// lives, plus one parseBullets() case so the fix is proven at the level a
// consumer actually reads.

#include <gtest/gtest.h>

#include "roadmapparse.h"

#include <QString>
#include <QStringList>

namespace {

// One ants-v1 bullet, with the marker and heading detectRoadmapFormat() needs.
QString doc(const QString &bullet) {
    return QStringLiteral("<!-- ants-roadmap-format: 1 -->\n"
                          "\n"
                          "# Demo — Roadmap\n"
                          "\n"
                          "## Now\n"
                          "\n") + bullet;
}

}  // namespace

// INV-1. The span opens several words ahead of the key, so no fixed-length
// lookbehind can see it. This is the single-line half of ANTS-3808's shape.
TEST(RoadmapTrailerCodeSpan, KeyQuotedLaterInASpanIsNotADeclaration) {
    const auto tv = RoadmapParse::trailerValuesIn(QStringLiteral(
        "  The parser writes `a bullet whose Lanes: core line is an example`\n"
        "  and that example is not a declaration.\n"));
    EXPECT_TRUE(tv.lanes.value.isEmpty())
        << "read a lane out of a code span: " << tv.lanes.value.toStdString();
    EXPECT_TRUE(tv.lanesList.isEmpty());
}

// INV-2. ANTS-3808's real shape: one backticked example carrying TWO keys,
// wrapped by the source across a line break. The second key sits at
// end-of-line preceded by a space, which is what defeats the lookbehinds.
TEST(RoadmapTrailerCodeSpan, KeyInAWrappedSpanIsNotADeclaration) {
    const auto tv = RoadmapParse::trailerValuesIn(QStringLiteral(
        "  The corpus note reads `Kind: fix. Source: in-session-2026-01-01,\n"
        "  found while measuring.` and both keys there are illustration.\n"));
    EXPECT_TRUE(tv.source.value.isEmpty())
        << "read a source out of a wrapped span: "
        << tv.source.value.toStdString();
    EXPECT_TRUE(tv.kind.value.isEmpty())
        << "read a kind out of a wrapped span: " << tv.kind.value.toStdString();
}

// INV-3. The containment claim: quoting a key must not cost the bullet its own
// declaration of that same key, written plainly below.
TEST(RoadmapTrailerCodeSpan, RealDeclarationBesideAQuotedOneStillParses) {
    const auto tv = RoadmapParse::trailerValuesIn(QStringLiteral(
        "  An example of the shape: `Lanes: illustration-only`.\n"
        "  Kind: fix.\n"
        "  Lanes: roadmap.\n"));
    EXPECT_EQ(tv.kind.value, QStringLiteral("fix"));
    ASSERT_EQ(tv.lanesList.size(), 1);
    EXPECT_EQ(tv.lanesList.constFirst(), QStringLiteral("roadmap"));
}

// INV-4. The mask decides WHERE a match is, never WHAT it says: a value
// carrying its own code span is stored verbatim, delimiters included.
TEST(RoadmapTrailerCodeSpan, CapturedValueKeepsItsOwnBackticks) {
    const auto tv = RoadmapParse::trailerValuesIn(QStringLiteral(
        "  Source: in-session-2026-01-01, verifying `rxSource()` on the corpus.\n"));
    EXPECT_EQ(tv.source.value,
              QStringLiteral("in-session-2026-01-01, verifying `rxSource()` "
                             "on the corpus"));
}

// INV-5. A run with no equal-length partner is literal text per CommonMark, so
// one stray backtick must not swallow the tail and silence the real trailers.
TEST(RoadmapTrailerCodeSpan, UnpairedBacktickMasksNothing) {
    const auto tv = RoadmapParse::trailerValuesIn(QStringLiteral(
        "  A sentence with one stray ` backtick in it.\n"
        "  Kind: fix.\n"
        "  Source: in-session-2026-01-01.\n"));
    EXPECT_EQ(tv.kind.value, QStringLiteral("fix"));
    EXPECT_EQ(tv.source.value, QStringLiteral("in-session-2026-01-01"));
}

// INV-5, the multi-backtick half — the pairing is per RUN, so a ``double``
// span is a span, and a lone ``` opens nothing.
TEST(RoadmapTrailerCodeSpan, MultiBacktickRunsPairByLength) {
    const auto quoted = RoadmapParse::trailerValuesIn(QStringLiteral(
        "  Written ``like Kind: doc.`` when the value itself needs a tick.\n"));
    EXPECT_TRUE(quoted.kind.value.isEmpty())
        << "read a kind out of a double-backtick span: "
        << quoted.kind.value.toStdString();

    const auto stray = RoadmapParse::trailerValuesIn(QStringLiteral(
        "  A stray ``` run that closes nowhere.\n"
        "  Kind: fix.\n"));
    EXPECT_EQ(stray.kind.value, QStringLiteral("fix"));
}

// INV-6. A bullet with no backtick at all parses byte-identically. With no
// backtick the mask and the text are the same, so slicing the value from the
// mask is caught by CapturedValueKeepsItsOwnBackticks, not here.
TEST(RoadmapTrailerCodeSpan, PlainBulletParsesUnchanged) {
    const auto recs = RoadmapParse::parseBullets(doc(QStringLiteral(
        "- 📋 [DEMO-0001] **An ordinary bullet.**\n"
        "  Some prose.\n"
        "  Kind: implement.\n"
        "  Source: in-session-2026-01-01.\n"
        "  Lanes: core, roadmap.\n")));
    ASSERT_EQ(recs.size(), 1);
    EXPECT_EQ(recs.constFirst().kind, QStringLiteral("implement"));
    EXPECT_EQ(recs.constFirst().source, QStringLiteral("in-session-2026-01-01"));
    EXPECT_EQ(recs.constFirst().lanes,
              (QStringList{QStringLiteral("core"), QStringLiteral("roadmap")}));
    const auto tv = RoadmapParse::trailerValuesIn(QStringLiteral(
        "  Some prose.\n"
        "  Kind: implement.\n"
        "  Source: in-session-2026-01-01.\n"
        "  Lanes: core, roadmap.\n"));
    EXPECT_EQ(tv.kind.value, QStringLiteral("implement"));
    EXPECT_EQ(tv.source.value, QStringLiteral("in-session-2026-01-01"));
    ASSERT_EQ(tv.lanesList.size(), 2);
    EXPECT_EQ(tv.lanesList.constFirst(), QStringLiteral("core"));
}

// End to end: the same wrapped-span body, read the way a consumer reads it.
TEST(RoadmapTrailerCodeSpan, ParseBulletsDoesNotAdoptAQuotedLane) {
    const auto recs = RoadmapParse::parseBullets(doc(QStringLiteral(
        "- 📋 [DEMO-0002] **A bullet documenting the trailer grammar.**\n"
        "  The note reads `Kind: fix. Lanes: packaging,\n"
        "  release.` and that is an illustration.\n"
        "  Kind: doc.\n")));
    ASSERT_EQ(recs.size(), 1);
    EXPECT_EQ(recs.constFirst().kind, QStringLiteral("doc"))
        << "no trailer was read at all, so the empty lanes prove nothing";
    EXPECT_TRUE(recs.constFirst().lanes.isEmpty())
        << "adopted a lane the bullet never declared";
}

// ANTS-4598 — INV-7. `codeSpans()` paired runs in one forward sweep, so a run
// left over on one line took the OPENER of a balanced line further down as its
// closer. From there the polarity is inverted: what the author quoted reads as
// prose and what they wrote as prose reads as quoted. ANTS-3722's own body,
// reduced: line 1 carries five backticks, and line 3 — which balances on its
// own and quotes four trailer keys — had its first run stolen. Pre-fix this
// read `lanes: ["Source:` trailer below the"]`, a lane the bullet never wrote.
TEST(RoadmapTrailerCodeSpan, AnUnbalancedLineDoesNotUnmaskAQuotedKeyBelowIt) {
    const auto tv = RoadmapParse::trailerValuesIn(QStringLiteral(
        "  `lanes: [\"`/`Source:` trailer below the\"]`. That bullet has none.\n"
        "  The string comes from a sentence that QUOTES the trailer keys:\n"
        "  \"and the `Layman:`/`Kind:`/`Lanes:`/`Source:` trailer below the\".\n"
        "  Kind: fix.\n"));
    EXPECT_TRUE(tv.lanesList.isEmpty())
        << "read a lane out of an inverted mask: "
        << tv.lanesList.join(QLatin1Char('|')).toStdString();
    EXPECT_TRUE(tv.source.value.isEmpty())
        << "read a source out of an inverted mask: "
        << tv.source.value.toStdString();
    EXPECT_TRUE(tv.layman.value.isEmpty())
        << "read a layman out of an inverted mask: "
        << tv.layman.value.toStdString();
    // The one real declaration, written plainly, is still read.
    EXPECT_EQ(tv.kind.value, QStringLiteral("fix"));
}

// ANTS-4598 — INV-8, and the other half of INV-5's claim. INV-5 asserts a
// stray run masks nothing when the body holds no partner for it at all; the
// forward sweep found one the moment ANY later line quoted anything, and the
// span it opened ran over the whole trailer block in between. Measured over
// the machine-global store: this silenced every trailer on ANTS-4077 and the
// layman line on ANTS-2127.
TEST(RoadmapTrailerCodeSpan, AStrayRunDoesNotSwallowTheTrailersBelowIt) {
    const auto tv = RoadmapParse::trailerValuesIn(QStringLiteral(
        "  A stray ` backtick sits in this sentence.\n"
        "  **Layman:** the trailers below still parse.\n"
        "  Kind: doc.\n"
        "  Source: regression-2026-08-20.\n"
        "  Lanes: markdownscan, `docsindex`.\n"));
    EXPECT_EQ(tv.kind.value, QStringLiteral("doc"));
    EXPECT_EQ(tv.source.value, QStringLiteral("regression-2026-08-20"));
    EXPECT_EQ(tv.layman.value,
              QStringLiteral("the trailers below still parse"));
    // INV-4 — the value is sliced from the ORIGINAL body, so the second lane
    // keeps the backticks it was written with.
    EXPECT_EQ(tv.lanesList, (QStringList{QStringLiteral("markdownscan"),
                                         QStringLiteral("`docsindex`")}));
}

// ANTS-4598 — INV-9. The no-regression half: a run INSIDE an already-paired
// span is span content, never a delimiter. The one-pass sweep got this for
// free by resuming at the closing run; pairing within a line first has to say
// it, and a first draft that did not turned the ``` runs quoted here into a
// cross-line opener that swallowed the declarations between them.
TEST(RoadmapTrailerCodeSpan, ARunInsideAPairedSpanIsContentNotADelimiter) {
    const auto tv = RoadmapParse::trailerValuesIn(QStringLiteral(
        "  The pattern `^\\s{0,3}(```|~~~)` is wrong.\n"
        "  Kind: fix.\n"
        "  Lanes: markdownscan.\n"
        "  The fix is `^ {0,3}(```|~~~)` instead.\n"));
    EXPECT_EQ(tv.kind.value, QStringLiteral("fix"));
    EXPECT_EQ(tv.lanesList, (QStringList{QStringLiteral("markdownscan")}));
}

// INV-10 (ANTS-4526). The sibling half of INV-1: a key inside a FENCED block is
// a quoted example too. ANTS-4504 masked inline spans only and said so, on the
// grounds that nothing had measured the fenced case. It has been now — no
// bullet in the machine-global store declares a trailer key only on a fenced
// line — so masking these costs the corpus nothing.
TEST(RoadmapTrailerCodeSpan, KeyInsideAFencedBlockIsNotADeclaration) {
    const auto tv = RoadmapParse::trailerValuesIn(QStringLiteral(
        "  The bullet format looks like this:\n"
        "\n"
        "  ```\n"
        "  Kind: fix.\n"
        "  Lanes: illustration-only.\n"
        "  ```\n"
        "\n"
        "  and that block is an example.\n"));
    EXPECT_TRUE(tv.kind.value.isEmpty())
        << "read a kind out of a fenced block: " << tv.kind.value.toStdString();
    EXPECT_TRUE(tv.lanesList.isEmpty())
        << "read a lane out of a fenced block";
}

// INV-11 (ANTS-4526). A TILDE fence carries no backtick, so the early-out has
// to test for both characters — otherwise the whole body is returned unmasked
// and the block parses as a declaration.
TEST(RoadmapTrailerCodeSpan, KeyInsideATildeFencedBlockIsNotADeclaration) {
    const auto tv = RoadmapParse::trailerValuesIn(QStringLiteral(
        "  Example:\n"
        "\n"
        "  ~~~\n"
        "  Source: illustration-only.\n"
        "  ~~~\n"
        "\n"
        "  end.\n"));
    EXPECT_TRUE(tv.source.value.isEmpty())
        << "read a source out of a tilde-fenced block: "
        << tv.source.value.toStdString();
}

// INV-12 (ANTS-4526). Containment, the fenced twin of INV-3: quoting keys in a
// fence must not cost the bullet its own declarations written plainly below.
// Without this the fix could be "never declare anything" and still pass.
TEST(RoadmapTrailerCodeSpan, RealDeclarationBelowAFencedOneStillParses) {
    const auto tv = RoadmapParse::trailerValuesIn(QStringLiteral(
        "  Shape:\n"
        "\n"
        "  ```\n"
        "  Kind: illustration-only.\n"
        "  ```\n"
        "\n"
        "  Kind: fix.\n"
        "  Lanes: roadmap.\n"));
    EXPECT_EQ(tv.kind.value, QStringLiteral("fix"));
    ASSERT_EQ(tv.lanesList.size(), 1);
    EXPECT_EQ(tv.lanesList.constFirst(), QStringLiteral("roadmap"));
}
