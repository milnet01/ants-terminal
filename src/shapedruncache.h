// Remembers the drawn layout of text that has not changed, so painting is
// faster.

#pragma once

#include <QFont>
#include <QGlyphRun>
#include <QList>
#include <QPointF>
#include <QString>
#include <QTextLayout>

#include <cstdint>
#include <memory>
#include <unordered_map>

class QPainter;

// ShapedRunCache (ANTS-3453) — caches the HarfBuzz-shaped layout of a text
// run so TerminalWidget::paintEvent skips re-shaping runs whose text has not
// changed between frames.
//
// The shape pass (QTextLayout::beginLayout/endLayout) is the dominant
// per-frame cost during heavy output: Claude Code's styled stream produces
// dozens of runs per row, and pre-cache every one was re-shaped on every
// paint even when the content was identical frame-to-frame (spinners, stable
// status lines, unchanged scrollback). This is the root of the multi-second
// typing freeze. A cache hit reduces a run to a single draw.
//
// Key: (run text, font variant). Colour and pixel position are applied by the
// caller at draw time, so one cached layout serves any colour/position — only
// the glyph geometry is cached. The cached baselineOff reproduces the
// ANTS-2100 per-run baseline correction (m_fontAscent - line.ascent()) exactly.
//
// Cells are whole pixels and a font's character width often is not (9.6 px at
// 12 pt), so a run drawn at the font's own spacing drifts off its cells. With
// a cell width set, such a run's glyphs are placed on the cells (ANTS-8015).
//
// Eviction is generational (two-map clock): a lookup checks the `hot` map,
// then the `cold` map (promoting a cold hit into hot). When `hot` reaches the
// capacity, `cold` is dropped and `hot` becomes the new `cold`. O(1),
// approximate-LRU, no per-node bookkeeping. Live entries are bounded to
// 2 x capacity.
//
// RAM budget (ANTS-5077): bounded by text, not only by entries. The hot
// generation also rotates before an insert would take its keys past
// kTextUnitBudget UTF-16 units, so live keys hold at most 2 x kTextUnitBudget
// units. An entry cap alone was not a bound: a space-free line is one
// whole-row run, so long runs held tens of MB per tab after output stopped. A
// run longer than kMaxCachedRunUnits is shaped into a one-slot scratch layout
// and never stored.
//
// Not thread-safe — constructed and used only on the GUI thread (paintEvent).
class ShapedRunCache {
public:
    explicit ShapedRunCache(std::size_t capacity = 4096) : m_capacity(capacity) {}

    // Return a laid-out layout for (text, variant) shaped in `font`. Shapes
    // and stores on a miss; reuses on a hit. `fontAscent` is the widget's
    // shared cell ascent; `baselineOffOut` receives fontAscent - line.ascent()
    // (the ANTS-2100 correction), cached alongside the layout. The returned
    // pointer is owned by the cache and stays valid until the entry is evicted,
    // or, for a run over kMaxCachedRunUnits, until the next layoutFor call —
    // draw it before looking up another run.
    QTextLayout *layoutFor(const QString &text, int variant, const QFont &font,
                           int fontAscent, qreal &baselineOffOut);

    // Draw `text` with its first cell's top left at `at`, in the painter's pen,
    // each character on its own cell.
    void draw(QPainter &p, const QPointF &at, const QString &text, int variant,
              const QFont &font, int fontAscent);

    // The cell width draw() places characters by; 0, the default, keeps the
    // font's own spacing. A new width drops every entry.
    void setCellWidth(int px);

    // Drop everything. Call on font / DPI / theme change — the shaping inputs
    // changed, so the cached geometry is stale.
    void clear();

    std::size_t size() const { return m_hot.size() + m_cold.size(); }
    std::size_t capacity() const { return m_capacity; }

    // ANTS-5077 — a run longer than this many UTF-16 units is shaped but not
    // stored.
    static constexpr qsizetype kMaxCachedRunUnits = 512;
    // ANTS-5077 — retained text is kept under twice this many UTF-16 units.
    static constexpr qsizetype kTextUnitBudget = qsizetype(64) * 1024;
    // UTF-16 units held by the cached keys.
    std::size_t cachedTextUnits() const { return m_hotUnits + m_coldUnits; }
    std::uint64_t hits() const { return m_hits; }
    std::uint64_t misses() const { return m_misses; }

private:
    struct Key {
        QString text;
        int variant = 0;
        bool operator==(const Key &o) const {
            return variant == o.variant && text == o.text;
        }
    };
    struct KeyHash {
        std::size_t operator()(const Key &k) const {
            return qHash(k.text) ^ (static_cast<std::size_t>(k.variant) * 0x9e3779b9u);
        }
    };
    struct Entry {
        std::unique_ptr<QTextLayout> layout;
        QList<QGlyphRun> onCells;   // the glyphs moved to their cells; empty
                                    // when the font's own spacing fits them
        qreal baselineOff = 0;
    };
    using Map = std::unordered_map<Key, Entry, KeyHash>;

    // The entry for (text, variant), shaped on a miss. Valid as long as
    // layoutFor's result is.
    Entry &entryFor(const QString &text, int variant, const QFont &font, int fontAscent);
    Entry shape(const QString &text, const QFont &font, int fontAscent) const;
    // If hot is at capacity, or adding `incomingUnits` would take it past
    // kTextUnitBudget, rotate it into cold (dropping the old cold).
    void rotateIfFull(std::size_t incomingUnits);

    Map m_hot;
    Map m_cold;
    std::size_t m_hotUnits = 0;    // UTF-16 units in m_hot's keys
    std::size_t m_coldUnits = 0;   // UTF-16 units in m_cold's keys
    Entry m_uncached;              // the last run too long to store
    int m_cellWidth = 0;
    std::size_t m_capacity;
    std::uint64_t m_hits = 0;
    std::uint64_t m_misses = 0;
};
