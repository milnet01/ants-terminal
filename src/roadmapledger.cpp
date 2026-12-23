// ANTS-5516 — see roadmapledger.h.
#include "roadmapledger.h"

#include <QRegularExpression>

#include <QMap>
#include <QSet>

#include <algorithm>
#include <climits>
#include <tuple>

namespace RoadmapLedger {

const char *const kLogFormat = "--format=%h%x09%cs%x09%s%x09%b";

namespace {

struct Record { QString sha, date, subject, text; };   // text: subject + body

QVector<Record> records(const QByteArray &gitLog) {
    QVector<Record> out;
    for (const QByteArray &raw : gitLog.split('\0')) {
        const QString r = QString::fromUtf8(raw).trimmed();
        const int shaEnd = r.indexOf(QLatin1Char('\t'));
        const int dateEnd = shaEnd <= 0 ? -1 : r.indexOf(QLatin1Char('\t'), shaEnd + 1);
        if (dateEnd < 0) continue;
        const int subjectEnd = r.indexOf(QLatin1Char('\t'), dateEnd + 1);
        out.push_back({r.left(shaEnd), r.mid(shaEnd + 1, dateEnd - shaEnd - 1),
                       r.mid(dateEnd + 1, subjectEnd < 0 ? -1 : subjectEnd - dateEnd - 1),
                       r.mid(dateEnd + 1)});
    }
    return out;
}

// Not idTokenPattern(): it matches THIS project's prefix only. Capture 1 is the
// `S` of a synthesised id, capture 2 the number.
QRegularExpression idPattern(const QString &idPrefix) {
    return QRegularExpression(QStringLiteral("\\b") + QRegularExpression::escape(idPrefix) +
                              QStringLiteral("-(S?)(\\d+)\\b"));
}

}  // namespace

QVector<StaleItem> staleInProgress(const QVector<InProgressItem> &items,
                                   const QDate &today, int staleDays) {
    QVector<StaleItem> out;
    for (const InProgressItem &it : items) {
        const QDate d = QDate::fromString(it.lastModified.left(10), Qt::ISODate);
        const int days = d.isValid() ? int(d.daysTo(today)) : -1;
        if (d.isValid() && days < staleDays) continue;
        out.push_back({it.id, it.headline, it.lastModified, days});
    }
    // Oldest first; an undated item sorts first, as the least-known one.
    std::stable_sort(out.begin(), out.end(), [](const StaleItem &a, const StaleItem &b) {
        const int ka = a.days < 0 ? INT_MAX : a.days;
        const int kb = b.days < 0 ? INT_MAX : b.days;
        return ka > kb;
    });
    return out;
}

QVector<Commit> commitsWithoutId(const QByteArray &gitLog, const QString &idPrefix) {
    const QRegularExpression rx = idPattern(idPrefix);
    QVector<Commit> out;
    for (const Record &r : records(gitLog)) {
        // ANTS-7184 — the body counts: "Part of ANTS-123." names the item.
        if (!idPrefix.isEmpty() && rx.match(r.text).hasMatch()) continue;
        out.push_back({r.sha, r.subject});
    }
    return out;
}

QVector<CitedId> citedIds(const QByteArray &gitLog, const QString &idPrefix) {
    if (idPrefix.isEmpty()) return {};
    const QRegularExpression rx = idPattern(idPrefix);
    // Number order; the flag keeps `-S0001` apart from `-0001`.
    using Key = std::pair<qint64, bool>;
    QMap<Key, CitedId> byNumber;
    for (const Record &r : records(gitLog)) {
        QSet<Key> seen;   // a commit counts once per id it names
        for (auto it = rx.globalMatch(r.text); it.hasNext();) {
            const auto m = it.next();
            const Key n{m.captured(2).toLongLong(), !m.captured(1).isEmpty()};
            if (seen.contains(n)) continue;
            seen.insert(n);
            CitedId &c = byNumber[n];
            if (c.commits++ == 0) {
                c.id = m.captured(0);
                c.first = c.last = r.date;
            } else {
                c.first = std::min(c.first, r.date);   // ISO dates order as text
                c.last  = std::max(c.last, r.date);
            }
        }
    }
    return QVector<CitedId>(byNumber.cbegin(), byNumber.cend());
}

QString oldestDate(const QByteArray &gitLog) {
    QString oldest;
    for (const Record &r : records(gitLog))
        if (oldest.isEmpty() || r.date < oldest) oldest = r.date;
    return oldest;
}

QString newestStableTag(const QByteArray &forEachRef) {
    static const QRegularExpression stable(QStringLiteral("^v?(\\d+)\\.(\\d+)\\.(\\d+)$"));
    QString best;
    std::tuple<int, int, int> bestKey{-1, -1, -1};
    for (const QByteArray &raw : forEachRef.split('\n')) {
        const QString name = QString::fromUtf8(raw).trimmed();
        const auto m = stable.match(name);
        if (!m.hasMatch()) continue;
        const std::tuple<int, int, int> k{m.captured(1).toInt(), m.captured(2).toInt(),
                                          m.captured(3).toInt()};
        if (k > bestKey) { bestKey = k; best = name; }
    }
    return best;
}

}  // namespace RoadmapLedger
