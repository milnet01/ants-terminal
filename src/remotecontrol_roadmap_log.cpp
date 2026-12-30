// ANTS-3833 TU 6/31 — roadmap_log write ops on items, single and batched.
// append_batch, flip_batch and the section and element ops live in
// remotecontrol_roadmap_log_batch.cpp.
#include "roadmapparse.h"
#include "remotecontrol.h"
#include "mcprefusal.h"
#include "remotecontrol_internal.h"
#include "roadmapfoldin.h"
#include "roadmapclock.h"   // ANTS-4501 § 2.2 — the injectable "today"
#include "wrapmatch.h"     // ANTS-4550 — the wrapped-match rule
#include "readregion.h"   // ANTS-4556 — the shared section-slug ranker
#include "passheadingwrite.h"   // ANTS-5334 — locating a pass on the store path
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QSet>
#include <algorithm>   // ANTS-4070 — std::sort over the rotation's move set

using namespace rcdetail;  // ANTS-3833

// ---------------------------------------------------------------- ANTS-4501 --
// The date stamps. Spec: docs/specs/ANTS-4501-roadmap-report.md § 2.2.
//
// They live HERE, in the callers, and deliberately not inside
// RoadmapStore::setItemField(): Loader::rebuildElements() reaches that method
// too, so a stamp placed there would date every migrated row to the migration
// day on the next re-run — the `last_modified` rewrite § 5 rejects, and INV-4
// with it. The migration loader is exempt by construction, because it never
// comes through this TU.
//
// Every one reads "today" through RoadmapClock rather than QDate::currentDate()
// so INV-5 and INV-6 can advance the day between two writes; on one real clock
// both writes land on the same date and those clauses pass against exactly the
// build they exist to catch.

void rcdetail::rlAddScrubWarning(QJsonObject &env, const QStringList &names,
                                 int unnamed, const QStringList &fragments,
                                 bool batch) {
    if (names.isEmpty() && unnamed <= 0) return;
    QJsonObject warn;
    warn["code"]    = QStringLiteral("body_scrubbed_tool_xml");
    warn["message"] = batch
        ? QStringLiteral(
              "Stripped leaked tool-call XML from bullet bodies; resend "
              "any named siblings as proper JSON fields if intended. "
              "`removed_fragments` carries what was taken across the "
              "batch — check it here rather than re-reading the bodies.")
        : QStringLiteral(
              "Stripped leaked tool-call XML from body; resend any named "
              "siblings as proper JSON fields if you intended them. "
              "`removed_fragments` carries what was taken — check it here "
              "rather than re-reading the stored body.");
    if (!names.isEmpty()) warn["lost_parameters"] = QJsonArray::fromStringList(names);
    if (unnamed > 0) warn["unnamed_fragments_removed"] = unnamed;
    if (!fragments.isEmpty())
        warn["removed_fragments"] = QJsonArray::fromStringList(fragments);
    rlAddWarning(env, warn);
}

std::optional<QJsonDocument> RemoteControl::rlUnrecognisedFormat(
    const QString &roadmapPath, const QString &markdown, bool parsedNothing,
    const QString &error) {
    const qint64 markdownBytes = markdown.toUtf8().size();
    if (!parsedNothing || markdownBytes <= kRoadmapMinParseableSize)
        return std::nullopt;
    QJsonObject env;
    env["ok"]    = false;
    env["code"]  = QStringLiteral("unrecognised_format");
    env["error"] = !error.isEmpty() ? error : QStringLiteral(
        "roadmap_log: \"%1\" parsed zero bullets from %2 "
        "bytes — format not recognised; cannot safely splice")
            .arg(roadmapPath).arg(markdownBytes);
    env["path"]            = roadmapPath;
    env["bytes"]           = markdownBytes;
    env["hint"]            = kUnrecognisedFormatHint();
    env["expected_format"] = kUnrecognisedFormatExpected();
    return QJsonDocument(env);
}

// The local calendar date, formatted to satisfy the item table's GLOB CHECK.
// Local and not UTC: a user asking "what did I close today?" means their day.
QString rcdetail::rlStampToday() {
    return RoadmapClock::today().toString(QStringLiteral("yyyy-MM-dd"));
}

// `last_modified`, once per op rather than once per column: the value is the
// same date either way, and the column records when the item last changed, not
// how many of its columns moved. Provenance is `store-generated`
// (roadmap-data-model.md § 7.7) — no author supplied this value.
bool rcdetail::rlStampModified(RoadmapStore &store, qint64 itemPk, QString *err) {
    return store.setItemField(itemPk, QStringLiteral("last_modified"),
                              rlStampToday(),
                              QStringLiteral("store-generated"), err);
}

std::optional<rcdetail::ItemPlace> rcdetail::rlFindItemPlace(
        RoadmapStore &store, qint64 projectId, const QString &id, QString *err) {
    err->clear();   // a caller's earlier message would read as a store failure
    const auto pk = store.findItem(projectId, id, err);
    if (!pk)
        return std::nullopt;
    const auto item = store.readItem(*pk, err);
    if (!item)
        return std::nullopt;
    return ItemPlace{*pk, item->sectionId};
}

int rcdetail::rlOpenGapBefore(RoadmapStore &store, qint64 sectionId,
                              qint64 itemPk, int count, QString *err) {
    const auto elements = store.listElements(sectionId, err);
    if (!elements)
        return -1;
    for (const RoadmapStore::ElementRow &e : *elements)
        if (e.itemPk == itemPk)
            return store.shiftElements(sectionId, e.position, count, err)
                       ? e.position : -1;
    *err = QStringLiteral("roadmap_log: the `before_id` item left this section "
                          "during the write; nothing was written");
    return -1;
}

QJsonDocument rcdetail::rlBeforeIdNeedsStore() {
    return QJsonDocument(QJsonObject{
        {QStringLiteral("ok"), false},
        {QStringLiteral("code"), QStringLiteral("unsupported_format")},
        {QStringLiteral("error"), QStringLiteral(
            "roadmap_log: `before_id` works only on a store-migrated roadmap "
            "of id'd bullets, and this one is not; nothing was written. Move "
            "the bullet in ROADMAP.md itself.")}});
}

// Each session runs its own ants-mcpd, so a verb's pre-transaction read can be
// stale by the time BEGIN IMMEDIATE takes the lock. Writing a body built from
// it would silently drop the other session's edit.
bool rcdetail::rlItemUnchanged(RoadmapStore &store, qint64 itemPk,
                               const RoadmapStore::ItemWrite &before,
                               QString *err, QString *code) {
    const auto now = store.readItem(itemPk, err);
    if (!now)
        return false;
    if (now->body == before.body && now->status == before.status &&
        now->headline == before.headline)   // ANTS-7254 — amend_headline's column
        return true;
    if (err)
        *err = QStringLiteral("roadmap_log: %1 changed while this edit was "
                              "being prepared (another session wrote it); "
                              "nothing was written, re-run the edit")
                   .arg(before.id);
    if (code)
        *code = QStringLiteral("item_changed");
    return false;
}

// `shipped` moves ONLY on a transition: set entering `shipped`, cleared leaving
// it. A write to an item that was already shipped and still is moves nothing
// (INV-5) — that is what stops one re-render dating the whole backlog to today,
// after which every throughput figure is wrong in the same direction. A
// reopened item carries no closure date (INV-6).
bool rcdetail::rlStampShipped(RoadmapStore &store, qint64 itemPk,
                           const QString &oldStatus, const QString &newStatus,
                           QString *err) {
    const bool was = oldStatus == QLatin1String("shipped");
    const bool now = newStatus == QLatin1String("shipped");
    if (was == now)
        return true;
    if (now)
        return store.setItemField(itemPk, QStringLiteral("shipped"),
                                  rlStampToday(),
                                  QStringLiteral("store-generated"), err);
    return store.clearItemField(itemPk, QStringLiteral("shipped"),
                                QStringLiteral("store-generated"), err);
}

std::optional<rcdetail::RlFlipLinks>
rcdetail::rlFlipLinks(RoadmapStore &store, qint64 itemPk, const QString &toWord,
                      const QHash<qint64, QString> &pending, QString *err) {
    RlFlipLinks out;
    const bool toShipped = toWord == QLatin1String("shipped");
    if (!toShipped && toWord != QLatin1String("in-progress"))
        return out;
    const auto rows = store.linksFor(itemPk, err);
    if (!rows)
        return std::nullopt;
    for (const auto &r : *rows) {
        // An unfiled far end has no status and is not closed.
        QString status = r.status;
        if (r.farPk && pending.contains(*r.farPk)) {
            status = pending.value(*r.farPk);
            out.pendingRead.insert(*r.farPk);
        }
        const bool closed = status == QLatin1String("shipped") ||
                            status == QLatin1String("dropped");
        if (closed)
            continue;
        if (toShipped && r.reverse && r.type == QLatin1String("splits-from"))
            // The emoji, as the flip envelope's from_status / to_status carry.
            out.openParts.append(QJsonObject{{QStringLiteral("id"), r.id},
                                             {QStringLiteral("status"), rcStatusEmoji(status)}});
        else if (!r.reverse && r.type == QLatin1String("blocked-by"))
            out.openBlockers << r.id;
    }
    return out;
}

namespace {
// Defined with the store-write helpers below; append refuses with it too.
QJsonObject rlSectionNotFound(const RoadmapStore &store, qint64 projectId,
                              const QString &slug);
}  // namespace

// ANTS-7351 — what append's duplicate checks read: each live item's id and
// stored headline, in one query. Those checks compare normalised headlines,
// so rendering every body (bulletsFromStore) bought them nothing. Archive
// sections stay out and unfiled items stay in, as bulletsFromStore(
// includeArchive=false) had them.
std::optional<QVector<RoadmapParse::BulletRecord>>
rcdetail::rlStoreHeadlineRecords(const RoadmapStore &store, qint64 projectId) {
    const auto refs = store.listItems(projectId);
    const auto sections = store.listSectionsOrdered(projectId);
    if (!refs || !sections)
        return std::nullopt;
    QSet<qint64> archived;
    for (const RoadmapStore::SectionRow &s : *sections)
        if (s.sourcePath)
            archived.insert(s.sectionId);
    QVector<RoadmapParse::BulletRecord> out;
    out.reserve(refs->size());
    for (const RoadmapStore::ItemRef &r : *refs) {
        if (archived.contains(r.sectionId))
            continue;
        RoadmapParse::BulletRecord b;
        b.id       = r.id;
        b.headline = r.headline;
        out.append(b);
    }
    return out;
}

namespace {

// ANTS-6238 — what op:append's store and markdown branches share, checked
// before they part.
struct RlAppendInput {
    const QJsonObject &req;
    QString section, status, headline, kind;
    bool    hasBefore = false;
    QString beforeId;
    int     replaceNarrationAt = -1;
    QString stableId;
    QJsonArray sourceWarnings;   // rlCorrectBulletSource()'s
    bool    useStablePrefix = false;
    QString idPrefixArg;
    bool    dryRun = false;
    QString callerCanonical, roadmapPath, counterPath;
};

// ANTS-7838 — whether an item holds counter id `n`, at any padding. nullopt is
// a failed read.
std::optional<bool> rlCounterIdFiled(const RoadmapStore &store, qint64 projectId,
                                     const QString &prefix, qint64 n, QString *error) {
    QString err;
    for (const int width : {1, 2, 3, 4}) {
        if (store.findItem(projectId, RoadmapStore::formatCounterId(prefix, n, width), &err))
            return true;
        if (!err.isEmpty()) {
            if (error) *error = err;
            return std::nullopt;
        }
    }
    return false;
}

// ANTS-3809 § 2.2 — op:append on a store-backed project: allocate from the
// store, write the item, render. The markdown branch is the rest of
// cmdRoadmapLogAppend.
QJsonDocument rlAppendToStore(const RlAppendInput &in, RoadmapStore &store,
                              qint64 projectId,
                              RoadmapSource::RoadmapText &storeText,
                              const QJsonObject &storeRebuilt) {
    const QJsonObject &req = in.req;
    const QString &section = in.section;
    const QString &status = in.status;
    const QString &headline = in.headline;
    const QString &kind = in.kind;
    const bool hasBefore = in.hasBefore;
    const QString &beforeId = in.beforeId;
    const int replaceNarrationAt = in.replaceNarrationAt;
    const QString &stableId = in.stableId;
    const bool useStablePrefix = in.useStablePrefix;
    const QString &idPrefixArg = in.idPrefixArg;
    const bool dryRun = in.dryRun;
    const QString &callerCanonical = in.callerCanonical;
    const QString &roadmapPath = in.roadmapPath;
    const QString &counterPath = in.counterPath;
    QString seamErr;

    // § 2.2 — create_section and bundle_row resolve a SECTION rather
    // than an item, through findSection(); so does append, which files
    // its new item into one.
    const auto sectionId =
        store.findSection(projectId, section, &seamErr);
    if (!sectionId) {
        // ANTS-4591 — rank near-misses here too. ANTS-4556 gave the
        // FILE-backed refusal `candidates[]` + `sections_total`, and
        // this arm — which every migrated project takes — kept a bare
        // message under a different code. So the feature reached the
        // path almost nobody runs, which is the same shape ANTS-4634
        // had to repair for `would_be_id`.
        //
        // A hint, never a resolution: the write still refuses,
        // because guessing which section was meant is how a
        // composed body lands in the wrong one.
        return QJsonDocument(rlSectionNotFound(store, projectId, section));
    }
    qint64 beforePk = 0;
    if (hasBefore) {
        const auto place = rlFindItemPlace(store, projectId, beforeId, &seamErr);
        if (!place && !seamErr.isEmpty())
            return rlErr(QStringLiteral("store_failed"), seamErr);
        if (!place || place->sectionId != *sectionId)
            return rlErr(QStringLiteral("bad_args"),
                QStringLiteral("roadmap_log: `before_id` \"%1\" is not filed "
                               "in section \"%2\"; nothing was written")
                    .arg(rcdetail::sanitiseEcho(beforeId), section));
        beforePk = place->pk;
    }

    // End-of-section position, pinned exactly as bundle_row's create
    // case pins it: element carries UNIQUE (section_id, position) and
    // item rows occupy positions too, so "at the end" left unpinned is a
    // constraint violation rather than a mis-placement.
    const auto elements = store.listElements(*sectionId, &seamErr);
    if (!elements)
        return rlErr(QStringLiteral("store_failed"), seamErr);
    int maxPos = -1;
    for (const RoadmapStore::ElementRow &e : *elements)
        maxPos = std::max(maxPos, e.position);

    // § 2.3 — allocation. `stable_prefix` is untouched by cutover: it
    // takes the caller's id verbatim and consults neither idHighWater()
    // nor raiseIdHighWater(), because a stable string id is not a
    // counter value and seeding a counter from one would corrupt the
    // next counter-project allocation on the same store.
    QString idStr = stableId;
    QString prefix;
    bool prefixGuessed = false;   // ANTS-5353
    qint64 allocated = 0;
    bool restoring = false;       // ANTS-7838
    if (!useStablePrefix) {
        prefix = rlStoreCounterPrefix(store, projectId, idPrefixArg,
                                      storeText, callerCanonical,
                                      &prefixGuessed);
        // ANTS-4631 — the store's own id columns decide this, with
        // no reference to the rendered file. The corpus floor that
        // used to live inside rlStoreIdHighWater() read a documented
        // sample id as an allocation and burned ~5,370 ids.
        const auto floor = rlStoreIdHighWater(store, projectId, prefix, &seamErr);
        if (!floor)
            return rlErr(QStringLiteral("store_failed"), seamErr);
        const qint64 highWater = *floor;
        allocated = highWater + 1;
        if (req.contains(QStringLiteral("id_hint"))) {
            // The rule is the markdown path's, unchanged; only the
            // comparison's right-hand side moves to the floor
            // allocation itself uses.
            const qint64 hint =
                req.value(QStringLiteral("id_hint")).toInteger();
            if (hint < 1)
                return rlErr(QStringLiteral("bad_args"),
                    QStringLiteral("roadmap_log: id_hint must be a whole "
                                   "number of at least 1"));
            if (hint <= highWater) {
                // ANTS-7838 — shipped work whose record was lost may take
                // its own old number back, as commits and specs cite it.
                const auto held = rlCounterIdFiled(store, projectId, prefix, hint, &seamErr);
                if (!held)
                    return rlErr(QStringLiteral("store_failed"), seamErr);
                restoring = !*held && status == QLatin1String("shipped");
                if (!restoring)
                    return rlErr(QStringLiteral("id_taken"),
                        QStringLiteral("roadmap_log: id_hint %1 is at or "
                                       "below the highest existing %2 id "
                                       "(%3) — pick a value > %3 or omit "
                                       "the hint. A lower number is accepted "
                                       "only with status:\"shipped\", and only "
                                       "when no item holds it")
                            .arg(hint).arg(prefix).arg(highWater));
            }
            if (hint - highWater > kIdHintMaxJump)
                return rlErr(QStringLiteral("bad_args"),
                    QStringLiteral("roadmap_log: ") +
                        rlIdHintTooHighMessage(hint, highWater));
            allocated = hint;
        }
        // ANTS-6738 — the width the prefix's ids already use.
        idStr = RoadmapStore::formatCounterId(
            prefix, allocated, store.counterIdWidth(projectId, prefix));
    }

    RoadmapStore::ItemWrite w;
    w.projectId = projectId;
    w.id        = idStr;
    // roadmap-data-model.md § 7.1: `synthesised` is "the model made it
    // … and every id the store allocates after cutover". A caller's
    // `stable_id` is the same kind of thing — `parsed` would claim it
    // matched the grammar in source text, and `quarantined` would file
    // a first-class project id with the junk (ANTS-3761 sorts those
    // last). The column CHECKs exactly these three.
    w.idOrigin  = QStringLiteral("synthesised");
    w.status    = status;
    w.headline  = rcSanitizeBulletField(headline, rlFieldCap(QStringLiteral("headline")));
    w.sectionId = *sectionId;
    // ANTS-5379 — promote_element puts the item where the narration was.
    w.position  = replaceNarrationAt >= 0 ? replaceNarrationAt : maxPos + 1;
    // INV-10 — provenance is per field. `status` and `headline` came
    // from the caller; the five trailer keys and `body` are added by
    // the fill below.
    // ANTS-3838 — `id` is the one field here the caller may not have
    // supplied, so it is the one that branches. roadmap-data-model.md
    // § 7.7 reserves `store-generated` for "the `write
    // (store-populated)` fields of § 4.1", and § 4.1 marks `id`
    // exactly that: a counter / high-water allocation is the store's
    // value, not an author's. Only an `id_strategy:"stable_prefix"`
    // id was genuinely asserted by the caller. Distinct from
    // `idOrigin`, which is `synthesised` on BOTH branches — that
    // records how the id was FORMED, this records who SUPPLIED it.
    w.provenance = QJsonObject{
        {QStringLiteral("id"),
         useStablePrefix ? QStringLiteral("asserted")
                         : QStringLiteral("store-generated")},
        {QStringLiteral("status"),   QStringLiteral("asserted")},
        {QStringLiteral("headline"), QStringLiteral("asserted")},
    };

    // ANTS-4501 § 2.2 — `created` and `last_modified` at insert, on the
    // store-write path only. § 2.2's `shipped` rule is a transition
    // INTO shipped, and an insert whose status IS shipped is that
    // transition: there is no earlier value that was already shipped,
    // so INV-5's re-stamp trap cannot fire here. Left NULL the row
    // would be shipped-with-no-date on the one path where the date is
    // known exactly, and only an opt-in backfill would ever repair it.
    w.created      = rlStampToday();
    w.lastModified = w.created;
    if (w.status == QLatin1String("shipped"))
        w.shipped = w.created;
    w.provenance.insert(QStringLiteral("created"),
                        QStringLiteral("store-generated"));
    w.provenance.insert(QStringLiteral("last_modified"),
                        QStringLiteral("store-generated"));
    if (!w.shipped.isEmpty())
        w.provenance.insert(QStringLiteral("shipped"),
                            QStringLiteral("store-generated"));

    // § 2.5 / § 2.6 — body, the five trailer columns, and the refusal
    // for a column the body would out-vote.
    QStringList scrubbedNames;
    int scrubbedUnnamed = 0;              // ANTS-4572
    QStringList scrubbedFragments;        // ANTS-4938
    QString shadowErr;
    QStringList evNotPath;                // ANTS-4527
    if (!rlFillItemBody(req, w, scrubbedNames, &shadowErr,
                        &scrubbedUnnamed, &evNotPath,
                        &scrubbedFragments))
        return rlErr(QStringLiteral("body_shadowed"),
            QStringLiteral("roadmap_log: %1").arg(shadowErr));

    // ANTS-4426 — the advisory's records, taken from the STORE and not
    // from the file. ANTS-3793 INV-2 makes the store's records equal
    // the rendered file's; rcComputePossibleDuplicates reads only `id`
    // and `headline`, both of which INV-2 covers. Read inside `mutate`
    // before putItem(): after it, the new item would be reported as a
    // duplicate of itself. A read that refuses drops the advisory
    // rather than the append.
    std::optional<QVector<RoadmapParse::BulletRecord>> preWriteBullets;
    // ANTS-6466 — a refusal found inside the transaction, for the
    // envelope; mutate() can return only a bool.
    QString lateCode;
    QString duplicateOf;
    const bool force   = req.value(QStringLiteral("force")).toBool();
    const bool hinted  = req.contains(QStringLiteral("id_hint"));

    const auto mutate = [&](QString *err) -> bool {
        // ANTS-6466 — another session's append can land between the
        // reads above and this transaction (BEGIN IMMEDIATE). So the
        // end position, the counter id and the duplicate check are
        // re-read here, where no other writer can move them.
        if (hasBefore) {
            w.position = rlOpenGapBefore(store, *sectionId, beforePk, 1, err);
            if (w.position < 0)
                return false;
        } else if (replaceNarrationAt < 0) {
            const auto now = store.listElements(*sectionId, err);
            if (!now)
                return false;
            int endPos = -1;
            for (const RoadmapStore::ElementRow &e : *now)
                endPos = std::max(endPos, e.position);
            w.position = endPos + 1;
        }
        if (!useStablePrefix) {
            const auto floor = rlStoreIdHighWater(store, projectId, prefix, err);
            if (!floor)
                return false;
            const qint64 highWater = *floor;
            if (restoring) {
                const auto held = rlCounterIdFiled(store, projectId, prefix, allocated, err);
                if (!held)
                    return false;
                if (*held) {
                    lateCode = QStringLiteral("id_taken");
                    *err = QStringLiteral("roadmap_log: id_hint %1 was taken by "
                                          "another write").arg(allocated);
                    return false;
                }
            } else if (allocated <= highWater) {
                if (hinted) {
                    lateCode = QStringLiteral("id_taken");
                    *err = QStringLiteral(
                        "roadmap_log: id_hint %1 was taken by another "
                        "write; the highest %2 id is now %3")
                        .arg(allocated).arg(prefix).arg(highWater);
                    return false;
                }
                allocated = highWater + 1;
                idStr = RoadmapStore::formatCounterId(
                    prefix, allocated,
                    store.counterIdWidth(projectId, prefix));
                w.id = idStr;
            }
        }
        preWriteBullets = rlStoreHeadlineRecords(store, projectId);   // ANTS-7351
        // ANTS-4487 § 4.5 — an exact duplicate refuses before the write.
        if (preWriteBullets && !force) {
            const QString dupId =
                rcExactDuplicateId(*preWriteBullets, headline);
            if (!dupId.isEmpty()) {
                lateCode    = QStringLiteral("duplicate_item");
                duplicateOf = dupId;
                *err = QStringLiteral(
                    "roadmap_log: the headline exactly matches %1; "
                    "nothing was written. Pass force:true to file it "
                    "anyway").arg(dupId);
                return false;
            }
        }
        // ANTS-5379 — UNIQUE (section_id, position) holds one row per
        // position, so the narration goes before the item arrives.
        if (replaceNarrationAt >= 0 &&
            !store.deleteElement(*sectionId, replaceNarrationAt, err))
            return false;
        if (!store.putItem(w, err))
            return false;
        if (useStablePrefix)
            return true;
        // § 2.3 — record the allocation so the next one cannot reissue
        // it. Advances only upward, so a restored lower id does not lower it.
        return store.raiseIdHighWater(projectId, prefix, allocated, err);
    };

    RoadmapRender::Outcome outcome;
    QString writeErr;
    const auto r = RoadmapWrite::commitAndRender(
        store, projectId, rcProjectRootFor(callerCanonical), roadmapPath, dryRun, mutate,
        &outcome, &writeErr);
    QJsonObject env;
    // ANTS-4593 — under dry_run the row keyed `idStr` is created inside
    // the transaction and rolled back, so the gate can name an id that
    // will exist nowhere. Hand it over so the refusal reports it apart
    // from genuine offenders. Empty on a real write, where it is real.
    if (rcRoadmapWriteRefused(
            env, r, writeErr, outcome,
            dryRun ? QStringList{idStr} : QStringList{})) {
        // ANTS-6466 — applied after the mapper, which knows only the
        // commitAndRender result (the ANTS-4577 pattern).
        if (!lateCode.isEmpty()) {
            env[QStringLiteral("code")]  = lateCode;
            env[QStringLiteral("error")] = writeErr;
        }
        if (!duplicateOf.isEmpty())
            env[QStringLiteral("duplicate_of")] = duplicateOf;
        return QJsonDocument(env);
    }

    env[QStringLiteral("ok")]   = true;
    // ANTS-4634 — a preview reports `would_be_id`, never `id`, for the
    // reason ANTS-4508 gives: a caller reading one field takes the real
    // write's key for a reservation, and nothing is reserved. That
    // rename landed on the MARKDOWN branch only, and every migrated
    // project takes THIS one — so the guard covered the path almost
    // nobody runs while the path everybody runs still emitted `id`.
    // Reported by finbreak and reproduced here against this project.
    env[dryRun ? QStringLiteral("would_be_id")
               : QStringLiteral("id")] = idStr;
    env[QStringLiteral("file")] = QFileInfo(roadmapPath).fileName();
    if (!storeRebuilt.isEmpty())   // ANTS-5638; ANTS-6997 names a preview's apart
        env[dryRun ? QStringLiteral("would_rebuild_store")
                   : QStringLiteral("store_rebuilt")] = storeRebuilt;
    // No `line` / `bytes_written`: a store has no lines (ANTS-3793
    // INV-2's declared field difference) and the render decides placement.
    //
    // ANTS-4141 part 2 / ANTS-4635 — refresh the derived counter cache; see
    // rcRoadmapReconcileCounterCache() in remotecontrol_internal.h.
    if (!dryRun && !useStablePrefix)
        rcRoadmapReconcileCounterCache(env, counterPath, allocated);
    rcRoadmapWriteFields(env, outcome, dryRun);   // ANTS-4463
    // ANTS-2043 — the near-duplicate advisory, kept: the records are
    // the store's own items, read BEFORE the write so the new bullet
    // cannot match itself (ANTS-4426).
    if (preWriteBullets) {
        const QJsonArray possibleDuplicates =
            rcComputePossibleDuplicates(*preWriteBullets, headline);
        if (!possibleDuplicates.isEmpty())
            env[QStringLiteral("possible_duplicates")] =
                possibleDuplicates;
    }
    rlAddScrubWarning(env, scrubbedNames, scrubbedUnnamed,
                      scrubbedFragments, /*batch=*/false);
    // ANTS-4527
    if (const QJsonObject ev = rlEvidenceAdvisory(evNotPath); !ev.isEmpty())
        rlAddWarning(env, ev);
    if (const QJsonObject rk = rlReviewKindAdvisory(kind); !rk.isEmpty())
        rlAddWarning(env, rk);
    for (const auto &warning : in.sourceWarnings)
        rlAddWarning(env, warning.toObject());
    if (prefixGuessed)                              // ANTS-5353
        rlAddWarning(env, rlGuessedPrefixAdvisory(prefix));
    if (rcReturnHeadlineOnly(req))
        env[QStringLiteral("post_bullets")] =
            QJsonArray{ rcCompactBullet(idStr, status, headline) };
    return QJsonDocument(env);
}

}  // namespace

namespace rcdetail {

QJsonObject rlSectionSlugRefusal(const QVector<RoadmapIndex::Section> &index,
                                 const QString &what, const QString &given) {
    // Sanitise the echo as cmdRoadmapQuery does, so we don't reflect
    // arbitrary bytes through the response.
    const QString verbatim = sanitiseEcho(given);
    // ANTS-1524 — bad_case parity with cmdRoadmapQuery so a caller that
    // case-mangled the slug gets a loud refusal with the canonical form
    // instead of a silent-miss bad_section.
    const QString givenCi = given.toLower();
    for (const auto &s : index) {
        if (s.slug.toLower() == givenCi && s.slug != given) {
            QJsonObject env;
            env["ok"]             = false;
            env["code"]           = QStringLiteral("bad_case");
            env["error"]          = QStringLiteral(
                "roadmap_log: %1 slug case mismatch: \"%2\" — "
                "did you mean \"%3\"?").arg(what, verbatim, s.slug);
            env["canonical_slug"] = s.slug;
            return env;
        }
    }
    // ANTS-4556 — a bad_section that offers nothing discards the body the
    // caller just composed and leaves one route: a section_index call
    // answering every slug. Three sibling refusals already rank near-misses
    // (read_region section mode on both section_ambiguous and
    // section_not_found; apply_edits on not_found and ambiguous), so this
    // verb was the outlier rather than the precedent. Ranked by the SHARED
    // ranker, never a second copy of it.
    //
    // A hint, never a resolution: the write still refuses. Guessing which
    // section the caller meant is how a 2.4 KB body lands in the wrong one.
    QStringList slugs;
    slugs.reserve(index.size());
    for (const auto &s : index) slugs << s.slug;
    QJsonObject env;
    env["ok"]         = false;
    env["code"]       = QStringLiteral("bad_section");
    env["error"]      = QStringLiteral("roadmap_log: unknown %1 slug \"%2\"")
                            .arg(what, verbatim);
    env["candidates"] = QJsonArray::fromStringList(
        ReadRegion::rankSectionCandidates(given, slugs));
    env["sections_total"] = index.size();
    return env;
}

QJsonDocument rlAppendErr(const QString &code, const QString &message) {
    QJsonObject env = mcp::refusal(code, message);
    if (code == QStringLiteral("missing_field") ||
        code == QStringLiteral("no_roadmap")) {
        QJsonObject ex;
        ex[QStringLiteral("op")]         = QStringLiteral("append");
        ex[QStringLiteral("caller_cwd")] = QStringLiteral("<your $PWD>");
        ex[QStringLiteral("section")]    = QStringLiteral("<roadmap H2/H3 slug>");
        ex[QStringLiteral("status")]     = QStringLiteral("planned");
        ex[QStringLiteral("headline")]   = QStringLiteral("<one-line bullet headline>");
        ex[QStringLiteral("kind")]       = QStringLiteral("implement");
        ex[QStringLiteral("source")]     = QStringLiteral("<origin tag>");
        env[QStringLiteral("example")] = ex;
    }
    return QJsonDocument(env);
}

QJsonDocument rlMatchErr(const QString &code, const QString &message, int matched) {
    QJsonObject env = mcp::refusal(code, message);
    env[QStringLiteral("matched")] = matched;
    return QJsonDocument(env);
}

QJsonDocument rlMatchErr(const QString &code, const QString &message, int matched,
                         const QJsonArray &suggestions) {
    QJsonObject env = rlMatchErr(code, message, matched).object();
    env[QStringLiteral("suggestions")] = suggestions;
    return QJsonDocument(env);
}

}  // namespace rcdetail

