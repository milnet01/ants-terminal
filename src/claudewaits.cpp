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

struct Paragraph {
    QStringList questions;
    QStringList options;          // the list items after the last question
    bool        onlyOptions = true;
};

// A list item, a heading and a table cell are each read by themselves.
Paragraph readParagraph(const QString &paragraph) {
    static const QRegularExpression listItem(QStringLiteral("^\\s*(?:[-*+]|\\w{1,2}[.)])\\s+"));
    static const QRegularExpression heading(QStringLiteral("^\\s*#+\\s+"));
    static const QRegularExpression link(QStringLiteral("\\[([^\\[\\]]*)\\]\\([^()]*\\)"));
    // An underscore inside a word is part of a name.
    static const QRegularExpression markup(QStringLiteral("[*`]+|(?<!\\w)_+|_+(?!\\w)"));
    // A full stop before a small letter or a digit is an abbreviation's.
    static const QRegularExpression betweenSentences(QStringLiteral(
        "(?<=[!?])\\s+|(?<=[.!?][\\p{Pe}\\p{Pf}\"'])\\s+|(?<=\\.)\\s+(?![\\p{Ll}\\d])|(?<=[。！？])"));
    static const QRegularExpression question(QStringLiteral("[?？][\\p{Pe}\\p{Pf}\"']*$"));

    struct Text {
        QString text;
        bool    item = false;
    };
    QList<Text> texts;
    const QStringList lines = paragraph.split(QLatin1Char('\n'));
    for (QString line : lines) {
        if (line.trimmed().startsWith(QLatin1Char('|'))) {
            const QStringList cells = line.split(QLatin1Char('|'));
            for (const QString &cell : cells) texts.append({cell});
        } else if (heading.match(line).hasMatch()) {
            texts << Text{line.remove(heading)} << Text{};
        } else if (listItem.match(line).hasMatch()) {
            texts.append({line.remove(listItem), true});
        } else if (texts.isEmpty() || (texts.last().item && !line.startsWith(QLatin1Char(' ')))) {
            texts.append({line});
        } else {
            texts.last().text += QLatin1Char(' ') + line;
        }
    }
    Paragraph read;
    for (Text &t : texts) {
        t.text = t.text.replace(link, QStringLiteral("\\1")).remove(markup).simplified();
        if (t.text.isEmpty()) continue;
        const qsizetype before = read.questions.size();
        const QStringList sentences = t.text.split(betweenSentences);
        for (const QString &sentence : sentences)
            if (question.match(sentence).hasMatch()) read.questions.append(sentence);
        if (read.questions.size() > before) read.options.clear();
        else if (t.item) read.options.append(t.text);
        if (!t.item || read.questions.size() > before) read.onlyOptions = false;
    }
    return read;
}

// The answers are typed to Claude as they stand, so they are not translated.
QStringList answersTo(const QString &text, bool alone, const QStringList &options, bool recommends) {
    // A question that opens so, perhaps after a lead-in, takes a yes or a no.
    static const QRegularExpression yesOrNo(
        QStringLiteral("^(?:[^,:]*[,:] )?(?:shall|should|may|can|could|do|does|did|is|are|will|would|want|have|has)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    // Claude Code takes these as commands.
    static const QRegularExpression command(QStringLiteral("^(?:[/!#]|(?:exit|quit)$)"),
                                            QRegularExpression::CaseInsensitiveOption);
    // "A, B or C"
    static const QRegularExpression letters(QStringLiteral("\\b[A-Z](?:, [A-Z])*,? or [A-Z]\\b"));
    static const QRegularExpression letter(QStringLiteral("\\b[A-Z]\\b"));
    constexpr qsizetype kMostOptions = 6;

    QStringList answers;
    if (recommends) answers.append(QStringLiteral("As you recommend"));
    // Two questions cannot share one yes.
    if (!alone) return answers;
    if (yesOrNo.match(text).hasMatch() && !text.contains(QLatin1String(" or ")))
        answers << QStringLiteral("Yes") << QStringLiteral("No");
    else if (options.size() > 1 && options.size() <= kMostOptions && options.filter(command).isEmpty())
        answers += options;
    else
        for (auto it = letter.globalMatch(letters.match(text).captured()); it.hasNext();)
            answers.append(it.next().captured());
    return answers;
}

}  // namespace

ClaudeQuestion claudeClosingQuestion(const QString &reply) {
    static const QRegularExpression codeBlock(QStringLiteral("^\\s*(```|~~~).*?(^\\s*\\1|\\z)"),
                                              QRegularExpression::MultilineOption
                                                  | QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression blankLines(QStringLiteral("\\n\\s*\\n"));
    static const QRegularExpression recommends(QStringLiteral("\\bI(?:['’]d| would)? recommend\\b"));
    // A reply can go on after its question, say with how to resume.
    constexpr qsizetype kParagraphs = 3;

    QStringList paragraphs = QString(reply).remove(codeBlock).trimmed().split(blankLines, Qt::SkipEmptyParts);
    paragraphs = paragraphs.last(qMin(kParagraphs, paragraphs.size()));
    QString last;
    QStringList options;
    qsizetype questions = 0;
    for (const QString &paragraph : std::as_const(paragraphs)) {
        const Paragraph here = readParagraph(paragraph);
        if (!here.questions.isEmpty()) {
            last = here.questions.last();
            options = here.options;
        } else if (options.isEmpty() && here.onlyOptions) {
            options = here.options;   // in a list of their own under the question
        }
        questions += here.questions.size();
    }
    if (last.isEmpty()) return {};
    return {last, answersTo(last, questions == 1, options, !paragraphs.filter(recommends).isEmpty())};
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
    const ClaudeQuestion question = claudeClosingQuestion(end.reply);
    if (question.text.isEmpty()) return std::nullopt;
    return ClaudeWait{QObject::tr("Asks: %1").arg(claudetoolcall::oneLine(question.text)), since, question.answers};
}
