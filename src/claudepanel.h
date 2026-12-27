// ANTS-7218, ANTS-7219 — the Claude panel: beside the tabs, pages about the
// current tab's Claude.

#pragma once

#include <QTimer>
#include <QWidget>

class QTabWidget;

class ClaudePanelPage : public QWidget {
public:
    using QWidget::QWidget;
    virtual void refresh() = 0;   // show what is so now
    // The panel's palette reaches the page's labels. A page with a scroll area
    // or a list overrides this and calls sidepanel::setColours for it.
    virtual void setThemeColors(const QColor & /*background*/, const QColor & /*text*/) {}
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
