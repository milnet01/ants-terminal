// ANTS-3765 — the roadmap migration load half.
// Spec: docs/specs/ANTS-3765-roadmap-migration-load.md
#include "roadmapmigrateload.h"

// ANTS-4483 — the migrate-time gate report reuses the render's own gate. Same
// library (ants_roadmapstore_lib), so this costs no new link edge.
#include "roadmaprender.h"
#include "roadmapsource.h"
#include "roadmapparse.h"

#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <utility>

using RoadmapMigrate::MigrationPlan;
using RoadmapMigrate::Note;
using RoadmapMigrate::PlannedItem;
using RoadmapMigrate::PlannedSection;

// § 2.11 (ANTS-6649) — a load note is about a store row and indexes no
// source, so it takes ANTS-3766 § 2.4's sentinel rather than 0, which names
// the live roadmap.
constexpr int kNoSource = -1;

namespace {

// ANTS-4479 — the same bound `notes[]` carries, for the same reason: one entry
// per updated item, and a corpus re-parse can update thousands. One bound and
// not `notes[]`'s two, because an entry here is an id and a short list of
// column names, so capping the entries caps the bytes.
constexpr int kMaxUpdatedItems = 200;

// The same SHAPE `history.changed_at` CHECKs, and deliberately no stricter: the
// DDL's GLOB accepts a 13th month too, and a validator that refused one here
// would refuse a stamp the store would have taken.
bool isIsoZStamp(const QString &s) {
    static const QRegularExpression rx(
        QStringLiteral(R"(^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z$)"));
    return rx.match(s).hasMatch();
}

QString canonList(const QStringList &v) {
    return RoadmapStore::canonicalJson(QJsonArray::fromStringList(v));
}

// A DEFAULT-CONSTRUCTED QString is null, and QSqlQuery binds a null QString as
// SQL NULL — while `section.slug` and `section.title` are NOT NULL. The
// synthetic root section, which ANTS-3757 § 2.1 gives an empty slug and title
// for content above the first heading, therefore arrives as two nulls: the
// insert is refused outright, and `findSection()` could never match it anyway
// because `slug = NULL` is never true, so a re-run would try to create it
// again — and SQLite's UNIQUE treats NULLs as distinct, so it would succeed.
// An empty string is what the store must hold, so the null is normalised here,
// at the boundary that knows empty is a real value rather than an absence.
//
// Found by running the ten-project corpus, not by a test: every invariant test
// names its sections, and no named slug is ever null.
QString notNull(const QString &s) {
    return s.isNull() ? QString::fromUtf8("") : s;
}

// ANTS-3782 § 2.4 — the stored `source_path`, with BOTH sides canonicalised.
//
// Neither alone would do. Source::path is absolute but NOT canonical
// (findRoadmaps() builds it from absoluteFilePath(), which does not resolve
// symlinks), so a root reached through a symlink yields
// /home/…/link/docs/roadmap/0.6.md. Canonicalise only the root and the result
// is a path computed OUT of the project (../link/docs/…); canonicalise only
// the source and the mirror defect appears. Canonicalising both makes the
// spelling a caller happened to pass stop mattering — which is also what keeps
// this column consistent with project.root, keyed on canonicalFilePath() by
// ANTS-3756 INV-8.
QString relativeSourcePath(const QString &projectRoot, const QString &sourcePath) {
    return QDir(QFileInfo(projectRoot).canonicalFilePath())
        .relativeFilePath(QFileInfo(sourcePath).canonicalFilePath());
}

// One field the plan is authoritative for, paired with what the store holds.
// `planEmpty` is not `planText.isEmpty()`: an empty lane list renders as `[]`,
// which is a non-empty string and an absent value.
struct Field {
    QString column, planText, storedText;
    bool    planEmpty = false, storedEmpty = false;
};

// ANTS-4500 § 4.2 — the id_prefix key the synthesis counter lives under.
// `#` and not a `-S` SUFFIX: a declared prefix is [A-Za-z][A-Za-z0-9_-]{0,63}
// (src/main.cpp), so `#` cannot occur in one and the exclusion is structural. A
// suffix test would hide the real counter of a project whose declared prefix
// legitimately ends `-S`. The key is internal and reaches no rendered id.
QString synthCounterKey(const QString &prefix) {
    return prefix + QStringLiteral("#S");
}

QVector<Field> fieldsOf(const PlannedItem &it, const RoadmapStore::ItemWrite &cur) {
    const auto plain = [](const QString &column, const QString &p, const QString &s) {
        return Field{column, p, s, p.isEmpty(), s.isEmpty()};
    };
    const auto list = [](const QString &column, const QStringList &p, const QStringList &s) {
        return Field{column, canonList(p), canonList(s), p.isEmpty(), s.isEmpty()};
    };
    // § 2.6 — "the plan is authoritative only for the fields it carries".
    // resolution, milestone, visibility and the three dates are NOT here, and
    // their absence is the whole invariant: a source file cannot express them,
    // so a re-run must never clear one a human set through roadmap_log. INV-3.
    // `priority` is absent too: applyPlanPriority() owns it (ANTS-8039), and
    // its reason is carried here so `extras` neither differs over it nor drops it.
    QJsonObject planExtras   = it.extras;
    QJsonObject storedExtras = cur.extras;
    const QLatin1String reasonKey(RoadmapStore::kPriorityReasonKey);
    if (const QJsonValue reason = storedExtras.take(reasonKey); !reason.isUndefined())
        planExtras.insert(reasonKey, reason);
    // The render emits neither, so a re-run over a rendered file cannot carry
    // them: keep the stored ones.
    for (const QLatin1String key : {QLatin1String("source_kind"), QLatin1String("source_status")})
        if (!planExtras.contains(key) && storedExtras.contains(key))
            planExtras.insert(key, storedExtras.value(key));
    return {
        plain(QStringLiteral("status"), it.status, cur.status),
        plain(QStringLiteral("headline"), it.headline, cur.headline),
        plain(QStringLiteral("kind"), it.kind, cur.kind),
        plain(QStringLiteral("source"), it.source, cur.source),
        plain(QStringLiteral("layman"), it.layman, cur.layman),
        plain(QStringLiteral("body"), it.body, cur.body),
        list(QStringLiteral("lanes"), it.lanes, cur.lanes),
        list(QStringLiteral("evidence"), it.evidence, cur.evidence),
        Field{QStringLiteral("extras"), RoadmapStore::canonicalJson(planExtras),
              RoadmapStore::canonicalJson(cur.extras), it.extras.isEmpty(),
              storedExtras.isEmpty()},
    };
}

// ANTS-4507 — the stored and planned text of one differing column, clipped to a
// window that opens a little before the first difference. A long body that
// differs only in its last line is otherwise either unreadable or truncated
// before the part that matters.
RoadmapMigrateLoad::Outcome::UpdatedItem::Value valueChange(const Field &f,
                                                            bool suppressed) {
    constexpr int kLead = 40;
    constexpr int kWindow = 200;
    const QString &a = f.storedText;
    const QString &b = f.planText;
    int at = 0;
    const int common = int(qMin(a.size(), b.size()));
    while (at < common && a.at(at) == b.at(at))
        ++at;
    const int start = qMax(0, at - kLead);
    const auto clip = [&](const QString &s) {
        QString out = s.mid(start, kWindow);
        if (start > 0)
            out.prepend(QStringLiteral("…"));
        if (start + kWindow < s.size())
            out.append(QStringLiteral("…"));
        return out;
    };
    return {f.column, clip(a), clip(b), at, suppressed};
}

// The plan records provenance for the fields it makes a decision about —
// status, id, kind, source (ANTS-3757 § 2.7–2.9). For the rest it carries the
// author's own text through unchanged, which is what `asserted` means, and that
// is the same value the plan itself uses for a field it read from source.
QString provenanceFor(const PlannedItem &it, const QString &column) {
    const QString p = it.provenance.value(column).toString();
    return p.isEmpty() ? QStringLiteral("asserted") : p;
}

struct Loader {
    Loader(RoadmapStore &store_, const MigrationPlan &plan_,
           const RoadmapMigrateLoad::Options &opts_, RoadmapMigrateLoad::Outcome &out_,
           QVector<std::optional<QString>> sourcePaths_)
        : store(store_), plan(plan_), opts(opts_), out(out_),
          sourcePaths(std::move(sourcePaths_)) {}

    RoadmapStore &store;
    const MigrationPlan &plan;
    const RoadmapMigrateLoad::Options &opts;
    RoadmapMigrateLoad::Outcome &out;
    // ANTS-3782 § 2.4 — parallel to plan.sources; the value each section's
    // source_path takes. Computed and validated by load() BEFORE the
    // transaction opened, so by here every entry is known placeable.
    QVector<std::optional<QString>> sourcePaths;
    QString err;

    qint64 projectId = 0;
    QHash<QString, qint64> sectionIds;          // slug -> section_id
    QSet<qint64> plannedSections;               // the sections the plan carries
    // ANTS-7315 — the subset of plannedSections whose stored elements already
    // equal the plan's, so step 2 does not empty them and step 3 does not
    // re-insert them.
    QSet<qint64> unchangedSections;
    QVector<RoadmapStore::ItemRef> existing;
    // ANTS-7315 — every stored item, read in one query by updateMatched(), so
    // applyPlanFields() does not read one row per matched item.
    QHash<qint64, RoadmapStore::ItemWrite> storedItems;
    QVector<qint64> matchPk;                    // parallel to plan.items; 0 = new
    QVector<qint64> itemPk;                     // parallel to plan.items; set by step 3
    QSet<qint64> consumed;                      // stored items a plan item claimed
    bool massDeletion = false;                  // § 2.7's guard refused

    // § 2.8's counter, resolved on the first allocation and not before: a plan
    // with nothing to allocate must not touch id_prefix at all.
    bool    prefixResolved = false;
    QString prefix;
    qint64  highWater = 0;

