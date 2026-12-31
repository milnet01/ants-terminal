// ANTS-4746 — session_returns seam. Contract:
// tests/features/session_returns/spec.md.

#include "sessionreturnsverb.h"

#include "mcprefusal.h"
#include "sessioncostverb.h"
#include "sessiondigest.h"
#include "utf8cut.h"

#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>

#include <algorithm>

namespace SessionReturns {
namespace {

struct Return {
    QString label;
    QString status;
    QByteArray text;
};

// Claude Code writes these three characters of a notice as entities.
QString unescape(QString s) {
    s.replace(QLatin1String("&lt;"), QLatin1String("<"));
    s.replace(QLatin1String("&gt;"), QLatin1String(">"));
    s.replace(QLatin1String("&amp;"), QLatin1String("&"));
    return s;
}

// The text of the first <name>…</name> in `s`.
QString tagText(const QString &s, const QString &name) {
    const QString open = QLatin1Char('<') + name + QLatin1Char('>');
    const qsizetype from = s.indexOf(open);
    if (from < 0)
        return {};
    const qsizetype start = from + open.size();
    const qsizetype end = s.indexOf(QStringLiteral("</") + name + QLatin1Char('>'), start);
    return end < 0 ? QString() : s.mid(start, end - start);
}

// A content value's text: the string itself, or its text blocks joined.
QString textOf(const QJsonValue &content) {
    if (content.isString())
        return content.toString();
    QStringList parts;
    for (const QJsonValue &b : content.toArray())
        if (b.toObject().value(QStringLiteral("type")).toString() == QLatin1String("text"))
            parts << b.toObject().value(QStringLiteral("text")).toString();
    return parts.join(QLatin1Char('\n'));
}

class Collector {
public:
    std::vector<Return> returns;

    void take(const QJsonObject &entry) {
        const QString type = entry.value(QStringLiteral("type")).toString();
        if (type == QLatin1String("queue-operation")) {
            // Some of these records carry no content; textOf gives "".
            notice(textOf(entry.value(QStringLiteral("content"))));
        } else if (type == QLatin1String("attachment")) {
            const QJsonObject a = entry.value(QStringLiteral("attachment")).toObject();
            notice(textOf(a.value(QStringLiteral("prompt"))));
        } else if (type == QLatin1String("assistant")) {
            rememberAgentCalls(entry);
        } else if (type == QLatin1String("user")) {
            const QJsonValue content = entry.value(QStringLiteral("message"))
                                           .toObject().value(QStringLiteral("content"));
            notice(textOf(content));
            waitedFor(entry, content.toArray());
        }
    }

private:
    QHash<QString, QString> m_descriptions;  // Agent tool_use id -> description
    QSet<QByteArray> m_seen;

    void add(const QString &agentId, const QString &label, const QString &status,
             const QString &text) {
        // One notice is written as an enqueue, a remove and an attachment.
        const QByteArray bytes = text.toUtf8();
        const QByteArray key = agentId.toUtf8() + '\0' + bytes;
        if (m_seen.contains(key))
            return;
        m_seen.insert(key);
        returns.push_back({label.isEmpty() ? agentId : label, status, bytes});
    }

    // A <task-notification> with a <result>. The result runs to the last
    // closing tag, so one that quotes the tag stays whole.
    void notice(const QString &s) {
        if (!s.trimmed().startsWith(QLatin1String("<task-notification>")))
            return;
        const qsizetype open = s.indexOf(QLatin1String("<result>"));
        const qsizetype close = s.lastIndexOf(QLatin1String("</result>"));
        const qsizetype start = open + qsizetype(qstrlen("<result>"));
        if (open < 0 || close < start)
            return;
        const QString head = s.left(open);
        add(tagText(head, QStringLiteral("task-id")),
            unescape(tagText(head, QStringLiteral("summary"))),
            tagText(head, QStringLiteral("status")),
            unescape(s.mid(start, close - start)));
    }

