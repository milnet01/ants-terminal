#include "diffcomments.h"

#include "gitwrap.h"

#include <QRegularExpression>

namespace diffcomments {

std::optional<Line> lineAt(const QStringList &lines, qsizetype index) {
    if (index < 0 || index >= lines.size()) return std::nullopt;

    qsizetype header = index;
    while (header >= 0 && !lines.at(header).startsWith(QLatin1String("diff --git ")))
        --header;
    if (header < 0) return std::nullopt;
    const QString path = GitWrap::diffGitHeaderPath(lines.at(header));
    if (path.isEmpty()) return std::nullopt;

    static const QRegularExpression hunkHeader(
        QStringLiteral(R"(^@@ -([0-9]+)(?:,([0-9]+))? \+([0-9]+)(?:,([0-9]+))? @@)"));
    QString oldPath = path;
    bool sawHunk = false;
    qint64 oldNumber = 0, newNumber = 0;
    int oldLeft = 0, newLeft = 0;
    for (qsizetype i = header + 1; i <= index; ++i) {
        const QString &line = lines.at(i);
        if (line == QLatin1String("\\ No newline at end of file")) continue;

        if (oldLeft || newLeft) {
            const bool removed = line.startsWith(QLatin1Char('-'));
            const bool added = line.startsWith(QLatin1Char('+'));
            const bool context = line.startsWith(QLatin1Char(' '));
            if ((removed && oldLeft) || (added && newLeft) || (context && oldLeft && newLeft)) {
                if (i == index) {
                    return Line{removed ? oldPath : path, removed ? oldNumber : newNumber,
                                removed, line.mid(1)};
                }
                if (!added) { ++oldNumber; --oldLeft; }
                if (!removed) { ++newNumber; --newLeft; }
                continue;
            }
            oldLeft = newLeft = 0;
        }

        if (line.isEmpty() || line.startsWith(QLatin1String("diff --"))) break;
        if (!sawHunk && line.startsWith(QLatin1String("--- "))) {
            const QString source = GitWrap::diffHeaderPath(line);
            if (!source.isEmpty()) oldPath = source;
        }
        const auto match = hunkHeader.match(line);
        if (!match.hasMatch()) continue;
        sawHunk = true;
        bool oldStartOk, newStartOk, oldCountOk = true, newCountOk = true;
        oldNumber = match.captured(1).toInt(&oldStartOk);
        newNumber = match.captured(3).toInt(&newStartOk);
        oldLeft = match.capturedLength(2) ? match.captured(2).toInt(&oldCountOk) : 1;
        newLeft = match.capturedLength(4) ? match.captured(4).toInt(&newCountOk) : 1;
        if (!oldStartOk || !newStartOk || !oldCountOk || !newCountOk) return std::nullopt;
    }
    return std::nullopt;
}

QString message(const QList<Comment> &comments,
                const std::function<QString(const QString &)> &clean) {
    QString result = QStringLiteral("My comments on the uncommitted changes:");
    constexpr qsizetype maxQuote = 120;
    for (const Comment &comment : comments) {
        const Line &line = comment.line;
        QString quote = clean(line.code).trimmed();
        if (quote.size() > maxQuote) {
            qsizetype end = 0;
            qsizetype lastCharacter = 0;
            for (qsizetype count = 0; count < maxQuote && end < quote.size(); ++count) {
                lastCharacter = end;
                if (quote.at(end++).isHighSurrogate() && end < quote.size()
                    && quote.at(end).isLowSurrogate())
                    ++end;
            }
            if (end < quote.size()) quote = quote.left(lastCharacter) + QChar(0x2026);
        }
        result += QStringLiteral("\n\n%1:%2%3  `%4`\n%5")
            .arg(clean(line.path), QString::number(line.number),
                 line.removed ? QStringLiteral(" (removed line)") : QString(),
                 quote, clean(comment.text).trimmed());
    }
    return result;
}

}  // namespace diffcomments
