// Quotes text so a shell reads it as one plain word.

#pragma once

#include <QFileInfo>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QStringLiteral>

#include <algorithm>

// Whether `shell`, a program's path or name, reads a single-quoted word and
// "$(...)" as a POSIX shell does. Text for any other shell is not typed.
// fish differs in one way: inside the quotes it reads \\ and \' as escapes,
// which singleQuote() allows for.
inline bool quotesLikePosix(const QString &shell) {
    static const QStringList kShells{
        QStringLiteral("bash"), QStringLiteral("zsh"),  QStringLiteral("sh"),
        QStringLiteral("dash"), QStringLiteral("ksh"),  QStringLiteral("mksh"),
        QStringLiteral("fish")};
    return kShells.contains(QFileInfo(shell).fileName());
}

// Any control character: C0 with the line breaks and tab, DEL, or C1.
inline bool hasControlChar(const QString &s) {
    return std::any_of(s.cbegin(), s.cend(),
                       [](QChar c) { return c.category() == QChar::Other_Control; });
}

// `s` in single quotes, always: a shell expands nothing in it, spaces and all.
inline QString singleQuote(const QString &s) {
    QString quoted = QStringLiteral("'");
    for (const QChar c : s) {
        if (c == QLatin1Char('\'')) quoted += QLatin1String("'\\''");
        // Outside the single quotes, where fish reads it as the others do.
        else if (c == QLatin1Char('\\')) quoted += QLatin1String("'\"\\\\\"'");
        else quoted += c;
    }
    return quoted + QLatin1Char('\'');
}

// Shell-quote a string for safe inclusion in a shell command line. Returns
// the value wrapped in single quotes (with any embedded single quotes
// backslash-escaped) when it contains any character outside the safe set;
// empty strings become ''. Strings made entirely of safe characters are
// returned as-is so ordinary paths don't accumulate cosmetic quoting.
//
// The set is a whitelist, so every shell special is quoted without being
// listed: anything not `[A-Za-z0-9_\-./:@%+,]+` gets quoted. A single quote
// inside the value is escaped as `'\''` (close-quote, escaped quote,
// reopen-quote) — POSIX shell standard.
//
// ANTS-5060 — anchored with \A and \z, not ^ and $: `$` also matches before
// a final newline, so "host\n" came back unquoted and split the command.
inline QString shellQuote(const QString &s) {
    if (s.isEmpty()) return QStringLiteral("''");
    static const QRegularExpression kShellSafe(
        QStringLiteral("\\A[A-Za-z0-9_\\-./:@%+,]+\\z"));
    if (kShellSafe.match(s).hasMatch())
        return s;
    return singleQuote(s);
}