std::optional<qint64> RemoteControl::rlTakenIdFloor(
        const QVector<RoadmapParse::BulletRecord> &bullets, const QString &prefix,
        const QString &counterPath, const QString &projectRoot, QString *error) const {
    qint64 highest = std::max(rlMaxExistingIdForPrefix(bullets, prefix),
        RoadmapFoldIn::corpusHighWater(QFileInfo(counterPath).absolutePath(), prefix));
    // ANTS-4493 — the STORE's high-water too. A project MIGRATED but not
    // SERVED from the store reaches the markdown path: roadmapWriteTarget()
    // resolves through migratedProject(), which returns nullopt for every
    // dialect but ants-v1. The ids its migration SYNTHESISED live in the store
    // and in no file, so neither term above sees them, and the next append
    // reissued one silently with ok:true.
    //
    // readProjectByRoot(), NOT migratedProject(): the question is whether the
    // store holds ids for this ROOT, whatever dialect the file is in.
    //
    // A store that will not open is not the verb's failure: refusing an append
    // because an unrelated store is unreadable would be a regression.
    if (RoadmapStore *store = roadmapStoreOrNull(nullptr, nullptr)) {
        QString storeErr;
        if (const auto row = store->readProjectByRoot(projectRoot, &storeErr)) {
            // ANTS-5639 — allocationFloor(), not idHighWater(): the row alone
            // misses a stored id that no append raised it to.
            QString hwErr;
            highest = std::max(highest, store->allocationFloor(row->projectId, prefix, &hwErr));
            if (!hwErr.isEmpty()) {
                if (error)
                    *error = hwErr;
                return std::nullopt;
            }
        }
    }
    return highest;
}

// ANTS-1424 — append path, split out of cmdRoadmapLog (ANTS-1433) so a
// test can drive it without the m_main guard. op-dispatch + m_main
// guard stay in cmdRoadmapLog; everything from field validation onward
// lives here.
QJsonDocument RemoteControl::cmdRoadmapLogAppend(const QJsonObject &sentReq,
                                                 int replaceNarrationAt) {
    // ANTS-8038 — an old review name in `source` is corrected first, so every
    // step below, both backends included, sees the corrected request. The
    // pass-headings route takes the request as sent: it stores no source.
    QJsonObject req = sentReq;
    const QJsonArray sourceWarnings = rlCorrectBulletSource(req);
    // Every refusal here goes through rlAppendErr, so missing_field and
    // no_roadmap carry the example call.
    const auto rlErr = rlAppendErr;

    // ANTS-1424-INV-6: caller_cwd and section are checked before any IO.
    // status, headline, kind and source are checked after the
    // pass-headings probe reads the roadmap. (The token is a test anchor.)
    const QString callerRaw =
        req.value(QStringLiteral("caller_cwd")).toString();
    const QString section =
        req.value(QStringLiteral("section")).toString();
    QString status =
        req.value(QStringLiteral("status")).toString();
    const QString headline =
        req.value(QStringLiteral("headline")).toString();
    const QString kind =
        req.value(QStringLiteral("kind")).toString();
    const QString source =
        req.value(QStringLiteral("source")).toString();

    if (callerRaw.isEmpty()) {
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: caller_cwd is required"));
    }
    if (section.isEmpty()) {
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: section is required"));
    }

    // ANTS-4377 — `note` belongs to op:"flip"/"annotate"; op:"append" takes
    // `body`. Both are top-level optional strings on one verb differing only
    // by which op consumes them, and the unused one was DISCARDED IN SILENCE.
    // A caller who sent 2.3 KB of body prose as `note` got ok:true with a
    // plausible bytes_written — the headline, Kind and Source lines are real
    // bytes — and a bullet with no body at all, which is where the
    // measurement, the reasoning and the blockers live. They caught it only
    // because the byte count looked small; a shorter note passes unnoticed.
    // Refuse rather than discard: the verb already uses bad_op_combo for
    // other op/argument mismatches. Placed ahead of the pass-headings route
    // so it holds on both dialects.
    if (req.contains(QStringLiteral("note"))) {
        return rlErr(QStringLiteral("bad_op_combo"),
            QStringLiteral("roadmap_log: `note` is the parameter for "
                           "op:\"flip\" / op:\"annotate\" — op:\"append\" "
                           "takes `body`. Nothing was written; re-send with "
                           "`body`."));
    }
    // ANTS-6828 — file the new item directly before this one.
    const bool hasBefore = req.contains(QStringLiteral("before_id"));
    const QString beforeId = req.value(QStringLiteral("before_id")).toString().trimmed();
    if (hasBefore && beforeId.isEmpty())
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: `before_id` must name an item id"));
    if (hasBefore && replaceNarrationAt >= 0)
        return rlErr(QStringLiteral("bad_op_combo"),
            QStringLiteral("roadmap_log: promote_element files the item where "
                           "the narration was; it takes no `before_id`"));

    // ANTS-2126 — pass-headings roadmaps route to the heading-format
    // writer here, BEFORE the GFM status/kind/source validation +
    // counter allocation below: pass append ignores kind/source,
    // validates status/pass itself (INV-3 bad_args), and never touches
    // .roadmap-counter (INV-10). ANTS-6237 — the one read of the roadmap
    // serves this probe and every step below; a refusal from it waits until
    // after the field checks. The store rebuild below never writes the file
    // (ANTS-4482), so the read stays current.
    const RlRoadmapFile located = rlLocateRoadmap(callerRaw);
    if (located.ok() && rlIsPassHeadings(located.markdown, located.callerCanonical)) {   // ANTS-3771
        const QString &cc = located.callerCanonical;
        const QString &rp = located.roadmapPath;
        const QString &md = located.markdown;
        if (hasBefore)
            return rlBeforeIdNeedsStore();
        // ANTS-5641 — a store-served pass project appends through the store;
        // the file writer would write behind it.
        QJsonDocument refusal;
        const auto target = writeTargetOrRefusal(cc, md, &refusal);
        if (!refusal.isNull())
            return refusal;
        if (target)
            return rlPassStoreAppend(sentReq, /*batch=*/false, *target->store,
                                     target->projectId, cc, rp, md);
        return cmdRoadmapLogPassAppend(sentReq, rp, md);
    }

    // ANTS-8039 — before the counter is touched.
    QString priorityCode;
    if (const QString why = rlTakeBulletPriority(req, &priorityCode); !why.isEmpty())
        return rlErr(priorityCode, QStringLiteral("roadmap_log: %1").arg(why));

    if (status.isEmpty()) {
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: status is required"));
    }
    if (headline.isEmpty()) {
        return rlErr(QStringLiteral("headline_empty"),
            QStringLiteral("roadmap_log: headline must not be empty"));
    }
    if (kind.isEmpty()) {
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: kind is required"));
    }
    if (source.isEmpty()) {
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: source is required"));
    }

    // ANTS-1424-INV-5: status → emoji map. Word form is the wire
    // contract; the verb writes the emoji. The map is RoadmapParse::kStatuses.
    // ANTS-7910: the emoji is accepted as an alias, as roadmap_query's filter
    // and op:"flip" accept it; everything below sees the word.
    QString statusEmoji, statusWord;
    if (!rcResolveStatus(status, &statusEmoji, &statusWord)) {
        return rlErr(QStringLiteral("bad_status"),
            QStringLiteral("roadmap_log: unknown status \"%1\" — expected %2")
                .arg(rcdetail::sanitiseEcho(status),
                     rcStatusWords().join(QStringLiteral(" / "))));
    }
    status = statusWord;

    // ANTS-1424 — kind enum check, against the one canonical list
    // (RoadmapParse::canonicalKinds) that amend_field also uses.
    if (!RoadmapParse::canonicalKinds().contains(kind)) {
        return rlErr(QStringLiteral("bad_kind"),
            QStringLiteral("roadmap_log: unknown kind \"%1\" — see "
                           "docs/standards/roadmap-format.md § 3.5.3 "
                           "for recognised values").arg(rcdetail::sanitiseEcho(kind)));
    }
    if (const QString why = rlBulletFieldOverCap(req); !why.isEmpty())
        return rlErr(QStringLiteral("too_large"), QStringLiteral("roadmap_log: %1").arg(why));

    if (!located.ok())
        return rlErr(located.code, located.error);
    const QString &callerCanonical = located.callerCanonical;
    // ANTS-4882 — from a subdirectory this is an ancestor of callerCanonical,
    // and the store floor below has to ask by it or match nothing.
    const QString &projectRootDir = located.projectRootDir;
    const QString &roadmapPath = located.roadmapPath;

    // Counter path next to the RESOLVED ROADMAP.md. ANTS-3350 — when
    // caller_cwd is a subdirectory, findRoadmapUnder resolved the roadmap in a
    // parent; the counter lives beside it, not under caller_cwd.
    const QString counterPath =
        RoadmapFoldIn::counterPathIn(QFileInfo(roadmapPath).absolutePath());

    // ANTS-1905 — id_strategy switch. Default "counter" (back-compat
    // ANTS-NNNN allocator). "stable_prefix" lets a project that uses
    // stable string IDs (Sh4, Ts20-FL1, MT8) drive op:append by passing
    // the new id explicitly via `stable_id` instead of bumping
    // .roadmap-counter. Unknown values refuse with bad_args.
    QString idStrategy =
        req.value(QStringLiteral("id_strategy")).toString();
    if (!idStrategy.isEmpty() &&
        idStrategy != QStringLiteral("counter") &&
        idStrategy != QStringLiteral("stable_prefix")) {
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: id_strategy must be "
                           "\"counter\" or \"stable_prefix\""));
    }

    // ANTS-2076 — explicit counter-ID prefix override (counter strategy
    // only; ignored under stable_prefix where stable_id carries the full
    // id). Validated here; resolution precedence (id_prefix > sniffed >
    // project-dir default) lives in rlResolveCounterPrefix.
    const QString idPrefixArg =
        req.value(QStringLiteral("id_prefix")).toString();
    if (const auto bad = rlValidateIdPrefix(idPrefixArg, QStringLiteral("id_prefix")))
        return *bad;
    const bool dryRun =
        req.value(QStringLiteral("dry_run")).toBool();

    // ANTS-4849 — shared shape; see remotecontrol_internal.h.
    const QRegularExpression &kStableIdShape = rcdetail::rlStableIdShape();

    // ANTS-1905 — explicit stable_prefix strategy: validate stable_id and skip
    // the counter machinery. Works regardless of whether .roadmap-counter
    // exists (a project that USES the counter for some bullets and stable IDs
    // for others is pathological but the verb stays predictable: it honours
    // whichever strategy the caller named).
    //
    // ANTS-3809 hoisted this out of the counter block below so the store path
    // shares it. Behaviour-identical: under this strategy the counter file was
    // never opened either way, and nothing between here and its old home did
    // any IO.
    QString stableId;
    const bool useStablePrefix =
        (idStrategy == QStringLiteral("stable_prefix"));
    if (useStablePrefix) {
        stableId = req.value(QStringLiteral("stable_id")).toString();
        if (stableId.isEmpty()) {
            return rlErr(QStringLiteral("missing_field"),
                QStringLiteral("roadmap_log: id_strategy="
                               "\"stable_prefix\" requires "
                               "`stable_id` (the full ID string, "
                               "e.g. \"Ts20-SP6\")"));
        }
        if (!kStableIdShape.match(stableId).hasMatch()) {
            return rlErr(QStringLiteral("bad_args"),
                QStringLiteral("roadmap_log: stable_id \"%1\" "
                               "does not match the stable-prefix "
                               "shape: it must contain a letter (a bare "
                               "number is indistinguishable from a counter "
                               "ID). A leading digit is fine — 3D_E-0682")
                    .arg(rcdetail::sanitiseEcho(stableId)));
        }
        QString declCode;   // ANTS-3771 § 2.3 — rlDeclaredIdRefusal()'s doc
        const QString declMsg = rcdetail::rlDeclaredIdRefusal(
            stableId, rlDecl(callerCanonical), &declCode);
        if (!declMsg.isEmpty())
            return rlErr(declCode, QStringLiteral("roadmap_log: ") + declMsg);
    }

    // ANTS-3809 § 2.2 — the store path, AHEAD of the counter machinery below.
    // § 2.3 allocates from the store and leaves .roadmap-counter alone; the
    // block below would otherwise auto-create, seed or refuse on a counter file
    // a migrated project does not allocate from. The extra read is the one the
    // pass-headings gate above already pays, for the same reason and at the
    // same low frequency.
    {
        // ANTS-3863 § 1 — the near-miss site. This text has exactly ONE other
        // consumer, rlStoreCounterPrefix()'s last fallback below, which fires
        // only after an explicit id_prefix and the store's own idPrefixFor()
        // have both come up empty — and a migrated project normally has a
        // stored prefix. So the provider moves the body read onto that rare
        // fallback instead of paying 3 MiB for it at the top of the block.
        // openFailed() forces the open, which is what keeps this refusal here.
        //
        // ANTS-5638 — a machine with no store row for a store-rendered roadmap
        // rebuilds the store first, so the allocation below floors on the
        // header mark rather than on the files' ids alone. A refusal later in
        // this block does not echo the rebuild; the rebuilt store stands.
        // ANTS-6997 — a dry run rebuilds into `preview` and previews from it.
        QJsonObject storeRebuilt;
        RoadmapRebuildPreview preview;
        if (auto rb = roadmapRebuildIfAbsent(callerCanonical, roadmapPath,
                                             dryRun ? &preview : nullptr)) {
            if (!rb->value(QStringLiteral("ok")).toBool())
                return QJsonDocument(*rb);
            rb->remove(QStringLiteral("ok"));
            storeRebuilt = *rb;
        }
        auto storeText = RoadmapSource::RoadmapText::fromFile(roadmapPath);
        if (storeText.openFailed()) {
            return rlErr(QStringLiteral("roadmap_read_failed"),
                QStringLiteral("roadmap_log: could not read \"%1\"")
                    .arg(roadmapPath));
        }

        QJsonDocument refusal;
        const auto target = writeTargetOrRefusal(callerCanonical, storeText, &refusal);
        if (!refusal.isNull())
            return refusal;
        if (target || preview.store) {
            const RlAppendInput in{
                .req = req, .section = section, .status = status,
                .headline = headline, .kind = kind,
                .hasBefore = hasBefore, .beforeId = beforeId,
                .replaceNarrationAt = replaceNarrationAt, .stableId = stableId,
                .sourceWarnings = sourceWarnings,
                .useStablePrefix = useStablePrefix, .idPrefixArg = idPrefixArg,
                .dryRun = dryRun, .callerCanonical = callerCanonical,
                .roadmapPath = roadmapPath, .counterPath = counterPath};
            return preview.store
                ? rlAppendToStore(in, *preview.store, preview.projectId, storeText, storeRebuilt)
                : rlAppendToStore(in, *target->store, target->projectId, storeText, storeRebuilt);
        }
    }
    if (hasBefore)
        return rlBeforeIdNeedsStore();

    // ANTS-1424-INV-3 — counter allocation. Reads the high-water
    // mark; honours id_hint if present (must be > counter); writes
    // the bumped value back atomically.
    //
    // ANTS-1877 — rlIdCounter refuses an unreadable, non-numeric or empty
    // counter and rebuilds an absent one; an absent counter on a
    // stable-string-id project is diagnosed first.
    // ANTS-1905 — stable_prefix path skips the counter entirely (validated and
    // decided above).
    qint64 counter = 0;
    qint64 newId = 0;
    if (!useStablePrefix) {
        const RlCounter read = rlReadCounter(counterPath);
        if (read.state == RlCounter::State::Missing) {
            const QString stablePrefix =
                rlDetectStablePrefixId(located.markdown, rlDecl(callerCanonical));
            if (!stablePrefix.isEmpty()) {
                // ANTS-1905 — surface the new escape hatch as the
                // recommended fix; back-compat callers branching
                // on `code:stable_prefix_unsupported` still match
                // (the code is unchanged), but the hint now points
                // at the working path.
                QJsonObject env;
                env["ok"]    = false;
                env["code"]  = QStringLiteral(
                    "stable_prefix_unsupported");
                env["error"] = QStringLiteral(
                    "roadmap_log op:append needs "
                    ".roadmap-counter; this project uses "
                    "stable-string IDs (e.g. \"%1\"). Pass "
                    "id_strategy:\"stable_prefix\" + "
                    "stable_id:\"<your-id>\" to bypass the "
                    "counter (ANTS-1905).")
                        .arg(stablePrefix);
                env["detected_prefix_example"] = stablePrefix;
                env["hint"] = QStringLiteral(
                    "Re-call with id_strategy:\"stable_prefix\" "
                    "and stable_id:\"%1\" (or your own "
                    "project-shaped id); the verb writes the "
                    "bullet without touching .roadmap-counter.")
                        .arg(stablePrefix);
                env["follow_up"] = QStringLiteral("ANTS-1905");
                return QJsonDocument(env);
            }
        }
        if (auto refused = rlIdCounter(read, counterPath, located.markdown,
                                       rlDecl(callerCanonical), dryRun, &counter))
            return *refused;
        // ANTS-5457 — also for a dry run's in-memory seed, so its id
        // matches the real append's.
        newId = counter + 1;
        if (req.contains(QStringLiteral("id_hint"))) {
            const qint64 hint =
                req.value(QStringLiteral("id_hint")).toInteger();
            if (hint <= counter) {
                return rlErr(QStringLiteral("id_taken"),
                    QStringLiteral("roadmap_log: id_hint %1 is at "
                                   "or below current counter %2 — "
                                   "pick a value > counter or omit "
                                   "the hint")
                        .arg(hint).arg(counter));
            }
            newId = hint;
        }
    }

    // ROADMAP.md for section lookup + body splice.
    const QString &markdown = located.markdown;

    // ANTS-1429 — refuse to splice into a file we can't parse.
    const auto preflightBullets = rlParse(markdown, callerCanonical);
    if (auto refusal = rlUnrecognisedFormat(roadmapPath, markdown,
                                            preflightBullets.isEmpty()))
        return *refusal;
    // ANTS-2126 — a pass-headings roadmap was already routed to
    // cmdRoadmapLogPassAppend by the early gate above (before counter
    // allocation), so by here the roadmap is GFM / ants-v1.

    // ANTS-1424-INV-4 — locate the named section via RoadmapIndex.
    const auto index = RoadmapIndex::buildIndex(markdown);
    const auto *sec = RoadmapIndex::findBySlug(index, section);
    if (!sec)
        return QJsonDocument(rcdetail::rlSectionSlugRefusal(
            index, QStringLiteral("section"), section));

    // ANTS-2055 — refuse an append into a parent section that has
    // subsections; splicing at sec.lineEnd would orphan the bullet past
    // the last child heading (where roadmap_query mis-attributes it).
    {
        const QStringList childSlugs = rcSectionChildSlugs(index, *sec);
        if (!childSlugs.isEmpty()) {
            return rcSectionHasSubsectionsRefusal(sec->slug, childSlugs);
        }
    }

    // Construct the bullet via the shared helper (ANTS-1879 INV-10 —
    // extracted so cmdRoadmapLogAppendBatch can format each bullet
    // through the same code path). ANTS-1905 — under stable_prefix
    // strategy the id is the caller-supplied stable_id, not an
    // ANTS-NNNN string allocated from .roadmap-counter.
    QString idStr;
    bool counterReconciled = false;   // ANTS-2179 — counter lagged the file
    qint64 counterAdvancedPast = 0;   // ANTS-4493 — the occupied high-water
    QString guessedPrefix;            // ANTS-5353 — set when taken from the folder
    if (useStablePrefix) {
        idStr = stableId;
    } else {
        // ANTS-2054 / ANTS-2076 — render the project's own counter
        // prefix. Precedence: explicit id_prefix > prefix sniffed from
        // existing IDs > project-dir default (DOOM_Ants → "DOOM"). No
        // longer falls back to a hardcoded "ANTS" for a fresh / id-less
        // roadmap.
        bool prefixGuessed = false;
        const QString pfx = rlResolveCounterPrefix(idPrefixArg, markdown,
                                                   callerCanonical, &prefixGuessed);
        if (prefixGuessed) guessedPrefix = pfx;
        // ANTS-2179 — reconcile newId against the file's true max id for
        // this prefix so a stale .roadmap-counter can't reissue a live id.
        // preflightBullets is already in hand, so the scan is free.
        // ANTS-3450 — also floor to ids that have migrated OUT of ROADMAP.md
        // (shipped → CHANGELOG, closed minors → docs/roadmap/*.md); with the
        // counter now an untracked cache, this committed-corpus floor is what
        // keeps a recovered/absent counter from reissuing a shipped id.
        QString floorErr;
        const auto taken = rlTakenIdFloor(preflightBullets, pfx, counterPath,
                                          projectRootDir, &floorErr);
        if (!taken)
            return rlErr(QStringLiteral("store_failed"), floorErr);
        const qint64 occupiedHighWater = *taken;
        if (req.contains(QStringLiteral("id_hint"))) {
            // An explicit hint already cleared the counter (above); also
            // refuse when it collides with a live id the lagging counter
            // never knew about (id_hint at or below the occupied high-water).
            if (newId <= occupiedHighWater) {
                return rlErr(QStringLiteral("id_taken"),
                    // ANTS-6641 — the floor spans more than this file.
                    QStringLiteral("roadmap_log: id_hint %1 is at or below "
                                   "the highest %2-NNNN id already used in "
                                   "ROADMAP.md, CHANGELOG.md, docs/roadmap/ "
                                   "or the roadmap store (%3) — pick a value "
                                   "> %3 or omit the hint")
                        .arg(newId).arg(pfx).arg(occupiedHighWater));
            }
            const qint64 highWater = std::max(counter, occupiedHighWater);
            if (newId - highWater > kIdHintMaxJump)
                return rlErr(QStringLiteral("bad_args"),
                    QStringLiteral("roadmap_log: ") +
                        rlIdHintTooHighMessage(newId, highWater));
        } else if (occupiedHighWater >= newId) {
            // Counter lagged the file: skip past the live max so we never
            // write a duplicate, and let the counter rewrite below self-heal.
            newId = occupiedHighWater + 1;
            counterReconciled = true;
            // ANTS-4493 — report what it advanced PAST as well as what it
            // advanced TO. "advanced to 612" reads as safe until you know 612
            // was the OCCUPIED high-water rather than the first free slot, and
            // that is exactly the reading that made the reported collision look
            // like a normal allocation.
            counterAdvancedPast = occupiedHighWater;
        }
        // The width is a minimum: id 12345 prints in full.
        idStr = RoadmapStore::formatCounterId(
            pfx, newId, rlCounterIdWidth(preflightBullets, pfx));
    }
    QStringList scrubbedNames;
    int scrubbedUnnamed = 0;                      // ANTS-4572
    QStringList scrubbedFragments;                // ANTS-4938
    const QString bullet =
        formatRoadmapBullet(req, idStr, statusEmoji, scrubbedNames,
                            &scrubbedUnnamed, &scrubbedFragments);

    // Splice bullet at the section's lineEnd. lineEnd is 0-indexed
    // and exclusive — i.e. the line index of the next heading (or
    // total_lines for the last section). Inserting at that line
    // pushes the heading down by one block.
    QStringList lines = markdown.split(QChar('\n'));
    const int insertAt = sec->lineEnd;  // 0-indexed
    QString bulletNoTrailNl = bullet;
    if (bulletNoTrailNl.endsWith(QChar('\n'))) {
        bulletNoTrailNl.chop(1);
    }
    const QStringList bulletLines = bulletNoTrailNl.split(QChar('\n'));
    for (int i = bulletLines.size() - 1; i >= 0; --i) {
        lines.insert(insertAt, bulletLines.at(i));
    }
    const QString updated = lines.join(QChar('\n'));

    // ANTS-2077 — dry_run preview: return the would-be id, formatted
    // bullet and 1-based insertion line WITHOUT writing ROADMAP.md or
    // bumping .roadmap-counter. Lets a caller verify prefix / format /
    // section for free instead of a write-then-correct round-trip.
    //
    // ANTS-4508 — the id is `would_be_id`, NOT `id`. A preview that reports it
    // under the key a real write uses reads as a RESERVATION: measured, a
    // probe's id went into a commit message written before the real write and
    // two commits had to be amended. The envelope does carry dry_run:true, and
    // a caller reading a single field does not see it. Anything written
    // against a previewed id is wrong if any other write intervenes — wrong in
    // a way nothing detects, since the id then names a different item or none.
    // Same `would_*` naming as ANTS-4463's `would_write` on this envelope.
    // ANTS-4487 § 4.5 — an exact duplicate refuses before anything is written,
    // and a dry run refuses where the real run would.
    if (!req.value(QStringLiteral("force")).toBool()) {
        const QString dupId = rcExactDuplicateId(preflightBullets, headline);
        if (!dupId.isEmpty())
        {
            QJsonObject e;
            e["ok"]           = false;
            e["code"]         = QStringLiteral("duplicate_item");
            e["error"]        = QStringLiteral(
                "roadmap_log: the headline exactly matches %1; nothing was "
                "written. Pass force:true to file it anyway").arg(dupId);
            e["duplicate_of"] = dupId;
            return QJsonDocument(e);
        }
    }

    // The advisories a preview and a real write both report.
    const auto addAdvisories = [&](QJsonObject &o) {
        // ANTS-1551 — name the sibling parameters the scrub stripped.
        rlAddScrubWarning(o, scrubbedNames, scrubbedUnnamed, scrubbedFragments,
                          /*batch=*/false);
        if (const QJsonObject ev = rlEvidenceAdvisoryForReq(req); !ev.isEmpty())
            rlAddWarning(o, ev);                                  // ANTS-4527
        if (const QJsonObject rk = rlReviewKindAdvisory(kind); !rk.isEmpty())
            rlAddWarning(o, rk);
        for (const auto &warning : sourceWarnings)
            rlAddWarning(o, warning.toObject());
        if (!guessedPrefix.isEmpty())                             // ANTS-5353
            rlAddWarning(o, rlGuessedPrefixAdvisory(guessedPrefix));
        // ANTS-2080 — confirm-after compact echo of the appended bullet.
        if (rcReturnHeadlineOnly(req)) {
            o["post_bullets"] =
                QJsonArray{ rcCompactBullet(idStr, status, headline) };
        }
    };

    if (dryRun) {
        QJsonObject out;
        out["ok"]          = true;
        out["dry_run"]     = true;
        out["would_be_id"] = idStr;
        out["file"]    = QFileInfo(roadmapPath).fileName();
        out["line"]    = insertAt + 1;  // 1-based for humans
        out["bullet"]  = bulletNoTrailNl;
        out["bytes"]   = static_cast<qint64>(bullet.toUtf8().size());
        if (counterReconciled) {
            out["counter_advanced_to"]   = newId;          // ANTS-2179
            out["counter_advanced_past"] = counterAdvancedPast;  // ANTS-4493
        }
        const QJsonArray possibleDuplicates =
            rcComputePossibleDuplicates(preflightBullets, headline);
        if (!possibleDuplicates.isEmpty()) {
            out["possible_duplicates"] = possibleDuplicates;
        }
        addAdvisories(out);
        return QJsonDocument(out);
    }

    // Counter first (ANTS-5094). A failure here refuses with ROADMAP.md
    // untouched; a ROADMAP.md failure after it leaves the counter one ahead,
    // a harmless gap. ANTS-1433's rollback is gone with the reordering.
    // ANTS-1905 — stable_prefix strategy skips the counter rewrite
    // entirely (no counter file involved in the allocation).
    if (!useStablePrefix && !rlWriteCounter(counterPath, newId)) {
        return rlErr(QStringLiteral("counter_write_failed"),
            QStringLiteral("roadmap_log: atomic write of "
                           ".roadmap-counter failed"));
    }

    // Write ROADMAP.md atomically via QSaveFile.
    if (const QString err = rlAtomicWrite(roadmapPath, updated); !err.isEmpty())
        return rlErr(QStringLiteral("roadmap_write_failed"), err);

    // ANTS-1424-INV-8 — success envelope: id (full ANTS-NNNN
    // string), file (basename), line (1-based insertion point),
    // bytes_written (the appended bullet's UTF-8 byte size).
    QJsonObject out;
    out["ok"]            = true;
    out["id"]            = idStr;
    out["file"]          = QFileInfo(roadmapPath).fileName();
    out["line"]          = insertAt + 1;  // 1-based for humans
    out["bytes_written"] = static_cast<qint64>(bullet.toUtf8().size());
    if (counterReconciled) {
        out["counter_advanced_to"]   = newId;                // ANTS-2179
        out["counter_advanced_past"] = counterAdvancedPast;  // ANTS-4493
    }
    // ANTS-2043 — non-blocking near-duplicate advisory. preflightBullets
    // was parsed BEFORE the splice, so the just-appended bullet can't
    // match itself. Surfaced only when there's at least one candidate.
    const QJsonArray possibleDuplicates =
        rcComputePossibleDuplicates(preflightBullets, headline);
    if (!possibleDuplicates.isEmpty()) {
        out["possible_duplicates"] = possibleDuplicates;
    }
    addAdvisories(out);
    return QJsonDocument(out);
}

