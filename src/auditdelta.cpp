// ANTS-1870 — pure since-last-run findings delta. See auditdelta.h.

#include "auditdelta.h"

#include <QJsonObject>
#include <QJsonValue>

namespace AuditDelta {

namespace {

QString fpOf(const QJsonValue &v) {
    return v.toObject().value(QStringLiteral("fp")).toString();
}
QSet<QString> fpSet(const QJsonArray &a) {
    QSet<QString> s;
    s.reserve(a.size());
    for (const QJsonValue &v : a) {
        const QString fp = fpOf(v);
        if (!fp.isEmpty()) s.insert(fp);
    }
    return s;
}

}  // namespace

QString fileOf(const QJsonValue &finding, const QString &projectRoot) {
    QString f = finding.toObject().value(QStringLiteral("file")).toString();
    if (!projectRoot.isEmpty() && f.startsWith(projectRoot + QLatin1Char('/')))
        return f.mid(projectRoot.size() + 1);
    return f;
}

DeltaResult computeDelta(const QJsonArray &current,
                         const QJsonArray &prior,
                         const QSet<QString> &changedFiles,
                         const QSet<QString> &toolsRanOk,
                         const QString &projectRoot,
                         const QSet<QString> &goneFiles) {
    DeltaResult d;

    // 1. Partition prior by whether it was re-checked this run: its file was
    //    re-scanned AND its tool finished ok (ANTS-6540). Only priorOnChanged
    //    can yield added/removed — anything else is assumed still present.
    QJsonArray priorOnChanged;
    QJsonArray priorOnUntouched;
    for (const QJsonValue &v : prior) {
        const QString file = fileOf(v, projectRoot);
        const bool rechecked = goneFiles.contains(file)
            || (changedFiles.contains(file)
                && toolsRanOk.contains(
                    v.toObject().value(QStringLiteral("tool")).toString()));
        if (rechecked) priorOnChanged.append(v);
        else           priorOnUntouched.append(v);
    }

    const QSet<QString> currentFps        = fpSet(current);
    const QSet<QString> priorFps          = fpSet(prior);

    // 2. added = current ∖ prior. ANTS-5085 — a tool scanning a changed file
    //    also reports findings in files it includes, which sit in
    //    priorOnUntouched; comparing against priorOnChanged alone counted
    //    those as added on every run.
    for (const QJsonValue &v : current)
        if (!priorFps.contains(fpOf(v))) d.added.append(v);

    // 3. removed = priorOnChanged ∖ current.
    for (const QJsonValue &v : std::as_const(priorOnChanged))
        if (!currentFps.contains(fpOf(v))) d.removed.append(v);

    // 4. carriedForward = (current ∩ prior) ∪ (priorOnUntouched ∖ current).
    for (const QJsonValue &v : current)
        if (priorFps.contains(fpOf(v))) d.carriedForward.append(v);
    for (const QJsonValue &v : priorOnUntouched)
        if (!currentFps.contains(fpOf(v))) d.carriedForward.append(v);

    // 5. merged = current ∪ (priorOnUntouched ∖ current) — the whole-tree set
    //    the carry-forward SARIF + recorded sidecar both persist. ANTS-5085 —
    //    without the difference, a finding reported again in an untouched
    //    file was appended once more on every run.
    for (const QJsonValue &v : current)         d.merged.append(v);
    for (const QJsonValue &v : priorOnUntouched)
        if (!currentFps.contains(fpOf(v))) d.merged.append(v);

    d.addedCount          = d.added.size();
    d.removedCount        = d.removed.size();
    d.carriedForwardCount = d.carriedForward.size();
    return d;
}

bool capRecordedFindings(QJsonArray &merged, int maxEntries) {
    if (maxEntries < 0 || merged.size() <= maxEntries) return false;
    while (merged.size() > maxEntries) merged.removeLast();
    return true;
}

QJsonArray newSinceBaseline(const QJsonArray &current,
                            const QJsonArray &baseline) {
    const QSet<QString> pinned = fpSet(baseline);
    QJsonArray out;
    for (const QJsonValue &v : current)
        if (!pinned.contains(fpOf(v))) out.append(v);
    return out;
}

}  // namespace AuditDelta