    // ANTS-4656 — a field_conflict names the item in Note::id and only the
    // column in `detail`, so the verb can collapse one column's conflicts.
    void fieldConflict(const QString &id, const QString &column) {
        Note n{QStringLiteral("field_conflict"), column, 0, kNoSource};
        n.id = id;
        out.notes.push_back(n);
    }

    void note(const char *code, const QString &detail) {
        // § 2.11 — line is ALWAYS 0 and sourceIndex -1 on a load note. A plan note is keyed to the
        // source line it came from; a load note is about a store row, and the
        // load never opens the source file. A plausible-looking line would be
        // worse than none.
        out.notes.push_back(Note{QString::fromLatin1(code), detail, 0, kNoSource});
    }

    bool fail(const QString &message) {
        err = message;
        return false;
    }

    bool run();
    bool resolveSections();
    bool matchItems();
    bool updateMatched();
    bool rebuildElements();
    bool markUnchangedSections();   // ANTS-7315
    bool writeLinks();   // ANTS-4079 § 2.5
    bool writeTail();

    bool allocateId(QString *allocated);
    // ANTS-4479 — one out-param instead of four: the caller now needs the
    // resolved id and the changed columns as well as the two flags, and only
    // this function is holding the stored row they come from.
    struct FieldChanges {
        bool        changed = false;
        bool        changedGoverned = false;
        QString     id;          // the STORED id: the plan's, else the row's
        QStringList fields;      // columns written, in write order
        // ANTS-4522 — columns where the plan DIFFERED and the write was
        // declined: "defaulted does not overwrite" and "empty does not
        // overwrite". Each already raises a `field_conflict` note, and the two
        // are filled in the same loop from the same branches, so the plan and
        // the notes cannot disagree again — which is the defect this closes.
        //
        // Kept apart from `fields` rather than merged into it. The reporter
        // asked for a union, but `fields` means "columns this write moves", and
        // a union would have the preview claim a headline change that is not
        // going to happen — a different wrong answer, and a worse one for a
        // reviewer deciding whether to commit.
        QStringList fieldsSuppressed;
        QVector<RoadmapMigrateLoad::Outcome::UpdatedItem::Value> values;   // ANTS-4507
    };
    bool applyPlanFields(const PlannedItem &it, qint64 itemPk, FieldChanges *chg);
    bool applyPlanPriority(const PlannedItem &it, qint64 itemPk,
                           const RoadmapStore::ItemWrite &cur, int *seq,
                           const std::function<bool()> &primeSeq, FieldChanges *chg);
    bool recordHistory(qint64 itemPk, const QString &field, const QString &oldValue,
                       const QString &newValue, int *seq);
};

bool Loader::run() {
    const auto pid = store.registerProject(opts.projectRoot, plan.projectName,
                                           plan.exportSlug, &err);
    if (!pid)
        return fail(err);
    projectId = *pid;
    out.projectId = projectId;

    // ANTS-3815 § 2.4 — record the LIVE roadmap's dialect. The guard is here and
    // not stated in prose because QVector::at() is unchecked in a release build
    // (it asserts under QT_DEBUG and is undefined otherwise), so a rule about
    // refusing rather than reading past the end has to be in the code that runs.
    if (plan.sources.isEmpty())
        return fail(QStringLiteral("migration plan has no sources"));
    // An EMPTY format is refused here and not by the column, whose CHECK admits
    // '' on purpose: '' is what a version-1 row takes when the rung runs, and it
    // means "not recorded". A MIGRATION that recorded it would manufacture a row
    // indistinguishable from a pre-bump one, which § 2.4 dispatches as version 1
    // — so INV-6's drift refusal would be permanently unreachable for that
    // project, silently and with no error anywhere.
    //
    // findRoadmaps() cannot produce it (detectRoadmapFormat() answers a dialect
    // on every path, "ants-v1" even for empty input), but load() takes any
    // caller-built MigrationPlan and cannot tell which producer built it — the
    // same reasoning ANTS-3782 § 2.7 applies to a store this half did not write.
    if (plan.sources.at(0).format.isEmpty())
        return fail(QStringLiteral(
            "migration plan's live source carries no format; '' means \"not "
            "recorded\" and a migration may not record it"));
    if (!store.setProjectSourceFormat(projectId, plan.sources.at(0).format, &err))
        return fail(err);

    // ANTS-5638 — the rebuild's floor, raised before matchItems() can
    // allocate. A `P#S` key is synthCounterKey()'s own form, so allocateId()
    // reads it back. Inside the load's transaction: a refusal after this line
    // rolls the rows back with everything else.
    if (opts.raiseIdMark && plan.idMark && plan.idMark->valid) {
        for (auto it = plan.idMark->pairs.cbegin(); it != plan.idMark->pairs.cend(); ++it)
            if (!store.raiseIdHighWater(projectId, it.key(), it.value(), &err))
                return fail(err);
    }

    if (!resolveSections() || !matchItems() || !updateMatched() ||
        !rebuildElements() || !writeLinks() || !writeTail())
        return false;
    return true;
}

bool Loader::resolveSections() {
    // ANTS-3796 § 2.3.1 — document order, computed HERE and not carried on the
    // plan. `PlannedSection` already holds everything the ordinal is a function
    // of, and a stored copy is a second source of truth that can disagree with
    // the pair it was derived from; the existing `wantSource` below is derived
    // at its call site for the same reason.
    //
    // (sourceIndex, firstLine): the sources are index-stable within a run and
    // index 0 IS the live roadmap, with rotated archives following, and
    // firstLine is the heading's own line. So the pair is document order across
    // the live roadmap first and then every archive, which is what INV-4
    // asserts. The synthetic root (level 0, empty slug) has an unset firstLine
    // of 0 and therefore sorts first within its source, which is where it
    // belongs. Dense 0..n-1 over the sections THIS plan names — a heading the
    // plan no longer carries keeps its stale position, since § 2.6 retains the
    // row (element.section_id and item filing reference it).
    QHash<QString, int> wantPositionOf;
    {
        QVector<const PlannedSection *> byDocument;
        byDocument.reserve(plan.sections.size());
        for (const PlannedSection &s : plan.sections)
            byDocument.push_back(&s);
        std::stable_sort(byDocument.begin(), byDocument.end(),
                         [](const PlannedSection *a, const PlannedSection *b) {
                             return a->sourceIndex != b->sourceIndex
                                        ? a->sourceIndex < b->sourceIndex
                                        : a->firstLine < b->firstLine;
                         });
        int next = 0;
        for (const PlannedSection *s : std::as_const(byDocument))
            wantPositionOf.insert(s->slug, next++);
    }

    // Parents before children, by LEVEL rather than by document order: a
    // parentSlug must always resolve to a row that exists, and sorting on the
    // property that defines the hierarchy makes that true whatever order the
    // plan lists them in. The synthetic root is level 0 and therefore first.
    QVector<const PlannedSection *> ordered;
    ordered.reserve(plan.sections.size());
    for (const PlannedSection &s : plan.sections)
        ordered.push_back(&s);
    std::stable_sort(ordered.begin(), ordered.end(),
                     [](const PlannedSection *a, const PlannedSection *b) {
                         return a->level < b->level;
                     });

    // ANTS-6790 — a stored row whose slug the plan no longer derives, keyed by
    // title. A slug is derived from its heading, so a row retitled without a
    // re-slug misses the slug lookup below; adopting it by title keeps one row
    // where an insert would leave the old one rendering as an empty copy. Only
    // a title held by exactly one such row is adopted: two cannot say which.
    //
    // ANTS-7315 — every stored row is read here once and looked up by slug
    // below, rather than resolved and read back one section at a time.
    QHash<QString, RoadmapStore::SectionRow> storedBySlug;
    QHash<QString, QVector<RoadmapStore::SectionRow>> staleByTitle;
    {
        QSet<QString> planSlugs;
        for (const PlannedSection &s : plan.sections)
            planSlugs.insert(notNull(s.slug));
        err.clear();
        const auto stored = store.listSections(projectId, &err);
        if (!stored)
            return fail(err);
        for (const auto &row : *stored) {
            storedBySlug.insert(row.slug, row);
            if (!planSlugs.contains(row.slug))
                staleByTitle[row.title].push_back(row);
        }
    }

    for (const PlannedSection *s : ordered) {
        std::optional<qint64> parentId;
        if (!s->parentSlug.isEmpty()) {
            if (const auto it = sectionIds.constFind(s->parentSlug);
                it != sectionIds.constEnd())
                parentId = *it;
            else if (const auto row = storedBySlug.constFind(notNull(s->parentSlug));
                     row != storedBySlug.constEnd())
                // Not in this plan: it may still be in the store from an
                // earlier run, since § 2.6 retains a section the plan stopped
                // carrying. Unresolvable ⇒ top level, which is the shape the
                // store can actually hold.
                parentId = row->sectionId;
        }

        std::optional<RoadmapStore::SectionRow> cur;
        if (const auto row = storedBySlug.constFind(notNull(s->slug));
            row != storedBySlug.constEnd())
            cur = *row;
        bool reslugged = false;
        if (const auto stale = staleByTitle.constFind(s->title);
            !cur && stale != staleByTitle.constEnd() && stale->size() == 1) {
            // No stored row has the plan's slug, so it is free: no collision.
            cur = stale->first();
            if (!store.setSectionSlug(cur->sectionId, notNull(s->slug), &err))
                return fail(err);
            storedBySlug.remove(cur->slug);
            cur->slug = notNull(s->slug);
            storedBySlug.insert(cur->slug, *cur);
            reslugged = true;
            staleByTitle.remove(s->title);
        }

        // ANTS-3782 § 2.2 — which file this section came from, resolved
        // through plan.sources. Index 0 is the live roadmap and writes NULL.
        const std::optional<QString> wantSource =
            (s->sourceIndex >= 0 && s->sourceIndex < sourcePaths.size())
                ? sourcePaths.at(s->sourceIndex)
                : std::nullopt;
        const int wantPosition = wantPositionOf.value(s->slug, 0);

        if (!cur) {
            const auto sid = store.addSection(projectId, notNull(s->slug),
                                              notNull(s->title), s->level, wantPosition,
                                              parentId, &err);
            if (!sid)
                return fail(err);
            // A later plan section with the same slug finds this row, as the
            // per-slug query this lookup replaced did (an emoji-only heading
            // slugs to "", like the root).
            storedBySlug.insert(notNull(s->slug),
                                {*sid, notNull(s->slug), notNull(s->title), s->intro,
                                 s->level, parentId, wantSource, wantPosition});
            if (!s->intro.isEmpty() && !store.setSectionIntro(*sid, s->intro, &err))
                return fail(err);
            // addSection() takes no source, so without this call the column
            // could only ever hold its DDL NULL while every call reported
            // success — the ANTS-3767 defect one column along.
            if (!store.setSectionSource(*sid, wantSource, &err))
                return fail(err);
            sectionIds.insert(s->slug, *sid);
            // ANTS-5355 — the level-0 title/preamble section is reported apart
            // from the headed ones, matching roadmap_query's section_index.
            if (s->level == 0) out.preambleWritten = true;
            else               ++out.sectionsWritten;
            continue;
        }

        // A re-run: written only if it DIFFERS, which is what makes
        // sectionsWritten a count of changes rather than of attempts.
        const qint64 found = cur->sectionId;
        bool changed = reslugged;
        // ANTS-3796 § 2.3.1 — position joins the comparison, or a section that
        // MOVED reads as unchanged and Outcome::sectionsWritten stops counting
        // it. Note the dense sequence means a heading inserted mid-file
        // renumbers every section after it, so a re-run marks them all changed:
        // correct, since the rows did change, but the figure is then not a
        // count of EDITED sections.
        if (cur->title != s->title || cur->level != s->level ||
            cur->position != wantPosition || cur->parentId != parentId) {
            if (!store.updateSection(found, notNull(s->title), s->level, wantPosition,
                                     parentId, &err))
                return fail(err);
            changed = true;
        }
        if (cur->intro != s->intro) {
            if (!store.setSectionIntro(found, s->intro, &err))
                return fail(err);
            changed = true;
        }
        // ANTS-3782 § 2.2 — a section whose only change is its provenance DID
        // change, and counts toward sectionsWritten like any other field. A
        // re-run reporting it unchanged would make the one column that spec
        // adds the one column this Outcome cannot see. Reachable in practice
        // when a minor is rotated between two runs.
        if (cur->sourcePath != wantSource) {
            if (!store.setSectionSource(found, wantSource, &err))
                return fail(err);
            changed = true;
        }
        sectionIds.insert(s->slug, found);
        // ANTS-4490 — the else branch is the whole point: `sectionsWritten: 0`
        // on an idempotent re-run is indistinguishable from a counter that
        // never moved, and "0 written, 236 unchanged" says what happened.
        if (s->level == 0) {           // ANTS-5355
            if (changed) out.preambleWritten = true;
        } else if (changed) {
            ++out.sectionsWritten;
        } else {
            ++out.sectionsUnchanged;
        }
    }
    return true;
}

bool Loader::matchItems() {
    // Two plan items claiming one id_fold is refused HERE, with both line
    // numbers, rather than at step 3's putItem() as a bare
    // `UNIQUE constraint failed: item.project_id, item.id_fold`. The SQL abort
    // says which constraint broke and never which bullets broke it, and it
    // rolls back the whole project — so on Vestige (2026-08-18) one duplicate
    // label refused all 461 items with nothing in the envelope naming it, and
    // pinning it took a hand-written replica of the parser's id rules.
    //
    // Not demoted to id-less, which is the other available repair: the GFM
    // em-dash split (roadmapparse.cpp) puts the post-separator prose in the
    // headline and leaves the bold lead-in in the id ALONE, so dropping the id
    // deletes that label from the record. Inventing an identity to get past a
    // source the reader cannot disambiguate is also what ANTS-3771 exists to
    // stop doing. The duplicate is evidence the lead-in was prose, and only
    // the author can say which bullet keeps the name.
    const auto site = [&](const PlannedItem &p) {
        const QString path = p.sourceIndex < plan.sources.size()
                                 ? plan.sources.at(p.sourceIndex).path
                                 : QStringLiteral("<source %1>").arg(p.sourceIndex);
        return QStringLiteral("'%1' at %2:%3").arg(p.id, path).arg(p.firstLine);
    };
    QHash<QString, qsizetype> claimedBy;
    for (qsizetype i = 0; i < plan.items.size(); ++i) {
        const PlannedItem &it = plan.items.at(i);
        if (it.id.isEmpty())
            continue;
        // ANTS-5304 — refused here, naming the bullet, for the reason above:
        // putItem() would refuse it anyway, without saying which bullet.
        if (!RoadmapParse::isAsciiId(it.id))
            return fail(QStringLiteral("%1: %2. A bold lead-in that is prose counts as an "
                                       "id; rename it or give the bullet an ASCII id.")
                            .arg(site(it), RoadmapParse::nonAsciiIdError(it.id)));
        const QString fold = RoadmapParse::foldId(it.id);
        // value() with a sentinel rather than constFind(): dereferencing the
        // iterator trips -Wnull-dereference here, and an index is all this
        // needs.
        const qsizetype prior = claimedBy.value(fold, -1);
        if (prior < 0) {
            claimedBy.insert(fold, i);
            continue;
        }
        const PlannedItem &first = plan.items.at(prior);
        // ANTS-6649 — the hint speaks for each item's own idOrigin, never
        // for both from one of them.
        const bool firstQ  = first.idOrigin == QLatin1String("quarantined");
        const bool secondQ = it.idOrigin == QLatin1String("quarantined");
        QString hint;
        if (firstQ && secondQ)
            hint = QStringLiteral("Neither is an id-shaped token, so both were adopted "
                                  "from a leading bold label that is prose in at least "
                                  "one of them (ANTS-3771). ");
        else if (firstQ || secondQ)
            hint = QStringLiteral("'%1' is not an id-shaped token, so it was adopted from "
                                  "a leading bold label that may be prose (ANTS-3771). ")
                       .arg(firstQ ? first.id : it.id);
        // Each site carries ITS OWN spelling, because the fold is
        // case-insensitive and the two need not be spelled alike — quoting one
        // spelling for both sends the reader grepping for a string that occurs
        // once. site() above quotes each item's own id.
        return fail(QStringLiteral(
                        "two bullets claim one id — %1 and %2 — which the store folds "
                        "to the single identity '%3'. %4Give one of them a distinct id.")
                        .arg(site(first), site(it), fold, hint));
    }

    const auto items = store.listItems(projectId, &err);
    if (!items)
        return fail(err);
    existing = *items;

    QHash<QString, qint64> byIdFold;
    QHash<qint64, QString> foldByPk;   // ANTS-5329 — the inverse, for candidates
    for (const RoadmapStore::ItemRef &r : existing) {
        byIdFold.insert(r.idFold, r.itemPk);
        foldByPk.insert(r.itemPk, r.idFold);
    }
    // ANTS-7315 — § 2.6.1's key, indexed once, so a weak-key lookup reads one
    // bucket instead of every stored item. Each bucket keeps `existing`'s
    // item_pk order, which the pairing by order below relies on.
    QHash<QPair<qint64, QString>, QVector<qint64>> byWeakKey;
    for (const RoadmapStore::ItemRef &r : existing)
        if (r.idFromMigration)
            byWeakKey[{r.sectionId, r.headline}].push_back(r.itemPk);
    const auto foldsOf = [&foldByPk](const QVector<qint64> &pks) {
        QStringList out;
        for (qint64 pk : pks) out.append(foldByPk.value(pk));
        return out;
    };

    matchPk = QVector<qint64>(plan.items.size(), 0);
    // ANTS-5258 — sized with matchPk and for the same reason: both are indexed
    // by plan position, so they must be allocated before any pass writes one.
    out.itemMatches =
        QVector<RoadmapMigrateLoad::Outcome::ItemMatch>(plan.items.size());

    // The id pass runs to completion BEFORE the id-less one, and
    // the two-pass shape is the whole fix. § 2.6 calls `(project_id, id_fold)`
    // the store's own identity and § 2.6.1 calls its own key "the weakest thing
    // that is still safe", so a weak claim must never consume a row a strong one
    // needs. Interleaved in document order it can: on 2026-08-13 the id-less
    // bullet at ROADMAP.md:72 reached stored row ANTS-4141 first — an id run 1
    // had SYNTHESISED for it — and consumed it; the real, hand-filed ANTS-4141
    // bullet then found its row taken, fell through to the insert branch with a
    // non-empty id, and hit UNIQUE (project_id, id_fold). That aborts the entire
    // migration, so one collision costs every item in the plan.
    //
    // A displaced id-less item is not a loss: it fails to re-match, is inserted
    // fresh, and § 2.8 allocates it an id above the high-water. That is the
    // degradation § 2.6.1 already accepts for an edited headline.
    for (qsizetype i = 0; i < plan.items.size(); ++i) {
        const PlannedItem &it = plan.items.at(i);
        if (it.id.isEmpty())
            continue;
        // § 2.6 — the store's own identity, case-folded within a project.
        // Never headline, never position: both change while an item stays
        // itself, and matching on either would delete and re-create it,
        // destroying its history rows.
        const qint64 pk = byIdFold.value(RoadmapParse::foldId(it.id), 0);
        if (pk && !consumed.contains(pk)) {
            matchPk[i] = pk;
            consumed.insert(pk);
        }
    }

    // § 2.6.1 — an id-less item cannot be matched by id, and ~40% of the
    // corpus is id-less. Its natural key is the weakest thing that is still
    // safe: same section, migration-allocated id, byte-identical headline.
    // Both weak-key passes below call this one search, so the key and the
    // ambiguity record cannot drift apart between them. It is not a pure
    // lookup: more than one candidate notes ambiguous_rematch and marks
    // itemMatches[i]. The ambiguity is explained at the first pass.
    const auto weakKeyCandidatesNotingAmbiguity = [&](qsizetype i) {
        const PlannedItem &it = plan.items.at(i);
        const qint64 sectionId = sectionIds.value(it.sectionSlug, 0);
        QVector<qint64> candidates;
        if (const auto bucket = byWeakKey.constFind({sectionId, it.headline});
            bucket != byWeakKey.constEnd())
            for (const qint64 pk : *bucket)
                if (!consumed.contains(pk))
                    candidates.push_back(pk);
        if (candidates.size() > 1) {
            note("ambiguous_rematch", it.headline);
            out.itemMatches[i].ambiguous = true;                    // ANTS-5258
            out.itemMatches[i].candidateIds = foldsOf(candidates);  // ANTS-5329
        }
        return candidates;
    };

    for (qsizetype i = 0; i < plan.items.size(); ++i) {
        if (!plan.items.at(i).id.isEmpty())
            continue;
        const QVector<qint64> candidates = weakKeyCandidatesNotingAmbiguity(i);
        if (!candidates.isEmpty()) {
            // An ambiguous group is paired BY ORDER rather than refused.
            //
            // § 2.6.1 originally refused to match here at all, reasoning that
            // picking one of two could move history onto the wrong item.
            // Running the corpus (2026-08-01) measured what that refusal
            // costs: 3D_Engine has 15 such items, so every re-run inserted 15
            // and orphaned 15 — for ever, unbounded, against a source nobody
            // had edited, which is INV-2 false on real data.
            //
            // The refusal was protecting a distinction that does not exist.
            // Two stored items in one section with byte-identical headlines,
            // both migration-allocated, are indistinguishable by every field
            // the plan carries — so "the wrong one" is not a state anything
            // can observe. What IS observable is order, and both sides have a
            // stable one: `existing` is ordered by item_pk and the plan is in
            // document order, so the k-th plan item claims the k-th stored
            // item and an unchanged re-run reproduces the same pairing.
            // Leftovers degrade the way the rest of § 2.6 already does — a
            // surplus stored item becomes an orphan, a surplus plan item a
            // new insert.
            //
            // The note still fires, because the source really is ambiguous
            // and the human should know the pairing rests on order alone.
            // ANTS-5258 — recorded PER ITEM as well as as a note. The note
            // has always fired here, and a note carries no line and cannot be
            // correlated back to the bullet it belongs to, so a caller could
            // see that SOMETHING was paired by order and never which.
            matchPk[i] = candidates.first();
            consumed.insert(candidates.first());
        }
    }

    // ANTS-4500 § 4.5 — an id-BEARING item that matched no stored id falls back
    // to § 2.6.1's key before being treated as new. Not optional: a stored row
    // holds `DEMO-S0001` while the person filing that item by hand writes a
    // conventional id, so § 2.6's match fails and the migration produces a
    // fresh insert PLUS an orphan. ANTS-4343 is evidence that path is used.
    //
    // THIRD, after the id-less pass and not interleaved with it, on that pass's
    // own argument: this claim is exactly as weak as § 2.6.1's and must not
    // consume a row the sanctioned weak claim needs.
    for (qsizetype i = 0; i < plan.items.size(); ++i) {
        const PlannedItem &it = plan.items.at(i);
        if (it.id.isEmpty() || matchPk.at(i))
            continue;
        const QVector<qint64> candidates = weakKeyCandidatesNotingAmbiguity(i);
        if (candidates.isEmpty())
            continue;
        const qint64 pk = candidates.first();
        matchPk[i] = pk;
        consumed.insert(pk);

        // THE SOURCE'S ID WINS. Keeping the stored `-S` id would make the next
        // render overwrite the author's own hand-written id in ROADMAP.md,
        // which is the file losing an authored edit. Nothing cites a
        // synthesised id by contract — § 4.1's whole purpose is to mark it as
        // not a citation target — so replacing it costs nothing the stored id
        // was carrying. `element` and `history` key on item_pk, not on the id
        // string, so they follow the row.
        const auto cur = store.readItem(pk, &err);
        if (!cur)
            return fail(err.isEmpty() ? QStringLiteral("no such item %1").arg(pk) : err);
        if (cur->id == it.id)
            continue;
        if (!store.reassignItemId(pk, it.id, &err))
            return fail(err);
        // ANTS-6733 L14-07 — `existing` was read before this pass; the match
        // record built from it below must name the id the row holds now.
        for (RoadmapStore::ItemRef &r : existing)
            if (r.itemPk == pk)
                r.idFold = RoadmapParse::foldId(it.id);
        err.clear();
        const auto storedSeq = store.maxHistorySeq(pk, opts.changedAt, &err);
        if (!err.isEmpty())
            return fail(err);
        int seq = storedSeq.value_or(-1) + 1;
        if (!recordHistory(pk, QStringLiteral("id"), cur->id, it.id, &seq))
            return false;
        note("id_reassigned", QStringLiteral("%1 -> %2").arg(cur->id, it.id));
    }

    // ANTS-5662 — a NEW item with an empty headline is refused by name, for
    // the duplicate-id reason above. The reader keeps an id-bearing bullet
    // whose headline did not parse (no bold span, or an unclosed `**`), and
    // putItem() died on `NOT NULL constraint failed: item.headline`. A MATCHED
    // item may arrive empty: its stored headline stands (field_conflict).
    for (qsizetype i = 0; i < plan.items.size(); ++i) {
        const PlannedItem &it = plan.items.at(i);
        if (!matchPk.at(i) && it.headline.isEmpty())
            return fail(QStringLiteral(
                            "bullet %1 has no headline. Write it in bold after the "
                            "id, as `**Headline.**` (roadmap-format.md § 3.5).")
                            .arg(site(it)));
    }

    // ANTS-5258 — resolve the per-item match records, AFTER every pass has
    // run. Not inside the passes: the third pass REASSIGNS a matched row's id
    // to the source's (the "source's id wins" rule just above), so an id read
    // mid-pass would be the one about to be overwritten rather than the one
    // the reviewer will see.
    //
    // The headline is taken from the STORED row, not the plan's. They are
    // byte-identical by the match key's own definition, so either would do
    // today — the stored one is chosen because it is what the match was made
    // against, and a future weakening of the key would make the plan's a
    // quiet lie rather than an obvious one.
    if (!out.itemMatches.isEmpty()) {
        QHash<qint64, const RoadmapStore::ItemRef *> byPk;
        byPk.reserve(existing.size());
        for (const RoadmapStore::ItemRef &r : existing)
            byPk.insert(r.itemPk, &r);
        for (qsizetype i = 0; i < plan.items.size(); ++i) {
            const qint64 pk = matchPk.at(i);
            if (!pk)
                continue;
            RoadmapMigrateLoad::Outcome::ItemMatch &m = out.itemMatches[i];
            m.matched = true;
            if (const auto *r = byPk.value(pk, nullptr)) {
                // idFold, because ItemRef carries no raw id. Matching is
                // case-folded within a project (INV-3), so this IS the
                // identity the match used.
                m.matchedId       = r->idFold;
                m.matchedHeadline = r->headline;
            }
        }
    }
    return true;
}

// ANTS-8039 — whether a planned `Priority:` value belongs in the column. It
// stays body text where the line was not in the trailer run, and where the
// stored item already holds its value that way: no re-import moves it.
bool priorityStaysInBody(const PlannedItem &it, const RoadmapStore::ItemWrite &cur) {
    return !cur.priority && (RoadmapParse::priorityIn(cur.body).band > 0
                             || RoadmapParse::priorityIn(it.body).band > 0);
}

// The priority half of applyPlanFields(), on its rules: a file without the line
// does not clear a stored value.
bool Loader::applyPlanPriority(const PlannedItem &it, qint64 itemPk,
                               const RoadmapStore::ItemWrite &cur, int *seq,
                               const std::function<bool()> &primeSeq, FieldChanges *chg) {
    const RoadmapParse::Priority stored = RoadmapStore::priorityOf(cur);
    if (it.priority == stored)
        return true;
    const auto text = [](const RoadmapParse::Priority &p) {
        return p.band > 0 ? RoadmapRender::priorityLine(p) : QString();
    };
    const Field f{QStringLiteral("priority"), text(it.priority), text(stored),
                  it.priority.band == 0, stored.band == 0};
    if (f.planEmpty) {
        // A pass block never carries the line, so its absence says nothing.
        if (plan.sources.at(it.sourceIndex).format == QLatin1String("pass-headings"))
            return true;
        fieldConflict(chg->id, f.column);
        chg->fieldsSuppressed.append(f.column);
        chg->values.append(valueChange(f, true));
        return true;
    }
    if (!store.setItemPriority(itemPk, it.priority, QStringLiteral("asserted"), &err))
        return fail(err);
    if (!primeSeq() || !recordHistory(itemPk, f.column, f.storedText, f.planText, seq))
        return false;
    chg->changed = true;
    chg->changedGoverned = true;
    chg->fields.append(f.column);
    chg->values.append(valueChange(f, false));
    return true;
}

bool Loader::applyPlanFields(const PlannedItem &planned, qint64 itemPk, FieldChanges *chg) {
    const auto stored = storedItems.constFind(itemPk);
    if (stored == storedItems.constEnd())
        return fail(QStringLiteral("no such item %1").arg(itemPk));
    const RoadmapStore::ItemWrite *const cur = &stored.value();
    const bool priorityInBody = priorityStaysInBody(planned, *cur);
    PlannedItem it = planned;
    if (priorityInBody)
        it.body = planned.bodyWithPriority;

    int seq = 0;
    bool seqPrimed = false;
    // § 2.9 — continue from the stored maximum for this (item, stamp), never
    // restart at 0: two runs given the same stamp would otherwise collide on
    // UNIQUE (item_pk, changed_at, seq) and abort the whole project, and a
    // caller stamping two runs identically is not a misuse. nullopt means no
    // row yet, so the first row is seq 0.
    const auto primeSeq = [&]() {
        if (seqPrimed)
            return true;
        err.clear();
        const auto storedSeq = store.maxHistorySeq(itemPk, opts.changedAt, &err);
        if (!err.isEmpty())
            return fail(err);
        seq = storedSeq.value_or(-1) + 1;
        seqPrimed = true;
        return true;
    };
    *chg = FieldChanges{};
    // The plan's id when it carries one, the row's when it does not — the form
    // the `field_conflict` note below already uses. A matched item whose source
    // bullet has no id is a real state (§ 2.6.1 pairs by headline and order),
    // and reporting an empty id names nothing a caller can act on.
    chg->id = it.id.isEmpty() ? cur->id : it.id;

    for (const Field &f : fieldsOf(it, *cur)) {
        if (f.planText == f.storedText)
            continue;
        // ANTS-4507 — a stored Source ending in '.' renders the same line as
        // one without (the render adds the stop only where it is missing), and
        // the parse drops it. The file cannot hold that difference, so it is
        // not drift, and the stored text is left as it is.
        if (f.column == QLatin1String("source")
            && RoadmapRender::withoutStop(f.storedText) == f.planText)
            continue;

        const QString prov = provenanceFor(it, f.column);

        // § 2.6 "defaulted does not overwrite" (ANTS-4498). Import's own guess
        // is not evidence, so it never replaces a value the source once
        // declared — the effect being that a re-run can only ADD information,
        // which is what makes it safe to re-run without a backup. Same
        // `field_conflict` note as the sibling rule below: the cause is
        // identical (the source did not say this) and so is the remedy.
        //
        // Disjoint from that rule rather than overlapping it: every defaulted
        // value is a non-empty literal (`implement`, `planned`, and
        // statusFromMarker()'s unconditional `planned`), so no field satisfies
        // both. Checked BEFORE the write, not after, or the note would report a
        // suppression that had already happened.
        if (prov == QLatin1String("defaulted") && !f.storedEmpty) {
            fieldConflict(chg->id, f.column);
            chg->fieldsSuppressed.append(f.column);   // ANTS-4522
            chg->values.append(valueChange(f, true));
            continue;
        }

        if (f.planEmpty && !f.storedEmpty) {
            // "Empty does not overwrite" — with one exception. `body` is the
            // only field whose emptiness in source is meaningful (a bullet
            // whose continuation lines were deleted), and it is cleared to SQL
            // NULL rather than '' so one logical state has one representation.
            if (f.column != QLatin1String("body")) {
                fieldConflict(chg->id, f.column);
                chg->fieldsSuppressed.append(f.column);   // ANTS-4522
                chg->values.append(valueChange(f, true));
                continue;
            }
            if (!store.clearItemField(itemPk, f.column, prov, &err))
                return fail(err);
        } else if (!store.setItemField(itemPk, f.column, f.planText, prov, &err)) {
            return fail(err);
        }

        if (!primeSeq())
            return false;
        if (!recordHistory(itemPk, f.column, f.storedText, f.planText, &seq))
            return false;
        chg->changed = true;
        chg->fields.append(f.column);
        chg->values.append(valueChange(f, false));
        // ANTS-4065 § 2.6 — `extras` is the one field here outside the governed
        // set. Phrased as an exclusion rather than a list of the eight, so a
        // column added to fieldsOf() is governed by default: a new source-backed
        // column that silently escaped the round-trip gate would be the exact
        // failure this counter exists to catch.
        if (f.column != QLatin1String("extras"))
            chg->changedGoverned = true;
    }

    if (!priorityInBody && !applyPlanPriority(it, itemPk, *cur, &seq, primeSeq, chg))
        return false;

    // § 2.6 (ANTS-4343) — the one id_origin transition. A synthesised row the
    // source now declares becomes `parsed`. The plan side is checked HERE:
    // markIdParsed() guards only the stored side, and an id-less re-match
    // marked parsed would leave § 2.6.1's key and be re-inserted next run.
    // Runs after matchItems(), so the fallback's reassigned id is final. Not
    // governed: the render does not read the column.
    if (it.idOrigin == QLatin1String("parsed")
        && cur->idOrigin == QLatin1String("synthesised")) {
        const auto marked = store.markIdParsed(itemPk, &err);
        if (!marked)
            return fail(err);
        if (*marked) {
            if (!primeSeq())
                return false;
            if (!recordHistory(itemPk, QStringLiteral("id_origin"), cur->idOrigin,
                               QStringLiteral("parsed"), &seq))
                return false;
            chg->changed = true;
            chg->fields.append(QStringLiteral("id_origin"));
        }
    }
    return true;
}

bool Loader::recordHistory(qint64 itemPk, const QString &field, const QString &oldValue,
                           const QString &newValue, int *seq) {
    QString hErr;
    if (store.appendHistory(itemPk, opts.changedAt, *seq, field, oldValue, newValue,
                            &hErr)) {
        ++*seq;
        ++out.historyRows;
        return true;
    }

    // § 2.5's ONE exception, and how the loader tells it from any other failure
    // has to be mechanical: appendHistory() reports both the same way, and
    // string-matching an error message is exactly the invention this avoids.
    //
    // The discriminator RE-EVALUATES the store's own predicate rather than
    // comparing historyBytes() against the cap, which is what the spec said and
    // what implementing it disproved: appendHistory() refuses when
    // stored + incoming > cap, so at the moment of refusal the STORED bytes are
    // still below the cap in every case except an exact landing — the first
    // refusal on an empty history compares 0 against the cap and reads as "some
    // other failure", which would abort the project the exception exists to
    // save.
    //
    // ANTS-3822 § 2.3.1 moved that predicate onto the store as
    // historyWouldExceedCap(), so this is now the store's own comparison rather
    // than a faithful copy of it. The reasoning above is kept because it is why
    // the accessor exists at all — the naive form is the one a reader reaches
    // for, and it is backwards.
    // ANTS-4503 — UTF-8 bytes, matching historyBytes(). QString::size() is
    // UTF-16 code units, which agrees with neither the stored measure nor the
    // name of the budget.
    const qint64 incoming = field.toUtf8().size() + oldValue.toUtf8().size()
                            + newValue.toUtf8().size();
    if (store.historyWouldExceedCap(incoming)) {
        note("history_capped", QStringLiteral("%1: %2").arg(itemPk).arg(field));
        return true;
    }
    return fail(hErr);
}

bool Loader::allocateId(QString *allocated) {
    if (!prefixResolved) {
        // § 2.8 step 1. The store's own row wins: it is what the project
        // already allocates under, and deriving the prefix afresh from a source
        // file that carries no ids would let a renamed directory start a second
        // counter.
        //
        // ANTS-3771 § 2.3 — ABOVE all three. The store row records what THIS
        // STORE has allocated; the declaration records what the PROJECT has
        // decided, and where they disagree the project is right and the row is
        // a stale artefact of an earlier migration.
        err.clear();
        const auto storedPrefix = store.idPrefixFor(projectId, &err);
        if (!err.isEmpty())
            return fail(err);
        if (!opts.idFormat.prefix.isEmpty()) {
            prefix = opts.idFormat.prefix;
        } else if (storedPrefix) {
            prefix = *storedPrefix;
        } else {
            // Failing that, the most frequent prefix among the plan's PARSED
            // ids — ties by first appearance in document order. A prefix is the
            // text before an id's FINAL '-'; an id with no '-' (`Sh4`, the
            // legacy bold form) contributes none.
            QHash<QString, int> freq;
            QStringList order;
            for (const PlannedItem &p : plan.items) {
                if (p.idOrigin != QLatin1String("parsed"))
                    continue;
                const int cut = p.id.lastIndexOf(QLatin1Char('-'));
                if (cut <= 0)
                    continue;
                const QString pre = p.id.left(cut);
                if (!freq.contains(pre))
                    order << pre;
                ++freq[pre];
            }
            for (const QString &candidate : std::as_const(order)) {
                if (prefix.isEmpty() || freq.value(candidate) > freq.value(prefix))
                    prefix = candidate;
            }
            if (prefix.isEmpty()) {
                // And failing THAT — a project with no id-bearing items at all,
                // which is the first-run case for several of the corpus's ten —
                // the same fallback roadmap_log uses: RoadmapParse::leafIdPrefix
                // of the project root's leaf directory.
                const QString leaf = QFileInfo(QDir::cleanPath(opts.projectRoot)).fileName();
                prefix = RoadmapParse::leafIdPrefix(leaf);
                out.idPrefixGuessed = prefix;   // ANTS-5374
            }
        }

        // ANTS-4500 § 4.2 — the floor for a SYNTHESIS allocation, which is a
        // different question from § 2.8 step 2's. That step floors the REAL
        // prefix and is untouched here: an invented id no longer draws from it,
        // so nothing in this function reads it any more.
        //
        // Three terms, and none dominates. Step 2's own 2026-08-13 amendment
        // exists because a single term was measured wrong on this project; the
        // synthesis namespace has that same exposure plus one more, because its
        // ids can reach the file and come back.
        //
        //   1. the stored `<prefix>#S` counter row;
        //   2. the maximum S-suffix among the project's STORED ids; and
        //   3. the maximum S-suffix among the PLAN's parsed ids.
        //
        // Term 3 is the one that covers a store restored behind its file. Terms
        // 1 and 2 both read the store, so a restore that lost the `item` rows
        // loses both; only the plan sees what the file already holds.
        err.clear();
        const auto storedHigh = store.idHighWater(projectId, synthCounterKey(prefix), &err);
        if (!err.isEmpty())
            return fail(err);
        highWater = storedHigh ? *storedHigh : 0;

        err.clear();
        const auto storedMax = store.maxSynthesisedId(projectId, prefix, &err);
        if (!err.isEmpty())
            return fail(err);
        if (storedMax && *storedMax > highWater)
            highWater = *storedMax;

        // Matched on the whole `<prefix>-S` lead rather than on the final '-':
        // the suffix of a synthesised id is not an integer, so step 2's parse
        // rejects it — which is exactly what keeps it out of the REAL prefix's
        // floor, and equally what leaves it invisible here without this loop.
        const QString synthLead = prefix + QStringLiteral("-S");
        for (const PlannedItem &p : plan.items) {
            if (p.idOrigin != QLatin1String("parsed") || !p.id.startsWith(synthLead))
                continue;
            bool isInt = false;
            const qint64 n = p.id.mid(synthLead.size()).toLongLong(&isInt);
            if (isInt && n > highWater)
                highWater = n;
        }
        prefixResolved = true;
    }

    ++highWater;
    // ANTS-4500 § 4.1 — the `-S` infix marks the id as INVENTED, so a reader
    // can tell at sight which ids are quotable. Zero-padded to four digits and
    // wider once the counter passes them, mirroring the allocated form
    // roadmap-format.md § 3.5.1 pins. The choice is permanent: it is baked into
    // every stored id and every citation of it thereafter.
    *allocated = QStringLiteral("%1-S%2").arg(
        prefix, QString::number(highWater).rightJustified(4, QLatin1Char('0')));
    ++out.idsAllocated;
    note("id_allocated", *allocated);
    return true;
}

bool Loader::updateMatched() {
    if (!consumed.isEmpty()) {   // nothing matched: no stored row is read
        auto items = store.readItems(projectId, &err);
        if (!items)
            return fail(err);
        storedItems = std::move(*items);
    }
    for (qsizetype i = 0; i < plan.items.size(); ++i) {
        if (!matchPk.at(i))
            continue;
        FieldChanges chg;
        if (!applyPlanFields(plan.items.at(i), matchPk.at(i), &chg))
            return false;
        chg.changed ? ++out.itemsUpdated : ++out.itemsUnchanged;
        if (chg.changedGoverned) ++out.itemsUpdatedGoverned;
        // ANTS-4479 — capped HERE, where the entries are collected, so a
        // project with thousands of updates accumulates nothing unbounded in
        // the Outcome.
        //
        // ANTS-4522 — an item whose differences were ALL suppressed belongs in
        // the plan too. It used to qualify on `chg.changed` alone, so such an
        // item appeared nowhere in `updated_items` while `notes[]` carried a
        // field_conflict for it: a preview that reads as coverage and is not.
        // Its entry carries an empty `fields`, which is the honest shape —
        // nothing moves — and a non-empty `fieldsSuppressed`.
        if (!chg.changed && chg.fieldsSuppressed.isEmpty())
            continue;
        // ANTS-4992 — a scoped report skips other ids before the cap, so the
        // cap can no longer hide the one the caller asked about.
        if (!opts.onlyIdFolds.isEmpty() && !opts.onlyIdFolds.contains(RoadmapParse::foldId(chg.id)))
            continue;
        if (out.updatedItems.size() < kMaxUpdatedItems)
            out.updatedItems.append({chg.id, chg.fields, chg.fieldsSuppressed,
                                     chg.values});
        else
            ++out.updatedItemsDropped;
    }
    storedItems = {};   // the rebuild does not need it
    return true;
}

// ANTS-7315 — a section the plan carries whose stored elements already equal
// the plan's, row for row: kind, position, payload and the item each files.
// Clearing and re-inserting it would write the same rows back, so
// rebuildElements() leaves it alone. Equality also rules out every case its
// steps 1 and 4 handle: a new item has no stored row, and an orphan or a
// deleted item has no planned one, so a section holding either is rebuilt.
bool Loader::markUnchangedSections() {
    err.clear();
    const auto storedElements = store.listProjectElements(projectId, &err);
    if (!storedElements)
        return fail(err);
    QHash<qint64, QVector<RoadmapStore::ElementRow>> planned;
    for (qsizetype i = 0; i < plan.items.size(); ++i) {
        const PlannedItem &it = plan.items.at(i);
        planned[sectionIds.value(it.sectionSlug, 0)].push_back(
            {it.position, QStringLiteral("item"), std::nullopt, matchPk.at(i), {}});
    }
    for (const RoadmapMigrate::PlannedElement &e : plan.elements)
        planned[sectionIds.value(e.sectionSlug, 0)].push_back(
            {e.position, e.kind, e.payload, 0, {}});
    const auto same = [](const RoadmapStore::ElementRow &a,
                         const RoadmapStore::ElementRow &b) {
        return a.position == b.position && a.kind == b.kind &&
               a.payload == b.payload && a.itemPk == b.itemPk;
    };
    for (const qint64 sid : std::as_const(plannedSections)) {
        QVector<RoadmapStore::ElementRow> want = planned.value(sid);
        std::sort(want.begin(), want.end(),
                  [](const RoadmapStore::ElementRow &a, const RoadmapStore::ElementRow &b) {
                      return a.position < b.position;
                  });
        const QVector<RoadmapStore::ElementRow> have = storedElements->value(sid);
        if (std::equal(want.cbegin(), want.cend(), have.cbegin(), have.cend(), same)) {
            unchangedSections.insert(sid);
            out.elementsUnchanged += int(want.size());
        }
    }
    return true;
}

bool Loader::rebuildElements() {
    // Rebuilt, not diffed, apart from the sections markUnchangedSections()
    // finds equal: `element` has UNIQUE (section_id, position) and
    // SQLite enforces it as each row is written, so an in-place shift fails at
    // the first row whose new position is still held by a row that has not
    // moved yet.
    for (const PlannedSection &s : plan.sections)
        plannedSections.insert(sectionIds.value(s.slug, 0));
    plannedSections.remove(0);

    if (!markUnchangedSections())
        return false;

    // Step 1, and it must precede the delete: once the element rows are gone
    // the store has no other record of where an item was filed — there is no
    // item.section column. Only the rows that need it are read: an orphan in a
    // cleared section needs its position for ordering, and a MATCHED item
    // whose stored section the plan no longer carries needs unfiling, because
    // step 2 will not clear that section and fileItem() refuses a double file.
    struct Orphan {
        qint64 itemPk = 0, sectionId = 0;
        int    position = 0;
    };
    QVector<Orphan> orphans;
    // ANTS-5287 (§ 2.7) — an absent item is deleted unless another row
    // references it or the caller set keepAbsent. Collected first and deleted
    // only after the guard below, so a refused load has counted everything and
    // deleted nothing (the rollback would undo it either way).
    out.itemsStored = int(existing.size());
    QVector<const RoadmapStore::ItemRef *> toDelete;
    for (const RoadmapStore::ItemRef &r : existing) {
        const bool matched = consumed.contains(r.itemPk);
        const bool cleared = plannedSections.contains(r.sectionId);

        if (matched) {
            if (!cleared && r.sectionId != 0 && !store.unfileItem(r.itemPk, &err))
                return fail(err);
            continue;
        }

        if (!opts.keepAbsent) {
            const auto referenced = store.itemIsReferenced(r.itemPk, &err);
            if (!referenced)
                return fail(err);
            if (!*referenced) {
                toDelete.push_back(&r);
                continue;
            }
        }

        ++out.itemsOrphaned;
        note("orphaned_item", r.idFold);
        if (!cleared && r.sectionId != 0)
            continue;    // its element row is not deleted; it stays where it is

        Orphan o;
        o.itemPk = r.itemPk;
        o.sectionId = r.sectionId;
        if (r.sectionId != 0) {
            const auto cur = store.readItem(r.itemPk, &err);
            if (!cur)
                return fail(err.isEmpty() ? QStringLiteral("no such item %1").arg(r.itemPk)
                                          : err);
            o.position = cur->position;
        }
        orphans.push_back(o);
    }

    out.itemsDeleted = int(toDelete.size());
    for (const RoadmapStore::ItemRef *r : std::as_const(toDelete))
        note("deleted_item", r->idFold);
    // § 2.7's guard: more than a quarter of the stored items, unaccepted.
    if (qint64(toDelete.size()) * 4 > qint64(existing.size()) && !opts.acceptDeletions) {
        massDeletion = true;
        const QString msg = QStringLiteral(
            "this load would delete %1 of the project's %2 stored items, more "
            "than a quarter; pass acceptDeletions to allow it")
                                .arg(toDelete.size()).arg(existing.size());
        note("mass_deletion", msg);
        return fail(msg);
    }
    for (const RoadmapStore::ItemRef *r : std::as_const(toDelete)) {
        if (!store.deleteItem(r->itemPk, &err))
            return fail(err);
    }

    // Step 2 — per section the plan carries, never project-wide. A section
    // retained because the plan no longer mentions it also holds narration and
    // table rows the plan cannot supply, and nothing re-inserts them.
    for (const qint64 sid : std::as_const(plannedSections)) {
        if (unchangedSections.contains(sid))
            continue;
        if (!store.clearSectionElements(sid, &err))
            return fail(err);
    }

    // Step 3 — re-insert from the plan into every section step 2 emptied, all
    // three element kinds in one pass per section. New items via putItem(),
    // which files as it inserts; matched ones via fileItem(), without which
    // every matched item would end the transaction unfiled.
    QHash<qint64, int> nextPosition;
    itemPk = QVector<qint64>(plan.items.size(), 0);
    for (qsizetype i = 0; i < plan.items.size(); ++i) {
        const PlannedItem &it = plan.items.at(i);
        const qint64 sid = sectionIds.value(it.sectionSlug, 0);
        if (!sid)
            return fail(QStringLiteral("item %1 names an unknown section '%2'")
                            .arg(it.id.isEmpty() ? it.headline : it.id, it.sectionSlug));

        nextPosition[sid] = std::max(nextPosition.value(sid, 0), it.position + 1);
        if (unchangedSections.contains(sid)) {
            itemPk[i] = matchPk.at(i);   // all matched: markUnchangedSections()
            continue;
        }
        if (const qint64 pk = matchPk.at(i)) {
            if (!store.fileItem(pk, sid, it.position, &err))
                return fail(err);
            itemPk[i] = pk;
        } else {
            QString id = it.id;
            if (id.isEmpty() && !allocateId(&id))
                return false;
            RoadmapStore::ItemWrite w =
                RoadmapMigrateLoad::itemWriteFrom(it, projectId, id, sid);
            const auto newPk = store.putItem(w, &err);
            if (!newPk)
                return fail(err);
            itemPk[i] = *newPk;
            ++out.itemsInserted;
        }
        ++out.elementsWritten;
    }
    for (const RoadmapMigrate::PlannedElement &e : plan.elements) {
        const qint64 sid = sectionIds.value(e.sectionSlug, 0);
        if (!sid)
            return fail(QStringLiteral("element names an unknown section '%1'")
                            .arg(e.sectionSlug));
        nextPosition[sid] = std::max(nextPosition.value(sid, 0), e.position + 1);
        ++out.nonItemElements;
        if (unchangedSections.contains(sid))
            continue;
        if (!store.addElement(sid, e.position, e.kind, e.payload, &err))
            return fail(err);
        ++out.elementsWritten;
    }

    // Step 4 — re-file every orphan whose element row step 2 deleted, at the
    // end of that same section AFTER every element the plan placed there:
    // position is one sequence per section shared by items, narration and
    // tables alike, so "after the last item" can land on a row a narration
    // already holds. Ascending captured position, ties by item_pk — any total
    // order satisfies INV-4, but an unstated one makes the re-run
    // non-deterministic.
    std::stable_sort(orphans.begin(), orphans.end(), [](const Orphan &a, const Orphan &b) {
        return a.position != b.position ? a.position < b.position : a.itemPk < b.itemPk;
    });
    qint64 rootSection = 0;
    for (const Orphan &o : std::as_const(orphans)) {
        qint64 sid = o.sectionId;
        if (sid == 0) {
            // § 2.7 — the orphan's section is gone from the store entirely.
            // Nothing in this spec produces that state; a store rebuilt from an
            // export that omitted the section does. It is handled rather than
            // assumed away because the loader cannot tell which tool wrote the
            // store it opened. The synthetic root is the same row the plan uses
            // for content above the first heading.
            if (!rootSection) {
                const QString rootSlug = QString::fromUtf8("");
                if (const auto found = store.findSection(projectId, rootSlug, &err)) {
                    rootSection = *found;
                } else {
                    // position 0: this root is created outside the plan, so it is
                    // outside INV-4's dense sequence, and 0 is where a synthetic
                    // root belongs in document order. A collision with the plan's
                    // own position 0 is permitted (§ 2.1 leaves distinctness to the
                    // writer) and sectionOrderLess()'s slug tie-break settles it —
                    // this row's slug is "", which sorts first regardless.
                    // A failed lookup (err set) skips the add and fails as-is.
                    std::optional<qint64> made;
                    if (err.isEmpty())
                        made = store.addSection(projectId, rootSlug, rootSlug,
                                                0, 0, std::nullopt, &err);
                    if (!made)
                        return fail(err);
                    rootSection = *made;
                }
            }
            sid = rootSection;
        }
        // A section the plan does not carry kept its rows: file after them.
        if (!nextPosition.contains(sid)) {
            const auto held = store.listElements(sid, &err);
            if (!held)
                return fail(err);
            for (const auto &row : *held)
                nextPosition[sid] = std::max(nextPosition.value(sid, 0), row.position + 1);
        }
        const int position = nextPosition.value(sid, 0);
        if (!store.fileItem(o.itemPk, sid, position, &err))
            return fail(err);
        nextPosition[sid] = position + 1;
        ++out.elementsWritten;
    }
    return true;
}

// ANTS-4079 § 2.5 — one row per link line id, once every item has a pk. The
// ids markUnresolvedLinks() could not place are skipped here and live on in
// `extras`. Insert-if-absent, because a re-migration keeps matched items and
// with them their rows. No cycle refusal: op:"link" owns that, and import
// restores what the file holds (ANTS-3810 INV-2). Keyed on the pk step 3
// filed, not the parsed id: an id-less bullet has none (ANTS-6649 row 152).
bool Loader::writeLinks() {
    for (qsizetype i = 0; i < plan.items.size(); ++i) {
        const PlannedItem &it = plan.items.at(i);
        const qint64 src = itemPk.at(i);
        // § 2.6 — the converted types, from the lines the body keeps. The
        // values it cannot hold are already in extras (markUnresolvedLinks).
        if (!store.syncConvertedLinks(src, it.body, nullptr, &err))
            return fail(err);
        const QJsonObject unresolved =
            it.extras.value(QStringLiteral("unresolved_links")).toObject();
        for (auto t = it.links.cbegin(); t != it.links.cend(); ++t) {
            const QJsonArray skip = unresolved.value(t.key()).toArray();
            for (const QString &id : t.value()) {
                if (skip.contains(id))
                    continue;
                const auto dst = store.resolveLinkTarget(projectId, id, &err);
                if (!dst) {
                    if (!err.isEmpty())
                        return fail(err);
                    continue;
                }
                const auto has = store.hasRelation(t.key(), src, *dst, &err);
                if (!has)
                    return fail(err);
                if (*has)
                    continue;
                const bool ok = dst->itemPk
                    ? store.relateItems(t.key(), src, *dst->itemPk, &err)
                    : store.relateCrossProject(t.key(), src, dst->exportSlug,
                                               dst->idFold, &err);
                if (!ok)
                    return fail(err);
            }
        }
    }
    return true;
}

bool Loader::writeTail() {
    if (plan.legend && !store.setLegend(projectId, plan.legend->entries, &err))
        return fail(err);

    // Only when this run allocated: a plan with nothing to allocate must leave
    // id_prefix untouched, which is what makes INV-6's first-run leg — no row
    // at all after a failed load — an assertion about the rollback rather than
    // about this branch.
    if (out.idsAllocated > 0) {
        // ANTS-4500 § 4.2 — the SYNTHESIS counter, under a key no declared
        // prefix can collide with. This is what stops invented ids spending the
        // space real items allocate from.
        if (!store.raiseIdHighWater(projectId, synthCounterKey(prefix), highWater, &err))
            return fail(err);
        // And the real prefix's row, ENSURED rather than advanced. Without it a
        // wholly-synthesised project carries only a `#S` row, so idPrefixFor()
        // finds nothing: fold-in gives up on an empty result and the append
        // allocator falls through to a directory-leaf guess, which is two id
        // families in one store. Three corpus projects are synthesised in full,
        // so this is the expected case there, not an edge.
        //
        // The value stays 0 deliberately. What this project has actually
        // allocated is maxAllocatedId()'s to report — it reads the ids off the
        // items and cannot be wrong — and allocationFloor() takes both. Writing
        // a computed number here would be a second, weaker producer of the same
        // fact. raiseIdHighWater() is upward-only, so this never lowers an
        // existing row.
        if (!store.raiseIdHighWater(projectId, prefix, 0, &err))
            return fail(err);
    }
    return true;
}

}  // namespace

