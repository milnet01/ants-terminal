#include "claudepanel.h"

#include <QLabel>
#include <QPalette>
#include <QTabBar>
#include <QTabWidget>
#include <QVBoxLayout>

QLabel *ClaudePanelPage::newHeading() {
    auto *heading = new QLabel(tr("Reading…"), this);   // until the first read ends
    heading->setObjectName(QStringLiteral("claudePanelHeading"));
    heading->setContentsMargins(8, 6, 8, 2);
    heading->setWordWrap(true);
    QFont bold;
    bold.setBold(true);   // the size still comes from the panel
    heading->setFont(bold);
    return heading;
}

ClaudePanel::ClaudePanel(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("claudePanel"));
    m_pages = new QTabWidget(this);
    // The window's own tabs keep room for a close button and a dot.
    m_pages->tabBar()->setStyleSheet(QStringLiteral("QTabBar::tab { padding: 5px 10px; }"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_pages);
    connect(m_pages, &QTabWidget::currentChanged, this, [this] {
        if (isVisible()) refresh();
    });
    m_timer.setInterval(2000);
    connect(&m_timer, &QTimer::timeout, this, &ClaudePanel::refresh);
}

void ClaudePanel::addPage(ClaudePanelPage *page, const QString &title) {
    m_pages->addTab(page, title);
}

void ClaudePanel::setThemeColors(const QColor &background, const QColor &text) {
    // Opaque: under the window's translucent background an unfilled panel
    // shows the desktop.
    QPalette pal = palette();
    pal.setColor(QPalette::Window, background);
    pal.setColor(QPalette::WindowText, text);
    setPalette(pal);
    setAutoFillBackground(true);
    for (int i = 0; i < m_pages->count(); ++i)
        static_cast<ClaudePanelPage *>(m_pages->widget(i))->setThemeColors(background, text);
}

void ClaudePanel::setFontPointSize(int points) {
    if (points <= 0) return;
    QFont f = font();
    f.setPointSize(points);
    setFont(f);
}

void ClaudePanel::refresh() {
    if (auto *page = static_cast<ClaudePanelPage *>(m_pages->currentWidget())) page->refresh();
}

void ClaudePanel::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    refresh();
    m_timer.start();
}

void ClaudePanel::hideEvent(QHideEvent *event) {
    m_timer.stop();
    QWidget::hideEvent(event);
}