static int rcSharedPrefixLen(const QString &a, const QString &b) {
    const int lim = std::min(a.size(), b.size());
    int n = 0;
    while (n < lim && a.at(n) == b.at(n)) ++n;
    return n;
}

// ANTS-6234 — the indices of the `limit` best (score, index) pairs, best
// first. A tie keeps input order, so equal suggestions come back in file
// order on every path.
static QVector<int> rcTopScored(QVector<QPair<double, int>> scored, int limit) {
    std::stable_sort(scored.begin(), scored.end(),
        [](const QPair<double, int> &a, const QPair<double, int> &b) {
            return a.first > b.first;
        });
    QVector<int> out;
    for (int k = 0; k < scored.size() && out.size() < limit; ++k)
        out.append(scored.at(k).second);
    return out;
}

// ANTS-3566 — rank sibling roadmap IDs by shared case-insensitive prefix with a
// (not-found) ID locator, best first. For a bullet_not_found on an ID locator,
// ranking candidate HEADLINES by overlap with the id STRING is meaningless (an
// id like "3D_E-0031" shares a leading "3" with every headline starting "3");
// same-project siblings that share an id prefix are the useful hint. Returns
// indices into `candidateIds` (≤ limit); empty when nothing shares a prefix, so
// the caller emits no suggestions rather than misleading ones.
static QVector<int> rcRankIdsBySharedPrefix(const QStringList &candidateIds,
                                            const QString &locId, int limit) {
    const QString need = locId.toLower();
    QVector<QPair<double, int>> scored;  // (sharedPrefixLen, index)
    for (int i = 0; i < candidateIds.size(); ++i) {
        const int shared = rcSharedPrefixLen(candidateIds.at(i).toLower(), need);
        if (shared > 0) scored.append(qMakePair(double(shared), i));
    }
    return rcTopScored(scored, limit);
}

// ANTS-3378 — rank headlines against a headline locator by token overlap
// (Jaccard, one shared token is enough). A headline sharing no token but an
// opening run of characters scores below every overlap hit. Every flip and
// amend miss ranks with this (ANTS-6234).
static QVector<int> rcRankHeadlines(const QStringList &headlines,
                                    const QString &needle, int limit) {
    const QString norm = RoadmapParse::normaliseHeadline(needle);
    const QStringList needleToks = norm.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    const QSet<QString> needleTokSet(needleToks.begin(), needleToks.end());
    QVector<QPair<double, int>> scored;
    for (int i = 0; i < headlines.size(); ++i) {
        const QString h = RoadmapParse::normaliseHeadline(headlines.at(i));
        const QStringList hToks = h.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        double score = rcHeadlineJaccard(needleTokSet,
                                         QSet<QString>(hToks.begin(), hToks.end()), 1);
        if (score < 0.0) {
            const int shared = rcSharedPrefixLen(h, norm);
            if (shared > 0) score = shared / 100000.0;  // below any Jaccard hit
        }
        if (score > 0.0) scored.append(qMakePair(score, i));
    }
    return rcTopScored(scored, limit);
}

// ANTS-4485 § 4.5 — the same rankers, over the STORE's items: on a store-backed
// project a suggestion drawn from the file could name a bullet the write
// cannot reach. An ambiguous headline lists the items it matched.
static QJsonArray rlStoreSuggestions(RoadmapStore &store, qint64 projectId,
                                     const QString &locId,
                                     const QString &locHeadline) {
    QJsonArray out;
    QString err;
    const auto refs = store.listItems(projectId, &err);
    if (!refs) return out;
    // One query for every id, not a readItem() per item (ANTS-3816's N+1).
    const auto items = store.readItems(projectId, &err);
    QStringList ids, heads;
    for (const auto &ref : *refs) {
        const auto item = items ? items->constFind(ref.itemPk)
                                : QHash<qint64, RoadmapStore::ItemWrite>::const_iterator();
        ids   << ((items && item != items->constEnd()) ? item->id : QString());
        heads << ref.headline;
    }
    auto add = [&](int i) {
        QJsonObject s;
        s["headline"] = heads.at(i);
        s["id"]       = ids.at(i);
        out.append(s);
    };
    if (!locId.isEmpty()) {
        for (const int i : rcRankIdsBySharedPrefix(ids, locId, 3)) add(i);
        return out;
    }
    for (const int i : rcRankHeadlines(heads, locHeadline, 3)) add(i);
    return out;
}

// A store locate that found no item, in the one shape flip and amend_body give
// (ANTS-7272): `matched` 2 means "more than one", since the store locate
// reports no count, and `suggestions` is always present, empty for an item
// filed only in the file.
static QJsonDocument rlStoreLocateMiss(const LocateOutcome &at, RoadmapStore &store,
                                       qint64 projectId, const QString &locId,
                                       const QString &locHeadline) {
    return rlMatchErr(at.code, at.error,
        at.code == QLatin1String("bullet_ambiguous") ? 2 : 0,
        at.inFileOnly ? QJsonArray()
                      : rlStoreSuggestions(store, projectId, locId, locHeadline));
}

// The refusal for an op with no store route on a pass-headings roadmap.
QJsonDocument rcdetail::rcPassStoreWriteUnsupported(const QString &op) {
    QJsonObject env;
    env[QStringLiteral("ok")]     = false;
    env[QStringLiteral("code")]   = QStringLiteral("unsupported_format");
    env[QStringLiteral("format")] = QStringLiteral("pass-headings");
    env[QStringLiteral("error")]  = QStringLiteral(
        "roadmap_log: op:\"%1\" has no store route on a pass-headings roadmap "
        "the store serves, so it writes nothing. The file writer would put the "
        "file behind the store, and the next render would discard the edit. "
        "op:\"flip\", op:\"annotate\", op:\"append\", op:\"append_batch\", "
        "op:\"amend_body\", op:\"set_body\" and op:\"amend_headline\" do write "
        "through the store here (ANTS-5334, ANTS-5641): call op:\"flip\" or "
        "op:\"annotate\" once per item, or edit the roadmap file by hand and "
        "then run roadmap_migrate to re-import it (ANTS-5396).").arg(op);
    return QJsonDocument(env);
}

// ANTS-5334 — the store half of op:flip / op:annotate, shared by the ants-v1
// bullet path and the pass-headings path. Lifted unchanged from the ants-v1
// locate lambda; the located item arrives as `id` + `headline` (rlStoreItemPk's
// two-step locate), and the dialect-specific envelope values as fields.
namespace {

// One item's body write, inside a mutate: the column, its history row, the
// re-derived trailer columns (§ 2.6: all five, as the caller supplies none)
// and the modified stamp (ANTS-4501 § 2.2), in that order. set_body,
// amend_body, flip/annotate and rlCommitBodyEdits all write a body through it.
// `kept` and `deriveCode` are rlDeriveTrailerColumns's.
bool rlWriteItemBody(RoadmapStore &store, qint64 itemPk,
                     const RoadmapStore::ItemWrite &before, const QString &newBody,
                     HistoryContext &hist, QString *err,
                     QStringList *kept, QString *deriveCode) {
    if (!store.setItemField(itemPk, QStringLiteral("body"), newBody,
                            QStringLiteral("asserted"), err))
        return false;
    hist.record(itemPk, QStringLiteral("body"), before.body, newBody);
    if (!rlDeriveTrailerColumns(store, itemPk, before, newBody, {}, &hist, err,
                                kept, deriveCode))
        return false;
    return rlStampModified(store, itemPk, err);
}

struct RlStoreFlipCall {
    const QJsonObject *req = nullptr;
    RoadmapStore *store = nullptr;
    qint64 projectId = 0;
    QString id;
    QString headline;
    QString fileStatus;   // the file's status emoji; empty skips file_status
    QString format;       // "ants-v1" / "pass-headings"
    QString fileName;     // the envelope's `file`
    bool annotateMode = false;
    bool dryRun = false;
    QString note;         // already scrubbed, trailer-guarded and wrapped
    QStringList noteScrubbedNames;
    QString targetStatusWord;
    QString targetEmoji;
    QString callerCanonical;
    QString roadmapPath;
};

QJsonDocument rlStoreFlipOrAnnotate(const RlStoreFlipCall &c) {
    const QJsonObject &req = *c.req;
    RoadmapStore &store = *c.store;
    const qint64 projectId = c.projectId;
    const bool annotateMode = c.annotateMode;
    const bool dryRun = c.dryRun;
    const QString &note = c.note;
    const QStringList &noteScrubbedNames = c.noteScrubbedNames;
    const QString &targetStatusWord = c.targetStatusWord;
    const QString &targetEmoji = c.targetEmoji;
    const QString &callerCanonical = c.callerCanonical;
    const QString &roadmapPath = c.roadmapPath;
    QString seamErr;


    // § 2.2's two-step locate. AntsV1Bullet::headline is the
    // post-strip headline with its `**` wrappers removed, which is
    // the form ItemRef::headline holds, so the step-2 fallback
    // compares equal without a truncation allowance.
    RoadmapParse::BulletRecord rec;
    rec.id           = c.id;
    rec.headlineFull = c.headline;
    QString pkCode, pkErr;
    const auto itemPk =
        rlStoreItemPk(store, projectId, rec, &pkCode, &pkErr);
    if (!itemPk)
        return rlErr(pkCode, QStringLiteral("roadmap_log: %1").arg(pkErr));
    const auto before = store.readItem(*itemPk, &seamErr);
    if (!before)
        return rlErr(QStringLiteral("store_failed"), seamErr);

    // ANTS-4079 § 2.3 — a split parent cannot ship with a part still open;
    // an open blocker only warns. Checked before anything is written.
    QStringList blockedByOpen;
    if (!annotateMode) {
        const auto linkCheck =
            rlFlipLinks(store, *itemPk, targetStatusWord, {}, &seamErr);
        if (!linkCheck)
            return rlErr(QStringLiteral("store_failed"), seamErr);
        if (!linkCheck->openParts.isEmpty()) {
            QJsonObject env = rlErr(QStringLiteral("open_parts"),
                QStringLiteral("roadmap_log: %1 cannot ship while a part split "
                               "from it is still open; ship or drop the parts "
                               "first").arg(c.id)).object();
            env[QStringLiteral("parts")] = linkCheck->openParts;
            return QJsonDocument(env);
        }
        blockedByOpen = linkCheck->openBlockers;
    }

    // ANTS-5395 — a pass block's body ends in its `---` separator and opens
    // with a dated Status line. The note goes above the separator, inside the
    // item, and a status change re-dates that line: keeping the planning date
    // beside `done` reads as the ship date (RetroDB, 2026-09-26).
    const bool isPassFormat = c.format == QLatin1String("pass-headings");
    const QString today = rlStampToday();
    // ANTS-5404 — a pass note is a bullet: a shipping note is the item's
    // Resolution, above its Status line, where RetroDB's shipped passes carry
    // theirs; any other note is a Progress bullet at the item's end.
    const bool noteIsResolution = isPassFormat && !annotateMode
                         && targetStatusWord == QLatin1String("shipped");
    // The note as it would be written.
    const QString noteBlock = (note.isEmpty() || !isPassFormat) ? note
        : PassHeadingWrite::formatPassNote(note,
              noteIsResolution ? PassHeadingWrite::PassNoteKind::Resolution
                               : PassHeadingWrite::PassNoteKind::Progress,
              today);
    // Idempotent re-annotate, mirroring appendBodyNote()'s
    // noteAlreadyPresent: the markdown path does not append a note
    // the bullet already carries, and a caller re-running an
    // annotate must not get a second copy for having migrated.
    // ANTS-6641 — whole lines, as there: a substring test skipped a short
    // note such as "Done." that any line of the body happened to contain.
    // ANTS-6999 — a pass note carries the day it was written, so the compare
    // blanks that date on both sides: a retry on a later day finds its note.
    const bool alreadyPresent = isPassFormat
        ? rlBodyHoldsNote(PassHeadingWrite::undatedPassNotes(before->body),
                          PassHeadingWrite::undatedPassNotes(noteBlock))
        : rlBodyHoldsNote(before->body, noteBlock);
    QString newBody = before->body;
    if (!note.isEmpty() && !alreadyPresent) {
        if (!isPassFormat)
            newBody = rlAppendBodyNote(before->body, note);
        else if (noteIsResolution)
            newBody = PassHeadingWrite::insertPassNoteAboveStatus(before->body, noteBlock);
        else
            newBody = PassHeadingWrite::insertPassNote(before->body, noteBlock);
    }
    if (isPassFormat && !annotateMode && before->status != targetStatusWord) {
        // ANTS-5404 — write the word this roadmap already uses for the new
        // status (RetroDB's `shipped`), not the canonical keyword, so the
        // render finds a word meaning the same status and keeps the line.
        // ANTS-7351 — the bodies alone, not whole item rows.
        const QStringList bodies =
            store.listItemBodies(projectId, &seamErr).value_or(QStringList());
        const QString canonical = PassHeadingWrite::passStatusKeyword(targetStatusWord);
        newBody = PassHeadingWrite::setPassStatusWord(
            newBody, PassHeadingWrite::passStatusWordFor(canonical, bodies),
            canonical);
        newBody = PassHeadingWrite::redatePassStatus(newBody, today);
    }

    // ANTS-3822 § 2.5 — one stamp for the whole op, computed before
    // mutate() runs rather than per row, so a write that straddles a
    // second boundary is still one revision.
    HistoryContext hist;
    hist.changedAt = rlHistoryStamp();

    // ANTS-4577 — carries a refusal code out of the mutate, where the return
    // type is a bare bool: rlItemUnchanged()'s item_changed, or the
    // derivation's own.
    QString deriveCode;

    const auto mutate = [&](QString *err) -> bool {
        // ANTS-4501 § 2.2 — `wrote` is what decides the
        // `last_modified` stamp. An annotate whose note is already
        // present writes nothing at all, and an item nothing
        // touched must not read as modified today.
        if (!rlItemUnchanged(store, *itemPk, *before, err, &deriveCode))
            return false;
        bool wrote = false;
        // ANTS-6641 — a flip to the status the item already has writes no
        // status, records no history row and stamps nothing.
        if (!annotateMode && before->status != targetStatusWord) {
            if (!store.setItemField(*itemPk, QStringLiteral("status"),
                                    targetStatusWord,
                                    QStringLiteral("asserted"), err))
                return false;
            hist.record(*itemPk, QStringLiteral("status"),
                        before->status, targetStatusWord);
            // ANTS-4501 § 2.2 — set entering shipped, cleared
            // leaving it; a same-status write moves nothing.
            if (!rlStampShipped(store, *itemPk, before->status,
                                targetStatusWord, err))
                return false;
            wrote = true;
        }
        if (newBody == before->body) {
            if (wrote && !rlStampModified(store, *itemPk, err))
                return false;
            return rlFlushHistory(store, hist, err);
        }
        // § 2.6 — a body write re-derives every trailer column the
        // request did not supply, which for flip/annotate is all
        // five. This is what keeps `Layman:` from being a body line
        // the render's gate can never see. ANTS-4501 § 2.2 — the
        // modified stamp comes after every column this op writes.
        if (!rlWriteItemBody(store, *itemPk, *before, newBody, hist, err,
                             nullptr, &deriveCode))
            return false;
        // ANTS-3822 — flushed here, after every column this op
        // writes has been recorded, because the cap is asked once
        // for the whole set (§ 2.3).
        return rlFlushHistory(store, hist, err);
    };

    RoadmapRender::Outcome outcome;
    QString writeErr;
    const auto r = RoadmapWrite::commitAndRender(
        store, projectId, rcProjectRootFor(callerCanonical), roadmapPath, dryRun,
        mutate, &outcome, &writeErr);
    QJsonObject env;
    if (rcRoadmapWriteRefused(env, r, writeErr, outcome)) {
        // ANTS-4577 — applied AFTER the mapper, because the mapper
        // is what fills `code` and it has only the commitAndRender
        // result to go on.
        if (!deriveCode.isEmpty())
            env[QStringLiteral("code")] = deriveCode;
        return QJsonDocument(env);
    }
    rlAttachHistoryNote(env, store, hist);   // ANTS-3822 § 2.3.1

    env[QStringLiteral("ok")]          = true;
    env[QStringLiteral("op")]          = annotateMode
                                            ? QStringLiteral("annotate")
                                            : QStringLiteral("flip");
    if (!blockedByOpen.isEmpty())   // ANTS-4079 § 2.3 — warns, never refuses
        env[QStringLiteral("blocked_by_open")] = QJsonArray::fromStringList(blockedByOpen);
    env[QStringLiteral("format")]      = c.format;
    // ANTS-4466 — from the STORE, not from the located bullet, which is the
    // parsed FILE. On this path the file is the render's output, so
    // the two normally agree; where they do not — a `git checkout --`
    // that reverted ROADMAP.md while the store kept the flip — the
    // file is the stale one, and reporting it described the op's
    // INPUT while the render had already committed the correct
    // RESULT. A caller confirming a write from the envelope got the
    // wrong answer in exactly the divergence case where confirming
    // matters most.
    const QString storeFromEmoji = rcStatusEmoji(before->status);
    env[QStringLiteral("from_status")] = storeFromEmoji;
    env[QStringLiteral("to_status")]   = annotateMode
                                            ? storeFromEmoji
                                            : targetEmoji;
    // Rides on the true arm only, like ANTS-4463/4465's fields: a
    // divergence is news, and a key present on every write restating
    // from_status is a key nobody reads.
    if (!c.fileStatus.isEmpty() && c.fileStatus != storeFromEmoji)
        env[QStringLiteral("file_status")] = c.fileStatus;
    env[QStringLiteral("file")]        = c.fileName;
    env[QStringLiteral("id")]          = c.id;
    // No `line` / `bytes` / `note_line`: a store has no lines
    // (ANTS-3793 INV-2's declared field difference), and the render
    // decides placement. anchor_injected stays, and stays false —
    // ants-v1 never injects one.
    env[QStringLiteral("anchor_injected")] = false;
    // ANTS-4844 / ANTS-5263 — the full bullet is opt-in via return:"full".
    // The default is the compact post_bullets below, which still shows the
    // post-flip status. Opt-in because each note lengthens the body that
    // every echo carries. The full bullet rides as `would_be_bullet` on a
    // dry run and `bullet` on a write, never one key for both (ANTS-4508).
    // Covers op:"annotate" too, which shares this block. ANTS-4097's
    // joint-result echo belongs to amend_body and is untouched. The history
    // is on ANTS-4844 and ANTS-5263.
    const bool fullEcho =
        req.value(QStringLiteral("return")).toString() == QStringLiteral("full");
    if (fullEcho) {
        if (const auto bullet = outcome.touchedBullets.constFind(c.id);
            bullet != outcome.touchedBullets.constEnd()) {
            env[dryRun ? QStringLiteral("would_be_bullet")
                       : QStringLiteral("bullet")] = bullet.value();
        }
    }
    rcRoadmapWriteFields(env, outcome, dryRun);   // ANTS-4463
    if (!note.isEmpty()) {
        // ANTS-4463 — same rule as the file list: on a dry run the
        // note was NOT appended, so the past-tense key is absent.
        env[dryRun ? QStringLiteral("note_would_append")
                   : QStringLiteral("note_appended")] =
            !alreadyPresent;
        if (alreadyPresent)
            env[QStringLiteral("note_already_present")] = true;
    }
    rcPutScrubbed(env, QStringLiteral("note_scrubbed_params"), noteScrubbedNames);
    // ANTS-4464 — name the path that ran. The two paths declare
    // different field sets on purpose (ANTS-3793 INV-2: a store has
    // no lines, so `line` / `note_line` / `bytes_written` cannot be
    // resolved without re-reading the file the render just wrote,
    // which ANTS-3863 exists to avoid). What was missing is not the
    // fields but the STATEMENT: a caller reading `note_line`
    // unconditionally got null on a successful write with nothing
    // saying why, and identical calls returned two shapes across a
    // migration. Named `write_path` rather than the reported
    // `path` — this envelope already carries `file`, and `path` is
    // a filesystem word everywhere else in the verb layer.
    env[QStringLiteral("write_path")] = QStringLiteral("render");
    // ANTS-4464 — the file path emits this under
    // return:"headline_only"; the store path did not, so a
    // documented echo went silently missing on migrated projects.
    // Same divergence class as the fields above.
    // ANTS-5263 — and the default, unless return:"full" asked for the
    // whole bullet instead.
    if (!fullEcho) {
        env[QStringLiteral("post_bullets")] = QJsonArray{
            rcCompactBullet(
                c.id,
                rcStatusWord(env.value(QStringLiteral("to_status"))
                                 .toString()),
                c.headline) };
    }
    if (dryRun)
        env[QStringLiteral("dry_run")] = true;
    return QJsonDocument(env);
}

QJsonDocument rlRefuseStoreLocator() {
    return rlErr(QStringLiteral("locator_unsupported"),
                 QStringLiteral("roadmap_log: ") + rlStoreLineRangeMessage());
}

// ANTS-6874 — locate a pass in a store-backed pass-headings roadmap's file.
// Fills *id and *headline, or *refusal, and says which.
bool rlLocatePassInFile(const QString &markdown, const QString &locId,
                        const QString &locHeadline, QString *id,
                        QString *headline, QJsonDocument *refusal) {
    const PassHeadingWrite::WriteResult hit =
        PassHeadingWrite::findPass(markdown, locId, locHeadline);
    if (!hit.ok) {
        *refusal = rlErr(hit.code,
            QStringLiteral("roadmap_log: no pass matched the locator"));
        return false;
    }
    *id       = hit.matchedId;
    *headline = hit.matchedHeadline;
    return true;
}

// ANTS-6641, ANTS-7254 — the locate for every store write to a pass (flip,
// annotate, amend_body, set_body, amend_headline): an id the store holds is
// written even where the file is behind (ANTS-4485); a headline, or an id the
// store lacks, is located in the file.
bool rlLocatePassInStore(RoadmapStore &store, qint64 projectId,
                         const QString &markdown, const QString &locId,
                         const QString &locHeadline, QString *id,
                         QString *headline, QJsonDocument *refusal) {
    if (!locId.isEmpty() && store.findItem(projectId, locId)) {
        *id = locId;
        headline->clear();
        return true;
    }
    return rlLocatePassInFile(markdown, locId, locHeadline, id, headline, refusal);
}

// ANTS-6953 — the one ants-v1 file locate, for flip's and amend_body's
// pure-ants-v1 and mixed-file paths: an id matches the `[ID]` bracket, else a
// non-empty headline matches by normalised hash. An empty locator matches
// nothing; every caller has refused one already.
QVector<int> rlAntsV1Matches(const QVector<AntsV1Bullet> &v1bullets,
                             const QString &locId, const QString &locHeadline) {
    QVector<int> m;
    if (!locId.isEmpty()) {
        for (int i = 0; i < v1bullets.size(); ++i)
            if (v1bullets.at(i).id == locId) m.append(i);
    } else if (!locHeadline.isEmpty()) {
        const quint64 need =
            RoadmapParse::fnv1a64(RoadmapParse::normaliseHeadline(locHeadline));
        for (int i = 0; i < v1bullets.size(); ++i)
            if (RoadmapParse::fnv1a64(
                    RoadmapParse::normaliseHeadline(v1bullets.at(i).headline)) == need)
                m.append(i);
    }
    return m;
}

}  // namespace

QString rcdetail::rlStoreLineRangeMessage() {
    return QStringLiteral("line_range cannot be served by this project's "
                          "roadmap store — locate by id or headline");
}

QJsonObject rcdetail::rlFlipReply(const RlFlipReplyArgs &a) {
    QJsonObject out;
    out["ok"]              = true;
    out["op"]              = a.annotate ? QStringLiteral("annotate")
                                        : QStringLiteral("flip");
    out["format"]          = a.format;
    out["file"]            = a.file;
    out["line"]            = a.line + 1;
    out["anchor_injected"] = a.anchorInjected;
    // ANTS-4464 — every file-path write is a patch; stated so a caller can
    // read the field unconditionally.
    out["write_path"]      = QStringLiteral("patch");
    if (!a.id.isEmpty())         out["id"]          = a.id;
    if (!a.fromStatus.isEmpty()) out["from_status"] = a.fromStatus;
    if (!a.toStatus.isEmpty())   out["to_status"]   = a.toStatus;
    if (a.noteGiven) {
        // ANTS-4463 — a preview never claims the append happened.
        out[a.dryRun ? QStringLiteral("note_would_append")
                     : QStringLiteral("note_appended")] = !a.noteAlreadyPresent;
        out["note_line"]     = a.noteLine + 1;
        if (a.noteAlreadyPresent) out["note_already_present"] = true;
    }
    rcPutScrubbed(out, QStringLiteral("note_scrubbed_params"), a.scrubbed);
    if (a.echoCompact) {
        out["post_bullets"] = QJsonArray{ rcCompactBullet(
            a.id, rcStatusWord(a.toStatus), a.headline) };
    }
    // ANTS-2136 — a dry run carries the would-be size instead of the
    // write's byte counts.
    if (a.dryRun) {
        out["dry_run"] = true;
        out["bytes"]   = a.bytes;
    }
    return out;
}

// ANTS-7077 — one flip or annotate call after cmdRoadmapLogFlip has checked
// its arguments and read the roadmap. Each per-format path below reads it.
struct RemoteControl::RlFlipCall {
    const QJsonObject *req = nullptr;
    bool annotateMode = false;
    bool dryRun = false;
    QString note;                  // scrubbed and wrapped; empty under a bare flip
    QStringList noteScrubbedNames;
    QString targetEmoji;           // flip only: the status to write
    QString targetStatusWord;      // flip only: the same, as a lifecycle word
    QString locId, locAnchor, locHeadline;
    bool lineRangeOnly = false;    // ANTS-4485 INV-6
    const RlRoadmapFile *located = nullptr;   // ok(): the roadmap and its text
};

// ANTS-1428 — roadmap_log op:"flip". Adapter-mode write path for
// GFM-format ROADMAP.md files. Locator: bold-ID → caret anchor →
// headline-hash; on first touch of a bullet that has neither a
// bold-ID nor an existing anchor, the same write injects a
// `^prefix-NNNN` caret anchor on the last line of the headline
// content. Counter consumes only on anchor injection. See
// docs/specs/ANTS-1428-adapter-mode-non-ants-roadmap.md § Tier 2.
// The refusal for a call with no usable locator, naming the op called (ANTS-7272).
static QJsonDocument rlNoLocatorErr(const QString &op) {
    return rlErr(QStringLiteral("missing_field"),
        QStringLiteral("roadmap_log: op:\"%1\" needs at least one "
                       "locator — `id`, `anchor`, or `headline`").arg(op));
}

namespace rcdetail {

// ANTS-4574, ANTS-7272 — an ambiguous match's advice names only the locators
// that can still tell the matched bullets apart, and says so when none can.
QString rlNarrowAdvice(const QVector<RlMatched> &matched, const QString &locId,
                       const QString &locAnchor, const QString &locHeadline) {
    QSet<QString> ids, heads;
    bool anyAnchor = false, allIds = true;
    for (const RlMatched &b : matched) {
        anyAnchor = anyAnchor || !b.anchor.isEmpty();
        allIds    = allIds && !b.id.isEmpty();
        ids.insert(b.id);
        heads.insert(b.headline);
    }
    QStringList routes;
    if (anyAnchor && locAnchor.isEmpty())
        routes << QStringLiteral("`anchor`");
    if (locId.isEmpty() && allIds && ids.size() == matched.size())
        routes << QStringLiteral("`id`");
    if (locHeadline.isEmpty() && heads.size() == matched.size())
        routes << QStringLiteral("`headline`");
    if (routes.isEmpty())
        return QStringLiteral("no locator can address them — disambiguate "
                              "them in the file first");
    return QStringLiteral("narrow with %1, using a value from suggestions[]")
        .arg(routes.join(QStringLiteral(" or ")));
}

QVector<RlMatched> rlMatchedOf(const QVector<GfmBullet> &bullets,
                               const QVector<int> &indices) {
    QVector<RlMatched> out;
    for (const int i : indices) {
        const GfmBullet &b = bullets.at(i);
        out.append({b.boldId, b.anchor, rcGfmCanonicalHeadline(b.headline)});
    }
    return out;
}

QVector<RlMatched> rlMatchedOf(const QVector<AntsV1Bullet> &bullets,
                               const QVector<int> &indices) {
    QVector<RlMatched> out;
    for (const int i : indices) {
        const AntsV1Bullet &b = bullets.at(i);
        out.append({b.id, QString(), b.headline});
    }
    return out;
}

// ANTS-6641 — the suggestions for a file locate that missed or matched
// several: up to three of the matches, else the nearest ids for an id locator
// (ANTS-3566) or the nearest headlines for a headline one. Flip's GFM path
// builds its own, which also carry each bullet's line and anchor.
QJsonArray rlFileSuggestions(const QStringList &ids, const QStringList &heads,
                             const QVector<int> &matches, const QString &locId,
                             const QString &locHeadline) {
    QVector<int> pick = matches.mid(0, 3);
    if (matches.isEmpty()) {
        if (!locId.isEmpty())            pick = rcRankIdsBySharedPrefix(ids, locId, 3);
        else if (!locHeadline.isEmpty()) pick = rcRankHeadlines(heads, locHeadline, 3);
    }
    QJsonArray out;
    for (const int idx : std::as_const(pick)) {
        QJsonObject s;
        s["headline"] = heads.at(idx);
        if (!ids.at(idx).isEmpty()) s["id"] = ids.at(idx);
        out.append(s);
    }
    return out;
}

// The same, read off the walked bullets (ANTS-7902).
QJsonArray rlFileSuggestions(const QVector<GfmBullet> &bullets, const QVector<int> &matches,
                             const QString &locId, const QString &locHeadline) {
    QStringList ids, heads;
    for (const GfmBullet &b : bullets) {
        ids << b.boldId;
        heads << rcGfmCanonicalHeadline(b.headline);
    }
    return rlFileSuggestions(ids, heads, matches, locId, locHeadline);
}

QJsonArray rlFileSuggestions(const QVector<AntsV1Bullet> &bullets, const QVector<int> &matches,
                             const QString &locId, const QString &locHeadline) {
    QStringList ids, heads;
    for (const AntsV1Bullet &b : bullets) {
        ids << b.id;
        heads << b.headline;
    }
    return rlFileSuggestions(ids, heads, matches, locId, locHeadline);
}

}  // namespace rcdetail

