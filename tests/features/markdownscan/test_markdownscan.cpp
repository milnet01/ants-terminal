// markdownscan — shared CommonMark fence primitives, conformance test.
// See spec.md for the full contract (ANTS-3603).

#include "markdownscan.h"

#include <QChar>
#include <QElapsedTimer>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QVector>

#include <gtest/gtest.h>

#include <algorithm>
#include <limits>

using MarkdownScan::CodeSpan;
using MarkdownScan::codeSpans;
using MarkdownScan::fenceMask;
using MarkdownScan::fenceOpenerChar;
using MarkdownScan::fenceRe;

namespace {

// codeSpans over an unfenced document — the common shape in these fixtures.
QVector<CodeSpan> spansOf(const QStringList &lines) {
    return codeSpans(lines, fenceMask(lines));
}

}  // namespace

// INV-1 — fence opener recognition: 0–3 leading spaces, space-only indent.
TEST(MarkdownScanFence, OpenerCharIndentRule) {
    EXPECT_EQ(fenceOpenerChar(QStringLiteral("```")), QLatin1Char('`'));
    EXPECT_EQ(fenceOpenerChar(QStringLiteral(" ```")), QLatin1Char('`'));
    EXPECT_EQ(fenceOpenerChar(QStringLiteral("  ```")), QLatin1Char('`'));
    EXPECT_EQ(fenceOpenerChar(QStringLiteral("   ```")), QLatin1Char('`'));
    EXPECT_EQ(fenceOpenerChar(QStringLiteral("~~~")), QLatin1Char('~'));
    EXPECT_EQ(fenceOpenerChar(QStringLiteral("```cpp")), QLatin1Char('`'));  // info string
    // 4 leading spaces = indented code, NOT a fence opener.
    EXPECT_TRUE(fenceOpenerChar(QStringLiteral("    ```")).isNull());
    // A tab must not open a fence (ANTS-3598).
    EXPECT_TRUE(fenceOpenerChar(QStringLiteral("\t```")).isNull());
    // Not a fence at all.
    EXPECT_TRUE(fenceOpenerChar(QStringLiteral("plain prose")).isNull());
    EXPECT_TRUE(fenceOpenerChar(QStringLiteral("``")).isNull());  // only two ticks
}

// INV-2 / INV-5 — opener + body + closer masked true; prose false; size matches.
TEST(MarkdownScanFence, MasksFencedBlock) {
    const QStringList lines{
        QStringLiteral("before"),   // 0 false
        QStringLiteral("```cpp"),   // 1 true  (opener)
        QStringLiteral("int x;"),   // 2 true  (body)
        QStringLiteral("```"),      // 3 true  (closer)
        QStringLiteral("after"),    // 4 false
    };
    const QVector<bool> mask = fenceMask(lines);
    ASSERT_EQ(mask.size(), lines.size());
    const QVector<bool> want{false, true, true, true, false};
    EXPECT_EQ(mask, want);
}

// INV-3 — a ``` block is not closed by a ~~~ line; the ~~~ line is body.
TEST(MarkdownScanFence, MismatchedCloserDoesNotClose) {
    const QStringList lines{
        QStringLiteral("```"),      // 0 true  (opener, backtick)
        QStringLiteral("~~~"),      // 1 true  (body — wrong char, does not close)
        QStringLiteral("still in"), // 2 true  (body)
        QStringLiteral("```"),      // 3 true  (matching closer)
        QStringLiteral("out"),      // 4 false
    };
    const QVector<bool> mask = fenceMask(lines);
    const QVector<bool> want{true, true, true, true, false};
    EXPECT_EQ(mask, want);

    // And the other way round: a ~~~ block is not closed by a ``` line.
    const QStringList tildes{
        QStringLiteral("~~~"),      // 0 true  (opener, tilde)
        QStringLiteral("```"),      // 1 true  (body)
        QStringLiteral("still in"), // 2 true
        QStringLiteral("~~~"),      // 3 true  (matching closer)
        QStringLiteral("out"),      // 4 false
    };
    EXPECT_EQ(fenceMask(tildes), want);
}

// INV-4 — an unterminated fence masks true to end-of-input.
TEST(MarkdownScanFence, UnterminatedFenceMasksToEnd) {
    const QStringList lines{
        QStringLiteral("prose"),    // 0 false
        QStringLiteral("~~~"),      // 1 true  (opener, never closed)
        QStringLiteral("body a"),   // 2 true
        QStringLiteral("body b"),   // 3 true
    };
    const QVector<bool> mask = fenceMask(lines);
    const QVector<bool> want{false, true, true, true};
    EXPECT_EQ(mask, want);
}

