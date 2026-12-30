#include "claudecachereport.h"

#include <QDateTime>
#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QObject>

#include <algorithm>
#include <optional>

#include "configpaths.h"

namespace claudecachereport {

namespace {

constexpr qint64 kMinuteMs = 60 * 1000;
constexpr int kTurnsShown = 20;
constexpr int kGoodPercent = 80;
constexpr int kMiddlingPercent = 40;

QString reason(ClaudeCacheMiss miss) {
    switch (miss) {
    case ClaudeCacheMiss::None: return {};
    case ClaudeCacheMiss::Compacted: return QObject::tr("the chat had been compacted");
    case ClaudeCacheMiss::ModelChanged: return QObject::tr("the model changed");
    case ClaudeCacheMiss::Lapsed: return QObject::tr("the cache had gone cold");
    case ClaudeCacheMiss::PromptChanged: return QObject::tr("the start of the chat changed");
    }
    return {};
}

}  // namespace

QString clockText(qint64 ms, qint64 nowMs) {
    const QDateTime at = QDateTime::fromMSecsSinceEpoch(ms);
    return at.date() == QDateTime::fromMSecsSinceEpoch(nowMs).date()
               ? QLocale().toString(at.time(), QLocale::ShortFormat)
               : QLocale().toString(at, QLocale::ShortFormat);
}

QString durationText(qint64 ms) {
    const qint64 s = ms / 1000;
    if (s < 60) return QObject::tr("%1s").arg(s);
    if (s < 3600) return QObject::tr("%1m %2s").arg(s / 60).arg(s % 60);
    return QObject::tr("%1h %2m").arg(s / 3600).arg(s % 3600 / 60);
}

QString groupedCount(qint64 n) {
    QLocale c = QLocale::c();
    c.setNumberOptions(QLocale::DefaultNumberOptions);   // C omits separators
    return c.toString(n);
}

QString missNote(const QList<ClaudeRequest> &requests) {
    const QList<ClaudeCacheTurn> turns = ClaudeRequestTracker::turns(requests);
    if (turns.isEmpty() || turns.constLast().miss == ClaudeCacheMiss::None) return {};
    if (turns.constLast().miss == ClaudeCacheMiss::Compacted)
        return QObject::tr("The chat was compacted, so in the last turn Claude read its summary "
                           "at full price.");
    return QObject::tr("In the last turn Claude reread the chat at full price: %1.")
        .arg(reason(turns.constLast().miss));
}

QString idleCompactionNote(const QList<ClaudeRequest> &requests, qint64 nowMs) {
    const std::optional<qint64> at = ClaudeRequestTracker::idleCompactionMs(requests);
    if (!at || nowMs > *at + kMinuteMs) return {};
    const qint64 minutes = std::max<qint64>(0, *at - nowMs) / kMinuteMs;
    return (minutes == 0
                ? QObject::tr("If you send nothing, Claude Code may compact this chat by itself "
                              "within a minute.")
                : QObject::tr("If you send nothing, Claude Code may compact this chat by itself "
                              "in about %1 min, at %2.").arg(minutes).arg(clockText(*at, nowMs)));
}

QString coldAdvice(qint64 tokens) {
    return QObject::tr("This is a big chat: %1 tokens. If its task is done, type /clear: a fresh "
                       "chat costs far less. If there is a lot left to do, /compact reads this one "
                       "once more and shrinks it, so every message after that costs less.")
        .arg(groupedCount(tokens));
}

QString compactedIdleNote(const ClaudeRequest &last, qint64 nowMs) {
    return QObject::tr("Claude Code compacted this chat by itself at %1, while it was idle.\n"
                       "It did so before its memory of the chat went cold, so the next message "
                       "sends a short summary instead of the whole chat.")
        .arg(clockText(last.compactedAtMs, nowMs));
}

QString compactionsNote(int count, bool atLeast) {
    if (count <= 0) return {};
    if (atLeast)
        return count == 1 ? QObject::tr("This chat has been compacted at least once.")
                          : QObject::tr("This chat has been compacted at least %1 times.").arg(count);
    return count == 1 ? QObject::tr("This chat has been compacted once.")
                      : QObject::tr("This chat has been compacted %1 times.").arg(count);
}

QString turnTable(const QList<ClaudeRequest> &requests, qint64 nowMs, const Colours &colours) {
    const QList<ClaudeCacheTurn> turns = ClaudeRequestTracker::turns(requests);
    if (turns.isEmpty()) return {};
    const auto cell = [](const QString &text, const char *align = "right") {
        return QStringLiteral("<td align='%1'>%2</td>").arg(QLatin1String(align), text);
    };
    QString html = QStringLiteral("<table cellpadding='4'><tr>");
    for (const QString &head : {QObject::tr("Turn"), QObject::tr("Requests"),
                                QObject::tr("Read from cache"), QObject::tr("Written to cache"),
                                QObject::tr("Not cached"), QObject::tr("From cache"),
                                QObject::tr("Missed the cache because")})
        html += QStringLiteral("<th align='left'>%1</th>").arg(head);
    html += QStringLiteral("</tr>");
    const qsizetype oldest = std::max<qsizetype>(0, turns.size() - kTurnsShown);
    for (qsizetype i = turns.size() - 1; i >= oldest; --i) {
        const ClaudeCacheTurn &t = turns.at(i);
        const int percent = t.hitPercent();
        const QColor &colour = percent >= kGoodPercent ? colours.good
                             : percent >= kMiddlingPercent ? colours.middling : colours.poor;
        html += QStringLiteral("<tr>") + cell(clockText(t.startedMs, nowMs), "left")
              + cell(QString::number(t.requests)) + cell(groupedCount(t.cacheReadTokens))
              + cell(groupedCount(t.cacheWrittenTokens)) + cell(groupedCount(t.newTokens))
              + cell(QStringLiteral("<b><font color='%1'>%2%</font></b>")
                         .arg(colour.name()).arg(percent))
              + cell(reason(t.miss), "left") + QStringLiteral("</tr>");
    }
    return html + QStringLiteral("</table>");
}

bool idleCompactionEnabled(const QString &projectDir) {
    // Later files win, as Claude Code reads them.
    QStringList files{ConfigPaths::claudeJson(), ConfigPaths::claudeSettingsJson()};
    if (!projectDir.isEmpty())
        files << projectDir + QStringLiteral("/.claude/settings.json")
              << projectDir + QStringLiteral("/.claude/settings.local.json");
    // Any of the three turned off stops it.
    QHash<QString, bool> on;
    for (const QString &path : std::as_const(files)) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QJsonObject settings = QJsonDocument::fromJson(f.readAll()).object();
        for (const char *key : {"idleCompaction", "autoCompactEnabled", "precomputeCompactionEnabled"})
            if (const QJsonValue v = settings.value(QLatin1String(key)); v.isBool())
                on.insert(QLatin1String(key), v.toBool());
    }
    return !on.values().contains(false);
}

}  // namespace claudecachereport
