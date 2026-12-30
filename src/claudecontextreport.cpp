#include "claudecontextreport.h"

#include "claudecachereport.h"

#include <QCoreApplication>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <utility>

namespace {

constexpr int kToolsShown = 5;
// A chat that hovers at the level is not told about each time it crosses it.
constexpr int kRearmPercent = 5;

QString tr(const char *text) {
    return QCoreApplication::translate("ClaudeContextReport", text);
}

// Claude Code's row ids, in the reader's words. Two ids can share a row.
QString labelOf(const QString &id) {
    static const QHash<QString, const char *> kLabels = {
        {QStringLiteral("messages"), QT_TRANSLATE_NOOP("ClaudeContextReport", "The conversation")},
        {QStringLiteral("memory_files"), QT_TRANSLATE_NOOP("ClaudeContextReport", "Your instructions (CLAUDE.md, memory)")},
        {QStringLiteral("system_prompt"), QT_TRANSLATE_NOOP("ClaudeContextReport", "Claude Code itself")},
        {QStringLiteral("system_tools"), QT_TRANSLATE_NOOP("ClaudeContextReport", "Claude Code itself")},
        {QStringLiteral("skills"), QT_TRANSLATE_NOOP("ClaudeContextReport", "Skills, agents and MCP tools")},
        {QStringLiteral("custom_agents"), QT_TRANSLATE_NOOP("ClaudeContextReport", "Skills, agents and MCP tools")},
        {QStringLiteral("mcp_tools"), QT_TRANSLATE_NOOP("ClaudeContextReport", "Skills, agents and MCP tools")},
        {QStringLiteral("mcp_instructions"), QT_TRANSLATE_NOOP("ClaudeContextReport", "Skills, agents and MCP tools")},
    };
    return tr(kLabels.value(id, QT_TRANSLATE_NOOP("ClaudeContextReport", "Other")));
}

QString toolLabel(const QString &name) {
    if (name == QLatin1String("Read")) return tr("Files it read");
    if (name == QLatin1String("Bash")) return tr("Commands it ran");
    return name;
}

struct Rows {
    QList<ClaudeContextReport::Row> list;

    void add(const QString &label, qint64 tokens) {
        const auto at = std::ranges::find(list, label, &ClaudeContextReport::Row::label);
        if (at != list.end()) at->tokens += tokens;
        else list.append({.label = label, .tokens = tokens});
    }
};

qint64 tokensOf(const QJsonObject &o, const char *key) {
    return qRound64(o.value(QLatin1String(key)).toDouble());
}

// The largest tools' shares of the row about tools. `scale` is that row's.
QList<ClaudeContextReport::Row> toolRows(const QJsonObject &messages, double scale) {
    Rows tools;
    for (const QJsonValue &v : messages.value(QLatin1String("toolCallsByType")).toArray()) {
        const QJsonObject tool = v.toObject();
        tools.add(toolLabel(tool.value(QLatin1String("name")).toString()),
                  tokensOf(tool, "callTokens") + tokensOf(tool, "resultTokens"));
    }
    std::ranges::stable_sort(tools.list, std::greater(), &ClaudeContextReport::Row::tokens);
    tools.list.resize(std::min<qsizetype>(tools.list.size(), kToolsShown));
    for (ClaudeContextReport::Row &tool : tools.list) {
        tool.part = true;
        tool.tokens = qRound64(double(tool.tokens) * scale);
    }
    return tools.list;
}

}  // namespace