// INV-5 — empty input yields an empty mask (no crash).
TEST(MarkdownScanFence, EmptyInput) {
    EXPECT_TRUE(fenceMask(QStringList{}).isEmpty());
}

// INV-6 (ANTS-3638) — fenceOpenerChar hand-scans rather than matching
// fenceRe(), because its indent limit varies. fenceRe() is still the written
// statement of the top-level rule, so pin the two together: at the default
// limit they must agree on every line, or one can drift without the other.
TEST(MarkdownScanFence, HandScanAgreesWithFenceReAtDefaultIndent) {
    const QStringList lines{
        QStringLiteral("```"),        QStringLiteral(" ~~~lua"),
        QStringLiteral("   ```cpp"),  QStringLiteral("    ```"),
        QStringLiteral("\t~~~"),      QStringLiteral("``"),
        QStringLiteral("~~"),         QStringLiteral(""),
        QStringLiteral("prose ```"),  QStringLiteral("  \\```cpp"),
        // ANTS-3655 — the info-string rule is part of the written statement
        // too, so fenceRe() must reject these alongside the hand-scan.
        QStringLiteral("```` ``` ````"), QStringLiteral("````"),
        QStringLiteral("~~~ `x` "),
    };
    for (const QString &l : lines) {
        const auto m = fenceRe().match(l);
        const QChar got = fenceOpenerChar(l);
        EXPECT_EQ(m.hasMatch(), !got.isNull()) << l.toStdString();
        if (m.hasMatch()) {
            EXPECT_EQ(got, m.captured(1).at(0)) << l.toStdString();
        }
    }
}

// INV-8 (ANTS-3655) — a BACKTICK fence's info string may not contain a
// backtick (CommonMark § 4.5), so a line that is really a multi-backtick
// inline code span opens no fence. Pre-fix the rule stopped at
// `^ {0,3}(```|~~~)`, so ```` ```` ``` ```` ```` read as an opener that never
// closed and masked the rest of the document true.
TEST(MarkdownScanFence, BacktickInfoStringMayNotContainABacktick) {
    // A 4-backtick inline span quoting a 3-backtick run — a paragraph.
    EXPECT_TRUE(fenceOpenerChar(QStringLiteral("```` ``` ````")).isNull());
    EXPECT_TRUE(fenceOpenerChar(QStringLiteral("``` `x` ```")).isNull());
    // A bare run of any length ≥ 3 is still an opener, info string or not.
    EXPECT_EQ(fenceOpenerChar(QStringLiteral("````")), QLatin1Char('`'));
    EXPECT_EQ(fenceOpenerChar(QStringLiteral("```cpp")), QLatin1Char('`'));
    // Tilde fences are unaffected: their info string may contain backticks.
    EXPECT_EQ(fenceOpenerChar(QStringLiteral("~~~ `x` ")), QLatin1Char('~'));
}

// INV-8 — the document-level consequence, which is what made this load-bearing:
// a spec that documents fence syntax by example must stay readable past the
// example. docs/specs/ANTS-3653-citation-scan-path-line-grammar.md writes exactly this line.
TEST(MarkdownScanFence, FourBacktickSpanLeavesTheRestOfTheDocVisible) {
    const QStringList lines{
        QStringLiteral("prose"),
        QStringLiteral("  ```` ``` ```` at line 4 with a citation at line 9"),
        QStringLiteral("# heading"),
        QStringLiteral("more prose"),
    };
    const QVector<bool> want{false, false, false, false};
    EXPECT_EQ(fenceMask(lines), want);
}

// INV-7 (ANTS-3638) — a fence nested in a list item opens. CommonMark
// re-bases the item's content at the marker's content column, so the 4-space
// indent here is 2 past the column and still within the 3-space allowance.
// Pre-fix the fence never opened and `[x](gone.md)` was scanned as prose.
TEST(MarkdownScanFence, ListNestedFenceOpens) {
    const QStringList lines{
        QStringLiteral("- item text"),        // 0 false
        QStringLiteral(""),                   // 1 false
        QStringLiteral("    ```cpp"),         // 2 true  (opener, col 2 + 2)
        QStringLiteral("    [x](gone.md)"),   // 3 true  (body — sample, not a link)
        QStringLiteral("    ```"),            // 4 true  (closer)
        QStringLiteral(""),                   // 5 false
        QStringLiteral("after"),              // 6 false
    };
    const QVector<bool> want{false, false, true, true, true, false, false};
    EXPECT_EQ(fenceMask(lines), want);
}