QJsonDocument RemoteControl::cmdRoadmapLogFlip(const QJsonObject &req) {
    // ANTS-1717 — annotate mode shares this handler. annotate appends
    // a body note and leaves status untouched (no emoji swap, no anchor
    // injection); flip optionally carries a note too (ANTS-1793).
    const bool annotateMode =
        req.value(QStringLiteral("op")).toString() ==
            QStringLiteral("annotate");
    // ANTS-2136 — dry_run preview flag (parity with op:append). When set,
    // every locator/format/status refusal still fires, but a resolving
    // call returns the would-be edit and writes nothing.
    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();

    // 1. Required fields: caller_cwd, to_status (flip only), plus one
    //    of the three locators (id / anchor / headline).
    const QString callerRaw =
        req.value(QStringLiteral("caller_cwd")).toString();
    if (callerRaw.isEmpty()) {
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: caller_cwd is required"));
    }

    // ANTS-6206 — `ids` is roadmap_query's plural, and this op takes one item.
    // Ahead of every other guard, so the caller hears the route first, on a
    // pass-headings roadmap too. A singular locator beside `ids` still wins.
    if (req.contains(QStringLiteral("ids")) &&
        req.value(QStringLiteral("id")).toString().isEmpty() &&
        req.value(QStringLiteral("anchor")).toString().isEmpty() &&
        req.value(QStringLiteral("headline")).toString().isEmpty()) {
        return rlErr(QStringLiteral("missing_field"),
            annotateMode
                ? QStringLiteral("roadmap_log: op:\"annotate\" takes one item, "
                                 "so it does not read `ids`. For several, use "
                                 "op:\"annotate_batch\" with locators:[{id, note}]")
                : QStringLiteral("roadmap_log: op:\"flip\" takes one item, so "
                                 "it does not read `ids`. For several, use "
                                 "op:\"flip_batch\" with locators:[{id, to_status}]"));
    }

    // ANTS-2126 — pass-headings roadmaps route to the heading-format
    // flip/annotate writer BEFORE the GFM to_status/note/locator guards
    // below, so the pass path owns its own validation (INV-3 bad_args for
    // a missing to_status / locator, INV-8 bad_args for an empty annotate
    // note — deliberately the documented code, where the GFM guard at the
    // note-empty check still emits missing_field; ANTS-2128 converges it).
    // ANTS-5334 — except where the store serves the project: then the pass is
    // written through the store like any other item (below, after the shared
    // to_status / note / locator guards), and the file is the render's output.
    // Writing the file there would put it behind the store, which the next
    // render then discards.
    // ANTS-6237 — the one read of the roadmap serves this probe and step 4;
    // a refusal from it waits until after the field checks.
    std::optional<RoadmapWriteTarget> passStoreTarget;
    const RlRoadmapFile located = rlLocateRoadmap(callerRaw);
    if (located.ok() && rlIsPassHeadings(located.markdown, located.callerCanonical)) {   // ANTS-3771
        QJsonDocument refusal;
        passStoreTarget = writeTargetOrRefusal(located.callerCanonical, located.markdown,
                                               &refusal);
        if (!refusal.isNull())
            return refusal;
        if (!passStoreTarget)
            return cmdRoadmapLogPassFlip(req, located.roadmapPath, located.markdown);
    }

    const QString toStatus =
        req.value(QStringLiteral("to_status")).toString();
    // to_status accepts either the word form or the emoji directly.
    // Unused under annotate (status is preserved).
    QString targetEmoji;
    // ANTS-3809 § 2.2 — the same choice as a lifecycle WORD, which is what
    // setItemField(itemPk, "status", …) takes. Resolved here beside the emoji
    // rather than mapped back from it later, so the two cannot disagree.
    QString targetStatusWord;
    if (annotateMode) {
        if (!toStatus.isEmpty()) {
            return rlErr(QStringLiteral("bad_op_combo"),
                QStringLiteral("roadmap_log: to_status is not accepted "
                               "under op:\"annotate\" — annotate leaves "
                               "status unchanged; use op:\"flip\" with a "
                               "`note` to change status and annotate in "
                               "one call"));
        }
    } else {
        if (toStatus.isEmpty()) {
            return rlErr(QStringLiteral("missing_field"),
                QStringLiteral("roadmap_log: to_status is required "
                               "under op:\"flip\""));
        }
        // ANTS-1932 — synonym expansion (case-insensitive). Accept the
        // natural English words a caller reaches for on the first try, mapping
        // them to the canonical form before the check below. The canonical
        // names + emojis remain the documented API; synonyms are accept-only.
        // ANTS-2126 — extracted to rlCanonicalToStatus (shared with the
        // pass-headings flip path).
        if (!rcResolveStatus(rlCanonicalToStatus(toStatus), &targetEmoji,
                             &targetStatusWord)) {
            return rlErr(QStringLiteral("bad_status"),
                QStringLiteral("roadmap_log: unknown to_status \"%1\" — "
                               "expected %2 (or one of %3); "
                               "synonyms also accepted: done/complete/completed "
                               "→ shipped, wip/in_progress → in-progress, "
                               "todo/open → planned, maybe/idea → considered")
                    .arg(rcdetail::sanitiseEcho(toStatus),
                         rcStatusWords().join(QStringLiteral(" / ")),
                         rcStatusGlyphs().join(QLatin1Char('/'))));
        }
    }

    // 1b. The note to append (ANTS-1793 flip-with-note / ANTS-1717
    //     annotate). Scrubbed identically to op:"append"'s body.
    //     Required + non-empty under annotate; optional under flip.
    QString note = req.value(QStringLiteral("note")).toString();
    // ANTS-1995 — reject an oversize note before the backtracking scrub.
    if (note.size() > kRcMaxNoteChars) {
        return rlErr(QStringLiteral("too_large"),
            QStringLiteral("roadmap_log: note exceeds %1-char cap (got %2)")
                .arg(kRcMaxNoteChars).arg(note.size()));
    }
    QStringList noteScrubbedNames;
    rcScrubLeakedToolXml(note, noteScrubbedNames);
    if (annotateMode && note.isEmpty()) {
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: op:\"annotate\" requires a "
                           "non-empty `note` to append to the bullet"));
    }
    // ANTS-4549 — here, before the locate and before either the format or the
    // backend split, so all three note-carrying ops and both backends give one
    // answer. The note is appended to the body and § 2.6 re-derives the trailer
    // columns from it, so a bare `Kind:` in prose rewrites a column the caller
    // never mentioned — op:"append" has refused exactly this as body_shadowed
    // since ANTS-3809 § 2.5, and this routes the note through that guard rather
    // than adding a second one.
    {
        QString shadowErr;
        if (rlNoteDeclaresTrailer(note, &shadowErr))
            return rlErr(QStringLiteral("body_shadowed"),
                QStringLiteral("roadmap_log: %1").arg(shadowErr));
    }
    // ANTS-4532 — after the guard above, never before it. Also before the
    // already-present check further down, so a re-run compares the same text it
    // would write.
    note = rlWrapNote(note);

    // 2. id_hint is bad_op_combo under op:"flip"/"annotate" — counter
    //    is consumed only when an anchor is injected, never explicitly
    //    requested. See ANTS-1428 spec § Counter file.
    if (req.contains(QStringLiteral("id_hint"))) {
        return rlErr(QStringLiteral("bad_op_combo"),
            QStringLiteral("roadmap_log: id_hint is not accepted under "
                           "op:\"flip\"/\"annotate\" — counter is "
                           "consumed only on anchor injection"));
    }

    // 3. Pick the locator. id wins over anchor (INV-12 explicit
    //    precedence); headline alongside id or anchor is bad_op_combo
    //    because there's no precedence rule for that combination.
    const QString locId =
        req.value(QStringLiteral("id")).toString();
    const QString locAnchor =
        req.value(QStringLiteral("anchor")).toString();
    const QString locHeadline =
        req.value(QStringLiteral("headline")).toString();
    // ANTS-4485 INV-6 — a lone `line_range` is refused locator_unsupported
    // on a store-backed project, which is not known until the roadmap is
    // read; a markdown project keeps this refusal unchanged.
    const bool lineRangeOnly = locId.isEmpty() && locAnchor.isEmpty() &&
        locHeadline.isEmpty() && req.contains(QStringLiteral("line_range"));
    if (locId.isEmpty() && locAnchor.isEmpty() &&
        locHeadline.isEmpty() && !lineRangeOnly) {
        return rlNoLocatorErr(annotateMode ? QStringLiteral("annotate")
                                           : QStringLiteral("flip"));
    }
    if (!locHeadline.isEmpty() &&
        (!locId.isEmpty() || !locAnchor.isEmpty())) {
        return rlErr(QStringLiteral("bad_op_combo"),
            QStringLiteral("roadmap_log: headline locator is not "
                           "permitted alongside id or anchor — pick "
                           "the canonical handle when one exists"));
    }
    // ANTS-3387 — an `id` locator that is id-token SHAPED but fails the
    // canonical PROJ-NNNN gate (e.g. a digit-leading prefix like
    // "3D_E-0022") is never adopted as a bullet id, so it can never match
    // on EITHER the GFM boldId path or the ants-v1 native path (which
    // refuses first with bullet_not_found — hence this format-independent
    // early guard, not a per-branch one). A bare bullet_not_found reads as
    // "the item vanished"; name the real cause. Shape-only, so a
    // conforming-but-absent id (INV-4) still gets the ordinary
    // bullet_not_found.
    if (rcIsNonconformingIdToken(locId)) {
        return rlErr(QStringLiteral("bad_id_format"),
            QStringLiteral("roadmap_log: \"%1\" is id-shaped but not a "
                           "canonical [PROJ-NNNN] token (roadmap-format.md "
                           "§ 3.5.1 requires a letter-leading prefix); it "
                           "can never match a bullet id — re-target by "
                           "`headline` (exact text) or `anchor`.")
                .arg(locId));
    }

    // 4. caller_cwd → ROADMAP.md → its text, read above.
    if (!located.ok())
        return rlErr(located.code, located.error);
    const RlFlipCall call{
        .req = &req, .annotateMode = annotateMode, .dryRun = dryRun,
        .note = note, .noteScrubbedNames = noteScrubbedNames,
        .targetEmoji = targetEmoji, .targetStatusWord = targetStatusWord,
        .locId = locId, .locAnchor = locAnchor, .locHeadline = locHeadline,
        .lineRangeOnly = lineRangeOnly, .located = &located};

    // ANTS-2126 — a markdown-served pass-headings roadmap was already routed
    // to cmdRoadmapLogPassFlip by the early gate above, so by here the roadmap
    // is GFM / ants-v1, or a STORE-served pass-headings roadmap (ANTS-5334).
    if (passStoreTarget)
        return rlFlipPassStore(call, *passStoreTarget);
    QStringList lines = located.markdown.split(QChar('\n'));
    if (std::optional<QJsonDocument> stored = rlFlipAntsV1Store(call, lines))
        return *stored;
    return rlFlipMarkdown(call, std::move(lines));
}

// ANTS-5334 — a STORE-served pass-headings roadmap: the pass is written
// through the store like any other item, located by its PASS-N-M id or
// heading tail.
QJsonDocument RemoteControl::rlFlipPassStore(const RlFlipCall &c,
                                             const RoadmapWriteTarget &target) {
    const QJsonObject &req = *c.req;
    const bool annotateMode = c.annotateMode;
    const bool dryRun = c.dryRun;
    const QString &note = c.note;
    const QStringList &noteScrubbedNames = c.noteScrubbedNames;
    const QString &targetEmoji = c.targetEmoji;
    const QString &targetStatusWord = c.targetStatusWord;
    const QString &locId = c.locId;
    const QString &locAnchor = c.locAnchor;
    const QString &locHeadline = c.locHeadline;
    const bool lineRangeOnly = c.lineRangeOnly;
    const QString &callerCanonical = c.located->callerCanonical;
    const QString &roadmapPath = c.located->roadmapPath;
    const QString &markdown = c.located->markdown;
    const RoadmapWriteTarget *passStoreTarget = &target;
    if (lineRangeOnly)   // ANTS-4485 INV-6
        return rlRefuseStoreLocator();
    // A pass has no anchor: it is addressed by its synthesised PASS-N-M id
    // or its heading tail, the pass writer's own locate rule.
    if (!locAnchor.isEmpty())
        return rlErr(QStringLiteral("bad_op_combo"),
            QStringLiteral("roadmap_log: a pass-headings roadmap has no "
                           "anchors — address the pass by `id` (PASS-N-M) "
                           "or `headline`"));
    QString passId, passHeadline;
    QJsonDocument refusal;
    if (!rlLocatePassInStore(*passStoreTarget->store, passStoreTarget->projectId,
                             markdown, locId, locHeadline, &passId,
                             &passHeadline, &refusal))
        return refusal;
    return rlStoreFlipOrAnnotate({
        .req = &req, .store = passStoreTarget->store,
        .projectId = passStoreTarget->projectId,
        .id = passId, .headline = passHeadline,
        .fileStatus = QString(),   // a pass's Status line is a keyword
        .format = QStringLiteral("pass-headings"),
        .fileName = QFileInfo(roadmapPath).fileName(),
        .annotateMode = annotateMode, .dryRun = dryRun,
        .note = note, .noteScrubbedNames = noteScrubbedNames,
        .targetStatusWord = targetStatusWord,
        .targetEmoji = targetEmoji,
        .callerCanonical = callerCanonical,
        .roadmapPath = roadmapPath});
}

// ANTS-4485 — on a store-backed ants-v1 project, locate in the STORE.
// (`lineRangeOnly` falls to the markdown refusal when this returns nothing.)
// The file is the render's output and can be behind it; an item
// roadmap_query returns must be writable. `anchor` keeps its file route,
// where ants-v1 refuses it as a format error. Nothing comes back when the
// roadmap is not ants-v1, an anchor is given, or the store does not serve it.
std::optional<QJsonDocument> RemoteControl::rlFlipAntsV1Store(
    const RlFlipCall &c, const QStringList &lines) {
    const QJsonObject &req = *c.req;
    const bool annotateMode = c.annotateMode;
    const bool dryRun = c.dryRun;
    const QString &note = c.note;
    const QStringList &noteScrubbedNames = c.noteScrubbedNames;
    const QString &targetEmoji = c.targetEmoji;
    const QString &targetStatusWord = c.targetStatusWord;
    const QString &locId = c.locId;
    const QString &locAnchor = c.locAnchor;
    const QString &locHeadline = c.locHeadline;
    const bool lineRangeOnly = c.lineRangeOnly;
    const QString &callerCanonical = c.located->callerCanonical;
    const QString &roadmapPath = c.located->roadmapPath;
    const QString &markdown = c.located->markdown;
    if (!locAnchor.isEmpty() ||
        RoadmapParse::detectRoadmapFormat(lines) != QStringLiteral("ants-v1"))
        return std::nullopt;
    QJsonDocument refusal;
    const auto target = writeTargetOrRefusal(callerCanonical, markdown, &refusal);
    if (!refusal.isNull())
        return refusal;
    if (target) {
        if (lineRangeOnly)
            return rlRefuseStoreLocator();
        const QVector<AntsV1Bullet> fileBullets = walkAntsV1Bullets(lines);
        QStringList fileIds, fileHeads;
        for (const AntsV1Bullet &b : fileBullets) {
            fileIds << b.id;
            fileHeads << b.headline;
        }
        const LocateOutcome at = rlLocateTarget(
            *target->store, target->projectId, locId, locHeadline,
            fileIds, fileHeads);
        if (!at.itemPk) {
            if (at.code == QLatin1String("store_failed"))
                return rlErr(at.code, at.error);
            return rlStoreLocateMiss(at, *target->store, target->projectId,
                                     locId, locHeadline);
        }
        QString fileStatus;
        for (const AntsV1Bullet &b : fileBullets)
            if (!at.id.isEmpty() && b.id == at.id) fileStatus = b.status;
        return rlStoreFlipOrAnnotate({
            .req = &req, .store = target->store,
            .projectId = target->projectId,
            .id = at.id, .headline = at.headline,
            .fileStatus = fileStatus,
            .format = QStringLiteral("ants-v1"),
            .fileName = QFileInfo(roadmapPath).fileName(),
            .annotateMode = annotateMode, .dryRun = dryRun,
            .note = note, .noteScrubbedNames = noteScrubbedNames,
            .targetStatusWord = targetStatusWord,
            .targetEmoji = targetEmoji,
            .callerCanonical = callerCanonical,
            .roadmapPath = roadmapPath});
    }
    return std::nullopt;
}

// The roadmap file itself: GFM bullets first, then ANTS-1441's ants-v1
// native walker, with an anchor injected on first touch (ANTS-1428).
QJsonDocument RemoteControl::rlFlipMarkdown(const RlFlipCall &c, QStringList lines) {
    const QJsonObject &req = *c.req;
    const bool annotateMode = c.annotateMode;
    const bool dryRun = c.dryRun;
    const QString &note = c.note;
    const QStringList &noteScrubbedNames = c.noteScrubbedNames;
    const QString &targetEmoji = c.targetEmoji;
    const QString &targetStatusWord = c.targetStatusWord;
    const QString &locId = c.locId;
    const QString &locAnchor = c.locAnchor;
    const QString &locHeadline = c.locHeadline;
    const bool lineRangeOnly = c.lineRangeOnly;
    const QString &callerCanonical = c.located->callerCanonical;
    const QString &roadmapPath = c.located->roadmapPath;
    const QString &markdown = c.located->markdown;
    const qint64 markdownBytes = markdown.toUtf8().size();

    if (lineRangeOnly)
        return rlNoLocatorErr(annotateMode ? QStringLiteral("annotate")
                                           : QStringLiteral("flip"));

    // 6. Walk GFM bullets first. If none found AND the file is big
    //    enough to be a real roadmap, fall through to ANTS-1441's
    //    ants-v1 native walker before refusing.
    const QVector<GfmBullet> bullets = walkGfmBullets(lines, rlDecl(callerCanonical));   // ANTS-3771

    // ANTS-3561 — apply an op:flip / op:annotate to a single, already-located
    // ants-v1 native bullet (index into `v1bullets`): status-emoji swap
    // (skipped under annotate) + optional note, then a dry_run preview or an
    // atomic write + success envelope. Shared by TWO locate sites — the
    // GFM-empty branch (a pure ants-v1 roadmap) and the GFM-no-match fallback
    // (a MIXED GFM+ants-v1 file whose target is an appended `- 📋 [ID]` emoji
    // bullet that walkGfmBullets never sees — the Vestige 3D_E-NNNN case).
    auto applyAntsV1FlipResult =
        [&](const QVector<AntsV1Bullet> &v1bullets, int matchIdx)
            -> QJsonDocument {
        const AntsV1Bullet &v1target = v1bullets.at(matchIdx);
        if (v1target.insideFenced) {
            return rlErr(QStringLiteral("anchor_unsafe_context"),
                QStringLiteral("roadmap_log: located bullet is "
                               "inside a fenced code block — "
                               "refusing to edit")
                    + rcFenceOpenerHint(v1target.fenceOpenLine));
        }
        // ANTS-3809 § 2.2 — the store path, at the TOP of this lambda and so
        // INSIDE the ants-v1 branch. Since ANTS-4485 the store is reached
        // first, by the block before the GFM walk, whenever detectRoadmapFormat
        // says ants-v1 and no `anchor` is given; this block serves what that
        // test did not claim, such as a mixed GFM + ants-v1 file. § 2.4 requires exactly that ordering: the
        // `anchor` locator's bad_op_combo is a FORMAT refusal and must run
        // ahead of the store-versus-markdown dispatch, or an anchor locator
        // would be matched against a field the store path fills as empty and
        // would silently match nothing. Locating is shared for the same reason
        // create_section shares its validation — on a migrated project the file
        // is the render's own output, so the same walk finds the same bullet.
        {
            // ANTS-3863 — from memory, NOT from the file: this op locates its
            // bullet by walking `markdown`, on the store path too (the file is
            // the render's own output), so the whole text is already in hand and
            // a file-backed provider here would read the roadmap a second time.
            QJsonDocument refusal;
            const auto target = writeTargetOrRefusal(callerCanonical, markdown, &refusal);
            if (!refusal.isNull())
                return refusal;
            if (target) {
                return rlStoreFlipOrAnnotate({
                    .req = &req, .store = target->store,
                    .projectId = target->projectId,
                    .id = v1target.id, .headline = v1target.headline,
                    .fileStatus = v1target.status,
                    .format = QStringLiteral("ants-v1"),
                    .fileName = QFileInfo(roadmapPath).fileName(),
                    .annotateMode = annotateMode, .dryRun = dryRun,
                    .note = note, .noteScrubbedNames = noteScrubbedNames,
                    .targetStatusWord = targetStatusWord,
                    .targetEmoji = targetEmoji,
                    .callerCanonical = callerCanonical,
                    .roadmapPath = roadmapPath});
            }
        }

        // Apply flip (skipped under annotate) + optional note, then
        // atomic write. applyAntsV1Flip edits the headline in place
        // (no line-count change), so appendBodyNote's firstLine
        // index stays valid when both run.
        const QString fromStatus = v1target.status;
        if (!annotateMode) {
            applyAntsV1Flip(lines, v1target, targetEmoji);
        }
        int noteLine = -1;
        bool noteAlreadyPresent = false;
        if (!note.isEmpty()) {
            noteLine = appendBodyNote(lines, v1target.firstLine, note,
                                      &noteAlreadyPresent);
        }
        const QString updated = lines.join(QChar('\n'));
        const qint64 newBytes = updated.toUtf8().size();
        // ants-v1 never injects an anchor, so anchorInjected stays false.
        QJsonObject out = rlFlipReply({
            .annotate = annotateMode, .format = QStringLiteral("ants-v1"),
            .file = QFileInfo(roadmapPath).fileName(), .line = v1target.firstLine,
            .id = v1target.id, .fromStatus = fromStatus,
            .toStatus = annotateMode ? fromStatus : targetEmoji,
            .noteGiven = !note.isEmpty(), .noteLine = noteLine,
            .noteAlreadyPresent = noteAlreadyPresent,
            .scrubbed = noteScrubbedNames,
            .echoCompact = rcReturnHeadlineOnly(req),
            .headline = v1target.headline,
            .dryRun = dryRun, .bytes = newBytes});
        if (dryRun)   // ROADMAP.md is left untouched
            return QJsonDocument(out);
        const qint64 sizeBefore = QFileInfo(roadmapPath).size();  // ANTS-3702
        if (const QString err = rlAtomicWrite(roadmapPath, updated); !err.isEmpty())
            return rlErr(QStringLiteral("roadmap_write_failed"), err);
        rcSetWriteBytes(out, sizeBefore, newBytes);
        return QJsonDocument(out);
    };

    if (bullets.isEmpty() &&
        markdownBytes > kRoadmapMinParseableSize) {
        // ANTS-1441 — try ants-v1 native format. Different bullet
        // shape (`- 📋 [ANTS-NNNN] **headline**`); no anchor
        // injection or counter use.
        const QVector<AntsV1Bullet> v1bullets = walkAntsV1Bullets(lines);
        if (!v1bullets.isEmpty()) {
            // Reject anchor locator (ants-v1 doesn't use caret anchors).
            if (!locAnchor.isEmpty()) {
                return rlErr(QStringLiteral("bad_op_combo"),
                    QStringLiteral("roadmap_log: anchor locator is not "
                                   "supported on ants-v1 native format "
                                   "— use `id` (e.g. \"ANTS-1394\") or "
                                   "`headline` instead"));
            }
            const QVector<int> v1matches =
                rlAntsV1Matches(v1bullets, locId, locHeadline);
            const int v1matchedCount = v1matches.size();
            if (v1matchedCount == 0 || v1matchedCount > 1) {
                const QJsonArray suggestions =
                    rlFileSuggestions(v1bullets, v1matches, locId, locHeadline);
                const QString code = (v1matchedCount == 0)
                    ? QStringLiteral("bullet_not_found")
                    : QStringLiteral("bullet_ambiguous");
                const QString msg = (v1matchedCount == 0)
                    ? QStringLiteral("roadmap_log: locator matched "
                                     "zero ants-v1 bullets")
                    : QStringLiteral("roadmap_log: locator matched "
                                     "%1 ants-v1 bullets — %2")
                        .arg(v1matchedCount)
                        .arg(rlNarrowAdvice(rlMatchedOf(v1bullets, v1matches),
                                            locId, locAnchor, locHeadline));
                return rlMatchErr(code, msg, v1matchedCount, suggestions);
            }
            // ANTS-3561 — the surgery + envelope is shared with the
            // mixed-file GFM-no-match fallback (see step 7 below).
            return applyAntsV1FlipResult(v1bullets, v1matches.first());
        }
        // Neither GFM nor ants-v1 — genuinely unrecognised.
        // (A pass-headings roadmap never gets here: it is routed to its
        // own writer before the file read — the ANTS-2126 route above.)
        // ANTS-1463 — append's gate (rlUnrecognisedFormat), with flip's own
        // error text. This branch's condition is the gate's, so it always
        // refuses. amend_body's two unrecognised_format refusals carry code
        // and error only.
        if (auto refusal = rlUnrecognisedFormat(roadmapPath, markdown, true,
                QStringLiteral(
                    "roadmap_log: \"%1\" parsed zero bullets from %2 bytes "
                    "(neither GFM-task-list nor ants-v1 native format "
                    "recognised) — cannot safely flip")
                        .arg(roadmapPath).arg(markdownBytes)))
            return *refusal;
    }

    // 7. Locator. id > anchor > headline.
    auto headlineHash = [](const QString &h) {
        return RoadmapParse::fnv1a64(RoadmapParse::normaliseHeadline(h));
    };
    QVector<int> matchIndices;
    if (!locId.isEmpty()) {
        for (int i = 0; i < bullets.size(); ++i) {
            if (bullets.at(i).boldId == locId) {
                matchIndices.append(i);
            }
        }
    } else if (!locAnchor.isEmpty()) {
        for (int i = 0; i < bullets.size(); ++i) {
            if (bullets.at(i).anchor == locAnchor) {
                matchIndices.append(i);
            }
        }
    } else {
        // ANTS-3378 — match against every headline form the bullet can be
        // located by (canonical roadmap_query headline, de-marked-up head,
        // bold-ID label, legacy raw head), not just the raw stored head.
        const quint64 needHash = headlineHash(locHeadline);
        for (int i = 0; i < bullets.size(); ++i) {
            if (rcGfmHeadlineMatchHashes(bullets.at(i).headline,
                                         bullets.at(i).boldId)
                    .contains(needHash)) {
                matchIndices.append(i);
            }
        }
    }
    const int matchedCount = matchIndices.size();
    // ANTS-2053 — a roadmap_query synthetic id (content-hash, 10 lowercase
    // base36 chars; emitted with synthetic:true for ID-less GFM bullets)
    // is NOT a roadmap_log locator: the write path matches on boldId, which
    // is empty for exactly those bullets. Rather than the generic
    // bullet_not_found + unrelated nearest-neighbour suggestions, refuse
    // with a targeted code that names the working `headline` / `anchor`
    // fallback. We do NOT resolve the hash here: the write-path GFM walker
    // and the read-path parser are separate code, so cross-parser hash
    // parity isn't guaranteed — naming the fallback is the honest fix.
    // Fires only on a zero-match locId (a real 10-char id would have
    // matched a bullet), so it never shadows a legitimate locator.
    if (matchedCount == 0 && !locId.isEmpty()) {
        static const QRegularExpression kSyntheticIdShape(
            QStringLiteral("^[0-9a-z]{10}$"));
        if (kSyntheticIdShape.match(locId).hasMatch()) {
            QJsonObject env;
            env["ok"]      = false;
            env["code"]    = QStringLiteral("synthetic_id_not_locatable");
            env["error"]   = QStringLiteral(
                "roadmap_log: \"%1\" looks like a roadmap_query synthetic "
                "id (content-hash for an ID-less bullet); those are not "
                "valid write locators. Re-target by `headline` (exact "
                "text) or `anchor`.").arg(locId);
            env["locator"] = locId;
            env["hint"]    = QStringLiteral(
                "Use the bullet's `headline` from the same roadmap_query "
                "result as the locator — or `headline_full` when the "
                "headline was truncated (ANTS-2075) — or a `line_range`. "
                "On a flip roadmap_log injects a durable caret anchor you "
                "can reuse next time.");
            return QJsonDocument(env);
        }
    }
    // ANTS-3561 — mixed-format fallback: a GFM-majority roadmap can carry
    // ants-v1 emoji bullets (`- 📋 [ID] **…**`) appended by op:append, which
    // walkGfmBullets does not recognise. When the GFM locator matched none
    // (and the caller used id/headline, not a GFM-only anchor), try the
    // ants-v1 walker before refusing — so those bullets stay addressable by
    // id/headline. Falls through to the GFM refusal below on any non-single
    // ants-v1 match, preserving the pure-GFM not-found path (incl. the
    // synthetic-id refusal above).
    if (matchedCount == 0 && locAnchor.isEmpty()) {
        const QVector<AntsV1Bullet> v1bullets = walkAntsV1Bullets(lines);
        if (!v1bullets.isEmpty()) {
            const QVector<int> v1matches =
                rlAntsV1Matches(v1bullets, locId, locHeadline);
            if (v1matches.size() == 1)
                return applyAntsV1FlipResult(v1bullets, v1matches.first());
        }
    }
    if (matchedCount == 0 || matchedCount > 1) {
        // Suggestions: for ambiguous, the actual matches (≤ 3); for
        // not-found, up to 3 nearest-neighbour bullets (rcRankHeadlines,
        // or rcRankIdsBySharedPrefix for an id locator).
        QJsonArray suggestions;
        if (matchedCount > 1) {
            for (int i = 0; i < matchIndices.size() &&
                            suggestions.size() < 3; ++i) {
                const auto &b = bullets.at(matchIndices.at(i));
                QJsonObject s;
                s["headline"] = b.headline;
                if (!b.anchor.isEmpty()) s["anchor"] = b.anchor;
                if (!b.boldId.isEmpty()) s["id"]     = b.boldId;
                suggestions.append(s);
            }
        } else if (!locId.isEmpty()) {
            // ANTS-3566 — ID locator: rank sibling bold-IDs by shared prefix,
            // not headline overlap with the id string (which surfaces every
            // bullet whose headline merely starts with the id's leading char).
            // Empty when nothing shares a prefix — no misleading suggestions.
            QStringList ids;
            for (const auto &b : bullets) ids.append(b.boldId);
            for (const int idx : rcRankIdsBySharedPrefix(ids, locId, 3)) {
                const auto &b = bullets.at(idx);
                QJsonObject s;
                s["headline"] = rcGfmCanonicalHeadline(b.headline);
                s["line"]     = b.firstLine + 1;
                if (!b.anchor.isEmpty()) s["anchor"] = b.anchor;
                if (!b.boldId.isEmpty()) s["id"]     = b.boldId;
                suggestions.append(s);
            }
        } else {
            // ANTS-3378 — rank against each bullet's CANONICAL headline (the
            // form roadmap_query reports), not the raw stored head with its
            // markdown, bold-ID and em-dash tail. Each suggestion carries the
            // bullet line so the caller can re-target precisely.
            const QString needle = !locHeadline.isEmpty()
                ? locHeadline : locAnchor;
            QStringList heads;
            for (const auto &b : bullets) heads.append(rcGfmCanonicalHeadline(b.headline));
            for (const int idx : rcRankHeadlines(heads, needle, 3)) {
                const auto &b = bullets.at(idx);
                QJsonObject s;
                s["headline"] = rcGfmCanonicalHeadline(b.headline);
                s["line"]     = b.firstLine + 1;
                if (!b.anchor.isEmpty()) s["anchor"] = b.anchor;
                if (!b.boldId.isEmpty()) s["id"]     = b.boldId;
                suggestions.append(s);
            }
        }
        const QString code = (matchedCount == 0)
            ? QStringLiteral("bullet_not_found")
            : QStringLiteral("bullet_ambiguous");
        // ANTS-4574 — name only the routes still open (rlNarrowAdvice).
        QString msg;
        if (matchedCount == 0) {
            msg = QStringLiteral("roadmap_log: locator matched zero bullets");
        } else {
            msg = (!locId.isEmpty()
                       ? QStringLiteral("roadmap_log: id \"%1\" matched %2 bullets — "
                                        "that id is not unique in this file; ")
                             .arg(locId).arg(matchedCount)
                       : QStringLiteral("roadmap_log: locator matched %1 bullets — ")
                             .arg(matchedCount))
                + rlNarrowAdvice(rlMatchedOf(bullets, matchIndices),
                                 locId, locAnchor, locHeadline);
        }
        return rlMatchErr(code, msg, matchedCount, suggestions);
    }
    const GfmBullet &target = bullets.at(matchIndices.first());

    // 8. Fenced-code refusal (INV-13).
    if (target.insideFenced) {
        return rlErr(QStringLiteral("anchor_unsafe_context"),
            QStringLiteral("roadmap_log: located bullet is inside a "
                           "fenced code block — cannot edit it safely "
                           "(anchor inject / flip / note append)")
                + rcFenceOpenerHint(target.fenceOpenLine));
    }

    // 9. Determine if anchor injection is needed (INV-5). Annotate
    //    never injects an anchor — it is purely additive prose.
    const bool needInjection = !annotateMode &&
        target.boldId.isEmpty() && target.anchor.isEmpty();

    // 10. If injection needed, derive prefix + consume counter.
    QString anchorToInject;
    qint64 newCounter = -1;
    QString counterPath;
    if (needInjection) {
        QString prefix = req.value(QStringLiteral("prefix_hint"))
                            .toString();
        if (prefix.isEmpty()) {
            prefix = RoadmapParse::leafIdPrefix(
                QFileInfo(callerCanonical).fileName());
        } else if (const auto bad = rlValidateIdPrefix(   // ANTS-6236
                       prefix, QStringLiteral("prefix_hint"))) {
            return *bad;
        }
        // ANTS-3350 — beside the RESOLVED roadmap, as op:"append" does. A
        // subdirectory caller resolved the roadmap in a parent, and the
        // counter lives there rather than under caller_cwd.
        counterPath = RoadmapFoldIn::counterPathIn(QFileInfo(roadmapPath).absolutePath());
        // An absent or empty counter reads as 0 (RlCounter says why).
        const RlCounter read = rlReadCounter(counterPath);
        if (read.failed())
            return rlErr(QStringLiteral("counter_read_failed"), read.error(counterPath));
        qint64 counter = read.value;
        // ANTS-5094 — floor to the anchors already in the file, so a fresh
        // clone (no counter file) or a stale counter never re-issues one.
        counter = std::max(counter, rlMaxGfmAnchorForPrefix(bullets, prefix));
        // Open Q 3 resolution: create on first use. counter == 0
        // → newCounter == 1.
        newCounter = counter + 1;
        const QString idPart = QStringLiteral("%1")
            .arg(newCounter, 4, 10, QLatin1Char('0'));
        anchorToInject =
            prefix.toLower() + QLatin1Char('-') + idPart;
    }

    // 11. Apply the surgery in-place on `lines`. applyGfmFlip is
    //     skipped under annotate (status preserved, no anchor); the
    //     note is appended after the body. applyGfmFlip edits the
    //     headline line in place (no line-count change) so the
    //     headlineLine index stays valid for appendBodyNote.
    if (!annotateMode) {
        applyGfmFlip(lines, target, targetEmoji, anchorToInject);
    }
    int noteLine = -1;
    bool noteAlreadyPresent = false;
    if (!note.isEmpty()) {
        noteLine = appendBodyNote(lines, target.headlineLine, note,
                                  &noteAlreadyPresent);
    }
    const QString updated = lines.join(QChar('\n'));
    const qint64 newBytes = updated.toUtf8().size();

    // GFM is reachable only on a file-backed project (a migrated project's
    // ROADMAP.md is the render's own ants-v1 output), so this arm always
    // patches the file.
    QJsonObject out = rlFlipReply({
        .annotate = annotateMode, .format = QStringLiteral("gfm"),
        .file = QFileInfo(roadmapPath).fileName(), .line = target.firstLine,
        .id = target.boldId, .fromStatus = target.status,
        .toStatus = annotateMode ? target.status : targetEmoji,
        .anchorInjected = !anchorToInject.isEmpty(),
        .noteGiven = !note.isEmpty(), .noteLine = noteLine,
        .noteAlreadyPresent = noteAlreadyPresent,
        .scrubbed = noteScrubbedNames,
        .echoCompact = rcReturnHeadlineOnly(req),
        .headline = target.headline,
        .dryRun = dryRun, .bytes = newBytes});
    if (!anchorToInject.isEmpty()) out["anchor"] = anchorToInject;
    if (needInjection && newCounter >= 0)
        out["counter"] = newCounter;

    // ANTS-2136 — the preview writes neither ROADMAP.md nor .roadmap-counter.
    if (dryRun)
        return QJsonDocument(out);

    // 12. Counter first — only when an anchor was injected (INV-8).
    // ANTS-5094: a failure refuses with ROADMAP.md untouched.
    if (needInjection && newCounter >= 0 &&
        !rlWriteCounter(counterPath, newCounter)) {
        return rlErr(QStringLiteral("counter_write_failed"),
            QStringLiteral("roadmap_log: atomic write of "
                           ".roadmap-counter failed"));
    }

    // 13. Write ROADMAP.md atomically.
    const qint64 sizeBefore = QFileInfo(roadmapPath).size();   // ANTS-3702
    if (const QString err = rlAtomicWrite(roadmapPath, updated); !err.isEmpty())
        return rlErr(QStringLiteral("roadmap_write_failed"), err);

    // 14. The write's own keys.
    rcSetWriteBytes(out, sizeBefore, newBytes);
    return QJsonDocument(out);
}