std::optional<ClaudeContextReport> ClaudeContextReport::read(const QString &file, const QString &ask) {
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) return std::nullopt;
    const QJsonObject answer = QJsonDocument::fromJson(f.readAll()).object();
    if (answer.value(QLatin1String("ask")).toString() != ask) return std::nullopt;

    ClaudeContextReport report;
    report.windowTokens = tokensOf(answer, "window");
    report.shrinksAtTokens = tokensOf(answer, "autoCompactAt");
    const QJsonObject messages = answer.value(QLatin1String("messages")).toObject();
    const QString toolsLabel = tr("Its tool calls and what they gave back");
    double scale = 1;
    Rows rows;
    for (const QJsonValue &v : answer.value(QLatin1String("categories")).toArray()) {
        const QJsonObject category = v.toObject();
        const QString kind = category.value(QLatin1String("kind")).toString();
        const QString id = category.value(QLatin1String("id")).toString();
        if (kind == QLatin1String("free")) report.freeTokens = tokensOf(category, "tokens");
        if (kind == QLatin1String("buffer")) report.keptTokens = tokensOf(category, "tokens");
        if (kind != QLatin1String("used")) continue;
        if (id != QLatin1String("messages") || messages.isEmpty()) {
            rows.add(labelOf(id), tokensOf(category, "tokens"));
            continue;
        }
        // What was said and done comes from the parts. What is left of the
        // category is what Claude Code attached: its own figure for that,
        // attachmentTokens, also holds text other categories count.
        const qint64 whole = tokensOf(category, "tokens");
        const qint64 tools = tokensOf(messages, "toolCallTokens") + tokensOf(messages, "toolResultTokens");
        const qint64 replies = tokensOf(messages, "assistantMessageTokens");
        const qint64 typed = tokensOf(messages, "userMessageTokens");
        const qint64 parts = tools + replies + typed;
        if (parts > whole) scale = double(whole) / double(parts);   // both are estimates
        rows.add(toolsLabel, qRound64(double(tools) * scale));
        rows.add(tr("Claude's replies"), qRound64(double(replies) * scale));
        rows.add(tr("Your messages"), qRound64(double(typed) * scale));
        rows.add(tr("Reminders and attached files"), whole - parts);
    }
    std::ranges::stable_sort(rows.list, std::greater(), &Row::tokens);
    for (const Row &row : std::as_const(rows.list)) {
        if (row.tokens <= 0) continue;   // below 0: what was attached, where the parts fill the whole
        report.rows << row;
        if (row.label == toolsLabel) report.rows << toolRows(messages, scale);
    }
    return report;
}

QString ClaudeContextReport::table(QTime counted) const {
    using claudecachereport::groupedCount;
    const auto line = [this](const QString &label, qint64 tokens, bool part) {
        const QString share = windowTokens > 0
            ? QString::number(100.0 * double(tokens) / double(windowTokens), 'f', 1) + QLatin1Char('%') : QString();
        return QStringLiteral("<tr><td>%1%2</td><td align='right'>%3</td><td align='right'>%4</td></tr>")
            .arg(part ? QStringLiteral("&nbsp;&nbsp;&nbsp;&nbsp;") : QString(), label.toHtmlEscaped(),
                 groupedCount(tokens), share);
    };
    QString html = QStringLiteral("<table cellpadding='4'><tr><th align='left'>%1</th><th align='right'>%2</th>"
                                  "<th align='right'>%3</th></tr>")
                       .arg(tr("What fills it"), tr("Tokens"), tr("Share"));
    for (const Row &row : rows) html += line(row.label, row.tokens, row.part);
    if (keptTokens > 0) html += line(tr("Kept back, for shrinking the chat"), keptTokens, false);
    html += line(tr("Free"), freeTokens, false) + QStringLiteral("</table>");
    html += QStringLiteral("<br>") + tr("Claude Code's own estimate at %1, of the %2 tokens it measures against.")
                                         .arg(counted.toString(QStringLiteral("HH:mm")), groupedCount(windowTokens));
    if (shrinksAtTokens > 0)
        html += QLatin1Char(' ') + tr("It shrinks the chat by itself at %1.").arg(groupedCount(shrinksAtTokens));
    return html;
}

QList<ClaudeFillWatch::Chat> ClaudeFillWatch::newlyFull(const QList<Chat> &chats, int level) {
    QList<Chat> found;
    QSet<QString> told;
    // A level raised past a chat it has told about leaves that chat untold.
    const bool moved = level != std::exchange(m_level, level);
    if (level > 0)
        for (const Chat &chat : chats) {
            const bool before = m_told.contains(chat.session) && !(moved && chat.percent < level);
            if (chat.percent < (before ? level - kRearmPercent : level)) continue;
            told.insert(chat.session);
            if (!before) found << chat;
        }
    m_told = std::move(told);
    return found;
}
