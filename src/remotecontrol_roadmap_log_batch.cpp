// ANTS-3833 TU 7/31 — Roadmap batch and section write ops.
//
// ANTS-4620 — cut out of TU 5, which had reached INV-6's 6,000-line cap with
// zero headroom. The seam is a member boundary and the slice is contiguous, so
// the concatenation ANTS_RC_SOURCES declares still preserves every member's
// pre-split relative order — which is what INV-3 checks and what every
// two-anchor scrape window depends on. Inserted at its slice position in
// ANTS_RC_SOURCES_REL, immediately after TU 5, and never appended.
#include "roadmapparse.h"
#include "roadmapindex.h"   // ANTS-7429 — the import's heading rule
#include "markdownscan.h"
#include "remotecontrol.h"
#include "remotecontrol_internal.h"
#include "roadmapfoldin.h"
#include "roadmaplinks.h"   // ANTS-4079
#include "readregion.h"   // ANTS-4949 — the shared section-slug ranker
#include "roadmapmigrate.h"  // ANTS-6737 — kUnversionedArchive
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QCollator>
#include <QHash>
#include <QSet>
#include <algorithm>

using namespace rcdetail;  // ANTS-3833

namespace {

// ANTS-4109, ANTS-5094/5095 — flip_batch's reply when no locator resolved,
// shared by the markdown and store paths. Nothing resolved is a refusal, not
// a partial success: ok:true read as "flipped three bullets" to a caller that
// did not also check flipped_count. The code is the one every locator failed
// with, else bullet_not_found; skipped[] has the per-locator truth. With
// nothing skipped there was nothing to refuse, so the reply is ok:true.
// `where` lands after "failed to resolve", e.g. " in the store".
QJsonDocument rlNothingResolved(const QString &opName, bool annotateMode,
                                const QJsonArray &skipped,
                                const QString &format, const QString &where,
                                const QString &fileName) {
    QJsonObject out;
    out["ok"] = skipped.isEmpty();
    if (!skipped.isEmpty()) {
        QString code = skipped.first().toObject()
                           .value(QStringLiteral("code")).toString();
        for (const auto &v : skipped) {
            if (v.toObject().value(QStringLiteral("code")).toString() != code) {
                code = QStringLiteral("bullet_not_found");
                break;
            }
        }
        out["code"]  = code;
        out["error"] = QStringLiteral("roadmap_log op:\"%1\": all "
            "%2 locator(s) failed to resolve%3 — nothing was %4")
                .arg(opName).arg(skipped.size()).arg(where)
                .arg(annotateMode ? QStringLiteral("annotated")
                                  : QStringLiteral("flipped"));
    }
    out["op"]            = opName;
    out["format"]        = format;
    out["file"]          = fileName;
    out["flipped"]       = QJsonArray();
    out["flipped_count"] = 0;
    rcSetAllRefusedSkipped(out, skipped);
    return QJsonDocument(out);
}

// ANTS-7429 (F288) — per line, the level (1 to 3) of a heading the next import
// reads as a section or the title, else 0. The import's own rule: column 0,
// RoadmapIndex::headingLevel, skipping a fenced or commented line
// (quotedLineMask, as SectionWalk does). `####` and deeper are intro text
// (ANTS-5373). create_section, set_intro and amend_element all refuse by it.
QVector<int> rlImportHeadingLevels(const QStringList &lines) {
    const QVector<bool> quoted = RoadmapIndex::quotedLineMask(lines);
    QVector<int> levels(lines.size(), 0);
    for (int i = 0; i < lines.size(); ++i) {
        const int level = quoted.value(i) ? 0 : RoadmapIndex::headingLevel(lines.at(i));
        if (level >= 1 && level <= 3) levels[i] = level;
    }
    return levels;
}

// ANTS-7429 (F292) — bundle_row's sorted insert, on both paths: numeric-aware
// ("9" before "40"), case-blind. The locale is pinned because a default
// QCollator follows the system locale, which under C/POSIX (LANG unset on CI
// runners) degrades to a codepoint compare that ignores setNumericMode.
QCollator rlRowSortCollator() {
    QCollator coll(QLocale(QLocale::English, QLocale::UnitedStates));
    coll.setNumericMode(true);
    coll.setCaseSensitivity(Qt::CaseInsensitive);
    return coll;
}

}  // namespace

// ANTS-4383 — say WHY the id sequence jumped.
//
// A caller reported two consecutive batches of five allocating CFG-0021…0025
// then CFG-0027…0031 — one id issued to nothing. The allocation itself is
// exact (RoadmapFoldIn::allocateIds issues current+1…current+n and writes
// current+n; the batch path's `newCounter = nextId - 1` is the same
// arithmetic, and ANTS-2078 already skips the counter write under
// stable_prefix). What moves the floor is ANTS-2179/ANTS-3450 reconciliation:
// `effCounter` is max(counter, corpus high-water), and corpusHighWater scans
// ROADMAP.md + CHANGELOG.md + docs/roadmap/*.md for lines that DECLARE a
// `\bPFX-NNNN\b` id — a top-level list item outside a fence. A mention in
// prose does not count (ANTS-4631: a sample `ANTS-9999` in a body once
// burned ~5,370 ids). So a declared higher id raises the floor past it, and
// the next batch legitimately starts above.
//
// That is the safety property working: a declared id must never be
// reissued, because a gap is free and a collision is not. It is also
// invisible — the envelope reported `counter_advanced_to` and nothing about
// what moved it, so a contiguous-ids assumption broke with no way to find
// out why. Which is ANTS-4374's invariant on the write side: a number the
// caller did not ask for has to say where it came from. On a MIGRATED
// project none of this runs at all: the store's id columns answer directly.
namespace {
void rlExplainCounterFloor(QJsonObject &out, qint64 counterFileValue,
                           qint64 corpusMax) {
    out[QStringLiteral("counter_floor")]        = corpusMax;
    out[QStringLiteral("counter_file_value")]   = counterFileValue;
    out[QStringLiteral("counter_floor_reason")] = QStringLiteral(
        "ids were allocated above `.roadmap-counter` (%1) because a BULLET "
        "declaring an id as high as %2 already exists in the corpus — "
        "ROADMAP.md, CHANGELOG.md or docs/roadmap/*.md — so the counter file "
        "was behind the committed record. Only declaring lines count: an id "
        "merely mentioned in a body, or shown as an example inside a fence, "
        "is text and does not raise the floor. A gap in the sequence is free "
        "and reissuing a live id is not, so do not assume ids from "
        "consecutive calls are contiguous.")
            .arg(counterFileValue).arg(corpusMax);
}

}  // namespace

namespace rcdetail {

// Shared with remotecontrol_roadmap_log.cpp (declared in remotecontrol_internal.h).
QString rlAtomicWrite(const QString &path, const QString &text) {
    QSaveFile rw(path);
    if (!rw.open(QIODevice::WriteOnly | QIODevice::Text))
        return QStringLiteral("roadmap_log: could not open \"%1\" for writing").arg(path);
    const QByteArray utf8 = text.toUtf8();
    if (rw.write(utf8) != utf8.size() || !rw.commit())
        return QStringLiteral("roadmap_log: atomic write of \"%1\" failed").arg(path);
    return {};
}

}  // namespace rcdetail

namespace {

// The first free element position in a section: one past the highest in use.
int rlNextElementPosition(const QVector<RoadmapStore::ElementRow> &elements) {
    int maxPos = -1;
    for (const RoadmapStore::ElementRow &e : elements)
        maxPos = std::max(maxPos, e.position);
    return maxPos + 1;
}

// ANTS-1690 — one bullet a flip_batch locator resolved to, as phase 1 of
// cmdRoadmapLogFlipBatch builds it; both write paths apply from it.
//
// A target is located either in the file (it has a line) or, on a store-backed
// ants-v1 project, in the store (ANTS-4485: it has an item pk and no line).
// `claimKey` is what phase 1 dedups on and the store path sorts by: the file
// line, or -itemPk-1 for a store-located target, which no line can equal.
struct FlipBatchTarget {
    int     claimKey      = -1;
    int     firstLine     = -1;  // 0-based file line; -1 when store-located
    qint64  itemPk        = -1;  // store-located only; -1 otherwise
    int     headlineLine  = -1;  // GFM note/anchor target; == firstLine for v1
    QString fromStatus;
    QString id;                  // boldId (GFM) or [PREFIX-NNNN] id (v1)
    QString headline;            // ANTS-3809 § 2.2 — the store path's
                                 // step-2 locate key, and the post_bullets
                                 // echo's headline
    QString anchor;              // existing anchor, if any (GFM)
    QString note;
    QStringList noteScrubbed;
    bool    wantAnchor    = false;  // GFM: inject because no id & no anchor
    QString anchorToInject;         // filled in phase 1.5
    int     locatorIndex  = -1;
    bool    isV1Bullet    = false;  // ANTS-3565 — resolved via ants-v1
    QString toEmoji;                // ANTS-5358 — this locator's target,
    QString toWord;                 // or the call-level one
};

// A locator that cannot be applied lands in skipped[] with its index, code and
// error; the rest of the batch still applies.
void rlSkipLocator(QJsonArray &skipped, int idx, const QString &code,
                   const QString &err, const QJsonArray &suggestions = {}) {
    QJsonObject s;
    s["locator_index"] = idx;
    s["input_index"]   = idx;   // ANTS-7801 — one key across *_batch ops
    s["code"]          = code;
    s["error"]         = err;
    if (!suggestions.isEmpty()) s["suggestions"] = suggestions;
    skipped.append(s);
}

// ANTS-3809 § 2.2 — flip_batch's store path: N × flip in ONE transaction, over
// the targets phase 1 resolved. `skipped` arrives holding phase 1's skips and
// gains the store's own.
QJsonDocument rlFlipBatchToStore(RoadmapStore &store, qint64 projectId,
                                 const QJsonObject &req, const QString &opName,
                                 bool annotateMode, const QString &targetEmoji,
                                 const QString &callerCanonical,
                                 const QString &roadmapPath,
                                 const QVector<FlipBatchTarget> &targets,
                                 QJsonArray skipped) {
    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();

    // Everything one target needs, resolved BEFORE the transaction opens.
    struct StoreTarget {
        const FlipBatchTarget *t = nullptr;
        qint64  itemPk = -1;
        RoadmapStore::ItemWrite before;
        QString newBody;
        bool    noteAlreadyPresent = false;
        QStringList blockedByOpen;   // ANTS-4079 § 2.3
        QSet<qint64> pendingRead;    // ANTS-7352 — RlFlipLinks::pendingRead
    };
    QVector<StoreTarget> resolved;
    for (const FlipBatchTarget &t : targets) {
        // § 2.2's two-step locate. AntsV1Bullet::headline is the post-strip
        // headline with its `**` wrappers removed, which is the form
        // ItemRef::headline holds, so step 2 compares equal without a
        // truncation allowance.
        RoadmapParse::BulletRecord rec;
        rec.id           = t.id;
        rec.headlineFull = t.headline;
        QString pkCode, pkErr;
        // A target phase 1 already located in the store carries its pk;
        // re-resolving it would repeat the lookup.
        const auto itemPk = t.itemPk >= 0
            ? std::optional<qint64>(t.itemPk)
            : rlStoreItemPk(store, projectId, rec, &pkCode, &pkErr);
        if (!itemPk) {
            // A locator the store cannot resolve lands in skipped[] like any
            // other, so a mixed batch still applies the rest. Only a store
            // failure — which is about the backend and not about one
            // locator — refuses the whole call.
            if (pkCode == QLatin1String("store_failed"))
                return rlErr(pkCode,
                    QStringLiteral("roadmap_log: %1").arg(pkErr));
            rlSkipLocator(skipped, t.locatorIndex, pkCode, pkErr);
            continue;
        }
        QString readErr;
        const auto before = store.readItem(*itemPk, &readErr);
        if (!before)
            return rlErr(QStringLiteral("store_failed"), readErr);

        StoreTarget st;
        st.t      = &t;
        st.itemPk = *itemPk;
        st.before = *before;
        // Idempotent re-annotate, mirroring appendBodyNote()'s
        // noteAlreadyPresent: the markdown path does not append a note the
        // bullet already carries, and a caller re-running a batch must not
        // get a second copy for having migrated. ANTS-6641 — whole lines.
        st.noteAlreadyPresent = rlBodyHoldsNote(before->body, t.note);
        st.newBody = (t.note.isEmpty() || st.noteAlreadyPresent)
                         ? before->body
                         : rlAppendBodyNote(before->body, t.note);
        resolved.append(st);
    }

    // ANTS-4079 § 2.3 — the parts guard, per locator. A part this same batch
    // ships counts as shipped, so the check runs over the statuses the
    // batch would leave; a parent refused here keeps its status, which can
    // leave a grandparent with an open part, so it repeats until stable.
    // ANTS-6640 — each pass drops every parent it refuses, then repeats.
    // ANTS-7352 — a later pass re-checks only the targets whose last check
    // read the status of a parent dropped since; the rest would answer the same.
    if (!annotateMode) {
        QSet<qint64> dropped;
        bool firstPass = true;
        for (bool changed = true; changed; firstPass = false) {
            changed = false;
            QHash<qint64, QString> pending;
            for (const StoreTarget &st : std::as_const(resolved))
                pending.insert(st.itemPk, st.t->toWord);
            QSet<qint64> droppedNow;
            QVector<StoreTarget> kept;
            kept.reserve(resolved.size());
            for (StoreTarget &st : resolved) {
                if (!firstPass && !st.pendingRead.intersects(dropped)) {
                    kept.append(st);
                    continue;
                }
                QString linkErr;
                const auto linkCheck =
                    rlFlipLinks(store, st.itemPk, st.t->toWord, pending, &linkErr);
                if (!linkCheck)
                    return rlErr(QStringLiteral("store_failed"), linkErr);
                if (!linkCheck->openParts.isEmpty()) {
                    droppedNow.insert(st.itemPk);
                    QStringList open;
                    for (const auto &v : linkCheck->openParts)
                        open << v.toObject().value(QStringLiteral("id")).toString();
                    rlSkipLocator(skipped, st.t->locatorIndex,
                        QStringLiteral("open_parts"),
                        QStringLiteral("roadmap_log: %1 cannot ship while a part "
                                       "split from it is still open: %2")
                            .arg(st.t->id, open.join(QStringLiteral(", "))));
                    changed = true;
                    continue;
                }
                st.blockedByOpen = linkCheck->openBlockers;
                st.pendingRead   = linkCheck->pendingRead;
                kept.append(st);
            }
            resolved = std::move(kept);
            dropped  = std::move(droppedNow);
        }
    }

    if (resolved.isEmpty()) {
        // Every locator was skipped at the store: the markdown path's
        // no-write refusal. No render ran, so no files_written or
        // items_rendered.
        return rlNothingResolved(opName, annotateMode, skipped,
                                 QStringLiteral("ants-v1"),
                                 QStringLiteral(" in the store"),
                                 QFileInfo(roadmapPath).fileName());
    }

    // Sorted here rather than at the envelope so the write order is
    // deterministic too. Not file order, as the markdown path's is: by
    // claimKey, so store-located targets come first by descending pk, then
    // file-located ones by line.
    std::sort(resolved.begin(), resolved.end(),
        [](const StoreTarget &a, const StoreTarget &b) {
            return a.t->claimKey < b.t->claimKey;
        });

    // ANTS-3822 § 2.5 — ONE stamp for the whole batch, not one per item: the
    // items share a revision timestamp, while `seq` stays scoped per
    // (item_pk, changed_at) so each item still numbers from its own base.
    HistoryContext hist;
    hist.changedAt = rlHistoryStamp();
    QString deriveCode;               // ANTS-4577 — see the flip site

    const auto mutate = [&](QString *err) -> bool {
        for (const StoreTarget &st : resolved) {
            // ANTS-4470 — `wrote` mirrors the single-item annotate path:
            // it is what decides the `last_modified` stamp, and an
            // annotate whose note is already present writes nothing at
            // all. An item nothing touched must not read as modified today.
            if (!rlItemUnchanged(store, st.itemPk, st.before, err, &deriveCode))
                return false;
            bool wrote = false;
            if (!annotateMode) {
                if (!store.setItemField(st.itemPk, QStringLiteral("status"),
                                        st.t->toWord,
                                        QStringLiteral("asserted"), err))
                    return false;
                hist.record(st.itemPk, QStringLiteral("status"),
                            st.before.status, st.t->toWord);
                // ANTS-4501 § 2.2 — per item, from that item's OWN prior
                // status: a batch flipping ten to shipped may hold one that
                // was already shipped, and that one's date must not move.
                if (!rlStampShipped(store, st.itemPk, st.before.status,
                                    st.t->toWord, err))
                    return false;
                wrote = true;
            }
            if (st.newBody == st.before.body) {
                if (wrote && !rlStampModified(store, st.itemPk, err))
                    return false;
                continue;
            }
            if (!store.setItemField(st.itemPk, QStringLiteral("body"),
                                    st.newBody, QStringLiteral("asserted"), err))
                return false;
            hist.record(st.itemPk, QStringLiteral("body"),
                        st.before.body, st.newBody);
            // § 2.6 — a body write re-derives every trailer column the
            // request did not supply, which for flip_batch is all five.
            if (!rlDeriveTrailerColumns(store, st.itemPk, st.before,
                                        st.newBody, {}, &hist, err,
                                        nullptr, &deriveCode))
                return false;
            if (!rlStampModified(store, st.itemPk, err))
                return false;
        }
        // Flushed once for the whole batch, outside the loop: § 2.3 asks the
        // cap once per OP, so a per-item flush would let item 1's rows land
        // and item 2's be refused — a batch half recorded.
        return rlFlushHistory(store, hist, err);
    };

    RoadmapRender::Outcome outcome;
    QString writeErr;
    const auto r = RoadmapWrite::commitAndRender(
        store, projectId, rcProjectRootFor(callerCanonical), roadmapPath, dryRun,
        mutate, &outcome, &writeErr);
    QJsonObject env;
    if (rcRoadmapWriteRefused(env, r, writeErr, outcome)) {
        if (!deriveCode.isEmpty())        // ANTS-4577
            env[QStringLiteral("code")] = deriveCode;
        return QJsonDocument(env);
    }
    rlAttachHistoryNote(env, store, hist);   // ANTS-3822 § 2.3.1

    const bool echoHeadline = rcReturnHeadlineOnly(req);
    QJsonArray flipped, postBullets;
    for (const StoreTarget &st : resolved) {
        const FlipBatchTarget &t = *st.t;
        QJsonObject o;
        // ANTS-4466 — from the STORE, not from `t`, which is the parsed
        // FILE. Same defect and same reasoning as the single-item flip /
        // annotate envelope: on this path the file is the render's output,
        // so the two normally agree, and where they do not the file is the
        // stale one. Under annotate the item keeps its own status, so
        // to_status is that status rather than a batch-wide target.
        const QString storeFromEmoji = rcStatusEmoji(st.before.status);
        o["from_status"] = storeFromEmoji;
        o["to_status"]   = annotateMode ? storeFromEmoji : t.toEmoji;
        if (t.fromStatus != storeFromEmoji)
            o["file_status"] = t.fromStatus;
        o["format"]      = QStringLiteral("ants-v1");
        if (!t.id.isEmpty()) o["id"] = t.id;
        // No `line` / `note_line`: a store has no lines (ANTS-3793 INV-2's
        // declared field difference) and the render decides placement.
        if (!t.note.isEmpty()) {
            // ANTS-4463 — a preview never claims the append happened.
            o[dryRun ? QStringLiteral("note_would_append")
                     : QStringLiteral("note_appended")] = !st.noteAlreadyPresent;
            if (st.noteAlreadyPresent) o["note_already_present"] = true;
        }
        if (!t.noteScrubbed.isEmpty()) {
            QJsonArray dropped;
            for (const QString &n : t.noteScrubbed) dropped.append(n);
            o["note_scrubbed_params"] = dropped;
        }
        if (!st.blockedByOpen.isEmpty())   // ANTS-4079 § 2.3
            o["blocked_by_open"] = QJsonArray::fromStringList(st.blockedByOpen);
        flipped.append(o);
        if (echoHeadline)
            postBullets.append(rcCompactBullet(
                t.id,
                rcStatusWord(o.value(QStringLiteral("to_status")).toString()),
                t.headline));
    }

    env["ok"]        = true;
    env["op"]        = opName;
    env["format"]    = QStringLiteral("ants-v1");
    env["file"]      = QFileInfo(roadmapPath).fileName();
    // ANTS-4470 — no batch-wide target status under annotate: each item
    // keeps its own, and a single value here could only be wrong. The
    // per-item `to_status` in `flipped[]` carries the truth.
    // ANTS-5358 — likewise when every locator carried its own target.
    if (!annotateMode && !targetEmoji.isEmpty()) env["to_status"] = targetEmoji;
    env["write_path"] = QStringLiteral("render");   // ANTS-4464
    env["flipped"]   = flipped;
    // `would_flip_count` under dry_run, mirroring the markdown preview
    // envelope so a caller's branch on it does not change with the backend.
    if (dryRun) {
        env["dry_run"]          = true;
        env["would_flip_count"] = flipped.size();
    } else {
        env["flipped_count"]    = flipped.size();
    }
    env["skipped"]        = skipped;
    env["skipped_count"]  = skipped.size();
    rcRoadmapWriteFields(env, outcome, dryRun);   // ANTS-4463
    // No `counter`: anchor injection is a GFM concern and ants-v1 never
    // injects one, so nothing here consumes the counter.
    if (echoHeadline) env["post_bullets"] = postBullets;
    return QJsonDocument(env);
}

// One flip_batch locator, read and checked: its fields, its scrubbed and
// wrapped note, and the status it writes.
struct FlipBatchLocator {
    int         index = -1;
    QString     id, anchor, headline;
    QJsonArray  range;
    bool        noAnchor = false;
    QString     note;
    QStringList noteScrubbed;
    QString     toEmoji, toWord;
    // id, anchor and headline all absent: the line range is the effective
    // locator, and it may match many bullets.
    bool        isRange = false;
};

// Phase 1 of cmdRoadmapLogFlipBatch: resolves every locator against the one
// walk of each format, into the targets to apply and the locators skipped.
// `store` is set only when the project is store-served.
class FlipBatchResolver {
public:
    FlipBatchResolver(bool annotateMode, const QString &targetEmoji,
                      const QString &targetStatusWord,
                      const QVector<GfmBullet> &gbs,
                      const QVector<AntsV1Bullet> &vbs,
                      RoadmapStore *store, qint64 projectId);
    // A refusal for the whole call (store_failed), else nullopt.
    std::optional<QJsonDocument> resolveAll(const QJsonArray &locators);

    QVector<FlipBatchTarget> targets;
    QJsonArray skipped;
    QSet<int> claimedKeys;  // FlipBatchTarget::claimKey: a bullet flips at most once
    QHash<int, int> claimedBy;    // claimed key -> the locator index that claimed it

private:
    std::optional<FlipBatchLocator> readLocator(int li, const QJsonObject &loc);
    std::optional<QJsonDocument> claimStoreTarget(const FlipBatchLocator &loc);
    QVector<int> gfmCandidates(const FlipBatchLocator &loc, bool *viaV1);
    bool antsV1Candidates(const FlipBatchLocator &loc, QVector<int> *candidates);
    void claimFileTargets(const FlipBatchLocator &loc,
                          const QVector<int> &candidates, bool viaV1);
    void skip(int idx, const QString &code, const QString &err);
    void skipDuplicate(int idx, int key);

    const bool annotateMode;
    const QString targetEmoji, targetStatusWord;
    const QVector<GfmBullet> &gbs;
    const QVector<AntsV1Bullet> &vbs;
    const bool isGfm;
    RoadmapStore *const store;
    const qint64 projectId;
    // ANTS-7352 — each walk's headline hashes → firstLines in walk order,
    // filled by the first headline locator that reads that walk.
    QHash<quint64, QVector<int>> gfmByHeadline, v1ByHeadline;
    // The file's ids and headlines for rlLocateTarget's in-file-only check,
    // built once rather than once per locator.
    QStringList fileIds, fileHeads;
    HeadlineLocatorIndex headlineIndex;   // ANTS-7349 — filled once, by the first headline locator
};

// The anchor counter a GFM batch advances; -1 while no anchor is injected.
struct FlipBatchCounter {
    qint64  newCounter   = -1;
    qint64  counterStart = -1;
    QString counterPath;
};

// Phase 2's output, keyed by each applied target's firstLine.
struct FlipBatchApplied {
    QHash<int, QJsonObject> resultByFirstLine;
    QHash<int, QString> headlineByFirstLine;  // ANTS-2089 — post_bullets echo
};

std::optional<QJsonDocument> rlCheckFlipBatchArgs(const QJsonObject &req,
                                                  bool annotateMode,
                                                  const QString &opName,
                                                  QString *targetEmoji,
                                                  QString *targetStatusWord);
std::optional<QJsonDocument> rlAssignBatchAnchors(const QJsonObject &req,
                                                  const QString &callerCanonical,
                                                  const QString &roadmapPath,
                                                  const QVector<GfmBullet> &gbs,
                                                  QVector<FlipBatchTarget> &targets,
                                                  FlipBatchCounter *counter);
FlipBatchApplied rlApplyBatchTargets(QStringList &lines,
                                     const QVector<FlipBatchTarget> &targets,
                                     const QVector<GfmBullet> &gbs,
                                     const QVector<AntsV1Bullet> &vbs,
                                     bool annotateMode, bool dryRun);
QJsonDocument rlWriteBatchFile(const QJsonObject &req, const QString &opName,
                               bool annotateMode, bool isGfm,
                               const QString &roadmapPath,
                               const QString &targetEmoji,
                               const QStringList &lines,
                               const FlipBatchResolver &resolved,
                               const FlipBatchApplied &applied,
                               const FlipBatchCounter &counter);

}  // namespace