// ANTS-4097 — the wrapped paragraph an amend_body edit landed in, echoed
// on the success envelope. amend_body matches within one physical line, so
// changing a phrase that spans a hard-wrapped paragraph takes N calls; each
// one succeeds, each looks right in isolation, and the N-line paragraph they
// jointly produce is checked by nothing. {amended, body_line, bytes_written}
// has no view of it and there is no prompt to re-read precisely BECAUSE the
// calls succeeded. Returning the paragraph is the smallest thing that makes
// the joint result visible without re-reading the file.
// ANTS-4970 — a wrapped match (ANTS-4550) joins every line it spanned into
// line `at`, and the render does not re-wrap, so one line ended up several
// times the width of its neighbours. Re-wrap that line to the width the rest
// of the body already uses: its longest other line. A body with fewer than two
// other lines, or one already wider than any sane wrap, has no width to infer
// and is left alone. The line's own indentation starts the first piece; the
// rest take its hanging indent — past the marker when it opens a list item
// (ANTS-5677), its own indentation otherwise.
static QString rlRewrapLine(const QString &body, int at) {
    QStringList lines = body.split(QChar('\n'));
    if (at < 0 || at >= lines.size())
        return body;
    int width = 0, others = 0;
    for (int i = 0; i < lines.size(); ++i) {
        if (i == at || lines.at(i).trimmed().isEmpty())
            continue;
        width = std::max(width, int(lines.at(i).size()));
        ++others;
    }
    const QString line = lines.at(at);
    if (others < 2 || width < 40 || width > 120 || line.size() <= width)
        return body;
    int indentLen = 0;
    while (indentLen < line.size() && line.at(indentLen).isSpace()) ++indentLen;
    const QString indent = line.left(indentLen);
    static const QRegularExpression rxMarker(QStringLiteral("^(?:[-*+]|\\d+[.)]) +"));
    const QRegularExpressionMatch marker = rxMarker.match(line.mid(indentLen));
    const QString hanging =
        indent + QString(marker.hasMatch() ? marker.capturedLength() : 0, QChar(' '));
    QStringList wrapped;
    QString cur;
    const auto prefix = [&] { return wrapped.isEmpty() ? indent : hanging; };
    for (const QString &w : line.mid(indentLen).split(QChar(' '), Qt::SkipEmptyParts)) {
        if (!cur.isEmpty() && prefix().size() + cur.size() + 1 + w.size() > width) {
            wrapped << prefix() + cur;
            cur.clear();
        }
        cur = cur.isEmpty() ? w : cur + QChar(' ') + w;
    }
    if (!cur.isEmpty()) wrapped << prefix() + cur;
    lines.removeAt(at);
    for (int k = 0; k < wrapped.size(); ++k)
        lines.insert(at + k, wrapped.at(k));
    return lines.join(QChar('\n'));
}

// `editedIdx` is 0-based into `lines`; a bullet marker or a blank bounds the
// paragraph, so the run never spills into a neighbouring bullet.
static QString rcAmendedParagraph(const QStringList &lines, int editedIdx) {
    if (editedIdx < 0 || editedIdx >= lines.size()) return QString();
    const auto isBoundary = [](const QString &s) {
        const QString t = s.trimmed();
        return t.isEmpty() || t.startsWith(QStringLiteral("- ")) ||
               t.startsWith(QStringLiteral("* "));
    };
    int lo = editedIdx, hi = editedIdx;
    while (lo > 0 && !isBoundary(lines.at(lo - 1))) --lo;
    while (hi + 1 < lines.size() && !isBoundary(lines.at(hi + 1))) ++hi;
    QString out = lines.mid(lo, hi - lo + 1).join(QChar('\n'));
    if (out.size() > 2000) { out.truncate(2000); out += QStringLiteral("…"); }
    return out;
}

// ANTS-4808 — op:"set_body"'s store write. Its mutate is amend_body's with the
// match removed. Both write the body through
// rlWriteItemBody, as flip/annotate and rlCommitBodyEdits do, so none can come
// to disagree about what writing a body entails. The reply is set_body's own.
//
// Why the op exists at all. amend_body patches a MATCHED span, so a body whose
// text cannot be expressed as a match has no route back — and one project has
// carried about a kilobyte of garbled prose in a shipped roadmap item for
// exactly that reason, with a marker paragraph above it explaining why it is
// still there. Three separate reports ended at "there is no route at all".
//
// No confirmation argument, and that is a decision rather than an oversight.
// The op is a rescue, friction on it lands hardest on the caller already in
// trouble; the write is bounded by a locator like every other, the previous
// body is recorded in history, and the envelope echoes what was destroyed so
// the loss is visible in the reply rather than only in a later diff.
namespace {

// File-local rather than a member: RoadmapStore is deliberately incomplete in
// remotecontrol.h, and this takes everything it needs as parameters.
QJsonDocument rlSetBodyStore(
    RoadmapStore &store, qint64 projectId, qint64 itemPk,
    const RoadmapStore::ItemWrite &before, const QString &newBody,
    const QString &callerCanonical, const QString &roadmapPath,
    const QString &matchedId, bool dryRun,
    const QStringList &newTextScrubbedNames) {
    HistoryContext hist;
    hist.changedAt = rlHistoryStamp();
    QString deriveCode;
    QStringList keptColumns;

    const auto mutate = [&](QString *err) -> bool {
        // ANTS-7254 — a rescue still must not overwrite another session's
        // edit, nor record a stale body as the one it replaced.
        if (!rlItemUnchanged(store, itemPk, before, err, &deriveCode))
            return false;
        // The same re-derivation amend_body runs. Skipping it would let a
        // replacement silently change what the render emits: a body that
        // declared `Kind:` and no longer does hands the column back, and one
        // that newly declares it takes the column over.
        if (!rlWriteItemBody(store, itemPk, before, newBody, hist, err,
                             &keptColumns, &deriveCode))
            return false;
        return rlFlushHistory(store, hist, err);
    };

    RoadmapRender::Outcome outcome;
    QString writeErr;
    const auto r = RoadmapWrite::commitAndRender(
        store, projectId, rcProjectRootFor(callerCanonical), roadmapPath, dryRun, mutate,
        &outcome, &writeErr);
    QJsonObject env;
    if (rcRoadmapWriteRefused(env, r, writeErr, outcome)) {
        if (!deriveCode.isEmpty())
            env[QStringLiteral("code")] = deriveCode;
        return QJsonDocument(env);
    }
    rlAttachHistoryNote(env, store, hist);

    env[QStringLiteral("ok")]      = true;
    env[QStringLiteral("op")]      = QStringLiteral("set_body");
    env[QStringLiteral("format")]  = QStringLiteral("ants-v1");
    env[QStringLiteral("file")]    = QFileInfo(roadmapPath).fileName();
    env[QStringLiteral("amended")] = true;
    // What was destroyed, in the reply. A whole-body write is the one op whose
    // cost a caller cannot read off its own arguments.
    env[QStringLiteral("replaced_body_chars")] = before.body.size();
    env[QStringLiteral("body_chars")]          = newBody.size();
    if (!keptColumns.isEmpty()) {
        QJsonArray kept;
        for (const QString &c : std::as_const(keptColumns)) kept.append(c);
        env[QStringLiteral("trailer_columns_kept")] = kept;
    }
    if (!matchedId.isEmpty())
        env[QStringLiteral("id")] = matchedId;
    rcRoadmapWriteFields(env, outcome, dryRun);
    rcPutScrubbed(env, QStringLiteral("note_scrubbed_params"), newTextScrubbedNames);
    if (dryRun)
        env[QStringLiteral("dry_run")] = true;
    return QJsonDocument(env);
}

}  // namespace

namespace {

// ANTS-6239 — where amend_body's target sits in the markdown when the store
// did not locate it: GFM first, then ants-v1. `format` stays empty only on a
// refusal.
struct RlFileLocate {
    int     bodyAnchorLine = -1;
    int     reportLine     = -1;
    QString matchedId;
    QString matchedHeadline;   // ants-v1 only
    QString format;
};

// Returns the refusal envelope, or fills `out`. `bigEnough` is the file size
// past kRoadmapMinParseableSize, below which the ants-v1 walk is not tried.
std::optional<QJsonDocument> rlLocateInFile(
        const QStringList &lines, bool bigEnough, const QString &roadmapPath,
        const QString &callerCanonical, const QString &locId,
        const QString &locAnchor, const QString &locHeadline, RlFileLocate &out) {
    int &bodyAnchorLine      = out.bodyAnchorLine;
    int &reportLine          = out.reportLine;
    QString &matchedId       = out.matchedId;
    QString &matchedHeadline = out.matchedHeadline;
    QString &format          = out.format;

    const QVector<GfmBullet> bullets = walkGfmBullets(lines, rlDecl(callerCanonical));   // ANTS-3771
    if (!bullets.isEmpty()) {
        format = QStringLiteral("gfm");
        const quint64 need = RoadmapParse::fnv1a64(RoadmapParse::normaliseHeadline(locHeadline));
        QVector<int> m;
        if (!locId.isEmpty()) {
            for (int i = 0; i < bullets.size(); ++i)
                if (bullets.at(i).boldId == locId) m.append(i);
        } else if (!locAnchor.isEmpty()) {
            for (int i = 0; i < bullets.size(); ++i)
                if (bullets.at(i).anchor == locAnchor) m.append(i);
        } else {
            for (int i = 0; i < bullets.size(); ++i)
                if (rcGfmHeadlineMatchHashes(bullets.at(i).headline,
                                             bullets.at(i).boldId)
                        .contains(need)) m.append(i);
        }
        if (m.size() == 1) {
            const GfmBullet &t = bullets.at(m.first());
            if (t.insideFenced) {
                return rlErr(QStringLiteral("anchor_unsafe_context"),
                    QStringLiteral("roadmap_log: located bullet is inside a "
                                   "fenced code block — refusing to edit")
                        + rcFenceOpenerHint(t.fenceOpenLine));
            }
            // Anchor the body span at firstLine (the checkbox line), NOT
            // headlineLine: walkGfmBullets advances headlineLine past
            // indented non-metadata continuation lines (they count as
            // "headline content" for anchor placement), but for amend_body
            // those lines ARE part of the searchable body. firstLine+1 is the
            // true body start; the headline line itself is excluded from the
            // search (amendBodyExact starts at bodyAnchorLine+1).
            bodyAnchorLine = t.firstLine;
            reportLine     = t.firstLine + 1;
            matchedId      = t.boldId;
        } else {
            // ANTS-3565 — mixed-format fallback: a GFM-majority roadmap can
            // carry appended ants-v1 emoji bullets (`- 📋 [ID] **…**`) that
            // walkGfmBullets never sees. On a GFM zero-match for an
            // id/headline locator (anchor is GFM-only), try the ants-v1 walker
            // before refusing — mirrors cmdRoadmapLogFlip's step-7 fallback.
            // A GFM ambiguous match (>1) is a real GFM problem — do not fall
            // through.
            QVector<int> vm;
            QVector<AntsV1Bullet> v1;
            if (m.isEmpty() && locAnchor.isEmpty() &&
                bigEnough) {
                v1 = walkAntsV1Bullets(lines);
                vm = rlAntsV1Matches(v1, locId, locHeadline);
            }
            if (vm.size() != 1) {
                return rlMatchErr(m.isEmpty()
                        ? QStringLiteral("bullet_not_found")
                        : QStringLiteral("bullet_ambiguous"),
                    m.isEmpty()
                        ? QStringLiteral("roadmap_log: locator matched zero "
                                         "GFM bullets")
                        : QStringLiteral("roadmap_log: locator matched %1 GFM "
                                         "bullets — %2")
                            .arg(m.size())
                            .arg(rlNarrowAdvice(rlMatchedOf(bullets, m), locId,
                                                locAnchor, locHeadline)),
                    m.size(), rlFileSuggestions(bullets, m, locId, locHeadline));
            }
            const AntsV1Bullet &t = v1.at(vm.first());
            if (t.insideFenced) {
                return rlErr(QStringLiteral("anchor_unsafe_context"),
                    QStringLiteral("roadmap_log: located bullet is inside a "
                                   "fenced code block — refusing to edit")
                        + rcFenceOpenerHint(t.fenceOpenLine));
            }
            format         = QStringLiteral("ants-v1");
            bodyAnchorLine = t.firstLine;
            reportLine     = t.firstLine + 1;
            matchedId      = t.id;
        }
    } else if (bigEnough) {
        const QVector<AntsV1Bullet> v1 = walkAntsV1Bullets(lines);
        if (v1.isEmpty()) {
            return rlErr(QStringLiteral("unrecognised_format"),
                QStringLiteral("roadmap_log: \"%1\" parsed zero bullets "
                               "(neither GFM-task-list nor ants-v1 native "
                               "format)").arg(roadmapPath));
        }
        format = QStringLiteral("ants-v1");
        if (!locAnchor.isEmpty()) {
            return rlErr(QStringLiteral("bad_op_combo"),
                QStringLiteral("roadmap_log: anchor locator is not supported "
                               "on ants-v1 native format — use `id` or "
                               "`headline`"));
        }
        const QVector<int> m = rlAntsV1Matches(v1, locId, locHeadline);
        if (m.size() != 1) {
            return rlMatchErr(m.isEmpty()
                    ? QStringLiteral("bullet_not_found")
                    : QStringLiteral("bullet_ambiguous"),
                m.isEmpty()
                    ? QStringLiteral("roadmap_log: locator matched zero "
                                     "ants-v1 bullets")
                    : QStringLiteral("roadmap_log: locator matched %1 ants-v1 "
                                     "bullets — %2")
                        .arg(m.size())
                        .arg(rlNarrowAdvice(rlMatchedOf(v1, m), locId, locAnchor,
                                            locHeadline)),
                m.size(), rlFileSuggestions(v1, m, locId, locHeadline));
        }
        const AntsV1Bullet &t = v1.at(m.first());
        if (t.insideFenced) {
            return rlErr(QStringLiteral("anchor_unsafe_context"),
                QStringLiteral("roadmap_log: located bullet is inside a "
                               "fenced code block — refusing to edit")
                    + rcFenceOpenerHint(t.fenceOpenLine));
        }
        bodyAnchorLine  = t.firstLine;
        reportLine      = t.firstLine + 1;
        matchedId       = t.id;
        matchedHeadline = t.headline;
    } else {
        return rlErr(QStringLiteral("unrecognised_format"),
            QStringLiteral("roadmap_log: \"%1\" parsed zero bullets (neither "
                           "GFM-task-list nor ants-v1 native format)")
                .arg(roadmapPath));
    }
    return std::nullopt;
}

}  // namespace

namespace {

// One amend_headline, set_body or amend_body call, its arguments checked.
struct RlAmendCall {
    QString opName;                // the op the caller used (ANTS-4372)
    bool headlineMode = false;
    bool setBodyMode = false;
    bool dryRun = false;
    QString callerRaw;
    QString oldText;
    QString newText;               // scrubbed
    QStringList newTextScrubbedNames;
    QString locId, locAnchor, locHeadline;
    bool lineRangeOnly = false;    // ANTS-4485 INV-6
};

// Where the call's target was found, in the store or in the file.
struct RlAmendTarget {
    int     bodyAnchorLine = -1;   // file only
    int     reportLine     = -1;   // file only
    QString matchedId;
    // ANTS-3809 § 2.2 — the store path's step-2 locate keys on the headline, so
    // the ants-v1 branch keeps it rather than only the id.
    QString matchedHeadline;
    QString format;
};

// Steps 1 and 2: returns the refusal, or fills `c`.
std::optional<QJsonDocument> rlParseAmendCall(const QJsonObject &req, bool headlineMode,
                                              bool setBodyMode, RlAmendCall &c) {
    // ANTS-4372 — every message below names the op the CALLER used, so a
    // refusal from the shared machinery never tells them about an op they did
    // not call.
    const QString opName = setBodyMode  ? QStringLiteral("set_body")
                         : headlineMode ? QStringLiteral("amend_headline")
                                        : QStringLiteral("amend_body");

    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();

    // 1. caller_cwd + amend-specific fields.
    const QString callerRaw =
        req.value(QStringLiteral("caller_cwd")).toString();
    if (callerRaw.isEmpty()) {
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: caller_cwd is required"));
    }
    // to_status / id_hint are meaningless for amend_body (status is
    // preserved; no anchor injection, so the counter is never consumed).
    if (!req.value(QStringLiteral("to_status")).toString().isEmpty()) {
        return rlErr(QStringLiteral("bad_op_combo"),
            QStringLiteral("roadmap_log: to_status is not accepted under "
                           "op:\"%1\" — it leaves status unchanged; use "
                           "op:\"flip\" to change status").arg(opName));
    }
    if (req.contains(QStringLiteral("id_hint"))) {
        return rlErr(QStringLiteral("bad_op_combo"),
            QStringLiteral("roadmap_log: id_hint is not accepted under "
                           "op:\"%1\"").arg(opName));
    }
    const QString oldText = req.value(QStringLiteral("old_text")).toString();
    // ANTS-4808 — set_body replaces the WHOLE body, so `old_text` scopes
    // nothing. Refused rather than ignored: a caller who sent one believes the
    // write is bounded by it, and silently discarding it would destroy text
    // they thought they had protected.
    if (setBodyMode && !oldText.isEmpty()) {
        return rlErr(QStringLiteral("bad_op_combo"),
            QStringLiteral("roadmap_log: `old_text` is not accepted under "
                           "op:\"set_body\" — it replaces the entire body and "
                           "matches nothing. Use op:\"amend_body\" to replace "
                           "one span."));
    }
    if (!setBodyMode && oldText.isEmpty()) {
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: op:\"%1\" requires a non-empty "
                           "`old_text` — the exact substring to replace "
                           "inside the located bullet's %2")
                .arg(opName, headlineMode ? QStringLiteral("headline")
                                          : QStringLiteral("body")));
    }
    if (!req.contains(QStringLiteral("new_text"))) {
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: op:\"%1\" requires `new_text` "
                           "(may be an empty string to delete the matched "
                           "phrase)").arg(opName));
    }
    QString newText = req.value(QStringLiteral("new_text")).toString();
    // ANTS-1995 — cap both operands. old_text is matched with a linear
    // QString::count (no regex → no ReDoS) but is capped for sanity;
    // new_text is routed through rcScrubLeakedToolXml's backtracking scrub.
    // ANTS-4841 — set_body's new_text is a whole body and takes its own cap.
    const int newTextCap = setBodyMode ? kRcMaxSetBodyChars : kRcMaxNoteChars;
    if (oldText.size() > kRcMaxNoteChars ||
        newText.size() > newTextCap) {
        return rlErr(QStringLiteral("too_large"),
            QStringLiteral("roadmap_log: old_text / new_text exceeds %1-char "
                           "cap").arg(oldText.size() > kRcMaxNoteChars
                                          ? kRcMaxNoteChars : newTextCap));
    }
    QStringList newTextScrubbedNames;
    rcScrubLeakedToolXml(newText, newTextScrubbedNames);
    // ANTS-6641 — a headline is one line, on both backends: a line break in
    // `new_text` would end the bullet's head line and start new structure.
    if (headlineMode && (newText.contains(QLatin1Char('\n')) ||
                         newText.contains(QLatin1Char('\r'))))
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: op:\"amend_headline\" takes a "
                           "`new_text` with no line break — a headline is one "
                           "line"));
    // ANTS-4576 — `new_text` is caller prose landing in a body § 2.6 re-parses,
    // which is what a `note` is (ANTS-4549); one rule, one owner, named for the
    // argument it fired on. Body mode only: the headline is not a trailer
    // surface, and a guard stricter than the parser refuses text never at risk.
    // Here, beside the scrub, for ANTS-4549's reason — before the locate, the
    // format split and the backend split, so both backends give one answer.
    if (!headlineMode) {
        QString shadowErr;
        if (rcdetail::rlNoteDeclaresTrailer(newText, &shadowErr, "new_text"))
            return rlErr(QStringLiteral("body_shadowed"),
                         QStringLiteral("roadmap_log: %1").arg(shadowErr));
    }

    // 2. Locator (id > anchor > headline) — same rules as flip.
    const QString locId       = req.value(QStringLiteral("id")).toString();
    const QString locAnchor   = req.value(QStringLiteral("anchor")).toString();
    const QString locHeadline =
        req.value(QStringLiteral("headline")).toString();
    // ANTS-4485 INV-6 — as in op:"flip": a lone `line_range` is refused
    // locator_unsupported once the project is known to be store-backed.
    const bool lineRangeOnly = locId.isEmpty() && locAnchor.isEmpty() &&
        locHeadline.isEmpty() && req.contains(QStringLiteral("line_range"));
    const auto noLocator = [&] { return rlNoLocatorErr(opName); };
    if (locId.isEmpty() && locAnchor.isEmpty() && locHeadline.isEmpty() &&
        !lineRangeOnly)
        return noLocator();
    if (!locHeadline.isEmpty() &&
        (!locId.isEmpty() || !locAnchor.isEmpty())) {
        return rlErr(QStringLiteral("bad_op_combo"),
            QStringLiteral("roadmap_log: headline locator is not permitted "
                           "alongside id or anchor"));
    }
    c = RlAmendCall{
        .opName = opName, .headlineMode = headlineMode, .setBodyMode = setBodyMode,
        .dryRun = dryRun, .callerRaw = callerRaw, .oldText = oldText,
        .newText = newText, .newTextScrubbedNames = newTextScrubbedNames,
        .locId = locId, .locAnchor = locAnchor, .locHeadline = locHeadline,
        .lineRangeOnly = lineRangeOnly};
    return std::nullopt;
}