// INV-7 converse — leaving the list restores the top-level 3-space limit, so
// an indented block after the list is NOT read as a fence. Without this the
// widening would be unbounded and could swallow the rest of a document.
TEST(MarkdownScanFence, IndentAllowanceResetsAfterTheList) {
    const QStringList lines{
        QStringLiteral("  - nested item"),  // 0 false (content col 4)
        QStringLiteral("      ```"),        // 1 true  (opener, col 4 + 2)
        QStringLiteral("      body"),       // 2 true
        QStringLiteral("      ```"),        // 3 true  (closer)
        QStringLiteral("top-level prose"),  // 4 false — pops the container
        QStringLiteral("    ```"),          // 5 false — 4 spaces, no container
        QStringLiteral("still prose"),      // 6 false
    };
    const QVector<bool> want{false, true, true, true, false, false, false};
    EXPECT_EQ(fenceMask(lines), want);
}

// INV-9 (ANTS-3649) — the fenceMask overload reports an unterminated opener's
// 1-based line, and -1 when the document's fences all close. The fact is not
// recoverable from the mask: a doc ending in a closed block and a doc ending
// inside an unclosed one both end in a run of `true`.
TEST(MarkdownScanFence, UnterminatedOpenerLineReported) {
    int opener = 0;
    const QStringList unclosed{
        QStringLiteral("prose"),
        QStringLiteral("```cpp"),   // line 2, never closed
        QStringLiteral("body"),
    };
    EXPECT_EQ(fenceMask(unclosed, &opener), (QVector<bool>{false, true, true}));
    EXPECT_EQ(opener, 2);

    // Closed — including the case that makes a mask-derived rule wrong: the
    // closer is the document's FINAL line, so the mask still ends in `true`.
    const QStringList closed{
        QStringLiteral("prose"),
        QStringLiteral("```cpp"),
        QStringLiteral("body"),
        QStringLiteral("```"),
    };
    opener = 0;
    EXPECT_EQ(fenceMask(closed, &opener),
              (QVector<bool>{false, true, true, true}));
    EXPECT_EQ(opener, -1);

    // Only the OUTERMOST unclosed opener is reported: a ~~~ line inside an
    // open ``` block is body text, not a second opener.
    const QStringList nested{
        QStringLiteral("```"),      // line 1, never closed
        QStringLiteral("~~~"),      // body
        QStringLiteral("body"),
    };
    opener = 0;
    fenceMask(nested, &opener);
    EXPECT_EQ(opener, 1);

    // A null pointer is accepted (the 1-argument overload's behaviour).
    EXPECT_EQ(fenceMask(unclosed, nullptr), fenceMask(unclosed));
    EXPECT_TRUE(fenceMask(QStringList{}, &opener).isEmpty());
    EXPECT_EQ(opener, -1);
}

// INV-10 (ANTS-3649) — codeSpans locates an inline span's CONTENT bounds plus
// its delimiter run length, so the opening run starts at startCol - delimLen
// and the closing run ends at endCol + delimLen. A content-only struct cannot
// express that for a multi-backtick span, and the consumers' anchor windows
// measure from the delimiter columns.
TEST(MarkdownScanSpans, ContentBoundsAndDelimiterLength) {
    const QStringList one{QStringLiteral("a `code` b")};
    //                     0123456789 — ` at 2, content [3,7), ` at 7
    const auto s1 = spansOf(one);
    ASSERT_EQ(s1.size(), 1);
    EXPECT_EQ(s1[0].startLine, 0);
    EXPECT_EQ(s1[0].startCol, 3);
    EXPECT_EQ(s1[0].endLine, 0);
    EXPECT_EQ(s1[0].endCol, 7);
    EXPECT_EQ(s1[0].delimLen, 1);

    // Double-backtick span quoting a single backtick — delimLen 2, and the
    // inner backtick does NOT close it (CommonMark's equal-run rule).
    const QStringList two{QStringLiteral("x ``a`b`` y")};
    //                     0123456789 — `` at 2-3, content [4,7), `` at 7-8
    const auto s2 = spansOf(two);
    ASSERT_EQ(s2.size(), 1);
    EXPECT_EQ(s2[0].startCol, 4);
    EXPECT_EQ(s2[0].endCol, 7);
    EXPECT_EQ(s2[0].delimLen, 2);
    EXPECT_EQ(two.at(0).mid(s2[0].startCol, s2[0].endCol - s2[0].startCol),
              QStringLiteral("a`b"));

    // Two spans on one line are two spans; scanning resumes past the closer.
    const auto s3 = spansOf(QStringList{QStringLiteral("`a` and `b`")});
    ASSERT_EQ(s3.size(), 2);
    EXPECT_EQ(s3[0].startCol, 1);
    EXPECT_EQ(s3[1].startCol, 9);
}