// ANTS-1690 — roadmap_log op:"flip_batch". Flip N bullets to one
// to_status in a single read + single QSaveFile commit, so a bundle
// close (cold-eyes / indie-review / release sweep) doesn't pay N
// round-trips or race the file watcher across N writes. Each locator
// is {id|anchor|headline|line_range} + optional per-locator `note` and
// `no_anchor` opt-out. Partial success: an unresolvable locator lands
// in skipped[] and the rest still apply. Reuses the same walk/apply
// helpers as the single-flip path (cmdRoadmapLogFlip).
//
// Index-stability: status flips + anchor injection are in-place (no
// line-count change); only appendBodyNote shifts lines. So targets are
// resolved once (one walk) and applied in DESCENDING firstLine order —
// a note inserted below a target only shifts already-applied (lower)
// targets, leaving every not-yet-applied target's captured line valid.
QJsonDocument RemoteControl::cmdRoadmapLogFlipBatch(const QJsonObject &req) {
    // ANTS-4470 — annotate_batch shares this handler, exactly as op:"annotate"
    // shares cmdRoadmapLogFlip: it is this path with the status write omitted.
    // The parameter shape needed no invention — flip_batch's locators[] has
    // carried an optional per-locator `note` since ANTS-1690, so annotate_batch
    // is that locator set with no `to_status`, which is also precisely how
    // annotate relates to flip.
    const bool annotateMode =
        req.value(QStringLiteral("op")).toString() ==
            QStringLiteral("annotate_batch");
    // Used for every refusal and envelope below, so a caller is never told
    // about an op it did not call.
    const QString opName = annotateMode ? QStringLiteral("annotate_batch")
                                        : QStringLiteral("flip_batch");

    // 1-2. caller_cwd, then to_status and the locators (rlCheckFlipBatchArgs).
    const QString callerRaw = req.value(QStringLiteral("caller_cwd")).toString();
    if (callerRaw.isEmpty())
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: caller_cwd is required"));
    QString targetEmoji;
    // ANTS-3809 § 2.2 — the same choice as a lifecycle WORD, which is what
    // setItemField(itemPk, "status", …) takes. Resolved here beside the emoji
    // rather than mapped back from it later, so the two cannot disagree.
    QString targetStatusWord;
    if (const auto bad = rlCheckFlipBatchArgs(req, annotateMode, opName,
                                              &targetEmoji, &targetStatusWord))
        return *bad;
    // ANTS-7929 — a call-level `note` is the fallback for a locator with none,
    // as `to_status` is. Filled in here so every write path below sees it.
    QJsonObject batch = req;
    QJsonArray locators = req.value(QStringLiteral("locators")).toArray();
    if (const QString note = req.value(QStringLiteral("note")).toString(); !note.isEmpty()) {
        for (qsizetype i = 0; i < locators.size(); ++i) {
            QJsonObject loc = locators.at(i).toObject();
            if (!loc.value(QStringLiteral("note")).toString().isEmpty()) continue;
            loc[QStringLiteral("note")] = note;
            locators[i] = loc;
        }
        batch[QStringLiteral("locators")] = locators;
    }

    // 3-4. caller_cwd → ROADMAP.md → its text, read once.
    const RlRoadmapFile located = rlLocateRoadmap(callerRaw);
    if (!located.ok())
        return rlErr(located.code, located.error);
    const QString &callerCanonical = located.callerCanonical;
    const QString &roadmapPath = located.roadmapPath;
    const QString &markdown = located.markdown;
    const qint64 markdownBytes = markdown.toUtf8().size();
    QStringList lines = markdown.split(QChar('\n'));

    // 5. format detect (pass-headings, then GFM, then ants-v1 — mirrors
    // single-flip).
    // ANTS-2048 — pass-headings check FIRST, unconditionally, mirroring the
    // single-flip path (cmdRoadmapLogFlip). A `#### Pass N.M` heading
    // roadmap routinely carries stray `- [ ]` sub-tasks under its passes, so
    // gating this check behind `!isGfm` would send the batch down the GFM
    // path. parseBullets classifies the whole doc, so the strong 2+2
    // pass-headings signal beats a lone checkbox (see detectRoadmapFormat).
    // ANTS-2126 — route to the pass-headings flip_batch writer (replaces
    // the ANTS-2031 format_mismatch refusal). The pre-gate validation
    // (to_status canonical + non-empty locators) matches what it needs.
    // ANTS-4470 — the pass writer takes the mode too, so annotate_batch reaches
    // a pass-headings roadmap rather than silently flipping every located pass
    // to a status the caller never named.
    if (rlIsPassHeadings(markdown, callerCanonical)) {
        // ANTS-5334 — no store route for a pass batch yet; op:flip and
        // op:annotate have one.
        QJsonDocument refusal;
        const auto target = writeTargetOrRefusal(callerCanonical, markdown, &refusal);
        if (!refusal.isNull())
            return refusal;
        if (target)
            return rcPassStoreWriteUnsupported(annotateMode
                ? QStringLiteral("annotate_batch") : QStringLiteral("flip_batch"));
        // ANTS-5358 — the pass writer takes one call-level to_status. Refused
        // rather than ignored: a per-locator target dropped silently would
        // leave the caller believing a status was set that was not.
        for (const auto &v : locators) {
            if (!v.toObject().value(QStringLiteral("to_status")).toString().isEmpty())
                return rlErr(QStringLiteral("unsupported_format"),
                    QStringLiteral("roadmap_log: a per-locator to_status is not "
                                   "supported on a pass-headings roadmap yet — "
                                   "pass one call-level to_status, one call per "
                                   "target status"));
        }
        return cmdRoadmapLogPassFlipBatch(batch, roadmapPath, markdown,
                                          annotateMode);
    }
    const RoadmapParse::IdFormat batchFlipIdFormat = rlDecl(callerCanonical);
    // ANTS-7352 — each format is walked once: these walks detect the format,
    // resolve every locator, and find each target again at apply time, since
    // `lines` does not change before the descending apply below.
    const QVector<GfmBullet> gbs = walkGfmBullets(lines, batchFlipIdFormat);
    const bool isGfm = !gbs.isEmpty();
    // ANTS-3565 — a mixed GFM+ants-v1 roadmap (GFM-majority with appended
    // `- 📋 [ID]` emoji bullets) must resolve locators against EITHER set, so
    // walk ants-v1 whenever the file is big enough — not only when there are
    // zero GFM bullets. `hasV1walk` gates that walk; `isV1` stays the pure
    // ants-v1 signal (no GFM bullets) used for the top-level `format` label
    // and the unrecognised-format refusal.
    const bool hasV1walk = markdownBytes > kRoadmapMinParseableSize;
    const QVector<AntsV1Bullet> vbs = hasV1walk ? walkAntsV1Bullets(lines)
                                                : QVector<AntsV1Bullet>();
    const bool isV1 = !isGfm && !vbs.isEmpty();
    if (!isGfm && !isV1) {
        return rlErr(QStringLiteral("unrecognised_format"),
            QStringLiteral("roadmap_log: \"%1\" parsed zero bullets (neither "
                           "GFM-task-list nor ants-v1) — cannot flip_batch")
                .arg(roadmapPath));
    }

    // ANTS-3809 § 2.1 — resolve the write target once, HERE, because § 2.4's
    // per-locator `line_range` refusal below has to know whether this project is
    // store-served. Resolving is not the dispatch: the store-versus-markdown
    // choice happens after phase 1, so every FORMAT refusal — the `anchor`
    // bad_op_combo in the ants-v1 branch — still runs ahead of it, which is what
    // § 2.4 requires.
    // ANTS-3863 — from memory: the batch walks `markdown` to locate every
    // bullet, so it is already read and needed on both backends.
    QJsonDocument seamRefusal;
    const auto writeTarget = writeTargetOrRefusal(callerCanonical, markdown, &seamRefusal);
    if (!seamRefusal.isNull())
        return seamRefusal;

    // 6. Phase 1 — resolve every locator against ONE walk. A target
    //    carries everything needed to apply later: line indices, note,
    //    and (GFM) whether anchor injection is wanted.
    FlipBatchResolver resolver(annotateMode, targetEmoji, targetStatusWord,
                               gbs, vbs,
                               writeTarget ? writeTarget->store : nullptr,
                               writeTarget ? writeTarget->projectId : 0);
    if (const auto refusal = resolver.resolveAll(locators))
        return *refusal;
    QVector<FlipBatchTarget> &targets = resolver.targets;
    const QJsonArray &skipped = resolver.skipped;

    if (targets.isEmpty())
        return rlNothingResolved(opName, annotateMode, skipped,
                                 isGfm ? QStringLiteral("gfm")
                                       : QStringLiteral("ants-v1"),
                                 QString(), QFileInfo(roadmapPath).fileName());

    // ANTS-3809 § 2.2 — the store path: N × flip in ONE transaction. It sits
    // after phase 1 because § 2.4 requires every per-locator FORMAT refusal to
    // run ahead of the store-versus-markdown dispatch — the `anchor`
    // bad_op_combo, and the `line_range` locator_unsupported beside it.
    // Locating is shared with the markdown path for the same reason
    // create_section shares its validation: on a migrated project the file is
    // the render's own output, so the same walk finds the same bullet.
    //
    // Placed ahead of 6.5 because anchor injection is a GFM concern and the
    // store path never wants one (ants-v1 has no caret anchors).
    if (writeTarget)
        return rlFlipBatchToStore(*writeTarget->store, writeTarget->projectId,
                                  req, opName, annotateMode, targetEmoji,
                                  callerCanonical, roadmapPath, targets,
                                  skipped);

    // 6.5 Anchor assignment (GFM injections) — deterministic ascending
    //     firstLine order so counter consumption is stable.
    FlipBatchCounter counter;
    if (const auto bad = rlAssignBatchAnchors(req, callerCanonical, roadmapPath,
                                              gbs, targets, &counter))
        return *bad;

    // 7. Phase 2 — apply DESCENDING firstLine so note inserts only shift
    //    already-applied (lower) targets. Build result in input order.
    const FlipBatchApplied applied =
        rlApplyBatchTargets(lines, targets, gbs, vbs, annotateMode,
                            req.value(QStringLiteral("dry_run")).toBool());

    // 8-10. write once: the envelope, then the dry run or the writes.
    return rlWriteBatchFile(req, opName, annotateMode, isGfm, roadmapPath,
                            targetEmoji, lines, resolver, applied,
                            counter);
}

namespace {

// Steps 1-2 of cmdRoadmapLogFlipBatch after caller_cwd: to_status (required
// under flip_batch; refused under annotate_batch, which leaves every located
// item's status untouched) and the locators array.
std::optional<QJsonDocument> rlCheckFlipBatchArgs(const QJsonObject &req,
                                                  bool annotateMode,
                                                  const QString &opName,
                                                  QString *targetEmoji,
                                                  QString *targetStatusWord) {
    const QString toStatus = req.value(QStringLiteral("to_status")).toString();
    if (annotateMode) {
        // Mirrors op:"annotate"'s bad_op_combo rather than ignoring the field:
        // a caller who passes to_status here means to change status, and
        // silently dropping it would leave them believing a flip had happened.
        if (!toStatus.isEmpty())
            return rlErr(QStringLiteral("bad_op_combo"),
                QStringLiteral("roadmap_log: to_status is not accepted under "
                               "op:\"annotate_batch\" — annotate leaves status "
                               "unchanged; use op:\"flip_batch\" with a "
                               "per-locator `note` to change status and "
                               "annotate in one call"));
    }
    else if (!toStatus.isEmpty() &&
             // Same synonyms as op:"flip" (rlCanonicalToStatus: done / wip /
             // todo …), then the canonical word or emoji.
             !rcResolveStatus(rlCanonicalToStatus(toStatus),
                              targetEmoji, targetStatusWord))
        return rlErr(QStringLiteral("bad_status"),
            QStringLiteral("roadmap_log: unknown to_status \"%1\" — expected %2")
                .arg(toStatus, rcStatusWords().join(QStringLiteral(" / "))));

    // 2. locators array (required, non-empty).
    if (!req.value(QStringLiteral("locators")).isArray())
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: op:\"%1\" needs a `locators` "
                           "array of {id|anchor|headline|line_range} objects")
                .arg(opName));
    const QJsonArray locators = req.value(QStringLiteral("locators")).toArray();
    if (locators.isEmpty())
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: `locators` is empty"));
    // ANTS-5095 — bounded at amend_batch's cap: each locator walks the file on
    // the markdown path.
    if (locators.size() > kRlBatchCap)
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: `locators` holds at most %1 entries; "
                           "got %2").arg(kRlBatchCap).arg(locators.size()));
    // ANTS-5358 — a locator may carry its own to_status; the call-level one is
    // the fallback, as `status` is on append_batch. It is required only when
    // some locator has none.
    if (!annotateMode && toStatus.isEmpty()) {
        for (const auto &v : locators) {
            if (v.toObject().value(QStringLiteral("to_status")).toString().isEmpty())
                return rlErr(QStringLiteral("missing_field"),
                    QStringLiteral("roadmap_log: to_status is required under "
                                   "op:\"flip_batch\" — at call level, or on "
                                   "every locator"));
        }
    }
    return std::nullopt;
}

auto rlHeadlineHash(const QString &h) {
    return RoadmapParse::fnv1a64(RoadmapParse::normaliseHeadline(h));
}

// The firstLines a locator picks from either bullet shape: by id (the
// field `idField` names), else by headline, else by a 1-based inclusive
// line range. The GFM-only anchor is matched at its call.
template <typename Bullet, typename IdField>
QVector<int> rlMatchLocator(const QVector<Bullet> &bullets, IdField idField,
                            QHash<quint64, QVector<int>> &byHeadline,
                            const QString &id, const QString &headline,
                            const QJsonArray &range) {
    QVector<int> picked;
    if (!id.isEmpty()) {
        for (const auto &b : bullets)
            if (b.*idField == id) picked.append(b.firstLine);
    } else if (!headline.isEmpty()) {
        if (byHeadline.isEmpty())
            for (const auto &b : bullets)
                byHeadline[rlHeadlineHash(b.headline)].append(b.firstLine);
        picked = byHeadline.value(rlHeadlineHash(headline));
    } else {
        const int a = range.at(0).toInt(), z = range.at(1).toInt();
        for (const auto &b : bullets)
            if (b.firstLine + 1 >= a && b.firstLine + 1 <= z)
                picked.append(b.firstLine);
    }
    return picked;
}

FlipBatchResolver::FlipBatchResolver(bool annotateMode,
                                     const QString &targetEmoji,
                                     const QString &targetStatusWord,
                                     const QVector<GfmBullet> &gbs,
                                     const QVector<AntsV1Bullet> &vbs,
                                     RoadmapStore *store, qint64 projectId)
    : annotateMode(annotateMode), targetEmoji(targetEmoji),
      targetStatusWord(targetStatusWord), gbs(gbs), vbs(vbs),
      isGfm(!gbs.isEmpty()), store(store), projectId(projectId) {
    if (store && !isGfm) {
        for (const AntsV1Bullet &b : vbs) {
            fileIds << b.id;
            fileHeads << b.headline;
        }
    }
}

void FlipBatchResolver::skip(int idx, const QString &code, const QString &err) {
    rlSkipLocator(skipped, idx, code, err);
}

// A locator whose bullet an earlier locator already claimed is reported,
// not dropped: the caller asked for two writes and gets one.
void FlipBatchResolver::skipDuplicate(int idx, int key) {
    const int first = claimedBy.value(key, -1);
    skip(idx, QStringLiteral("duplicate_locator"),
         QStringLiteral("locator names the same item as locator %1, "
                        "which already claimed it — the item is written "
                        "once, by locator %1").arg(first));
}

// A locator's fields, note and status, each checked; nullopt when the locator
// landed in skipped[].
std::optional<FlipBatchLocator>
FlipBatchResolver::readLocator(int li, const QJsonObject &loc) {
    const QString locId       = loc.value(QStringLiteral("id")).toString();
    const QString locAnchor   = loc.value(QStringLiteral("anchor")).toString();
    const QString locHeadline = loc.value(QStringLiteral("headline")).toString();
    const QJsonArray locRange = loc.value(QStringLiteral("line_range")).toArray();
    const bool noAnchor       = loc.value(QStringLiteral("no_anchor")).toBool(false);
    QString note              = loc.value(QStringLiteral("note")).toString();
    // ANTS-1995 — reject an oversize note before the backtracking scrub.
    if (note.size() > kRcMaxNoteChars) {
        skip(li, QStringLiteral("too_large"),
             QStringLiteral("note exceeds %1-char cap (got %2)")
                 .arg(kRcMaxNoteChars).arg(note.size()));
        return std::nullopt;
    }
    QStringList noteScrubbed;
    if (!note.isEmpty()) rcScrubLeakedToolXml(note, noteScrubbed);
    // ANTS-4470 — an annotate with no note writes nothing, which op:
    // "annotate" refuses outright (missing_field). Here it is refused PER
    // LOCATOR into skipped[], because that is this op's failure model: one
    // noteless locator must not cost the batch its other closures. When
    // every locator is noteless the all-failed path below still fires, so
    // the whole-call refusal is preserved for the whole-call mistake.
    if (annotateMode && note.isEmpty()) {
        skip(li, QStringLiteral("missing_field"),
             QStringLiteral("op:\"annotate_batch\" requires a non-empty "
                            "`note` on every locator — this one has none, "
                            "and an annotate without a note writes nothing"));
        return std::nullopt;
    }
    // ANTS-5358 — this locator's own to_status, else the call-level one.
    QString locEmoji = targetEmoji, locWord = targetStatusWord;
    const QString locTo = loc.value(QStringLiteral("to_status")).toString();
    if (!locTo.isEmpty()) {
        if (annotateMode) {
            skip(li, QStringLiteral("bad_op_combo"),
                 QStringLiteral("to_status is not accepted on an "
                                "op:\"annotate_batch\" locator — annotate "
                                "leaves status unchanged"));
            return std::nullopt;
        }
        // The single flip's synonyms (done / wip / todo …) resolve here too.
        if (!rcResolveStatus(rlCanonicalToStatus(locTo), &locEmoji, &locWord)) {
            skip(li, QStringLiteral("bad_status"),
                 QStringLiteral("unknown to_status \"%1\" — expected %2")
                     .arg(locTo, rcStatusWords().join(QStringLiteral(" / "))));
            return std::nullopt;
        }
    }
    // ANTS-4549 — per LOCATOR, so one bad note does not cost the batch the
    // other closures; the same guard op:"flip"/"annotate" runs above.
    {
        QString shadowErr;
        if (rlNoteDeclaresTrailer(note, &shadowErr)) {
            skip(li, QStringLiteral("body_shadowed"), shadowErr);
            return std::nullopt;
        }
    }
    // ANTS-4532 — after the guard above, never before it.
    note = rlWrapNote(note);

    const bool hasRange = (locRange.size() == 2);
    if (locId.isEmpty() && locAnchor.isEmpty() &&
        locHeadline.isEmpty() && !hasRange) {
        skip(li, QStringLiteral("missing_field"),
             QStringLiteral("locator needs one of id / anchor / "
                            "headline / line_range"));
        return std::nullopt;
    }

    FlipBatchLocator out;
    out.index        = li;
    out.id           = locId;
    out.anchor       = locAnchor;
    out.headline     = locHeadline;
    out.range        = locRange;
    out.noAnchor     = noAnchor;
    out.note         = note;
    out.noteScrubbed = noteScrubbed;
    out.toEmoji      = locEmoji;
    out.toWord       = locWord;
    out.isRange      = locId.isEmpty() && locAnchor.isEmpty() && locHeadline.isEmpty();
    return out;
}

std::optional<QJsonDocument>
FlipBatchResolver::resolveAll(const QJsonArray &locators) {
    for (int li = 0; li < locators.size(); ++li) {
        const std::optional<FlipBatchLocator> loc =
            readLocator(li, locators.at(li).toObject());
        if (!loc) continue;

        // ANTS-3809 § 2.4 — `line_range` cannot be served by the store.
        // ANTS-3793 § 2.1.1 fills firstLine with 0 on the store path, so the
        // predicate `firstLine + 1 >= a` is true for EVERY bullet whenever the
        // range starts at line 1 — a locator that silently flips the whole
        // roadmap, strictly worse than one that matches nothing. Refused per
        // locator, into the skipped[] this op already returns, so a mixed batch
        // still applies its other locators.
        //
        // isRange's three emptiness guards are what keep § 2.4's OTHER ordering rule
        // intact without duplicating this check in both format branches: a range
        // is the EFFECTIVE locator only when id / anchor / headline are all
        // absent (both branches put it last in precedence), so a locator
        // carrying an `anchor` never reaches here and still gets the ants-v1
        // branch's bad_op_combo — the format refusal § 2.4 requires ahead of the
        // store dispatch.
        if (store && loc->isRange) {
            skip(li, QStringLiteral("locator_unsupported"),
                 rlStoreLineRangeMessage());
            continue;
        }

        // ANTS-4485 — on a store-backed ants-v1 project an id or headline
        // locates in the STORE, so an item absent from the file is still
        // writable. The target has no file line; its claimKey is the item's
        // negated pk, which no file line can equal.
        if (store && !isGfm && loc->anchor.isEmpty() &&
            (!loc->id.isEmpty() || !loc->headline.isEmpty())) {
            if (const auto refusal = claimStoreTarget(*loc))
                return refusal;
            continue;
        }

        // Collect candidate firstLines for this locator (precedence
        // id > anchor > headline > line_range; range may match many).
        QVector<int> candidates;
        bool viaV1 = true;  // ANTS-3565 — this locator resolved via ants-v1
        if (isGfm)
            candidates = gfmCandidates(*loc, &viaV1);
        else if (!antsV1Candidates(*loc, &candidates))
            continue;
        claimFileTargets(*loc, candidates, viaV1);
    }
    return std::nullopt;
}

// The store route: an id or headline on a store-backed ants-v1 project.
std::optional<QJsonDocument>
FlipBatchResolver::claimStoreTarget(const FlipBatchLocator &loc) {
    const LocateOutcome at = rlLocateTarget(
        *store, projectId, loc.id, loc.headline,
        fileIds, fileHeads, &headlineIndex);
    if (!at.itemPk) {
        if (at.code == QLatin1String("store_failed"))
            return rlErr(at.code, at.error);
        skip(loc.index, at.code, at.error);
        return std::nullopt;
    }
    const int key = -int(at.itemPk) - 1;
    if (claimedKeys.contains(key)) {
        skipDuplicate(loc.index, key);
        return std::nullopt;
    }
    FlipBatchTarget t;
    t.claimKey     = key;
    t.itemPk       = at.itemPk;
    t.note         = loc.note;
    t.noteScrubbed = loc.noteScrubbed;
    t.locatorIndex = loc.index;
    t.toEmoji      = loc.toEmoji;
    t.toWord       = loc.toWord;
    t.isV1Bullet   = true;
    t.id           = at.id;
    t.headline     = at.headline;
    t.fromStatus   = rcStatusEmoji(at.status);
    for (const AntsV1Bullet &b : vbs)
        if (!at.id.isEmpty() && b.id == at.id) t.fromStatus = b.status;
    claimedKeys.insert(key);
    claimedBy.insert(key, loc.index);
    targets.append(t);
    return std::nullopt;
}

// The GFM route: the locator against the GFM walk, falling back to a mixed
// roadmap's ants-v1 bullets. `*viaV1` says the fallback matched.
QVector<int> FlipBatchResolver::gfmCandidates(const FlipBatchLocator &loc,
                                              bool *viaV1) {
    QVector<int> candFirstLines;
    *viaV1 = false;
    if (loc.id.isEmpty() && !loc.anchor.isEmpty()) {
        for (const auto &b : gbs)
            if (b.anchor == loc.anchor) candFirstLines.append(b.firstLine);
    } else {
        candFirstLines = rlMatchLocator(gbs, &GfmBullet::boldId, gfmByHeadline,
                                        loc.id, loc.headline, loc.range);
    }
    // ANTS-3565 — mixed-format fallback: no GFM candidate for an
    // id/headline locator → try the appended ants-v1 emoji bullets
    // (anchor is GFM-only). ANTS-3570 extends this to a line_range
    // locator: an emoji bullet appended into a GFM-majority roadmap
    // sits on a line no GFM row occupies, so a range that matched zero
    // GFM rows must still walk the ants-v1 set for a line in-range.
    if (candFirstLines.isEmpty() && loc.anchor.isEmpty()) {
        candFirstLines = rlMatchLocator(vbs, &AntsV1Bullet::id, v1ByHeadline,
                                        loc.id, loc.headline, loc.range);
        if (!candFirstLines.isEmpty()) *viaV1 = true;
    }
    return candFirstLines;
}

// The ants-v1 route; false when the locator was skipped.
bool FlipBatchResolver::antsV1Candidates(const FlipBatchLocator &loc,
                                         QVector<int> *candidates) {
    if (!loc.anchor.isEmpty()) {
        // ANTS-3809 § 7 — `line_range` dropped from the advice. It is
        // refused outright on a migrated project (§ 2.4: the store
        // path zeroes firstLine, so a range starting at line 1 would
        // match EVERY bullet), and a migrated project is the only kind
        // the store path serves — so this hint sent a caller from one
        // refusal straight into another.
        skip(loc.index, QStringLiteral("bad_op_combo"),
             QStringLiteral("anchor locator unsupported on ants-v1 "
                            "— use id or headline"));
        return false;
    }
    *candidates = rlMatchLocator(vbs, &AntsV1Bullet::id, v1ByHeadline,
                                 loc.id, loc.headline, loc.range);
    return true;
}

// Turns a file route's candidates into targets: none is bullet_not_found, and
// several are bullet_ambiguous unless the locator is a line range.
void FlipBatchResolver::claimFileTargets(const FlipBatchLocator &loc,
                                         const QVector<int> &candidates,
                                         bool viaV1) {
    if (candidates.isEmpty()) {
        skip(loc.index, QStringLiteral("bullet_not_found"),
             QStringLiteral("locator matched zero bullets"));
        return;
    }
    if (!loc.isRange && candidates.size() > 1) {
        // ANTS-7902 — the single-item ops' advice and suggestions[]
        // (the first three matched bullets), from the set that matched.
        QVector<int> idx;
        QString advice;
        QJsonArray suggestions;
        const auto explain = [&](const auto &bullets) {
            for (int i = 0; i < bullets.size(); ++i)
                if (candidates.contains(bullets.at(i).firstLine)) idx.append(i);
            advice = rlNarrowAdvice(rlMatchedOf(bullets, idx), loc.id,
                                    loc.anchor, loc.headline);
            suggestions = rlFileSuggestions(bullets, idx, loc.id, loc.headline);
        };
        if (viaV1) explain(vbs); else explain(gbs);
        rlSkipLocator(skipped, loc.index, QStringLiteral("bullet_ambiguous"),
            QStringLiteral("locator matched %1 bullets — %2")
                .arg(candidates.size()).arg(advice),
            suggestions);
        return;
    }

    // Materialise a Target per matched bullet (dedup on its line). A
    // single-bullet locator that repeats an earlier one is skipped as
    // duplicate_locator; a line_range overlapping earlier locators is
    // skipped only when every bullet it matched was already claimed.
    int dupKey = 0, dupCount = 0;
    for (const int fl : candidates) {
        if (claimedKeys.contains(fl)) {
            if (dupCount++ == 0) dupKey = fl;
            continue;
        }
        FlipBatchTarget t;
        t.claimKey     = fl;
        t.firstLine    = fl;
        t.note         = loc.note;
        t.noteScrubbed = loc.noteScrubbed;
        t.locatorIndex = loc.index;
        t.toEmoji      = loc.toEmoji;
        t.toWord       = loc.toWord;
        t.isV1Bullet   = viaV1;
        if (!viaV1) {
            const auto it = std::find_if(gbs.begin(), gbs.end(),
                [fl](const GfmBullet &b){ return b.firstLine == fl; });
            if (it->insideFenced) {
                skip(loc.index, QStringLiteral("anchor_unsafe_context"),
                     QStringLiteral("bullet at line %1 is inside a fenced "
                                    "code block — refusing").arg(fl + 1)
                         + rcFenceOpenerHint(it->fenceOpenLine));
                continue;
            }
            t.headlineLine = it->headlineLine;
            t.fromStatus   = it->status;
            t.id           = it->boldId;
            t.headline     = it->headline;
            t.anchor       = it->anchor;
            t.wantAnchor   = !loc.noAnchor && it->boldId.isEmpty() &&
                             it->anchor.isEmpty();
        } else {
            const auto it = std::find_if(vbs.begin(), vbs.end(),
                [fl](const AntsV1Bullet &b){ return b.firstLine == fl; });
            if (it->insideFenced) {
                skip(loc.index, QStringLiteral("anchor_unsafe_context"),
                     QStringLiteral("bullet at line %1 is inside a fenced "
                                    "code block — refusing").arg(fl + 1)
                         + rcFenceOpenerHint(it->fenceOpenLine));
                continue;
            }
            t.headlineLine = fl;
            t.fromStatus   = it->status;
            t.id           = it->id;
            t.headline     = it->headline;
        }
        claimedKeys.insert(fl);
        claimedBy.insert(fl, loc.index);
        targets.append(t);
    }
    if (dupCount > 0 && (!loc.isRange || dupCount == candidates.size()))
        skipDuplicate(loc.index, dupKey);
}

// 6.5 — each GFM target that wants an anchor gets the next id, in ascending
// firstLine order; `out` keeps the counter's path, start and end.
std::optional<QJsonDocument> rlAssignBatchAnchors(const QJsonObject &req,
                                                  const QString &callerCanonical,
                                                  const QString &roadmapPath,
                                                  const QVector<GfmBullet> &gbs,
                                                  QVector<FlipBatchTarget> &targets,
                                                  FlipBatchCounter *out) {
    QVector<FlipBatchTarget*> injectTargets;
    for (FlipBatchTarget &t : targets) if (t.wantAnchor) injectTargets.append(&t);
    if (!injectTargets.isEmpty()) {
        std::sort(injectTargets.begin(), injectTargets.end(),
            [](FlipBatchTarget *a, FlipBatchTarget *b){ return a->firstLine < b->firstLine; });
        QString prefix = req.value(QStringLiteral("prefix_hint")).toString();
        if (prefix.isEmpty()) {
            prefix = RoadmapParse::leafIdPrefix(
                QFileInfo(callerCanonical).fileName());
        } else if (const auto bad = rlValidateIdPrefix(   // ANTS-6236
                       prefix, QStringLiteral("prefix_hint"))) {
            return *bad;
        }
        // ANTS-3350 — beside the RESOLVED roadmap, as op:"append" does.
        out->counterPath =
            RoadmapFoldIn::counterPathIn(QFileInfo(roadmapPath).absolutePath());
        // An absent or empty counter reads as 0 (RlCounter says why).
        const RlCounter read = rlReadCounter(out->counterPath);
        if (read.failed())
            return rlErr(QStringLiteral("counter_read_failed"), read.error(out->counterPath));
        qint64 counter = read.value;
        // ANTS-5094 — floor to the anchors already in the file.
        counter = std::max(counter, rlMaxGfmAnchorForPrefix(gbs, prefix));
        out->counterStart = counter;
        for (FlipBatchTarget *t : injectTargets) {
            ++counter;
            t->anchorToInject = prefix.toLower() + QLatin1Char('-') +
                QStringLiteral("%1").arg(counter, 4, 10, QLatin1Char('0'));
        }
        out->newCounter = counter;
    }
    return std::nullopt;
}

