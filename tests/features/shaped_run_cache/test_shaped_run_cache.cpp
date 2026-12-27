// Feature-conformance test for ANTS-3453 — see spec.md.
//
// Exercises ShapedRunCache's hit/miss accounting, keying, generational
// eviction, and clear() semantics. Shaping needs a font database, so this
// lives in the test_vt GUI bundle (offscreen QApplication from
// bundle_main_gui.cpp).

#include "shapedruncache.h"

#include <QFont>
#include <QFontMetricsF>
#include <QImage>
#include <QPainter>
#include <QString>
#include <QTextLayout>

#include <cmath>

#include <gtest/gtest.h>

namespace {

QFont monoFont() {
    QFont f(QStringLiteral("monospace"), 11);
    f.setStyleHint(QFont::Monospace);
    f.setKerning(false);
    return f;
}

constexpr int kAscent = 12;  // representative; only consistency matters here

}  // namespace

// INV-1 — a repeated (text, variant) lookup is a hit; misses count distinct
// keys only.
TEST(ShapedRunCache, Inv1RepeatIsHit) {
    ShapedRunCache cache;
    const QFont font = monoFont();
    qreal off = 0;

    cache.layoutFor(QStringLiteral("hello"), 0, font, kAscent, off);
    EXPECT_EQ(cache.misses(), 1u);
    EXPECT_EQ(cache.hits(), 0u);

    for (int i = 0; i < 5; ++i)
        cache.layoutFor(QStringLiteral("hello"), 0, font, kAscent, off);
    EXPECT_EQ(cache.misses(), 1u) << "repeat lookups must not re-shape";
    EXPECT_EQ(cache.hits(), 5u);
    EXPECT_EQ(cache.size(), 1u);
}

// INV-2 — a different variant or different text is a distinct entry (miss).
TEST(ShapedRunCache, Inv2VariantAndTextKeyDistinctly) {
    ShapedRunCache cache;
    const QFont font = monoFont();
    qreal off = 0;

    cache.layoutFor(QStringLiteral("word"), 0, font, kAscent, off);  // regular
    cache.layoutFor(QStringLiteral("word"), 1, font, kAscent, off);  // bold
    cache.layoutFor(QStringLiteral("word"), 2, font, kAscent, off);  // italic
    cache.layoutFor(QStringLiteral("other"), 0, font, kAscent, off); // new text
    EXPECT_EQ(cache.misses(), 4u);
    EXPECT_EQ(cache.hits(), 0u);
    EXPECT_EQ(cache.size(), 4u);

    // Re-lookup each distinct key — all hits now.
    cache.layoutFor(QStringLiteral("word"), 0, font, kAscent, off);
    cache.layoutFor(QStringLiteral("word"), 1, font, kAscent, off);
    EXPECT_EQ(cache.hits(), 2u);
    EXPECT_EQ(cache.misses(), 4u);
}

// INV-3 — baselineOff is stable across hit/miss and the layout text
// round-trips.
TEST(ShapedRunCache, Inv3BaselineStableAndTextRoundTrips) {
    ShapedRunCache cache;
    const QFont font = monoFont();

    qreal offMiss = -999;
    QTextLayout *first = cache.layoutFor(QStringLiteral("baseline"), 0, font,
                                         kAscent, offMiss);
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(first->text(), QStringLiteral("baseline"));
    EXPECT_NE(offMiss, -999) << "the miss path never wrote baselineOff";

    qreal offHit = -999;
    QTextLayout *second = cache.layoutFor(QStringLiteral("baseline"), 0, font,
                                          kAscent, offHit);
    EXPECT_EQ(second, first) << "a hit must return the same cached layout";
    EXPECT_DOUBLE_EQ(offHit, offMiss) << "cached baselineOff must be stable";
}

// INV-4 — generational eviction bounds size to <= 2*capacity; every layout is
// valid; the most-recently-inserted key is a hit on immediate re-lookup.
TEST(ShapedRunCache, Inv4GenerationalEvictionBounded) {
    constexpr std::size_t cap = 4;
    ShapedRunCache cache(cap);
    const QFont font = monoFont();
    qreal off = 0;

    for (int i = 0; i < 100; ++i) {
        QTextLayout *lay = cache.layoutFor(
            QStringLiteral("run%1").arg(i), 0, font, kAscent, off);
        ASSERT_NE(lay, nullptr);
        EXPECT_LE(cache.size(), 2 * cap) << "size exceeded 2*capacity at i=" << i;
    }

    // The last key inserted is still hot — an immediate re-lookup is a hit.
    const std::uint64_t hitsBefore = cache.hits();
    cache.layoutFor(QStringLiteral("run99"), 0, font, kAscent, off);
    EXPECT_EQ(cache.hits(), hitsBefore + 1) << "most-recent key must be retained";

    // A long-evicted early key re-shapes (miss), still returning a valid layout.
    const std::uint64_t missesBefore = cache.misses();
    QTextLayout *evicted = cache.layoutFor(QStringLiteral("run0"), 0, font,
                                           kAscent, off);
    ASSERT_NE(evicted, nullptr);
    EXPECT_EQ(cache.misses(), missesBefore + 1) << "evicted key must re-shape";
}

