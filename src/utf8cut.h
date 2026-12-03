// Cutting text to a budget without splitting a character: UTF-8 bytes to a
// byte budget (ANTS-6269), and a QString to a UTF-16 unit budget without
// leaving half a surrogate pair (ANTS-6905). A new clip calls these rather
// than adding a copy.
#pragma once

#include <QByteArray>
#include <QString>

namespace Utf8Cut {

// The longest prefix of `utf8` of at most `cap` bytes that ends on a character
// boundary. A byte of the form 10xxxxxx continues a character, so the cut
// backs off past those to the character's lead byte.
inline QByteArray prefix(const QByteArray &utf8, qsizetype cap) {
    if (cap >= utf8.size()) return utf8;
    if (cap <= 0) return {};
    qsizetype n = cap;
    while (n > 0 && (static_cast<unsigned char>(utf8.at(n)) & 0xC0) == 0x80) --n;
    return utf8.left(n);
}

}  // namespace Utf8Cut

namespace Utf16Cut {

// How many leading units of `s` to keep for a budget of `n`: `n`, one fewer
// where unit n-1 is the high half of a pair, at most the whole string, and 0
// for a budget of 0 or less.
inline qsizetype prefixLength(const QString &s, qsizetype n) {
    if (n >= s.size()) return s.size();
    if (n <= 0) return 0;
    return s.at(n - 1).isHighSurrogate() ? n - 1 : n;
}

inline QString prefix(const QString &s, qsizetype n) {
    return s.left(prefixLength(s, n));
}

// The last units of `s` for a budget of `n`, one fewer where the cut would
// start on the low half of a pair.
inline QString suffix(const QString &s, qsizetype n) {
    if (n >= s.size()) return s;
    if (n <= 0) return {};
    return s.right(s.at(s.size() - n).isLowSurrogate() ? n - 1 : n);
}

}  // namespace Utf16Cut