// Phase 2 — applies every target to `lines`, bottom-up.
FlipBatchApplied rlApplyBatchTargets(QStringList &lines,
                                     const QVector<FlipBatchTarget> &targets,
                                     const QVector<GfmBullet> &gbs,
                                     const QVector<AntsV1Bullet> &vbs,
                                     bool annotateMode, bool dryRun) {
    QVector<FlipBatchTarget> applyOrder = targets;
    std::sort(applyOrder.begin(), applyOrder.end(),
        [](const FlipBatchTarget &a, const FlipBatchTarget &b) {
            return a.firstLine > b.firstLine;
        });
    FlipBatchApplied applied;
    // ANTS-5095 / ANTS-7352 — the phase-1 walks, not one per target. Safe
    // because targets apply bottom-up: an edit to a lower bullet never moves
    // or changes the lines of a bullet above it.
    const QVector<GfmBullet> &liveGfm = gbs;
    const QVector<AntsV1Bullet> &liveV1 = vbs;
    for (const FlipBatchTarget &t : applyOrder) {
        // Locate the live bullet at t.firstLine and apply.
        QString hlText;  // ANTS-2089 — for the post_bullets compact echo
        // ANTS-3565 — apply per the bullet's OWN format, not the file's
        // dominant one: a mixed roadmap flips its GFM and emoji bullets in the
        // same batch.
        if (!t.isV1Bullet) {
            const auto it = std::find_if(liveGfm.begin(), liveGfm.end(),
                [&t](const GfmBullet &b){ return b.firstLine == t.firstLine; });
            if (it == liveGfm.end()) continue;  // should not happen
            hlText = it->headline;
            // ANTS-4470 — the walk still runs under annotate (it supplies
            // hlText and proves the bullet is still there); only the status
            // surgery is skipped. Anchor injection goes with it: it is part of
            // the flip, and op:"annotate" injects none either.
            if (!annotateMode)
                applyGfmFlip(lines, *it, t.toEmoji, t.anchorToInject);
        } else {
            const auto it = std::find_if(liveV1.begin(), liveV1.end(),
                [&t](const AntsV1Bullet &b){ return b.firstLine == t.firstLine; });
            if (it == liveV1.end()) continue;
            hlText = it->headline;
            if (!annotateMode)                       // ANTS-4470
                applyAntsV1Flip(lines, *it, t.toEmoji);
        }
        applied.headlineByFirstLine.insert(t.firstLine, hlText);
        int noteLine = -1;
        bool noteAlreadyPresent = false;
        if (!t.note.isEmpty())
            noteLine = appendBodyNote(lines, t.headlineLine, t.note,
                                      &noteAlreadyPresent);

        QJsonObject r;
        r["line"]        = t.firstLine + 1;
        r["from_status"] = t.fromStatus;
        // ANTS-4470 — under annotate the item keeps the status it had.
        r["to_status"]   = annotateMode ? t.fromStatus : t.toEmoji;
        // ANTS-3565 — tag emoji bullets resolved via the mixed-format fallback
        // so the caller can tell them apart from the file's dominant GFM rows.
        if (t.isV1Bullet) r["format"] = QStringLiteral("ants-v1");
        if (!t.id.isEmpty())     r["id"]     = t.id;
        if (!t.anchor.isEmpty()) r["anchor"] = t.anchor;
        if (!t.anchorToInject.isEmpty()) {
            r["anchor_injected"] = true;
            r["anchor"]          = t.anchorToInject;
        }
        if (!t.note.isEmpty()) {
            // ANTS-4463 — a preview never claims the append happened.
            r[dryRun ? QStringLiteral("note_would_append")
                     : QStringLiteral("note_appended")] = !noteAlreadyPresent;
            r["note_line"]     = noteLine + 1;
            if (noteAlreadyPresent) r["note_already_present"] = true;
        }
        if (!t.noteScrubbed.isEmpty()) {
            QJsonArray dropped;
            for (const QString &n : t.noteScrubbed) dropped.append(n);
            r["note_scrubbed_params"] = dropped;
        }
        applied.resultByFirstLine.insert(t.firstLine, r);
    }
    return applied;
}

// Steps 8-10 of the markdown path: the reply, and unless dry_run the counter
// then ROADMAP.md, each written once.
QJsonDocument rlWriteBatchFile(const QJsonObject &req, const QString &opName,
                               bool annotateMode, bool isGfm,
                               const QString &roadmapPath,
                               const QString &targetEmoji,
                               const QStringList &lines,
                               const FlipBatchResolver &resolved,
                               const FlipBatchApplied &applied,
                               const FlipBatchCounter &counter) {
    // 8. write once.
    const QString updated = lines.join(QChar('\n'));

    // 9. envelope — `flipped` in firstLine-ascending order. Built once for
    // the dry run and the write; each adds its own keys below. Every target
    // on this path is file-located, so each claim key is its line.
    QList<int> orderedFirstLines = resolved.claimedKeys.values();
    std::sort(orderedFirstLines.begin(), orderedFirstLines.end());
    QJsonArray flipped;
    // ANTS-2089 — confirm-after compact echo, built in the same
    // firstLine-ascending order as `flipped`.
    const bool echoHeadline = rcReturnHeadlineOnly(req);
    QJsonArray postBullets;
    for (const int fl : orderedFirstLines) {
        if (!applied.resultByFirstLine.contains(fl)) continue;
        const QJsonObject r = applied.resultByFirstLine.value(fl);
        flipped.append(r);
        if (echoHeadline) {
            postBullets.append(rcCompactBullet(
                r.value(QStringLiteral("id")).toString(),
                rcStatusWord(r.value(QStringLiteral("to_status")).toString()),
                applied.headlineByFirstLine.value(fl)));
        }
    }

    QJsonObject out;
    out["ok"]            = true;
    out["op"]            = opName;
    out["format"]        = isGfm ? QStringLiteral("gfm")
                                 : QStringLiteral("ants-v1");
    out["file"]          = QFileInfo(roadmapPath).fileName();
    if (!annotateMode && !targetEmoji.isEmpty())   // ANTS-4470, ANTS-5358
        out["to_status"] = targetEmoji;
    out["write_path"]    = QStringLiteral("patch");      // ANTS-4464
    out["flipped"]       = flipped;
    out["skipped"]       = resolved.skipped;
    out["skipped_count"] = resolved.skipped.size();
    if (counter.newCounter >= 0 && counter.newCounter != counter.counterStart)
        out["counter"] = counter.newCounter;

    // ANTS-2136 — dry_run preview: every locator has resolved or landed in
    // `skipped`, the surgery is computed in-memory; return the would-be
    // flipped/skipped sets + bytes WITHOUT writing ROADMAP.md or bumping
    // .roadmap-counter. `would_flip_count` parallels append_batch's
    // would_apply_count.
    if (req.value(QStringLiteral("dry_run")).toBool()) {
        out["dry_run"]          = true;
        out["would_flip_count"] = flipped.size();
        out["bytes"]            = static_cast<qint64>(updated.toUtf8().size());
        return QJsonDocument(out);
    }

    // 10. counter once, only if an anchor was injected — BEFORE ROADMAP.md
    // (ANTS-5094), so a failure refuses with the file untouched.
    if (counter.newCounter >= 0 && counter.newCounter != counter.counterStart &&
        !rlWriteCounter(counter.counterPath, counter.newCounter))
        return rlErr(QStringLiteral("counter_write_failed"),
            QStringLiteral("roadmap_log: atomic write of .roadmap-counter "
                           "failed"));

    const qint64 sizeBefore = QFileInfo(roadmapPath).size();   // ANTS-3702
    if (const QString err = rlAtomicWrite(roadmapPath, updated); !err.isEmpty())
        return rlErr(QStringLiteral("roadmap_write_failed"), err);

    out["flipped_count"] = flipped.size();
    rcSetWriteBytes(out, sizeBefore, static_cast<qint64>(updated.toUtf8().size()));
    if (echoHeadline) out["post_bullets"] = postBullets;
    return QJsonDocument(out);
}

}  // namespace

// ANTS-1879 INV-10 — shared bullet-formatting helper. Extracted from
// cmdRoadmapLogAppend's bullet-text block so cmdRoadmapLogAppendBatch
// can format each bullet through the same code path. `bulletReq` is
// the per-bullet object (single-bullet path passes the whole `req`).
QString RemoteControl::formatRoadmapBullet(
    const QJsonObject &bulletReq,
    const QString    &idStr,
    const QString    &statusEmoji,
    QStringList      &scrubbedNames,
    int              *unnamedRemovals,
    QStringList      *removedFragments)
{
    const QString headline =
        bulletReq.value(QStringLiteral("headline")).toString();
    const QString kind =
        bulletReq.value(QStringLiteral("kind")).toString();
    const QString source =
        bulletReq.value(QStringLiteral("source")).toString();

    QString bullet;
    bullet += QStringLiteral("- ") + statusEmoji + QChar(' ') +
              QChar('[') + idStr + QChar(']') + QChar(' ') +
              QStringLiteral("**") +
              rcSanitizeBulletField(headline, rlFieldCap(QStringLiteral("headline"))) +
              QStringLiteral("**\n");

    // ANTS-1551 — defensive scrub of leaked tool-call XML.
    QString body = bulletReq.value(QStringLiteral("body")).toString();
    rcScrubLeakedToolXml(body, scrubbedNames, unnamedRemovals,
                         removedFragments);   // ANTS-4938
    if (!body.isEmpty()) {
        const QStringList lines = body.split(QChar('\n'));
        for (const QString &ln : lines)
            // ANTS-3417 — right-strip so an empty/space-only body line doesn't
            // emit the bare "  " hang indent as trailing whitespace.
            bullet += rcRightStrip(QStringLiteral("  ") + ln) + QChar('\n');
    }
    const QString layman =
        bulletReq.value(QStringLiteral("layman")).toString();
    if (!layman.isEmpty()) {
        // ANTS-4955 — the same line the store's render would publish.
        bullet += QStringLiteral("  **Layman:** ") +
                  RoadmapRender::laymanRendered(RoadmapRender::laymanForStore(
                      rcSanitizeBulletField(layman, rlFieldCap(QStringLiteral("layman"))))) +
                  QChar('\n');
    }
    bullet += QStringLiteral("  Kind: ") + kind + QStringLiteral(".\n");
    const QJsonArray lanesArr =
        bulletReq.value(QStringLiteral("lanes")).toArray();
    if (!lanesArr.isEmpty()) {
        QStringList laneStrs;
        for (const auto &v : lanesArr) laneStrs.append(v.toString());
        bullet += QStringLiteral("  Lanes: ") +
                  laneStrs.join(QStringLiteral(", ")) +
                  QStringLiteral(".\n");
    }
    // ANTS-3382 — optional Evidence: file paths for image/log-driven
    // bullets. Rendered WITHOUT a trailing period (evidence paths contain
    // dots; a sentence period would read as part of the last path).
    const QJsonArray evidenceArr =
        bulletReq.value(QStringLiteral("evidence")).toArray();
    if (!evidenceArr.isEmpty()) {
        // Newlines and commas stripped, so one path can't break the
        // single-line `Evidence:` field shape.
        const QStringList evStrs = rlSanitisedListArg(evidenceArr);
        if (!evStrs.isEmpty())
            bullet += QStringLiteral("  Evidence: ") +
                      evStrs.join(QStringLiteral(", ")) +
                      QChar('\n');
    }
    bullet += QStringLiteral("  Source: ") +
              rcSanitizeBulletField(source, rlFieldCap(QStringLiteral("source"))) +
              QStringLiteral(".\n");
    // ANTS-8039 — checked by rlTakeBulletPriority().
    if (const int band = bulletReq.value(QStringLiteral("priority")).toInt())
        bullet += QStringLiteral("  ") +
                  RoadmapRender::priorityLine(
                      {band, bulletReq.value(QStringLiteral("priority_reason")).toString()}) +
                  QChar('\n');
    bullet += QChar('\n');
    return bullet;
}

// ANTS-1878 — roadmap_log op:"create_section". Splice a new
// ## / ### heading at after_section.lineEnd. No counter touch
// (creating a section does not allocate an id). See docs/specs/ANTS-1878-roadmap-log-op-create-section.md.
int RemoteControl::createSectionSkipCount(const QVector<int> &levelsAfter,
                                          int newLevel) {
    int n = 0;
    while (n < levelsAfter.size() && levelsAfter.at(n) > newLevel)
        ++n;
    return n;
}

QJsonDocument RemoteControl::cmdRoadmapLogCreateSection(const QJsonObject &req) {
    // 1. Required fields.
    const QString callerRaw =
        req.value(QStringLiteral("caller_cwd")).toString();
    // ANTS-5315 — derived by § 2.3a when omitted for a level-2 version title.
    QString afterSection =
        req.value(QStringLiteral("after_section")).toString();
    // ANTS-6995 — the other anchor, as move_section takes it.
    const QString beforeArg =
        req.value(QStringLiteral("before_section")).toString().trimmed();
    // ANTS-7851 — `headline` names the heading, as it does on op:append.
    QString title = req.value(QStringLiteral("title")).toString();
    if (title.isEmpty())
        title = req.value(QStringLiteral("headline")).toString();
    // `level` is a JSON number; absence vs explicit 0 both map to 0 here,
    // so distinguish "absent" via contains().
    const bool hasLevel = req.contains(QStringLiteral("level"));
    const int level    = hasLevel
        ? req.value(QStringLiteral("level")).toInt() : 0;

    // ANTS-7858 — one refusal names every missing field, so a caller fixes
    // them in one retry. The anchors join the list only beside another gap:
    // alone, § 2.3a may still derive one, and the check after it refuses.
    QStringList missing;
    if (callerRaw.isEmpty()) missing << QStringLiteral("caller_cwd");
    if (!hasLevel)           missing << QStringLiteral("level");
    if (title.isEmpty())     missing << QStringLiteral("title");
    if (!missing.isEmpty()) {
        if (afterSection.isEmpty() && beforeArg.isEmpty() &&
            (level != 2 || RoadmapIndex::versionOfTitle(title).isEmpty()))
            missing << QStringLiteral("after_section or before_section");
        QJsonObject env = rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: create_section needs %1")
                .arg(missing.join(QStringLiteral(", ")))).object();
        env[QStringLiteral("missing")] = QJsonArray::fromStringList(missing);
        return QJsonDocument(env);
    }
    if (!afterSection.isEmpty() && !beforeArg.isEmpty())
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: create_section takes at most one of "
                           "`after_section` or `before_section`"));

    // INV-3 — level enum.
    if (!RoadmapIndex::isSectionLevel(level))
        return rlErr(QStringLiteral("bad_level"),
            QStringLiteral("roadmap_log: create_section level must be 2 "
                           "or 3 (got %1)").arg(level));

    // 2-3. caller_cwd → ROADMAP.md → its text.
    const RlRoadmapFile located = rlLocateRoadmap(callerRaw);
    if (!located.ok())
        return rlErr(located.code, located.error);
    const QString &callerCanonical = located.callerCanonical;
    const QString &roadmapPath = located.roadmapPath;
    const QString &markdown = located.markdown;

    // The store write target, resolved before the gate below needs it.
    std::optional<RoadmapWriteTarget> target;
    {
        // ANTS-3863 — from memory: `markdown` is already read and spliced below.
        QJsonDocument refusal;
        target = writeTargetOrRefusal(callerCanonical, markdown, &refusal);
        if (!refusal.isNull())
            return refusal;
    }

    // INV-9 — unrecognised_format gate. ANTS-6640 — file-only, as append_batch's
    // is (ANTS-5371): a store project with no items yet renders no bullets.
    const auto preflightBullets = rlParse(markdown, callerCanonical);
    if (auto refusal = rlUnrecognisedFormat(roadmapPath, markdown,
                                            !target && preflightBullets.isEmpty()))
        return *refusal;
    // ANTS-2031 — heading-format roadmaps have no create_section writer.
    if (rcBulletsArePassHeadings(preflightBullets)) {
        return rcPassHeadingsWriteRefusal(
            roadmapPath, QStringLiteral("create_section"));
    }

    // 4. Locate after_section.
    const auto index = RoadmapIndex::buildIndex(markdown);

    // ANTS-5315 — docs/specs/ANTS-1878-roadmap-log-op-create-section.md § 2.3a. The version checks run
    // first, placed or supplied, so bad_title wins over missing_field and
    // slug_collision wherever both would apply.
    const QString titleVersion = RoadmapIndex::versionOfTitle(title);
    if (!titleVersion.isEmpty()) {
        const QString t = title.trimmed();
        const bool vPrefix = t.startsWith(QLatin1Char('v'));
        const int after = (vPrefix ? 1 : 0) + int(titleVersion.size());
        const bool preRelease = after < t.size() && t.at(after) == QLatin1Char('-');
        if (vPrefix || preRelease)
            return rlErr(QStringLiteral("bad_title"),
                QStringLiteral("roadmap_log: a release title is written %1 with no "
                               "leading `v` and no pre-release suffix; `-rcN` "
                               "belongs to the git tag. Existing `v`-titled "
                               "blocks still read as releases; op:"
                               "\"retitle_section\" renames one, changing "
                               "its slug")
                    .arg(titleVersion));
        if (const auto *dup = RoadmapIndex::findByVersion(index, titleVersion))
            return rlErr(QStringLiteral("bad_title"),
                QStringLiteral("roadmap_log: section \"%1\" already carries "
                               "version %2, and roadmap_query version: returns "
                               "only the first").arg(dup->slug, titleVersion));
    }
    bool placedByVersion = false;
    // ANTS-5563 — set only by version placement, when the new release is lower
    // than every existing one and the lowest is the first `##`: nothing
    // precedes it to be placed after.
    QString beforeSection = beforeArg;
    if (afterSection.isEmpty() && beforeSection.isEmpty()) {
        if (level == 2 && !titleVersion.isEmpty()) {
            QVector<const RoadmapIndex::Section *> h2;
            QStringList h2Versions;
            for (const auto &s : index) {
                if (s.level != 2) continue;
                h2.append(&s);
                h2Versions << RoadmapIndex::versionOfTitle(s.headingText);
            }
            const RlReleasePlace place = rlReleasePlacement(
                h2Versions, titleVersion, /*fallbackToEnd=*/false);
            if (place.after >= 0)  afterSection  = h2.at(place.after)->slug;
            if (place.before >= 0) beforeSection = h2.at(place.before)->slug;
            placedByVersion = !afterSection.isEmpty() || !beforeSection.isEmpty();
        }
        if (afterSection.isEmpty() && beforeSection.isEmpty())
            return rlErr(QStringLiteral("missing_field"),
                QStringLiteral("roadmap_log: after_section or before_section "
                               "is required, except for a level-2 release "
                               "title a place can be derived for"));
    }
    const RoadmapIndex::Section *sec = RoadmapIndex::findBySlug(
        index, beforeSection.isEmpty() ? afterSection : beforeSection);
    if (!sec)
        return QJsonDocument(rcdetail::rlSectionSlugRefusal(
            index,
            beforeArg.isEmpty() ? QStringLiteral("after_section")
                                : QStringLiteral("before_section"),
            beforeArg.isEmpty() ? afterSection : beforeArg));
    if (!beforeArg.isEmpty() && sec->level > level)
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: \"%1\" is deeper than the new section, "
                           "so putting it before \"%1\" would make it and its "
                           "later siblings subsections of the new one")
                .arg(beforeArg));

    // INV-5 — slug computation via the shared helper.
    const QString newSlug = RoadmapIndex::slugifyHeading(title);
    if (newSlug.isEmpty())
        return rlErr(QStringLiteral("bad_title"),
            QStringLiteral("roadmap_log: title \"%1\" produced an "
                           "empty slug").arg(title));

    // INV-6 — slug_collision.
    for (const auto &s : index) {
        if (s.slug == newSlug) {
            QJsonObject env;
            env["ok"]             = false;
            env["code"]           = QStringLiteral("slug_collision");
            env["error"]          = QStringLiteral(
                "roadmap_log: computed slug \"%1\" already exists in "
                "%4 (heading: \"%2\") — pick a different title. "
                "Slugs are roadmap-wide: to repeat a theme under another "
                "release, suffix the release (\"%3 — 0.1.0\")")
                .arg(newSlug, s.headingText, title,
                     QFileInfo(roadmapPath).fileName());
            env["computed_slug"]  = newSlug;
            return QJsonDocument(env);
        }
    }

    // 5. Build inserted block.
    const QString hashes = QString(level, QLatin1Char('#'));
    QStringList toInsert;
    toInsert << (hashes + QChar(' ') + title);
    toInsert << QString();   // blank after heading

    const QString introBody =
        req.value(QStringLiteral("intro_body")).toString();
    // ANTS-3809 § 2.2 — hoisted out of the block below so the store path can
    // hand setSectionIntro() the SAME wrapped text the splice would have
    // inserted, rather than re-deriving it and drifting.
    QStringList introWrapped;
    if (!introBody.isEmpty()) {
        // Single newline = paragraph break; double newlines collapse.
        // Then hard-wrap each paragraph at 80 cols on word boundaries.
        QStringList paragraphs;
        {
            QString current;
            const QStringList rawLines = introBody.split(QChar('\n'));
            for (const QString &ln : rawLines) {
                const QString trimmed = ln.trimmed();
                if (trimmed.isEmpty()) {
                    if (!current.isEmpty()) {
                        paragraphs.append(current);
                        current.clear();
                    }
                } else {
                    if (!current.isEmpty()) {
                        paragraphs.append(current);
                        current.clear();
                    }
                    current = trimmed;
                }
            }
            if (!current.isEmpty()) paragraphs.append(current);
        }
        QStringList &wrapped = introWrapped;
        constexpr int kWrapCols = 80;
        for (const QString &para : paragraphs) {
            const QStringList words = para.split(QChar(' '),
                                                 Qt::SkipEmptyParts);
            QString line;
            for (const QString &w : words) {
                const int need = line.isEmpty() ? w.size()
                                                : line.size() + 1 + w.size();
                if (line.isEmpty()) {
                    line = w;
                } else if (need <= kWrapCols) {
                    line += QChar(' ') + w;
                } else {
                    wrapped << line;
                    line = w;
                }
            }
            if (!line.isEmpty()) wrapped << line;
            wrapped << QString();   // blank between paragraphs
        }
        // Drop trailing blank from the paragraph-block.
        while (!wrapped.isEmpty() && wrapped.last().isEmpty())
            wrapped.removeLast();

        // INV-10 — stray-heading guard: what the next import reads as a
        // section (rlImportHeadingLevels).
        const QVector<int> headingLevels = rlImportHeadingLevels(wrapped);
        for (int i = 0; i < wrapped.size(); ++i) {
            const QString &ln = wrapped.at(i);
            if (headingLevels.at(i) > 0) {
                QJsonObject env;
                env["ok"]    = false;
                env["code"]  = QStringLiteral("bad_intro");
                env["error"] = QStringLiteral(
                    "roadmap_log: intro_body line \"%1\" is a Markdown "
                    "heading and would silently "
                    "add a section — reword the line").arg(ln);
                return QJsonDocument(env);
            }
        }
        for (const QString &ln : wrapped) toInsert << ln;
        toInsert << QString();   // blank closing the intro block
    }

    // ANTS-3809 § 2.2 — the store path. Everything above is validation against
    // the markdown index, and it is SHARED deliberately: on a migrated project
    // the file is the render's own output, so after_section, the computed slug
    // and the collision check resolve against the same text either way. Only
    // the mutation and the write differ, which is what INV-2 is about.
    {
        if (target) {
            RoadmapStore &store = *target->store;
            const qint64 projectId = target->projectId;
            const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();

            // ANTS-5777 — § 2.3a's duplicate-version rule once more, over the
            // store's sections. The index above is the live file's, and a
            // section rotate_minor moved to an archive file is not in it.
            if (!titleVersion.isEmpty()) {
                QString listErr;
                const auto rows = store.listSections(projectId, &listErr);
                if (!rows)
                    return rlErr(QStringLiteral("store_failed"), listErr);
                for (const auto &s : *rows)
                    if (RoadmapIndex::versionOfTitle(s.title) == titleVersion)
                        return rlErr(QStringLiteral("bad_title"),
                            QStringLiteral("roadmap_log: section \"%1\" in %2 already "
                                           "carries version %3")
                                .arg(s.slug,
                                     s.sourcePath.value_or(QFileInfo(roadmapPath).fileName()),
                                     titleVersion));
            }

            const auto mutate = [&](QString *err) -> bool {
                const QString anchor =
                    beforeSection.isEmpty() ? afterSection : beforeSection;
                const auto anchorId = store.findSection(projectId, anchor, err);
                if (!anchorId) {
                    if (err && err->isEmpty())
                        *err = QStringLiteral("section \"%1\" is not in the store")
                                   .arg(anchor);
                    return false;
                }
                const auto anchorRow = store.readSection(*anchorId, err);
                if (!anchorRow)
                    return false;
                // ANTS-4848 — step past the anchor's trailing DEEPER sections
                // instead of splicing in front of them. `position + 1` alone
                // re-parents them: the render infers nesting from the
                // (level, position) sequence, so a level-2 row dropped ahead of
                // a run of level-3 rows adopts the lot. The follow-up
                // append_batch then refuses section_has_subsections — correctly,
                // and with remedies that do not apply, because a child slug is
                // the wrong section and creating again just makes a second
                // empty one.
                //
                // parent_id is NOT the mechanism and setting it would fix
                // nothing: create_section passes nullopt, and the render reads
                // (position, slug) order, checking parent_id only for
                // consistency.
                const auto ordered = store.listSectionsOrdered(projectId, err);
                if (!ordered)
                    return false;
                // ANTS-6951 — the anchor's own file only: a section stored in
                // another file is skipped, as rcPastDeeper skips it, since it
                // neither nests here nor ends the run.
                QVector<int> levelsAfter, positionsAfter;
                for (const auto &s : *ordered) {
                    if (s.position <= anchorRow->position
                        || s.sourcePath != anchorRow->sourcePath)
                        continue;
                    levelsAfter.append(s.level);
                    positionsAfter.append(s.position);
                }
                const int skip =
                    RemoteControl::createSectionSkipCount(levelsAfter, level);
                // ANTS-5563 — before the anchor: take its position; the renumber
                // below moves it and everything after down by one.
                const int newPos = !beforeSection.isEmpty() ? anchorRow->position
                                 : skip > 0 ? positionsAfter.at(skip - 1) + 1
                                            : anchorRow->position + 1;

                // The renumber. `section` is deliberately NOT
                // UNIQUE (project_id, position) — the DDL comment says so
                // outright — so this has no transient-collision problem. It is
                // still required rather than optional: sectionOrderLess()'s key
                // is (position, slug), so two sections left sharing a position
                // would order by slug and not by where the caller put them.
                const auto all = store.listSections(projectId, err);
                if (!all)
                    return false;
                // listSections() and not listSectionsOrdered(): a renumber keys
                // each row by its own id and reads no order, so it would pay for
                // a sort it never looks at (ANTS-3818).
                for (const auto &s : *all) {
                    if (s.position < newPos)
                        continue;
                    if (!store.updateSection(s.sectionId, s.title, s.level,
                                             s.position + 1, s.parentId, err))
                        return false;
                }

                const auto created = store.addSection(projectId, newSlug, title,
                                                      level, newPos,
                                                      std::nullopt, err);
                if (!created)
                    return false;
                return introWrapped.isEmpty()
                       || store.setSectionIntro(
                              *created, introWrapped.join(QChar('\n')), err);
            };

            RoadmapRender::Outcome outcome;
            QString writeErr;
            const auto r = RoadmapWrite::commitAndRender(
                store, projectId, rcProjectRootFor(callerCanonical), roadmapPath, dryRun, mutate,
                &outcome, &writeErr);
            QJsonObject env;
            if (rcRoadmapWriteRefused(env, r, writeErr, outcome))
                return QJsonDocument(env);

            env[QStringLiteral("ok")]   = true;
            env[QStringLiteral("op")]   = QStringLiteral("create_section");
            env[QStringLiteral("slug")] = newSlug;
            if (placedByVersion) {                // ANTS-5315 § 2.3a
                if (beforeSection.isEmpty())
                    env[QStringLiteral("after_section")]  = afterSection;
                else
                    env[QStringLiteral("before_section")] = beforeSection;
                env[QStringLiteral("placed_by_version")] = true;
            }
            env[QStringLiteral("file")] = QFileInfo(roadmapPath).fileName();
            // No `line`: a store has no lines — ANTS-3793 INV-2's one declared
            // field difference — and the render, not this op, decides placement.
            // The render's own result is what a caller can act on, and under
            // dry_run it is the non-empty preview INV-7 requires.
            rcRoadmapWriteFields(env, outcome, dryRun);   // ANTS-4463
            return QJsonDocument(env);
        }
    }

    // 6. Splice at the anchor's end (0-indexed, exclusive).
    //
    // ANTS-4848 — `sec->lineEnd` alone is the anchor's OWN end, computed as the
    // next heading at the anchor's level or shallower. When the new section is
    // SHALLOWER than the anchor, that lands it in front of the anchor's
    // trailing siblings and silently re-parents them. The rule is keyed on the
    // new section's level, which is the only one that can express "a peer of
    // the anchor's parent".
    //
    // A no-op whenever nothing deeper follows, which is every ordinary call.
    QStringList lines = markdown.split(QChar('\n'));
    const int secIdx = int(sec - index.constData());
    QVector<int> levelsAfter;
    for (int j = secIdx + 1; j < index.size(); ++j)
        levelsAfter.append(index.at(j).level);
    const int skip = RemoteControl::createSectionSkipCount(levelsAfter, level);
    const int insertAt = !beforeSection.isEmpty() ? sec->lineStart   // ANTS-5563
                       : skip > 0 ? index.at(secIdx + skip).lineEnd : sec->lineEnd;
    for (int i = toInsert.size() - 1; i >= 0; --i)
        lines.insert(insertAt, toInsert.at(i));
    const QString updated = lines.join(QChar('\n'));

    // 7. The envelope, built once for the dry run and the write.
    qint64 bytesInserted = 0;
    for (const QString &ln : toInsert)
        bytesInserted += ln.toUtf8().size() + 1;   // + '\n'
    QJsonObject out;
    out["ok"]   = true;
    out["op"]   = QStringLiteral("create_section");   // ANTS-6640 — as the store reply
    out["slug"] = newSlug;
    out["file"] = QFileInfo(roadmapPath).fileName();
    out["line"] = insertAt + 1;                   // 1-based heading line
    if (placedByVersion) {                        // ANTS-5315 § 2.3a
        if (beforeSection.isEmpty()) out["after_section"]  = afterSection;
        else                         out["before_section"] = beforeSection;
        out["placed_by_version"] = true;
    }

    // ANTS-2136 — dry_run preview: the heading + intro block are rendered
    // and the insertion point resolved; return the would-be slug, 1-based
    // heading line and inserted-byte count WITHOUT writing ROADMAP.md.
    if (req.value(QStringLiteral("dry_run")).toBool()) {
        out["dry_run"] = true;
        out["bytes"]   = bytesInserted;
        return QJsonDocument(out);
    }

    // 8. Atomic write.
    if (const QString err = rlAtomicWrite(roadmapPath, updated); !err.isEmpty())
        return rlErr(QStringLiteral("roadmap_write_failed"), err);
    out["bytes_written"] = bytesInserted;
    return QJsonDocument(out);
}

