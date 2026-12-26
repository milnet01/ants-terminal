// Sorts names the way people read them: file9 before file10.

#pragma once

#include <QCollator>
#include <QString>
#include <QStringView>

// Names in A–Z order: case ignored, digit runs compared as numbers, so
// "file 9" comes before "file 10".

// The collator naturalCompare needs. Build one per sort, not one per
// comparison (ANTS-7334).
inline QCollator naturalCollator() {
    QCollator collator;
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    return collator;
}

// Below 0, 0 or above 0. QCollator's numeric mode needs ICU, which Qt builds
// such as CI's lack, and is ignored in the C locale, so the digit runs are
// compared here and only text runs go to the collator.
inline int naturalCompare(const QString &a, const QString &b, const QCollator &collator) {
    auto runEnd = [](const QString &s, int i) {
        const bool digit = s.at(i).isDigit();
        while (i < s.size() && s.at(i).isDigit() == digit) ++i;
        return i;
    };
    int i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        const int ie = runEnd(a, i), je = runEnd(b, j);
        const QStringView ra = QStringView(a).mid(i, ie - i);
        const QStringView rb = QStringView(b).mid(j, je - j);
        int c = 0;
        if (ra.front().isDigit() && rb.front().isDigit()) {
            // Leading zeros aside, the longer run is the bigger number.
            auto strip = [](QStringView r) {
                while (r.size() > 1 && r.front() == u'0') r = r.mid(1);
                return r;
            };
            const QStringView na = strip(ra), nb = strip(rb);
            c = na.size() != nb.size() ? (na.size() < nb.size() ? -1 : 1)
                                       : na.compare(nb);
        } else {
            c = collator.compare(ra, rb);
        }
        if (c != 0) return c;
        i = ie;
        j = je;
    }
    // One name ran out: the shorter one sorts first.
    const qsizetype restA = a.size() - i, restB = b.size() - j;
    return restA < restB ? -1 : (restA > restB ? 1 : 0);
}
