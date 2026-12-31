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

QString toolOf(const QJsonValue &v) {
    return v.toObject().value(QStringLiteral("tool")).toString();
}

}  // namespace

QString fileOf(const QJsonValue &finding, const QString &projectRoot) {
    QString f = finding.toObject().value(QStringLiteral("file")).toString();
    if (!projectRoot.isEmpty() && f.startsWith(projectRoot + QLatin1Char('/')))
        return f.mid(projectRoot.size() + 1);
    return f.startsWith(QLatin1String("./")) ? f.mid(2) : f;
}

DeltaResult computeDelta(const QJsonArray &current,
                         const QJsonArray &prior,
                         const QSet<QString> &changedFiles,
                         const QSet<QString> &toolsRanOk,
                         const QString &projectRoot,
                         const QSet<QString> &goneFiles,
                         const CutFiles &currentCut,
                         const CutFiles &priorCut,
                         const QSet<QString> &toolsNotInBaseline) {
    DeltaResult d;
    const auto rechecked = [&](const QString &tool, const QString &file) {
        return goneFiles.contains(file)
            || (changedFiles.contains(file) && toolsRanOk.contains(tool));
    };
    QSet<QString> notCompared;
    // ANTS-5228 — whether `cut` lost findings of the tool and file of `v`.
    const auto undecidable = [&](const CutFiles &cut, const QJsonValue &v) {
        const QString file = fileOf(v, projectRoot);
        if (!cut.value(toolOf(v)).contains(file)) return false;
        notCompared.insert(file);
        return true;
    };
    d.cut = currentCut;
    for (auto it = priorCut.cbegin(); it != priorCut.cend(); ++it)
        for (const QString &file : it.value()) {
            if (rechecked(it.key(), file)) notCompared.insert(file);
            else                           d.cut[it.key()].insert(file);
        }

    // 1. Partition prior by whether it was re-checked this run: its file was
    //    re-scanned AND its tool finished ok (ANTS-6540). Only priorOnChanged
    //    can yield added/removed — anything else is assumed still present.
    QJsonArray priorOnChanged;
    QJsonArray priorOnUntouched;
    for (const QJsonValue &v : prior) {
        if (rechecked(toolOf(v), fileOf(v, projectRoot))) priorOnChanged.append(v);
        else                                              priorOnUntouched.append(v);
    }

    const QSet<QString> currentFps        = fpSet(current);
    const QSet<QString> priorFps          = fpSet(prior);

    // 2. added = current ∖ prior. ANTS-5085 — a tool scanning a changed file
    //    also reports findings in files it includes, which sit in
    //    priorOnUntouched; comparing against priorOnChanged alone counted
    //    those as added on every run.
    for (const QJsonValue &v : current)
        if (!toolsNotInBaseline.contains(toolOf(v)) && !priorFps.contains(fpOf(v))
            && !undecidable(priorCut, v)) d.added.append(v);

    // 3. removed = priorOnChanged ∖ current.
    for (const QJsonValue &v : std::as_const(priorOnChanged))
        if (!toolsNotInBaseline.contains(toolOf(v)) && !currentFps.contains(fpOf(v))
            && !undecidable(currentCut, v)) d.removed.append(v);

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
    d.notComparedCount    = notCompared.size();
    return d;
}

void capRecordedFindings(QJsonArray &merged, int maxEntries,
                         const QString &projectRoot, CutFiles &cut) {
    while (merged.size() > maxEntries) {
        const QJsonValue shed = merged.takeAt(merged.size() - 1);
        cut[toolOf(shed)].insert(fileOf(shed, projectRoot));
    }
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