namespace {

// The section_not_found refusal, with ranked slug candidates.
QJsonDocument rcSectionNotFound(RoadmapStore &store, qint64 projectId,
                                const QString &slug) {
    QJsonObject env = rlErr(QStringLiteral("section_not_found"),
        QStringLiteral("roadmap_log: section \"%1\" is not in the store")
            .arg(slug)).object();
    if (const auto sections = store.listSectionsOrdered(projectId)) {
        QStringList slugs;
        for (const RoadmapStore::SectionRow &sr : *sections)
            if (!sr.slug.isEmpty()) slugs << sr.slug;
        env[QStringLiteral("candidates")] = QJsonArray::fromStringList(
            ReadRegion::rankSectionCandidates(slug, slugs));
        env[QStringLiteral("sections_total")] = int(slugs.size());
    }
    return QJsonDocument(env);
}

}  // namespace

// ANTS-1691 — test seam for the bundle_row path (m_main-independent).
QJsonDocument RemoteControl::cmdRoadmapLogBundleRowForTest(
        const QJsonObject &req) {
    return cmdRoadmapLogBundleRow(req);
}

// ANTS-1691 — roadmap_log op:"bundle_row". Append a row to a Markdown
// table held under a named section (the "## 📊 Bundle progress" table
// some cross-session reporters maintain). Pipe/newline-escapes every
// cell so a `|` inside a multi-KB cell can't corrupt the column count —
// the corruption risk that made the hand-`Edit` fallback unsafe. Finds
// the table inside the section, or creates one from `header`. No counter
// touch; single read + single atomic QSaveFile commit. See
// tests/features/roadmap_log_bundle_row/spec.md.
QJsonDocument RemoteControl::cmdRoadmapLogBundleRow(const QJsonObject &req) {
    // Escape one cell for safe placement inside a GFM table: a literal
    // `|` would otherwise open a new column, and a raw newline is illegal
    // in a table cell. Escape as the store render does (ANTS-6640); fold
    // newlines to <br>.
    auto escapeCell = [](const QString &raw) {
        QString s = RoadmapParse::escapeTableCell(raw);
        s.replace(QStringLiteral("\r\n"), QStringLiteral("<br>"));
        s.replace(QChar('\n'), QStringLiteral("<br>"));
        s.replace(QChar('\r'), QStringLiteral("<br>"));
        return s.trimmed();
    };
    // Render an escaped cell list as a GFM row: `| a | b | c |`.
    auto renderRow = [&escapeCell](const QStringList &cells) {
        QString row = QStringLiteral("|");
        for (const QString &c : cells)
            row += QChar(' ') + escapeCell(c) + QStringLiteral(" |");
        return row;
    };

    // 1. Required fields.
    const QString callerRaw =
        req.value(QStringLiteral("caller_cwd")).toString();
    const QString section =
        req.value(QStringLiteral("section")).toString();
    if (callerRaw.isEmpty())
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: caller_cwd is required"));
    if (section.isEmpty())
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: bundle_row section is required"));
    if (!req.value(QStringLiteral("cells")).isArray())
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: bundle_row cells (array) is "
                           "required"));
    QStringList cells;
    for (const auto rangeItems = req.value(QStringLiteral("cells")).toArray();
         const auto &v : rangeItems)
        cells << v.toString();
    if (cells.isEmpty())
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: bundle_row cells must be a "
                           "non-empty array"));

    QStringList header;
    if (req.value(QStringLiteral("header")).isArray())
        for (const auto rangeItems = req.value(QStringLiteral("header")).toArray();
             const auto &v : rangeItems)
            header << v.toString();

    const QString position =
        req.value(QStringLiteral("position")).toString(
            QStringLiteral("end"));
    const int sortCol =
        req.value(QStringLiteral("sort_col")).toInt(0);

    // 2-3. caller_cwd → ROADMAP.md → its text (parity with create_section).
    const RlRoadmapFile located = rlLocateRoadmap(callerRaw);
    if (!located.ok())
        return rlErr(located.code, located.error);
    const QString &callerCanonical = located.callerCanonical;
    const QString &roadmapPath = located.roadmapPath;
    const QString &markdown = located.markdown;

    // 4. Locate section (parity with create_section's bad_case echo).
    const auto index = RoadmapIndex::buildIndex(markdown);
    const RoadmapIndex::Section *sec =
        RoadmapIndex::findBySlug(index, section);
    if (!sec)
        return QJsonDocument(rcdetail::rlSectionSlugRefusal(
            index, QStringLiteral("section"), section));

    // ANTS-3809 § 2.2 — the store path, branching ABOVE the markdown table
    // scan rather than below it: everything that scan derives — the column
    // count, the data-row span, the insertion line — is markdown geometry the
    // store answers differently. ANTS-3756 INV-24 makes element.payload
    // canonical JSON when kind='table', so the new row is an array insert into
    // "rows", not a rendered markdown line.
    //
    // ANTS-3832 gave RoadmapRender::render() the table renderer this path
    // needs; before it, a rendered file got the payload's raw JSON where the
    // rows belonged.
    {
        // ANTS-3863 — from memory: `markdown` is already read and spliced below.
        QJsonDocument refusal;
        const auto target = writeTargetOrRefusal(callerCanonical, markdown, &refusal);
        if (!refusal.isNull())
            return refusal;
        if (target) {
            QString seamErr;
            RoadmapStore &store = *target->store;
            const qint64 projectId = target->projectId;
            const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();

            const auto sectionId = store.findSection(projectId, section, &seamErr);
            if (!sectionId && !seamErr.isEmpty())
                return rlErr(QStringLiteral("store_failed"), seamErr);
            if (!sectionId) return rcSectionNotFound(store, projectId, section);
            const auto elements = store.listElements(*sectionId, &seamErr);
            if (!elements)
                return rlErr(QStringLiteral("store_failed"), seamErr);

            // The FIRST kind='table' element BY POSITION. Nothing in the schema
            // constrains a section to one table, and first-by-position is the
            // one choice that matches what the markdown path does — it splices
            // into the first table under the heading. Compared explicitly
            // rather than taken as listElements()' first hit, so the choice
            // does not silently depend on that reader's ordering.
            const RoadmapStore::ElementRow *tableRow = nullptr;
            for (const RoadmapStore::ElementRow &e : *elements) {
                if (e.kind == QLatin1String("table") &&
                    (!tableRow || e.position < tableRow->position))
                    tableRow = &e;
            }

            // A newline is folded HERE and not in the render, unlike the pipe
            // (ANTS-3832). The render's escaping has to be invertible or
            // ANTS-3758 INV-1's round-trip fails, and `<br>` is not: a
            // re-migration reads it as the literal text. So the store never
            // holds a newline in a cell, while it does hold the author's `|`
            // and lets the render spell it `\|`.
            const auto foldCells = [](const QStringList &in) {
                QStringList out;
                out.reserve(in.size());
                for (const QString &raw : in) {
                    QString s = raw;
                    s.replace(QStringLiteral("\r\n"), QStringLiteral("<br>"));
                    s.replace(QChar('\n'), QStringLiteral("<br>"));
                    s.replace(QChar('\r'), QStringLiteral("<br>"));
                    out.append(s.trimmed());
                }
                return out;
            };
            const QStringList storeCells = foldCells(cells);

            QJsonArray headerArr, rowsArr;
            bool createdTable = false;
            if (tableRow) {
                const QJsonObject payload =
                    QJsonDocument::fromJson(
                        tableRow->payload.value_or(QString()).toUtf8()).object();
                headerArr = payload.value(QStringLiteral("header")).toArray();
                rowsArr   = payload.value(QStringLiteral("rows")).toArray();
            } else {
                if (header.isEmpty())
                    return rlErr(QStringLiteral("no_table"),
                        QStringLiteral("roadmap_log: section \"%1\" has no "
                                       "Markdown table — pass `header` (column "
                                       "names) to create one").arg(section));
                headerArr    = QJsonArray::fromStringList(foldCells(header));
                createdTable = true;
            }

            // The shipped column_mismatch refusal, unchanged in meaning: the
            // same check over a parsed shape rather than over a header row's
            // pipe count.
            const int columns = headerArr.size();
            if (cells.size() != columns)
                return rlErr(QStringLiteral("column_mismatch"),
                    QStringLiteral("roadmap_log: cells (%1) must match the "
                                   "table's column count (%2)")
                        .arg(cells.size()).arg(columns));
            if (!createdTable && !header.isEmpty() && header.size() != columns)
                return rlErr(QStringLiteral("column_mismatch"),
                    QStringLiteral("roadmap_log: header (%1) must match the "
                                   "existing table's column count (%2)")
                        .arg(header.size()).arg(columns));

            // `position` and `sort_col` decide where the row lands WITHIN
            // "rows" — an array insert. Neither touches element.position, which
            // is where the TABLE sits in the section.
            int rowIndex = rowsArr.size() + 1;   // 1-based; default is the end
            if (position == QStringLiteral("sorted") && sortCol >= 0 &&
                sortCol < columns) {
                const QCollator coll = rlRowSortCollator();
                const QString key = storeCells.value(sortCol);
                for (int i = 0; i < rowsArr.size(); ++i) {
                    const QString existing =
                        rowsArr.at(i).toArray().at(sortCol).toString();
                    if (coll.compare(key, existing) < 0) {
                        rowIndex = i + 1;
                        break;
                    }
                }
            }

            // Pipes are NOT escaped — that is a GFM spelling and the payload is
            // JSON, so the render owns it. Newlines are already folded above,
            // for the invertibility reason stated there.
            rowsArr.insert(rowIndex - 1, QJsonArray::fromStringList(storeCells));
            QJsonObject payload;
            payload.insert(QStringLiteral("header"), headerArr);
            payload.insert(QStringLiteral("rows"), rowsArr);
            const QString payloadText = QString::fromUtf8(
                QJsonDocument(payload).toJson(QJsonDocument::Compact));

            const int tablePos = tableRow ? tableRow->position
                                           : rlNextElementPosition(*elements);
            const auto mutate = [&](QString *err) -> bool {
                if (tableRow)
                    return store.setElementPayload(*sectionId, tablePos,
                                                   payloadText, err);
                // The create case. Pinned at max(position) + 1 — or 0 for an
                // empty section — because element carries
                // UNIQUE (section_id, position) and item rows occupy positions
                // too, so "at the end" left unpinned is a constraint violation
                // rather than a mis-placement.
                return store.addElement(*sectionId, tablePos,
                                        QStringLiteral("table"), payloadText, err);
            };

            RoadmapRender::Outcome outcome;
            QString writeErr;
            const auto r = RoadmapWrite::commitAndRender(
                store, projectId, rcProjectRootFor(callerCanonical), roadmapPath, dryRun, mutate,
                &outcome, &writeErr);
            QJsonObject env;
            if (rcRoadmapWriteRefused(env, r, writeErr, outcome))
                return QJsonDocument(env);

            env[QStringLiteral("ok")]            = true;
            env[QStringLiteral("op")]            = QStringLiteral("bundle_row");
            env[QStringLiteral("file")]          = QFileInfo(roadmapPath).fileName();
            env[QStringLiteral("section")]       = section;
            env[QStringLiteral("row_index")]     = rowIndex;
            env[QStringLiteral("columns")]       = columns;
            env[QStringLiteral("created_table")] = createdTable;
            rcRoadmapWriteFields(env, outcome, dryRun);   // ANTS-4463
            return QJsonDocument(env);
        }
    }

    // 5. Within the section's line range, find an existing GFM table:
    //    a header row (starts with `|`) immediately followed by a
    //    separator row (`|---|---|`). Track the data-row span.
    QStringList lines = markdown.split(QChar('\n'));
    static const QRegularExpression kTableSep(
        QStringLiteral("^\\s*\\|?\\s*:?-{1,}:?\\s*(\\|\\s*:?-{1,}:?\\s*)*"
                       "\\|?\\s*$"));
    auto isTableRow = [](const QString &ln) {
        return ln.trimmed().startsWith(QChar('|'));
    };

    int headerLine = -1;   // 0-indexed header row
    int lastDataLine = -1; // 0-indexed last data row
    int columns = 0;

    for (int i = sec->lineStart + 1;
         i < sec->lineEnd && i < lines.size(); ++i) {
        if (headerLine < 0) {
            // Looking for a header line followed by a separator line.
            if (isTableRow(lines.at(i)) && i + 1 < lines.size() &&
                kTableSep.match(lines.at(i + 1)).hasMatch()) {
                headerLine   = i;
                columns      = int(RoadmapParse::tableRowCells(lines.at(i)).size());
                lastDataLine = i + 1;   // separator; data rows follow
            }
            continue;
        }
        // In-table: extend the data span while rows keep matching.
        if (isTableRow(lines.at(i))) lastDataLine = i;
        else break;   // first non-table line ends the table
    }

    bool createdTable = false;
    int rowIndex = 0;   // 1-based position among DATA rows after insert

    if (headerLine < 0) {
        // 6a. No table — create one from `header`, else refuse.
        if (header.isEmpty())
            return rlErr(QStringLiteral("no_table"),
                QStringLiteral("roadmap_log: section \"%1\" has no "
                               "Markdown table — pass `header` (column "
                               "names) to create one").arg(section));
        if (cells.size() != header.size())
            return rlErr(QStringLiteral("column_mismatch"),
                QStringLiteral("roadmap_log: cells (%1) must match header "
                               "columns (%2)").arg(cells.size())
                    .arg(header.size()));
        QStringList block;
        block << renderRow(header);
        QString sep = QStringLiteral("|");
        for (int c = 0; c < header.size(); ++c)
            sep += QStringLiteral(" --- |");
        block << sep;
        block << renderRow(cells);
        // Insert right after the heading + its blank line (or at the
        // heading line's end). Skip a single blank line that follows.
        int insertAt = sec->lineStart + 1;
        if (insertAt < lines.size() &&
            lines.at(insertAt).trimmed().isEmpty())
            ++insertAt;
        // Ensure a trailing blank line separates the new table.
        block << QString();
        for (int k = block.size() - 1; k >= 0; --k)
            lines.insert(insertAt, block.at(k));
        createdTable = true;
        rowIndex     = 1;
    } else {
        // 6b. Table exists — validate column count, then insert.
        if (cells.size() != columns)
            return rlErr(QStringLiteral("column_mismatch"),
                QStringLiteral("roadmap_log: cells (%1) must match the "
                               "table's column count (%2)")
                    .arg(cells.size()).arg(columns));
        if (!header.isEmpty() && header.size() != columns)
            return rlErr(QStringLiteral("column_mismatch"),
                QStringLiteral("roadmap_log: header (%1) must match the "
                               "existing table's column count (%2)")
                    .arg(header.size()).arg(columns));

        const QString newRow = renderRow(cells);
        const int firstDataLine = headerLine + 2;  // skip header+sep

        if (position == QStringLiteral("sorted") &&
            sortCol >= 0 && sortCol < columns) {
            // Numeric-aware ascending insert by the sort_col cell. The new
            // row and each existing one are read by the same cell reader,
            // so the compare sees cells as the store path does: unescaped.
            const QCollator coll = rlRowSortCollator();
            const QString key = RoadmapParse::tableRowCells(newRow).value(sortCol);
            int insertAt = lastDataLine + 1;   // default: end
            int seen = 0;
            for (int i = firstDataLine; i <= lastDataLine; ++i) {
                const QString existing =
                    RoadmapParse::tableRowCells(lines.at(i)).value(sortCol);
                if (coll.compare(key, existing) < 0) {
                    insertAt = i; break;
                }
                ++seen;
            }
            lines.insert(insertAt, newRow);
            rowIndex = seen + 1;
        } else {
            // Append after the last data row.
            lines.insert(lastDataLine + 1, newRow);
            rowIndex = (lastDataLine - firstDataLine + 1) + 1;
        }
    }

    const QString updated = lines.join(QChar('\n'));
    const QString rowText = renderRow(cells);

    // ANTS-3798 — dry_run preview, parity with create_section directly above.
    // Every guard has already run and every derived value is resolved: the
    // section located, the column count validated, the cells escaped, and the
    // insertion point chosen (including the numeric-aware `sorted` placement,
    // which is the one thing here a caller cannot predict). So the preview
    // reports the SAME row_index / columns / created_table the real write
    // would, plus the rendered `row` — and `bytes` in place of bytes_written,
    // the house convention for "this is what it would have cost".
    //
    // This op was the last roadmap_log write with no preview: ANTS-2077 added
    // one to append/append_batch and ANTS-2136 swept flip, flip_batch,
    // annotate, create_section and amend_body, but bundle_row was missed. It
    // is a poor one to miss, because a mismatched column count is refused
    // while a wrongly-sorted or wrongly-escaped cell is not — a mangled table
    // is exactly the outcome you would want to see before it lands.
    //
    // The envelope is built once for both.
    QJsonObject out;
    out["ok"]            = true;
    out["op"]            = QStringLiteral("bundle_row");   // ANTS-6640
    out["file"]          = QFileInfo(roadmapPath).fileName();
    out["section"]       = section;
    out["row_index"]     = rowIndex;
    out["columns"]       = createdTable ? header.size() : columns;
    out["created_table"] = createdTable;
    const int rowBytes   = static_cast<int>(rowText.toUtf8().size() + 1);
    if (req.value(QStringLiteral("dry_run")).toBool()) {
        out["dry_run"] = true;
        out["row"]     = rowText;
        out["bytes"]   = rowBytes;
        return QJsonDocument(out);
    }

    // 7. Atomic write.
    if (const QString err = rlAtomicWrite(roadmapPath, updated); !err.isEmpty())
        return rlErr(QStringLiteral("roadmap_write_failed"), err);
    out["bytes_written"] = rowBytes;
    return QJsonDocument(out);
}

namespace rcdetail {

// ANTS-6176 — what cmdRoadmapLogAppendBatch's shared checks hand to its write:
// the accepted bullets with their ids, and everything either write reads.
// `store` is set on a project the roadmap store serves and null on one edited
// as a file.
struct AppendBatchPlan {
    struct Accepted {
        int bulletIndex = 0;
        QString idStr;
        QString emoji;
        QJsonObject bulletReq;
        // ANTS-3809 — the store path's body + trailer columns, filled during
        // validation because a body_shadowed refusal is per bullet (§ 2.5) and
        // must land before ids are assigned, or the accepted bullets' ids would
        // not be contiguous (§ 2.3). Untouched on the markdown path.
        RoadmapStore::ItemWrite w;
        QJsonArray sourceWarnings;   // rlCorrectBulletSource()'s
    };
    struct SecSlot { qint64 id = 0; int next = 0; };

    QJsonObject  req;
    QJsonArray   bullets;
    QString      section;
    bool         dryRun = false;
    bool         useStablePrefix = false;
    RoadmapStore *store = nullptr;
    qint64       projectId = 0;
    QString      callerCanonical;
    QString      roadmapPath;
    QString      counterPath;
    QJsonObject  storeRebuilt;
    QString      markdown;        // the file write splices into this text
    int          insertAt = 0;    // the section's last line, for that splice
    RcHeadlineIndex preflightIndex;   // the bullets read before the write (ANTS-7352)
    QString      counterPfx;
    bool         counterPfxGuessed = false;
    qint64       counter = 0;
    qint64       occupiedHighWater = 0;
    bool         counterReconciled = false;
    qint64       nextId = 0;      // one past the last id allocated
    bool         hintUsed = false;
    bool         hasBefore = false;
    qint64       beforePk = 0;
    QHash<QString, SecSlot> secSlots;
    QVector<Accepted> accepted;
    QVector<Accepted> unresolvedAccepted;   // before {{id:N}} was resolved
    QJsonArray   skipped;
    QStringList  scrubbedRollup;
    int          scrubbedUnnamedRollup = 0;
    QStringList  scrubbedFragRollup;
    QStringList  evNotPathRollup;
};

}  // namespace rcdetail

