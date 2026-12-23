#pragma once

// The one rule for where a C++ raw string opens. A raw string may span lines,
// so each brace scanner carries the closing `)delim"` it is waiting for.

#include <QString>

namespace RawString {

// True when the `"` at line[quote] opens a raw string. `close` is then the
// text that ends it, and `open` the index of its `(`.
inline bool opensAt(const QString &line, qsizetype quote, QString *close,
                    qsizetype *open) {
    if (quote < 1 || line.at(quote - 1) != QLatin1Char('R')) return false;
    // Only an encoding prefix may precede the R; `FOR"(` is an identifier
    // followed by an ordinary string.
    qsizetype p = quote - 2;
    if (p >= 1 && line.at(p) == QLatin1Char('8') && line.at(p - 1) == QLatin1Char('u'))
        p -= 2;
    else if (p >= 0 && (line.at(p) == QLatin1Char('u') || line.at(p) == QLatin1Char('U')
                        || line.at(p) == QLatin1Char('L')))
        --p;
    if (p >= 0 && (line.at(p).isLetterOrNumber() || line.at(p) == QLatin1Char('_')))
        return false;
    constexpr qsizetype kMaxDelimiter = 16;  // the C++ limit
    for (qsizetype j = quote + 1; j < line.size() && j - quote - 1 <= kMaxDelimiter; ++j) {
        const QChar d = line.at(j);
        if (d == QLatin1Char('(')) {
            *close = QLatin1Char(')') + line.mid(quote + 1, j - quote - 1)
                     + QLatin1Char('"');
            *open = j;
            return true;
        }
        if (d.isSpace() || d == QLatin1Char(')') || d == QLatin1Char('\\')
            || d == QLatin1Char('"'))
            break;
    }
    return false;
}

}  // namespace RawString