// INV-5 — clear() empties the cache; next lookup is a miss; lifetime counters
// survive the clear.
TEST(ShapedRunCache, Inv5ClearEmptiesButKeepsCounters) {
    ShapedRunCache cache;
    const QFont font = monoFont();
    qreal off = 0;

    cache.layoutFor(QStringLiteral("a"), 0, font, kAscent, off);
    cache.layoutFor(QStringLiteral("b"), 0, font, kAscent, off);
    cache.layoutFor(QStringLiteral("a"), 0, font, kAscent, off);  // hit
    ASSERT_EQ(cache.size(), 2u);
    const std::uint64_t hits = cache.hits();
    const std::uint64_t misses = cache.misses();

    cache.clear();
    EXPECT_EQ(cache.size(), 0u);
    EXPECT_EQ(cache.hits(), hits) << "clear must not reset lifetime hits";
    EXPECT_EQ(cache.misses(), misses) << "clear must not reset lifetime misses";

    cache.layoutFor(QStringLiteral("a"), 0, font, kAscent, off);  // miss again
    EXPECT_EQ(cache.misses(), misses + 1);
    EXPECT_EQ(cache.size(), 1u);
}

// INV-6 (ANTS-5077) — a run over the per-run cap is shaped but not stored.
TEST(ShapedRunCache, Inv6OverlongRunIsNotStored) {
    ShapedRunCache cache;
    const QFont font = monoFont();
    qreal off = 0;
    const QString longRun(ShapedRunCache::kMaxCachedRunUnits + 1, QLatin1Char('x'));

    QTextLayout *first = cache.layoutFor(longRun, 0, font, kAscent, off);
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(first->text(), longRun) << "INV-6: the uncached layout must round-trip";
    EXPECT_EQ(cache.size(), 0u) << "INV-6: an overlong run was stored";

    cache.layoutFor(longRun, 0, font, kAscent, off);
    EXPECT_EQ(cache.hits(), 0u) << "INV-6: an overlong run was served from the cache";
    EXPECT_EQ(cache.misses(), 2u);
}

// INV-7 (ANTS-5077) — retained text is bounded by the text budget, not only by
// the entry count.
TEST(ShapedRunCache, Inv7RetainedTextIsBounded) {
    ShapedRunCache cache;  // default capacity, far above the runs inserted here
    const QFont font = monoFont();
    qreal off = 0;
    const qsizetype runLen = ShapedRunCache::kMaxCachedRunUnits;
    const int runs = static_cast<int>(3 * ShapedRunCache::kTextUnitBudget / runLen) + 1;
    const std::size_t bound = 2 * static_cast<std::size_t>(ShapedRunCache::kTextUnitBudget);

    for (int i = 0; i < runs; ++i) {
        const QString text =
            QString::number(i).leftJustified(runLen, QLatin1Char('y'));
        ASSERT_NE(cache.layoutFor(text, 0, font, kAscent, off), nullptr);
        ASSERT_LE(cache.cachedTextUnits(), bound)
            << "INV-7: retained text exceeded twice the budget at run " << i;
    }
    EXPECT_LT(cache.size(), 2 * cache.capacity());
}

// INV-8 (ANTS-8015) — with a cell width that is not the font's own character
// width, every character of a run sits at the same place in its cell.
TEST(ShapedRunCache, Inv8EachCharacterSitsOnItsCell) {
    const QFont font = monoFont();
    if (const QFontMetricsF fm(font); fm.horizontalAdvance('H') != fm.horizontalAdvance('M'))
        GTEST_SKIP() << "no fixed-width font is installed (Fedora's package builder)";
    const int cell =
        static_cast<int>(std::floor(QFontMetricsF(font).horizontalAdvance(QLatin1Char('M')))) + 1;
    constexpr int kChars = 40, kHeight = 32;
    const auto drawn = [&](int cellWidth) {
        ShapedRunCache cache;
        cache.setCellWidth(cellWidth);
        QImage img((kChars + 1) * cell, kHeight, QImage::Format_ARGB32_Premultiplied);
        img.fill(Qt::black);
        QPainter p(&img);
        p.setPen(Qt::white);
        cache.draw(p, QPointF(0, 0), QString(kChars, QLatin1Char('H')), 0, font, kAscent);
        return img;
    };
    const auto cellAt = [&](const QImage &img, int i) {
        return img.copy(i * cell, 0, cell, kHeight);
    };
    const QImage onCells = drawn(cell);
    const QImage first = cellAt(onCells, 0);
    QImage blank(first.size(), first.format());
    blank.fill(Qt::black);
    ASSERT_NE(first, blank) << "nothing was drawn";
    for (int i = 1; i < kChars; ++i)
        EXPECT_EQ(cellAt(onCells, i), first) << "character " << i << " is off its cell";
    // The font's own spacing drifts, so the check above can fail.
    EXPECT_NE(cellAt(drawn(0), kChars - 1), first);
}

// INV-8 — a new cell width drops what was placed for the old one.
TEST(ShapedRunCache, Inv8NewCellWidthDropsEntries) {
    ShapedRunCache cache;
    const QFont font = monoFont();
    qreal off = 0;
    cache.setCellWidth(10);
    cache.layoutFor(QStringLiteral("a"), 0, font, kAscent, off);
    cache.setCellWidth(10);
    EXPECT_EQ(cache.size(), 1u) << "the same width must keep the cache";
    cache.setCellWidth(11);
    EXPECT_EQ(cache.size(), 0u);
}
