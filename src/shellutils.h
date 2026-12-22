#pragma once

#include <QRegularExpression>
#include <QString>
#include <QStringLiteral>

// `s` in single quotes, always: a shell expands nothing in it, spaces and all.
inline QString singleQuote(const QString &s) {
    QString quoted = s;
    quoted.replace(QChar('\''), QStringLiteral("'\\''"));
    return QStringLiteral("'") + quoted + QStringLiteral("'");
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
