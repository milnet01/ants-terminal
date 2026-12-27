#include "claudewaits.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QRegularExpression>
#include <QStringList>

#include "claudetoolcall.h"

namespace {

// Whether the user spoke to Claude. A local command (/mcp) and a shell command
// (!ls) do not answer what Claude asked.
bool isMessage(const QJsonObject &ev) {
    if (ev.value(QStringLiteral("type")).toString() != QLatin1String("user") || !ClaudeTranscript::isPrompt(ev))
        return false;
    const QString text = ev.value(QStringLiteral("message"))[QStringLiteral("content")].toString();
    return !text.startsWith(QLatin1String("<command-name>"))
           && !text.startsWith(QLatin1String("<local-command-")) && !text.startsWith(QLatin1String("<bash-"));
}

}  // namespace

QString claudeClosingQuestion(const QString &reply) {
    static const QRegularExpression codeBlock(QStringLiteral("^\\s*(```|~~~).*?(^\\s*\\1|\\z)"),
                                              QRegularExpression::MultilineOption
                                                  | QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression listItem(QStringLiteral("^\\s*(?:[-*+]|\\w{1,2}[.)])\\s+"));
    static const QRegularExpression heading(QStringLiteral("^\\s*#+\\s+"));
    static const QRegularExpression blankLines(QStringLiteral("\\n\\s*\\n"));
    static const QRegularExpression link(QStringLiteral("\\[([^\\[\\]]*)\\]\\([^()]*\\)"));
    // An underscore inside a word is part of a name.
    static const QRegularExpression markup(QStringLiteral("[*`]+|(?<!\\w)_+|_+(?!\\w)"));
    // A full stop before a small letter or a digit is an abbreviation's.
    static const QRegularExpression betweenSentences(QStringLiteral(
        "(?<=[!?])\\s+|(?<=[.!?][\\p{Pe}\\p{Pf}\"'])\\s+|(?<=\\.)\\s+(?![\\p{Ll}\\d])|(?<=[。！？])"));
    static const QRegularExpression question(QStringLiteral("[?？][\\p{Pe}\\p{Pf}\"']*$"));

    // A list item, a heading and a table cell are each a text of their own.
    const auto lastQuestionIn = [](const QString &paragraph) {
        QStringList texts{QString()};
        const QStringList lines = paragraph.split(QLatin1Char('\n'));
        for (QString line : lines) {
            if (line.trimmed().startsWith(QLatin1Char('|'))) {
                texts += line.split(QLatin1Char('|'));
            } else if (heading.match(line).hasMatch()) {
                texts << line.remove(heading) << QString();
            } else if (listItem.match(line).hasMatch()) {
                texts.append(line.remove(listItem));
            } else {
                texts.last() += QLatin1Char(' ') + line;
            }
        }
        QString last;
        for (QString &text : texts) {
            const QStringList sentences = text.replace(link, QStringLiteral("\\1")).remove(markup).simplified()
                                              .split(betweenSentences);
            for (const QString &sentence : sentences)
                if (question.match(sentence).hasMatch()) last = sentence;
        }
        return last;
    };
    QStringList paragraphs = QString(reply).remove(codeBlock).trimmed().split(blankLines, Qt::SkipEmptyParts);
    // A reply can go on after its question, say with how to resume.
    constexpr int kParagraphs = 3;
    for (int n = 0; n < kParagraphs && !paragraphs.isEmpty(); ++n)
        if (const QString last = lastQuestionIn(paragraphs.takeLast()); !last.isEmpty()) return last;
    return {};
}

void ClaudeWaitReader::End::fold(const QJsonObject &ev) {
    const bool claude = ev.value(QStringLiteral("type")).toString() == QLatin1String("assistant");
    const QJsonValue content = ev.value(QStringLiteral("message"))[QStringLiteral("content")];
    if (isMessage(ev)) reply.clear();
    const QJsonArray parts = content.toArray();
    for (const QJsonValue &part : parts) {
        const QString kind = part[QStringLiteral("type")].toString();
        const QJsonObject input = part[QStringLiteral("input")].toObject();
        const QString tool = part[QStringLiteral("name")].toString();
        if (kind == QLatin1String("tool_result")) {
            const QString id = part[QStringLiteral("tool_use_id")].toString();
            asking.removeIf([&id](const auto &call) { return call.first == id; });
        } else if (claude && kind == QLatin1String("text")) {
            reply = part[QStringLiteral("text")].toString();
        } else if (tool == QLatin1String("ExitPlanMode")) {
            asking.append({part[QStringLiteral("id")].toString(), QObject::tr("Asks you to approve its plan")});
        } else if (tool == QLatin1String("AskUserQuestion")) {
            QStringList questions;
            const QJsonArray asked = input.value(QStringLiteral("questions")).toArray();
            for (const QJsonValue &q : asked) questions.append(q[QStringLiteral("question")].toString());
            asking.append({part[QStringLiteral("id")].toString(),
                           QObject::tr("Asks: %1").arg(questions.join(QLatin1Char(' ')))});
        }
    }
}

std::optional<ClaudeWait> ClaudeWaitReader::read(const Chat &chat) {
    constexpr qsizetype kMostRemembered = 200;   // chats; far more than there are tabs
    constexpr qint64 kEndBytes = 1024 * 1024;
    if (m_ends.size() > kMostRemembered) m_ends.clear();
    End &end = m_ends[chat.transcript];
    if (!ClaudeTranscript::canResume(chat.transcript, end.cursor)) {
        end = {};
        end.cursor = ClaudeTranscript::cursorNearEnd(chat.transcript, kEndBytes);
    }
    ClaudeTranscript::walkFrom(chat.transcript, end.cursor,
                               [&end](const QJsonObject &ev, qint64) { end.fold(ev); });
    const qint64 since = end.cursor.latestEventMs;
    if (chat.prompting) {
        // First, since a plan can also reach Ants as a permission to leave plan mode.
        if (!end.asking.isEmpty()) return ClaudeWait{claudetoolcall::oneLine(end.asking.last().second), since};
        return ClaudeWait{chat.permission.isEmpty()
                              ? QObject::tr("Waits for your answer")
                              : QObject::tr("Asks permission: %1").arg(claudetoolcall::oneLine(chat.permission)),
                          since};
    }
    const QString question = claudeClosingQuestion(end.reply);
    if (question.isEmpty()) return std::nullopt;
    return ClaudeWait{QObject::tr("Asks: %1").arg(claudetoolcall::oneLine(question)), since};
}
