#include "claudedrawingspage.h"

#include <QDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QVBoxLayout>

#include <algorithm>

#include "dialogchrome.h"
#include "titlebar.h"

ClaudeDrawingsPage::ClaudeDrawingsPage(const ClaudeDrawings *drawings,
                                       std::function<const QObject *()> terminal, QWidget *parent)
    : ClaudePanelPage(parent), m_drawings(drawings), m_terminal(std::move(terminal)) {
    const auto button = [this](const QString &text, const char *name) {
        auto *b = new QPushButton(text, this);
        b->setObjectName(QLatin1String(name));
        b->setFocusPolicy(Qt::TabFocus);   // a click leaves the keyboard with the terminal
        // No minimum, so the three do not set how narrow the panel can be.
        b->setStyleSheet(QStringLiteral("QPushButton { padding: 4px 2px; min-width: 0; }"));
        return b;
    };
    m_older = button(tr("Older"), "claudeDrawingOlder");
    m_newer = button(tr("Newer"), "claudeDrawingNewer");
    m_open = button(tr("Full Size"), "claudeDrawingOpen");
    connect(m_older, &QPushButton::clicked, this, [this] { step(-1); });
    connect(m_newer, &QPushButton::clicked, this, [this] { step(1); });
    connect(m_open, &QPushButton::clicked, this, &ClaudeDrawingsPage::openFullSize);
    m_where = new QLabel(this);
    m_where->setObjectName(QStringLiteral("claudeDrawingWhere"));
    m_where->setWordWrap(true);
    m_view = new QLabel(this);
    m_view->setObjectName(QStringLiteral("claudeDrawingView"));
    m_view->setAlignment(Qt::AlignTop | Qt::AlignHCenter);
    // The picture is scaled to the label, so it must not size the label.
    m_view->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);

    auto *buttons = new QHBoxLayout;
    for (QPushButton *b : {m_older, m_newer, m_open}) buttons->addWidget(b);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 6, 8, 6);
    layout->addWidget(m_where);
    layout->addLayout(buttons);
    layout->addWidget(m_view, 1);
    showDrawing({}, -1);
}

void ClaudeDrawingsPage::refresh() {
    const QObject *terminal = m_terminal();
    const QList<ClaudeDrawing> list = m_drawings->of(terminal);
    const quint64 newest = list.isEmpty() ? 0 : list.last().serial;
    if (terminal != m_shownFor || m_serial == m_newest) m_serial = newest;
    m_shownFor = terminal;
    m_newest = newest;
    // One that was dropped gives way to the oldest left.
    const auto it = std::find_if(list.cbegin(), list.cend(),
                                 [this](const ClaudeDrawing &d) { return d.serial >= m_serial; });
    showDrawing(list, it == list.cend() ? -1 : it - list.cbegin());
}

void ClaudeDrawingsPage::step(int by) {
    const QList<ClaudeDrawing> list = m_drawings->of(m_shownFor);
    for (qsizetype i = 0; i < list.size(); ++i) {
        if (list.at(i).serial != m_serial) continue;
        showDrawing(list, qBound(0, i + by, list.size() - 1));
        return;
    }
}

void ClaudeDrawingsPage::showDrawing(const QList<ClaudeDrawing> &list, qsizetype index) {
    const bool any = index >= 0;
    m_older->setEnabled(index > 0);
    m_newer->setEnabled(any && index + 1 < list.size());
    m_open->setEnabled(any);
    if (!any) {
        m_serial = m_loaded = 0;
        m_picture = {};
        m_view->clear();
        m_where->setText(tr("Diagrams Claude draws in this tab from now on are kept here."));
        return;
    }
    const ClaudeDrawing &d = list.at(index);
    const QString time = QLocale().toString(d.at.time(), QLocale::ShortFormat);
    m_where->setText(tr("%1 of %2 · %3").arg(index + 1).arg(list.size()).arg(time));
    m_title = tr("Claude's drawing from %1").arg(time);
    m_view->setAccessibleName(m_title);
    m_serial = d.serial;
    if (m_loaded == d.serial) return;
    m_loaded = d.serial;
    m_picture.loadFromData(d.png, "PNG");
    m_picture.setDevicePixelRatio(devicePixelRatioF());
    fitPicture();
}

void ClaudeDrawingsPage::fitPicture() {
    if (m_picture.isNull()) return;
    const QSize room = m_view->size() * devicePixelRatioF();
    // Smaller to fit, never larger: that would only blur it.
    m_view->setPixmap(room.width() < m_picture.width() || room.height() < m_picture.height()
                          ? m_picture.scaled(room, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                          : m_picture);
}

void ClaudeDrawingsPage::resizeEvent(QResizeEvent *event) {
    ClaudePanelPage::resizeEvent(event);
    layout()->activate();   // so the label has its new size
    fitPicture();
}

void ClaudeDrawingsPage::openFullSize() {
    if (m_picture.isNull()) return;
    auto *dialog = new QDialog(window());
    dialog->setObjectName(QStringLiteral("claudeDrawingDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(m_title);
    const auto chrome = DialogChrome::install(dialog, QString(), /*resizable=*/true,
                                              QStringLiteral("ClaudeDrawingDialog"));
    auto *picture = new QLabel;
    picture->setPixmap(m_picture);
    picture->setAccessibleName(m_title);
    auto *scroll = new QScrollArea;
    scroll->setWidget(picture);
    scroll->setAlignment(Qt::AlignCenter);
    auto *layout = new QVBoxLayout(chrome.contentArea);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(scroll);
    dialog->resize((picture->sizeHint() + QSize(24, 24 + chrome.titleBar->sizeHint().height())).boundedTo(screen()->availableSize() * 0.9));
    dialog->show();
}