namespace {
// ANTS-4079 § 2.5 — a link id the store will not hold goes to the item's
// `extras` as `unresolved_links` BEFORE any write, so the matched-item field
// comparison sees the same extras on every re-run and the render can put the
// id back in its line. An id resolves when the plan files it, or when another
// project holds it or owns its prefix; an id of this project the plan drops,
// or the item's own id, does not.
bool markUnresolvedLinks(const RoadmapStore &store, MigrationPlan &plan, QString *error) {
    const std::optional<qint64> self = store.projectIdForSlug(plan.exportSlug);
    QSet<QString> planned;
    for (const PlannedItem &it : std::as_const(plan.items))
        if (!it.id.isEmpty())
            planned.insert(RoadmapParse::foldId(it.id));
    QString lookupError;
    const auto resolves = [&](const QString &id, const QString &own) {
        const QString fold = RoadmapParse::foldId(id);
        if (fold == own)
            return false;
        if (planned.contains(fold))
            return true;
        QString why;
        bool failed = false;
        const auto dst = store.resolveLinkTarget(self.value_or(0), id, &why, &failed);
        if (failed)
            lookupError = why;
        return dst && (!self || dst->projectId != *self);
    };
    for (PlannedItem &it : plan.items) {
        QJsonObject unresolved;
        const QString own = RoadmapParse::foldId(it.id);
        for (auto t = it.links.cbegin(); t != it.links.cend(); ++t) {
            QJsonArray ids;
            for (const QString &id : t.value()) {
                if (!resolves(id, own))
                    ids.append(id);
            }
            if (!ids.isEmpty())
                unresolved.insert(t.key(), ids);
        }
        if (!unresolved.isEmpty())
            it.extras.insert(QStringLiteral("unresolved_links"), unresolved);

        // § 2.6 — the same test for the converted `Dependencies:` values,
        // which syncConvertedLinks() will not store.
        QJsonArray unconverted;
        for (const QString &dep : RoadmapParse::convertedLinksIn(it.body).dependencies)
            if (!resolves(dep, own))
                unconverted.append(dep);
        if (!unconverted.isEmpty())
            it.extras.insert(QStringLiteral("unconverted_dependencies"), unconverted);
    }
    if (!lookupError.isEmpty()) {
        if (error)
            *error = QStringLiteral("link lookup: ") + lookupError;
        return false;
    }
    return true;
}
}  // namespace

