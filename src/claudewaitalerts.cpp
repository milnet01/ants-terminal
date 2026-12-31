#include "claudewaitalerts.h"

#include <QSet>
#include <QStringList>

#include <algorithm>
#include <utility>

// One that keeps changing its state holds up the notices of the others for no
// longer than this many settling times.
constexpr int kMostSettles = 3;

ClaudeWaitAlerts::ClaudeWaitAlerts(std::function<QList<Tab>()> tabs, std::function<Mode()> mode,
                                   Show show, Delays delays, QObject *parent)
    : QObject(parent), m_tabs(std::move(tabs)), m_mode(std::move(mode)), m_show(std::move(show)),
      m_delays(delays) {
    m_look.setSingleShot(true);
    m_look.setInterval(0);
    connect(&m_look, &QTimer::timeout, this, &ClaudeWaitAlerts::look);
    m_tell.setSingleShot(true);
    connect(&m_tell, &QTimer::timeout, this, &ClaudeWaitAlerts::tell);
}

ClaudeWaitAlerts::Mode ClaudeWaitAlerts::modeFromName(const QString &name) {
    if (name == QLatin1String("off")) return Mode::Off;
    if (name == QLatin1String("finished")) return Mode::WaitingAndFinished;
    return Mode::Waiting;
}

void ClaudeWaitAlerts::noteChange() {
    if (!m_look.isActive()) m_look.start();
}

void ClaudeWaitAlerts::look() {
    const QList<Tab> tabs = m_tabs();
    QHash<const void *, Seen> seen;
    QSet<const void *> waiting;
    bool newlyOwed = false;
    for (const Tab &tab : tabs) {
        const Seen before = m_seen.value(tab.key);
        Seen now = before;
        now.state = tab.state;
        if (tab.state != before.state) {
            // A chat first seen at rest did not finish just now. A program that
            // says it is done has.
            now.owed = tab.state == State::Waiting
                    || tab.state == State::Failed
                    || (tab.state == State::Finished && (before.state != State::None || !tab.program.isEmpty()));
            newlyOwed = newlyOwed || now.owed;
        }
        if (tab.state == State::Waiting) waiting.insert(tab.page);
        seen.insert(tab.key, now);
    }
    m_seen = std::move(seen);
    // The newest wait settles too, and a longer pause between notices stands.
    if (newlyOwed) {
        if (!m_tell.isActive()) m_settledBy.setRemainingTime(kMostSettles * m_delays.settleMs);
        const int settle = std::min(m_delays.settleMs, int(m_settledBy.remainingTime()));
        m_tell.start(std::max(settle, m_tell.remainingTime()));
    }
    const int count = int(waiting.size());
    if (count != std::exchange(m_waiting, count)) emit waitingCountChanged(count);
}

void ClaudeWaitAlerts::tell() {
    const qint64 early = m_sinceTold.isValid() ? m_delays.apartMs - m_sinceTold.elapsed() : 0;
    if (early > 0) {
        m_tell.start(int(early));
        m_settledBy.setRemainingTime(early + kMostSettles * m_delays.settleMs);
        return;
    }
    const Mode mode = m_mode();
    QStringList waiting, finished, failed;
    QString who;
    bool onlyClaude = true;
    const void *pane = nullptr;   // the last one named
    QSet<const void *> named;   // a split tab is named once, as waiting if any pane is
    const auto collect = [&, tabs = m_tabs()](State state, QStringList &names) {
        for (const Tab &tab : tabs) {
            if (tab.state != state || tab.inView || !m_seen.value(tab.key).owed || named.contains(tab.page)) continue;
            named.insert(tab.page);
            names << tab.name;
            pane = tab.key;
            who = tab.program.isEmpty() ? QStringLiteral("Claude") : tab.program;
            onlyClaude = onlyClaude && tab.program.isEmpty();
        }
    };
    if (mode != Mode::Off) collect(State::Waiting, waiting);
    if (mode == Mode::WaitingAndFinished) {
        collect(State::Failed, failed);
        collect(State::Finished, finished);
    }
    for (Seen &seen : m_seen) seen.owed = false;
    const QStringList all = waiting + failed + finished;
    if (all.isEmpty()) return;
    m_sinceTold.start();
    if (all.size() == 1) {
        m_show(all.first(), (!waiting.isEmpty()  ? tr("%1 is waiting for your answer.")
                             : !failed.isEmpty() ? tr("%1 has failed.")
                                                 : tr("%1 has finished.")).arg(who),
               !waiting.isEmpty() && onlyClaude ? pane : nullptr);
        return;
    }
    QStringList lines;
    if (!waiting.isEmpty()) lines << tr("Waiting for you: %1").arg(waiting.join(QStringLiteral(", ")));
    if (!failed.isEmpty()) lines << tr("Failed: %1").arg(failed.join(QStringLiteral(", ")));
    if (!finished.isEmpty()) lines << tr("Finished: %1").arg(finished.join(QStringLiteral(", ")));
    m_show((onlyClaude ? tr("Claude in %1 tabs") : tr("%1 tabs")).arg(all.size()), lines.join(u'\n'), nullptr);
}
