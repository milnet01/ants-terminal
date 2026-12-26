// The window's own title bar, with its minimise, maximise, close and centre
// buttons.

#pragma once

#include "elidedlabel.h"

#include <QWidget>
#include <QLabel>
#include <QToolButton>
#include <QHBoxLayout>

class TitleBar : public QWidget {
    Q_OBJECT

public:
    explicit TitleBar(QWidget *parent = nullptr);

    void setTitle(const QString &title);
    void setThemeColors(const QColor &bg, const QColor &fg,
                        const QColor &accent, const QColor &border,
                        const QColor &danger = QColor::fromRgb(0xe74856));

    QToolButton *centerButton() const { return m_centerBtn; }

signals:
    void minimizeRequested();
    void maximizeRequested();
    void closeRequested();
    void windowMoved(const QPoint &newPos);

public:
    void setKnownWindowPos(const QPoint &pos) { m_knownWindowPos = pos; }
    // Call after system drag ends to compute and emit new position
    void finishSystemDrag();

protected:
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;

private:
    QLabel *m_iconLabel = nullptr;
    // Window title can be arbitrarily long (user-controlled via OSC 0/2,
    // typically reflecting shell title + cwd). Without elision the label
    // pushes the minimize/maximize/close buttons off-screen when the title
    // exceeds available width between the center-button and the chrome
    // buttons. ElidedLabel truncates to fit. No tooltip shows the full title:
    // the label ignores the mouse (titlebar.cpp), so hover never reaches it.
    ElidedLabel *m_titleLabel = nullptr;
    QPoint m_cursorOffset;     // Cursor offset from window corner at drag start
    QPoint m_knownWindowPos;   // Last known window position (from tracker)
    bool m_systemDragActive = false;
    QToolButton *m_centerBtn = nullptr;
    QToolButton *m_minimizeBtn = nullptr;
    QToolButton *m_maximizeBtn = nullptr;
    QToolButton *m_closeBtn = nullptr;
};