// INV-10 — content is returned VERBATIM. CommonMark's one-space strip is the
// consumer's job: a caller matching an identifier is unaffected by it, while a
// caller testing "fills the span" applies it.
TEST(MarkdownScanSpans, ContentIsVerbatim) {
    const QStringList lines{QStringLiteral("see ` :45 ` here")};
    const auto s = spansOf(lines);
    ASSERT_EQ(s.size(), 1);
    EXPECT_EQ(lines.at(0).mid(s[0].startCol, s[0].endCol - s[0].startCol),
              QStringLiteral(" :45 "));
}

// INV-11 (ANTS-3649) — the scan is whole-document: a span may cross a newline
// (CommonMark § 6.1), and a per-line pass leaves its tail exposed. This is the
// live docs/specs/ANTS-1150-ui-chrome-state-persistence-phase.md:197-198 shape that ANTS-3635(a) fixed.
TEST(MarkdownScanSpans, SpanCrossesANewline) {
    const QStringList lines{
        QStringLiteral("a `x"),     // ` at col 2, content starts col 3
        QStringLiteral("y` b"),     // ` at col 1, content ends col 1
    };
    const auto s = spansOf(lines);
    ASSERT_EQ(s.size(), 1);
    EXPECT_EQ(s[0].startLine, 0);
    EXPECT_EQ(s[0].startCol, 3);
    EXPECT_EQ(s[0].startCol - s[0].delimLen, 2);  // the opening delimiter
    EXPECT_EQ(s[0].endLine, 1);
    EXPECT_EQ(s[0].endCol, 1);
    EXPECT_EQ(s[0].delimLen, 1);
}

// INV-11 — the forward search for a closer stops at a blank line and at a
// fence line: an inline span crosses neither. The rule decides where a span
// ENDS, which is what the consumers' "fills a whole span" branches on, so a
// genuinely boundary-free whole-document scan would change their counts.
TEST(MarkdownScanSpans, ForwardSearchStopsAtBlankAndFenceLines) {
    EXPECT_TRUE(spansOf(QStringList{QStringLiteral("a `x"),
                                    QStringLiteral(""),
                                    QStringLiteral("y` b")}).isEmpty());
    EXPECT_TRUE(spansOf(QStringList{QStringLiteral("a `x"),
                                    QStringLiteral("```"),
                                    QStringLiteral("```"),
                                    QStringLiteral("y` b")}).isEmpty());
}

// INV-11 — an UNMATCHED run is literal text per CommonMark and yields no span,
// so one stray backtick cannot swallow the rest of the document; and spans
// inside a fenced block are not spans at all (the fence mask wins).
TEST(MarkdownScanSpans, UnmatchedRunAndFencedSpans) {
    EXPECT_TRUE(spansOf(QStringList{QStringLiteral("a stray ` backtick")})
                    .isEmpty());
    EXPECT_TRUE(spansOf(QStringList{QStringLiteral("```"),
                                    QStringLiteral("`code`"),
                                    QStringLiteral("```")}).isEmpty());
    // A run of 3 with no equal-length partner: the ``` here is inline text,
    // not a fence (it is mid-line), and nothing closes it.
    EXPECT_TRUE(spansOf(QStringList{QStringLiteral("a ```x` b")}).isEmpty());
}

