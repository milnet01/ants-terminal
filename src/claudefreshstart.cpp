// ANTS-7883 — see claudefreshstart.h.

#include "claudefreshstart.h"

#include <QDeadlineTimer>
#include <QObject>
#include <QStringList>
#include <QTimer>

#include <algorithm>
#include <utility>

namespace ClaudeFreshStart {

QString promptFrom(const QString &selection) {
    QStringList lines = selection.split(QLatin1Char('\n'));
    qsizetype margin = -1;
    for (QString &line : lines) {
        while (!line.isEmpty() && line.back().isSpace()) line.chop(1);
        if (line.isEmpty()) continue;
        const auto text = std::find_if(line.cbegin(), line.cend(),
                                       [](QChar c) { return !c.isSpace(); });
        const qsizetype indent = text - line.cbegin();
        margin = margin < 0 ? indent : std::min(margin, indent);
    }
    for (QString &line : lines) line = line.mid(std::max<qsizetype>(margin, 0));
    return lines.join(QLatin1Char('\n')).trimmed();
}

void run(QObject *owner, Port port, const QString &prompt, int pollMs, int timeoutMs) {
    // Both are read again below, so a session that records neither would be
    // cleared and never get its prompt.
    const Session first = port.session();
    if (first.id.isEmpty() || !first.idle) {
        port.failed(QStringLiteral("Not cleared: Claude Code does not say its session is idle"));
        return;
    }
    const QString before = first.id;
    port.type("/clear\r");
    auto *timer = new QTimer(owner);
    timer->setInterval(pollMs);
    QObject::connect(timer, &QTimer::timeout, timer,
                     [timer, port = std::move(port), prompt, before,
                      deadline = QDeadlineTimer(timeoutMs)]() {
        const Session now = port.session();
        const bool fresh = !now.id.isEmpty() && now.id != before && now.idle;
        if (!fresh && !deadline.hasExpired()) return;
        timer->stop();
        timer->deleteLater();
        if (fresh) port.submit(prompt);
        else port.failed(QStringLiteral(
                 "Claude Code did not start a fresh session, so the selected text was not sent"));
    });
    timer->start();
}

}  // namespace ClaudeFreshStart
