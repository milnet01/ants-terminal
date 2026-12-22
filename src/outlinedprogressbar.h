#pragma once

// OutlinedProgressBar — a progress bar whose label is bold white with a dark
// outline, so it reads over the filled part and the empty part alike, on any
// theme. A stylesheet text colour cannot do both. The user is partially
// sighted.

#include <QFont>
#include <QFontMetricsF>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QProgressBar>

class OutlinedProgressBar : public QProgressBar {
public:
    explicit OutlinedProgressBar(QWidget *parent = nullptr) : QProgressBar(parent) {
        setTextVisible(false);   // painted below instead
    }

protected:
    void paintEvent(QPaintEvent *event) override {
        QProgressBar::paintEvent(event);
        QFont f = font();
        f.setBold(true);
        f.setPixelSize(13);
        const QString label = text();
        const QFontMetricsF fm(f);
        const QPointF origin((width() - fm.horizontalAdvance(label)) / 2.0,
                             (height() + fm.ascent() - fm.descent()) / 2.0);
        QPainterPath path;
        path.addText(origin, f, label);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.strokePath(path, QPen(QColor(0, 0, 0, 230), 3.0, Qt::SolidLine,
                                Qt::RoundCap, Qt::RoundJoin));
        p.fillPath(path, Qt::white);
    }
};