// ANTS-6634 — pass 2's boundary test is computed once per line. Before, a
// stray backtick above a large boundary-free block (a GFM table has no blank
// lines) re-scanned every line up to each later run: about 4×10^8 line tests
// for this 20 000-row table, seconds of work. Now it is linear. The verdict
// is unchanged: the stray run pairs with nothing.
TEST(MarkdownScanSpans, StrayBacktickAboveALargeTableIsLinear) {
    constexpr int kRows = 20000;
    QStringList lines{QStringLiteral("a stray ` backtick above the table")};
    lines.reserve(kRows + 1);
    for (int i = 0; i < kRows; ++i) lines << QStringLiteral("| `x` | y |");

    // Timed against its parts (see the ANTS-7079 note below), not a budget.
    const auto fastestMs = [](const QStringList &doc, QVector<CodeSpan> *spans) {
        const QVector<bool> mask = fenceMask(doc);
        qint64 best = std::numeric_limits<qint64>::max();
        for (int run = 0; run < 3; ++run) {
            QElapsedTimer clock;
            clock.start();
            *spans = codeSpans(doc, mask);
            best = std::min(best, clock.elapsed());
        }
        return best;
    };
    QVector<CodeSpan> spans;
    const qint64 strayMs = fastestMs(lines.mid(0, 1), &spans);
    const qint64 tableMs = fastestMs(lines.mid(1), &spans);
    const qint64 ms = fastestMs(lines, &spans);

    ASSERT_EQ(spans.size(), kRows);
    EXPECT_EQ(spans.first().startLine, 1) << "the stray run opened a span";
    EXPECT_LT(ms, 2 * (strayMs + tableMs) + 50)
        << "codeSpans took " << ms << " ms; the table alone " << tableMs << " ms";
}

// ANTS-6988 — pass 2 finds each opener's closer by length. Before, every
// unpaired run walked every later run to the boundary: these 4 000 runs of
// distinct lengths above a 50 000-row table cost about 4 * 10^8 steps. The
// verdict is unchanged: the unpaired runs pair with nothing.
//
// ANTS-7079 — timed against its two halves, the runs alone and the table
// alone, not against a fixed budget: an ASan build ran the linear scan forty
// times slower than Release. Linear code costs about the sum of the halves;
// the old walk multiplied them. Each timing keeps its fastest of three runs.
TEST(MarkdownScanSpans, ManyUnpairedRunsOfMixedLengthAreNotQuadratic) {
    constexpr int kStrays = 4000;
    constexpr int kRows = 50000;
    QStringList strays;
    strays.reserve(kStrays);
    for (int i = 0; i < kStrays; ++i)
        strays << QStringLiteral("a ") + QString(i + 2, QLatin1Char('`')) + QStringLiteral(" b");
    QStringList table;
    table.reserve(kRows);
    for (int i = 0; i < kRows; ++i) table << QStringLiteral("| `x` | y |");
    const QStringList lines = strays + table;

    const auto fastestMs = [](const QStringList &doc, QVector<CodeSpan> *spans) {
        const QVector<bool> fence = fenceMask(doc);
        qint64 best = std::numeric_limits<qint64>::max();
        for (int run = 0; run < 3; ++run) {
            QElapsedTimer clock;
            clock.start();
            *spans = codeSpans(doc, fence);
            best = std::min(best, clock.elapsed());
        }
        return best;
    };
    QVector<CodeSpan> spans;
    const qint64 straysMs = fastestMs(strays, &spans);
    const qint64 tableMs = fastestMs(table, &spans);
    const qint64 ms = fastestMs(lines, &spans);

    ASSERT_EQ(spans.size(), kRows);
    EXPECT_EQ(spans.first().startLine, kStrays) << "an unpaired run opened a span";
    EXPECT_LT(ms, 2 * (straysMs + tableMs) + 50)
        << "codeSpans took " << ms << " ms; the runs alone " << straysMs
        << " ms, the table alone " << tableMs << " ms";
}

