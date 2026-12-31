#include "sessionmanagerdialog.h"

#include "claudecachereport.h"
#include "claudestateresolver.h"
#include "claudestatuswidgets.h"
#include "dialogchrome.h"
#include "futurecallback.h"
#include "procstat.h"
#include "sessionmemory.h"
#include "tablistpanel.h"
#include "terminalwidget.h"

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
        case V::TooRecent: return QObject::tr("Only recently idle");
        case V::Focused: return QObject::tr("This tab is selected");
        case V::Ok: return {};
    }
    return {};
}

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
    onFutureFinished(runOnGlobalPool([shell] {
        QFile stat(QString("/proc/%1/stat").arg(shell));
        return stat.open(QIODevice::ReadOnly) && procstat::tpgid(QString::fromUtf8(stat.readAll())) == shell
            && !ClaudeIntegration::findClaudeChildPid(shell);
    }), m_monitor, [this, shell](const QFuture<bool> &ready) {
        const auto *record = m_monitor->parkedRecord(shell);
        if (!record) return;
        for (const auto &tab : m_tabs()) {
            if (tab.facts.shellPid != shell || !tab.terminal) continue;
            if (!ready.result() || tab.facts.claudePid || tab.terminal->mayHoldDraft()) {
                emit message(tr("Return to an empty shell prompt in this tab before resuming."));
                return;
            }
            tab.terminal->writeCommand(sessionmemory::resumeCommand(*record));
            m_monitor->resumed(shell);
            emit goToTab(tab.terminal);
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
    m_tree->clear();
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
        auto *item = new QTreeWidgetItem(m_tree, {row.tab.title, row.project,
            row.parked ? tr("Parked") : TabListPanel::stateLabel(glyph), idle,
            memoryText(row.memory.pssKb, partial)});
        item->setForeground(2, ClaudeTabIndicator::contrastColor(glyph, m_tree->palette().base().color()));
        item->setToolTip(0, Qt::convertFromPlainText(row.tab.title));
        auto *actions = new QWidget;
        auto *buttons = new QHBoxLayout(actions);
        buttons->setContentsMargins(0, 0, 0, 0);
        auto *park = new QPushButton(row.parked ? tr("Resume") : tr("Park"));
        auto *go = new QPushButton(tr("Go to tab"));
        park->setAutoDefault(false);
        go->setAutoDefault(false);
        buttons->addWidget(park);
        buttons->addWidget(go);
        m_tree->setItemWidget(item, 5, actions);
        const auto why = row.parked ? QString() : reason(monitor->verdict(row, false));
        const bool pending = monitor->parking() || (!row.parked && monitor->parkedRecord(facts.shellPid));
        park->setEnabled(!pending && why.isEmpty());
        park->setToolTip(pending ? tr("Waiting for Claude to exit") : why);
        connect(park, &QPushButton::clicked, this, [this, controller = m_controller, facts, resume = row.parked] {
            if (resume) controller->resume(facts.shellPid);
            else {
                controller->monitor()->park(facts, false);
                refresh();
            }
        });
        if (row.tab.terminal)
            connect(go, &QPushButton::clicked, row.tab.terminal,
                    [controller = m_controller, terminal = row.tab.terminal] { emit controller->goToTab(terminal); });
    }
    m_tree->verticalScrollBar()->setValue(scroll);
    m_summary->setText(tr("Available memory %1     •     Sessions %2")
        .arg(memoryText(monitor->availableKb(), false), memoryText(total, approximate)));
}