    void rememberAgentCalls(const QJsonObject &entry) {
        const QJsonArray content = entry.value(QStringLiteral("message"))
                                       .toObject().value(QStringLiteral("content")).toArray();
        for (const QJsonValue &v : content) {
            const QJsonObject c = v.toObject();
            const QString name = c.value(QStringLiteral("name")).toString();
            if (name == QLatin1String("Agent") || name == QLatin1String("Task"))
                m_descriptions.insert(
                    c.value(QStringLiteral("id")).toString(),
                    c.value(QStringLiteral("input")).toObject()
                        .value(QStringLiteral("description")).toString());
        }
    }

    // An agent the session waited for returns in the call's own result.
    void waitedFor(const QJsonObject &entry, const QJsonArray &blocks) {
        const QJsonObject r = entry.value(QStringLiteral("toolUseResult")).toObject();
        const QString agentId = r.value(QStringLiteral("agentId")).toString();
        const QString status = r.value(QStringLiteral("status")).toString();
        if (agentId.isEmpty() || status != QLatin1String("completed"))
            return;
        const QString text = textOf(r.value(QStringLiteral("content")));
        if (text.isEmpty())
            return;
        QString label;
        for (const QJsonValue &v : blocks) {
            const QString d = m_descriptions.value(
                v.toObject().value(QStringLiteral("tool_use_id")).toString());
            if (!d.isEmpty())
                label = QStringLiteral("Agent \"%1\"").arg(d);
        }
        add(agentId, label, status, text);
    }
};

std::vector<Return> readReturns(QFile &f, bool sidechainIsOwn) {
    Collector c;
    while (!f.atEnd()) {
        const QByteArray raw = f.readLine();
        // Most lines are neither; skip them unparsed.
        if (!raw.contains("task-notification") && !raw.contains("\"agentId\"")
            && !raw.contains("\"Agent\"") && !raw.contains("\"Task\""))
            continue;
        const QJsonObject entry = QJsonDocument::fromJson(raw).object();
        if (!sidechainIsOwn && entry.value(QStringLiteral("isSidechain")).toBool())
            continue;
        c.take(entry);
    }
    return std::move(c.returns);
}

QString firstLine(const QByteArray &text) {
    const QByteArray t = text.trimmed();
    const qsizetype nl = t.indexOf('\n');
    const QByteArray line = nl < 0 ? t : t.left(nl);
    return QString::fromUtf8(Utf8Cut::prefix(line, kFirstLineBytes));
}

QJsonObject refuse(const char *code, const QString &why) {
    return mcp::refusal(QLatin1String(code), QStringLiteral("session_returns: ") + why);
}

}  // namespace

QJsonObject run(const QStringList &projectsDirs, const QString &cwd,
                const QJsonObject &args, qint64 nowMs) {
    if (args.contains("mode") || args.contains("session")) {
        if (args["mode"] != "digest" || args.contains("index") || args.contains("offset")
            || args.contains("max_bytes") || (args.contains("session") && args.contains("session_id")))
            return refuse("bad_args", "use mode digest with at most one session id and no paging");
        const auto id = args.contains("session") ? args.value("session") : args.value("session_id");
        const bool inferred = id.isUndefined();
        if (!inferred && (!SessionCost::isSessionId(id.toString()) || id.toString().contains('\n')))
            return refuse("bad_args", "give a session id from this project");
        auto files = SessionDigest::sessions(SessionCost::folderFor(projectsDirs, cwd), cwd);
        if (!inferred)
            files.removeIf([&](const QFileInfo &file) { return file.completeBaseName() != id.toString(); });
        const auto newest = SessionCost::newestOf(files, nowMs);
        const auto facts = SessionDigest::read(newest.path, cwd);
        if (facts.session.isEmpty())
            return refuse("not_found", "no readable transcript for this session in this project");
        QJsonObject reply{{"ok", true}, {"session_inferred", inferred}, {"digest", facts.json()}};
        if (inferred) reply["other_active_sessions"] = newest.othersActive;
        return reply;
    }
    const QString sessionId = args.value(QStringLiteral("session_id")).toString();
    const bool named = args.contains(QStringLiteral("session_id"));
    if (named && !SessionCost::isSessionId(sessionId))
        return refuse("bad_args",
                      QStringLiteral("session_id \"%1\" is not a session id").arg(sessionId));

    const QString folder = SessionCost::folderFor(projectsDirs, cwd);
    if (folder.isEmpty())
        return refuse("not_found", QStringLiteral("no transcript folder for %1").arg(cwd));

    QString path;
    int othersActive = 0;
    if (named) {
        path = SessionCost::transcriptPathFor(folder, sessionId);
    } else {
        const SessionCost::Newest newest = SessionCost::newestSession(folder, nowMs);
        path = newest.path;
        othersActive = newest.othersActive;
    }
    QFile f(path);
    if (path.isEmpty() || !f.open(QIODevice::ReadOnly))
        return refuse("not_found",
                      named ? QStringLiteral("no transcript %1 under %2").arg(sessionId, folder)
                            : QStringLiteral("no transcript in %1").arg(folder));
    const std::vector<Return> returns =
        readReturns(f, SessionCost::isAgentTranscript(path));
    const int count = static_cast<int>(returns.size());

    QJsonObject r{{QStringLiteral("ok"), true},
                  {QStringLiteral("count"), count},
                  {QStringLiteral("session_id"), QFileInfo(path).completeBaseName()},
                  {QStringLiteral("session_inferred"), !named}};
    if (!named)
        r[QStringLiteral("other_active_sessions")] = othersActive;

    if (!args.contains(QStringLiteral("index"))) {
        QJsonArray list;
        for (int i = 0; i < count; ++i) {
            const Return &x = returns[i];
            QJsonObject row{{QStringLiteral("index"), i},
                            {QStringLiteral("label"), x.label},
                            {QStringLiteral("bytes"), static_cast<qint64>(x.text.size())},
                            {QStringLiteral("first_line"), firstLine(x.text)}};
            if (!x.status.isEmpty() && x.status != QLatin1String("completed"))
                row[QStringLiteral("status")] = x.status;
            list.append(row);
        }
        r[QStringLiteral("returns")] = list;
        return r;
    }

    const int index = args.value(QStringLiteral("index")).toInt(-1);
    if (index < 0 || index >= count)
        return refuse("bad_args",
                      QStringLiteral("index is out of range: the transcript holds %1 returns")
                          .arg(count));
    const Return &x = returns[index];
    const int cap = std::clamp(args.value(QStringLiteral("max_bytes")).toInt(kDefaultMaxBytes),
                               1, kMaxMaxBytes);
    const qsizetype from = Utf8Cut::prefix(
        x.text, std::max(0, args.value(QStringLiteral("offset")).toInt(0))).size();
    qsizetype to = from + Utf8Cut::prefix(x.text.mid(from), cap).size();
    // A cap smaller than the next character takes that character whole, so a
    // caller paging on next_offset always advances.
    if (to <= from && from < x.text.size()) {
        to = from + 1;
        while (to < x.text.size() && (static_cast<unsigned char>(x.text.at(to)) & 0xC0) == 0x80)
            ++to;
    }
    r[QStringLiteral("index")] = index;
    r[QStringLiteral("label")] = x.label;
    r[QStringLiteral("status")] = x.status;
    r[QStringLiteral("bytes")] = static_cast<qint64>(x.text.size());
    r[QStringLiteral("offset")] = static_cast<qint64>(from);
    r[QStringLiteral("text")] = QString::fromUtf8(x.text.mid(from, to - from));
    const bool truncated = to < x.text.size();
    r[QStringLiteral("truncated")] = truncated;
    if (truncated)
        r[QStringLiteral("next_offset")] = static_cast<qint64>(to);
    return r;
}

}  // namespace SessionReturns
