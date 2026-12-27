#include "claudeagentcards.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>

#include <algorithm>

#include "claudecachereport.h"
#include "claudehelperfiles.h"
#include "claudetoolcall.h"

namespace {

QString typeOf(const QJsonObject &meta) {
    const QString type = meta.value(QStringLiteral("agentType")).toString();
    const QString model = meta.value(QStringLiteral("model")).toString();
    if (type.isEmpty() || model.isEmpty()) return type + model;
    return type + QStringLiteral(", ") + model;
}

QString ranFor(const QDateTime &startedAt, qint64 nowMs) {
    if (!startedAt.isValid()) return {};
    return claudecachereport::durationText(qMax<qint64>(0, nowMs - startedAt.toMSecsSinceEpoch()));
}

QString joined(const QStringList &parts, const QString &by) {
    QStringList full = parts;
    full.removeAll(QString());
    return full.join(by);
}

}  // namespace

QString ClaudeAgentCard::card(qint64 nowMs, qsizetype doingChars) const {
    const QString now = doing.size() > doingChars ? doing.first(doingChars) + QStringLiteral("…") : doing;
    return joined({task, joined({type, ranFor(startedAt, nowMs)}, QStringLiteral(" · ")), now},
                  QStringLiteral("\n"));
}

QString ClaudeAgentCard::row(qint64 nowMs) const {
    return joined({task, ranFor(startedAt, nowMs), doing}, QStringLiteral(" · "));
}

void ClaudeAgentReader::Agent::fold(const QJsonObject &ev) {
    const QJsonObject body = ev.value(QStringLiteral("message")).toObject();
    if (ev.value(QStringLiteral("type")).toString() == QLatin1String("assistant")) {
        // Claude replies again only once every call has its result, so a call
        // left open by an earlier reply was cut off.
        if (const QString id = body.value(QStringLiteral("id")).toString(); id != message) {
            message = id;
            running.clear();
        }
    }
    const QJsonArray parts = body.value(QStringLiteral("content")).toArray();
    for (const QJsonValue &value : parts) {
        const QJsonObject part = value.toObject();
        const QString kind = part.value(QStringLiteral("type")).toString();
        if (kind == QLatin1String("tool_result")) {
            const QString id = part.value(QStringLiteral("tool_use_id")).toString();
            running.removeIf([&id](const auto &call) { return call.first == id; });
        } else if (kind == QLatin1String("tool_use")) {
            const QString tool = part.value(QStringLiteral("name")).toString();
            // Poll waits for the call before it, so that one is still running.
            if (tool != QLatin1String("Poll")) {
                QString target = claudetoolcall::targetOf(part.value(QStringLiteral("input")).toObject());
                if (const QString cwd = ev.value(QStringLiteral("cwd")).toString(); !cwd.isEmpty())
                    target.remove(cwd + QLatin1Char('/'));
                newest = target.isEmpty() ? tool : tool + QStringLiteral(": ") + target;
            }
            running.append({part.value(QStringLiteral("id")).toString(), newest});
        }
    }
}

QString ClaudeAgentReader::Agent::doing() const {
    if (!running.isEmpty()) return running.last().second;
    return newest.isEmpty() ? QObject::tr("Starting") : QObject::tr("Thinking, after %1").arg(newest);
}

QList<ClaudeAgentCard> ClaudeAgentReader::read(const QString &transcript,
                                               const QList<ClaudeBackgroundTask> &tasks) {
    constexpr qsizetype kMostRemembered = 200;   // agents; far more than run at once
    if (m_agents.size() > kMostRemembered) m_agents.clear();
    const QString folder = claudehelperfiles::folderOf(QFileInfo(transcript));
    QList<ClaudeAgentCard> cards;
    for (const ClaudeBackgroundTask &t : tasks) {
        if (t.finished || t.kind != ClaudeBackgroundTask::Kind::Agent) continue;
        const QFileInfo own(folder + QStringLiteral("/agent-%1.jsonl").arg(t.id));
        Agent &agent = m_agents[own.filePath()];
        if (!ClaudeTranscript::canResume(own.filePath(), agent.cursor)) agent = {};
        if (agent.type.isEmpty()) agent.type = typeOf(claudehelperfiles::metaOf(own));
        ClaudeTranscript::walkFrom(own.filePath(), agent.cursor,
                                   [&agent](const QJsonObject &ev, qint64) { agent.fold(ev); },
                                   ClaudeTranscript::Sidechains::Keep);
        cards.append({t.description, agent.type, agent.doing(), t.startedAt});
    }
    std::stable_sort(cards.begin(), cards.end(), [](const ClaudeAgentCard &a, const ClaudeAgentCard &b) {
        return a.startedAt < b.startedAt;
    });
    return cards;
}
