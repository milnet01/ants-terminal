#pragma once

// ANTS-7286 — the one C-family rule for a `'`: a digit separator inside a
// number token (`1'000`, `0xFF'FF`), or the start of a character literal
// (`'a'`, `L'{'`, `u8'('`). Every C-family scanner asks this, so they
// agree on prefixed literals.

#include <QStringView>

namespace DigitSeparator {

// True when the `'` at text[i] continues a number token: the run of letters
// and digits right before it starts with a digit. A prefix such as `L` or
// `u8` starts with a letter, so its `'` opens a literal.
inline bool at(QStringView text, qsizetype i) {
    qsizetype t = i;
    while (t > 0 && text.at(t - 1).isLetterOrNumber()) --t;
    return t < i && text.at(t).isDigit();
}

}  // namespace DigitSeparator

namespace CharLiteral {

// True when the `'` at text[i] opens a character literal: not a digit
// separator, and not a Rust lifetime, a `'` before a name that does not close
// straight after it (`&'a str`). `'a'`, `'\n'`, `L'x'` and `'RIFF'` open one.
inline bool opensAt(QStringView text, qsizetype i) {
    if (DigitSeparator::at(text, i)) return false;
    qsizetype j = i + 1;
    const auto identChar = [&](qsizetype k) {
        return text.at(k).isLetterOrNumber() || text.at(k) == u'_';
    };
    if (j >= text.size() || text.at(j).isDigit() || !identChar(j)) return true;
    while (j < text.size() && identChar(j)) ++j;
    return j < text.size() && text.at(j) == u'\'';
}

}  // namespace CharLiteral