// Step 4 on a store-served pass-headings roadmap.
std::optional<QJsonDocument> rlLocatePassForAmend(const RlAmendCall &c, RoadmapStore &store,
                                                  qint64 projectId, const QString &markdown,
                                                  RlAmendTarget &t) {
    if (c.lineRangeOnly)   // ANTS-4485 INV-6
        return rlRefuseStoreLocator();
    if (!c.locAnchor.isEmpty())
        return rlErr(QStringLiteral("bad_op_combo"),
            QStringLiteral("roadmap_log: a pass-headings roadmap has no "
                           "anchors — address the pass by `id` (PASS-N-M) "
                           "or `headline`"));
    QJsonDocument refusal;
    if (!rlLocatePassInStore(store, projectId, markdown, c.locId, c.locHeadline,
                             &t.matchedId, &t.matchedHeadline, &refusal))
        return refusal;
    t.format = QStringLiteral("pass-headings");
    return std::nullopt;
}

// Step 4 on a store-backed ants-v1 project.
std::optional<QJsonDocument> rlLocateAntsV1ForAmend(const RlAmendCall &c, RoadmapStore &store,
                                                    qint64 projectId, const QStringList &lines,
                                                    RlAmendTarget &t) {
    if (c.lineRangeOnly)
        return rlRefuseStoreLocator();
    // ANTS-7351 — the file's bullets only diagnose a miss, so the
    // file is walked only then.
    LocateOutcome at = rlLocateTarget(store, projectId, c.locId, c.locHeadline, {}, {});
    if (!at.itemPk && at.code == QLatin1String("bullet_not_found")) {
        QStringList fileIds, fileHeads;
        for (const AntsV1Bullet &b : walkAntsV1Bullets(lines)) {
            fileIds << b.id;
            fileHeads << b.headline;
        }
        at = rlLocateTarget(store, projectId, c.locId, c.locHeadline, fileIds, fileHeads);
    }
    if (!at.itemPk) {
        if (at.code == QLatin1String("store_failed"))
            return rlErr(at.code, at.error);
        return rlStoreLocateMiss(at, store, projectId, c.locId, c.locHeadline);
    }
    t.matchedId       = at.id;
    t.matchedHeadline = at.headline;
    t.format          = QStringLiteral("ants-v1");
    return std::nullopt;
}

// The item a store-served amend edits, read before any of the three writes.
struct RlAmendStoreItem {
    RoadmapStore &store;
    qint64 projectId;
    qint64 itemPk;
    const RoadmapStore::ItemWrite &before;
    QString envFile;
    bool passStore;
    QString callerCanonical;
    QString roadmapPath;
};

// ANTS-5641 — a pass's status is its column, and the render rewrites
// the body's Status line to match it. So an edit that moves the
// status that line declares would be reverted in silence; refuse it
// and name the op that changes status.
QString rlPassStatusOf(const QString &passId, const QString &body) {
    QStringList block = body.split(QChar('\n'));
    block.prepend(QStringLiteral("#### Pass %1").arg(
        PassHeadingWrite::designatorFromPassId(passId)));
    const auto parsed = RoadmapParse::parsePassHeadingBlock(block);
    return parsed ? parsed->status : QString();
}

bool rlPassStatusMoved(const RlAmendStoreItem &item, const QString &passId,
                       const QString &newBody) {
    return item.passStore &&
           rlPassStatusOf(passId, newBody) != rlPassStatusOf(passId, item.before.body);
}

QJsonDocument rlPassStatusRefusal() {
    return rlErr(QStringLiteral("bad_args"),
        QStringLiteral("roadmap_log: that edit changes the status the "
                       "pass's `- **Status**:` line declares. The "
                       "status is the item's own field and the render "
                       "would put the line back; use op:\"flip\" to "
                       "change it"));
}

// ANTS-4668 / ANTS-4683 — headline mode writes the store COLUMN.
// The refusal this replaces reasoned about markdown: patching a
// rendered line a migrated project regenerates would be reverted
// by the next render. A write going through the store is the path
// op:"flip" and op:"annotate" already take, so that reasoning
// never reached it — and refusing left a headline immutable for
// the life of the item, while a headline STATES a finding and a
// finding can be refuted by later evidence.
//
// No counterpart to the markdown path's structural-prefix guard,
// deliberately: the column holds the headline TEXT alone — the
// marker, id brackets, status emoji and bold delimiters are
// composed by the render and are not in the value, so `new_text`
// has no prefix here to damage; a line break is refused above.
// Uniqueness IS enforced, for
// the reason it is on the body: a phrase occurring twice must not
// be clobbered on a guess.
QJsonDocument rlAmendHeadlineInStore(const RlAmendCall &c, const RlAmendTarget &t,
                                    const RlAmendStoreItem &item) {
    RoadmapStore &store = item.store;
    const qint64 itemPk = item.itemPk;
    const RoadmapStore::ItemWrite &before = item.before;
    const QString &oldText = c.oldText;
    const QString &newText = c.newText;
    const bool dryRun = c.dryRun;
    const QString &matchedId = t.matchedId;
    const qint64 projectId = item.projectId;
    const QString &callerCanonical = item.callerCanonical;
    const QString &roadmapPath = item.roadmapPath;
    const QString &envFile = item.envFile;
    const QString &opName = c.opName;
    const QString &format = t.format;
    const QStringList &newTextScrubbedNames = c.newTextScrubbedNames;

    const QString beforeHeadline = before.headline;
    const int hHits = beforeHeadline.count(oldText);
    if (hHits == 0) {
        QJsonObject env;
        env[QStringLiteral("ok")]   = false;
        env[QStringLiteral("code")] =
            QStringLiteral("headline_match_not_found");
        env[QStringLiteral("error")] =
            QStringLiteral("roadmap_log: `old_text` not found in "
                           "the headline of the located bullet");
        if (before.body.contains(oldText)) {
            env[QStringLiteral("hint")] =
                QStringLiteral("`old_text` occurs in the bullet's "
                               "BODY, which amend_headline does "
                               "not edit — op:\"amend_body\" does");
        }
        return QJsonDocument(env);
    }
    if (hHits > 1) {
        return rlErr(QStringLiteral("headline_match_ambiguous"),
            QStringLiteral("roadmap_log: `old_text` occurs %1 "
                           "times in the headline — narrow it to "
                           "a unique substring").arg(hHits));
    }
    // ANTS-6641 — the sanitising append gives a headline: control
    // characters dropped. Never cut: the text past a cut is lost from the
    // store, so an amend that takes a headline past append's 500 characters is
    // refused (ANTS-8134). An imported one already past them stays amendable.
    const int kHeadlineCap = rlFieldCap(QStringLiteral("headline"));
    const QString newHeadline = rcSanitizeBulletField(
        QString(beforeHeadline).replace(oldText, newText), 0);
    if (newHeadline.size() > kHeadlineCap && beforeHeadline.size() <= kHeadlineCap)
        return rlErr(QStringLiteral("too_large"),
            QStringLiteral("roadmap_log: that `new_text` makes the headline %1 "
                           "characters, over the %2 cap. Shorten it, or put "
                           "the detail in the body with op:\"amend_body\"")
                .arg(newHeadline.size()).arg(kHeadlineCap));
    // The one structural property the column DOES carry: a bullet
    // with no headline cannot be located by headline again, and
    // the render has nothing to emit for it.
    if (newHeadline.trimmed().isEmpty()) {
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: that `new_text` would "
                           "leave the headline empty — a bullet "
                           "with no headline cannot be located "
                           "again"));
    }

    HistoryContext hHist;      // ANTS-3822 § 2.5 — one op, one stamp
    hHist.changedAt = rlHistoryStamp();
    QString hCode;
    const auto hMutate = [&](QString *err) -> bool {
        // ANTS-7254 — newHeadline was built from this read.
        if (!rlItemUnchanged(store, itemPk, before, err, &hCode))
            return false;
        if (!store.setItemField(itemPk, QStringLiteral("headline"),
                                newHeadline,
                                QStringLiteral("asserted"), err))
            return false;
        hHist.record(itemPk, QStringLiteral("headline"),
                     beforeHeadline, newHeadline);
        // ANTS-4501 § 2.2 — an amend is a modification. No
        // `shipped` stamp: amend_headline cannot move the status.
        if (!rlStampModified(store, itemPk, err))
            return false;
        return rlFlushHistory(store, hHist, err);
    };

    RoadmapRender::Outcome hOutcome;
    QString hWriteErr;
    const auto hr = RoadmapWrite::commitAndRender(
        store, projectId, rcProjectRootFor(callerCanonical), roadmapPath, dryRun,
        hMutate, &hOutcome, &hWriteErr);
    QJsonObject env;
    if (rcRoadmapWriteRefused(env, hr, hWriteErr, hOutcome)) {
        if (!hCode.isEmpty())
            env[QStringLiteral("code")] = hCode;
        return QJsonDocument(env);
    }
    rlAttachHistoryNote(env, store, hHist);   // ANTS-3822 § 2.3.1

    env[QStringLiteral("ok")]       = true;
    env[QStringLiteral("op")]       = opName;
    env[QStringLiteral("format")]   = format;
    env[QStringLiteral("file")]     = envFile;
    env[QStringLiteral("amended")]  = true;
    // Echoed so the caller can read the joint result without a
    // re-query — the amend_body path's `body_paragraph` rationale.
    env[QStringLiteral("headline")] = newHeadline;
    if (!matchedId.isEmpty())
        env[QStringLiteral("id")] = matchedId;
    rcRoadmapWriteFields(env, hOutcome, dryRun);   // ANTS-4463
    rcPutScrubbed(env, QStringLiteral("note_scrubbed_params"), newTextScrubbedNames);
    if (dryRun)
        env[QStringLiteral("dry_run")] = true;
    return QJsonDocument(env);
}

// ANTS-4685 — WrapMatch::patchOnce on a stored body, retried with a bold
// Layman label made plain: the file shows a stored plain one bold, so text
// copied from the file misses. The label in `newText` follows, so the body
// keeps the form it had.
WrapMatch::Patch rlPatchStoredBody(const QString &body, const QString &oldText,
                                   const QString &newText) {
    const WrapMatch::Patch patch =
        WrapMatch::patchOnce(body, oldText, newText, WrapMatch::Indent::None);
    const QString plainOld = RoadmapRender::withPlainLaymanLabel(oldText);
    if (patch.hits > 0 || patch.structuredBlock || plainOld == oldText)
        return patch;
    return WrapMatch::patchOnce(body, plainOld,
                                RoadmapRender::withPlainLaymanLabel(newText),
                                WrapMatch::Indent::None);
}

// The miss refusal of amend_body's store path, with every hint that applies.
QJsonDocument rlStoreBodyMiss(const QString &oldText, const QString &matchedHeadline,
                              const RoadmapStore::ItemWrite &before) {
    QJsonObject env;
    env[QStringLiteral("ok")]    = false;
    env[QStringLiteral("code")]  = QStringLiteral("body_match_not_found");
    env[QStringLiteral("error")] =
        QStringLiteral("roadmap_log: `old_text` not found in the body of "
                       "the located bullet");
    const QString foldedOld = oldText.simplified();
    // ANTS-4667 — the trap this hint exists for: the trailer lines
    // are COMPOSED at render time from their own columns, and
    // roadmap_query include_body:true returns them INSIDE `body`.
    // So a caller reads one back verbatim, passes it as old_text,
    // and is told it is not there. Name the op that does reach it
    // rather than leaving a dead end. Not for a label the stored body holds:
    // amend_field refuses that one as field_shadowed_by_body.
    static const QStringList kTrailerLabels = {
        QStringLiteral("Layman:"), QStringLiteral("Kind:"),
        QStringLiteral("Source:"), QStringLiteral("Lanes:"),
        QStringLiteral("Evidence:")};
    QString hitLabel;
    for (const QString &lbl : kTrailerLabels)
        if (oldText.contains(lbl) && !before.body.contains(lbl)) {
            hitLabel = lbl;
            break;
        }
    if (!hitLabel.isEmpty()) {
        QJsonObject tenv;
        tenv[QStringLiteral("ok")]    = false;
        tenv[QStringLiteral("code")]  =
            QStringLiteral("body_match_not_found");
        tenv[QStringLiteral("error")] = QStringLiteral(
            "roadmap_log: `old_text` not found in the body of the "
            "located bullet");
        tenv[QStringLiteral("hint")] = QStringLiteral(
            "`old_text` names the trailer key \"%1\", and a trailer "
            "line is COMPOSED by the render from its own column — it "
            "is not in the stored body, even though "
            "roadmap_query include_body:true shows it inside `body`. "
            "Use op:\"amend_field\" with that column instead of "
            "declaring the key inside the body, which sets the column "
            "one-way and cannot be withdrawn.").arg(hitLabel);
        return QJsonDocument(tenv);
    }
    if (matchedHeadline.contains(oldText)) {
        // The residual's own failure mode, and the one a caller
        // coming from the markdown path will hit first.
        env[QStringLiteral("hint")] =
            QStringLiteral("`old_text` occurs in the bullet's HEADLINE, "
                           "which amend_body does not edit — the store "
                           "holds the body as the residual with the head "
                           "line stripped off");
    } else if (!foldedOld.isEmpty() &&
               before.body.simplified().contains(foldedOld)) {
        // ANTS-4550 — a wrapped phrase now matches, so folded-yet-
        // absent means the whitespace itself differs from anything
        // the rule spans (a `>` mid-word, a non-breaking space).
        env[QStringLiteral("hint")] =
            QStringLiteral("`old_text` matches the body only with its "
                           "whitespace folded away entirely — check for "
                           "a character inside it that is not plain "
                           "space, tab or newline");
    }
    // ANTS-4807 — show what the match was actually made against.
    // Every hint above names a cause someone already diagnosed;
    // this one answers the question underneath all of them, which
    // no hint can anticipate. Pressless spent eleven probes
    // narrowing a miss by bisecting old_text, reached a wrong
    // diagnosis, and could not have reached a right one: the
    // stored body is not the body roadmap_query include_body
    // returns (that one is rendered and re-parsed, so it carries
    // COMPOSED trailer lines), and nothing exposed the difference.
    //
    // The tail rather than the whole body: a miss is nearly always
    // at one end, the head is what a caller already has, and an
    // unbounded echo of a long body would be its own problem.
    {
        constexpr int kTailChars = 240;
        const QString &b = before.body;
        env[QStringLiteral("body_chars")] = b.size();
        env[QStringLiteral("body_tail")] =
            b.size() > kTailChars ? b.right(kTailChars) : b;
        if (b.size() > kTailChars)
            env[QStringLiteral("body_tail_truncated")] = true;
        // ANTS-7350 — one line; the old_text schema says the rest.
        env[QStringLiteral("body_tail_hint")] = QStringLiteral(
            "the end of the STORED body, verbatim; match old_text "
            "against it, not against include_body's rendered body");
    }
    return QJsonDocument(env);
}

QJsonDocument rlAmendBodyInStore(const RlAmendCall &c, const RlAmendTarget &t,
                                 const RlAmendStoreItem &item) {
    RoadmapStore &store = item.store;
    const qint64 itemPk = item.itemPk;
    const RoadmapStore::ItemWrite &before = item.before;
    const QString &oldText = c.oldText;
    const QString &newText = c.newText;
    const bool dryRun = c.dryRun;
    const QString &matchedId = t.matchedId;
    const qint64 projectId = item.projectId;
    const QString &callerCanonical = item.callerCanonical;
    const QString &roadmapPath = item.roadmapPath;
    const QString &envFile = item.envFile;
    const QString &opName = c.opName;
    const QString &format = t.format;
    const QStringList &newTextScrubbedNames = c.newTextScrubbedNames;

    // ANTS-4550 — the same seam amendBodyExact() runs, so the two
    // paths cannot answer one old_text differently. Indent::None:
    // the store holds the body as an UNINDENTED residual the render
    // indents on the way out, so prefixing here would double it.
    const WrapMatch::Patch patch =
        rlPatchStoredBody(before.body, oldText, newText);
    const int hits = patch.hits;
    if (patch.structuredBlock) return rlWrappedBlockErr();  // ANTS-4612
    if (hits == 0)
        return rlStoreBodyMiss(oldText, t.matchedHeadline, before);
    if (hits > 1) {
        return rlErr(QStringLiteral("body_match_ambiguous"),
            QStringLiteral("roadmap_log: `old_text` occurs %1 times in the "
                           "body — narrow it to a unique substring")
                .arg(hits));
    }
    const QString newBody =
        patch.wrapped ? rlRewrapLine(patch.text, patch.line) : patch.text;
    if (rlPassStatusMoved(item, matchedId, newBody))
        return rlPassStatusRefusal();
    // ANTS-4097 — echo the paragraph the edit landed in.
    const QString amendedPara =
        rcAmendedParagraph(newBody.split(QChar('\n')), patch.line);

    HistoryContext hist;              // ANTS-3822 § 2.5 — one op, one stamp
    hist.changedAt = rlHistoryStamp();
    QString deriveCode;               // ANTS-4577 — see the flip site
    QStringList keptColumns;

    const auto mutate = [&](QString *err) -> bool {
        if (!rlItemUnchanged(store, itemPk, before, err, &deriveCode))
            return false;
        // § 2.6 — all five keys, since amend_body supplies none.
        // `kept` (ANTS-4576): amend_body is the only op that can
        // REMOVE a declaration, so it is the only one with a kept
        // column to report.
        // ANTS-4501 § 2.2 — a body edit is a modification. No
        // `shipped` stamp: amend_body cannot move the status.
        if (!rlWriteItemBody(store, itemPk, before, newBody, hist, err,
                             &keptColumns, &deriveCode))
            return false;
        return rlFlushHistory(store, hist, err);
    };

    RoadmapRender::Outcome outcome;
    QString writeErr;
    const auto r = RoadmapWrite::commitAndRender(
        store, projectId, rcProjectRootFor(callerCanonical), roadmapPath, dryRun, mutate,
        &outcome, &writeErr);
    QJsonObject env;
    if (rcRoadmapWriteRefused(env, r, writeErr, outcome)) {
        if (!deriveCode.isEmpty())     // ANTS-4577
            env[QStringLiteral("code")] = deriveCode;
        return QJsonDocument(env);
    }
    rlAttachHistoryNote(env, store, hist);   // ANTS-3822 § 2.3.1

    env[QStringLiteral("ok")]      = true;
    env[QStringLiteral("op")]      = opName;
    env[QStringLiteral("format")]  = format;
    env[QStringLiteral("file")]    = envFile;
    env[QStringLiteral("amended")] = true;
    if (!amendedPara.isEmpty())
        env[QStringLiteral("body_paragraph")] = amendedPara;
    // ANTS-7001 — the whole body's size, before and after, beside the
    // one paragraph echoed, so the rest is seen to have survived.
    env[QStringLiteral("body_chars_before")] = before.body.size();
    env[QStringLiteral("body_chars")]        = newBody.size();
    // ANTS-4550 — the match straddled a hard-wrapped line break, so
    // the paragraph re-flowed; say so rather than let the next diff.
    if (patch.wrapped)
        env[QStringLiteral("wrapped_match")] = true;
    // ANTS-4970 — and the joined line was re-wrapped to the body's width.
    if (patch.wrapped && newBody != patch.text)
        env[QStringLiteral("rewrapped")] = true;
    // ANTS-4576 — the edit deleted a declaration of a NOT NULL column,
    // whose value therefore SURVIVES and is re-emitted canonically by
    // the render. Reported because it is the one outcome the caller
    // cannot read out of their own diff.
    if (!keptColumns.isEmpty()) {
        QJsonArray kept;
        for (const QString &col : std::as_const(keptColumns)) kept.append(col);
        env[QStringLiteral("trailer_columns_kept")] = kept;
    }
    if (!matchedId.isEmpty())
        env[QStringLiteral("id")] = matchedId;
    // No `line` / `body_line` / `bytes` — a store has no lines
    // (ANTS-3793 INV-2), and `body_line` was an index into the file.
    rcRoadmapWriteFields(env, outcome, dryRun);   // ANTS-4463
    rcPutScrubbed(env, QStringLiteral("note_scrubbed_params"), newTextScrubbedNames);
    if (dryRun)
        env[QStringLiteral("dry_run")] = true;
    return QJsonDocument(env);
}

// Step 5: reads the located item, then hands it to the op's own write.
QJsonDocument rlAmendInStore(const RlAmendCall &c, const RlAmendTarget &t,
                             RoadmapStore &store, qint64 projectId, bool passStore,
                             const QString &callerCanonical, const QString &roadmapPath) {
    RoadmapParse::BulletRecord rec;
    rec.id           = t.matchedId;
    rec.headlineFull = t.matchedHeadline;
    QString pkCode, pkErr;
    const auto itemPk =
        rlStoreItemPk(store, projectId, rec, &pkCode, &pkErr);
    if (!itemPk)
        return rlErr(pkCode, QStringLiteral("roadmap_log: %1").arg(pkErr));
    QString readErr;
    const auto before = store.readItem(*itemPk, &readErr);
    if (!before)
        return rlErr(QStringLiteral("store_failed"), readErr);
    // ANTS-5641 — the envelope names the file actually resolved
    // (RetroDB's is lowercase `roadmap.md`, ANTS-4116; ANTS-7272).
    const QString envFile = QFileInfo(roadmapPath).fileName();
    const RlAmendStoreItem item{store, projectId, *itemPk, *before, envFile,
                                passStore, callerCanonical, roadmapPath};

    if (c.headlineMode)
        return rlAmendHeadlineInStore(c, t, item);

    // ANTS-4808 — set_body writes the column outright. No match, so
    // none of the miss/ambiguity machinery below applies; everything
    // after the new text is decided is shared, which is the point of
    // it being a mode rather than its own handler.
    if (c.setBodyMode) {
        if (rlPassStatusMoved(item, t.matchedId, c.newText))
            return rlPassStatusRefusal();
        QJsonObject sb = rlSetBodyStore(store, projectId, *itemPk, *before,
                              c.newText, callerCanonical, roadmapPath,
                              t.matchedId, c.dryRun, c.newTextScrubbedNames).object();
        if (sb.value(QStringLiteral("ok")).toBool()) {
            sb[QStringLiteral("format")] = t.format;
            sb[QStringLiteral("file")]   = envFile;
        }
        return QJsonDocument(sb);
    }
    return rlAmendBodyInStore(c, t, item);
}

// Only the bullet's first line is searched: text on a GFM headline's
// continuation lines refuses as not found. Uniqueness is enforced,
// for the same reason it is on the body — a phrase occurring twice
// must not be clobbered on a guess.
std::optional<QJsonDocument> rlPatchHeadlineLine(const RlAmendCall &c, QStringList &lines,
                                                 int bodyAnchorLine, int &hits,
                                                 int &editedLine) {
    const QString &oldText = c.oldText;
    const QString &newText = c.newText;
    if (bodyAnchorLine >= 0 && bodyAnchorLine < lines.size()) {
        const QString before = lines.at(bodyAnchorLine);
        hits = before.count(oldText);
        if (hits == 1) {
            const QString after = QString(before).replace(oldText, newText);
            // The guard that makes this op SAFER than the hand-edit it
            // replaces: the id, its brackets, the status emoji and the
            // bold delimiters are structure, not prose. Altering them
            // orphans the id or breaks the parse every query verb depends
            // on — and a caller doing this by hand has nothing stopping
            // them.
            static const QRegularExpression prefixRe(
                QStringLiteral(R"(^(\s*[-*]\s*\S*\s*(?:\[[^\]]+\]\s*)?\*\*))"));
            const auto pb = prefixRe.match(before);
            const auto pa = prefixRe.match(after);
            if (pb.hasMatch() &&
                (!pa.hasMatch() || pa.captured(1) != pb.captured(1))) {
                return rlErr(QStringLiteral("bad_args"),
                    QStringLiteral("roadmap_log: that `new_text` would "
                                   "alter the bullet's structural prefix "
                                   "(\"%1\") — the marker, id brackets or "
                                   "bold delimiters. Editing those orphans "
                                   "the id or breaks the parse the query "
                                   "verbs depend on; amend_headline edits "
                                   "the headline TEXT only.")
                        .arg(pb.captured(1).trimmed()));
            }
            lines[bodyAnchorLine] = after;
            editedLine = bodyAnchorLine + 1;   // 1-based
        }
    }
    return std::nullopt;
}

// The miss refusal of the markdown path.
QJsonDocument rlMarkdownMiss(const RlAmendCall &c, const QString &markdown, int reportLine) {
    const bool headlineMode = c.headlineMode;
    const QString &oldText = c.oldText;
    // ANTS-3467 — distinguish the two common failure modes so the caller
    // self-corrects instead of concluding the text is absent: (a) the
    // phrase exists in ROADMAP.md but outside this bullet's block (wrong
    // bullet targeted); (b) the phrase exists elsewhere only with its
    // whitespace folded, because a wrapped phrase inside this bullet
    // already matches (ANTS-4550).
    QJsonObject env;
    env[QStringLiteral("ok")]    = false;
    // ANTS-4372 — the refusal codes name the surface the caller asked
    // for; `body_match_not_found` from an amend_headline call reads as a
    // different op's error.
    env[QStringLiteral("code")]  =
        headlineMode ? QStringLiteral("headline_match_not_found")
                     : QStringLiteral("body_match_not_found");
    env[QStringLiteral("error")] =
        QStringLiteral("roadmap_log: `old_text` not found in the %1 of "
                       "the located bullet")
            .arg(headlineMode ? QStringLiteral("headline")
                              : QStringLiteral("body"));
    const QString foldedOld = oldText.simplified();
    if (markdown.contains(oldText)) {
        env[QStringLiteral("hint")] =
            QStringLiteral("`old_text` occurs in ROADMAP.md but outside "
                           "the located bullet's body block (bullet at "
                           "line %1) — verify you targeted the right "
                           "bullet").arg(reportLine);
    } else if (!headlineMode && !foldedOld.isEmpty() &&
               markdown.simplified().contains(foldedOld)) {
        // ANTS-4550 — a wrapped phrase inside the located bullet now
        // MATCHES, so reaching here with the text present-but-folded
        // means it is present somewhere else: another bullet, or the
        // headline this op does not edit.
        env[QStringLiteral("hint")] =
            QStringLiteral("`old_text` is present in ROADMAP.md only "
                           "with its whitespace folded, and outside this "
                           "bullet's body — check the id, and note that "
                           "amend_body does not edit a headline "
                           "(op:\"amend_headline\" does)");
    }
    return QJsonDocument(env);
}

// Steps 6 and 7: patch the file's lines and write them.
QJsonDocument rlAmendInMarkdown(const RlAmendCall &c, const RlAmendTarget &t,
                                QStringList lines, const QString &markdown,
                                const QString &roadmapPath) {
    const bool headlineMode = c.headlineMode;
    const bool dryRun = c.dryRun;
    const QString &opName = c.opName;
    const QString &format = t.format;
    const int reportLine = t.reportLine;
    const QString &matchedId = t.matchedId;
    const QStringList &newTextScrubbedNames = c.newTextScrubbedNames;

    // 6. Patch. Body span, or — ANTS-4372 — the headline LINE itself.
    int editedLine = -1;
    int hits = 0;
    // ANTS-4550 — set when the match straddled a hard-wrapped line break, so
    // the caller learns the paragraph re-flowed rather than discovering it in
    // the next diff.
    bool wrappedMatch = false;
    if (headlineMode) {
        if (auto refusal = rlPatchHeadlineLine(c, lines, t.bodyAnchorLine, hits, editedLine))
            return *refusal;
    } else {
        hits = amendBodyExact(lines, t.bodyAnchorLine, c.oldText, c.newText,
                              &editedLine, &wrappedMatch);
    }
    if (hits < 0) return rlWrappedBlockErr();   // ANTS-4612
    if (hits == 0)
        return rlMarkdownMiss(c, markdown, reportLine);
    if (hits > 1) {
        return rlErr(headlineMode
                         ? QStringLiteral("headline_match_ambiguous")
                         : QStringLiteral("body_match_ambiguous"),
            QStringLiteral("roadmap_log: `old_text` occurs %1 times in the "
                           "%2 — narrow it to a unique substring")
                .arg(hits)
                .arg(headlineMode ? QStringLiteral("headline")
                                  : QStringLiteral("body")));
    }

    const QString updated = lines.join(QChar('\n'));

    // 7. dry_run preview / atomic write + envelope.
    const qint64 sizeBefore = QFileInfo(roadmapPath).size();   // ANTS-3702
    auto buildEnvelope = [&](bool preview, qint64 byteCount) {
        QJsonObject out;
        out["ok"]        = true;
        out["op"]        = opName;
        out["format"]    = format;
        out["file"]      = QFileInfo(roadmapPath).fileName();
        out["line"]      = reportLine;
        out["body_line"] = editedLine + 1;
        out["amended"]   = true;
        // ANTS-4097 — echo the paragraph the edit landed in.
        const QString para = rcAmendedParagraph(lines, editedLine);
        if (!para.isEmpty()) out["body_paragraph"] = para;
        // ANTS-4550 — a wrapped match re-flows the lines it spanned into one.
        if (wrappedMatch) out["wrapped_match"] = true;
        if (preview) { out["dry_run"] = true; out["bytes"] = byteCount; }
        else         { rcSetWriteBytes(out, sizeBefore, byteCount); }
        if (!matchedId.isEmpty()) out["id"] = matchedId;
        rcPutScrubbed(out, QStringLiteral("note_scrubbed_params"), newTextScrubbedNames);
        return QJsonDocument(out);
    };

    if (dryRun) {
        return buildEnvelope(true,
            static_cast<qint64>(updated.toUtf8().size()));
    }
    if (const QString err = rlAtomicWrite(roadmapPath, updated); !err.isEmpty())
        return rlErr(QStringLiteral("roadmap_write_failed"), err);
    return buildEnvelope(false, static_cast<qint64>(updated.toUtf8().size()));
}

}  // namespace

