#pragma once

// The opaque background fill shared by OpaqueMenuBar (opaquemenubar.h),
// OpaqueStatusBar (opaquestatusbar.h) and ColoredTabBar
// (coloredtabbar.cpp). Each bar calls paintOpaqueFill() at the start of
// its paintEvent, before the base class paints, and setOpaqueFill() from
// its setBackgroundFill(). Why the bars paint their own background
// under a translucent parent: opaquemenubar.h.

#include <QColor>
#include <QPainter>
#include <QWidget>

// Stores `c` in `slot` and repaints `w`, only when the colour changed.
inline void setOpaqueFill(QWidget *w, QColor &slot, const QColor &c) {
    if (slot != c) {
        slot = c;
        w->update();
    }
}

// Fills all of `w` with `bg`, replacing whatever the compositor left in
// those pixels (CompositionMode_Source). An invalid `bg` paints nothing.
// The painter ends before this returns, so the caller's base-class paint
// opens its own.
inline void paintOpaqueFill(QWidget *w, const QColor &bg) {
    if (bg.isValid()) {
        QPainter p(w);
        p.setCompositionMode(QPainter::CompositionMode_Source);
        p.fillRect(w->rect(), bg);
    }
}
