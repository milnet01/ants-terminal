// ANTS-1436 — implementation. See header + docs/specs/ANTS-1436-roadmap-query-pagination-auto-truncate.md.

#include "paginationengine.h"

#include "mcpspill.h"

#include <QJsonDocument>

namespace PaginationEngine {

namespace {

// Find the largest n such that serializing filtered.mid(0, n) fits under
// `budget` bytes, in one linear pass. Returns 0 if even one bullet exceeds
// the budget; every caller then keeps one row anyway (ANTS-5103).
int measureCutPoint(const QJsonArray &filtered, int budget) {
    if (filtered.isEmpty()) return 0;
    // ANTS-2200 — serialize each element exactly once, then accumulate. The old
    // binary search re-serialized a growing `mid`-element prefix on every probe
    // (O(n log n) bytes serialized just to size one page); this is O(n).
    //
    // Compact-array bytes for the first n elements (n>=1) are:
    //   2 (the `[` `]` brackets) + (n-1) commas + sum(elemLen[0..n-1])
    // where elemLen[i] is the compact serialization length of element i — got by
    // serializing the singleton array `[elem]` (= "[" elem "]") and subtracting
    // the 2 bracket bytes. The running total is monotonic in n, so the first
    // element that overflows `budget` ends the prefix that fits.
    qint64 running = 0;   // compact bytes of filtered.mid(0, cut)
    int cut = 0;
    for (const auto &v : filtered) {
        QJsonArray one;
        one.append(v);
        const qint64 elemLen =
            QJsonDocument(one).toJson(QJsonDocument::Compact).size() - 2;
        // n==1: 2 brackets + elemLen; n>=2: prior total + 1 comma + elemLen.
        running = (cut == 0) ? (2 + elemLen) : (running + 1 + elemLen);
        if (running > budget) break;
        ++cut;
    }
    return cut;
}

}  // namespace

int softCapBytes() {
    return qMin(kSoftCapBytes, mcp::offloadThresholdBytes() - kOffloadMarginBytes);
}

int pageCapBytes(const QJsonObject &args) {
    const bool wide = args.contains(QStringLiteral("limit"))
        && args.contains(QStringLiteral("offload")) && !mcp::offloadRequested(args);
    return wide ? kWidePageBytes : softCapBytes();
}

PageResult pageBullets(const QJsonArray &filtered,
                       int offset,
                       int limit,
                       const RowProjector &downshift,
                       int capBytes) {
    PageResult r;
    r.capBytes = capBytes > 0 ? capBytes : softCapBytes();
    r.total = filtered.size();

    // Offset clamping. Past-end returns empty slice with offset
    // equal to total (caller treats it as "no more pages").
    if (offset < 0) offset = 0;
    if (offset > r.total) offset = r.total;
    r.offset = offset;

    // Slice [offset, end) of an arbitrary row array (the fat `filtered` or,
    // on a downshift, its lean copy). offset is already clamped to [0,total].
    auto tailFrom = [&](const QJsonArray &arr) -> QJsonArray {
        if (offset == 0) return arr;
        QJsonArray t;
        for (int i = offset; i < arr.size(); ++i) t.append(arr.at(i));
        return t;
    };

    const QJsonArray tail = tailFrom(filtered);

    // The leading rows of `rows` that fit the byte budget, envelope overhead
    // reserved. ANTS-5103 — at least one row: a first row larger than the
    // budget cut the page to zero rows with next_offset == offset, so a
    // client that follows next_offset looped forever.
    const int budget = r.capBytes - kEnvelopeOverheadBytes;
    auto fitToBudget = [budget](const QJsonArray &rows) -> QJsonArray {
        const int n = qMin(qMax(measureCutPoint(rows, budget), 1),
                           int(rows.size()));
        QJsonArray slice;
        for (int i = 0; i < n; ++i) slice.append(rows.at(i));
        return slice;
    };

    // Limit handling. -1 = auto-pick (caller didn't pass). Explicit
    // value clamps to [kMinLimit, kMaxLimit].
    if (limit > 0) {
        if (limit < kMinLimit) limit = kMinLimit;
        if (limit > kMaxLimit) limit = kMaxLimit;
        // ANTS-5651 — `limit` is a cap, not a promise: the first `limit` rows
        // of tail are cut to the same byte budget as the auto path, so an
        // explicit page cannot offload.
        QJsonArray bounded;
        for (int i = 0; i < tail.size() && i < limit; ++i) {
            bounded.append(tail.at(i));
        }
        r.slice = fitToBudget(bounded);
        r.limit = limit;   // echo the caller's clamped limit (INV-2)
    } else {
        // Auto-pick: measure-then-cut against the soft cap.
        r.slice = fitToBudget(tail);
        r.limit = r.slice.size();  // echo the effective auto-picked limit
    }

    r.truncated = (r.slice.size() < tail.size());
    if (r.truncated) {
        r.nextOffset = offset + r.slice.size();
    }

    // ANTS-3543 — auto-downshift. When the auto path (limit <= 0) truncated
    // the fat set and a lean projector is supplied, re-page a lean copy of the
    // FULL set from the same offset: a scanning caller keeps every row's
    // identity instead of silently losing the tail. `limit` is now positive iff
    // the caller passed an explicit page size (that branch clamps it), so
    // `limit <= 0` still identifies the auto path. `filtered` is never mutated —
    // the projector runs on a copy.
    if (downshift && limit <= 0 && r.truncated) {
        // ANTS-7370 — the projectors are per-row, so only the rows from the
        // offset on need projecting.
        QJsonArray leanTail = tail;   // deep-on-write copy
        downshift(leanTail);
        r.slice = fitToBudget(leanTail);
        r.limit = r.slice.size();
        r.downshifted = true;
        r.truncated = (r.slice.size() < leanTail.size());
        r.nextOffset = r.truncated ? (offset + r.slice.size()) : -1;
    }

    return r;
}

QString shortPageReason(const PageResult &page) {
    if (!page.truncated || page.slice.size() >= page.limit) return QString();
    const QString reason = QStringLiteral(
        "stopped at %1 of the %2 rows asked for: a page is cut to %3 bytes "
        "so it stays inline; pass offset:%4 for the next page")
        .arg(page.slice.size()).arg(page.limit).arg(page.capBytes)
        .arg(page.nextOffset);
    if (page.capBytes >= kWidePageBytes) return reason;
    return reason + QStringLiteral(", or offload:false for pages of up to %1 bytes")
                        .arg(kWidePageBytes);
}

bool shouldEmitPaginationFields(bool callerPassedOffset,
                                bool callerPassedLimit,
                                bool serverAutoTruncated) {
    return callerPassedOffset
        || callerPassedLimit
        || serverAutoTruncated;
}

}  // namespace PaginationEngine