// ANTS-3406 — roadmap_log op:"amend_body". Locate a bullet (id > anchor
// > headline, same rules as flip) and replace an exact substring of its
// continuation body (`old_text` → `new_text`), guarded by
// amendBodyExact's single-occurrence uniqueness check so it can never
// silently clobber unrelated prose. ANTS-4550 — "exact" is exact apart
// from whitespace runs, which match across a hard-wrapped line break on a
// second pass taken only when the exact one finds nothing. Standalone
// handler — deliberately NOT threaded into the delicate flip/annotate path
// (ANTS-2059 history); it reuses the free walk/scrub/write helpers so
// flip/annotate stay untouched. The same handler serves amend_headline
// (headlineMode) and set_body (setBodyMode), which replaces the whole body.
// m_main-independent (caller_cwd + filesystem only).
QJsonDocument RemoteControl::cmdRoadmapLogAmendBody(const QJsonObject &req,
                                                    bool headlineMode,
                                                    bool setBodyMode) {
    // ANTS-4808 — set_body is a third mode of this handler rather than its own
    // TU: it locates a bullet, writes the body column and re-derives the
    // trailers exactly as amend_body does. Only the step that decides the new
    // text differs, and duplicating the rest is how the two would come to
    // disagree about what a body write costs.
    RlAmendCall c;
    if (auto refusal = rlParseAmendCall(req, headlineMode, setBodyMode, c))
        return *refusal;

    // 3. caller_cwd → ROADMAP.md → its text.
    const RlRoadmapFile located = rlLocateRoadmap(c.callerRaw);
    if (!located.ok())
        return rlErr(located.code, located.error);
    const QString &callerCanonical = located.callerCanonical;
    const QString &roadmapPath = located.roadmapPath;
    const QString &markdown = located.markdown;

    // Pass-headings roadmaps store bodies under #### Pass headings, not
    // indented bullet continuation lines — refuse clearly rather than
    // mis-edit (parity with the ANTS-2031 format gate).
    // ANTS-5641 — except where the store serves the project: then the pass is
    // located by the pass writer's own rule and edited through the store path
    // below, exactly as op:flip does (ANTS-5334).
    const bool passHeadings =
        rlIsPassHeadings(markdown, callerCanonical);
    std::optional<RoadmapWriteTarget> passStoreTarget;
    if (passHeadings) {
        QJsonDocument refusal;
        passStoreTarget = writeTargetOrRefusal(callerCanonical, markdown, &refusal);
        if (!refusal.isNull())
            return refusal;
        if (!passStoreTarget)
            return rlErr(QStringLiteral("unsupported_format"),
                // ANTS-5396 — name the whole remedy.
                QStringLiteral("roadmap_log: op:\"%1\" is not supported on a "
                               "pass-headings roadmap the store does not serve. "
                               "Edit the roadmap file by hand").arg(c.opName));
    }

    QStringList lines = markdown.split(QChar('\n'));

    // 4. Locate the target's headline line (body span anchor) + the
    //    1-based bullet line + id. GFM first; fall through to ants-v1 for
    //    a big-enough file (mirrors cmdRoadmapLogFlip's format detection).
    RlAmendTarget t;
    // ANTS-4485 — on a store-backed ants-v1 project an id or headline locates
    // in the STORE, so an item absent from the file is still editable. The
    // store branch below needs only the id, headline and format.
    bool storeLocated = false;
    if (passStoreTarget) {
        if (auto refusal = rlLocatePassForAmend(c, *passStoreTarget->store,
                                                passStoreTarget->projectId, markdown, t))
            return *refusal;
        storeLocated = true;
    } else if (c.locAnchor.isEmpty() &&
        RoadmapParse::detectRoadmapFormat(lines) == QStringLiteral("ants-v1")) {
        QJsonDocument refusal;
        const auto target = writeTargetOrRefusal(callerCanonical, markdown, &refusal);
        if (!refusal.isNull())
            return refusal;
        if (target) {
            if (auto miss = rlLocateAntsV1ForAmend(c, *target->store, target->projectId,
                                                   lines, t))
                return *miss;
            storeLocated = true;
        }
    }
    if (c.lineRangeOnly)
        return rlNoLocatorErr(c.opName);

    if (!storeLocated) {   // ANTS-6239
        RlFileLocate found;
        if (auto refusal = rlLocateInFile(lines, markdown.toUtf8().size() > kRoadmapMinParseableSize,
                                          roadmapPath, callerCanonical, c.locId,
                                          c.locAnchor, c.locHeadline, found))
            return *refusal;
        t.bodyAnchorLine  = found.bodyAnchorLine;
        t.reportLine      = found.reportLine;
        t.matchedId       = found.matchedId;
        t.matchedHeadline = found.matchedHeadline;
        t.format          = found.format;
    }

    // 5. ANTS-3809 § 2.2 — the store path, after the locate and before the
    // markdown patch below. ants-v1 only (§ 5), which the format gate above
    // has already decided.
    //
    // The uniqueness guarantee is re-evaluated over DIFFERENT TEXT, and that is
    // a behaviour change worth stating rather than discovering. In markdown the
    // two refusals count over the bullet's continuation lines as they sit in
    // the file; here they count over `item.body`, which ANTS-3808 § 2.1 makes
    // the RESIDUAL — the head line's content stripped off. So an `old_text`
    // that overlapped the headline stops matching, and one whose only second
    // occurrence was in the head line stops being ambiguous. Both refusals stay
    // loud; neither silently edits the wrong text. The residual is also the
    // right target, because it is what the render writes back.
    // ANTS-5641 — and a store-served pass-headings roadmap, located above.
    const bool passStore = t.format == QStringLiteral("pass-headings");
    if (t.format == QStringLiteral("ants-v1") || passStore) {
        // ANTS-3863 — from memory: `markdown` is already read and this op
        // needs all of it regardless of backend.
        QJsonDocument refusal;
        const auto target = writeTargetOrRefusal(callerCanonical, markdown, &refusal);
        if (!refusal.isNull())
            return refusal;
        if (target)
            return rlAmendInStore(c, t, *target->store, target->projectId, passStore,
                                  callerCanonical, roadmapPath);
    }

    return rlAmendInMarkdown(c, t, std::move(lines), markdown, roadmapPath);
}

namespace {

// ANTS-5385 — one field change, validated and normalised before any
// store is opened. Split out of op:"amend_field" so op:"amend_field_batch"
// runs the same checks on each entry rather than a copy of them.
struct RlFieldChange {
    QString     id;
    QString     field;
    QString     stored;     // the form setItemField wants
    QString     display;    // the form echoed back
    QStringList evNotPath;  // ANTS-4527
    QJsonObject sourceWarning;  // rlSourceAdvisory() of a `source` value
    RoadmapParse::Priority priority;  // field "priority"; band 0 clears it
};

// Reads `id`, `field` and `value` from `src` — the request, or one batch
// entry. Returns a refusal, or an empty object when `out` is filled.
// ANTS-6641 — `opName` is the op the caller sent, which the refusals name.
QJsonObject rlPrepareFieldChange(const QJsonObject &src, RlFieldChange *out,
                                 const QString &opName) {
    const QString id    = src.value(QStringLiteral("id")).toString().trimmed();
    const QString field = src.value(QStringLiteral("field")).toString().trimmed();
    if (id.isEmpty())
        return mcp::refusal(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: op:\"%1\" needs `id` — the store's "
                           "own key, and the only locator it takes").arg(opName));
    // ANTS-8039 — `priority` is not a trailer field: its value is a number and
    // it has a reason beside it.
    const bool isPriority = field == QLatin1String("priority");
    if (!isPriority && src.contains(QStringLiteral("priority_reason")))
        return mcp::refusal(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: `priority_reason` goes with field:\"priority\""));
    // A new column here needs a branch in BOTH ternary chains below
    // (`tm` and `oldValue`): each falls through to `evidence`.
    const QStringList &kEditable = RoadmapParse::trailerFields();
    if (!isPriority && !kEditable.contains(field)) {
        return mcp::refusal(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: `field` must be one of %1, priority, or "
                           "`section` to move the item. `headline` is op:\"amend_headline\" "
                           "and `status` is op:\"flip\"; body prose is "
                           "op:\"amend_body\".").arg(kEditable.join(QStringLiteral(", "))));
    }
    if (!src.contains(QStringLiteral("value")))
        return mcp::refusal(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: op:\"%1\" needs `value` (the key must "
                           "be present; for layman an empty string clears the "
                           "column, and for priority null does)").arg(opName));
    if (isPriority) {
        const QJsonObject args{
            {field, src.value(QStringLiteral("value"))},
            {QStringLiteral("priority_reason"), src.value(QStringLiteral("priority_reason"))}};
        QString code;
        if (const QString why = rlReadPriorityArgs(args, &out->priority, &code); !why.isEmpty())
            return mcp::refusal(code,
                QStringLiteral("roadmap_log: %1").arg(why));
        out->id    = id;
        out->field = field;
        out->display = rlPriorityText(out->priority);
        return {};
    }
    if (src.value(QStringLiteral("value")).isDouble())
        return mcp::refusal(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: `value` for %1 is text; only `priority` "
                           "takes a number").arg(field));

    const bool isList = (field == QLatin1String("lanes") ||
                         field == QLatin1String("evidence"));

    // The stored form setItemField wants: canonical JSON text for the two list
    // columns, prose for the other three. An array is the shape a caller
    // reaches for and a comma string is the shape the trailer line uses, so
    // both are accepted rather than making one of them an error.
    QString stored;
    QString display;
    QStringList evNotPath;                       // ANTS-4527
    QJsonObject sourceWarning;
    if (isList) {
        QStringList items;
        // ANTS-5094 — each element gets append's sanitising (rlFillItemBody):
        // control characters dropped, a newline or comma folded to a space;
        // one over the cap is refused below. Stored raw, a newline published an extra line in
        // ROADMAP.md and a comma split the element in two. ANTS-6641 — lanes
        // as well as evidence.
        QString overCap;
        const auto addItem = [&](const QString &raw) {
            if (overCap.isEmpty()) overCap = rlFieldOverCap(field, raw);
            QString t = rcSanitizeBulletField(raw, 0);
            t.replace(QChar('\n'), QChar(' '));
            t.replace(QChar(','), QChar(' '));
            t = t.trimmed();
            if (!t.isEmpty()) items << t;
        };
        const QJsonValue v = src.value(QStringLiteral("value"));
        if (v.isArray()) {
            for (const auto elems = v.toArray(); const QJsonValue &e : elems) {
                if (!e.isString())
                    return mcp::refusal(QStringLiteral("bad_args"),
                        QStringLiteral("roadmap_log: `value` for %1 must be an "
                                       "array of strings").arg(field));
                addItem(e.toString());
            }
        } else {
            const QStringList parts = v.toString().split(QChar(','));
            for (const QString &t : parts)
                addItem(t);
        }
        if (!overCap.isEmpty())
            return mcp::refusal(QStringLiteral("too_large"),
                QStringLiteral("roadmap_log: %1").arg(overCap));
        QJsonArray arr;
        for (const QString &t : std::as_const(items)) arr.append(t);
        stored  = QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
        display = items.join(QStringLiteral(", "));
        // ANTS-4527 — this op normalises the list itself rather than going
        // through rlFillItemBody, so the advisory is raised here too.
        if (field == QLatin1String("evidence"))
            for (const QString &e : std::as_const(items))
                if (!rlEvidenceLooksLikePath(e)) evNotPath << e;
    } else {
        stored  = src.value(QStringLiteral("value")).toString().trimmed();
        // ANTS-5094 — append's caps and control-character strip for the two
        // prose columns (rlFillItemBody); kind stays verbatim for its enum
        // check. A raw newline in layman published an extra ROADMAP.md line.
        if (const QString why = rlFieldOverCap(field, stored); !why.isEmpty())
            return mcp::refusal(QStringLiteral("too_large"),
                QStringLiteral("roadmap_log: %1").arg(why));
        if (field == QLatin1String("layman"))
            stored = RoadmapRender::laymanForStore(rcSanitizeBulletField(stored, 0));
        else if (field == QLatin1String("source")) {
            stored = rcSanitizeBulletField(stored, 0);
            sourceWarning = rlSourceAdvisory(stored);
            stored = RoadmapParse::correctedSource(stored);
        }
        display = stored;
        // kind and source are TEXT NOT NULL with no default (ANTS-4576), so
        // "" is not an absent state for them — it is a constraint failure the
        // caller would meet as a raw SQLite string. Refuse it here, named.
        if (stored.isEmpty() && field != QLatin1String("layman"))
            return mcp::refusal(QStringLiteral("bad_args"),
                QStringLiteral("roadmap_log: `%1` is NOT NULL and has no absent "
                               "state, so it cannot be set empty. Only `layman` "
                               "is nullable.").arg(field));
        // ANTS-4750 — `bad_kind`, not `bad_args`. roadmap_log's own `kind`
        // argument already refuses that code for the same bad value, and the
        // taxonomy says a named code owns its enum where one exists. The harm
        // of the split is a caller branching on `code` to re-prompt for a
        // valid Kind: it handles bad_kind and silently mis-handles this path,
        // which is what bad_kind was minted to end.
        //
        // No sibling shares the split: `field` accepts
        // layman|kind|source|lanes|evidence, and `status` is op:"flip"'s, so
        // `kind` is the only enum this op writes.
        //
        // The accepted list comes from canonicalKinds() rather than a literal,
        // so the refusal cannot drift from the test that produced it.
        if (field == QLatin1String("kind") &&
            !RoadmapParse::isRecognisedKind(stored)) {
            QJsonObject e;
            e[QStringLiteral("ok")]    = false;
            e[QStringLiteral("code")]  = QStringLiteral("bad_kind");
            e[QStringLiteral("error")] =
                QStringLiteral("roadmap_log: \"%1\" is not a recognised Kind — "
                               "the render drops an unrecognised one, so storing "
                               "it would lose the value silently").arg(stored);
            QStringList kinds = RoadmapParse::canonicalKinds().values();
            kinds.sort();
            e[QStringLiteral("accepted")] = QJsonArray::fromStringList(kinds);
            return e;
        }
        // The column takes canonical values only; an alias is mapped to its.
        if (field == QLatin1String("kind")) {
            const QString lower = stored.toLower();
            const QString mapped = RoadmapParse::mappedKind(lower);
            stored = display = mapped.isEmpty() ? lower : mapped;
        }
    }

    out->id        = id;
    out->field     = field;
    out->stored    = std::move(stored);
    out->display   = std::move(display);
    out->evNotPath = evNotPath;
    out->sourceWarning = sourceWarning;
    return {};
}

// ANTS-8039 — an item's body once its priority is written. The value lives in
// one place: the column, or on a pass roadmap (`*passRoadmap`), whose blocks
// have no trailer slots, a line of the body. Nothing where the body's own line
// cannot be taken out, and with `err` set where the format cannot be read.
std::optional<QString> rlBodyWithPriority(RoadmapStore &store,
                                          const RoadmapStore::ItemWrite &item,
                                          const RoadmapParse::Priority &priority,
                                          bool *passRoadmap, QString *err) {
    const auto dialect = RoadmapRender::dialectOf(store, item.projectId);
    if (!dialect) {
        *err = QStringLiteral("the project's roadmap format could not be read");
        return std::nullopt;
    }
    *passRoadmap = RoadmapRender::isPassHeadings(*dialect);
    return *passRoadmap ? rlPassBodyWithPriority(item.body, priority)
                        : RoadmapParse::withoutPriorityLines(item.body);
}

// The store half: the item exists, and no body declaration shadows the
// column. Returns a refusal, or an empty object with `pk` and `oldValue` set.
QJsonObject rlLocateFieldChange(RoadmapStore &store, qint64 projectId,
                                const RlFieldChange &c, qint64 *pkOut,
                                QString *oldValueOut) {
    const QString &id    = c.id;
    const QString &field = c.field;
    QString err;
    const auto pk = store.findItem(projectId, id, &err);
    if (!pk && !err.isEmpty())   // a failed read, not a miss (ANTS-6734)
        return mcp::refusal(QStringLiteral("store_failed"), err);
    if (!pk)
        return mcp::refusal(QStringLiteral("bullet_not_found"),
            QStringLiteral("roadmap_log: no bullet with id \"%1\" in this "
                           "project's store").arg(id));
    const auto before = store.readItem(*pk, &err);
    if (!before)
        return mcp::refusal(QStringLiteral("store_failed"), err);

    if (field == QLatin1String("priority")) {
        // Never shadowed: the write takes the body's own line out, so all that
        // can stop it is a line that cannot be taken out.
        bool passRoadmap = false;
        if (!rlBodyWithPriority(store, *before, c.priority, &passRoadmap, &err))
            return err.isEmpty()
                ? mcp::refusal(QStringLiteral("priority_line_runs_on"),
                               QStringLiteral("roadmap_log: %1").arg(rlPriorityRunsOnMessage()))
                : mcp::refusal(QStringLiteral("store_failed"), err);
        const RoadmapParse::Priority inBody = RoadmapParse::priorityIn(before->body);
        *pkOut       = *pk;
        *oldValueOut = rlPriorityText(inBody.band > 0 ? inBody
                                                      : RoadmapStore::priorityOf(*before));
        return {};
    }

    // The body wins at render (roadmaprender's shadows(): declared at a line
    // start), AND the next body write recomputes this column by re-parsing the
    // body. So writing the column under a body declaration would be invisible
    // now and reverted later — two ways of being wrong. Refuse, and name the
    // route that works.
    const RoadmapParse::TrailerValues tv =
        RoadmapParse::trailerValuesIn(before->body);
    const RoadmapParse::TrailerMatch &tm =
        field == QLatin1String("layman")   ? tv.layman
      : field == QLatin1String("kind")     ? tv.kind
      : field == QLatin1String("source")   ? tv.source
      : field == QLatin1String("lanes")    ? tv.lanes
      /* evidence, the last kEditable entry */ : tv.evidence;
    if (tm.offset >= 0 && tm.anchored) {
        return mcp::refusal(QStringLiteral("field_shadowed_by_body"),
            QStringLiteral("roadmap_log: this bullet's BODY declares `%1:` at a "
                           "line start, which wins at render and is re-parsed "
                           "into the column by the next body write — so setting "
                           "the column here would be invisible now and reverted "
                           "later. Edit that declaration with op:\"amend_body\" "
                           "instead.").arg(field));
    }

    const QString oldValue =
        field == QLatin1String("layman")   ? before->layman
      : field == QLatin1String("kind")     ? before->kind
      : field == QLatin1String("source")   ? before->source
      : field == QLatin1String("lanes")    ? before->lanes.join(QStringLiteral(", "))
      /* evidence */                       : before->evidence.join(QStringLiteral(", "));

    *pkOut       = *pk;
    *oldValueOut = oldValue;
    return {};
}

// Writes one checked change and records it, inside the caller's transaction.
bool rlWriteFieldChange(RoadmapStore &store, qint64 pk, const RlFieldChange &c,
                        const QString &oldValue, HistoryContext &hist, QString *err) {
    const QString asserted = QStringLiteral("asserted");
    if (c.field != QLatin1String("priority")) {
        if (!store.setItemField(pk, c.field, c.stored, asserted, err))
            return false;
        hist.record(pk, c.field, oldValue, c.display);
        return true;
    }

    const auto before = store.readItem(pk, err);
    if (!before)
        return false;
    bool passRoadmap = false;
    QString why = rlPriorityRunsOnMessage();   // an earlier change of this call made it so
    const auto body = rlBodyWithPriority(store, *before, c.priority, &passRoadmap, &why);
    if (!body) {
        if (err)
            *err = why;
        return false;
    }
    if (*body != before->body) {
        const QString column = QStringLiteral("body");
        if (body->isEmpty() ? !store.clearItemField(pk, column, asserted, err)
                            : !store.setItemField(pk, column, *body, asserted, err))
            return false;
        hist.record(pk, column, before->body, *body);
    }
    const RoadmapParse::Priority inColumn = passRoadmap ? RoadmapParse::Priority{} : c.priority;
    if (inColumn == RoadmapStore::priorityOf(*before))
        return true;
    return rlWritePriority(store, pk, *before, inColumn, &hist, err);
}

// The new and the replaced value, for the reply. A priority is a number, null
// where there is none, with its reason beside it.
void rlPutFieldValues(QJsonObject &row, const RlFieldChange &c, const QString &oldValue) {
    row[QStringLiteral("field")] = c.field;
    if (c.field != QLatin1String("priority")) {
        row[QStringLiteral("previous")] = oldValue;
        row[QStringLiteral("value")]    = c.display;
        return;
    }
    const auto number = [](int band) { return band > 0 ? QJsonValue(band) : QJsonValue(); };
    // `oldValue` is rlPriorityText()'s, which opens with the band's one digit.
    row[QStringLiteral("previous")] = number(oldValue.left(1).toInt());
    row[QStringLiteral("value")]    = number(c.priority.band);
    if (!c.priority.reason.isEmpty())
        row[QStringLiteral("priority_reason")] = c.priority.reason;
}

}  // namespace

// ANTS-4667 — op:"amend_field": write one TRAILER COLUMN after creation.
//
// Why it exists. roadmap_log could CREATE a layman / kind / source / lanes /
// evidence at append time and never change one afterwards. amend_body edits
// the stored BODY column, and the trailer lines are COMPOSED at render time
// from their own columns (ANTS-4599), so they are not in the body and
// amend_body cannot reach them. What made a missing feature a TRAP is that
// roadmap_query include_body:true returns those composed lines INSIDE `body` —
// so a caller reads the text back verbatim, passes it as old_text, and is told
// body_match_not_found about a string it just read.
//
// The workaround was one-way: declaring `Layman:` at a line start in the body
// does set the column, last-wins, and cannot be withdrawn, because the write
// path recomputes the column by re-parsing the amended body.
//
// Store-only and id-only, both deliberate. The column is the store's, so a
// markdown project has nothing here to edit — there the trailer line IS body
// text and amend_body already reaches it. And an id is the store's own key: a
// headline or anchor locator would re-introduce an ambiguity the key removes,
// on a write that replaces a value outright rather than patching a match.
QJsonDocument RemoteControl::cmdRoadmapLogAmendField(const QJsonObject &req) {
    // ANTS-5385 — the batch form shares this entry point, as annotate_batch
    // shares flip_batch's, so one seam reaches both.
    if (req.value(QStringLiteral("op")).toString()
            == QLatin1String("amend_field_batch"))
        return cmdRoadmapLogAmendFieldBatch(req);
    const QString field = req.value(QStringLiteral("field")).toString().trimmed();
    // ANTS-4948 — a section is filing, not a trailer column; its own path.
    if (field == QLatin1String("section"))
        return cmdRoadmapLogAmendSection(req);
    // ANTS-5380 — `before_id` places a moved item; no column write has a place.
    if (req.contains(QStringLiteral("before_id"))) {
        QJsonObject env;
        env[QStringLiteral("ok")]    = false;
        env[QStringLiteral("code")]  = QStringLiteral("bad_args");
        env[QStringLiteral("error")] = QStringLiteral(
            "roadmap_log: `before_id` applies only to field:\"section\"; "
            "nothing was written");
        return QJsonDocument(env);
    }
    RlFieldChange change;
    if (const QJsonObject r = rlPrepareFieldChange(req, &change, QStringLiteral("amend_field")); !r.isEmpty())
        return QJsonDocument(r);
    const QString &id = change.id;

    QString root, roadmapPath;
    QJsonDocument refusal;
    const auto target = roadmapSectionOpTarget(req, &root, &roadmapPath, &refusal);
    if (!target) {
        // On a markdown project the trailer line is body text.
        return rlStoreOnlyOpRefusal(refusal, root, roadmapPath,
            QStringLiteral("op:\"amend_field\" writes a STORE column, so it needs "
                           "a store-served project"),
            QStringLiteral("Run roadmap_migrate first, or use op:\"amend_body\" "
                           "on the `%1:` line itself.").arg(field));
    }

    RoadmapStore &store = *target->store;
    qint64 pkValue = 0;
    QString oldValue;
    if (const QJsonObject r = rlLocateFieldChange(store, target->projectId, change,
                                                  &pkValue, &oldValue);
        !r.isEmpty())
        return QJsonDocument(r);
    const QStringList &evNotPath = change.evNotPath;

    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();
    HistoryContext hist;               // ANTS-3822 § 2.5 — one op, one stamp
    hist.changedAt = rlHistoryStamp();
    const auto mutate = [&](QString *e) -> bool {
        if (!rlWriteFieldChange(store, pkValue, change, oldValue, hist, e))
            return false;
        // ANTS-4501 § 2.2 — an amend is a modification, and cannot move status.
        if (!rlStampModified(store, pkValue, e))
            return false;
        return rlFlushHistory(store, hist, e);
    };

    RoadmapRender::Outcome outcome;
    QString writeErr;
    const auto r = RoadmapWrite::commitAndRender(
        store, target->projectId, root, roadmapPath, dryRun, mutate,
        &outcome, &writeErr);
    QJsonObject env;
    if (rcRoadmapWriteRefused(env, r, writeErr, outcome))
        return QJsonDocument(env);
    rlAttachHistoryNote(env, store, hist);      // ANTS-3822 § 2.3.1

    env[QStringLiteral("ok")]      = true;
    env[QStringLiteral("op")]      = QStringLiteral("amend_field");
    env[QStringLiteral("id")]      = id;
    env[QStringLiteral("amended")] = true;
    // Both sides echoed: the caller can see what it replaced without a second
    // query, which is the amend_body path's `body_paragraph` rationale.
    rlPutFieldValues(env, change, oldValue);
    if (const QJsonObject ev = rlEvidenceAdvisory(evNotPath); !ev.isEmpty())
        rlAddWarning(env, ev);                   // ANTS-4527
    if (!change.sourceWarning.isEmpty())
        rlAddWarning(env, change.sourceWarning);
    rcRoadmapWriteFields(env, outcome, dryRun);  // ANTS-4463
    if (dryRun)
        env[QStringLiteral("dry_run")] = true;
    return QJsonDocument(env);
}

// ANTS-5385 — op:"amend_field_batch": N trailer-column changes, one commit and
// one render. Backfilling Layman and Kind after a migration took one call per
// item per field, in a forced order, because the render gate refuses a Kind on
// an item with no Layman (RetroArch feedback 2026-09-25). Here every change
// lands before the render runs, so the gate judges the FINAL state.
//
// Each entry is {id, field, value} and runs amend_field's own checks. One that
// fails lands in skipped[] with its index and costs only itself, as in
// flip_batch; when every entry fails the call refuses and writes nothing.
// `section` is refused per entry: moving items is amend_field's `locators` form.
QJsonDocument RemoteControl::cmdRoadmapLogAmendFieldBatch(const QJsonObject &req) {
    const QJsonValue listVal = req.value(QStringLiteral("amendments"));
    if (!listVal.isArray() || listVal.toArray().isEmpty())
        return QJsonDocument(mcp::refusal(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: op:\"amend_field_batch\" needs "
                           "`amendments`, a non-empty array of {id, field, value}")));
    const QJsonArray list = listVal.toArray();
    if (list.size() > kRlBatchCap)
        return QJsonDocument(mcp::refusal(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: `amendments` holds at most %1 entries; "
                           "got %2").arg(kRlBatchCap).arg(list.size())));

    QString root, roadmapPath;
    QJsonDocument refusal;
    const auto target = roadmapSectionOpTarget(req, &root, &roadmapPath, &refusal);
    if (!target) {
        return rlStoreOnlyOpRefusal(refusal, root, roadmapPath,
            QStringLiteral("op:\"amend_field_batch\" writes STORE columns, so it "
                           "needs a store-served project"),
            QStringLiteral("Run roadmap_migrate first, or use op:\"amend_body\" "
                           "on each trailer line."));
    }
    RoadmapStore &store = *target->store;

    struct Accepted { RlFieldChange change; qint64 pk; QString oldValue; };
    QList<Accepted> accepted;
    QJsonArray skipped;
    QSet<QString> seen;   // id + field: a second change to one column is ambiguous
    const auto skip = [&](int index, const QString &id, const QJsonObject &why) {
        QJsonObject row;
        row[QStringLiteral("index")] = index;
        row[QStringLiteral("input_index")] = index;   // ANTS-7801
        if (!id.isEmpty()) row[QStringLiteral("id")] = id;
        row[QStringLiteral("code")]  = why.value(QStringLiteral("code"));
        row[QStringLiteral("error")] = why.value(QStringLiteral("error"));
        if (why.contains(QStringLiteral("accepted")))
            row[QStringLiteral("accepted")] = why.value(QStringLiteral("accepted"));
        skipped.append(row);
    };
    for (int i = 0; i < list.size(); ++i) {
        const QJsonObject entry = list.at(i).toObject();
        const QString id = entry.value(QStringLiteral("id")).toString().trimmed();
        if (entry.value(QStringLiteral("field")).toString().trimmed()
                == QLatin1String("section")) {
            skip(i, id, mcp::refusal(QStringLiteral("bad_args"),
                QStringLiteral("roadmap_log: `section` is not a column; move "
                               "items with op:\"amend_field\" field:\"section\" "
                               "and `locators`")));
            continue;
        }
        RlFieldChange change;
        if (const QJsonObject r = rlPrepareFieldChange(entry, &change, QStringLiteral("amend_field_batch")); !r.isEmpty()) {
            skip(i, id, r);
            continue;
        }
        // Folded as findItem() matches, so DEMO-1 and demo-1 are one item.
        const QString key = RoadmapParse::foldId(change.id) + QLatin1Char('\n') + change.field;
        if (seen.contains(key)) {
            skip(i, id, mcp::refusal(QStringLiteral("bad_args"),
                QStringLiteral("roadmap_log: an earlier entry already sets `%1` "
                               "on %2; one value per column per call")
                    .arg(change.field, change.id)));
            continue;
        }
        qint64 pk = 0;
        QString oldValue;
        if (const QJsonObject r = rlLocateFieldChange(store, target->projectId,
                                                      change, &pk, &oldValue);
            !r.isEmpty()) {
            skip(i, id, r);
            continue;
        }
        seen.insert(key);
        accepted.append({change, pk, oldValue});
    }

    if (accepted.isEmpty()) {
        // The shared code when every entry failed the same way, else bad_args
        // (flip_batch's fallback is bullet_not_found instead); skipped[]
        // carries each entry's own.
        QString code = skipped.first().toObject().value(QStringLiteral("code")).toString();
        for (const QJsonValue &v : std::as_const(skipped))
            if (v.toObject().value(QStringLiteral("code")).toString() != code) {
                code = QStringLiteral("bad_args");
                break;
            }
        QJsonObject out = mcp::refusal(code,
            QStringLiteral("roadmap_log op:\"amend_field_batch\": all %1 "
                           "amendment(s) were refused — nothing was written")
                .arg(skipped.size()));
        out[QStringLiteral("op")]            = QStringLiteral("amend_field_batch");
        out[QStringLiteral("amended")]       = QJsonArray();
        out[QStringLiteral("amended_count")] = 0;
        rcSetAllRefusedSkipped(out, skipped);
        return QJsonDocument(out);
    }

    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();
    HistoryContext hist;               // one op, one stamp
    hist.changedAt = rlHistoryStamp();
    const auto mutate = [&](QString *e) -> bool {
        QSet<qint64> stamped;
        for (const Accepted &a : std::as_const(accepted)) {
            if (!rlWriteFieldChange(store, a.pk, a.change, a.oldValue, hist, e))
                return false;
            if (!stamped.contains(a.pk)) {
                if (!rlStampModified(store, a.pk, e))
                    return false;
                stamped.insert(a.pk);
            }
        }
        return rlFlushHistory(store, hist, e);
    };

    RoadmapRender::Outcome outcome;
    QString writeErr;
    const auto r = RoadmapWrite::commitAndRender(
        store, target->projectId, root, roadmapPath, dryRun, mutate,
        &outcome, &writeErr);
    QJsonObject env;
    if (rcRoadmapWriteRefused(env, r, writeErr, outcome))
        return QJsonDocument(env);
    rlAttachHistoryNote(env, store, hist);

    QJsonArray amended;
    QStringList evNotPath;
    QVector<QPair<QString, QJsonObject>> sourceWarnings;
    for (const Accepted &a : std::as_const(accepted)) {
        QJsonObject row;
        row[QStringLiteral("id")]       = a.change.id;
        rlPutFieldValues(row, a.change, a.oldValue);
        amended.append(row);
        evNotPath << a.change.evNotPath;
        sourceWarnings.append({a.change.id, a.change.sourceWarning});
    }
    env[QStringLiteral("ok")]            = true;
    env[QStringLiteral("op")]            = QStringLiteral("amend_field_batch");
    env[QStringLiteral("amended")]       = amended;
    env[QStringLiteral("amended_count")] = amended.size();
    env[QStringLiteral("skipped")]       = skipped;
    env[QStringLiteral("skipped_count")] = skipped.size();
    if (const QJsonObject ev = rlEvidenceAdvisory(evNotPath); !ev.isEmpty())
        rlAddWarning(env, ev);
    rlAddWarningsById(env, sourceWarnings);
    rcRoadmapWriteFields(env, outcome, dryRun);
    if (dryRun)
        env[QStringLiteral("dry_run")] = true;
    return QJsonDocument(env);
}