namespace {

using Accepted = AppendBatchPlan::Accepted;
using SecSlot  = AppendBatchPlan::SecSlot;

// ANTS-4580 — `{{id:N}}` in a bullet's headline, body or layman is the id
// bullet N of this call was given (N counts the `bullets` array from 0).
// Bullets filed together often cite each other, and their ids do not exist
// until now, so callers predicted them and got them wrong. Resolved before
// anything is written; a token naming a bullet that was skipped or does not
// exist refuses the whole call, because the file would otherwise publish
// the literal token.
// ANTS-6781 — a function of the ids, so the store write's transaction can
// run it again on the unresolved text when another append moves them.
QString rlResolveCitations(const QJsonArray &bullets,
                           QVector<AppendBatchPlan::Accepted> &acc) {
    static const QRegularExpression kIdToken(QStringLiteral("\\{\\{id:(\\d+)\\}\\}"));
    QHash<int, QString> idOfBullet;
    for (const AppendBatchPlan::Accepted &a : std::as_const(acc))
        idOfBullet.insert(a.bulletIndex, a.idStr);
    QString unresolved;
    const auto resolve = [&](QString text, int citing) {
        if (!text.contains(QStringLiteral("{{id:")))
            return text;
        QString out;
        qsizetype from = 0;
        for (auto it = kIdToken.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            out += text.mid(from, m.capturedStart() - from);
            // An index too long for an int fails the parse; it must not
            // read as 0 and take bullet 0's id.
            bool nOk = false;
            const int n = m.captured(1).toInt(&nOk);
            if (nOk && idOfBullet.contains(n)) {
                out += idOfBullet.value(n);
            } else {
                out += m.captured(0);
                if (unresolved.isEmpty())
                    unresolved = QStringLiteral(
                        "bullet %1 cites {{id:%2}}, and bullet %2 %3")
                        .arg(citing).arg(m.captured(1))
                        .arg(nOk && n < bullets.size()
                                 ? QStringLiteral("was skipped (see skipped[])")
                                 : QStringLiteral("does not exist"));
            }
            from = m.capturedEnd();
        }
        return out + text.mid(from);
    };
    for (AppendBatchPlan::Accepted &a : acc) {
        for (const char *key : {"headline", "body", "layman"}) {
            const QString k = QString::fromLatin1(key);
            if (a.bulletReq.contains(k))
                a.bulletReq[k] = resolve(a.bulletReq.value(k).toString(), a.bulletIndex);
        }
        a.w.body   = resolve(a.w.body, a.bulletIndex);
        a.w.layman = resolve(a.w.layman, a.bulletIndex);
    }
    return unresolved;
}

// ANTS-6176 — the advisories and the compact echo that end both writes'
// replies. One function, so a fix reaches both: ANTS-4989's review-kind
// warning was on the file write alone until this was shared.
void rlAppendBatchAdvisories(QJsonObject &out, const AppendBatchPlan &p) {
    // ANTS-2043 — non-blocking near-duplicate advisory, per accepted bullet,
    // checked against the bullets parsed BEFORE the write, so a just-appended
    // bullet cannot match itself. Absent when the whole batch is clean.
    QJsonArray possibleDuplicates;
    for (const Accepted &a : p.accepted) {
        const QJsonArray cands = rcComputePossibleDuplicates(
            p.preflightIndex,
            a.bulletReq.value(QStringLiteral("headline")).toString());
        if (cands.isEmpty()) continue;
        QJsonObject o;
        o["bullet_index"] = a.bulletIndex;
        o["id"]           = a.idStr;
        o["candidates"]   = cands;
        possibleDuplicates.append(o);
    }
    if (!possibleDuplicates.isEmpty())
        out[QStringLiteral("possible_duplicates")] = possibleDuplicates;
    // ANTS-4572 / ANTS-5095 — fire when the scrub removed ANYTHING, not only a
    // named parameter pair. A batch is where a silent partial scrub hides
    // best: one bullet of many, and nobody re-reads the rendered file.
    rlAddScrubWarning(out, p.scrubbedRollup, p.scrubbedUnnamedRollup,
                      p.scrubbedFragRollup, /*batch=*/true);
    // ANTS-4527 — rolled up across the batch, as the scrub warning is.
    if (const QJsonObject ev = rlEvidenceAdvisory(p.evNotPathRollup); !ev.isEmpty())
        rlAddWarning(out, ev);
    if (p.counterPfxGuessed && !p.useStablePrefix)             // ANTS-5353
        rlAddWarning(out, rlGuessedPrefixAdvisory(p.counterPfx));
    // ANTS-8038 — one source warning per distinct `source`, naming the ids.
    {
        QVector<QPair<QString, QJsonObject>> bySource;
        for (const Accepted &a : p.accepted)
            for (const auto &w : a.sourceWarnings)
                bySource.append({a.idStr, w.toObject()});
        rlAddWarningsById(out, bySource);
    }
    // ANTS-4989 — the retired-kind advisory, rolled up the same way. One
    // warning for the batch, naming the ids rather than repeating itself per
    // bullet: a batch filing a review's findings is exactly where every bullet
    // shares the pairing, and N identical advisories would bury the reply.
    {
        QJsonArray advisoryIds;
        QJsonObject first;
        // ANTS-5095 — named by the ids the batch ALLOCATED. It read id_hint
        // with toString(), which is empty for the number a caller sends, so
        // the warning listed headlines instead of ids.
        for (const Accepted &a : p.accepted) {
            const QJsonObject rk = rlReviewKindAdvisory(
                a.bulletReq.value(QStringLiteral("kind")).toString());
            if (rk.isEmpty()) continue;
            if (first.isEmpty()) first = rk;
            advisoryIds.append(a.idStr.isEmpty()
                ? a.bulletReq.value(QStringLiteral("headline")).toString()
                : a.idStr);
        }
        if (!first.isEmpty()) {
            first[QStringLiteral("bullets")] = advisoryIds;
            rlAddWarning(out, first);
        }
    }
    // ANTS-2080 — confirm-after compact echo of every applied bullet.
    if (rcReturnHeadlineOnly(p.req)) {
        QJsonArray postBullets;
        for (const Accepted &a : p.accepted)
            postBullets.append(rcCompactBullet(
                a.idStr,
                a.bulletReq.value(QStringLiteral("status")).toString(),
                a.bulletReq.value(QStringLiteral("headline")).toString()));
        out[QStringLiteral("post_bullets")] = postBullets;
    }
}

// ANTS-3809 § 2.2 — the store path's write: N putItem()s in ONE
// transaction, then one raiseIdHighWater() for the last id (§ 2.3). Each
// item's body and trailer columns were filled during validation; only its
// identity, its filing and its position are decided here.
QJsonDocument rlAppendBatchToStore(AppendBatchPlan &p) {
    RoadmapStore &store = *p.store;
    const qint64 projectId = p.projectId;
    // ANTS-6828 — how many accepted bullets land before `before_id`.
    const auto beforeCount = int(std::count_if(p.accepted.begin(), p.accepted.end(),
        [&](const Accepted &a) {
            const QString bs = a.bulletReq.value(QStringLiteral("section")).toString();
            return bs.isEmpty() || bs == p.section;
        }));
    if (p.hasBefore && beforeCount == 0)
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: no bullet lands in section \"%1\", "
                           "where `before_id` is filed; nothing was written")
                .arg(p.section));

    // ANTS-6781 — `nextPos` holds each section's next position, read inside
    // the transaction.
    const auto buildWrites = [&](QHash<QString, SecSlot> nextPos) {
        QVector<RoadmapStore::ItemWrite> writes;
        writes.reserve(p.accepted.size());
        for (const Accepted &a : std::as_const(p.accepted)) {
            RoadmapStore::ItemWrite w = a.w;
            w.projectId = projectId;
            w.id        = a.idStr;
            // roadmap-data-model.md § 7.1 — `synthesised` covers every id the
            // store allocates after cutover, and a caller's `stable_id` is the
            // same kind of thing: `parsed` would claim it matched the grammar in
            // source text, `quarantined` would file a first-class project id
            // with the junk.
            w.idOrigin  = QStringLiteral("synthesised");
            w.status    = a.bulletReq.value(QStringLiteral("status")).toString();
            w.headline  = rcSanitizeBulletField(
                a.bulletReq.value(QStringLiteral("headline")).toString(),
                rlFieldCap(QStringLiteral("headline")));
            // ANTS-5344 — the bullet's own section, or the call-level one.
            const QString bs = a.bulletReq.value(QStringLiteral("section")).toString();
            SecSlot &slot = nextPos[bs.isEmpty() ? p.section : bs];
            w.sectionId = slot.id;
            w.position  = slot.next++;
            // ANTS-3838 — same branch as the single-append path: an allocated
            // id is `store-generated` (roadmap-data-model.md § 7.7 over
            // § 4.1's `write (store-populated)` marking), a caller's
            // `stable_id` is `asserted`. `idOrigin` stays `synthesised` for
            // both — it records how the id was formed, not who supplied it.
            QJsonObject provenance = w.provenance;
            provenance.insert(QStringLiteral("id"),
                              p.useStablePrefix
                                  ? QStringLiteral("asserted")
                                  : QStringLiteral("store-generated"));
            provenance.insert(QStringLiteral("status"), QStringLiteral("asserted"));
            provenance.insert(QStringLiteral("headline"), QStringLiteral("asserted"));
            // ANTS-4501 § 2.2 — same insert stamps as the single-append path.
            w.created      = rlStampToday();
            w.lastModified = w.created;
            if (w.status == QLatin1String("shipped"))
                w.shipped = w.created;
            provenance.insert(QStringLiteral("created"),
                              QStringLiteral("store-generated"));
            provenance.insert(QStringLiteral("last_modified"),
                              QStringLiteral("store-generated"));
            if (!w.shipped.isEmpty())
                provenance.insert(QStringLiteral("shipped"),
                                  QStringLiteral("store-generated"));
            w.provenance = provenance;
            writes.append(w);
        }
        return writes;
    };

    // ANTS-6781 — a refusal found inside the transaction, for the
    // envelope; mutate() can return only a bool.
    QString lateCode;
    QString duplicateOf;
    const bool force = p.req.value(QStringLiteral("force")).toBool();
    const auto mutate = [&](QString *err) -> bool {
        // ANTS-6781 — another session's append can land between the shared
        // checks' reads and this transaction (BEGIN IMMEDIATE), as ANTS-6466 found
        // for op:"append". So the ids, the duplicate check and each
        // section's end position are re-read here, where no other writer
        // can move them. Moved ids re-resolve the {{id:N}} citations.
        if (!p.useStablePrefix) {
            const auto floor = rlStoreIdHighWater(store, projectId, p.counterPfx, err);
            if (!floor)
                return false;
            const qint64 highWater = *floor;
            const qint64 firstId = p.nextId - p.accepted.size();
            if (firstId <= highWater) {
                if (p.hintUsed) {
                    lateCode = QStringLiteral("id_taken");
                    *err = QStringLiteral(
                        "roadmap_log: id_hint %1 was taken by another "
                        "write; the highest %2 id is now %3")
                        .arg(firstId).arg(p.counterPfx).arg(highWater);
                    return false;
                }
                const int width = store.counterIdWidth(projectId, p.counterPfx);
                p.accepted = p.unresolvedAccepted;
                p.nextId = highWater + 1;
                for (Accepted &a : p.accepted)
                    a.idStr = RoadmapStore::formatCounterId(p.counterPfx, p.nextId++, width);
                rlResolveCitations(p.bullets, p.accepted);   // resolved once already: cannot fail
            }
        }
        if (const auto now = force ? std::nullopt
                                   : rlStoreHeadlineRecords(store, projectId)) {
            const RcHeadlineIndex nowIndex = rcHeadlineIndex(*now);   // ANTS-7352
            for (const Accepted &a : std::as_const(p.accepted)) {
                const QString dupId = rcExactDuplicateId(
                    nowIndex, a.bulletReq.value(QStringLiteral("headline")).toString());
                if (!dupId.isEmpty()) {
                    lateCode    = QStringLiteral("duplicate_item");
                    duplicateOf = dupId;
                    *err = QStringLiteral(
                        "roadmap_log: bullet %1's headline exactly matches %2; "
                        "nothing was written. Pass force:true to file it "
                        "anyway").arg(a.bulletIndex).arg(dupId);
                    return false;
                }
            }
        }
        QHash<QString, SecSlot> nextPos = p.secSlots;
        for (SecSlot &s : nextPos) {
            const auto now = store.listElements(s.id, err);
            if (!now)
                return false;
            int endPos = -1;
            for (const RoadmapStore::ElementRow &e : *now)
                endPos = std::max(endPos, e.position);
            s.next = endPos + 1;
        }
        if (p.hasBefore) {
            SecSlot &slot = nextPos[p.section];
            slot.next = rlOpenGapBefore(store, slot.id, p.beforePk, beforeCount, err);
            if (slot.next < 0)
                return false;
        }
        for (const RoadmapStore::ItemWrite &w : buildWrites(nextPos))
            if (!store.putItem(w, err))
                return false;
        if (p.useStablePrefix)
            return true;
        // One raise for the last allocated id — the ids are contiguous, so
        // the highest is the only one the high-water has to record.
        return store.raiseIdHighWater(projectId, p.counterPfx, p.nextId - 1, err);
    };

    RoadmapRender::Outcome outcome;
    QString writeErr;
    const auto r = RoadmapWrite::commitAndRender(
        store, projectId, rcProjectRootFor(p.callerCanonical), p.roadmapPath, p.dryRun, mutate,
        &outcome, &writeErr);
    QJsonObject env;
    if (rcRoadmapWriteRefused(env, r, writeErr, outcome)) {
        // ANTS-6781 — applied after the mapper, as op:"append" does.
        if (!lateCode.isEmpty()) {
            env[QStringLiteral("code")]  = lateCode;
            env[QStringLiteral("error")] = writeErr;
        }
        if (!duplicateOf.isEmpty())
            env[QStringLiteral("duplicate_of")] = duplicateOf;
        return QJsonDocument(env);
    }

    QJsonArray ids;
    for (const Accepted &a : std::as_const(p.accepted)) ids.append(a.idStr);
    env[QStringLiteral("ok")]   = true;
    env[QStringLiteral("op")]   = QStringLiteral("append_batch");
    env[QStringLiteral("file")] = QFileInfo(p.roadmapPath).fileName();
    // ANTS-4634 — `would_be_ids` on a preview, for the reason ANTS-4508
    // gives; see the singular path's note. The rename reached the file
    // write and not this one, which is the write every migrated project
    // takes.
    env[p.dryRun ? QStringLiteral("would_be_ids")
                 : QStringLiteral("ids")] = ids;
    if (!p.storeRebuilt.isEmpty())   // ANTS-5638; ANTS-7123 names a preview's apart
        env[p.dryRun ? QStringLiteral("would_rebuild_store")
                     : QStringLiteral("store_rebuilt")] = p.storeRebuilt;
    // `would_apply_count` under dry_run, mirroring the markdown preview so a
    // caller's branch on it does not change with the backend. No `lines` /
    // `bytes`.
    env[QStringLiteral("applied_count")] = p.dryRun ? 0 : p.accepted.size();
    if (p.dryRun) {
        env[QStringLiteral("dry_run")]           = true;
        env[QStringLiteral("would_apply_count")] = p.accepted.size();
    }
    env[QStringLiteral("skipped")]        = p.skipped;
    env[QStringLiteral("skipped_count")]  = p.skipped.size();
    // ANTS-4635 — the reconciliation op:append has run since ANTS-4141
    // part 2 and this path never did, which is what let the cache drift by
    // a whole batch. `nextId - 1` is the last id allocated here; the ids
    // are contiguous, so the highest is the only one the cache records.
    if (!p.dryRun && !p.useStablePrefix)
        rcRoadmapReconcileCounterCache(env, p.counterPath, p.nextId - 1);
    rcRoadmapWriteFields(env, outcome, p.dryRun);   // ANTS-4463

    rlAppendBatchAdvisories(env, p);
    return QJsonDocument(env);
}

}  // namespace

// ANTS-1879 — roadmap_log op:"append_batch". Append N bullets to one
// section in a single read + single atomic commit. See
// docs/specs/ANTS-1879-roadmap-log-op-append-batch.md. An all-skipped batch returns ok:true, as that
// spec says. flip_batch, which the spec mirrored, has returned ok:false in
// that case since ANTS-4109; append_batch was not changed with it.
// Recurses once at most: the ANTS-6274 branch refills an empty section.
// NOLINTNEXTLINE(misc-no-recursion)
QJsonDocument RemoteControl::cmdRoadmapLogAppendBatch(const QJsonObject &req) {
    // 1. Top-level required fields.
    const QString callerRaw =
        req.value(QStringLiteral("caller_cwd")).toString();
    const QString section =
        req.value(QStringLiteral("section")).toString();
    if (callerRaw.isEmpty())
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: caller_cwd is required"));
    if (section.isEmpty()) {
        // ANTS-6274 — every bullet naming its own section makes the call-level
        // one redundant. The first bullet's stands in, and every path below,
        // pass-headings and file-backed included, judges the batch as usual.
        const QJsonArray named = req.value(QStringLiteral("bullets")).toArray();
        const bool allNamed = !named.isEmpty() &&
            std::all_of(named.begin(), named.end(), [](const QJsonValue &v) {
                return !v.toObject().value(QStringLiteral("section")).toString().isEmpty();
            });
        if (!allNamed)
            return rlErr(QStringLiteral("missing_field"),
                QStringLiteral("roadmap_log: section is required unless every "
                               "bullet names its own"));
        QJsonObject filled = req;
        filled[QStringLiteral("section")] =
            named.first().toObject().value(QStringLiteral("section"));
        return cmdRoadmapLogAppendBatch(filled);
    }
    if (!req.value(QStringLiteral("bullets")).isArray() ||
        req.value(QStringLiteral("bullets")).toArray().isEmpty())
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: op:\"append_batch\" needs a "
                           "non-empty `bullets` array"));
    const QJsonArray bullets =
        req.value(QStringLiteral("bullets")).toArray();
    // ANTS-5095 — bounded before the tool-call scrub, whose regex can
    // backtrack: the batch cap the other batch ops use, and set_body's body
    // ceiling. Refused whole, before anything is read or written.
    constexpr qsizetype kMaxBatchBodyBytes = 65536;
    if (bullets.size() > kRlBatchCap)
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: `bullets` holds at most %1 entries; got %2")
                .arg(kRlBatchCap).arg(bullets.size()));
    for (qsizetype i = 0; i < bullets.size(); ++i) {
        const qsizetype n = bullets.at(i).toObject()
                                .value(QStringLiteral("body")).toString().toUtf8().size();
        if (n > kMaxBatchBodyBytes)
            return rlErr(QStringLiteral("bad_args"),
                QStringLiteral("roadmap_log: bullets[%1].body is %2 bytes; the "
                               "limit is %3").arg(i).arg(n).arg(kMaxBatchBodyBytes));
    }
    // ANTS-6828 — file the bullets that land in `section` directly before this
    // item, which must be filed there; the others go to their sections' ends.
    const bool hasBefore = req.contains(QStringLiteral("before_id"));
    const QString beforeId = req.value(QStringLiteral("before_id")).toString().trimmed();
    if (hasBefore && beforeId.isEmpty())
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: `before_id` must name an item id"));

    // ANTS-2126 — pass-headings roadmaps route to the heading-format
    // batch writer here, BEFORE the counter read below (a pass roadmap
    // legitimately has no .roadmap-counter; INV-10). Mirrors the single
    // op:append early route. ANTS-6237 — the one read of the roadmap serves
    // this probe and every step below.
    const RlRoadmapFile located = rlLocateRoadmap(callerRaw);
    if (located.ok() && rlIsPassHeadings(located.markdown, located.callerCanonical)) {   // ANTS-3771
        const QString &cc = located.callerCanonical;
        const QString &rp = located.roadmapPath;
        const QString &md = located.markdown;
        if (hasBefore)
            return rlBeforeIdNeedsStore();
        // ANTS-5344 — the pass writer files the batch under one section; a
        // per-bullet one would be ignored silently.
        const QString callSection = req.value(QStringLiteral("section")).toString();
        for (const auto rangeItems = req.value(QStringLiteral("bullets")).toArray();
             const auto &v : rangeItems) {
            const QString bs = v.toObject().value(QStringLiteral("section")).toString();
            if (!bs.isEmpty() && bs != callSection)
                return rlErr(QStringLiteral("unsupported_format"),
                    QStringLiteral("roadmap_log: a per-bullet `section` is "
                                   "not supported on a pass-headings "
                                   "roadmap — make one call per section"));
        }
        // ANTS-5641 — a store-served pass project appends through the store;
        // the file writer would write behind it.
        QJsonDocument refusal;
        const auto target = writeTargetOrRefusal(cc, md, &refusal);
        if (!refusal.isNull())
            return refusal;
        if (target)
            return rlPassStoreAppend(req, /*batch=*/true, *target->store,
                                     target->projectId, cc, rp, md);
        return cmdRoadmapLogPassAppendBatch(req, rp, md);
    }

    // ANTS-2076 — batch-wide explicit counter-ID prefix override
    // (validated here; resolution precedence in rlResolveCounterPrefix).
    // ANTS-2077 — dry_run preview flag.
    const QString idPrefixArg =
        req.value(QStringLiteral("id_prefix")).toString();
    if (const auto bad = rlValidateIdPrefix(idPrefixArg, QStringLiteral("id_prefix")))
        return *bad;
    const bool dryRun =
        req.value(QStringLiteral("dry_run")).toBool();

    // ANTS-2078 — per-bullet stable-string IDs. Batch-wide id_strategy
    // mirrors single op:append (ANTS-1905): "counter" (default) bumps
    // .roadmap-counter; "stable_prefix" skips the counter entirely and
    // takes each bullet's own `stable_id` (the full ID string). Lets a
    // whole stable-ID roadmap be scaffolded in one call instead of N
    // single op:append calls.
    const QString idStrategy =
        req.value(QStringLiteral("id_strategy")).toString();
    if (!idStrategy.isEmpty() &&
        idStrategy != QStringLiteral("counter") &&
        idStrategy != QStringLiteral("stable_prefix"))
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: id_strategy must be "
                           "\"counter\" or \"stable_prefix\""));
    const bool useStablePrefix =
        idStrategy == QStringLiteral("stable_prefix");
    // ANTS-4849 — shared shape; see remotecontrol_internal.h.
    const QRegularExpression &kBatchStableIdShape = rcdetail::rlStableIdShape();

    // 2. ROADMAP.md, read above.
    if (!located.ok())
        return rlErr(located.code, located.error);
    const QString &callerCanonical = located.callerCanonical;
    // ANTS-4882 — from a subdirectory this is an ancestor of callerCanonical,
    // and the store floor below has to ask by it or match nothing.
    const QString &projectRootDir = located.projectRootDir;
    const QString &roadmapPath = located.roadmapPath;

    // ANTS-3771 — ONCE for the batch (load() re-reads the file every call).
    const RoadmapParse::IdFormat batchIdFormat = rlDecl(callerCanonical);
    // ANTS-3350 — beside the RESOLVED roadmap, as op:"append" does. This also
    // aims the committed-corpus floor below, which is derived from this path's
    // own directory: under caller_cwd it scanned the subdirectory and found
    // nothing to floor to.
    const QString counterPath =
        RoadmapFoldIn::counterPathIn(QFileInfo(roadmapPath).absolutePath());

    // ANTS-3809 § 2.2 — the write target, resolved BEFORE the counter read for
    // the reason op:append resolves it there: § 2.3 allocates from the store and
    // leaves .roadmap-counter alone, and the read below would otherwise refuse
    // or auto-create a file a migrated project does not allocate from.
    //
    // Resolved here and consulted through the checks below rather than as one
    // early branch, because everything between — per-bullet validation, the
    // section refusals, the skipped[] granularity, the contiguous id
    // assignment — is shared with the markdown path. Only allocation and the
    // write differ; the write is rlAppendBatchToStore or appendBatchToFile.
    // ANTS-5638 — op:append's rebuild, at the same point and for the same
    // reason: before the write target is resolved, so it finds the rebuilt row.
    // ANTS-7123 — as op:append's (ANTS-6997), a dry run rebuilds into
    // `preview` and previews from it.
    QJsonObject storeRebuilt;
    RoadmapRebuildPreview preview;
    if (auto rb = roadmapRebuildIfAbsent(callerCanonical, roadmapPath,
                                         dryRun ? &preview : nullptr)) {
        if (!rb->value(QStringLiteral("ok")).toBool())
            return QJsonDocument(*rb);
        rb->remove(QStringLiteral("ok"));
        storeRebuilt = *rb;
    }
    std::optional<RoadmapWriteTarget> writeTarget;
    {
        // ANTS-7166 — the text rlLocateRoadmap() read above. The rebuild between
        // that read and this one never writes the file (ANTS-4482), so a second
        // read would return the same bytes. A failed read already refused at
        // located.ok(), so the seam is reached with the text, as ANTS-3863 INV-4
        // requires.
        QJsonDocument refusal;
        writeTarget = writeTargetOrRefusal(callerCanonical, located.markdown, &refusal);
        if (!refusal.isNull())
            return refusal;
        if (preview.store)
            writeTarget = RoadmapWriteTarget{preview.store.get(), preview.projectId};
    }
    if (hasBefore && !writeTarget)
        return rlBeforeIdNeedsStore();

    // 3. Counter read (parity with append path). ANTS-2078 — the
    // stable_prefix strategy skips the counter machinery entirely
    // (a stable-ID project has no .roadmap-counter).
    qint64 counter = 0;
    if (!useStablePrefix && !writeTarget) {
        if (auto refused = rlIdCounter(rlReadCounter(counterPath), counterPath,
                                       located.markdown, batchIdFormat, dryRun,
                                       &counter))
            return *refused;
    }

    // 4. The markdown, read above; the store rebuild never writes it (ANTS-4482).
    const QString &markdown = located.markdown;

    // INV-9 — unrecognised_format short-circuits the whole batch.
    // ANTS-5371 — a file-only gate: the store serves a project with no items
    // yet, and the file it renders then has no bullets to parse.
    const auto preflightBullets = rlParse(markdown, callerCanonical);
    if (auto refusal = rlUnrecognisedFormat(roadmapPath, markdown,
                                            !writeTarget && preflightBullets.isEmpty()))
        return *refusal;
    // ANTS-2126 — a pass-headings roadmap was already routed to
    // cmdRoadmapLogPassAppendBatch by the early gate above (before the
    // counter read), so by here the roadmap is GFM / ants-v1.

    // 5. Section lookup (parity with single-bullet path).
    const auto index = RoadmapIndex::buildIndex(markdown);
    const auto *sec = RoadmapIndex::findBySlug(index, section);
    if (!sec)
        return QJsonDocument(rcdetail::rlSectionSlugRefusal(
            index, QStringLiteral("section"), section));

    // ANTS-2055 — same parent-section guard as the single-bullet path:
    // refuse before any bullet is formatted so the whole batch
    // short-circuits (parity with the bad_section / unrecognised_format
    // short-circuits above).
    //
    // ANTS-3809 — markdown-path only, as on op:append's store path. The guard
    // exists because splicing at sec.lineEnd would orphan the bullet past the
    // last child heading; the store files an item by its element row in the
    // named section, where there is no line to be on the wrong side of.
    if (!writeTarget) {
        const QStringList childSlugs = rcSectionChildSlugs(index, *sec);
        if (!childSlugs.isEmpty()) {
            return rcSectionHasSubsectionsRefusal(sec->slug, childSlugs);
        }
    }

    // ANTS-3809 § 2.2 — the store's own section handle and the end-of-section
    // position, pinned as bundle_row's create case pins it: element carries
    // UNIQUE (section_id, position) and item rows occupy positions too, so "at
    // the end" left unpinned is a constraint violation rather than a
    // mis-placement. Resolved after the markdown slug refusals above so a
    // mistyped slug still gets bad_case / bad_section, exactly as bundle_row
    // resolves both in that order.
    qint64 storeSectionId = 0;
    int    storePosition  = 0;
    qint64 beforePk       = 0;   // ANTS-6828
    if (writeTarget) {
        QString seamErr;
        const auto sid = writeTarget->store->findSection(
            writeTarget->projectId, section, &seamErr);
        if (!sid && !seamErr.isEmpty())
            return rlErr(QStringLiteral("store_failed"), seamErr);
        if (!sid)
            return rcSectionNotFound(*writeTarget->store, writeTarget->projectId,
                                     section);
        const auto elements = writeTarget->store->listElements(*sid, &seamErr);
        if (!elements)
            return rlErr(QStringLiteral("store_failed"), seamErr);
        storeSectionId = *sid;
        storePosition  = rlNextElementPosition(*elements);
        if (hasBefore) {
            const auto place = rlFindItemPlace(*writeTarget->store,
                                               writeTarget->projectId, beforeId, &seamErr);
            if (!place && !seamErr.isEmpty())
                return rlErr(QStringLiteral("store_failed"), seamErr);
            if (!place || place->sectionId != storeSectionId)
                return rlErr(QStringLiteral("bad_args"),
                    QStringLiteral("roadmap_log: `before_id` \"%1\" is not filed "
                                   "in section \"%2\"; nothing was written")
                        .arg(rcdetail::sanitiseEcho(beforeId), section));
            beforePk = place->pk;
        }
    }

    // 6. Per-bullet validation: kinds against RoadmapParse::canonicalKinds(),
    // statuses through rcResolveStatus(), words only.

    QList<Accepted> accepted;
    QJsonArray skipped;
    QSet<QString> seenStableIds;   // ANTS-2078 — intra-batch dup guard
    QStringList scrubbedRollup;    // deduped across bullets, both paths
    int scrubbedUnnamedRollup = 0;  // ANTS-4572 — summed across bullets
    QStringList scrubbedFragRollup; // ANTS-4938 — and WHAT went, capped
    QStringList evNotPathRollup;    // ANTS-4527 — collected across bullets

    // ANTS-2054 / ANTS-2076 — resolve the project's counter prefix once
    // for all bullets. Precedence: explicit id_prefix > prefix sniffed
    // from existing IDs > project-dir default (no hardcoded "ANTS"
    // fallback for a fresh / id-less roadmap).
    // ANTS-3809 § 2.3 — on the store path idPrefixFor() takes the place of the
    // markdown sniff step; an explicit id_prefix argument still wins.
    // ANTS-3863 — fromMemory: `markdown` is the batch's own already-read text,
    // spliced below on the markdown path, so the provider costs nothing here.
    auto counterText = RoadmapSource::RoadmapText::fromMemory(markdown);
    bool counterPfxGuessed = false;   // ANTS-5353
    const QString counterPfx = writeTarget
        ? rlStoreCounterPrefix(*writeTarget->store, writeTarget->projectId,
                               idPrefixArg, counterText, callerCanonical,
                               &counterPfxGuessed)
        : rlResolveCounterPrefix(idPrefixArg, markdown, callerCanonical,
                                 &counterPfxGuessed);

    // ANTS-2179 — reconcile the (possibly lagging) .roadmap-counter against
    // the file's true max id for this prefix: a stale counter must not
    // reissue a live id. effCounter is the high-water mark the auto
    // allocation and any id_hint must clear; preflightBullets is in hand so
    // the scan is free. stable_prefix bypasses the counter entirely, so the
    // reconcile flag never fires there.
    // ANTS-3450 — also floor to ids migrated out of ROADMAP.md (CHANGELOG +
    // docs/roadmap/*.md), so the now-untracked counter can't reissue a
    // shipped id after a fresh-clone recovery.
    // ANTS-7400 — op:"append"'s floor, by the one function both take. Markdown
    // path only: with a writeTarget the store's own high-water is what
    // effCounter takes below, and the file terms are never reported.
    qint64 occupiedHighWater = 0;
    if (!writeTarget) {
        QString floorErr;
        const auto taken = rlTakenIdFloor(preflightBullets, counterPfx, counterPath,
                                          projectRootDir, &floorErr);
        if (!taken)
            return rlErr(QStringLiteral("store_failed"), floorErr);
        occupiedHighWater = *taken;
    }
    // ANTS-3809 § 2.3 — on the store path the high-water is the store's own
    // (ANTS-4631: its two id columns, no text scan). There is no counter file
    // to lag or to self-heal, so counterReconciled cannot fire.
    qint64 effCounter = std::max(counter, occupiedHighWater);
    if (writeTarget) {
        QString floorErr;
        const auto floor = rlStoreIdHighWater(*writeTarget->store, writeTarget->projectId,
                                              counterPfx, &floorErr);
        if (!floor)
            return rlErr(QStringLiteral("store_failed"), floorErr);
        effCounter = *floor;
    }
    const bool counterReconciled =
        !useStablePrefix && !writeTarget && effCounter > counter;

    qint64 nextId = effCounter + 1;
    bool firstAccepted = true;
    bool hintUsed = false;   // ANTS-6781 — the first id was the caller's
    // ANTS-6738 — on the store path, the width the prefix's ids already use.
    const int idWidth = writeTarget
        ? writeTarget->store->counterIdWidth(writeTarget->projectId, counterPfx)
        : rlCounterIdWidth(preflightBullets, counterPfx);   // ANTS-7272

    // ANTS-5344 — a bullet may name its own `section`; the call-level one is
    // the fallback. The store files each item by section id and position, so
    // on the store path each section gets its own next-position slot. The
    // markdown path splices the whole batch at one section's end, so a bullet
    // naming another section refuses the call rather than landing in the wrong
    // one.
    QHash<QString, SecSlot> secSlots;
    if (writeTarget) secSlots.insert(section, SecSlot{storeSectionId, storePosition});
    if (!writeTarget) {
        for (const auto &v : bullets) {
            const QString bs = v.toObject().value(QStringLiteral("section")).toString();
            if (!bs.isEmpty() && bs != section)
                return rlErr(QStringLiteral("unsupported_format"),
                    QStringLiteral("roadmap_log: a per-bullet `section` (\"%1\") is "
                                   "supported only on a project the roadmap store "
                                   "serves — this one is edited as a file. Make one "
                                   "call per section.").arg(bs));
        }
    }

    // ANTS-7352 — normalised once for every bullet's duplicate checks.
    RcHeadlineIndex preflightIndex = rcHeadlineIndex(preflightBullets);
    for (int i = 0; i < bullets.size(); ++i) {
        QJsonObject b = bullets.at(i).toObject();
        // ANTS-4982 — the call-level `status` is the fallback for a bullet that
        // carries none, as the call-level `pass` already is (ANTS-4354). A batch
        // filed in one call almost always shares one status, and without this
        // every bullet refused bad_status for a value the caller did supply.
        if (!b.contains(QStringLiteral("status")) && req.contains(QStringLiteral("status")))
            b[QStringLiteral("status")] = req.value(QStringLiteral("status"));
        // ANTS-5722 — `source` falls back the same way. Without it, a batch
        // whose bullets left provenance to the call skipped every one.
        if (!b.contains(QStringLiteral("source")) && req.contains(QStringLiteral("source")))
            b[QStringLiteral("source")] = req.value(QStringLiteral("source"));
        // ANTS-5735 — and so do `kind` and `lanes`.
        for (const QString &k : {QStringLiteral("kind"), QStringLiteral("lanes")})
            if (!b.contains(k) && req.contains(k)) b[k] = req.value(k);
        const QJsonArray sourceWarnings = rlCorrectBulletSource(b);   // ANTS-8038
        b = rlWithCallPriority(b, req);
        QString priorityCode;                                          // ANTS-8039
        const QString badPriority = rlTakeBulletPriority(b, &priorityCode);
        auto skip = [&](const QString &code, const QString &msg) {
            QJsonObject s;
            s["bullet_index"] = i;
            s["input_index"]  = i;   // ANTS-7801
            s["code"]         = code;
            s["error"]        = msg;
            skipped.append(s);
        };

        if (!badPriority.isEmpty()) {
            skip(priorityCode, badPriority);
            continue;
        }
        const QString headline = b.value(QStringLiteral("headline")).toString();
        const QString status   = b.value(QStringLiteral("status")).toString();
        const QString kind     = b.value(QStringLiteral("kind")).toString();
        const QString source   = b.value(QStringLiteral("source")).toString();

        if (headline.isEmpty()) {
            skip(QStringLiteral("headline_empty"),
                 QStringLiteral("headline must not be empty"));
            continue;
        }
        QString emoji, statusWord;
        // ANTS-7910: the emoji is an alias for its word, as in op:"append".
        if (!rcResolveStatus(status, &emoji, &statusWord)) {
            skip(QStringLiteral("bad_status"),
                 QStringLiteral("unknown status \"%1\" — expected %2")
                     .arg(status, rcStatusWords().join(QLatin1Char('/'))));
            continue;
        }
        b[QStringLiteral("status")] = statusWord;
        if (!RoadmapParse::canonicalKinds().contains(kind)) {
            skip(QStringLiteral("bad_kind"),
                 QStringLiteral("unknown kind \"%1\"").arg(kind));
            continue;
        }
        if (source.isEmpty()) {
            skip(QStringLiteral("missing_field"),
                 QStringLiteral("source is required"));
            continue;
        }
        if (const QString why = rlBulletFieldOverCap(b); !why.isEmpty()) {
            skip(QStringLiteral("too_large"), why);
            continue;
        }
        // ANTS-5344 — this bullet's own section, resolved once per slug with
        // the same refusals the call-level one gets, before an id is taken.
        const QString bulletSection = b.value(QStringLiteral("section")).toString();
        if (writeTarget && !bulletSection.isEmpty() && !secSlots.contains(bulletSection)) {
            if (!RoadmapIndex::findBySlug(index, bulletSection)) {
                // The call-level refusal, candidates included, as this
                // bullet's skipped[] row.
                QJsonObject row = rcdetail::rlSectionSlugRefusal(
                    index, QStringLiteral("section"), bulletSection);
                row.remove(QStringLiteral("ok"));
                row["bullet_index"] = i;
                row["input_index"]  = i;   // ANTS-7801
                skipped.append(row);
                continue;
            }
            QString seamErr;
            const auto sid = writeTarget->store->findSection(
                writeTarget->projectId, bulletSection, &seamErr);
            if (!sid && !seamErr.isEmpty())
                return rlErr(QStringLiteral("store_failed"), seamErr);
            if (!sid) {
                QJsonObject row = rcSectionNotFound(*writeTarget->store,
                    writeTarget->projectId, bulletSection).object();
                row.remove(QStringLiteral("ok"));
                row["bullet_index"] = i;
                row["input_index"]  = i;   // ANTS-7801
                skipped.append(row);
                continue;
            }
            const auto elements = writeTarget->store->listElements(*sid, &seamErr);
            if (!elements)
                return rlErr(QStringLiteral("store_failed"), seamErr);
            secSlots.insert(bulletSection,
                            SecSlot{*sid, rlNextElementPosition(*elements)});
        }

        // ANTS-3809 § 2.5 / § 2.6 — the store path's body + trailer columns.
        // Here, inside validation, for two reasons: a body_shadowed refusal is
        // per BULLET and lands in the same skipped[] a validation failure uses,
        // so one prose sentence in one bullet does not cost the other nine; and
        // it must precede id assignment or a bullet dropped afterwards would
        // leave a gap in the contiguous run (§ 2.3).
        RoadmapStore::ItemWrite itemW;
        if (writeTarget) {
            QStringList scrubbed;
            QString shadowErr;
            if (!rlFillItemBody(b, itemW, scrubbed, &shadowErr,
                                &scrubbedUnnamedRollup, &evNotPathRollup,
                                &scrubbedFragRollup)) {
                skip(QStringLiteral("body_shadowed"), shadowErr);
                continue;
            }
            for (const QString &n : scrubbed)
                if (!scrubbedRollup.contains(n)) scrubbedRollup.append(n);
        }

        // ANTS-4487 § 4.5 — an exact duplicate of an existing item is skipped
        // before an id is allocated, unless the call passes force:true.
        if (!req.value(QStringLiteral("force")).toBool()) {
            const QString dupId = rcExactDuplicateId(preflightIndex, headline);
            if (!dupId.isEmpty()) {
                skip(QStringLiteral("duplicate_item"),
                     QStringLiteral("headline exactly matches %1; pass "
                                    "force:true to file it anyway").arg(dupId));
                continue;
            }
        }

        QString idStr;
        if (useStablePrefix) {
            // ANTS-2078 — each bullet carries its own full ID string.
            const QString sid =
                b.value(QStringLiteral("stable_id")).toString();
            if (sid.isEmpty()) {
                skip(QStringLiteral("missing_field"),
                     QStringLiteral("id_strategy=\"stable_prefix\" "
                                    "requires `stable_id` (the full ID "
                                    "string, e.g. \"Ts20-SP6\")"));
                continue;
            }
            if (!kBatchStableIdShape.match(sid).hasMatch()) {
                skip(QStringLiteral("bad_args"),
                     QStringLiteral("stable_id \"%1\" does not match the "
                                    "stable-prefix shape: it must contain a "
                                    "letter (a bare number is "
                                    "indistinguishable from a counter ID). A "
                                    "leading digit is fine — 3D_E-0682").arg(sid));
                continue;
            }
            {   // ANTS-3771 § 2.3, per bullet: a breaching id is skipped and
                QString c;   // the rest of the batch still applies.
                const QString m = rcdetail::rlDeclaredIdRefusal(sid, batchIdFormat, &c);
                if (!m.isEmpty()) { skip(c, m); continue; }
            }
            if (seenStableIds.contains(sid)) {
                skip(QStringLiteral("id_taken"),
                     QStringLiteral("stable_id \"%1\" is duplicated "
                                    "within this batch").arg(sid));
                continue;
            }
            seenStableIds.insert(sid);
            idStr = sid;
        } else {
            // INV-6 — id_hint only honoured on FIRST accepted bullet.
            if (firstAccepted && b.contains(QStringLiteral("id_hint"))) {
                const qint64 hint =
                    b.value(QStringLiteral("id_hint")).toInteger();
                if (hint <= effCounter) {
                    // ANTS-2179 — effCounter folds in the file's true max,
                    // so a hint that collides with a live id the lagging
                    // counter never knew about is refused too.
                    // ANTS-3809 — the store path has no counter file, so the
                    // parenthetical would name two numbers that mean nothing
                    // there; the number that decided the refusal is the same.
                    skip(QStringLiteral("id_taken"), writeTarget
                        ? QStringLiteral("id_hint %1 is at or below the "
                                         "roadmap store's high-water %2")
                              .arg(hint).arg(effCounter)
                        : QStringLiteral("id_hint %1 is at or below the "
                                         "highest live id %2 (counter %3, "
                                         "file max %4)").arg(hint)
                              .arg(effCounter).arg(counter).arg(occupiedHighWater));
                    continue;
                }
                if (hint - effCounter > kIdHintMaxJump) {
                    skip(QStringLiteral("bad_args"),
                         rlIdHintTooHighMessage(hint, effCounter));
                    continue;
                }
                nextId = hint;
                hintUsed = true;
            }
            idStr = RoadmapStore::formatCounterId(counterPfx, nextId, idWidth);
        }
        firstAccepted = false;

        Accepted a;
        a.bulletIndex = i;
        a.idStr       = idStr;
        a.emoji       = emoji;
        a.bulletReq   = b;
        a.w           = itemW;
        a.sourceWarnings = sourceWarnings;
        accepted.append(a);
        ++nextId;
    }

    const QVector<Accepted> unresolvedAccepted = accepted;
    if (const QString unresolved = rlResolveCitations(bullets, accepted);
        !unresolved.isEmpty()) {
        QJsonObject out;
        out["ok"]      = false;
        out["code"]    = QStringLiteral("bad_args");
        out["error"]   = QStringLiteral("roadmap_log: %1. Nothing was written.")
                             .arg(unresolved);
        out["skipped"] = skipped;
        return QJsonDocument(out);
    }

    // INV-4 — all-skipped → ok:true, files untouched.
    if (accepted.isEmpty()) {
        QJsonObject out;
        out["ok"]            = true;
        out["op"]            = QStringLiteral("append_batch");
        out["file"]          = QFileInfo(roadmapPath).fileName();
        out["ids"]           = QJsonArray();
        out["applied_count"] = 0;
        rcSetAllRefusedSkipped(out, skipped);
        // ANTS-5722 — `warning` survives a `fields=` narrowing (ANTS-4698's
        // diagnostic floor), so {ok:true, ids:[]} can no longer read as a
        // clean batch that happened to be empty.
        if (!skipped.isEmpty())
            out["warning"] = QStringLiteral(
                "no bullet was filed: all %1 skipped (see skipped[])")
                    .arg(skipped.size());
        // ANTS-3793 INV-2's declared field difference: a store has no lines and
        // no spliced byte count.
        if (!writeTarget) {
            out["lines"]         = QJsonArray();
            out["bytes_written"] = 0;
        }
        return QJsonDocument(out);
    }

    // ANTS-6176 — everything above is shared by both backends; only the
    // write differs.
    AppendBatchPlan plan{
        .req = req, .bullets = bullets, .section = section, .dryRun = dryRun,
        .useStablePrefix = useStablePrefix,
        .store = writeTarget ? writeTarget->store : nullptr,
        .projectId = writeTarget ? writeTarget->projectId : 0,
        .callerCanonical = callerCanonical, .roadmapPath = roadmapPath,
        .counterPath = counterPath, .storeRebuilt = storeRebuilt,
        .markdown = markdown, .insertAt = sec->lineEnd,
        .preflightIndex = std::move(preflightIndex), .counterPfx = counterPfx,
        .counterPfxGuessed = counterPfxGuessed, .counter = counter,
        .occupiedHighWater = occupiedHighWater, .counterReconciled = counterReconciled,
        .nextId = nextId, .hintUsed = hintUsed, .hasBefore = hasBefore,
        .beforePk = beforePk, .secSlots = secSlots, .accepted = accepted,
        .unresolvedAccepted = unresolvedAccepted, .skipped = skipped,
        .scrubbedRollup = scrubbedRollup,
        .scrubbedUnnamedRollup = scrubbedUnnamedRollup,
        .scrubbedFragRollup = scrubbedFragRollup,
        .evNotPathRollup = evNotPathRollup,
    };
    return plan.store ? rlAppendBatchToStore(plan) : appendBatchToFile(plan);
}