namespace RoadmapMigrateLoad {

// ANTS-3782 § 2.5's membership test — what ANTS-3758 re-splits the render on.
// The same name reader ANTS-3766 § 2.2 discovers archives with, and it has to
// be: a name discovery accepts that the render cannot place is a silently
// unplaceable section, which is the loss this whole lane exists to close.
// parseArchiveName() anchors its patterns, so a deeper path fails it.
bool isPlaceableSourcePath(const QString &rel) {
    const QLatin1String dir("docs/roadmap/");
    return rel.startsWith(dir)
        && RoadmapMigrate::parseArchiveName(rel.mid(dir.size())).has_value();
}

RoadmapStore::ItemWrite itemWriteFrom(const PlannedItem &it, qint64 projectId,
                                      const QString &id, qint64 sectionId) {
    RoadmapStore::ItemWrite w;
    w.projectId = projectId;
    w.id = id;
    // An allocated id is neither parsed from source nor quarantined, and
    // `id_origin` CHECKs those three values — so `synthesised` is the only one
    // of them that is true of it. The fact § 2.6.1's re-match keys on is
    // provenance.id == "migrated", which the plan already carries, not this.
    w.idOrigin = it.idOrigin.isEmpty() ? QStringLiteral("synthesised") : it.idOrigin;
    w.status = it.status;
    w.headline = it.headline;
    w.kind = it.kind;
    w.source = it.source;
    w.layman = it.layman;
    w.body = it.body;
    w.lanes = it.lanes;
    w.evidence = it.evidence;
    w.extras = it.extras;
    w.provenance = it.provenance;
    // ANTS-8039 — a line still in the body supplies the value from there.
    if (it.priority.band > 0 && RoadmapParse::priorityIn(it.body).band == 0) {
        RoadmapStore::setPriorityOf(w, it.priority);
        w.provenance.insert(QStringLiteral("priority"), QStringLiteral("asserted"));
    }
    w.sectionId = sectionId;
    w.position = it.position;
    return w;
}

Outcome load(RoadmapStore &store, const MigrationPlan &plan, const Options &opts) {
    Outcome out;
    out.notes = plan.notes;

    // A refusal reports zero counts, because nothing was committed: `ok == false`
    // means NOTHING for this project landed, and a count surviving from a
    // partial pass would say otherwise.
    const auto refuse = [&](const char *code, const QString &message) {
        Outcome refused;
        refused.notes = plan.notes;
        refused.notes.push_back(Note{QString::fromLatin1(code), message, 0, kNoSource});
        refused.error = message;
        return refused;
    };

    // § 2.1 — validated BEFORE the transaction opens, so an ill-formed stamp
    // surfaces as a refusal rather than as a rolled-back project at the first
    // re-run update.
    if (!isIsoZStamp(opts.changedAt))
        return refuse("bad_options",
                      QStringLiteral("changedAt is not an ISO-8601 Z stamp: '%1'")
                          .arg(opts.changedAt));

    // ANTS-3766 § 2.2 / INV-10 — a plan carrying an archive_slug_collision is
    // REFUSED before anything is written. planFrom() is pure and total, so it
    // can only record the note; this is the half that can act on it. Refusing
    // matters because the store does NOT catch the collision on its own:
    // § 2.6.1 resolves every section by slug and calls addSection()
    // only for a genuinely-new slug, so UNIQUE (project_id, slug) never fires
    // and the archive section is silently MERGED into the live one — title and
    // intro overwritten, the archive's items filed into the live section.
    for (const Note &n : plan.notes)
        if (n.code == QLatin1String("archive_slug_collision"))
            return refuse("project_refused",
                          QStringLiteral("archive_slug_collision: %1").arg(n.detail));

    // ANTS-3782 § 2.4 / INV-28 — every source's stored `source_path` is
    // computed and checked BEFORE the transaction opens, beside the changedAt
    // check above and for the same reason: it needs only Options::projectRoot
    // and plan.sources, and a refusal that has opened a transaction is a
    // rollback where a plain refusal would do.
    //
    // The guard is the general membership test, not "refuse a path beginning
    // ../": an in-project source at docs/archive/0.6.md stores cleanly, matches
    // nothing the render can place, and is the same silently unplaceable
    // section by a quieter route.
    //
    // None of the refusable shapes is reachable through findRoadmaps(), which
    // enumerates only docs/roadmap/ entries matching its regex and rejects
    // symlinks. They survive because load() takes a MigrationPlan and cannot
    // tell which producer built it — the same reasoning § 2.7 already applies
    // to a store this half did not write.
    QVector<std::optional<QString>> sourcePaths;
    sourcePaths.reserve(plan.sources.size());
    for (int i = 0; i < plan.sources.size(); ++i) {
        // sources[0] is the live roadmap: it stores NULL and is exempt by
        // construction, so a project with no archives never reaches the test.
        if (i == 0) {
            sourcePaths.append(std::nullopt);
            continue;
        }
        const QString rel = relativeSourcePath(opts.projectRoot,
                                               plan.sources.at(i).path);
        if (!isPlaceableSourcePath(rel))
            return refuse("source_unplaceable", plan.sources.at(i).path);
        sourcePaths.append(rel);
    }

    // § 2.2 / INV-12 — refused, not run slowly. A 5 s deadline against a
    // migration-sized transaction fails *sometimes*, which is the worst
    // available behaviour: it passes locally and fails on a loaded machine.
    if (store.access() != RoadmapStore::Access::Bulk)
        return refuse("project_refused",
                      QStringLiteral("a migration load needs an Access::Bulk store"));
    if (!store.isOpen())
        return refuse("project_refused", QStringLiteral("store is not open"));

    // ANTS-4491 § 4.3 — a borrowed transaction is the caller's to open, commit
    // and roll back. Refused together with dryRun because a dry run IS the
    // rollback, and a borrower must not roll back a transaction it did not
    // open: the owner may have written before calling.
    if (opts.borrowTransaction && opts.dryRun)
        return refuse("bad_options",
                      QStringLiteral("borrowTransaction and dryRun are exclusive: "
                                     "a dry run rolls back, which a borrowed "
                                     "transaction's owner must do"));
    if (opts.borrowTransaction && !store.inTransaction())
        return refuse("bad_options",
                      QStringLiteral("borrowTransaction was set and no transaction "
                                     "is open"));

    QString err;
    if (!opts.borrowTransaction && !store.begin(&err))
        return refuse("project_refused", err);

    // ANTS-4079 § 2.5 — the one plan-level edit a load makes, on a copy.
    MigrationPlan linked = plan;
    if (!markUnresolvedLinks(store, linked, &err)) {
        if (!opts.borrowTransaction)
            store.rollback(nullptr);
        return refuse("project_refused", err);
    }
    Loader loader{store, linked, opts, out, sourcePaths};
    if (!loader.run()) {
        // Every failure but § 2.5's one stated exception aborts the project.
        // The rollback's own error cannot displace the first one: the first is
        // what went wrong, and the rollback is only how it was undone.
        //
        // A BORROWED transaction is not rolled back here — the owner does it,
        // and tearing it down would discard writes the owner made before this
        // call. The refusal is what tells it to.
        if (!opts.borrowTransaction) {
            QString rollbackErr;
            store.rollback(&rollbackErr);
        }
        Outcome refused = refuse("project_refused", loader.err);
        // ANTS-5287 (§ 2.7) — a mass_deletion refusal keeps what it counted,
        // so the caller can name what would have gone before accepting it.
        if (loader.massDeletion) {
            refused.itemsDeleted = out.itemsDeleted;
            refused.itemsStored  = out.itemsStored;
            for (const Note &n : std::as_const(out.notes)) {
                if (n.code == QLatin1String("deleted_item")
                    || n.code == QLatin1String("mass_deletion"))
                    refused.notes.push_back(n);
            }
        }
        return refused;
    }

    // ANTS-4483 — report the render's INV-5 Layman gate while the transaction
    // still holds the migrated state. Placed HERE, and not after this function
    // returns, because a dry run rolls back below: a check outside would read
    // the pre-migration store and answer confidently about the state the
    // migration REPLACES. See Outcome::gateFailures.
    //
    // The gate is reached by a scopeless dry render rather than re-implemented.
    // gateScope is deliberately left UNSET, which is the whole-project rule:
    // ANTS-4628 scoped the gate to the items a WRITE touches, and this is a
    // report about the project rather than a write being judged.
    //
    // Only for a roadmap the store will actually serve. The verb calls that
    // `store_backed` and tests the same way, so the envelope and this check
    // cannot disagree; for any other dialect nothing renders from the store, so
    // a gate failure would name a refusal that can never happen. A
    // pass-headings roadmap needs no exception — ANTS-4803 waives the gate for
    // a dialect with no Layman slot, so the render reports none of its own.
    if (!plan.sources.isEmpty()
        && RoadmapSource::isStoreServedDialect(plan.sources.first().format)) {
        RoadmapRender::Options gopts;
        gopts.dryRun          = true;
        gopts.liveRoadmapPath = plan.sources.first().path;
        gopts.dialect         = plan.sources.first().format;
        // A render failure leaves gateChecked false, which says nobody looked.
        // It is never converted into a project refusal: this is a report, and a
        // migration that is otherwise sound must not be lost to it.
        if (const auto rendered = RoadmapRender::render(store, out.projectId,
                                                        opts.projectRoot, gopts,
                                                        nullptr)) {
            out.gateFailures = rendered->gateFailures;
            out.gateChecked  = true;
        }
    }

    // A dry run takes the identical path and rolls back at the end, so it
    // exercises every constraint the real one does rather than a cheaper
    // approximation of them (INV-13).
    if (opts.borrowTransaction) {
        // Neither ends the transaction: the owner commits, and on its own
        // failure rolls back this load's writes with its own.
    } else if (opts.dryRun) {
        if (!store.rollback(&err))
            return refuse("project_refused", err);
    } else if (!store.commit(&err)) {
        store.rollback(nullptr);
        return refuse("project_refused", err);
    }

    out.ok = true;
    return out;
}

}  // namespace RoadmapMigrateLoad