namespace {

// One item's body before and after a batch edit.
struct RlBodyEdit { qint64 pk; RoadmapStore::ItemWrite before; QString body; };

// The write half amend_batch and replace_text share: each changed body is
// written, recorded in history, its trailer columns re-derived and its
// modified date stamped, all in one commit and one render. On success `env`
// holds the write's fields and the history note; on a refusal it holds the
// refusal and this returns false.
bool rlCommitBodyEdits(RoadmapStore &store, qint64 projectId, const QString &root,
                       const QString &roadmapPath, bool dryRun,
                       const QList<RlBodyEdit> &edited, QJsonObject &env) {
    HistoryContext hist;                 // one op, one stamp
    hist.changedAt = rlHistoryStamp();
    QString deriveCode;
    const auto mutate = [&](QString *e) -> bool {
        for (const RlBodyEdit &ed : edited) {
            if (ed.body == ed.before.body) continue;
            if (!rlItemUnchanged(store, ed.pk, ed.before, e, &deriveCode))
                return false;
            if (!rlWriteItemBody(store, ed.pk, ed.before, ed.body, hist, e,
                                 nullptr, &deriveCode))
                return false;
        }
        return rlFlushHistory(store, hist, e);
    };

    RoadmapRender::Outcome outcome;
    QString writeErr;
    const auto r = RoadmapWrite::commitAndRender(
        store, projectId, root, roadmapPath, dryRun, mutate, &outcome, &writeErr);
    if (rcRoadmapWriteRefused(env, r, writeErr, outcome)) {
        if (!deriveCode.isEmpty())
            env[QStringLiteral("code")] = deriveCode;
        return false;
    }
    rlAttachHistoryNote(env, store, hist);
    rcRoadmapWriteFields(env, outcome, dryRun);
    if (dryRun)
        env[QStringLiteral("dry_run")] = true;
    return true;
}

// ANTS-4591 — an unknown section slug, refused with near-miss candidates.
// Every store-path write that takes a section (append included) uses it.
// listSectionsOrdered, not listSections: the ranker does not read document
// order, but ANTS-4620 un-exempted this TU half so a new caller is caught,
// and weakening that guard to skip a sort on a refusal path is a bad trade.
QJsonObject rlSectionNotFound(const RoadmapStore &store, qint64 projectId,
                              const QString &slug) {
    QJsonObject env;
    env[QStringLiteral("ok")]    = false;
    env[QStringLiteral("code")]  = QStringLiteral("section_not_found");
    env[QStringLiteral("error")] = QStringLiteral(
        "roadmap_log: section \"%1\" is not in the roadmap store").arg(slug);
    if (const auto sections = store.listSectionsOrdered(projectId)) {
        QStringList slugs;
        slugs.reserve(sections->size());
        for (const RoadmapStore::SectionRow &sr : *sections)
            slugs << sr.slug;
        env[QStringLiteral("candidates")] = QJsonArray::fromStringList(
            ReadRegion::rankSectionCandidates(slug, slugs));
        env[QStringLiteral("sections_total")] = int(slugs.size());
    }
    return env;
}

} // namespace

// ANTS-4669 — op:"amend_batch": amend_body's edit on N items, one read, one
// commit, one render. A house-style correction across freshly-appended bullets
// cost one full write per bullet, each racing the file watcher — the argument
// already accepted for flip_batch (ANTS-1690) and annotate_batch (ANTS-4470).
//
// Each locator is {id, old_text, new_text} and runs amend_body's own checks:
// the trailer guard, the unique wrap-tolerant match (WrapMatch::patchOnce) and
// its refusals. One that fails lands in skipped[] with its index; two aimed at
// one item apply in order, the second seeing the first. Store-only, as
// amend_field_batch is: on a markdown project amend_body edits the file.
QJsonDocument RemoteControl::cmdRoadmapLogAmendBatch(const QJsonObject &req) {
    const QJsonValue listVal = req.value(QStringLiteral("locators"));
    if (!listVal.isArray() || listVal.toArray().isEmpty())
        return QJsonDocument(mcp::refusal(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: op:\"amend_batch\" needs `locators`, a "
                           "non-empty array of {id, old_text, new_text}")));
    const QJsonArray list = listVal.toArray();
    if (list.size() > kRlBatchCap)
        return QJsonDocument(mcp::refusal(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: `locators` holds at most %1 entries; "
                           "got %2").arg(kRlBatchCap).arg(list.size())));

    QString root, roadmapPath;
    QJsonDocument refusal;
    const auto target = roadmapSectionOpTarget(req, &root, &roadmapPath, &refusal);
    if (!target) {
        return rlStoreOnlyOpRefusal(refusal, root, roadmapPath,
            QStringLiteral("op:\"amend_batch\" edits STORED bodies, so it needs a "
                           "store-served project"),
            QStringLiteral("Run roadmap_migrate first, or use op:\"amend_body\", "
                           "once per bullet."));
    }
    RoadmapStore &store = *target->store;

    QHash<qint64, int> slotOf;            // pk -> index into edited
    QList<RlBodyEdit> edited;
    QJsonArray amended, skipped;
    const auto skip = [&](int index, const QString &id, const QString &code,
                          const QString &error) {
        QJsonObject row;
        row[QStringLiteral("index")] = index;
        row[QStringLiteral("input_index")] = index;   // ANTS-7801
        if (!id.isEmpty()) row[QStringLiteral("id")] = id;
        row[QStringLiteral("code")]  = code;
        row[QStringLiteral("error")] = error;
        skipped.append(row);
    };
    for (int i = 0; i < list.size(); ++i) {
        const QJsonObject e = list.at(i).toObject();
        const QString id = e.value(QStringLiteral("id")).toString().trimmed();
        const QString oldText = e.value(QStringLiteral("old_text")).toString();
        QString newText = e.value(QStringLiteral("new_text")).toString();
        if (id.isEmpty() || oldText.isEmpty() || !e.contains(QStringLiteral("new_text"))) {
            skip(i, id, QStringLiteral("missing_field"),
                 QStringLiteral("roadmap_log: each locator needs `id`, a non-empty "
                                "`old_text` and `new_text`"));
            continue;
        }
        if (oldText.size() > kRcMaxNoteChars || newText.size() > kRcMaxNoteChars) {
            skip(i, id, QStringLiteral("too_large"),
                 QStringLiteral("roadmap_log: old_text / new_text exceeds %1-char cap")
                     .arg(kRcMaxNoteChars));
            continue;
        }
        QStringList scrubbed;
        rcScrubLeakedToolXml(newText, scrubbed);
        QString shadowErr;
        if (rlNoteDeclaresTrailer(newText, &shadowErr, "new_text")) {
            skip(i, id, QStringLiteral("body_shadowed"),
                 QStringLiteral("roadmap_log: %1").arg(shadowErr));
            continue;
        }
        QString err;
        const auto pk = store.findItem(target->projectId, id, &err);
        if (!pk && !err.isEmpty()) {   // a failed read, not a miss (ANTS-6734)
            skip(i, id, QStringLiteral("store_failed"), err);
            continue;
        }
        if (!pk) {
            skip(i, id, QStringLiteral("bullet_not_found"),
                 QStringLiteral("roadmap_log: no bullet with id \"%1\" in this "
                                "project's store").arg(id));
            continue;
        }
        if (!slotOf.contains(*pk)) {
            const auto before = store.readItem(*pk, &err);
            if (!before) {
                skip(i, id, QStringLiteral("store_failed"), err);
                continue;
            }
            slotOf.insert(*pk, int(edited.size()));
            edited.append({*pk, *before, before->body});
        }
        RlBodyEdit &slot = edited[slotOf.value(*pk)];
        const WrapMatch::Patch patch =
            rlPatchStoredBody(slot.body, oldText, newText);
        if (patch.structuredBlock) {
            const QJsonObject r = rlWrappedBlockErr().object();
            skip(i, id, r.value(QStringLiteral("code")).toString(),
                 r.value(QStringLiteral("error")).toString());
            continue;
        }
        if (patch.hits != 1) {
            skip(i, id, patch.hits == 0 ? QStringLiteral("body_match_not_found")
                                        : QStringLiteral("body_match_ambiguous"),
                 QStringLiteral("roadmap_log: `old_text` occurs %1 times in %2's "
                                "body; it must occur exactly once")
                     .arg(patch.hits).arg(id));
            continue;
        }
        slot.body = patch.wrapped ? rlRewrapLine(patch.text, patch.line) : patch.text;
        QJsonObject row;
        row[QStringLiteral("index")] = i;
        row[QStringLiteral("id")]    = id;
        if (patch.wrapped) row[QStringLiteral("wrapped_match")] = true;
        // ANTS-6641 — what the scrub removed, as amend_body reports it (ANTS-6391).
        rcPutScrubbed(row, QStringLiteral("note_scrubbed_params"), scrubbed);
        amended.append(row);
    }

    if (amended.isEmpty()) {
        // As amend_field_batch: the shared code, else bad_args.
        QString code = skipped.first().toObject().value(QStringLiteral("code")).toString();
        for (const QJsonValue &v : std::as_const(skipped))
            if (v.toObject().value(QStringLiteral("code")).toString() != code) {
                code = QStringLiteral("bad_args");
                break;
            }
        QJsonObject out = mcp::refusal(code,
            QStringLiteral("roadmap_log op:\"amend_batch\": all %1 edit(s) were "
                           "refused — nothing was written").arg(skipped.size()));
        out[QStringLiteral("op")]            = QStringLiteral("amend_batch");
        out[QStringLiteral("amended")]       = QJsonArray();
        out[QStringLiteral("amended_count")] = 0;
        rcSetAllRefusedSkipped(out, skipped);
        return QJsonDocument(out);
    }

    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();
    QJsonObject env;
    if (!rlCommitBodyEdits(store, target->projectId, root, roadmapPath, dryRun,
                           edited, env))
        return QJsonDocument(env);
    env[QStringLiteral("ok")]            = true;
    env[QStringLiteral("op")]            = QStringLiteral("amend_batch");
    env[QStringLiteral("amended")]       = amended;
    env[QStringLiteral("amended_count")] = amended.size();
    env[QStringLiteral("skipped")]       = skipped;
    env[QStringLiteral("skipped_count")] = skipped.size();
    return QJsonDocument(env);
}

// ANTS-5760 — op:"replace_text": amend_batch's edit with the item list found
// by search instead of named by the caller. Every occurrence of the literal
// `old_text` in every stored body in scope is replaced. `section` (with its
// sub-sections) and `status` narrow the scope. Unlike amend_body the match is
// exact, not wrap-tolerant: a bulk edit that re-flowed the lines it spanned
// would change bodies the caller never looked at. A dry run is the preview —
// it lists each item and how often it matched.
QJsonDocument RemoteControl::cmdRoadmapLogReplaceText(const QJsonObject &req) {
    const QString oldText = req.value(QStringLiteral("old_text")).toString();
    if (oldText.isEmpty() || !req.contains(QStringLiteral("new_text")))
        return QJsonDocument(mcp::refusal(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: op:\"replace_text\" needs a non-empty "
                           "`old_text` and `new_text`")));
    // ANTS-7939 — an item locator narrows nothing here, so it is refused
    // rather than dropped: the caller meant one item and would edit them all.
    for (const char *key : {"id", "anchor", "headline", "locators"}) {
        if (req.contains(QLatin1String(key)))
            return QJsonDocument(mcp::refusal(QStringLiteral("bad_op_combo"),
                QStringLiteral("roadmap_log: op:\"replace_text\" takes no `%1` — "
                               "it edits every body in scope. Narrow it with "
                               "`section` or `status`, or use op:\"amend_body\" "
                               "for one item. Nothing was written.")
                    .arg(QLatin1String(key))));
    }
    QString newText = req.value(QStringLiteral("new_text")).toString();
    if (oldText.size() > kRcMaxNoteChars || newText.size() > kRcMaxNoteChars)
        return QJsonDocument(mcp::refusal(QStringLiteral("too_large"),
            QStringLiteral("roadmap_log: old_text / new_text exceeds %1-char cap")
                .arg(kRcMaxNoteChars)));
    QStringList scrubbed;
    rcScrubLeakedToolXml(newText, scrubbed);
    QString shadowErr;
    if (rlNoteDeclaresTrailer(newText, &shadowErr, "new_text"))
        return QJsonDocument(mcp::refusal(QStringLiteral("body_shadowed"),
            QStringLiteral("roadmap_log: %1").arg(shadowErr)));
    const QString status = req.value(QStringLiteral("status")).toString();
    const QStringList words = rcStatusWords();
    if (!status.isEmpty() && !words.contains(status))
        return QJsonDocument(mcp::refusal(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: `status` must be one of %1; got \"%2\"")
                .arg(words.join(QStringLiteral(", ")), status)));

    QString root, roadmapPath;
    QJsonDocument refusal;
    const auto target = roadmapSectionOpTarget(req, &root, &roadmapPath, &refusal);
    if (!target) {
        return rlStoreOnlyOpRefusal(refusal, root, roadmapPath,
            QStringLiteral("op:\"replace_text\" edits STORED bodies, so it needs a "
                           "store-served project"),
            QStringLiteral("Run roadmap_migrate first, or use op:\"amend_body\", "
                           "once per bullet."));
    }
    RoadmapStore &store = *target->store;
    QString err;

    // The section and every section below it.
    QSet<qint64> inScope;
    const QString slug = req.value(QStringLiteral("section")).toString().trimmed();
    if (!slug.isEmpty()) {
        const auto sectionId = store.findSection(target->projectId, slug, &err);
        if (!sectionId) {
            if (!err.isEmpty())
                return QJsonDocument(mcp::refusal(QStringLiteral("store_failed"), err));
            return QJsonDocument(rlSectionNotFound(store, target->projectId, slug));
        }
        const auto sections = store.listSectionsOrdered(target->projectId, &err);
        if (!sections)
            return QJsonDocument(mcp::refusal(QStringLiteral("store_failed"), err));
        inScope = rcSubtreeIdsOf(*sections, *sectionId, /*followLinks*/ true);   // ANTS-7964
    }

    const auto items = store.readItems(target->projectId, &err);
    if (!items)
        return QJsonDocument(mcp::refusal(QStringLiteral("store_failed"), err));
    QList<RlBodyEdit> edited;
    QHash<qint64, int> hitsOf;
    for (auto it = items->cbegin(); it != items->cend(); ++it) {
        const RoadmapStore::ItemWrite &item = it.value();
        if (!slug.isEmpty() && !inScope.contains(item.sectionId)) continue;
        if (!status.isEmpty() && item.status != status) continue;
        // Non-overlapping, as replace() consumes them; count() would also
        // count "aa" twice in "aaa" (ANTS-6734).
        int hits = 0;
        for (qsizetype at = item.body.indexOf(oldText); at >= 0;
             at = item.body.indexOf(oldText, at + oldText.size()))
            ++hits;
        if (hits == 0) continue;
        QString body = item.body;
        body.replace(oldText, newText);
        edited.append({it.key(), item, body});
        hitsOf.insert(it.key(), hits);
    }
    if (edited.isEmpty())
        return QJsonDocument(mcp::refusal(QStringLiteral("body_match_not_found"),
            QStringLiteral("roadmap_log: `old_text` occurs in no item body in "
                           "scope — nothing was written")));
    if (edited.size() > kRlBatchCap)
        return QJsonDocument(mcp::refusal(QStringLiteral("too_many_matches"),
            QStringLiteral("roadmap_log: `old_text` occurs in %1 item bodies; "
                           "op:\"replace_text\" edits at most %2 in one call. "
                           "Narrow it with `section` or `status`.")
                .arg(edited.size()).arg(kRlBatchCap)));
    std::sort(edited.begin(), edited.end(),
              [](const RlBodyEdit &a, const RlBodyEdit &b) { return a.pk < b.pk; });

    QJsonArray amended;
    int replacements = 0;
    for (const RlBodyEdit &ed : std::as_const(edited)) {
        QJsonObject row;
        row[QStringLiteral("id")]   = ed.before.id;
        row[QStringLiteral("hits")] = hitsOf.value(ed.pk);
        amended.append(row);
        replacements += hitsOf.value(ed.pk);
    }

    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();
    QJsonObject env;
    if (!rlCommitBodyEdits(store, target->projectId, root, roadmapPath, dryRun,
                           edited, env))
        return QJsonDocument(env);
    env[QStringLiteral("ok")]            = true;
    env[QStringLiteral("op")]            = QStringLiteral("replace_text");
    env[QStringLiteral("amended")]       = amended;
    env[QStringLiteral("amended_count")] = amended.size();
    env[QStringLiteral("replacements")]  = replacements;
    // ANTS-6641 — what the scrub removed, as amend_body reports it (ANTS-6391).
    rcPutScrubbed(env, QStringLiteral("note_scrubbed_params"), scrubbed);
    return QJsonDocument(env);
}

// ANTS-4948 — op:"amend_field" field:"section": move items to another section.
//
// No other op changes an item's section: every op creates an item in one or
// edits it in place. On a store-backed project the file is a render, so moving
// a bullet by hand is reverted by the next write. Re-filing as new items
// allocates new ids and breaks every cross-reference to the old ones.
//
// An item is filed by its element row (INV-20), so a move is unfileItem() then
// fileItem() at the end of the destination. `value` is the destination slug.
// `id` moves one item; `locators[]` of {id} moves several in one render. Every
// id resolves before anything is written, so one bad id moves nothing.
QJsonDocument RemoteControl::cmdRoadmapLogAmendSection(const QJsonObject &req) {
    QStringList ids;
    const QString oneId = req.value(QStringLiteral("id")).toString().trimmed();
    if (req.contains(QStringLiteral("locators"))) {
        if (!oneId.isEmpty())
            return rlErr(QStringLiteral("bad_op_combo"),
                QStringLiteral("roadmap_log: pass `id` for one move or "
                               "`locators` for several, not both"));
        // ANTS-6641 — the cap amend_batch and amend_field_batch hold.
        const QJsonArray locators = req.value(QStringLiteral("locators")).toArray();
        if (locators.size() > kRlBatchCap)
            return rlErr(QStringLiteral("bad_args"),
                QStringLiteral("roadmap_log: `locators` holds at most %1 "
                               "entries; got %2").arg(kRlBatchCap).arg(locators.size()));
        for (const QJsonValue &v : locators) {
            const QJsonObject loc = v.toObject();
            const QString lid = loc.value(QStringLiteral("id")).toString().trimmed();
            if (lid.isEmpty() || loc.contains(QStringLiteral("anchor"))
                || loc.contains(QStringLiteral("headline"))
                || loc.contains(QStringLiteral("line_range")))
                return rlErr(QStringLiteral("bad_args"),
                    QStringLiteral("roadmap_log: a section move takes locators "
                                   "of {id} only — the id is the store's key"));
            if (!ids.contains(lid)) ids << lid;
        }
    } else if (!oneId.isEmpty()) {
        ids << oneId;
    }
    if (ids.isEmpty())
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: field:\"section\" needs `id`, or "
                           "`locators` of {id} to move several items"));
    const QString slug = req.value(QStringLiteral("value")).toString().trimmed();
    if (slug.isEmpty())
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral("roadmap_log: field:\"section\" needs `value`, the "
                           "destination section's slug"));
    // ANTS-5380 — file the moved items directly before this one, which may sit
    // in their own section: a reorder.
    const bool hasBefore = req.contains(QStringLiteral("before_id"));
    const QString beforeId = req.value(QStringLiteral("before_id")).toString().trimmed();
    if (hasBefore && beforeId.isEmpty())
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: `before_id` must name an item id"));

    QString root, roadmapPath;
    QJsonDocument refusal;
    const auto target = roadmapSectionOpTarget(req, &root, &roadmapPath, &refusal);
    if (!target) {
        return rlStoreOnlyOpRefusal(refusal, root, roadmapPath,
            QStringLiteral("moving an item to another section needs a "
                           "store-served project"),
            QStringLiteral("Run roadmap_migrate first, or move the bullet in "
                           "ROADMAP.md itself."));
    }
    RoadmapStore &store = *target->store;
    QString err;

    const auto destId = store.findSection(target->projectId, slug, &err);
    if (!destId) {
        if (!err.isEmpty())
            return rlErr(QStringLiteral("store_failed"), err);
        return QJsonDocument(rlSectionNotFound(store, target->projectId, slug));
    }

    qint64 beforePk = 0;
    if (hasBefore) {
        const auto place = rlFindItemPlace(store, target->projectId, beforeId, &err);
        if (!place && !err.isEmpty())
            return rlErr(QStringLiteral("store_failed"), err);
        if (!place || place->sectionId != *destId)
            return rlErr(QStringLiteral("bad_args"),
                QStringLiteral("roadmap_log: `before_id` \"%1\" is not filed in "
                               "section \"%2\"; nothing was moved")
                    .arg(rcdetail::sanitiseEcho(beforeId), slug));
        beforePk = place->pk;
    }

    struct Move { QString id; qint64 pk = 0; qint64 fromSection = 0; QString fromSlug; };
    QVector<Move> moves;
    QStringList unchanged;
    for (const QString &mid : std::as_const(ids)) {
        const auto pk = store.findItem(target->projectId, mid, &err);
        if (!pk)
            return rlErr(err.isEmpty() ? QStringLiteral("bullet_not_found")
                                       : QStringLiteral("store_failed"),
                err.isEmpty() ? QStringLiteral("roadmap_log: no bullet with id "
                                               "\"%1\" in this project's store — "
                                               "nothing was moved").arg(mid)
                              : err);
        const auto item = store.readItem(*pk, &err);
        if (!item)
            return rlErr(QStringLiteral("store_failed"), err);
        if (*pk == beforePk)
            return rlErr(QStringLiteral("bad_args"),
                QStringLiteral("roadmap_log: `before_id` \"%1\" is one of the "
                               "items being moved; nothing was moved")
                    .arg(rcdetail::sanitiseEcho(beforeId)));
        if (item->sectionId == *destId && !hasBefore) {
            unchanged << mid;
            continue;
        }
        Move m{mid, *pk, item->sectionId, QString()};
        if (item->sectionId != 0) {
            const auto from = store.readSection(item->sectionId, &err);
            if (!from)
                return rlErr(QStringLiteral("store_failed"), err);
            m.fromSlug = from->slug;
        }
        moves << m;
    }

    // Filed after the destination's last element: (section_id, position) is
    // UNIQUE, and item rows hold positions too — append's reason.
    const auto elements = store.listElements(*destId, &err);
    if (!elements)
        return rlErr(QStringLiteral("store_failed"), err);
    int maxPos = -1;
    for (const RoadmapStore::ElementRow &e : *elements)
        maxPos = std::max(maxPos, e.position);

    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();
    HistoryContext hist;               // ANTS-3822 § 2.5 — one op, one stamp
    hist.changedAt = rlHistoryStamp();
    const auto mutate = [&](QString *e) -> bool {
        int pos = maxPos;
        if (hasBefore) {
            // ANTS-5380 — unfile first, so a reordered item does not hold a
            // place in the gap, then open the gap at before_id.
            for (const Move &m : std::as_const(moves))
                if (m.fromSection != 0 && !store.unfileItem(m.pk, e))
                    return false;
            const int at = rlOpenGapBefore(store, *destId, beforePk,
                                           int(moves.size()), e);
            if (at < 0)
                return false;
            pos = at - 1;
        }
        for (const Move &m : std::as_const(moves)) {
            if (!hasBefore && m.fromSection != 0 && !store.unfileItem(m.pk, e))
                return false;
            if (!store.fileItem(m.pk, *destId, ++pos, e))
                return false;
            if (m.fromSection != *destId)  // a reorder changes no section
                hist.record(m.pk, QStringLiteral("section"), m.fromSlug, slug);
            // ANTS-4501 § 2.2 — a move is a modification; status is untouched.
            if (!rlStampModified(store, m.pk, e))
                return false;
        }
        return rlFlushHistory(store, hist, e);
    };

    QJsonObject env;
    if (!moves.isEmpty()) {
        RoadmapRender::Outcome outcome;
        QString writeErr;
        const auto r = RoadmapWrite::commitAndRender(
            store, target->projectId, root, roadmapPath, dryRun, mutate,
            &outcome, &writeErr);
        if (rcRoadmapWriteRefused(env, r, writeErr, outcome)) {
            // ANTS-5589 — the shared refusal says a note can carry the Layman
            // line in the same call, and a move takes no note. Name the route
            // a move does have. The rule itself stands (user, 2026-10-02).
            if (env.value(QStringLiteral("code")).toString()
                    == QLatin1String("render_gate_unmet")) {
                QStringList blocked;
                for (const auto gateFailures = env.value(QStringLiteral("gate_failures")).toArray();
                     const auto &v : gateFailures)
                    blocked << v.toString();
                env[QStringLiteral("error")] = QStringLiteral(
                    "roadmap_log: a moved item that is open needs a Layman line "
                    "first, and a move cannot carry one. Nothing was moved. Set "
                    "it, then repeat the move: op:\"amend_field_batch\" with "
                    "{id, field:\"layman\", value} for each of: %1.")
                    .arg(blocked.join(QStringLiteral(", ")));
            }
            return QJsonDocument(env);
        }
        rlAttachHistoryNote(env, store, hist);      // ANTS-3822 § 2.3.1
        rcRoadmapWriteFields(env, outcome, dryRun);  // ANTS-4463
    }

    env[QStringLiteral("ok")]      = true;
    env[QStringLiteral("op")]      = QStringLiteral("amend_field");
    env[QStringLiteral("field")]   = QStringLiteral("section");
    env[QStringLiteral("value")]   = slug;
    env[QStringLiteral("amended")] = !moves.isEmpty();
    QJsonArray moved;
    for (const Move &m : std::as_const(moves)) {
        QJsonObject o;
        o[QStringLiteral("id")]       = m.id;
        o[QStringLiteral("previous")] = m.fromSlug;
        moved.append(o);
    }
    env[QStringLiteral("moved")] = moved;
    env[QStringLiteral("moved_count")] = int(moves.size());
    // Already in the destination: nothing to write, and said so rather than
    // counted as a move.
    if (!unchanged.isEmpty())
        env[QStringLiteral("already_there")] = QJsonArray::fromStringList(unchanged);
    // The single-id form keeps amend_field's own echo.
    if (!req.contains(QStringLiteral("locators"))) {
        env[QStringLiteral("id")] = ids.first();
        env[QStringLiteral("previous")] =
            moves.isEmpty() ? slug : moves.first().fromSlug;
    }
    if (dryRun)
        env[QStringLiteral("dry_run")] = true;
    return QJsonDocument(env);
}

// Store-only and m_main-independent, so the seam is the section ops' shape.
QJsonDocument RemoteControl::cmdRoadmapLogAmendFieldForTest(const QJsonObject &req) {
    return cmdRoadmapLogAmendField(req);
}