QJsonDocument RemoteControl::appendBatchToFile(AppendBatchPlan &p) {
    // 7. Format every accepted bullet via the shared helper.
    QStringList bulletBlocks;
    qint64 totalBytes = 0;
    for (const Accepted &a : std::as_const(p.accepted)) {
        QStringList scrubbed;
        const QString blk = formatRoadmapBullet(
            a.bulletReq, a.idStr, a.emoji, scrubbed,
            &p.scrubbedUnnamedRollup, &p.scrubbedFragRollup);
        bulletBlocks.append(blk);
        totalBytes += blk.toUtf8().size();
        // Dedup scrubbed names across all bullets.
        for (const QString &n : scrubbed)
            if (!p.scrubbedRollup.contains(n)) p.scrubbedRollup.append(n);
    }

    // 8. Splice all blocks at the section end in document order.
    QStringList docLines = p.markdown.split(QChar('\n'));
    const int insertAt = p.insertAt;
    QJsonArray emittedLines;
    int cursor = insertAt;
    QStringList toSplice;
    for (const QString &blk : bulletBlocks) {
        QString trimmedBlk = blk;
        if (trimmedBlk.endsWith(QChar('\n'))) trimmedBlk.chop(1);
        const QStringList blkLines = trimmedBlk.split(QChar('\n'));
        emittedLines.append(cursor + 1);   // 1-based line of this bullet's first emitted line
        cursor += blkLines.size();
        for (const QString &l : blkLines) toSplice.append(l);
    }
    // One splice, not one insert per line: each insert shifted the whole tail.
    docLines = docLines.mid(0, insertAt) + toSplice + docLines.mid(insertAt);
    const QString updated = docLines.join(QChar('\n'));

    // ANTS-2077 — dry_run preview: return the would-be ids, formatted
    // bullets and 1-based insertion lines WITHOUT writing ROADMAP.md or
    // bumping .roadmap-counter. applied_count stays 0 (nothing written);
    // would_apply_count carries the count that a real call would apply.
    if (p.dryRun) {
        QJsonArray ids;
        for (const Accepted &a : std::as_const(p.accepted)) ids.append(a.idStr);
        QJsonArray previewBullets;
        for (const QString &blk : bulletBlocks) {
            QString b = blk;
            if (b.endsWith(QChar('\n'))) b.chop(1);
            previewBullets.append(b);
        }
        QJsonObject out;
        out["ok"]                = true;
        out["op"]                = QStringLiteral("append_batch");
        out["dry_run"]           = true;
        out["file"]              = QFileInfo(p.roadmapPath).fileName();
        out["would_be_ids"]      = ids;   // ANTS-4508 — not `ids`: a preview
                                          // must not read as a reservation
        out["lines"]             = emittedLines;
        out["bullets"]           = previewBullets;
        out["applied_count"]     = 0;
        out["would_apply_count"] = p.accepted.size();
        out["skipped"]           = p.skipped;
        out["skipped_count"]     = p.skipped.size();
        out["bytes"]             = totalBytes;
        if (p.counterReconciled)        // ANTS-2179 — last allocated id
            out["counter_advanced_to"] = p.nextId - 1;
        if (p.counterReconciled) rlExplainCounterFloor(out, p.counter, p.occupiedHighWater);
        return QJsonDocument(out);
    }

    // 9. Atomic write — counter first, then ROADMAP (parity with append,
    // ANTS-5094). ANTS-2078 — stable_prefix wrote no counter to bump.
    if (!p.useStablePrefix && !rlWriteCounter(p.counterPath, p.nextId - 1))
        return rlErr(QStringLiteral("counter_write_failed"),
            QStringLiteral("roadmap_log: atomic write of "
                           ".roadmap-counter failed"));

    if (const QString err = rlAtomicWrite(p.roadmapPath, updated); !err.isEmpty())
        return rlErr(QStringLiteral("roadmap_write_failed"), err);

    // 10. Success envelope.
    QJsonArray ids;
    for (const Accepted &a : std::as_const(p.accepted)) ids.append(a.idStr);
    QJsonObject out;
    out["ok"]            = true;
    out["op"]            = QStringLiteral("append_batch");
    out["file"]          = QFileInfo(p.roadmapPath).fileName();
    out["ids"]           = ids;
    out["lines"]         = emittedLines;
    out["applied_count"] = p.accepted.size();
    out["skipped"]       = p.skipped;
    out["skipped_count"] = p.skipped.size();
    out["bytes_written"] = totalBytes;
    if (p.counterReconciled) {          // ANTS-2179 — self-healed high-water
        out["counter_advanced_to"] = p.nextId - 1;
        rlExplainCounterFloor(out, p.counter, p.occupiedHighWater);
    }
    // ANTS-4527 — this path never ran rlFillItemBody, which collects the
    // store path's list, so it is read from the request here. ANTS-6640 — from
    // the accepted bullets only: a skipped one was never filed.
    for (const Accepted &a : std::as_const(p.accepted)) {
        const QJsonObject ev = rlEvidenceAdvisoryForReq(a.bulletReq);
        for (const auto rangeItems = ev.value(QStringLiteral("elements")).toArray();
             const auto &e : rangeItems)
            p.evNotPathRollup << e.toString();
    }
    rlAppendBatchAdvisories(out, p);
    return QJsonDocument(out);
}

// ANTS-4070 — test seams for the two section-scoped store ops
// (m_main-independent: both reach the store through roadmapWriteTarget()).
QJsonDocument RemoteControl::cmdRoadmapLogRotateMinorForTest(
        const QJsonObject &req) {
    return cmdRoadmapLogRotateMinor(req);
}

QJsonDocument RemoteControl::cmdRoadmapLogRetitleSectionForTest(
        const QJsonObject &req) {
    return cmdRoadmapLogRetitleSection(req);
}

std::optional<RemoteControl::RoadmapWriteTarget>
RemoteControl::roadmapSectionOpTarget(const QJsonObject &req,
                                      QString *projectRoot,
                                      QString *roadmapPath,
                                      QJsonDocument *refusal) const {
    const QString callerRaw = req.value(QStringLiteral("caller_cwd")).toString();
    if (callerRaw.isEmpty()) {
        *refusal = rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: caller_cwd is required"));
        return std::nullopt;
    }
    const RlRoadmapFile located = rlLocateRoadmap(callerRaw);
    const QString &callerCanonical = located.callerCanonical;
    const QString &found = located.roadmapPath;
    // ANTS-4602 — assigned as soon as each is known, NOT on the success path
    // alone. Callers that remap this function's refusals name the project in
    // rlNotStoreServedRefusal, which uses `root.isEmpty() ? roadmapPath : root`;
    // assigning at the end left both empty on every refusal, so the one
    // envelope a caller has to act on named neither the project nor the file,
    // and that ternary had nothing to fall back to.
    if (!callerCanonical.isEmpty()) *projectRoot = callerCanonical;
    if (!found.isEmpty()) {
        *roadmapPath = found;
        // ANTS-4884 — upgrade the root now that the roadmap has resolved:
        // `found` was matched under the project root, and the render's
        // containment check and the store's project key both need that rather
        // than the caller's cwd.
        *projectRoot = rcProjectRootFor(callerCanonical);
    }
    if (!located.ok()) {
        *refusal = rlErr(located.code, located.error);
        return std::nullopt;
    }
    const QString &markdown = located.markdown;

    // ANTS-3863 — from memory: `markdown` is already read.
    const auto target = writeTargetOrRefusal(callerCanonical, markdown, refusal);
    if (!refusal->isNull())
        return std::nullopt;
    if (!target) {
        // Not migrated. Rotation stays /bump's snip-and-create there, and
        // retitling a heading is a hand edit — growing a markdown writer for
        // either would be a second writer for one file (ANTS-3809 INV-2).
        *refusal = rlErr(QStringLiteral("op_unsupported"),
            QStringLiteral("roadmap_log: \"%1\" is not store-migrated — this op "
                           "has no markdown path").arg(found));
        return std::nullopt;
    }

    return target;
}

namespace {

// ANTS-6737 — how one archive move differs between rotate_minor and
// archive_section; everything else in rcMoveSectionsToArchive is shared.
struct ArchiveMove {
    QString archiveRel;      // derived, never passed (§ 3.9)
    QString slugPrefix;      // with its trailing '-'
    QString what;            // "rotating minor 0.7", for refusal messages
    QString notClosedCode;   // minor_not_closed / section_not_closed
    QString notClosedWhat;   // "minor 0.7"
    QString op;
    bool    wholeArchive = false;  // the file collects sections over time
};

// The move itself: guard openness and the live file, re-slug the way the next
// import will, reassign source_path, and render. `candidates` are the sections
// to archive, descendants included.
QJsonDocument rcMoveSectionsToArchive(
        RoadmapStore &store, qint64 projectId, const QString &root,
        const QString &roadmapPath, bool dryRun,
        const QHash<qint64, RoadmapStore::SectionRow> &rowById,
        const QHash<QString, qint64> &idBySlug,
        const QSet<qint64> &candidates, const ArchiveMove &move) {
    // Skip on EQUALITY with the derived path, not on "already archived": a 0.7
    // section mistakenly sitting in 0.6.md must be reassigned, or its parent
    // renders into 0.7.md while it stays in 0.6.md.
    const QString &archiveRel = move.archiveRel;
    QVector<RoadmapStore::SectionRow> moveSet;
    QSet<qint64> moveIds;
    for (qint64 id : candidates) {
        // ANTS-6791 — checked against constEnd(), though every candidate is a
        // rowById key: GCC cannot see that and warned -Wnull-dereference.
        const auto rowIt = rowById.constFind(id);
        if (rowIt == rowById.constEnd()) continue;
        const RoadmapStore::SectionRow &row = *rowIt;
        if (row.sourcePath && *row.sourcePath == archiveRel) continue;
        moveSet.append(row);
        moveIds.insert(id);
    }
    std::sort(moveSet.begin(), moveSet.end(), sectionOrderLess);
    QString err;

    // The openness guard covers the whole MOVE SET, matched sections and
    // descendants alike — a guard reading only the level == 2 matches would
    // archive an in-progress item living under a `###` child while reporting
    // success. "Open" is RoadmapRender::isOpen()'s: 📋, 🚧 AND 💭.
    if (!moveIds.isEmpty()) {
        const auto itemsOpt = store.readItems(projectId, &err);
        if (!itemsOpt)
            return rlErr(QStringLiteral("store_failed"), err);
        QStringList openIds;
        for (const auto &it : *itemsOpt)
            if (moveIds.contains(it.sectionId) && RoadmapRender::isOpen(it.status))
                openIds << it.id;
        if (!openIds.isEmpty()) {
            openIds.sort();
            return rlErr(move.notClosedCode,
                QStringLiteral("roadmap_log: %1 still holds open items: %2")
                    .arg(move.notClosedWhat, openIds.join(QStringLiteral(", "))));
        }
    }

    // A rotation must not empty the live file: the render assembles content
    // only for paths that still have sections, so a file with none is never
    // written and is left on disk with its old content while the store says
    // otherwise.
    int liveRemaining = 0;
    for (auto it = rowById.cbegin(); it != rowById.cend(); ++it)
        if (!it.value().sourcePath && !moveIds.contains(it.key()))
            ++liveRemaining;
    if (!moveIds.isEmpty() && liveRemaining == 0)
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: %1 would leave the live "
                           "roadmap with no sections, and the render never "
                           "rewrites a file that has none").arg(move.what));

    // § 2.2's re-slug rule, and it is a WHOLE-SET computation: uniqueSlug()
    // over the move set alone, seeded empty, in the render's document order —
    // exactly what the next import's walk of that archive will derive, because
    // the archive will hold exactly this set in exactly this order.
    //
    // ANTS-6737 — where the archive collects sections over time
    // (`wholeArchive`), the set is everything the file will hold, in the same
    // order. A section already there must keep its slug, or the next import
    // would re-slug it.
    QHash<qint64, QString> newSlugOf;
    QStringList movedSlugs;
    {
        QVector<RoadmapStore::SectionRow> fileSet = moveSet;
        if (move.wholeArchive)
            for (auto it = rowById.cbegin(); it != rowById.cend(); ++it)
                // Level 0 is the file's preamble; the import slugs it with
                // the bare prefix, outside this sequence.
                if (it.value().level > 0 && it.value().sourcePath
                    && *it.value().sourcePath == archiveRel)
                    fileSet.append(it.value());
        std::sort(fileSet.begin(), fileSet.end(), sectionOrderLess);
        QSet<QString> seen;
        for (const auto &row : fileSet) {
            const QString slug =
                move.slugPrefix + RoadmapIndex::uniqueSlug(seen, row.title);
            if (!moveIds.contains(row.sectionId)) {
                if (slug != row.slug)
                    return rlErr(QStringLiteral("bad_args"),
                        QStringLiteral("roadmap_log: %1 would re-slug \"%2\", "
                                       "already in %3, to \"%4\"")
                            .arg(move.what, row.slug, archiveRel, slug));
                continue;
            }
            newSlugOf.insert(row.sectionId, slug);
            movedSlugs << slug;
        }
    }

    // A new slug landing on a section OUTSIDE the move set is refused, never
    // auto-suffixed — the suffix invented here could differ from the one a
    // re-import assigns, which is the divergence this whole design removes.
    for (auto it = newSlugOf.cbegin(); it != newSlugOf.cend(); ++it) {
        const qint64 holder = idBySlug.value(it.value(), 0);
        if (holder != 0 && !moveIds.contains(holder))
            return rlErr(QStringLiteral("bad_args"),
                QStringLiteral("roadmap_log: %1 would give a moved "
                               "section the slug \"%2\", which section \"%2\" "
                               "already holds").arg(move.what, it.value()));
    }

    // The live side frees the slugs it gives up. If a REMAINING live section
    // holds a uniqueSlug()-disambiguated slug whose un-suffixed base the move
    // frees, the next import re-derives a different slug for a section this
    // operation never touched.
    {
        QSet<QString> freed;
        for (const auto &row : moveSet) freed.insert(row.slug);
        QStringList clashes;
        for (auto it = rowById.cbegin(); it != rowById.cend(); ++it) {
            const RoadmapStore::SectionRow &row = it.value();
            if (row.sourcePath || moveIds.contains(it.key())) continue;
            const QString base = RoadmapIndex::slugifyHeading(row.title);
            if (row.slug != base && freed.contains(base))
                clashes << QStringLiteral("%1 (would re-derive \"%2\")")
                               .arg(row.slug, base);
        }
        if (!clashes.isEmpty()) {
            clashes.sort();
            return rlErr(QStringLiteral("bad_args"),
                QStringLiteral("roadmap_log: %1 frees a slug base a "
                               "remaining live section was disambiguated out of: "
                               "%2").arg(move.what, clashes.join(QStringLiteral(", "))));
        }
    }

    const auto mutate = [&](QString *mErr) -> bool {
        for (const auto &row : moveSet) {
            const qint64 id = row.sectionId;
            if (!store.setSectionSlug(id, newSlugOf.value(id), mErr))
                return false;
            if (!store.setSectionSource(id, archiveRel, mErr))
                return false;
        }
        return true;
    };

    RoadmapRender::Outcome outcome;
    QString writeErr;
    const auto r = RoadmapWrite::commitAndRender(
        store, projectId, root, roadmapPath, dryRun, mutate, &outcome, &writeErr);
    QJsonObject env;
    if (rcRoadmapWriteRefused(env, r, writeErr, outcome))
        return QJsonDocument(env);

    env[QStringLiteral("ok")]           = true;
    env[QStringLiteral("op")]           = move.op;
    env[QStringLiteral("archive_path")] = archiveRel;
    // The slugs the moved sections carry AFTERWARDS — the address a caller
    // needs next, on the same reasoning retitle_section reports the new `slug`
    // rather than the old one. `sections_moved` is always sections.length: a
    // count of matched `##` sections would exclude descendants, and on the
    // idempotent re-run it would be non-zero while nothing moved.
    env[QStringLiteral("sections")]       = QJsonArray::fromStringList(movedSlugs);
    env[QStringLiteral("sections_moved")] = movedSlugs.size();
    rcRoadmapWriteFields(env, outcome, dryRun);   // ANTS-4463
    return QJsonDocument(env);
}

