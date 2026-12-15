#pragma once

// ElidedLabel — QLabel that automatically truncates its text with "…" to
// fit the current widget width. The full (un-elided) string is kept
// internally and re-elided whenever the widget is resized, so status-bar
// labels stop growing unbounded and pushing siblings off-screen.
//
// Usage:
//   auto *lbl = new ElidedLabel(this);
//   lbl->setElideMode(Qt::ElideRight);
//   lbl->setMaximumWidth(200);          // optional hard cap
//   lbl->setFullText("long text …");    // stores + elides to current width
//
// Why not override QLabel::setText? setText is non-virtual, so calling it
// via a QLabel* pointer would skip the elision path. setFullText is
// explicit at every call site and avoids the hiding-non-virtual footgun.
// The widget also exposes a full-text tooltip whenever the displayed text
// had to be elided, so hovering reveals the whole string, unless the label
// ignores the mouse (WA_TransparentForMouseEvents, as the title bar's does).
//
// The text is always plain: it can come from a program in the terminal (an
// OSC 0/2 window title), so markup in it is shown, never rendered, in the
// label and in the tooltip alike.

#include <QLabel>
#include <QTextDocument>
#include <algorithm>
#include <QResizeEvent>

class ElidedLabel : public QLabel {
public:
    explicit ElidedLabel(QWidget *parent = nullptr) : QLabel(parent) {
        setTextFormat(Qt::PlainText);
    }

    void setFullText(const QString &text) {
        if (m_fullText == text) return;
        m_fullText = text;
        updateElided();
    }

    const QString &fullText() const { return m_fullText; }

    void setElideMode(Qt::TextElideMode mode) {
        if (m_elideMode == mode) return;
        m_elideMode = mode;
        updateElided();
    }

    Qt::TextElideMode elideMode() const { return m_elideMode; }

    // Minimum width policy:
    // - A CAPPED label (maximumWidth set, e.g. the branch chip) never
    //   shrinks below its full text, up to the cap; past the cap it
    //   elides and the minimum is the cap. Without this, QStatusBar's
    //   QBoxLayout squeezed a 6-char branch name to "…" with room to spare.
    // - An UNCAPPED label (a stretch slot: the status message, a title)
    //   takes only the floor as its minimum. Its full text is unbounded,
    //   so demanding its width let one long message widen the whole
    //   window (2026-09-29). Its sizeHint still asks for the full text, so
    //   it shows in full wherever there is room and elides where not.
    //
    // CRITICAL: base the size on `m_fullText`, not on `QLabel::sizeHint()`
    // which reports the *displayed* text's width. Once elision has
    // already run, displayed is "…" and sizeHint is tiny — so relying on
    // it creates a chicken-and-egg loop where the widget shrinks itself
    // and then can't grow back. Compute from the full text directly via
    // fontMetrics. Reading the stylesheet padding via contentsMargins is
    // unreliable across Qt versions, so a fixed fudge (two
    // averageCharWidth) covers the chip's `padding: 1px 8px` plus a
    // safety margin.
    QSize minimumSizeHint() const override {
        const QFontMetrics fm(font());
        // A floor of 3 averageChar widths keeps an empty or squeezed label a
        // non-zero placeholder rather than disappearing in a stretch layout.
        const int floor = fm.averageCharWidth() * 3;
        const int cap = maximumWidth();
        const bool capped = cap > 0 && cap < QWIDGETSIZE_MAX;
        if (!capped) return QSize(floor, fm.height());
        const int textW = fm.horizontalAdvance(m_fullText);
        const int padding = fm.averageCharWidth() * 2;  // ~16 px fudge
        int w = std::min(textW + padding, cap);
        if (w < floor) w = floor;
        return QSize(w, fm.height());
    }

    QSize sizeHint() const override {
        // Like minimumSizeHint, base sizeHint on the full text's width
        // (plus padding fudge) so the layout gives us enough room to
        // render without elision when space allows. QLabel's default
        // sizeHint reports the *displayed* text which has already been
        // elided — capturing that becomes a fixed point the widget
        // can never escape.
        const QFontMetrics fm(font());
        const int textW = fm.horizontalAdvance(m_fullText);
        const int padding = fm.averageCharWidth() * 2;
        int w = textW + padding;
        const int cap = maximumWidth();
        if (cap > 0 && cap < QWIDGETSIZE_MAX && w > cap) {
            w = cap;
        }
        return QSize(w, fm.height());
    }

protected:
    void resizeEvent(QResizeEvent *event) override {
        QLabel::resizeEvent(event);
        updateElided();
    }

private:
    void updateElided() {
        int w = contentsRect().width();
        // Before the first layout contentsRect can be empty; fall back to
        // the widget's own width then.
        if (w <= 0) w = width();
        QString displayed = m_fullText;
        if (w > 0 && !m_fullText.isEmpty()) {
            displayed = fontMetrics().elidedText(m_fullText, m_elideMode, w);
        }
        if (text() != displayed) QLabel::setText(displayed);
        // QToolTip renders whatever looks like markup, so escape such text.
        QString tip;
        if (displayed != m_fullText)
            tip = Qt::mightBeRichText(m_fullText) ? Qt::convertFromPlainText(m_fullText)
                                                  : m_fullText;
        // ANTS-7334 — setToolTip sends a ToolTipChange event even when equal.
        if (toolTip() != tip) setToolTip(tip);
    }

    QString m_fullText;
    Qt::TextElideMode m_elideMode = Qt::ElideRight;
};
