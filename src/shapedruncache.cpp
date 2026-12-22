#include "shapedruncache.h"

#include <QFontMetricsF>
#include <QPainter>
#include <QPointF>
#include <QTextLine>

#include <climits>
#include <cmath>
#include <utility>

void ShapedRunCache::clear() {
    m_hot.clear();
    m_cold.clear();
    m_hotUnits = 0;
    m_coldUnits = 0;
    m_uncached = Entry{};
    // hits/misses are lifetime counters — left intact across a clear so a
    // font-change mid-session does not reset the observed hit rate.
}

void ShapedRunCache::setCellWidth(int px) {
    if (px == m_cellWidth) return;
    m_cellWidth = px;
    clear();
}

void ShapedRunCache::rotateIfFull(std::size_t incomingUnits) {
    if (m_hot.size() < m_capacity &&
        m_hotUnits + incomingUnits <= static_cast<std::size_t>(kTextUnitBudget))
        return;
    m_cold = std::move(m_hot);
    m_coldUnits = m_hotUnits;
    m_hot.clear();
    m_hotUnits = 0;
}

ShapedRunCache::Entry ShapedRunCache::shape(const QString &text, const QFont &font,
                                            int fontAscent) const {
    // Mirror the exact shaping paintEvent used before the cache: a fresh
    // QTextLayout (no clearFormats needed — a new layout carries no formats),
    // an unbounded line width so a monospace run is never wrapped, and the
    // ANTS-2100 baseline offset so every run sits on the shared cell baseline.
    Entry entry;
    entry.layout = std::make_unique<QTextLayout>();
    entry.layout->setText(text);
    entry.layout->setFont(font);
    entry.layout->beginLayout();
    QTextLine line = entry.layout->createLine();
    if (line.isValid()) {
        line.setLineWidth(static_cast<qreal>(INT_MAX));
        line.setPosition(QPointF(0, 0));
        entry.baselineOff = static_cast<qreal>(fontAscent) - line.ascent();
    }
    entry.layout->endLayout();

    // ANTS-8015 — moved here rather than by QFont::setLetterSpacing, which
    // turns ligatures off.
    const qreal charWidth =
        m_cellWidth > 0 ? QFontMetricsF(font).horizontalAdvance(QLatin1Char('M')) : 0;
    if (charWidth > 0 && std::abs(charWidth - m_cellWidth) > 0.01) {
        entry.onCells = entry.layout->glyphRuns();
        for (QGlyphRun &run : entry.onCells) {
            QList<QPointF> at = run.positions();
            for (QPointF &p : at) p.setX(p.x() * m_cellWidth / charWidth);
            run.setPositions(at);
        }
    }
    return entry;
}

ShapedRunCache::Entry &ShapedRunCache::entryFor(const QString &text, int variant,
                                                const QFont &font, int fontAscent) {
    const Key key{text, variant};
    const auto units = static_cast<std::size_t>(text.size());

    // ANTS-5077 — a run this long is shaped into the one-slot scratch entry
    // and never stored, so it cannot hold its text in the cache.
    if (text.size() > kMaxCachedRunUnits) {
        ++m_misses;
        m_uncached = shape(text, font, fontAscent);
        return m_uncached;
    }

    if (auto it = m_hot.find(key); it != m_hot.end()) {
        ++m_hits;
        return it->second;
    }

    if (auto it = m_cold.find(key); it != m_cold.end()) {
        ++m_hits;
        // Promote cold -> hot so a still-referenced run survives the next
        // rotation. Extract first, then rotate, then re-insert.
        Entry entry = std::move(it->second);
        m_cold.erase(it);
        m_coldUnits -= units;
        rotateIfFull(units);
        m_hotUnits += units;
        return m_hot.emplace(key, std::move(entry)).first->second;
    }

    ++m_misses;
    rotateIfFull(units);
    m_hotUnits += units;
    return m_hot.emplace(key, shape(text, font, fontAscent)).first->second;
}

QTextLayout *ShapedRunCache::layoutFor(const QString &text, int variant,
                                       const QFont &font, int fontAscent,
                                       qreal &baselineOffOut) {
    const Entry &entry = entryFor(text, variant, font, fontAscent);
    baselineOffOut = entry.baselineOff;
    return entry.layout.get();
}

void ShapedRunCache::draw(QPainter &p, const QPointF &at, const QString &text, int variant,
                          const QFont &font, int fontAscent) {
    const Entry &entry = entryFor(text, variant, font, fontAscent);
    const QPointF origin = at + QPointF(0, entry.baselineOff);
    if (entry.onCells.isEmpty()) entry.layout->draw(&p, origin);
    else for (const QGlyphRun &run : entry.onCells) p.drawGlyphRun(origin, run);
}