// ANTS-3740 — headings(): the ATX collector hoisted out of
// ReadRegion::resolveSection when cold_eyes_brief became its second consumer.
// Level, slug and body span are all published to a reviewer, so all three are
// contract.
TEST(MarkdownScanHeadings, LevelsSlugsAndSpans) {
    const QStringList doc{
        QStringLiteral("# Title"),            // 1
        QStringLiteral("prose"),              // 2
        QStringLiteral("## 2. Surface"),      // 3
        QStringLiteral("### 2.1 a_b"),        // 4
        QStringLiteral("body"),               // 5
        QStringLiteral("## 3. Tests"),        // 6
        QStringLiteral("tail"),               // 7
    };
    const auto h = MarkdownScan::headings(doc);
    ASSERT_EQ(h.size(), 4);

    // The H1 owns the whole document; an H2 stops at the next H2 and OWNS its
    // deeper subsections.
    EXPECT_EQ(h[0].level, 1);
    EXPECT_EQ(h[0].line, 1);
    EXPECT_EQ(h[0].endLine, 7);
    EXPECT_EQ(h[1].text, QStringLiteral("2. Surface"));
    EXPECT_EQ(h[1].line, 3);
    EXPECT_EQ(h[1].endLine, 5);
    EXPECT_EQ(h[2].level, 3);
    EXPECT_EQ(h[2].endLine, 5);
    EXPECT_EQ(h[3].line, 6);
    EXPECT_EQ(h[3].endLine, 7);

    // Slug: lowercase, every run of non-alphanumerics to one '-', trimmed.
    // An underscore is a dash here — this is read_region's key, NOT a GitHub
    // anchor (DocIntegrity::gfmSlug keeps the underscore).
    EXPECT_EQ(h[2].slug, QStringLiteral("2-1-a-b"));
    EXPECT_EQ(MarkdownScan::headingSlug(QStringLiteral("4.2 Emission model")),
              QStringLiteral("4-2-emission-model"));
    // Idempotent: the slug of a slug is itself, so a caller may pass either.
    EXPECT_EQ(MarkdownScan::headingSlug(QStringLiteral("4-2-emission-model")),
              QStringLiteral("4-2-emission-model"));
    EXPECT_TRUE(MarkdownScan::headingSlug(QStringLiteral("   ")).isEmpty());
}

// ANTS-3740 / ANTS-3674 — a '#' inside a fenced block is not a heading, and a
// 4-backtick inline span that DEMONSTRATES a fence is not an opener. Both bit
// read_region's hand-rolled tracker; both would now publish phantom sections.
TEST(MarkdownScanHeadings, FenceAwareness) {
    const auto fenced = MarkdownScan::headings(QStringList{
        QStringLiteral("# Real"),
        QStringLiteral("```"),
        QStringLiteral("# Fenced"),
        QStringLiteral("```"),
        QStringLiteral("## Also real"),
    });
    ASSERT_EQ(fenced.size(), 2);
    EXPECT_EQ(fenced[0].text, QStringLiteral("Real"));
    EXPECT_EQ(fenced[1].text, QStringLiteral("Also real"));

    // INV-14 — a quoted heading inside a fence is sample text too.
    EXPECT_TRUE(MarkdownScan::headings(QStringList{
        QStringLiteral("```"),
        QStringLiteral("> ## Quoted sample"),
        QStringLiteral("```"),
    }).isEmpty());

    // A 4-backtick inline span is a paragraph, so the heading after it stays
    // visible (the ANTS-3674 defect made every later heading invisible).
    const auto teaches = MarkdownScan::headings(QStringList{
        QStringLiteral("Use ```` ```cpp ```` to open a block."),
        QStringLiteral("## Still found"),
    });
    ASSERT_EQ(teaches.size(), 1);
    EXPECT_EQ(teaches[0].text, QStringLiteral("Still found"));
}

// ANTS-3740, ANTS-6275 — atxHeading is CommonMark's ATX rule, shared by every
// doc checker: up to three leading spaces, a 1-6 '#' run, then a space, a tab
// or the end of the line. A closing '#' run after a space is not text. A
// 7-hash run and `#foo` are not headings, so they must not be indexed.
TEST(MarkdownScanHeadings, AtxHeadingRule) {
    using MarkdownScan::atxHeading;
    EXPECT_EQ(atxHeading(QStringLiteral("# a")).level, 1);
    EXPECT_EQ(atxHeading(QStringLiteral("######")).level, 6);
    EXPECT_EQ(atxHeading(QStringLiteral("#######")).level, 0);
    EXPECT_EQ(atxHeading(QStringLiteral("#nospace")).level, 0);
    EXPECT_EQ(atxHeading(QStringLiteral("not a heading")).level, 0);
    EXPECT_EQ(atxHeading(QString()).level, 0);
    EXPECT_EQ(atxHeading(QStringLiteral("##\tTabbed")).text, QStringLiteral("Tabbed"));
    EXPECT_EQ(atxHeading(QStringLiteral("   ### Three spaces")).level, 3);
    EXPECT_EQ(atxHeading(QStringLiteral("    # Four spaces is code")).level, 0);
    EXPECT_EQ(atxHeading(QStringLiteral("## Foo ##  ")).text, QStringLiteral("Foo"));
    EXPECT_EQ(atxHeading(QStringLiteral("# Foo#")).text, QStringLiteral("Foo#"));
    EXPECT_EQ(atxHeading(QStringLiteral("### ###")).level, 3);
    EXPECT_EQ(atxHeading(QStringLiteral("### ###")).text, QString());

    // headings() applies the same rule behind a blockquote prefix.
    const auto hs = MarkdownScan::headings(QStringList{
        QStringLiteral("  ## Indented ##"),
        QStringLiteral("    ## Code"),
        QStringLiteral("> ## Quoted ##"),
    });
    ASSERT_EQ(hs.size(), 2);
    EXPECT_EQ(hs[0].text, QStringLiteral("Indented"));
    EXPECT_EQ(hs[1].text, QStringLiteral("Quoted"));
    EXPECT_EQ(hs[1].quoteDepth, 1);
}

