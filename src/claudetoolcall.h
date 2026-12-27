// Says in one line what a Claude Code tool call acts on.

#pragma once

#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

namespace claudetoolcall {

inline QString oneLine(const QString &text) {
    constexpr qsizetype kMaxChars = 300;
    const QString line = text.left(4 * kMaxChars).simplified();
    return line.size() > kMaxChars ? line.first(kMaxChars) + QStringLiteral("…") : line;
}

// The first of these the call's input has, else the whole input.
inline QString targetOf(const QJsonObject &input) {
    for (const char *key : {"command", "file_path", "notebook_path", "path", "url", "query",
                            "pattern", "skill", "to", "description", "code"})
        if (const QString value = oneLine(input.value(QLatin1String(key)).toString()); !value.isEmpty())
            return value;
    return input.isEmpty() ? QString()
                           : oneLine(QString::fromUtf8(QJsonDocument(input).toJson(QJsonDocument::Compact)));
}

}  // namespace claudetoolcall
