#pragma once

// ANTS-7203 — Kitty graphics Unicode placeholders
// (sw.kovidgoyal.net/kitty/graphics-protocol, "Unicode placeholders").
//
// A program stores an image with a virtual placement (U=1), a box of cells,
// then prints U+10EEEE cells. Each cell names its image by its foreground
// colour, its placement by its underline colour, and its row and column in
// the box by combining marks. This file resolves those cells and works out
// which part of the image a run of them shows. No grid, no painter.

#include <QColor>
#include <QRectF>
#include <QSize>
#include <QSizeF>

#include <cstdint>
#include <vector>

namespace kittyph {

constexpr uint32_t kPlaceholder = 0x10EEEE;

// The row or column number a combining mark stands for, or -1 when it is not
// one of the protocol's marks.
int diacriticIndex(uint32_t cp);

// One placeholder cell, resolved. The colours and msb are kept so the cell to
// its right can inherit from it.
struct Cell {
    bool valid = false;
    uint32_t imageId = 0;
    uint32_t placementId = 0;
    int row = 0;
    int col = 0;
    QRgb fg = 0;
    QRgb underline = 0;
    bool hasUnderline = false;
    uint32_t msb = 0;
};

// Resolves a placeholder cell from its colours and combining marks (null for
// none). `fg` and `underline` are the ids the colours stand for: a 256-colour
// palette index, else the 24-bit colour. `left` is the cell just left of it,
// invalid when that is not a placeholder. A cell missing a mark takes it from
// `left` as the protocol says, when `left` has the same colours. A cell with no
// foreground colour names no image and is invalid.
Cell resolve(const Cell &left, bool hasFg, QRgb fg, bool hasUnderline,
             QRgb underline, const std::vector<uint32_t> *marks);

// The box in cells for a placement that gave `cols` or `rows` as 0: the
// missing one from the image's aspect ratio, or both from its size in cells.
// `cell` is the cell's size in the image's pixels.
QSize boxCells(int cols, int rows, QSize image, QSizeF cell);

// The image fitted into `box`, aspect ratio kept and centred, in box units.
QRectF fitRect(QSizeF image, QSizeF box);

// What cells [col, col + count) of box row `row` show: `dst` in box units,
// `src` in fitted-image units (0,0 is the fitted image's corner). Both are
// empty when the cells lie outside the fitted image.
struct Slice {
    QRectF dst;
    QRectF src;
};
Slice slice(QSizeF cell, const QRectF &fit, int row, int col, int count);

}  // namespace kittyph
