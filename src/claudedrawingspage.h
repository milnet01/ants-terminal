// ANTS-7219 — the Claude panel's Drawings page: the diagrams the current
// terminal's Claude drew, one at a time.

#pragma once

#include <QPixmap>

#include <functional>

#include "claudedrawings.h"
#include "claudepanel.h"

class QLabel;
class QPushButton;

class ClaudeDrawingsPage : public ClaudePanelPage {
    Q_OBJECT
public:
    // `terminal`: the one whose drawings show, or null.
    ClaudeDrawingsPage(const ClaudeDrawings *drawings, std::function<const QObject *()> terminal,
                       QWidget *parent = nullptr);

    // Stays on the drawing being looked at, unless that was the newest.
    void refresh() override;

protected:
    void resizeEvent(QResizeEvent *event) override;

private:
    void step(int by);
    void showDrawing(const QList<ClaudeDrawing> &list, qsizetype index);
    void fitPicture();
    void openFullSize();

    const ClaudeDrawings *m_drawings;
    std::function<const QObject *()> m_terminal;
    const QObject *m_shownFor = nullptr;   // compared only, never followed
    quint64 m_serial = 0;                  // the drawing to show, 0 for none
    quint64 m_newest = 0;                  // the newest one at the last refresh
    QPixmap m_picture;                     // full size, of drawing m_loaded
    quint64 m_loaded = 0;
    QString m_title;
    QLabel *m_where = nullptr;
    QLabel *m_view = nullptr;
    QPushButton *m_older = nullptr;
    QPushButton *m_newer = nullptr;
    QPushButton *m_open = nullptr;
};