// ANTS-4073 — (phase, sub) of the highest-numbered `## P<N>[.<SUB>]` section
// still in the live file; (-1, -1) when it has none.
std::pair<int, int> highestLivePhase(
        const QHash<qint64, RoadmapStore::SectionRow> &rowById) {
    static const QRegularExpression phaseRx(
        QStringLiteral("\\AP([0-9]+)(?:\\.([0-9]+))?(?!\\w|\\.\\d)"));
    std::pair<int, int> highest{-1, -1};
    for (const auto &row : rowById) {
        if (row.level != 2 || row.sourcePath) continue;
        const auto m = phaseRx.match(row.title);
        if (m.hasMatch())
            highest = std::max(highest, {m.captured(1).toInt(), m.captured(2).toInt()});
    }
    return highest;
}

}  // namespace

// ANTS-4070 § 2.2 — rotate_minor. A caller over the store's own setters:
// select the closed minor's sections by TITLE, take their sub-sections, re-slug
// them the way the next import will, reassign their source_path, and let
// RoadmapWrite::commitAndRender() do the rest.
QJsonDocument RemoteControl::cmdRoadmapLogRotateMinor(const QJsonObject &req) {
    // ANTS-4073 — `phase` rotates a closed phase block (§ 3.9's phase
    // bullet) instead of a minor. Only the selection differs; the move is one.
    const bool byPhase = req.contains(QStringLiteral("phase"));
    if (byPhase && req.contains(QStringLiteral("minor")))
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: rotate_minor takes `minor` or `phase`, "
                           "not both"));
    if (!byPhase && !req.contains(QStringLiteral("minor")))
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: rotate_minor requires `minor` or `phase`"));
    const QString noun = byPhase ? QStringLiteral("phase") : QStringLiteral("minor");

    // § 3.9's FILENAME rule, read through parseArchiveName(): the derived
    // path is `docs/roadmap/<minor or phase>.md`, so accepting only an
    // argument that names an archive of the right class is what makes the
    // path satisfy RoadmapMigrateLoad::isPlaceableSourcePath() by construction
    // rather than by a second copy of the same regex.
    const QString designator = req.value(noun).toString();
    const auto archiveName =
        RoadmapMigrate::parseArchiveName(designator + QStringLiteral(".md"));
    if (!archiveName || archiveName->rank != (byPhase ? 1 : 2))
        return rlErr(QStringLiteral("bad_args"), byPhase
            ? QStringLiteral("roadmap_log: `phase` must be P<N> or P<N>.<SUB>, "
                             "as its heading writes it (got \"%1\")").arg(designator)
            : QStringLiteral("roadmap_log: `minor` must be <MAJOR>.<MINOR> with no "
                             "leading zeros and no patch component (got \"%1\")")
                  .arg(designator));
    // A minor's own digits, not the parsed ints: § 3.9's shape admits a
    // number too large for int. The phase path matches its designator whole
    // and reads neither.
    const QString major = designator.section(QLatin1Char('.'), 0, 0);
    const QString minor = designator.section(QLatin1Char('.'), 1, 1);

    // Derived, never passed: a caller-supplied path would move § 3.9's naming
    // rule out of the one place that states it, and a non-conforming name
    // renders a file the migration's own discovery then refuses to read.
    const QString archiveRel = QStringLiteral("docs/roadmap/%1.md").arg(designator);
    const QString slugPrefix = archiveName->slugPrefix + QLatin1Char('-');

    QString root, roadmapPath;
    QJsonDocument refusal;
    const auto target =
        roadmapSectionOpTarget(req, &root, &roadmapPath, &refusal);
    if (!target) return refusal;
    RoadmapStore &store   = *target->store;
    const qint64 projectId = target->projectId;
    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();

    QString err;
    const auto allOpt = store.listSectionsOrdered(projectId, &err);
    if (!allOpt)
        return rlErr(QStringLiteral("store_failed"), err);
    const QVector<RoadmapStore::SectionRow> &all = *allOpt;

    // The id arrives on the row (ANTS-3817) — it is the handle
    // setSectionSlug() / setSectionSource() take. This was a findSection() per
    // section with a "vanished mid-read" path for the row disappearing between
    // the two queries; one read cannot race itself, so both are gone.
    QHash<QString, qint64> idBySlug;
    QHash<qint64, RoadmapStore::SectionRow> rowById;
    for (const auto &s : all) {
        idBySlug.insert(s.slug, s.sectionId);
        rowById.insert(s.sectionId, s);
    }

    // roadmap-format.md § 3.9's release-designator rule. Case 2 excludes `.`
    // on purpose, so the cases are disjoint: `\.[0-9]` rejects `## 0.70.0`,
    // which a bare startsWith() would claim, and `\.x` takes a patch stream
    // (`## v0.7.x — …`, ANTS-5639). A phase is its designator verbatim, so
    // `P01` claims neither `P1`, `P010` nor `P01.5`.
    const QRegularExpression titleRx(byPhase
        ? QStringLiteral("\\A%1(?!\\w|\\.\\d)").arg(QRegularExpression::escape(designator))
        : QStringLiteral("\\Av?%1\\.%2(?:\\z|[^0-9.]|\\.[0-9]|\\.x(?![\\w.]))")
              .arg(major, minor));
    // A title that also names another minor's patch stream names no single
    // minor: `## 0.5.x and 0.6.x — archived` is a signpost and stays.
    static const QRegularExpression streamRx(
        QStringLiteral("(?<![\\w.])v?(\\d+)\\.(\\d+)\\.x(?![\\w.])"));
    const auto namesAnotherStream = [&](const QString &title) {
        auto it = streamRx.globalMatch(title);
        while (it.hasNext()) {
            const auto m = it.next();
            if (m.captured(1) != major || m.captured(2) != minor) return true;
        }
        return false;
    };

    QVector<int> matched;   // indexes into `all`
    for (int i = 0; i < all.size(); ++i) {
        if (all.at(i).level != 2) continue;
        const QString &title = all.at(i).title;
        // A patch stream (`0.7.x`) is a version idea; a phase title has none.
        if (titleRx.match(title).hasMatch() && (byPhase || !namesAnotherStream(title)))
            matched.append(i);
    }
    if (matched.isEmpty())
        return rlErr(QStringLiteral("section_not_found"),
            QStringLiteral("roadmap_log: no top-level section's title names "
                           "%1 %2").arg(noun, designator));

    // § 3.9: the highest-numbered phase still in the live file always stays;
    // it is where new work is filed.
    if (byPhase
        && highestLivePhase(rowById) == std::pair{archiveName->major, archiveName->minor})
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: %1 is the highest-numbered phase in "
                           "the live roadmap, which stays (§ 3.9)").arg(designator));

    // Every sub-heading moves with its heading (§ 3.9 rotates the heading
    // "and its sub-headings").
    QSet<qint64> candidates;
    for (const int i : std::as_const(matched))
        candidates.unite(rcSubtreeIds(all, i, /*followLinks*/ true));

    ArchiveMove move;
    move.archiveRel    = archiveRel;
    move.slugPrefix    = slugPrefix;
    move.what          = QStringLiteral("rotating %1 %2").arg(noun, designator);
    move.notClosedCode = byPhase ? QStringLiteral("section_not_closed")
                                 : QStringLiteral("minor_not_closed");
    move.notClosedWhat = noun + QLatin1Char(' ') + designator;
    move.op            = QStringLiteral("rotate_minor");
    return rcMoveSectionsToArchive(store, projectId, root, roadmapPath, dryRun,
                                   rowById, idBySlug, candidates, move);
}

// ANTS-6737 — archive_section: roadmap-format.md § 3.9's unversioned
// archive. One closed `##` section that names no version, with its
// descendants, moves to docs/roadmap/unversioned.md through the same move
// rotate_minor makes.
QJsonDocument RemoteControl::cmdRoadmapLogArchiveSection(const QJsonObject &req) {
    const QString slug = req.value(QStringLiteral("section")).toString();
    if (slug.isEmpty())
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: archive_section requires `section`"));
    const QString archiveRel = QStringLiteral("docs/roadmap/")
        + QLatin1String(RoadmapMigrate::kUnversionedArchive);

    QString root, roadmapPath;
    QJsonDocument refusal;
    const auto target =
        roadmapSectionOpTarget(req, &root, &roadmapPath, &refusal);
    if (!target) return refusal;
    RoadmapStore &store    = *target->store;
    const qint64 projectId = target->projectId;

    QString err;
    const auto allOpt = store.listSectionsOrdered(projectId, &err);
    if (!allOpt)
        return rlErr(QStringLiteral("store_failed"), err);
    QHash<QString, qint64> idBySlug;
    QHash<qint64, RoadmapStore::SectionRow> rowById;
    for (const auto &s : *allOpt) {
        idBySlug.insert(s.slug, s.sectionId);
        rowById.insert(s.sectionId, s);
    }
    // ANTS-6791 — one lookup checked against constEnd(), so GCC can see the
    // dereference is safe (it warned -Wnull-dereference on the unchecked form).
    const auto rowIt = rowById.constFind(idBySlug.value(slug, -1));
    if (rowIt == rowById.constEnd())
        return rcSectionNotFound(store, projectId, slug);
    const RoadmapStore::SectionRow &row = *rowIt;

    if (row.level != 2)
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: \"%1\" is not a ## section; a "
                           "sub-section moves with its parent").arg(slug));
    if (row.sourcePath && *row.sourcePath != archiveRel)
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: \"%1\" is already archived in %2")
                .arg(slug, *row.sourcePath));
    // § 3.9 scope: a version, a phase or a fold-in keeps its own rule.
    static const QRegularExpression ownRule(QStringLiteral(
        "(?<![\\w.])v?\\d+\\.\\d+(?![\\w])|\\A(?:P|FP|DS)\\d+\\b"));
    if (ownRule.match(row.title).hasMatch())
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: \"%1\" names a version, phase or "
                           "fold-in block; rotate_minor or § 3.9's rule for "
                           "it applies").arg(row.title));

    const QSet<qint64> candidates =
        rcSubtreeIdsOf(*allOpt, row.sectionId, /*followLinks*/ true);

    ArchiveMove move;
    move.archiveRel    = archiveRel;
    move.slugPrefix    = QLatin1String(RoadmapMigrate::kUnversionedSlugPrefix)
                         + QLatin1Char('-');
    move.what          = QStringLiteral("archiving section \"%1\"").arg(slug);
    move.notClosedCode = QStringLiteral("section_not_closed");
    move.notClosedWhat = QStringLiteral("section \"%1\"").arg(slug);
    move.op            = QStringLiteral("archive_section");
    move.wholeArchive  = true;
    return rcMoveSectionsToArchive(store, projectId, root, roadmapPath,
                                   req.value(QStringLiteral("dry_run")).toBool(),
                                   rowById, idBySlug, candidates, move);
}

// ANTS-4070 § 2.3 — retitle_section. The slug IS recomputed from the new
// title: a section's slug is derived, not round-tripped, so keeping the stored
// one does not keep it stable — it makes the store disagree with what any
// re-import derives.
QJsonDocument RemoteControl::cmdRoadmapLogRetitleSection(const QJsonObject &req) {
    if (!req.contains(QStringLiteral("section")))
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: retitle_section requires `section`"));
    if (!req.contains(QStringLiteral("title")))
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: retitle_section requires `title`"));
    const QString sectionSlug = req.value(QStringLiteral("section")).toString();
    const QString title       = req.value(QStringLiteral("title")).toString();

    if (title.trimmed().isEmpty())
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: `title` must not be empty or "
                           "whitespace-only"));
    if (title.contains(QChar('\n')))
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: `title` is one heading line and must "
                           "not contain a newline"));
    // Emptiness is tested on the SLUG, not only on the title:
    // slugifyHeading() keeps only letters and digits, so `———` is neither
    // empty nor whitespace-only and slugifies to "" — an unaddressable
    // section, in a UNIQUE column where a second one surfaces as store_failed
    // rather than as a caller-side refusal. uniqueSlug() does not save it: an
    // empty base is returned WITHOUT being inserted into `seen`.
    const QString newSlug = RoadmapIndex::slugifyHeading(title);
    if (newSlug.isEmpty())
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: `title` \"%1\" has no letters or digits, "
                           "so it slugifies to the empty string and the section "
                           "would be unaddressable").arg(title));

    QString root, roadmapPath;
    QJsonDocument refusal;
    const auto target =
        roadmapSectionOpTarget(req, &root, &roadmapPath, &refusal);
    if (!target) return refusal;
    RoadmapStore &store    = *target->store;
    const qint64 projectId = target->projectId;
    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();

    QString err;
    const auto sectionId = store.findSection(projectId, sectionSlug, &err);
    if (!sectionId && !err.isEmpty())
        return rlErr(QStringLiteral("store_failed"), err);
    if (!sectionId) return rcSectionNotFound(store, projectId, sectionSlug);
    const auto row = store.readSection(*sectionId, &err);
    if (!row)
        return rlErr(QStringLiteral("store_failed"), err);

    const auto allOpt = store.listSections(projectId, &err);
    if (!allOpt)
        return rlErr(QStringLiteral("store_failed"), err);

    if (newSlug != sectionSlug) {
        // Forward — the new heading slugifies onto a slug another section holds.
        for (const auto &s : *allOpt) {
            if (s.slug == newSlug)
                return rlErr(QStringLiteral("bad_args"),
                    QStringLiteral("roadmap_log: \"%1\" slugifies to \"%2\", which "
                                   "section \"%2\" already holds — a collision is "
                                   "refused, never auto-suffixed")
                        .arg(title, newSlug));
        }
        // Backward — the retitled section is the un-suffixed HEAD of a family
        // another section was disambiguated out of. Retitling it frees the
        // base, so the next import hands it to the sibling, changing the slug
        // of a section this call never touched. Scoped to this section's own
        // family: a condition phrased over "any section anywhere holds a
        // disambiguated slug" would refuse every retitle on any project with
        // one repeated heading.
        if (sectionSlug == RoadmapIndex::slugifyHeading(row->title)) {
            for (const auto &s : *allOpt) {
                if (s.slug == sectionSlug) continue;
                const QString base = RoadmapIndex::slugifyHeading(s.title);
                if (s.slug != base && base == sectionSlug)
                    return rlErr(QStringLiteral("bad_args"),
                        QStringLiteral("roadmap_log: \"%1\" is the un-suffixed head "
                                       "of a family section \"%2\" was "
                                       "disambiguated out of — retitling it frees "
                                       "\"%1\" and the next import would re-derive "
                                       "it for \"%2\"").arg(sectionSlug, s.slug));
            }
        }
    }

    const auto mutate = [&](QString *mErr) -> bool {
        // updateSection() takes the whole tuple and a partial update has no
        // meaning, so every field it does not change is passed back verbatim.
        if (!store.updateSection(*sectionId, title, row->level, row->position,
                                 row->parentId, mErr))
            return false;
        return newSlug == sectionSlug
               || store.setSectionSlug(*sectionId, newSlug, mErr);
    };

    RoadmapRender::Outcome outcome;
    QString writeErr;
    const auto r = RoadmapWrite::commitAndRender(
        store, projectId, root, roadmapPath, dryRun, mutate, &outcome, &writeErr);
    QJsonObject env;
    if (rcRoadmapWriteRefused(env, r, writeErr, outcome))
        return QJsonDocument(env);

    env[QStringLiteral("ok")]   = true;
    env[QStringLiteral("op")]   = QStringLiteral("retitle_section");
    env[QStringLiteral("slug")] = newSlug;
    // So a caller holding the old address learns it moved, rather than
    // discovering it at the next call that fails.
    env[QStringLiteral("previous_slug")] = sectionSlug;
    env[QStringLiteral("title")]         = title;
    rcRoadmapWriteFields(env, outcome, dryRun);   // ANTS-4463
    return QJsonDocument(env);
}

// ANTS-4949 / ANTS-4968 — set_intro and set_preamble.
//
// A section's intro is written once, by the migration or by create_section,
// and on a store-backed project a hand edit to it is discarded by the next
// render. The roadmap's title and preamble are the LIVE file's root intro
// (level 0, empty slug), which no slug-keyed op can address — so it gets its
// own op rather than a magic slug, and a caller who forgets `section` on
// set_intro is refused instead of overwriting the preamble.
//
// Stored verbatim: indentation and blank lines are the author's (ANTS-4965's
// complaint is a render that re-flows them). A heading line would become a
// section on the next import, so set_intro refuses every one and set_preamble
// allows the single `# ` title line only. The format marker needs no care:
// the render prepends it whenever the root intro does not open with one.
//
// ANTS-5373 — "every one" means the levels the import reads as a section,
// `#` to `###`. Migration stores `####` and deeper as intro text, so refusing
// them left set_intro unable to write back the intro it holds. amend_intro
// replaces one unique `old_text` inside the stored intro, so a small edit
// cannot drop the rest, and a dry run echoes the intro it would replace.
QJsonDocument RemoteControl::cmdRoadmapLogSetIntro(const QJsonObject &req,
                                                   bool preamble) {
    // ANTS-5523 — amend_preamble is amend_intro on the root section.
    const QString reqOp = req.value(QStringLiteral("op")).toString();
    const bool amend = reqOp == QStringLiteral("amend_intro")
                    || reqOp == QStringLiteral("amend_preamble");
    const QString opName = amend    ? reqOp
                         : preamble ? QStringLiteral("set_preamble")
                                    : QStringLiteral("set_intro");
    // The live root's slug is the EMPTY string, and a null QString binds as
    // SQL NULL, which matches nothing — hence QStringLiteral("").
    const QString slug =
        preamble ? QStringLiteral("") : req.value(QStringLiteral("section")).toString().trimmed();
    if (!preamble && slug.isEmpty())
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: %1 requires `section`. The "
                           "roadmap's title and preamble are op:\"set_preamble\".")
                .arg(opName));
    if (!req.contains(QStringLiteral("new_text")))
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: %1 requires `new_text` (an empty string "
                           "%2)").arg(opName, amend
                               ? QStringLiteral("deletes the matched text")
                               : QStringLiteral("removes the intro")));
    const QString oldText = req.value(QStringLiteral("old_text")).toString();
    if (amend && oldText.isEmpty())
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: %1 requires `old_text`, the "
                           "exact text to replace inside the stored intro")
                .arg(opName));

    // Normalise and check the text the section will hold. Returns a refusal,
    // or a null document with *intro set. `oneTitle` allows a single `# `
    // line: the preamble's, or an archive file's root intro (ANTS-5608).
    const auto normalise = [&](QString text, bool oneTitle,
                               QString *intro) -> QJsonDocument {
        text.remove(QChar('\r'));
        QStringList lines = text.split(QChar('\n'));
        for (QString &ln : lines) {
            while (!ln.isEmpty() && ln.back().isSpace())
                ln.chop(1);
        }
        while (!lines.isEmpty() && lines.first().isEmpty()) lines.removeFirst();
        while (!lines.isEmpty() && lines.last().isEmpty()) lines.removeLast();

        // The import makes `##` and `###` sections, and a `#` is the title
        // (rlImportHeadingLevels; ANTS-5493: not inside a fence).
        const QVector<int> headingLevels = rlImportHeadingLevels(lines);
        int titles = 0;
        for (int i = 0; i < lines.size(); ++i) {
            const QString &ln = lines.at(i);
            if (headingLevels.at(i) == 0)
                continue;
            if (oneTitle && headingLevels.at(i) == 1 && ++titles == 1)
                continue;
            return rlErr(QStringLiteral("bad_intro"),
                QStringLiteral("roadmap_log: line \"%1\" is a Markdown heading, "
                               "which the next import reads as a new section. %2")
                    .arg(ln, oneTitle
                                 ? QStringLiteral("%1 may hold one `# ` "
                                                  "title line and no other heading "
                                                  "above `####`.")
                                       .arg(preamble
                                                ? QStringLiteral("The preamble")
                                                : QStringLiteral("A file's root intro"))
                                 : QStringLiteral("An intro may hold `####` and "
                                                  "deeper headings, not `#` to "
                                                  "`###`.")));
        }
        *intro = lines.join(QChar('\n'));
        return QJsonDocument();
    };
    QString intro;
    // The preamble's check needs no store row. set_intro's waits for the
    // section row, which says whether one `# ` line is allowed.
    if (!amend && preamble) {
        const QJsonDocument bad = normalise(
            req.value(QStringLiteral("new_text")).toString(), true, &intro);
        if (!bad.isNull()) return bad;
    }

    QString root, roadmapPath;
    QJsonDocument refusal;
    const auto target = roadmapSectionOpTarget(req, &root, &roadmapPath, &refusal);
    if (!target) return refusal;
    RoadmapStore &store    = *target->store;
    const qint64 projectId = target->projectId;
    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();

    QString err;
    const auto sectionId = store.findSection(projectId, slug, &err);
    if (!sectionId && !err.isEmpty())
        return rlErr(QStringLiteral("store_failed"), err);
    // Every registered project has a live root row (checked 2026-09-19): the
    // render always writes the format marker into it, so a re-import finds it.
    if (!sectionId && preamble)
        return rlErr(QStringLiteral("section_not_found"),
            QStringLiteral("roadmap_log: this project's store holds no root "
                           "section, so it has no preamble to replace"));
    if (!sectionId) return rcSectionNotFound(store, projectId, slug);
    const auto row = store.readSection(*sectionId, &err);
    if (!row)
        return rlErr(QStringLiteral("store_failed"), err);
    const QString previous = row->intro;
    // ANTS-5608 — each file's root section (level 0) holds that file's title.
    const bool oneTitle = preamble || row->level == 0;
    if (!amend && !preamble) {
        const QJsonDocument bad = normalise(
            req.value(QStringLiteral("new_text")).toString(), oneTitle, &intro);
        if (!bad.isNull()) return bad;
    }
    if (amend) {
        const int hits = int(previous.count(oldText));
        if (hits != 1)
            return rlErr(hits == 0 ? QStringLiteral("intro_match_not_found")
                                            : QStringLiteral("intro_match_ambiguous"),
                QStringLiteral("roadmap_log: `old_text` occurs %1 times in %2; "
                               "it must occur exactly once")
                    .arg(hits).arg(preamble ? QStringLiteral("the preamble")
                                            : QStringLiteral("section \"%1\"'s intro")
                                                  .arg(slug)));
        QString replaced = previous;
        replaced.replace(oldText, req.value(QStringLiteral("new_text")).toString());
        const QJsonDocument bad = normalise(replaced, oneTitle, &intro);
        if (!bad.isNull()) return bad;
    }

    const auto mutate = [&](QString *mErr) -> bool {
        return store.setSectionIntro(*sectionId, intro, mErr);
    };

    RoadmapRender::Outcome outcome;
    QString writeErr;
    const auto r = RoadmapWrite::commitAndRender(
        store, projectId, root, roadmapPath, dryRun, mutate, &outcome, &writeErr);
    QJsonObject env;
    if (rcRoadmapWriteRefused(env, r, writeErr, outcome))
        return QJsonDocument(env);

    env[QStringLiteral("ok")] = true;
    env[QStringLiteral("op")] = opName;
    if (!preamble)
        env[QStringLiteral("section")] = slug;
    // What was destroyed, as set_body's replaced_body_chars says it.
    // ANTS-5474 — on amend_intro that is the matched `old_text`, not the
    // whole intro: the rest of it is kept.
    env[QStringLiteral("replaced_intro_chars")] =
        amend ? int(oldText.size()) : int(previous.size());
    env[QStringLiteral("intro_chars")]          = int(intro.size());
    // ANTS-5373 — on a preview, the text replaced_intro_chars counts, so a
    // caller can see what the write would remove before making it.
    if (dryRun) env[QStringLiteral("previous_intro")] = previous;
    // ANTS-5378 — tables and narration are separate elements the intro ops
    // leave alone, so say what stayed. A new intro carrying a table beside a
    // stored one would render both, which is the case that was reported.
    if (const auto elems = store.listElements(*sectionId)) {
        QJsonObject kept;
        for (const RoadmapStore::ElementRow &e : *elems)
            if (e.kind != QLatin1String("item"))
                kept[e.kind] = kept.value(e.kind).toInt() + 1;
        if (!kept.isEmpty()) env[QStringLiteral("kept_elements")] = kept;
        const QStringList introLines = intro.split(QChar('\n'));
        const QVector<bool> fenced = MarkdownScan::fenceMask(introLines);
        bool introHasTable = false;
        for (int i = 0; i < introLines.size() && !introHasTable; ++i)
            introHasTable = !fenced.value(i) &&
                            introLines.at(i).trimmed().startsWith(QChar('|'));
        if (introHasTable && kept.contains(QStringLiteral("table"))) {
            QJsonObject warn;
            warn[QStringLiteral("code")]    = QStringLiteral("intro_table_beside_stored_table");
            warn[QStringLiteral("message")] = QStringLiteral(
                "The new intro carries a table, and the section already holds a "
                "stored table this op does not replace, so the render shows "
                "both. Drop the table from the intro; op:\"bundle_row\" appends "
                "rows to the stored one.");
            rlAddWarning(env, warn);
        }
    }
    rcRoadmapWriteFields(env, outcome, dryRun);   // ANTS-4463
    return QJsonDocument(env);
}

QJsonDocument RemoteControl::cmdRoadmapLogSetIntroForTest(const QJsonObject &req,
                                                          bool preamble) {
    return cmdRoadmapLogSetIntro(req, preamble);
}

// ANTS-5615 — set_legend. The legend is a {status: wording} object on the
// project row, rendered after the preamble; it is neither intro text nor an
// element, so no other op reached it. `legend` names the statuses to change:
// each wording replaces that status's line, and an empty string removes it.
// Statuses not named keep their wording.
QJsonDocument RemoteControl::cmdRoadmapLogSetLegend(const QJsonObject &req) {
    static const QStringList kStatuses = rcStatusWords();
    // The migration recognises a legend line by its first word, so a wording
    // that does not open with one would come back as narration on the next
    // import (looksLikeLegendLine in roadmapmigrate.cpp).
    const QRegularExpression &legendLine = RoadmapParse::legendLinePattern();

    const QJsonValue legendArg = req.value(QStringLiteral("legend"));
    if (!legendArg.isObject() || legendArg.toObject().isEmpty())
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: set_legend requires `legend`, an object "
                           "mapping a status (%1) to its wording")
                .arg(kStatuses.join(QStringLiteral(", "))));
    const QJsonObject changes = legendArg.toObject();
    for (auto it = changes.begin(); it != changes.end(); ++it) {
        if (!kStatuses.contains(it.key()))
            return rlErr(QStringLiteral("bad_args"),
                QStringLiteral("roadmap_log: set_legend: unknown status \"%1\"; "
                               "expected one of %2")
                    .arg(it.key(), kStatuses.join(QStringLiteral(", "))));
        if (!it.value().isString())
            return rlErr(QStringLiteral("bad_args"),
                QStringLiteral("roadmap_log: set_legend: the wording for \"%1\" "
                               "must be a string").arg(it.key()));
        const QString w = it.value().toString().trimmed();
        if (w.isEmpty()) continue;   // removes the entry
        if (w.contains(QChar('\n')) || w.size() >= 160 ||
            !legendLine.match(w).hasMatch())
            return rlErr(QStringLiteral("bad_args"),
                QStringLiteral("roadmap_log: set_legend: the wording for \"%1\" "
                               "must be one line under 160 characters opening "
                               "with Done, In progress, Planned, Considered or "
                               "Dropped, or the next import reads it as a note")
                    .arg(it.key()));
    }

    QString root, roadmapPath;
    QJsonDocument refusal;
    const auto target = roadmapSectionOpTarget(req, &root, &roadmapPath, &refusal);
    if (!target) return refusal;
    RoadmapStore &store    = *target->store;
    const qint64 projectId = target->projectId;
    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();

    QString err;
    const auto project = store.readProject(projectId, &err);
    if (!project)
        return rlErr(QStringLiteral("store_failed"), err);
    QJsonObject previous;
    if (!project->legendText.isEmpty()) {
        QJsonParseError perr{};
        const QJsonDocument doc =
            QJsonDocument::fromJson(project->legendText.toUtf8(), &perr);
        if (perr.error != QJsonParseError::NoError || !doc.isObject())
            return rlErr(QStringLiteral("store_failed"),
                QStringLiteral("roadmap_log: the stored legend is not a JSON "
                               "object, so set_legend cannot merge into it"));
        previous = doc.object();
    }
    QJsonObject legend = previous;
    for (auto it = changes.begin(); it != changes.end(); ++it) {
        const QString w = it.value().toString().trimmed();
        if (w.isEmpty()) legend.remove(it.key());
        else             legend[it.key()] = w;
    }

    const auto mutate = [&](QString *mErr) -> bool {
        return store.setLegend(projectId, legend, mErr);
    };
    RoadmapRender::Outcome outcome;
    QString writeErr;
    const auto r = RoadmapWrite::commitAndRender(
        store, projectId, root, roadmapPath, dryRun, mutate, &outcome, &writeErr);
    QJsonObject env;
    if (rcRoadmapWriteRefused(env, r, writeErr, outcome))
        return QJsonDocument(env);

    env[QStringLiteral("ok")]              = true;
    env[QStringLiteral("op")]              = QStringLiteral("set_legend");
    env[QStringLiteral("legend")]          = legend;
    env[QStringLiteral("previous_legend")] = previous;
    rcRoadmapWriteFields(env, outcome, dryRun);   // ANTS-4463
    return QJsonDocument(env);
}

