#include "claudereply.h"

#include <QObject>

#include "claudecachereport.h"

namespace {

constexpr int kFilesNamed = 20;

QString durationText(qint64 ms) {
    const qint64 s = ms / 1000;
    if (s < 60) return QObject::tr("%1s").arg(s);
    if (s < 3600) return QObject::tr("%1m %2s").arg(s / 60).arg(s % 60);
    return QObject::tr("%1h %2m").arg(s / 3600).arg(s % 3600 / 60);
}

QString costText(double usd) {
    return usd < 0.01 ? QStringLiteral("<$0.01") : QStringLiteral("$%1").arg(usd, 0, 'f', 2);
}

}  // namespace

std::optional<ClaudeReply> ClaudeReply::newest(const QList<ClaudeRequest> &requests) {
    qsizetype last = requests.size() - 1;
    while (last >= 0 && requests.at(last).turnEndedMs == 0) --last;
    if (last < 0) return std::nullopt;
    ClaudeReply reply{.endedMs = requests.at(last).turnEndedMs,
                      .tookMs = requests.at(last).turnMs, .costUsd = 0.0};
    // A notice from a background task counts as a prompt and starts a `turn`
    // of its own, but the time taken covers the whole stretch: so must the rest.
    const auto belongs = [&](const ClaudeRequest &r) {
        return r.turnEndedMs == 0
               && (r.turn == requests.at(last).turn
                   || (reply.tookMs > 0 && r.startedMs >= reply.endedMs - reply.tookMs));
    };
    qsizetype first = last;
    while (first > 0 && belongs(requests.at(first - 1))) --first;
    reply.fromOldest = first == 0;

    for (qsizetype i = first; i <= last; ++i) {
        const ClaudeRequest &r = requests.at(i);
        reply.failedCalls += r.failedCalls;
        for (const QString &path : r.editedFiles)
            if (!reply.editedFiles.contains(path)) reply.editedFiles.append(path);
        if (!r.costUsd) reply.costUsd.reset();
        else if (reply.costUsd) *reply.costUsd += *r.costUsd;
    }
    return reply;
}

QString ClaudeReply::face() const {
    QStringList parts;
    if (tookMs > 0) parts << durationText(tookMs);
    if (const qsizetype n = editedFiles.size(); n > 0)
        parts << (n == 1 ? QObject::tr("1 file") : QObject::tr("%1 files").arg(n));
    if (failedCalls > 0)
        parts << (failedCalls == 1 ? QObject::tr("1 error")
                                   : QObject::tr("%1 errors").arg(failedCalls));
    if (costUsd && *costUsd > 0) parts << costText(*costUsd);
    return parts.join(QStringLiteral(" · "));
}

QString ClaudeReply::tooltip(const QString &projectDir, qint64 nowMs, bool cut) const {
    QStringList lines{QObject::tr("Claude's last reply ended at %1.")
                          .arg(claudecachereport::clockText(endedMs, nowMs))};
    if (tookMs > 0) lines << QObject::tr("It took %1.").arg(durationText(tookMs));
    if (failedCalls > 0) lines << QObject::tr("Tool calls that failed: %1").arg(failedCalls);
    lines << (costUsd ? QObject::tr("Estimated cost: %1 at API prices. "
                                    "A subscription is not charged this.").arg(costText(*costUsd))
                      : QObject::tr("Estimated cost: unknown. Ants has no price for its model, "
                                    "or cannot read its price list."));
    lines << QObject::tr("Helper agents are not counted, nor files a shell command changed.");
    if (cut && fromOldest)
        lines << QObject::tr("The chat is too long to read in full, so earlier work may be missing.");
    lines << QString()
          << (editedFiles.isEmpty() ? QObject::tr("It edited no files.")
                                    : QObject::tr("Files it edited: %1").arg(editedFiles.size()));
    const QString root = projectDir + QLatin1Char('/');
    for (const QString &path : editedFiles.first(std::min<qsizetype>(kFilesNamed, editedFiles.size())))
        lines << (!projectDir.isEmpty() && path.startsWith(root) ? path.mid(root.size()) : path);
    if (editedFiles.size() > kFilesNamed)
        lines << QObject::tr("and %1 more").arg(editedFiles.size() - kFilesNamed);
    return lines.join(QLatin1Char('\n'));
}
