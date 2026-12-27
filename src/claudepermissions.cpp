#include "claudepermissions.h"

#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>

#include <algorithm>

#include "claudehelperfiles.h"
#include "claudetranscriptwalker.h"

namespace {

struct Call {
    qint64  atMs = 0;
    QString tool;
    QString target;
};

QString oneLine(const QString &text) {
    constexpr qsizetype kMaxChars = 300;
    const QString line = text.left(4 * kMaxChars).simplified();
    return line.size() > kMaxChars ? line.first(kMaxChars) + QStringLiteral("…") : line;
}

// What a call acts on: the first of these its input has, else the whole input.
QString targetOf(const QJsonObject &input) {
    for (const char *key : {"command", "file_path", "notebook_path", "path", "url", "query",
                            "pattern", "skill", "to", "description"})
        if (const QString value = oneLine(input.value(QLatin1String(key)).toString()); !value.isEmpty())
            return value;
    return input.isEmpty() ? QString()
                           : oneLine(QString::fromUtf8(QJsonDocument(input).toJson(QJsonDocument::Compact)));
}

// Claude Code's own words for what decided a check, in plain ones. A word this
// list does not know is shown as Claude Code wrote it.
QString whyOf(const QJsonObject &decision) {
    const QString type = decision.value(QStringLiteral("reasonType")).toString();
    if (type == QLatin1String("mode")) return QObject::tr("The permission mode");
    if (type == QLatin1String("rule"))
        return decision.value(QStringLiteral("ruleSource")).toString() == QLatin1String("cliArg")
                   ? QObject::tr("A rule given when Claude Code was started")
                   : QObject::tr("A rule in the settings");
    if (type == QLatin1String("classifier")) return QObject::tr("The automatic check");
    if (type == QLatin1String("subcommandResults"))
        return QObject::tr("Each part of the command was checked");
    if (type == QLatin1String("hook")) return QObject::tr("A hook");
    if (type == QLatin1String("safetyCheck")) return QObject::tr("A safety check");
    if (type == QLatin1String("other")) return QObject::tr("Claude Code itself");
    return type;
}

ClaudePermission permissionFrom(const QJsonObject &decision) {
    const bool accepted = decision.value(QStringLiteral("decision")).toString() == QLatin1String("accept");
    const bool hasReason = decision.contains(QStringLiteral("reasonType"));
    // A rule the user saved earlier also names the user as its source; only a
    // check no rule or hook settled was put to them now.
    const bool asked = !hasReason
        && decision.value(QStringLiteral("source")).toString().startsWith(QLatin1String("user"));
    ClaudePermission p;
    if (asked) {
        p.outcome = accepted ? ClaudePermission::Outcome::YouAllowed
                             : ClaudePermission::Outcome::YouRefused;
        const QString scope = decision.value(QStringLiteral("grantScope")).toString();
        p.why = !accepted || scope.isEmpty()       ? QObject::tr("You answered")
              : scope == QLatin1String("once")     ? QObject::tr("You answered, for this once")
                                                   : QObject::tr("You answered, for later calls too");
        return p;
    }
    p.outcome = accepted ? ClaudePermission::Outcome::Allowed : ClaudePermission::Outcome::Refused;
    p.why = hasReason ? whyOf(decision) : QObject::tr("No permission needed");
    return p;
}

// Adds the checks one transcript file records.
void readFile(const QString &path, const QString &agent, const std::atomic_bool &stop,
              QList<ClaudePermission> &out) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return;
    QHash<QString, Call> calls;   // by tool_use id
    while (!file.atEnd() && !stop) {
        const QByteArray line = file.readLine();
        // Most of a transcript is neither, and parsing it is the cost.
        const bool isResult = line.contains("\"permissionDecision\"");
        if (!isResult && !line.contains("\"tool_use\"")) continue;
        const QJsonObject ev = QJsonDocument::fromJson(line).object();
        const QJsonObject decision = ev.value(QStringLiteral("permissionDecision")).toObject();
        const qint64 atMs = ClaudeTranscript::parseIsoMs(ev.value(QStringLiteral("timestamp")).toString());
        const QJsonArray parts = ev.value(QStringLiteral("message")).toObject()
                                     .value(QStringLiteral("content")).toArray();
        for (const QJsonValue &value : parts) {
            const QJsonObject part = value.toObject();
            const QString type = part.value(QStringLiteral("type")).toString();
            if (type == QLatin1String("tool_use")) {
                calls.insert(part.value(QStringLiteral("id")).toString(),
                             {atMs, part.value(QStringLiteral("name")).toString(),
                              targetOf(part.value(QStringLiteral("input")).toObject())});
            } else if (type == QLatin1String("tool_result") && !decision.isEmpty()) {
                const Call call = calls.take(part.value(QStringLiteral("tool_use_id")).toString());
                // The user's answer to a question is recorded as a permission.
                if (call.tool == QLatin1String("AskUserQuestion")) continue;
                ClaudePermission p = permissionFrom(decision);
                p.atMs = call.atMs > 0 ? call.atMs : atMs;
                p.tool = call.tool;
                p.target = call.target;
                p.agent = agent;
                out.append(p);
            }
        }
    }
}

// What the agent was started to do.
QString agentName(const QFileInfo &transcript) {
    const QJsonObject meta = claudehelperfiles::metaOf(transcript);
    for (const char *key : {"description", "agentType"})
        if (const QString name = meta.value(QLatin1String(key)).toString().simplified(); !name.isEmpty())
            return name;
    return QObject::tr("A helper agent");
}

}  // namespace

QList<ClaudePermission> claudepermissions::read(const QString &transcript,
                                                const std::atomic_bool &stop) {
    QList<ClaudePermission> out;
    readFile(transcript, {}, stop, out);
    const QFileInfoList agents =
        claudehelperfiles::transcriptsIn(claudehelperfiles::folderOf(QFileInfo(transcript)));
    for (const QFileInfo &agent : agents) readFile(agent.filePath(), agentName(agent), stop, out);
    std::stable_sort(out.begin(), out.end(), [](const ClaudePermission &a, const ClaudePermission &b) {
        return a.atMs > b.atMs;
    });
    return out;
}