// The index just past the last section in `file` deeper than `level`, walking
// from `from` up to the next section in `file` at `level` or shallower; `from`
// when none is deeper. ANTS-6951 — a section stored in another file is
// skipped, not a stop: each file nests on its own, so it neither ends the run
// nor belongs to it.
int rcdetail::rcPastDeeper(const QVector<RoadmapStore::SectionRow> &rows, int from,
                           const std::optional<QString> &file, int level) {
    int end = from;
    for (int i = from; i < rows.size(); ++i) {
        if (rows.at(i).sourcePath != file) continue;
        if (rows.at(i).level <= level) break;
        end = i + 1;
    }
    return end;
}

// ANTS-4958 — the end of a section's subtree in document order: the section
// itself and every following section of the same file deeper than it lie
// before this index. Nesting is inferred from (level, position), so that is
// exactly what the render would nest under it. Another file's sections inside
// the range are not part of the subtree.
int rcdetail::rcSubtreeEnd(const QVector<RoadmapStore::SectionRow> &ordered, int at) {
    return rcPastDeeper(ordered, at + 1, ordered.at(at).sourcePath, ordered.at(at).level);
}

QSet<qint64> rcdetail::rcSubtreeIds(const QVector<RoadmapStore::SectionRow> &ordered,
                                    int at, bool followLinks) {
    QSet<qint64> out;
    const int end = rcSubtreeEnd(ordered, at);
    for (int j = at; j < end; ++j)
        if (ordered.at(j).sourcePath == ordered.at(at).sourcePath)
            out.insert(ordered.at(j).sectionId);
    // A linked section brings its own positional subtree; repeat until
    // nothing new joins.
    for (bool grew = followLinks; grew;) {
        grew = false;
        for (int i = 0; i < ordered.size(); ++i) {
            const auto &s = ordered.at(i);
            if (s.parentId && out.contains(*s.parentId) && !out.contains(s.sectionId)) {
                out.unite(rcSubtreeIds(ordered, i));
                grew = true;
            }
        }
    }
    return out;
}

QSet<qint64> rcdetail::rcSubtreeIdsOf(const QVector<RoadmapStore::SectionRow> &ordered,
                                      qint64 sectionId, bool followLinks) {
    for (int i = 0; i < ordered.size(); ++i)
        if (ordered.at(i).sectionId == sectionId)
            return rcSubtreeIds(ordered, i, followLinks);
    return {};
}

namespace {

int rcIndexOfSlug(const QVector<RoadmapStore::SectionRow> &ordered, const QString &slug) {
    for (int i = 0; i < ordered.size(); ++i)
        if (ordered.at(i).slug == slug) return i;
    return -1;
}

}  // namespace

// ANTS-4958 — delete_section. Re-sectioning with a move op left the emptied
// source section behind, and nothing could remove it. Refuses while the
// section files an item or has subsections, so it cannot be the destructive
// half of a half-finished move. Its intro and any narration or table go with
// it, and the envelope hands them back.
QJsonDocument RemoteControl::cmdRoadmapLogDeleteSection(const QJsonObject &req) {
    const QString slug = req.value(QStringLiteral("section")).toString().trimmed();
    if (slug.isEmpty())
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: delete_section requires `section`"));

    QString root, roadmapPath;
    QJsonDocument refusal;
    const auto target = roadmapSectionOpTarget(req, &root, &roadmapPath, &refusal);
    if (!target) return refusal;
    RoadmapStore &store    = *target->store;
    const qint64 projectId = target->projectId;

    QString err;
    const auto ordered = store.listSectionsOrdered(projectId, &err);
    if (!ordered)
        return rlErr(QStringLiteral("store_failed"), err);
    const int at = rcIndexOfSlug(*ordered, slug);
    if (at < 0)
        return rcSectionNotFound(store, projectId, slug);
    const RoadmapStore::SectionRow row = ordered->at(at);
    if (rcSubtreeEnd(*ordered, at) > at + 1)
        return rlErr(QStringLiteral("section_has_subsections"),
            QStringLiteral("roadmap_log: section \"%1\" has subsections; delete or "
                           "move them first").arg(slug));

    const auto elements = store.listElements(row.sectionId, &err);
    if (!elements)
        return rlErr(QStringLiteral("store_failed"), err);
    QStringList items;
    QJsonArray removed;
    for (const RoadmapStore::ElementRow &e : *elements) {
        if (e.kind == QLatin1String("item")) {
            // The stored id: itemIdFold is lower-cased.
            const auto item = store.readItem(e.itemPk, &err);
            if (!item)
                return rlErr(QStringLiteral("store_failed"), err);
            items << item->id;
            continue;
        }
        QJsonObject o;
        o[QStringLiteral("kind")]    = e.kind;
        o[QStringLiteral("payload")] = e.payload.value_or(QString());
        removed.append(o);
    }
    if (!items.isEmpty()) {
        QJsonObject env = rlErr(QStringLiteral("section_not_empty"),
            QStringLiteral("roadmap_log: section \"%1\" still files %2 item(s); move "
                           "them with op:\"amend_field\" field:\"section\" first")
                .arg(slug).arg(items.size())).object();
        env[QStringLiteral("item_ids")] = QJsonArray::fromStringList(items.mid(0, 20));
        return QJsonDocument(env);
    }

    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();
    const auto mutate = [&](QString *mErr) -> bool {
        return store.deleteSection(row.sectionId, mErr);
    };
    RoadmapRender::Outcome outcome;
    QString writeErr;
    const auto r = RoadmapWrite::commitAndRender(
        store, projectId, root, roadmapPath, dryRun, mutate, &outcome, &writeErr);
    QJsonObject env;
    if (rcRoadmapWriteRefused(env, r, writeErr, outcome))
        return QJsonDocument(env);
    env[QStringLiteral("ok")]      = true;
    env[QStringLiteral("op")]      = QStringLiteral("delete_section");
    env[QStringLiteral("section")] = slug;
    env[QStringLiteral("removed_intro")]    = row.intro;
    env[QStringLiteral("removed_elements")] = removed;
    rcRoadmapWriteFields(env, outcome, dryRun);   // ANTS-4463
    return QJsonDocument(env);
}

// ANTS-4958 — move_section. Puts a section, with its subsections, after
// `after_section`'s subtree or before `before_section`. The placement rule is
// create_section's (ANTS-4848): after an anchor, sections deeper than the
// moved one are stepped past, so the move never adopts another section's
// children. Positions are re-dealt from the values already in use, so every
// section keeps its relative order apart from the block that moved.
QJsonDocument RemoteControl::cmdRoadmapLogMoveSection(const QJsonObject &req) {
    const QString slug   = req.value(QStringLiteral("section")).toString().trimmed();
    const QString after  = req.value(QStringLiteral("after_section")).toString().trimmed();
    const QString before = req.value(QStringLiteral("before_section")).toString().trimmed();
    if (slug.isEmpty())
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: move_section requires `section`"));
    if (after.isEmpty() == before.isEmpty())
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: move_section takes exactly one of "
                           "`after_section` or `before_section`"));
    const QString anchor = after.isEmpty() ? before : after;

    QString root, roadmapPath;
    QJsonDocument refusal;
    const auto target = roadmapSectionOpTarget(req, &root, &roadmapPath, &refusal);
    if (!target) return refusal;
    RoadmapStore &store    = *target->store;
    const qint64 projectId = target->projectId;

    QString err;
    const auto orderedOpt = store.listSectionsOrdered(projectId, &err);
    if (!orderedOpt)
        return rlErr(QStringLiteral("store_failed"), err);
    const QVector<RoadmapStore::SectionRow> &ordered = *orderedOpt;
    const int at = rcIndexOfSlug(ordered, slug);
    if (at < 0)
        return rcSectionNotFound(store, projectId, slug);
    const int anchorAt = rcIndexOfSlug(ordered, anchor);
    if (anchorAt < 0)
        return rcSectionNotFound(store, projectId, anchor);
    const RoadmapStore::SectionRow &moved = ordered.at(at);
    const int blockEnd = rcSubtreeEnd(ordered, at);
    // The block that moves: the subtree's own-file rows. Another file's rows
    // inside its range stay where they are (ANTS-6951).
    const auto inBlock = [&](int i) {
        return i >= at && i < blockEnd && ordered.at(i).sourcePath == moved.sourcePath;
    };
    if (inBlock(anchorAt))
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: \"%1\" is inside the section being moved")
                .arg(anchor));
    if (ordered.at(anchorAt).sourcePath != moved.sourcePath)
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: \"%1\" is in another roadmap file; "
                           "move_section keeps a section in its own file").arg(anchor));
    if (!before.isEmpty() && ordered.at(anchorAt).level > moved.level)
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: \"%1\" is deeper than \"%2\", so putting "
                           "\"%2\" before it would make it and its later siblings "
                           "subsections of \"%2\"").arg(before, slug));

    // The order with the block taken out, then put back in its new place.
    QVector<RoadmapStore::SectionRow> rest;
    for (int i = 0; i < ordered.size(); ++i)
        if (!inBlock(i)) rest.append(ordered.at(i));
    int insertAt = rcIndexOfSlug(rest, anchor);
    if (!after.isEmpty())
        insertAt = rcPastDeeper(rest, insertAt + 1, moved.sourcePath, moved.level);
    QVector<RoadmapStore::SectionRow> next = rest.mid(0, insertAt);
    for (int i = at; i < blockEnd; ++i)
        if (inBlock(i)) next.append(ordered.at(i));
    const int blockSize = int(next.size()) - insertAt;
    next += rest.mid(insertAt);

    QVector<int> values;
    for (const auto &s : ordered) values.append(s.position);
    std::sort(values.begin(), values.end());
    const bool distinct = std::adjacent_find(values.begin(), values.end()) == values.end();

    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();
    const auto mutate = [&](QString *mErr) -> bool {
        for (int i = 0; i < next.size(); ++i) {
            const auto &s = next.at(i);
            const int pos = distinct ? values.at(i) : values.first() + i;
            // The moved head's parent is re-derived from the new order at
            // render; create_section files a new section the same way.
            const bool head = s.sectionId == moved.sectionId;
            if (pos == s.position && !head)
                continue;
            if (!store.updateSection(s.sectionId, s.title, s.level, pos,
                                     head ? std::nullopt : s.parentId, mErr))
                return false;
        }
        return true;
    };
    RoadmapRender::Outcome outcome;
    QString writeErr;
    const auto r = RoadmapWrite::commitAndRender(
        store, projectId, root, roadmapPath, dryRun, mutate, &outcome, &writeErr);
    QJsonObject env;
    if (rcRoadmapWriteRefused(env, r, writeErr, outcome))
        return QJsonDocument(env);
    env[QStringLiteral("ok")]      = true;
    env[QStringLiteral("op")]      = QStringLiteral("move_section");
    env[QStringLiteral("section")] = slug;
    env[after.isEmpty() ? QStringLiteral("before_section")
                        : QStringLiteral("after_section")] = anchor;
    env[QStringLiteral("sections_moved")] = blockSize;
    rcRoadmapWriteFields(env, outcome, dryRun);   // ANTS-4463
    return QJsonDocument(env);
}

QJsonDocument RemoteControl::cmdRoadmapLogDeleteSectionForTest(const QJsonObject &req) {
    return cmdRoadmapLogDeleteSection(req);
}

QJsonDocument RemoteControl::cmdRoadmapLogMoveSectionForTest(const QJsonObject &req) {
    return cmdRoadmapLogMoveSection(req);
}

// ANTS-4079 § 2.2 — op:"link" / op:"unlink". Every target is resolved and every
// cycle checked BEFORE the transaction opens, so a refusal writes nothing and
// the targets of one call are judged together: an edge earlier in `targets`
// counts toward the cycle a later one would close. The cycle check lives here
// and nowhere else — relateItems() keeps accepting a cycle, as ANTS-3810 INV-2
// requires of the store, and import restores stored rows without it.
QJsonDocument RemoteControl::cmdRoadmapLogLink(const QJsonObject &req) {
    const bool unlink = req.value(QStringLiteral("op")).toString() == QLatin1String("unlink");
    const QString opName = unlink ? QStringLiteral("unlink") : QStringLiteral("link");
    for (const char *key : {"id", "type", "targets"})
        if (!req.contains(QLatin1String(key)))
            return rlErr(QStringLiteral("missing_field"),
                QStringLiteral("roadmap_log: %1 requires `%2`").arg(opName, QLatin1String(key)));
    const QString id   = req.value(QStringLiteral("id")).toString();
    const QString type = req.value(QStringLiteral("type")).toString();
    if (!RoadmapLinks::isAuthored(type))
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: `type` must be splits-from, blocked-by, "
                           "duplicate-of or supersedes; relates-to and specified-by "
                           "come from the body's Dependencies: and Spec: lines"));
    const QJsonArray rawTargets = req.value(QStringLiteral("targets")).toArray();
    QStringList targets;
    for (const auto &v : rawTargets) {
        const QString t = v.toString().trimmed();
        if (t.isEmpty())
            return rlErr(QStringLiteral("bad_args"),
                QStringLiteral("roadmap_log: every `targets` entry must be a non-empty id"));
        if (t.compare(id, Qt::CaseInsensitive) == 0)
            return rlErr(QStringLiteral("bad_args"),
                QStringLiteral("roadmap_log: %1 cannot link to itself").arg(id));
        if (!targets.contains(t, Qt::CaseInsensitive))
            targets << t;
    }
    if (targets.isEmpty())
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: `targets` must be a non-empty array of ids"));

    QString root, roadmapPath;
    QJsonDocument refusal;
    const auto target = roadmapSectionOpTarget(req, &root, &roadmapPath, &refusal);
    if (!target) return refusal;
    RoadmapStore &store    = *target->store;
    const qint64 projectId = target->projectId;
    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();

    QString err;
    const auto srcPk = store.findItem(projectId, id, &err);
    if (!srcPk)
        return rlErr(err.isEmpty() ? QStringLiteral("bullet_not_found")
                                            : QStringLiteral("store_failed"),
            err.isEmpty() ? QStringLiteral("roadmap_log: %1 is not in the store").arg(id) : err);

    struct Edge { QString shown; RoadmapStore::LinkTarget dst; };
    QVector<Edge> todo;
    QStringList unchanged;
    std::optional<QVector<QPair<qint64, qint64>>> edges;
    for (const QString &t : std::as_const(targets)) {
        const auto dst = store.resolveLinkTarget(projectId, t, &err);
        if (!dst && !err.isEmpty())
            return rlErr(QStringLiteral("link_target_not_found"),
                QStringLiteral("roadmap_log: %1").arg(err));
        if (!dst || (!dst->itemPk && dst->projectId == projectId)) {
            QJsonObject env = rlErr(QStringLiteral("link_target_not_found"),
                QStringLiteral("roadmap_log: %1 is not filed in this project, and its "
                               "prefix names no other registered project").arg(t)).object();
            env[QStringLiteral("target")] = t;
            return QJsonDocument(env);
        }
        const auto exists = store.hasRelation(type, *srcPk, *dst, &err);
        if (!exists)
            return rlErr(QStringLiteral("store_failed"), err);
        if (*exists != unlink) {   // link of a present edge, unlink of an absent one
            unchanged << t;
            continue;
        }
        if (!unlink && dst->itemPk) {
            if (!edges) {
                edges = store.edgesOfType(type, &err);
                if (!edges)
                    return rlErr(QStringLiteral("store_failed"), err);
            }
            const QVector<qint64> cycle = RoadmapLinks::cycleThrough(*edges, *srcPk, *dst->itemPk);
            if (!cycle.isEmpty()) {
                QJsonArray ids;
                for (const qint64 pk : cycle) {
                    const auto row = store.readItem(pk, &err);
                    ids.append(row ? row->id : QString::number(pk));
                }
                QJsonObject env = rlErr(QStringLiteral("link_cycle"),
                    QStringLiteral("roadmap_log: %1 %2 %3 would close a %2 cycle")
                        .arg(id, type, t)).object();
                env[QStringLiteral("cycle")] = ids;
                return QJsonDocument(env);
            }
            edges->append({*srcPk, *dst->itemPk});
        }
        todo.append({t, *dst});
    }

    const auto mutate = [&](QString *mErr) -> bool {
        for (const Edge &e : std::as_const(todo)) {
            if (unlink) {
                if (store.unrelate(type, *srcPk, e.dst, mErr) < 0)
                    return false;
            } else if (e.dst.itemPk ? !store.relateItems(type, *srcPk, *e.dst.itemPk, mErr)
                                    : !store.relateCrossProject(type, *srcPk, e.dst.exportSlug,
                                                                e.dst.idFold, mErr)) {
                return false;
            }
        }
        return true;
    };

    RoadmapRender::Outcome outcome;
    QString writeErr;
    const auto r = RoadmapWrite::commitAndRender(
        store, projectId, root, roadmapPath, dryRun, mutate, &outcome, &writeErr);
    QJsonObject env;
    if (rcRoadmapWriteRefused(env, r, writeErr, outcome))
        return QJsonDocument(env);

    QStringList done;
    for (const Edge &e : std::as_const(todo)) done << e.shown;
    env[QStringLiteral("ok")]   = true;
    env[QStringLiteral("op")]   = opName;
    env[QStringLiteral("id")]   = id;
    env[QStringLiteral("type")] = type;
    env[unlink ? QStringLiteral("unlinked") : QStringLiteral("linked")] =
        QJsonArray::fromStringList(done);
    env[QStringLiteral("unchanged")] = QJsonArray::fromStringList(unchanged);
    rcRoadmapWriteFields(env, outcome, dryRun);   // ANTS-4463
    return QJsonDocument(env);
}

// ANTS-5379 — a section's narration and table elements. Contract:
// tests/features/roadmap_log_elements/spec.md. An element is addressed by its
// `position` in the section, the key the store gives it (UNIQUE (section_id,
// position)); list_elements is how a caller learns it.
QJsonDocument RemoteControl::cmdRoadmapLogElement(const QJsonObject &req) {
    const QString op = req.value(QStringLiteral("op")).toString();
    const bool preamble = req.value(QStringLiteral("preamble")).toBool();
    const bool listing  = op == QStringLiteral("list_elements");
    const bool promote  = op == QStringLiteral("promote_element");
    // The live root's slug is the EMPTY string (see cmdRoadmapLogSetIntro).
    const QString slug = preamble
        ? QStringLiteral("")
        : req.value(QStringLiteral("section")).toString().trimmed();
    if (!preamble && slug.isEmpty())
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: %1 requires `section`, or preamble:true "
                           "for the elements under the roadmap's preamble").arg(op));
    if (promote && preamble)
        return rlErr(QStringLiteral("bad_op_combo"),
            QStringLiteral("roadmap_log: promote_element files an item, and items "
                           "belong in a section; name one with `section`"));
    const bool hasPos = req.value(QStringLiteral("element_position")).isDouble();
    const int position = req.value(QStringLiteral("element_position")).toInt(-1);
    if (!listing && (!hasPos || position < 0))
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: %1 requires `element_position`, a non-negative "
                           "integer from op:\"list_elements\"").arg(op));
    if (op == QStringLiteral("amend_element") &&
        !req.value(QStringLiteral("new_text")).isString())
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: amend_element requires `new_text`"));

    QString root, roadmapPath;
    QJsonDocument refusal;
    const auto target = roadmapSectionOpTarget(req, &root, &roadmapPath, &refusal);
    if (!target) return refusal;
    RoadmapStore &store    = *target->store;
    const qint64 projectId = target->projectId;
    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();

    QString err;
    const auto sectionId = store.findSection(projectId, slug, &err);
    if (!sectionId && !err.isEmpty())
        return rlErr(QStringLiteral("store_failed"), err);
    if (!sectionId) return rcSectionNotFound(store, projectId, slug);
    const auto elems = store.listElements(*sectionId, &err);
    if (!elems)
        return rlErr(QStringLiteral("store_failed"), err);

    if (listing) {
        // ANTS-7350 — every position op refuses an item, so a run of items is
        // one row: {position (the first's), kind:"items", count, first, last}.
        // ANTS-7352 — only a run's first and last item are read.
        QJsonArray out;
        const auto idOf = [&](qint64 itemPk) {
            const auto item = store.readItem(itemPk, &err);
            return item ? item->id : QString();   // the fold is lower-cased
        };
        qint64 runLastPk = 0;   // the open run's last item, read when it closes
        const auto closeRun = [&] {
            if (!runLastPk) return;
            QJsonObject run = out.last().toObject();
            run[QStringLiteral("last")] = run.value(QStringLiteral("count")).toInt() == 1
                ? run.value(QStringLiteral("first")).toString() : idOf(runLastPk);
            out.replace(out.size() - 1, run);
            runLastPk = 0;
        };
        for (const RoadmapStore::ElementRow &e : *elems) {
            if (e.kind == QLatin1String("item")) {
                if (runLastPk) {
                    QJsonObject run = out.last().toObject();
                    run[QStringLiteral("count")] = run.value(QStringLiteral("count")).toInt() + 1;
                    out.replace(out.size() - 1, run);
                } else {
                    out.append(QJsonObject{{QStringLiteral("position"), e.position},
                                           {QStringLiteral("kind"), QStringLiteral("items")},
                                           {QStringLiteral("count"), 1},
                                           {QStringLiteral("first"), idOf(e.itemPk)}});
                }
                runLastPk = e.itemPk;
                continue;
            }
            closeRun();
            QJsonObject o;
            o[QStringLiteral("position")] = e.position;
            o[QStringLiteral("kind")]     = e.kind;
            if (e.kind == QLatin1String("narration")) {
                o[QStringLiteral("text")] = e.payload.value_or(QString());
            } else if (e.kind == QLatin1String("table")) {
                const QJsonObject t = QJsonDocument::fromJson(
                    e.payload.value_or(QString()).toUtf8()).object();
                o[QStringLiteral("rows")] = int(t.value(QStringLiteral("rows")).toArray().size());
            }
            out.append(o);
        }
        closeRun();
        QJsonObject env;
        env[QStringLiteral("ok")] = true;
        env[QStringLiteral("op")] = op;
        if (!preamble) env[QStringLiteral("section")] = slug;
        env[QStringLiteral("elements")] = out;
        env[QStringLiteral("count")]    = int(out.size());
        // ANTS-5615 — the status legend renders under the preamble but is
        // not an element, so name it here with the op that reaches it.
        if (preamble) {
            const auto project = store.readProject(projectId, &err);
            if (project && !project->legendText.isEmpty()) {
                env[QStringLiteral("legend")] = QJsonDocument::fromJson(
                    project->legendText.toUtf8()).object();
                env[QStringLiteral("legend_hint")] = QStringLiteral(
                    "The legend is not an element; op:\"set_legend\" changes it.");
            }
        }
        return QJsonDocument(env);
    }

    const RoadmapStore::ElementRow *found = nullptr;
    for (const RoadmapStore::ElementRow &e : *elems)
        if (e.position == position) found = &e;
    if (!found)
        return rlErr(QStringLiteral("element_not_found"),
            QStringLiteral("roadmap_log: section \"%1\" holds no element at position "
                           "%2; op:\"list_elements\" gives the positions")
                .arg(slug).arg(position));
    const QString kind = found->kind;
    const bool narration = kind == QLatin1String("narration");
    const bool allowed = narration ||
        (op == QStringLiteral("delete_element") && kind == QLatin1String("table"));
    if (!allowed)
        return rlErr(QStringLiteral("element_kind_refused"),
            QStringLiteral("roadmap_log: %1 does not take a%2 %3 element%4")
                .arg(op, kind == QLatin1String("item") ? QStringLiteral("n")
                                                       : QString(), kind,
                     kind == QLatin1String("item")
                         ? QStringLiteral("; an item changes through the item ops "
                                          "(flip, amend_body, amend_field)")
                         : QString()));
    const QString previous = found->payload.value_or(QString());

    if (promote) {
        QJsonObject appendReq = req;
        appendReq[QStringLiteral("op")] = QStringLiteral("append");
        appendReq.remove(QStringLiteral("element_position"));
        if (appendReq.value(QStringLiteral("headline")).toString().trimmed().isEmpty()) {
            // The narration's first line, without its list marker.
            static const QRegularExpression kMarker(
                QStringLiteral("^\\s*(?:[-*+]|\\d+[.)])\\s+"));
            QString first = previous.section(QChar('\n'), 0, 0);
            first.remove(kMarker);
            appendReq[QStringLiteral("headline")] = first.trimmed();
        }
        QJsonDocument doc = cmdRoadmapLogAppend(appendReq, position);
        QJsonObject env = doc.object();
        if (env.value(QStringLiteral("ok")).toBool()) {
            env[QStringLiteral("op")]           = op;
            env[QStringLiteral("element_position")] = position;
            env[QStringLiteral("removed_text")] = previous;
        }
        return QJsonDocument(env);
    }

    QString newText;
    if (op == QStringLiteral("amend_element")) {
        newText = req.value(QStringLiteral("new_text")).toString();
        newText.remove(QChar('\r'));
        // A line the next import reads as a section is refused, as set_intro
        // refuses it (rlImportHeadingLevels).
        const QStringList lines = newText.split(QChar('\n'));
        const QVector<int> headingLevels = rlImportHeadingLevels(lines);
        for (int i = 0; i < lines.size(); ++i)
            if (headingLevels.at(i) > 0)
                return rlErr(QStringLiteral("bad_element_text"),
                    QStringLiteral("roadmap_log: line \"%1\" is a Markdown heading, "
                                   "which the next import reads as a new section")
                        .arg(lines.at(i)));
        if (newText.trimmed().isEmpty())
            return rlErr(QStringLiteral("bad_element_text"),
                QStringLiteral("roadmap_log: amend_element's `new_text` is empty; "
                               "op:\"delete_element\" removes an element"));
    }

    const bool del = op == QStringLiteral("delete_element");
    const auto mutate = [&](QString *mErr) -> bool {
        return del ? store.deleteElement(*sectionId, position, mErr)
                   : store.setElementPayload(*sectionId, position, newText, mErr);
    };
    RoadmapRender::Outcome outcome;
    QString writeErr;
    const auto r = RoadmapWrite::commitAndRender(
        store, projectId, root, roadmapPath, dryRun, mutate, &outcome, &writeErr);
    QJsonObject env;
    if (rcRoadmapWriteRefused(env, r, writeErr, outcome))
        return QJsonDocument(env);
    env[QStringLiteral("ok")]       = true;
    env[QStringLiteral("op")]       = op;
    if (!preamble) env[QStringLiteral("section")] = slug;
    env[QStringLiteral("element_position")] = position;
    env[QStringLiteral("kind")]     = kind;
    if (narration) env[del ? QStringLiteral("removed_text")
                           : QStringLiteral("previous_text")] = previous;
    rcRoadmapWriteFields(env, outcome, dryRun);   // ANTS-4463
    return QJsonDocument(env);
}
