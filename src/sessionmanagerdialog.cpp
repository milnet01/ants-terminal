#include "sessionmanagerdialog.h"

#include "claudecachereport.h"
#include "claudestateresolver.h"
#include "claudestatuswidgets.h"
#include "clipboardguard.h"
#include "dialogchrome.h"
#include "futurecallback.h"
#include "procstat.h"
#include "sessionmemory.h"
#include "tablistpanel.h"
#include "terminalwidget.h"

#include <QApplication>
#include <QFile>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QScrollBar>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace {

QString reason(sessionmemory::ParkVerdict verdict) {
    using V = sessionmemory::ParkVerdict;
    switch (verdict) {
        case V::NotRunning: return QObject::tr("Claude is not running");
        case V::NoSession: return QObject::tr("No conversation to resume yet");
        case V::WaitingOnUser: return QObject::tr("Claude needs your answer");
        case V::Busy: return QObject::tr("Claude is still working");
        case V::DraftInComposer: return QObject::tr("You may have an unsent message");
        case V::ChildrenBusy: return QObject::tr("Work may still be running in this tab");
        case V::Unconfirmed: return QObject::tr("Claude has not confirmed this conversation is idle");
        case V::Measuring: return QObject::tr("Waiting for enough CPU readings");
        case V::TooRecent: return QObject::tr("Only recently idle");
        case V::Focused: return QObject::tr("This tab is selected");
        case V::Ok: return {};
    }
    return {};
}

struct SessionItem : QTreeWidgetItem {
    SessionMonitor::Facts facts;
    QPointer<TerminalWidget> terminal;
    QPushButton *park = nullptr;
    bool parked = false;
    qint64 kb = 0;

    bool operator<(const QTreeWidgetItem &other) const override {
        return kb < static_cast<const SessionItem &>(other).kb;
    }
};

QString memoryText(qint64 kb, bool approximate) {
    if (kb < 0) return QObject::tr("unknown");
    const auto mb = QString::number(kb / 1024.0, 'f', 1);
    return (approximate ? QObject::tr("approx. %1 MB") : QObject::tr("%1 MB")).arg(mb);
}

}  // namespace

SessionManagerController::SessionManagerController(SessionMonitor::Tabs tabs, SessionMonitor::Actions actions,
                                                   QWidget *parent)
    : QObject(parent), m_tabs(std::move(tabs)), m_actions(std::move(actions)) {}

void SessionManagerController::applyConfig(const Config &cfg) {
    m_settings = cfg.sessionManager();
    m_theme = cfg.theme();
    if (m_monitor && m_settings.enabled) m_monitor->configure(m_settings);
    else setEnabled(m_settings.enabled);
}

void SessionManagerController::setEnabled(bool on) {
    if (on == bool(m_monitor)) return;
    if (on) {
        m_monitor = new SessionMonitor(m_tabs, m_actions, this);
        m_monitor->configure(m_settings);
        connect(m_monitor, &SessionMonitor::message, this, &SessionManagerController::message);
        connect(m_monitor, &SessionMonitor::pressure, this, &SessionManagerController::pressure);
        connect(m_monitor, &SessionMonitor::recordsChanged, this, &SessionManagerController::recordsChanged);
    } else {
        delete m_dialog.data();
        delete m_monitor;
        m_monitor = nullptr;
        emit pressure(false);
        emit recordsChanged();
    }
    emit enabledChanged(on);
}

SessionManagerDialog *SessionManagerController::open() {
    if (!m_monitor) return nullptr;
    if (!m_dialog) m_dialog = new SessionManagerDialog(this, m_theme, qobject_cast<QWidget *>(parent()));
    m_dialog->refresh();
    m_dialog->show();
    m_dialog->raise();
    m_dialog->activateWindow();
    return m_dialog;
}

void SessionManagerController::resume(pid_t shell) {
    if (!m_monitor || m_monitor->parking() || !m_monitor->parkedRecord(shell)) return;
    // A program started at the parked shell could take the command as input.
    onFutureFinished(runOnGlobalPool([shell, root = m_monitor->procRoot()] {
        QFile stat(root + '/' + QString::number(shell) + "/stat");
        return stat.open(QIODevice::ReadOnly) && procstat::tpgid(QString::fromUtf8(stat.readAll())) == shell
            && !ClaudeIntegration::findClaudeChildPid(shell);
    }), m_monitor, [this, shell](const QFuture<bool> &ready) {
        const auto *record = m_monitor->parkedRecord(shell);
        if (!record) return;
        for (const auto &tab : m_tabs()) {
            if (tab.facts.shellPid != shell || !tab.terminal) continue;
            if (tab.facts.claudePid) return;
            const bool copy = !ready.result() || !tab.terminal->atEmptyPrompt();
            if (copy)
                clipboardguard::writeText(sessionmemory::resumeCommand(*record), clipboardguard::Source::Trusted);
            else
                tab.terminal->writeCommand(sessionmemory::resumeCommand(*record));
            emit goToTab(tab.terminal);
            if (copy)
                emit message(tr("Resume command copied. In this tab, paste it at a fresh shell prompt and press Enter."));
            return;
        }
    });
}

