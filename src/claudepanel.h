// ANTS-7218 to ANTS-7220 — the Claude panel: beside the tabs, pages about the
// current tab's Claude, and one about all the tabs.

#pragma once

#include <QTimer>
#include <QWidget>

#include <utility>

#include "futurecallback.h"

class QLabel;
class QTabWidget;

class ClaudePanelPage : public QWidget {
public:
    using QWidget::QWidget;
    virtual void refresh() = 0;   // show what is so now
    // The panel's palette reaches the page's labels. A page with a scroll area
    // or a list overrides this and calls sidepanel::setColours for it.
    virtual void setThemeColors(const QColor & /*background*/, const QColor & /*text*/) {}

protected:
    // A bold line for the top of the page, which wraps.
    QLabel *newHeading();

    // For refresh() of a page that reads files: runs `read` on a worker, then
    // `show` with its result. Called again before that ends, it drops the
    // result, which can be another tab's by then, and refreshes once more. So
    // what `read` uses has one worker at a time; it can outlive the page.
    template <typename Read, typename Show>
    void readThenShow(Read read, Show show) {
        if (m_reading) {
            m_askAgain = true;
            return;
        }
        m_reading = true;
        m_askAgain = false;
        onFutureFinished(runOnGlobalPool(std::move(read)), this,
                         [this, show = std::move(show)](const auto &done) {
            m_reading = false;
            if (m_askAgain) refresh();
            else show(done.result());
        });
    }

private:
    bool m_reading = false;
    bool m_askAgain = false;
};

class ClaudePanel : public QWidget {
    Q_OBJECT
public:
    explicit ClaudePanel(QWidget *parent = nullptr);

    void addPage(ClaudePanelPage *page, const QString &title);
    void setThemeColors(const QColor &background, const QColor &text);
    void setFontPointSize(int points);   // the terminal's, as the tab list has

    // Refreshes the page in front. The panel does so itself every two seconds
    // while it shows, and never while hidden.
    void refresh();
    bool refreshing() const { return m_timer.isActive(); }

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    QTabWidget *m_pages = nullptr;   // holds ClaudePanelPages only
    QTimer m_timer;
};
