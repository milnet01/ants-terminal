#pragma once

// FlowLayout — lays its widgets out left to right and starts a new line where
// the next one does not fit, so a row of buttons keeps every label whole at
// any font and width. A box layout squeezes them below their size hints.

#include <QLayout>
#include <QList>

#include <algorithm>

class FlowLayout : public QLayout {
public:
    explicit FlowLayout(int spacing) {
        setContentsMargins(0, 0, 0, 0);
        setSpacing(spacing);
    }
    ~FlowLayout() override {
        while (QLayoutItem *item = FlowLayout::takeAt(0)) delete item;
    }

    void addItem(QLayoutItem *item) override { m_items.append(item); }
    int count() const override { return static_cast<int>(m_items.size()); }
    QLayoutItem *itemAt(int i) const override { return m_items.value(i); }
    QLayoutItem *takeAt(int i) override {
        return i >= 0 && i < m_items.size() ? m_items.takeAt(i) : nullptr;
    }

    Qt::Orientations expandingDirections() const override { return {}; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override { return place(QRect(0, 0, width, 0), false); }
    QSize sizeHint() const override {   // everything on one line
        QSize s;
        for (const QLayoutItem *item : m_items) {
            if (item->isEmpty()) continue;
            const QSize hint = itemSize(item);
            s = {s.width() + (s.width() > 0 ? spacing() : 0) + hint.width(),
                 std::max(s.height(), hint.height())};
        }
        return s;
    }
    QSize minimumSize() const override {   // the widest widget, on a line alone
        QSize s;
        for (const QLayoutItem *item : m_items)
            if (!item->isEmpty()) s = s.expandedTo(itemSize(item));
        return s;
    }
    void setGeometry(const QRect &rect) override {
        QLayout::setGeometry(rect);
        place(rect, true);
    }

private:
    static QSize itemSize(const QLayoutItem *item) {
        return item->sizeHint().expandedTo(item->minimumSize());
    }

    // The height the visible widgets take in `rect`'s width; with `move`,
    // puts them there too.
    int place(const QRect &rect, bool move) const {
        int x = rect.x(), y = rect.y(), lineHeight = 0;
        for (QLayoutItem *item : m_items) {
            if (item->isEmpty()) continue;   // a hidden widget takes no room
            const QSize size = itemSize(item);
            if (lineHeight > 0 && x + size.width() > rect.x() + rect.width()) {
                x = rect.x();
                y += lineHeight + spacing();
                lineHeight = 0;
            }
            if (move) item->setGeometry(QRect(QPoint(x, y), size));
            x += size.width() + spacing();
            lineHeight = std::max(lineHeight, size.height());
        }
        return y + lineHeight - rect.y();
    }

    QList<QLayoutItem *> m_items;
};