// ANTS-4520 — the shared blockquote strip, and the depth rule it feeds.
TEST(MarkdownScan, StripBlockquoteAndQuotedHeadingSpans) {
    int d = -1;
    EXPECT_EQ(MarkdownScan::stripBlockquote(QStringLiteral("## plain"), &d),
              QStringLiteral("## plain"));
    EXPECT_EQ(d, 0);
    EXPECT_EQ(MarkdownScan::stripBlockquote(QStringLiteral("> ## quoted"), &d),
              QStringLiteral("## quoted"));
    EXPECT_EQ(d, 1);
    // Nested, and a marker with no space after it.
    EXPECT_EQ(MarkdownScan::stripBlockquote(QStringLiteral("> >## deep"), &d),
              QStringLiteral("## deep"));
    EXPECT_EQ(d, 2);
    // Up to 3 spaces before a marker still opens a quote; a 4th does not.
    EXPECT_EQ(MarkdownScan::stripBlockquote(QStringLiteral("   > x"), &d),
              QStringLiteral("x"));
    EXPECT_EQ(d, 1);
    EXPECT_EQ(MarkdownScan::stripBlockquote(QStringLiteral("    > x"), &d),
              QStringLiteral("    > x"));
    EXPECT_EQ(d, 0);
    // A bare '>' is a marker, not text.
    EXPECT_EQ(MarkdownScan::stripBlockquote(QStringLiteral(">"), &d),
              QString());
    EXPECT_EQ(d, 1);

    const auto h = MarkdownScan::headings(QStringList{
        QStringLiteral("> ## Quoted"),      // 1
        QStringLiteral("> body"),           // 2
        QStringLiteral("## Plain"),         // 3
        QStringLiteral("body"),             // 4
    });
    ASSERT_EQ(h.size(), 2);
    EXPECT_EQ(h[0].quoteDepth, 1);
    EXPECT_EQ(h[0].text, QStringLiteral("Quoted"));
    EXPECT_EQ(h[0].endLine, 2) << "a shallower heading terminates a quoted one";
    EXPECT_EQ(h[1].quoteDepth, 0);
    EXPECT_EQ(h[1].endLine, 4);
}

// ANTS-3678 — CommonMark § 4.5: a closing fence must be AT LEAST AS LONG as
// the opener. fenceMask closed on the fence CHARACTER alone, so a 3-backtick
// line ended a 4-backtick block and everything after it — headings included —
// leaked out of the code sample as prose. A doc quoting fence syntax is the
// normal way to hit this, which is why read_region could resolve a section
// whose heading is sample text inside a block.
TEST(MarkdownScanFenceRun, ShortCloserDoesNotCloseALongerFence) {
    const QStringList lines = {
        QStringLiteral("prose before"),
        QStringLiteral("````"),            // opener: run of 4
        QStringLiteral("```"),             // sample text, NOT a closer
        QStringLiteral("## Not A Real Heading"),
        QStringLiteral("````"),            // the real closer: run of 4
        QStringLiteral("prose after"),
    };
    const QVector<bool> m = fenceMask(lines);
    ASSERT_EQ(m.size(), lines.size());
    EXPECT_FALSE(m[0]) << "prose before the fence is not masked";
    EXPECT_TRUE(m[1])  << "the opener is masked";
    EXPECT_TRUE(m[2])  << "a shorter run inside the block is body text";
    EXPECT_TRUE(m[3])  << "the heading is sample text inside the block";
    EXPECT_TRUE(m[4])  << "the real closer is masked";
    EXPECT_FALSE(m[5]) << "prose after the block is not masked";
}