SessionManagerDialog::SessionManagerDialog(SessionManagerController *controller, const QString &theme,
                                           QWidget *parent)
    : QDialog(parent), m_controller(controller), m_summary(new QLabel(this)), m_tree(new QTreeWidget(this)) {
    setWindowTitle(tr("Claude Session Manager"));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(940, 480);
    auto chrome = DialogChrome::install(this, theme, true, QStringLiteral("SessionManagerDialog"));
    auto *layout = new QVBoxLayout(chrome.contentArea);
    layout->addWidget(m_summary);
    layout->addWidget(m_tree);
    m_tree->setAccessibleName(tr("Claude sessions, largest first"));
    m_tree->setRootIsDecorated(false);
    m_tree->setHeaderLabels({tr("Tab"), tr("Project"), tr("State"), tr("Idle"), tr("Memory"), tr("Action")});
    m_tree->header()->setStretchLastSection(false);
    m_tree->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    connect(controller->monitor(), &SessionMonitor::sampled, this, &SessionManagerDialog::refresh);
    connect(controller, &SessionManagerController::recordsChanged, this, &SessionManagerDialog::refresh);
}

void SessionManagerDialog::refresh() {
    auto *monitor = m_controller->monitor();
    const int scroll = m_tree->verticalScrollBar()->value();
    const bool interactive = m_tree->underMouse() || m_tree->hasFocus()
        || m_tree->isAncestorOf(QApplication::focusWidget());
    QHash<pid_t, SessionItem *> previous;
    for (int i = 0; i < m_tree->topLevelItemCount(); ++i) {
        auto *item = static_cast<SessionItem *>(m_tree->topLevelItem(i));
        previous.insert(item->facts.shellPid, item);
    }
    qint64 total = 0;
    bool approximate = false;
    for (const auto &row : monitor->rows()) {
        const auto facts = row.tab.facts;
        const auto glyph = row.parked ? ClaudeTabIndicator::Glyph::Idle
                                      : claudeStateGlyph(claudestate::fromShell(row.tab.state));
        const auto idle = row.input.state == ClaudeState::Idle
            ? claudecachereport::durationText(row.input.idleMs) : QString();
        const bool partial = row.memory.approximate || row.memory.capped;
        total += row.memory.pssKb;
        approximate |= partial;
        auto *item = previous.take(facts.shellPid);
        if (!item) {
            item = new SessionItem;
            m_tree->addTopLevelItem(item);
            auto *actions = new QWidget;
            auto *buttons = new QHBoxLayout(actions);
            buttons->setContentsMargins(0, 0, 0, 0);
            item->park = new QPushButton;
            auto *go = new QPushButton(tr("Go to tab"));
            item->park->setAutoDefault(false);
            go->setAutoDefault(false);
            buttons->addWidget(item->park);
            buttons->addWidget(go);
            m_tree->setItemWidget(item, 5, actions);
            connect(item->park, &QPushButton::clicked, this, [this, controller = m_controller, item] {
                if (item->parked) controller->resume(item->facts.shellPid);
                else {
                    controller->monitor()->park(item->facts, false);
                    refresh();
                }
            });
            connect(go, &QPushButton::clicked, this, [this, item] {
                if (item->terminal) emit m_controller->goToTab(item->terminal);
            });
        }
        item->facts = facts;
        item->terminal = row.tab.terminal;
        item->parked = row.parked;
        item->kb = row.memory.pssKb;
        item->setText(0, row.tab.title);
        item->setText(1, row.project);
        item->setText(2, row.waiting ? tr("Claude has not exited yet")
                                     : row.parked ? tr("Parked") : TabListPanel::stateLabel(glyph));
        item->setText(3, idle);
        item->setText(4, memoryText(item->kb, partial));
        item->setForeground(2, ClaudeTabIndicator::contrastColor(glyph, m_tree->palette().base().color()));
        item->setToolTip(0, Qt::convertFromPlainText(row.tab.title));
        const auto why = row.parked ? QString() : reason(monitor->verdict(row, false));
        const bool pending = row.waiting || monitor->parking() || (!row.parked && monitor->parkedRecord(facts.shellPid));
        item->park->setText(row.parked ? tr("Resume") : tr("Park"));
        item->park->setEnabled(!pending && why.isEmpty());
        item->park->setToolTip(pending ? tr("Waiting for Claude to exit") : why);
    }
    qDeleteAll(previous);
    if (!interactive) m_tree->sortItems(4, Qt::DescendingOrder);
    m_tree->verticalScrollBar()->setValue(scroll);
    m_summary->setText(tr("Available memory %1     •     Sessions %2")
        .arg(memoryText(monitor->availableKb(), false), memoryText(total, approximate)));
}