// The converse, so the fix cannot be "never close": a run LONGER than the
// opener closes it, which CommonMark allows and the run-length rule must
// keep allowing.
TEST(MarkdownScanFenceRun, LongerCloserClosesAShorterFence) {
    const QStringList lines = {
        QStringLiteral("```"),             // opener: run of 3
        QStringLiteral("body"),
        QStringLiteral("`````"),           // run of 5 — closes it
        QStringLiteral("after"),
    };
    const QVector<bool> m = fenceMask(lines);
    ASSERT_EQ(m.size(), lines.size());
    EXPECT_TRUE(m[2])  << "the longer closer is masked";
    EXPECT_FALSE(m[3]) << "the block ended, so what follows is prose";
}

// The ordinary equal-length case, which carried the suite before this rule
// existed and must be untouched by it.
TEST(MarkdownScanFenceRun, EqualLengthCloserStillCloses) {
    const QStringList lines = {
        QStringLiteral("```cpp"),
        QStringLiteral("int x = 0;"),
        QStringLiteral("```"),
        QStringLiteral("after"),
    };
    const QVector<bool> m = fenceMask(lines);
    ASSERT_EQ(m.size(), lines.size());
    EXPECT_TRUE(m[2])  << "the equal-length closer is masked";
    EXPECT_FALSE(m[3]) << "the block ended";
}

// Tilde fences carry the same rule, and are the case where the ANTS-3655
// info-string guard does NOT stand in for it: a tilde info string may hold
// any character, so nothing else here bounds the run.
TEST(MarkdownScanFenceRun, TildeShortCloserDoesNotClose) {
    const QStringList lines = {
        QStringLiteral("~~~~"),
        QStringLiteral("~~~"),
        QStringLiteral("## Still Sample Text"),
        QStringLiteral("~~~~"),
        QStringLiteral("after"),
    };
    const QVector<bool> m = fenceMask(lines);
    ASSERT_EQ(m.size(), lines.size());
    EXPECT_TRUE(m[1])  << "a shorter tilde run is body text";
    EXPECT_TRUE(m[2])  << "the heading stays inside the block";
    EXPECT_FALSE(m[4]) << "the equal-length closer ended the block";
}

// INV-15 (ANTS-6276) — one quotation finder for doc_integrity and doc_citations.
TEST(MarkdownScan, QuoteSpansPairByOpeningMark) {
    auto spans = [](const QString &t) {
        QStringList out;
        for (const MarkdownScan::QuoteSpan &q : MarkdownScan::quoteSpans(t))
            out << t.mid(q.open + 1, q.close - q.open - 1);
        return out;
    };
    EXPECT_EQ(spans(QStringLiteral("\"\" then \"x\" then \"two words\"")),
              (QStringList{QString(), QStringLiteral("x"), QStringLiteral("two words")}));
    EXPECT_EQ(spans(QStringLiteral("a stray ” then “paired \"in\" it”")),
              QStringList{QStringLiteral("paired \"in\" it")})
        << "a closing curly mark never opens; inside an opening one only it closes";
    EXPECT_EQ(spans(QStringLiteral("“unclosed and \"still found\"")),
              QStringList{QStringLiteral("still found")})
        << "an unclosed mark hides no later quotation";
    EXPECT_EQ(MarkdownScan::foldQuotedText(QStringLiteral("> a  b\n>  c > d")),
              QStringLiteral("a b c > d"));
}

// ANTS-7280 — tableCellSpans and tableCells read one row as the same cells,
// so doc_citations cannot place a cell boundary where table_columns does not.
// Only `\|` escapes a pipe: in `\\|` the second backslash escapes it.
TEST(MarkdownScan, Ants7280CellSpansAreTableCells) {
    for (const char *row : {"| a | b |", "| a \\| b | c |", "| a \\\\| b | c |",
                            "| a | b", "| a | |", "| a \\|", "| \\x | y |"}) {
        const QString line = QString::fromLatin1(row);
        QStringList fromSpans;
        for (const auto &[start, end] : MarkdownScan::tableCellSpans(line))
            fromSpans << line.mid(start, end - start).trimmed();
        EXPECT_EQ(fromSpans, MarkdownScan::tableCells(line)) << row;
    }
}
