// ANTS-3855 — the `roadmap_migrate` seam: everything that happens to a store.
// Contract: docs/specs/ANTS-3855-roadmap-migrate-verb.md
//
// This is the ONLY production caller of the migration engine. Schema
// (ANTS-3756), read half (ANTS-3757), load half (ANTS-3765), archives
// (ANTS-3766), render (ANTS-3758), export (ANTS-3761), section provenance
// (ANTS-3782), consumer cutover (ANTS-3793) and write half (ANTS-3809) all
// shipped before it and none of them could be reached: every invoker was a test
// under tests/features/, so no project could be migrated at all. INV-1 pins
// that this file — and only this file — closes that gap.
//
// Qt6::Core + Qt6::Sql only. It names no RemoteControl and no MainWindow, which
// is what lets test_core link it: that bundle links ants_core_lib ALONE, and a
// static archive is pulled in at OBJECT granularity, so the handler sharing
// this object would drag the whole chrome stack in behind it (see
// roadmapmigrateverb.h).

#include "roadmapmigrateverb.h"
#include "configmove.h"         // ANTS-7887 — the reroot's config move
#include "mcprefusal.h"

#include "projectsettings.h"
#include "roadmapmigrate.h"
#include "roadmapmigrateload.h"
#include "roadmapparse.h"     // ANTS-4992: foldId
#include "roadmaprender.h"   // ANTS-5330: isOpen()
#include "roadmapsource.h"
#include "roadmapstore.h"

#include <QDateTime>
#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>

#include <algorithm>
#include <optional>

namespace {

// § 2.4 — notes[] is bounded on BOTH axes, because capping the element count
// alone bounds no bytes: RoadmapMigrate::Note::detail is a QString with no
// length rule of its own, and one note is emitted per offending source line.
// The detail bound is in characters, which is the unit the rest of this
// project's note handling uses (rcdetail::kRcMaxNoteChars).
// ANTS-4559 — the row bound is a DEFAULT and `max_notes` moves it. Measured on
// Vestige: 442 groups against the old fixed 200, of which four collapsed rows
// carried 2543 notes and the rest were `quarantined_id` at count 1, because the
// detail is the id token and no two ever merge. So 242 ids were dropped and
// named nowhere — the noise collapses, the signal is what overflows. The
// DEFAULT is Request::maxNotes, in the header, so the schema's declared default
// and the seam's have one home; these two are the clamp run() applies to it.
constexpr int kMinNoteEntries     = 1;
constexpr int kMaxNoteEntries     = 2000;
constexpr int kMaxNoteDetailChars = 2048;
// ANTS-4649 — enough to locate a repeated note without restating it. Three
// lines answer "where does this happen?"; the fourth answers nothing new.
constexpr int kMaxNoteSampleLines = 3;

QJsonObject noteToJson(const RoadmapMigrate::Note &n) {
    QJsonObject o;
    o[QStringLiteral("code")] = n.code;
    QString detail = n.detail;
    if (detail.size() > kMaxNoteDetailChars)
        detail = detail.left(kMaxNoteDetailChars - 1) + QStringLiteral("…");
    o[QStringLiteral("detail")] = detail;
    o[QStringLiteral("line")]   = n.line;
    // Verbatim, including the -1 sentinel (ANTS-3766 § 2.4): a note about a
    // file that is NOT a source indexes nothing, and defaulting it to 0 would
    // have it claim to be about the live roadmap.
    o[QStringLiteral("source_index")] = n.sourceIndex;
    // ANTS-4656 — present only when set (field_conflict), so every other
    // note keeps its shape.
    if (!n.id.isEmpty())
        o[QStringLiteral("id")] = n.id;
    return o;
}

// Carried by the success envelope and by `migrate_failed`, under one set of
// bounds. `notes_count` stays the TRUE total so a collapsed or truncated array
// cannot read as a complete one.
//
// ANTS-4649 — repetition is collapsed BEFORE the cap. A 357-item migration
// returned 357 `{code:"field_defaulted", detail:"source", line:N}` objects —
// roughly 6 KB — beside `defaulted_fields:{source:357}` and
// `notes_count:357`, which already state the same fact twice; and because both
// the dry run and the real call emit it, a careful caller who previews first
// paid it twice. The per-line detail was not actionable: the column defaults
// because the legacy bullets carry no `Source:` trailer at all, which is
// uniform across the file rather than a per-line problem.
//
// Rows are keyed by (code, detail, source_index) and keep first-appearance
// order. A row of one keeps its `line` and `id`; a merged row carries `count`, up to kMaxNoteSampleLines non-zero
// `sample_lines` and non-empty `sample_ids` (ANTS-4656), and NO `line` or `id`,
// because it has no single line or item and must not claim one. Every row carries `count`, so when nothing was DROPPED the counts
// sum to `notes_count` and the collapse is checkably lossless in aggregate.
//
// ANTS-4559 — `maxNotes` is the caller's row bound, already clamped by run(),
// and `notes_summary` is what makes a truncated array actionable rather than
// merely honest. It is tallied from `notes` BEFORE grouping and before the cap,
// so it reports the true population of a code whose rows were dropped —
// `notes_count` is one scalar over every code and cannot say which.
void setNotes(QJsonObject &env, const QVector<RoadmapMigrate::Note> &notes,
              int maxNotes) {
    QHash<QString, int> summary;
    for (const RoadmapMigrate::Note &n : notes) ++summary[n.code];

    struct Group {
        RoadmapMigrate::Note first;
        int         count = 0;
        QJsonArray  sampleLines;   // first non-zero lines: 0 names nothing
        QJsonArray  sampleIds;     // ANTS-4656 — first non-empty ids
    };
    const auto sample = [](Group &g, const RoadmapMigrate::Note &n) {
        if (n.line != 0 && g.sampleLines.size() < kMaxNoteSampleLines)
            g.sampleLines.append(n.line);
        if (!n.id.isEmpty() && g.sampleIds.size() < kMaxNoteSampleLines)
            g.sampleIds.append(n.id);
    };
    QVector<Group>      groups;
    QHash<QString, int> indexOf;          // key → position in `groups`

    for (const RoadmapMigrate::Note &n : notes) {
        const QString key = n.code + QLatin1Char('\x1f') + n.detail
                          + QLatin1Char('\x1f') + QString::number(n.sourceIndex);
        auto at = indexOf.constFind(key);
        if (at == indexOf.constEnd()) {
            indexOf.insert(key, groups.size());
            Group g;
            g.first = n;
            g.count = 1;
            sample(g, n);
            groups.append(g);
            continue;
        }
        Group &g = groups[at.value()];
        ++g.count;
        sample(g, n);
    }

    bool collapsed = false;
    QJsonArray arr;
    const int shown = std::min<int>(groups.size(), maxNotes);
    for (int i = 0; i < shown; ++i) {
        const Group &g = groups.at(i);
        QJsonObject o  = noteToJson(g.first);
        o[QStringLiteral("count")] = g.count;
        if (g.count > 1) {
            collapsed = true;
            o.remove(QStringLiteral("line"));
            o.remove(QStringLiteral("id"));
            if (!g.sampleLines.isEmpty())
                o[QStringLiteral("sample_lines")] = g.sampleLines;
            if (!g.sampleIds.isEmpty())
                o[QStringLiteral("sample_ids")] = g.sampleIds;
        }
        arr.append(o);
    }
    env[QStringLiteral("notes")]       = arr;
    env[QStringLiteral("notes_count")] = notes.size();
    // Two different facts, deliberately two fields: `notes_truncated` means
    // rows were DROPPED and are unrecoverable; `notes_collapsed` means rows
    // were MERGED and every note is still accounted for by a count.
    env[QStringLiteral("notes_truncated")] = groups.size() > maxNotes;
    env[QStringLiteral("notes_collapsed")] = collapsed;

    QJsonObject summaryObj;
    for (auto it = summary.constBegin(); it != summary.constEnd(); ++it)
        summaryObj[it.key()] = it.value();
    env[QStringLiteral("notes_summary")] = summaryObj;
    // The EFFECTIVE bound, after run()'s clamp — a caller asking for more than
    // kMaxNoteEntries has no other way to learn its argument was reduced.
    env[QStringLiteral("max_notes")] = maxNotes;
}

// ANTS-5394 — a pass-headings block with a Status line and no `Pass N.M`
// id is not an item, and a count inside notes_summary is where no caller
// looks. Lifted to the top level with the Status line under it, so an
// OPEN item the migration left as prose is visible at a glance. Emitted
// only when there is one, like the other advisory arms.
void setUnparsedHeadings(QJsonObject &env, const QVector<RoadmapMigrate::Note> &notes) {
    constexpr int kMaxUnparsedHeadings = 50;
    QJsonArray unparsed;
    int unparsedTotal = 0;
    for (const RoadmapMigrate::Note &h : notes) {
        if (h.code != QLatin1String("unparsed_heading")) continue;
        ++unparsedTotal;
        if (unparsed.size() >= kMaxUnparsedHeadings) continue;
        QString status;
        int bestLine = 0;
        for (const RoadmapMigrate::Note &s : notes)
            if (s.code == QLatin1String("orphan_status_line")
                && s.sourceIndex == h.sourceIndex && s.line > h.line
                && (bestLine == 0 || s.line < bestLine)) {
                bestLine = s.line;
                status   = s.detail;
            }
        QJsonObject o;
        o[QStringLiteral("heading")]     = h.detail;
        o[QStringLiteral("line")]        = h.line;
        o[QStringLiteral("status_line")] = status;
        unparsed.append(o);
    }
    // The count rides every reply, 0 included, so "none found" is not read as
    // "this build has no such check" (RetroDB, 2026-09-26). The rows appear
    // only when there are some.
    env[QStringLiteral("unparsed_headings_count")] = unparsedTotal;
    if (unparsedTotal > 0)
        env[QStringLiteral("unparsed_headings")] = unparsed;
}

// ANTS-4479 — WHICH items `items_updated` counted, and which columns moved.
// Under dry_run this turns a count into a reviewable plan, which is the whole
// value of a preview: `items_updated: 3` alone could not distinguish a
// reconciliation of real drift from a lossy re-parse flattening good rows.
//
// The cap is applied in the load, where the entries are collected, so this only
// reports it. `items_updated` stays the TRUE total — no count of its own is
// needed, and a truncated array therefore cannot read as a complete one.
void setUpdatedItems(QJsonObject &env, const RoadmapMigrateLoad::Outcome &out) {
    QJsonArray arr;
    for (const RoadmapMigrateLoad::Outcome::UpdatedItem &u : out.updatedItems) {
        QJsonObject o;
        o[QStringLiteral("id")]     = u.id;
        o[QStringLiteral("fields")] = QJsonArray::fromStringList(u.fields);
        // ANTS-4522 — the columns this write will NOT move although the plan
        // differed on them, each of which also has a `field_conflict` note. An
        // entry whose `fields` is empty and whose `fields_suppressed` is not is
        // an item the migration leaves entirely alone.
        o[QStringLiteral("fields_suppressed")] =
            QJsonArray::fromStringList(u.fieldsSuppressed);
        // ANTS-4507 — the values behind those names, so a re-parse that only
        // moved whitespace reads as one instead of as an edit.
        QJsonArray values;
        for (const auto &v : u.values) {
            QJsonObject vo;
            vo[QStringLiteral("field")]   = v.field;
            vo[QStringLiteral("from")]    = v.from;
            vo[QStringLiteral("to")]      = v.to;
            vo[QStringLiteral("diff_at")] = v.diffAt;
            if (v.suppressed)
                vo[QStringLiteral("suppressed")] = true;
            values.append(vo);
        }
        o[QStringLiteral("values")] = values;
        arr.append(o);
    }
    env[QStringLiteral("updated_items")] = arr;
    // ANTS-4522 — counted where the cap bites rather than inferred from
    // `itemsUpdated`, which no longer bounds this array: a suppression-only
    // item is reported here and is not an update.
    env[QStringLiteral("updated_items_truncated")] = out.updatedItemsDropped > 0;
}

// ANTS-4992 — echo the scope, and name each asked-for id the report does not
// carry, so "it does not move" is an answer rather than an absence.
void setOnlyIds(QJsonObject &env, const QStringList &onlyIds,
                const RoadmapMigrateLoad::Outcome &out) {
    if (onlyIds.isEmpty())
        return;
    QSet<QString> reported;
    for (const auto &u : out.updatedItems)
        reported.insert(RoadmapParse::foldId(u.id));
    QJsonArray notUpdated;
    for (const QString &id : onlyIds)
        if (!reported.contains(RoadmapParse::foldId(id.trimmed())))
            notUpdated.append(id);
    env[QStringLiteral("only_ids")]             = QJsonArray::fromStringList(onlyIds);
    env[QStringLiteral("only_ids_not_updated")] = notUpdated;
}

// ANTS-4065 § 2.3 — the run-level tally, beside `notes_count`. A per-FIELD
// count, and it must be complete: `notes[]` is row-capped, so a
// reader counting `field_defaulted` entries in the array would under-report
// exactly the run that needed reporting most.
//
// Counted off the PLAN's provenance rather than off the notes, because that is
// where the decision was made — one `defaulted` value per field per item, with
// no dependence on a note code being emitted or surviving the cap.
QJsonObject defaultedFieldTally(const RoadmapMigrate::MigrationPlan &plan) {
    QHash<QString, int> counts;
    for (const RoadmapMigrate::PlannedItem &it : plan.items) {
        for (auto f = it.provenance.constBegin(); f != it.provenance.constEnd(); ++f)
            if (f.value().toString() == QLatin1String("defaulted"))
                ++counts[f.key()];
    }
    QJsonObject out;
    for (auto i = counts.constBegin(); i != counts.constEnd(); ++i)
        out[i.key()] = i.value();
    return out;
}

// § 2.1 — the DDL's own CHECK, transcribed rather than paraphrased, because a
// second spelling of a charset is a second charset:
//
//   export_slug TEXT NOT NULL UNIQUE
//     CHECK (export_slug GLOB '[a-z0-9]*'
//        AND export_slug NOT GLOB '*[^a-z0-9-]*')
bool isLowerAlnum(QChar c) {
    return (c >= QLatin1Char('a') && c <= QLatin1Char('z'))
        || (c >= QLatin1Char('0') && c <= QLatin1Char('9'));
}

bool isValidExportSlug(const QString &slug) {
    if (slug.isEmpty())
        return false;
    if (!isLowerAlnum(slug.at(0)))
        return false;
    for (const QChar c : slug) {
        if (!isLowerAlnum(c) && c != QLatin1Char('-'))
            return false;
    }
    return true;
}

// § 2.5's mapping rule: a findRoadmaps() code maps onto a canonical code when
// one already means the same thing, and is added to the taxonomy when none
// does. `not_found` and `archive_format_mismatch` are the first case; minting
// synonyms would split one meaning across two codes.
QString discoveryRefusalCode(const QString &findRoadmapsCode) {
    if (findRoadmapsCode == QLatin1String("not_found"))
        return QStringLiteral("no_roadmap");
    if (findRoadmapsCode == QLatin1String("archive_format_mismatch"))
        return QStringLiteral("format_mismatch");
    return findRoadmapsCode;   // case_ambiguous, not_utf8, too_large — no canonical twin
}

// ANTS-7415 — run() steps 3-4a, which loadInOpenTransaction() runs too.
struct PlannedRoot {
    RoadmapMigrate::MigrationPlan plan;
    RoadmapParse::IdFormat idFormat;
};

// nullopt when discovery fails, with the canonical refusal code in *code and
// findRoadmaps()' own in *discErr.
std::optional<PlannedRoot> discoverAndPlan(const QString &projectRoot,
                                           const QString &name, const QString &slug,
                                           QString *code, QString *discErr) {
    // 3 — discovery. Reads only under the resolved root and <root>/docs/roadmap/
    // (ANTS-3757 § 2.2); this verb passes the root and reads nothing itself.
    const auto disc = RoadmapMigrate::findRoadmaps(projectRoot, discErr);
    if (!disc) {
        *code = discoveryRefusalCode(*discErr);
        return std::nullopt;
    }

    // 3a — ANTS-3771. The project's DECLARED id format, loaded ONCE here and
    // handed to both halves: the read half classifies parsed-vs-quarantined
    // against it (§ 2.4) and the load half allocates under its `prefix`
    // (§ 2.3). This is the impure side, which is where a filesystem read
    // belongs — planFrom() is pure (ANTS-3757 INV-9) and the loader's library
    // cannot see ProjectSettings at all.
    const RoadmapParse::IdFormat idFormat = ProjectSettings::idFormatFor(projectRoot);

    // 4 — the plan. Pure: no filesystem, no clock, no id counter. Cannot fail.
    PlannedRoot out{RoadmapMigrate::planFrom(*disc, name, slug, idFormat), idFormat};

    // 4a — ANTS-4065 § 2.5. Separate from planFrom() because resolving a cited
    // path reads the filesystem and planFrom() is pure (ANTS-3757 INV-9). Never
    // a refusal: a roadmap legitimately cites files that have since moved,
    // shipped or been archived, so this annotates and moves on.
    RoadmapMigrate::validatePaths(out.plan, projectRoot);
    return out;
}

// ANTS-7415 — the refusal both writer-hold checks give when another call holds
// the root whose rows this call would change.
QJsonObject rootBusyRefusal(const QString &root) {
    return mcp::roadmapBusy(
        QStringLiteral("roadmap_migrate: \"%1\" is being written by another "
                       "call; retry shortly").arg(root));
}

// run(), deregister() and reroot() each open the verb's OWN Access::Bulk
// connection for the duration of one call (§ 2.2) — never RemoteControl's
// process-owned Interactive one. `store` is the caller's local, so
// ~RoadmapStore() checkpoints the WAL and removes the connection name before
// the caller returns. An empty reply means it opened.
QJsonObject openBulkStore(std::optional<RoadmapStore> &store, const QString &storePath) {
    store.emplace(storePath, RoadmapStore::kDefaultHistoryCapBytes,
                  RoadmapStore::Access::Bulk);
    QString err;
    if (store->open(&err))
        return {};
    return mcp::refusal(QStringLiteral("store_failed"),
                 QStringLiteral("roadmap_migrate: could not open the roadmap "
                                "store at \"%1\": %2").arg(storePath, err));
}

// Step 9's parts of run()'s reply, each setting its own keys on `env`.

// The roadmap files read, one entry each.
void setSources(QJsonObject &env, const RoadmapMigrate::MigrationPlan &plan,
                const QString &projectRoot) {
    // `markdown` is deliberately dropped — it is the multi-megabyte input the
    // caller already has — and the path is relative to the root the caller
    // supplied, because echoing that root back on every entry is noise.
    QJsonArray sources;
    const QDir rootDir(projectRoot);
    for (const RoadmapMigrate::Source &s : plan.sources) {
        QJsonObject o;
        o[QStringLiteral("path")]   = rootDir.relativeFilePath(s.path);
        o[QStringLiteral("format")] = s.format;
        // ANTS-4492 — a file carrying two dialects said so nowhere: `format` is
        // one label, reached by precedence rather than majority, and the
        // minority run is the part carrying the only real ids because it is the
        // part roadmap_log itself wrote. A file the store's own writer is
        // steadily converting is exactly the case worth naming.
        //
        // Emitted ONLY when the source actually carries both, so every uniform
        // roadmap's envelope stays byte-identical. A key present on every
        // project is one nobody reads.
        //
        // A top-level key on the source rather than a note: ANTS-4559 wants
        // notes[] cut back and possibly made opt-in, and a signal a caller can
        // switch off is not one this can rely on. `defaulted_fields` sits
        // beside notes[] for the same reason.
        const int nonGfm = s.bulletsTotal - s.gfmBullets;
        if (s.gfmBullets > 0 && nonGfm > 0) {
            o[QStringLiteral("mixed")]           = true;
            o[QStringLiteral("gfm_bullets")]     = s.gfmBullets;
            o[QStringLiteral("non_gfm_bullets")] = nonGfm;
        }
        sources.append(o);
    }
    env[QStringLiteral("sources")] = sources;
}

// Whether the store serves this plan's live roadmap: its dialect, read off
// sources[0]. One predicate for the success envelope and the re-run refusals
// (ANTS-6649), so the two cannot answer differently for one project.
bool isStoreBackedPlan(const RoadmapMigrate::MigrationPlan &plan) {
    return !plan.sources.isEmpty()
        && RoadmapSource::isStoreServedDialect(plan.sources.first().format);
}

// Whether the store serves this project after the call, and what still
// writes the roadmap file.
void setStoreBacking(QJsonObject &env, const RoadmapMigrate::MigrationPlan &plan,
                     bool dryRun, bool raiseIdMark) {
    // ANTS-4490 — will roadmap_query and roadmap_log serve this project from
    // the store after this call? RoadmapSource::migratedProject() returns
    // nullopt for every dialect the store does not serve ("legitimately
    // markdown-served"), so a github-task-list project migrates ok:true with
    // faithful counts and is still answered from markdown. Vestige could detect
    // that only by noticing which fields a LATER roadmap_query response did not
    // carry. ANTS-5335 — asked through the same predicate, which this used to
    // restate as ants-v1 only.
    //
    // Index 0 is the live roadmap and is what project.source_format records
    // (ANTS-3815 INV-2). Unchanged by dry_run on purpose: this answers a
    // question about the source DIALECT, which a rollback cannot change.
    const bool storeBacked = isStoreBackedPlan(plan);
    env[QStringLiteral("store_backed")] = storeBacked;

    // ANTS-4802 — the bare flag was not enough. A reader sees ok:true, a
    // project_id and a faithful item count, and concludes the store is now the
    // source of truth; `store_backed:false` sits among a dozen other fields
    // with nothing saying what it costs. RetroDB migrated twice on that
    // reading, leaving two snapshots no read path consults, and diagnosed it
    // only by going to sqlite3 directly.
    //
    // Say the consequence, not the fact. The rows ARE written and they are
    // faithful; what does not follow is that anything reads them.
    if (!storeBacked) {
        env[QStringLiteral("store_backed_hint")] = QStringLiteral(
            "Rows were written and are faithful, but NOTHING READS THEM: only "
            "the %1 dialects are served from the store, "
            "and this roadmap is "
            "%2. roadmap_query keeps answering from markdown, roadmap_log keeps "
            "editing the file, and roadmap_log op:\"render\" has nothing to "
            "publish. Re-running this verb will not change that — it writes the "
            "same inert snapshot again. Those rows are summed by "
            "roadmap_query mode:\"report\" scope:\"all\", so if the store was "
            "not wanted here, remove them with roadmap_migrate "
            "op:\"deregister\".")
                .arg(RoadmapSource::storeServedDialects().join(QStringLiteral(" and ")),
                     plan.sources.isEmpty()
                         ? QStringLiteral("in no recognised dialect")
                         : QStringLiteral("'%1'").arg(plan.sources.first().format));
    }

    // ANTS-4482 — always false, and a field rather than a sentence because a
    // caller cannot branch on prose. This verb reads the roadmap and never
    // writes it: the file is byte-identical afterwards and `git status` is
    // clean, which three sessions verified with checksums and read as a
    // migration that had not run. The first re-render is the next roadmap_log
    // write.
    env[QStringLiteral("markdown_rewritten")] = false;
    // ANTS-5638 — what the rebuild did with the header mark. § 3.5.1: a file
    // with no mark gets no word on it; a broken one is ignored whole, and
    // said so.
    if (raiseIdMark && plan.idMark)
        env[QStringLiteral("id_mark")] = plan.idMark->valid
            ? QStringLiteral("applied") : QStringLiteral("ignored_unparseable");
    // ANTS-5354 — and say what does write it. Until the first render the file
    // lacks the "generated from the store" header, so it looks hand-editable,
    // and a hand edit made in that window is discarded by the next write.
    // ANTS-5584 — only where that is true. A file already rendered from the
    // store carries the header, and telling its session to render sent it
    // looking for a problem that was not there.
    const auto liveFileHasNotice = [&plan]() {
        QFile live(plan.sources.first().path);
        return live.open(QIODevice::ReadOnly)
            && RoadmapRender::hasGeneratedNotice(QString::fromUtf8(live.read(4096)));
    };
    if (storeBacked && !dryRun && !liveFileHasNotice())
        env[QStringLiteral("next_call_hint")] = QStringLiteral(
            "roadmap_log op:\"render\" publishes the canonical file now; until "
            "then the roadmap file carries no generated-file header and looks "
            "hand-editable, and the next roadmap_log write discards any hand "
            "edit made to it.");
}

// The load's counts, renamed and never recomputed, with the hints that say
// what they mean.
void setCounts(QJsonObject &env, const RoadmapMigrateLoad::Outcome &out,
               const QJsonArray &deletedIds, bool deletedIdsTruncated) {
    env[QStringLiteral("items_inserted")]   = out.itemsInserted;
    env[QStringLiteral("items_updated")]    = out.itemsUpdated;
    // ANTS-4065 § 2.6 — both figures, because INV-6 reads the governed one and
    // the row-level one moves for reasons the contract excludes.
    env[QStringLiteral("items_updated_governed")] = out.itemsUpdatedGoverned;
    env[QStringLiteral("items_unchanged")]  = out.itemsUnchanged;
    env[QStringLiteral("items_orphaned")]   = out.itemsOrphaned;
    env[QStringLiteral("items_deleted")]    = out.itemsDeleted;    // ANTS-5287
    env[QStringLiteral("deleted_ids")]      = deletedIds;
    env[QStringLiteral("deleted_ids_truncated")] = deletedIdsTruncated;
    env[QStringLiteral("ids_allocated")]    = out.idsAllocated;
    // ANTS-5374 — ids are permanent, and once this prefix is in the store later
    // appends treat it as chosen, so the migration is the one place to say it
    // was only a guess. Same advice as roadmap_log's (ANTS-5353).
    if (!out.idPrefixGuessed.isEmpty()) {
        QJsonObject warn;
        warn[QStringLiteral("code")]   = QStringLiteral("id_prefix_guessed");
        warn[QStringLiteral("prefix")] = out.idPrefixGuessed;
        warn[QStringLiteral("message")] = QStringLiteral(
            "This roadmap declares no id prefix and its items carry no ids, so "
            "the ids allocated here take \"%1\" from the folder name. Ids are "
            "permanent. To give later ids a different prefix, run "
            "project_settings op:\"set\" id_format:{prefix:\"…\"}; a declared "
            "prefix wins over this one.").arg(out.idPrefixGuessed);
        QJsonArray warns = env.value(QStringLiteral("warnings")).toArray();
        warns.append(warn);
        env[QStringLiteral("warnings")] = warns;
    }
    env[QStringLiteral("sections_written")] = out.sectionsWritten;
    // ANTS-4490 — sections_written's partner. "0 written, 236 unchanged" says
    // what happened; `0` alone reads as a broken counter, which is how Vestige
    // reported it.
    env[QStringLiteral("sections_unchanged")] = out.sectionsUnchanged;
    // ANTS-5355 — the title/preamble is not a heading: counted here, not above,
    // so the two figures match roadmap_query mode:"section_index".
    env[QStringLiteral("preamble_written")] = out.preambleWritten;
    env[QStringLiteral("elements_written")] = out.elementsWritten;
    // ANTS-7315 — elements_written's partner, for sections_unchanged's reason.
    env[QStringLiteral("elements_unchanged")] = out.elementsUnchanged;
    // ANTS-4694 — what those numbers MEAN, on the one shape where they mislead.
    //
    // A large milestone roadmap is mostly prose: a phase map, exit criteria,
    // research logs, and bullets in an older dialect. Only the ants-v1 bullets
    // become ITEMS; everything else is carried as `narration` / `table`
    // elements. So the envelope can honestly say "3 items" about a 34-section
    // document, and a caller reads that as three-of-N captured and declines to
    // adopt the store. That is what happened, and stopping was the right call
    // on the information available -- which is the defect.
    //
    // The document is NOT partly captured. INV-11 is a PARTITION and is tested
    // as one: every non-blank source line falls inside exactly one item,
    // element, section or legend span, and a stray line is narration precisely
    // because the store has no other bucket and dropping it is forbidden.
    //
    // Rides the arm where the misreading is possible -- more non-item elements
    // than items -- because a hint on every migration is one nobody reads.
    {
        const int itemRows = out.itemsInserted + out.itemsUpdated
                           + out.itemsUnchanged;
        // ANTS-7915 — non-item rows only; elements_written also counts items.
        const int elements = out.nonItemElements;
        if (elements > itemRows) {
            env[QStringLiteral("coverage_hint")] = QStringLiteral(
                "%1 item(s) and %2 non-item element(s). The item count is NOT "
                "a coverage figure: only bullets in this project's own item "
                "dialect become items, and every other non-blank line -- "
                "prose, older-dialect bullets, tables, legends -- is carried "
                "as a `narration` or `table` element under the section it sat "
                "in. The line partition is total and is tested as one, so "
                "nothing in the source is dropped by the migration.")
                    .arg(itemRows).arg(elements);
        }
    }
}

void setRenderGate(QJsonObject &env, const RoadmapMigrateLoad::Outcome &out,
                   int maxNotes) {
    // ANTS-4483 — which items the render's INV-5 Layman gate will refuse once
    // this migration has landed. The condition is a property of the roadmap as
    // a whole and is fully knowable now; without this it first fires at the
    // next write, landing on whoever files the next item, who did not run the
    // migration and has no reason to connect the two.
    //
    // ANTS-4628 narrowed the blast radius by scoping the gate to the items a
    // write touches, so this is a per-item trap rather than a project-wide
    // wall. The hint says so, because a warning that overstates what is broken
    // gets waved through like any other.
    //
    // `render_gate_checked` false means the check DID NOT RUN — a dialect the
    // store does not serve, or a render that could not complete — and is not
    // the same answer as an empty failure list.
    env[QStringLiteral("render_gate_checked")] = out.gateChecked;
    if (!out.gateFailures.isEmpty()) {
        QJsonArray gate;
        for (const QString &id : out.gateFailures) {
            if (gate.size() >= maxNotes)
                break;
            gate.append(id);
        }
        env[QStringLiteral("render_gate_failures")] = gate;
        // The true total beside a capped list, so a capped one can never read
        // as the complete one — the rule `items_updated` already follows.
        env[QStringLiteral("render_gate_failures_total")] = out.gateFailures.size();
        env[QStringLiteral("render_gate_hint")] = QStringLiteral(
            "%1 open item(s) carry no `Layman:` line. Nothing is blocked right "
            "now and the roadmap still renders: the gate is scoped to the items "
            "a write TOUCHES, so a later roadmap_log write is refused "
            "render_gate_unmet only when it edits one of these. Cure one with "
            "roadmap_log op:\"amend_field\" field:\"layman\", which writes the "
            "column directly; a `Layman:` line declared first on its own line "
            "in an op:\"annotate\" or op:\"flip\" note sets it in a call that "
            "was happening anyway.")
                .arg(out.gateFailures.size());
    }
}

}  // namespace

QString RoadmapMigrateVerb::defaultExportSlug(const QString &leafDirName) {
    QString out;
    out.reserve(leafDirName.size());
    bool pendingDash = false;
    for (const QChar c : leafDirName) {
        const QChar lower = c.toLower();
        if (isLowerAlnum(lower)) {
            if (pendingDash && !out.isEmpty())
                out.append(QLatin1Char('-'));
            pendingDash = false;
            out.append(lower);
        } else {
            pendingDash = true;
        }
    }
    return out;
}

// ANTS-4740 — see the header for why this lives on the link-testable seam.
QString RoadmapMigrateVerb::initSkeleton(const QString &projectName) {
    // The marker is assembled rather than written whole so this source file can
    // be read back through tooling that neutralises comment markers without the
    // literal being corrupted on the way to a fixture.
    return QStringLiteral("<!") + QStringLiteral("-- ants-roadmap-format: 1 --")
         + QStringLiteral(">\n# %1 \u2014 Roadmap\n"
             "\n"
             // ANTS-4962 \u2014 NAMED, never linked. A project reaching for
             // op:"init" is by definition one with no roadmap, and generally
             // has no docs/standards/ either, so a relative link is dead on
             // arrival in the file this call tells the project is now its
             // source of truth. check-doc-facts then reports a defect the
             // project did not introduce and cannot fix without editing a
             // generated file \u2014 which also teaches that the file is
             // hand-editable, the one thing the store model exists to stop.
             // The marker on line 1 is what a parser reads; this line is for
             // the person, and the name serves them without the dead link.
             "> **Format:** v1 \u2014 see roadmap-format.md.\n"
             "> Every actionable bullet carries a stable ID; ID is identity,\n"
             "> position is priority.\n"
             "\n"
             "**Legend** \u2014 \U0001F4CB planned \u00B7 \U0001F6A7 in progress "
             "\u00B7 \u2705 shipped \u00B7 \U0001F4AD considered "
             "\u00B7 \U0001F6AB dropped\n"
             "\n"
             "## Backlog\n").arg(projectName);
}

QString RoadmapMigrateVerb::initNextStep() {
    return QStringLiteral(
        "add a release block with roadmap_log op:\"create_section\" level:2 "
        "title:\"0.1.0 — <theme>\" (roadmap-format.md § 3.1; items in "
        "Backlog are never selected for work), then append to the slug it "
        "returns with op:\"append\". Pass `id_prefix` on that first append to "
        "pin the id prefix, or it is derived from the directory name.");
}

// ANTS-4600 — § 2.5 step 0b. registerProject()'s INV-8 refuses a root that does
// not CANONICALISE, which is the deleted-path case and arrives too late: a
// session scratchpad exists while it is being migrated and is removed after.
// Registration is what makes it permanent, so the guard is at registration.
//
// The rule is deliberately the narrowest one that covers the measured case:
// under the system temp dir. Anything cleverer — matching "scratchpad" or a
// session-id shape in the path — is guessing at a naming convention no
// component owns.
bool RoadmapMigrateVerb::isTransientRoot(const QString &canonicalRoot) {
    // The temp root is canonicalised too. `canonicalRoot` is canonical by
    // precondition, and on a system whose temp dir is itself a symlink the two
    // forms would never compare equal.
    if (canonicalRoot.isEmpty())
        return false;   // the cwd refusal owns empty.
    // /tmp as well: TMPDIR can point elsewhere while a throwaway sits there.
    for (const QString &dir : {QDir::tempPath(), QStringLiteral("/tmp")}) {
        const QString tmp = QFileInfo(dir).canonicalFilePath();
        // The separator is load-bearing: a bare startsWith() would also match a
        // sibling merely NAMED like the temp dir (/tmpfoo against /tmp) and
        // refuse a legitimate root.
        if (!tmp.isEmpty()
            && (canonicalRoot == tmp || canonicalRoot.startsWith(tmp + QLatin1Char('/'))))
            return true;
    }
    return false;
}

QJsonObject RoadmapMigrateVerb::run(const QString &storePath, const Request &req) {
    // ANTS-4559 — the clamp lives HERE, not in the handler, so a test driving
    // this seam directly is bounded identically to a live call. An out-of-range
    // value is reduced rather than refused: the envelope echoes the effective
    // bound, which is the answer a caller can act on.
    const int maxNotes =
        std::clamp(req.maxNotes, kMinNoteEntries, kMaxNoteEntries);

    // 1 — project_name. `project.name` is TEXT NOT NULL, and an all-whitespace
    // name would satisfy the column and identify nothing.
    const QString name = req.projectName.trimmed();
    if (name.isEmpty()) {
        return mcp::refusal(QStringLiteral("bad_args"),
                     QStringLiteral("roadmap_migrate: project_name must not be "
                                    "empty after trimming"));
    }

    // 2 — export_slug, verbatim. Steps 1-2 precede the store open deliberately:
    // an invalid slug that reached registerProject() would fail the DDL CHECK
    // *inside* the transaction and roll back a whole migration, reporting a
    // store error for what is an argument error. NOTHING is opened yet, which
    // is what INV-6 asserts by checking no file appeared.
    const QString slug = req.exportSlug;
    if (!isValidExportSlug(slug)) {
        return mcp::refusal(QStringLiteral("bad_args"),
                     QStringLiteral("roadmap_migrate: export_slug \"%1\" must be "
                                    "non-empty, start with [a-z0-9] and contain "
                                    "only [a-z0-9-]").arg(slug));
    }

    // 3-4a — discovery, the declared id format, the plan and the cited-path
    // check, in discoverAndPlan().
    QString discCode, discErr;
    auto planned = discoverAndPlan(req.projectRoot, name, slug, &discCode, &discErr);
    if (!planned) {
        return mcp::refusal(discCode, QStringLiteral("roadmap_migrate: no usable roadmap "
                                              "under \"%1\" (%2)")
                                   .arg(req.projectRoot, discErr));
    }
    auto &plan = planned->plan;
    const RoadmapParse::IdFormat &idFormat = planned->idFormat;

    // 5 — the verb's OWN connection (openBulkStore()). load() refuses the
    // process-owned Interactive one outright (ANTS-3765 INV-12), and this
    // function's signature makes it unreachable. Two live connections in one
    // process are safe by construction: RoadmapStore allocates a per-instance
    // connection name from an atomic counter, and the store runs in WAL.
    //
    // A local, so ~RoadmapStore() runs PRAGMA optimize, close() and
    // removeDatabase() before this function returns — the connection names do
    // not accumulate across calls and the WAL sidecars are checkpointed away,
    // which INV-9 depends on.
    std::optional<RoadmapStore> opened;
    if (QJsonObject refusal = openBulkStore(opened, storePath); !refusal.isEmpty())
        return refusal;
    RoadmapStore &store = *opened;  // NOLINT(bugprone-unchecked-optional-access): openBulkStore always emplaces

    // 6 — collision and re-run-identity guards, ahead of the transaction.
    //
    // Both lookups check their ERROR out-param and not just their optional:
    // readProjectBySlug() / readProjectByRoot() return nullopt for BOTH "no such
    // row" and "the query failed", and conflating them would read an SQL failure
    // as "not registered" — the guard below would be skipped and the failure
    // would resurface at step 8 as a UNIQUE violation wearing `migrate_failed`.
    // Same split RoadmapSource::migratedProject() already makes.
    //
    // ANTS-5366 § 2.4 / § 2.5 — both read DEREGISTERED rows too. A departed
    // project's slug is its mailbox address, so it stays taken; and its root
    // is revived in place by registerProject(), under the same identity rules
    // as a live one. Each refusal says `deregistered:true` when its row is.
    QString sqlErr;
    const auto other = store.readProjectBySlug(
        slug, &sqlErr, RoadmapStore::Visibility::IncludeDeregistered);
    if (!sqlErr.isEmpty()) {
        return mcp::refusal(QStringLiteral("store_failed"),
                     QStringLiteral("roadmap_migrate: export_slug lookup failed: %1")
                         .arg(sqlErr));
    }
    // `export_slug` is UNIQUE and the default is DERIVED, so two roots whose
    // leaf directories slugify alike (…/foo and …/Foo!) would otherwise collide
    // inside registerProject() and surface as the catch-all `migrate_failed`.
    // A matching ROOT is the re-run case (INV-7), not a collision — which is
    // why this compares the row's root rather than merely finding a row.
    if (other && other->root != req.projectRoot) {
        // ANTS-3857 — an owner whose root is gone is most likely this tree
        // before a move, and op:"reroot" is the remedy; say so.
        const bool ownerGone = other->deregisteredAt.isEmpty()
            && !other->root.isEmpty() && !QFileInfo::exists(other->root);
        QJsonObject e = mcp::refusal(QStringLiteral("slug_collision"),
                     QStringLiteral("roadmap_migrate: export_slug \"%1\" already "
                                    "belongs to \"%2\"%3 — pass a different "
                                    "export_slug%4")
                         .arg(slug, other->root,
                              other->deregisteredAt.isEmpty()
                                  ? QString()
                                  : QStringLiteral(" (deregistered; its slug "
                                                   "stays its mailbox address)"),
                              ownerGone
                                  ? QStringLiteral(", or, if this project moved from "
                                                   "there, run roadmap_migrate "
                                                   "op:\"reroot\" export_slug:\"%1\" "
                                                   "here").arg(slug)
                                  : QString()));
        if (!other->deregisteredAt.isEmpty())
            e[QStringLiteral("deregistered")] = true;
        if (ownerGone)
            e[QStringLiteral("moved_from")] = other->root;
        return e;
    }

    sqlErr.clear();
    const auto owner = store.readProjectByRoot(
        req.projectRoot, &sqlErr, RoadmapStore::Visibility::IncludeDeregistered);
    const bool ownerDeregistered = owner && !owner->deregisteredAt.isEmpty();
    if (!sqlErr.isEmpty()) {
        return mcp::refusal(QStringLiteral("store_failed"),
                     QStringLiteral("roadmap_migrate: project lookup failed: %1")
                         .arg(sqlErr));
    }
    // A re-run may not silently change a registered project's identity, and
    // identity is BOTH fields — each is defaulted from the leaf directory, so
    // an argument omitted on the second run recomputes its default and a
    // project migrated under an explicit value would be quietly re-slugged or
    // renamed. Different codes because the consequences differ: an export path
    // hangs off the slug; the name is a display change nobody asked for.
    // ANTS-4893 — carry the registration as FIELDS, not only in the prose.
    // This verb's own description names the dry run as the read-only route to
    // "is this project already migrated?", and both refusals below fire BEFORE
    // the preview is built — so on any project whose stored export_slug was not
    // derived from its leaf directory, the one question the dry run is
    // advertised for came back as a refusal with every requested field in
    // fields_unmatched. That is the population most likely to be deliberately
    // registered, a non-default slug being something a person chose. Passing
    // the slug is no answer: a caller asking whether a project is migrated does
    // not yet know it.
    //
    // The refusal itself STAYS, and the reporter's first option — return the
    // preview instead — is deliberately not taken. A dry run reaching a
    // different verdict from the real call is the one thing a preview must not
    // do; ANTS-4548 made these previews run every gate for that reason. So the
    // fix is to make the refusal answerable rather than to withdraw it.
    // store_backed asks setStoreBacking()'s predicate: "registered" alone
    // said true for a github-task-list project nothing reads (ANTS-6649).
    auto withOwner = [&owner, ownerDeregistered,
                      served = isStoreBackedPlan(plan)](QJsonObject e) {
        if (owner) {
            e[QStringLiteral("project_id")]         = owner->projectId;
            e[QStringLiteral("store_backed")]       = served && !ownerDeregistered;
            e[QStringLiteral("stored_export_slug")] = owner->exportSlug;
            e[QStringLiteral("stored_project_name")] = owner->name;
            if (ownerDeregistered)
                e[QStringLiteral("deregistered")] = true;
        }
        return e;
    };
    // ANTS-5366 § 2.4 — the same rules for a deregistered root, but the
    // message must not call it migrated: it has a mailbox and no roadmap.
    // `migratedPreposition` is "under" before a slug, "as" before a name.
    const auto ownerState = [ownerDeregistered](QLatin1String migratedPreposition) {
        if (ownerDeregistered)
            return QStringLiteral("is deregistered and keeps");
        return QString(QStringLiteral("is already migrated ") + migratedPreposition);
    };
    const QString rerun = ownerDeregistered ? QStringLiteral("revive it")
                                            : QStringLiteral("re-run");
    if (owner && owner->exportSlug != slug) {
        return withOwner(mcp::refusal(QStringLiteral("slug_collision"),
                     QStringLiteral("roadmap_migrate: \"%1\" %4 "
                                    "export_slug \"%2\"; re-running with "
                                    "\"%3\" would re-slug it — pass "
                                    "export_slug:\"%2\" to %5, or read "
                                    "project_id / stored_export_slug here if "
                                    "you were asking whether it is migrated; "
                                    "op:\"rename\" changes the slug")
                         .arg(req.projectRoot, owner->exportSlug, slug,
                              ownerState(QLatin1String("under")), rerun)));
    }
    // ANTS-7888 § 2.2 — another project's earlier name is still its name: mail
    // sent to it reaches that project.
    sqlErr.clear();
    const auto aliased = store.resolveSlugOrAlias(slug, &sqlErr);
    if (!sqlErr.isEmpty())
        return mcp::refusal(QStringLiteral("store_failed"),
                     QStringLiteral("roadmap_migrate: export_slug lookup failed: %1")
                         .arg(sqlErr));
    if (aliased && aliased->viaAlias && (!owner || owner->projectId != aliased->projectId)) {
        QJsonObject e = mcp::refusal(QStringLiteral("slug_collision"),
                     QStringLiteral("roadmap_migrate: export_slug \"%1\" is an earlier "
                                    "name of \"%2\", and mail to it still reaches "
                                    "that project — pass a different export_slug")
                         .arg(slug, aliased->exportSlug));
        e[QStringLiteral("alias_of")] = aliased->exportSlug;
        return e;
    }
    if (owner && owner->name != name) {
        return withOwner(mcp::refusal(QStringLiteral("bad_args"),
                     QStringLiteral("roadmap_migrate: \"%1\" %4 "
                                    "project_name \"%2\"; re-running with "
                                    "\"%3\" would rename it; op:\"rename\" "
                                    "does that")
                         .arg(req.projectRoot, owner->name, name,
                              ownerState(QLatin1String("as")))));
    }

    // ANTS-7021 — the store's render spells a `\` before `\` or `|` as `\\`, so
    // in a file it rendered the note is noise. It warns on a fresh migration.
    if (owner && !ownerDeregistered && isStoreBackedPlan(plan))
        plan.notes.removeIf([](const RoadmapMigrate::Note &n) {
            return n.code == QLatin1String("double_backslash_cell");
        });

    // ANTS-4499 / INV-6 — the snapshot goes BEFORE the transaction opens. Two
    // reasons, and either alone would be enough: VACUUM INTO cannot run inside
    // a transaction, and a backup taken after the rows moved protects nothing.
    //
    // INV-7 — never on a dry run. It commits nothing, so there is nothing to
    // protect, and spending the rolling snapshot on a preview would destroy the
    // one taken before the last real migration.
    //
    // ANTS-5247 (ANTS-3855 § 2.4) — where: snapshotStore()'s ladder.
    QString backupPath;
    QString backupSource;
    QJsonObject backupFallback;
    if (!req.dryRun && req.backup) {
        const StoreSnapshot snap = snapshotStore(
            store, storePath, req.backupTo, req.snapshotDir,
            req.snapshotDirSource, QStringLiteral("pre-migrate.sqlite"));
        backupPath     = snap.path;
        backupSource   = snap.source;
        backupFallback = snap.fallback;
        const QString &backupErr = snap.error;
        if (!snap.ok) {
            // INV-8 — refuse, rather than migrate unprotected and mention it.
            // This verb can update hundreds of rows in a store every project on
            // the machine shares, and there is no undo; proceeding past a
            // failed backup is the one outcome nobody would choose knowingly.
            // `backup:false` is how a caller chooses it knowingly.
            QJsonObject env;
            env[QStringLiteral("ok")]    = false;
            env[QStringLiteral("code")]  = QStringLiteral("backup_failed");
            env[QStringLiteral("error")] = QStringLiteral(
                "pre-migration snapshot to %1 failed: %2. Nothing was migrated. "
                "Pass a writable `backup_to`, or `backup:false` to migrate "
                "without one.").arg(backupPath, backupErr);
            if (!backupFallback.isEmpty())
                env[QStringLiteral("backup_fallback")] = backupFallback;
            return env;
        }
    }

    // 7-8 — one plan, one project, one transaction. `changedAt` is the caller's
    // single stamp, forwarded rather than re-derived (§ 2.3.2).
    RoadmapMigrateLoad::Options opts;
    opts.changedAt   = req.changedAt;
    opts.projectRoot = req.projectRoot;
    opts.dryRun      = req.dryRun;
    for (const QString &id : req.onlyIds)   // ANTS-4992
        opts.onlyIdFolds.insert(RoadmapParse::foldId(id.trimmed()));
    opts.idFormat    = idFormat;      // ANTS-3771 § 2.3
    opts.acceptDeletions = req.acceptDeletions;   // ANTS-5287
    opts.raiseIdMark     = req.raiseIdMark;       // ANTS-5638
    // ANTS-6732 (user decision 2026-11-11) — once the store serves a project,
    // its file is an output, and a stale copy re-migrated must not delete the
    // items only the store holds. Deleting them is opt-in: accept_deletions.
    // Served is what the store's project is, or what this file would make it: a
    // file in a dialect the store does not serve still lands on those rows.
    const bool absentKept =
        owner && !ownerDeregistered && !req.acceptDeletions
        && (isStoreBackedPlan(plan)
            || RoadmapSource::isStoreServedDialect(owner->sourceFormat));
    opts.keepAbsent = absentKept;
    const auto out = RoadmapMigrateLoad::load(store, plan, opts);

    // ANTS-5287 — the ids of the deleted_item notes, bounded by max_notes. On a
    // success they are the deletions; on a mass_deletion refusal, what would
    // have gone.
    QJsonArray deletedIds;
    int deletedNotes = 0;
    bool massDeletion = false;
    for (const RoadmapMigrate::Note &n : out.notes) {
        if (n.code == QLatin1String("deleted_item")) {
            if (++deletedNotes <= maxNotes)
                deletedIds.append(n.detail);
        } else if (n.code == QLatin1String("mass_deletion")) {
            massDeletion = true;
        }
    }

    // 9 — the envelope. Every count is Outcome's corresponding field renamed to
    // snake_case and NOT recomputed: the Outcome is "a value, not a log", and a
    // second tally would be a second answer.
    QJsonObject env;
    env[QStringLiteral("dry_run")] = req.dryRun;
    if (!out.ok && massDeletion) {
        // ANTS-3855 § 2.5 row 8 — its own code, the counts and the ids, and no
        // `notes`: migrate_failed stays the one refusal that carries notes.
        env[QStringLiteral("ok")]    = false;
        env[QStringLiteral("code")]  = QStringLiteral("mass_deletion");
        env[QStringLiteral("error")] = out.error;
        env[QStringLiteral("items_deleted")]         = out.itemsDeleted;
        env[QStringLiteral("items_stored")]          = out.itemsStored;
        env[QStringLiteral("deleted_ids")]           = deletedIds;
        env[QStringLiteral("deleted_ids_truncated")] = deletedNotes > maxNotes;
        return env;
    }
    // ANTS-6733 L14-04 — step 6's slug guard runs before the transaction, so a
    // second migration can take the slug in between. The load then fails on
    // the UNIQUE index; name it as the guard would have.
    if (!out.ok
        && out.error.contains(QLatin1String("UNIQUE constraint failed: project.export_slug"))) {
        return mcp::refusal(QStringLiteral("slug_collision"),
                     QStringLiteral("roadmap_migrate: export_slug \"%1\" was taken by "
                                    "another migration while this one ran — pass a "
                                    "different export_slug").arg(slug));
    }
    if (!out.ok) {
        // Including a lock timeout: Access::Bulk carries a 30 s busy deadline
        // and the write lock is held for a whole project, so a concurrent
        // migrate or export can outlast it. SQLite reports that to load(),
        // whose message reaches the caller intact. No code of its own — the
        // operator's next step is the one `migrate_failed` already implies.
        env[QStringLiteral("ok")]    = false;
        env[QStringLiteral("code")]  = QStringLiteral("migrate_failed");
        env[QStringLiteral("error")] = out.error;
        setNotes(env, out.notes, maxNotes);
        setUnparsedHeadings(env, out.notes);
        return env;
    }

    env[QStringLiteral("ok")] = true;
    // ANTS-4478 — the store's project_id for this ROOT, on both paths whenever
    // a row for it already exists: step 6 read it into `owner` before the
    // transaction opened, and that id is durable, pre-existing, and the very
    // thing this envelope's items_updated / items_unchanged counts were diffed
    // against.
    //
    // So 0 means one thing only: this root has no project row yet. Under
    // dry_run that is the truthful answer — the rowid registerProject() would
    // allocate is inside a transaction about to roll back, and a provisional id
    // a later real run need not reuse is worse than no id, because it looks
    // durable. Three projects read the old unconditional 0 as "not registered"
    // beside counts that proved the opposite.
    env[QStringLiteral("project_id")] =
        req.dryRun ? (owner ? owner->projectId : 0) : out.projectId;
    env[QStringLiteral("project_name")] = name;
    env[QStringLiteral("export_slug")]  = slug;
    env[QStringLiteral("store_path")]   = storePath;
    env[QStringLiteral("changed_at")]   = req.changedAt;

    setSources(env, plan, req.projectRoot);

    setStoreBacking(env, plan, req.dryRun, req.raiseIdMark);

    // ANTS-4499 — where the pre-migration snapshot went, so a caller that has
    // to roll back knows the path without reconstructing the default. False on
    // a dry run and on an explicit `backup:false`; a failed snapshot never
    // reaches here, having refused above.
    env[QStringLiteral("backup_taken")] = !backupPath.isEmpty();
    if (!backupPath.isEmpty()) {
        env[QStringLiteral("backup_path")]        = backupPath;
        env[QStringLiteral("backup_path_source")] = backupSource;   // ANTS-5247
    }
    if (!backupFallback.isEmpty())
        env[QStringLiteral("backup_fallback")] = backupFallback;

    setCounts(env, out, deletedIds, deletedNotes > maxNotes);
    env[QStringLiteral("absent_kept")] = absentKept;   // ANTS-6732
    setRenderGate(env, out, maxNotes);

    env[QStringLiteral("history_rows")]     = out.historyRows;
    setNotes(env, out.notes, maxNotes);
    setUnparsedHeadings(env, out.notes);
    setUpdatedItems(env, out);
    setOnlyIds(env, req.onlyIds, out);   // ANTS-4992
    env[QStringLiteral("defaulted_fields")] = defaultedFieldTally(plan);
    return env;
}

RoadmapMigrateVerb::StoreSnapshot
RoadmapMigrateVerb::snapshotStore(RoadmapStore &store, const QString &storePath,
                                  const QString &backupTo,
                                  const QString &snapshotDir,
                                  const QString &snapshotDirSource,
                                  const QString &fileName) {
    StoreSnapshot s;
    if (!backupTo.isEmpty()) {
        s.path   = backupTo;
        s.source = QStringLiteral("backup_to");
        s.ok     = store.snapshotTo(s.path, &s.error);
        return s;
    }
    if (!snapshotDir.isEmpty()) {
        if (QFileInfo(snapshotDir).isDir()) {
            s.path   = QDir(snapshotDir).filePath(fileName);
            s.source = snapshotDirSource.isEmpty() ? QStringLiteral("config")
                                                   : snapshotDirSource;
            s.ok     = store.snapshotTo(s.path, &s.error);
        } else {
            s.error = QStringLiteral("the folder does not exist");
        }
        if (s.ok)
            return s;
        s.fallback[QStringLiteral("folder")] = snapshotDir;
        s.fallback[QStringLiteral("error")]  = s.error;
    }
    s.path   = QFileInfo(storePath).absolutePath() + QLatin1Char('/') + fileName;
    s.source = QStringLiteral("beside_store");
    s.error.clear();
    s.ok     = store.snapshotTo(s.path, &s.error);
    return s;
}

// ANTS-4491 § 4.3 — see the header for why this lives beside run() rather than
// in the convert's own TU. The three entry points INV-1 pins stay in this file.
RoadmapMigrateVerb::InTransactionLoad
RoadmapMigrateVerb::loadInOpenTransaction(RoadmapStore &store,
                                          const QString &projectRoot,
                                          const QString &name,
                                          const QString &exportSlug,
                                          const QString &changedAt,
                                          int maxEchoedIds) {
    InTransactionLoad out;

    QString discErr;
    auto planned = discoverAndPlan(projectRoot, name, exportSlug, &out.code, &discErr);
    if (!planned) {
        // run()'s canonical code, leading the message (ANTS-6649).
        out.error = QStringLiteral("%1: no usable roadmap under \"%2\" (%3)")
                        .arg(out.code, projectRoot, discErr);
        return out;
    }
    auto &plan = planned->plan;
    const RoadmapParse::IdFormat &idFormat = planned->idFormat;

    for (const auto &it : std::as_const(plan.items)) {
        ++out.bulletsTotal;
        if (it.idOrigin == QLatin1String("parsed"))
            ++out.idsParsed;
        // ANTS-5252 — built from the PLAN, before the load runs, because this
        // is where every field is already decided and where an id the convert
        // is ABOUT to invent is still distinguishable from one it read.
        // ANTS-5328 — every row, uncapped. The convert filters and caps them
        // for its reply (max_planned, planned_filter); capping here would hide
        // a row needing a decision past the cap from any filter.
        {
            PlannedId row;
            // An owed allocation has no id yet: the plan leaves `id` empty
            // and records the obligation. "absent", not "allocated" — the load
            // may still MATCH this bullet to an existing store item by
            // headline (INV-6), and claiming an allocation that did not happen
            // would be wrong on the field a reviewer trusts most.
            row.origin    = it.idAllocationOwed ? QStringLiteral("absent")
                                                : it.idOrigin;
            row.id        = it.id;
            row.inferred  = it.idInferred;
            // In the file today ⇔ the reader took the id FROM the file. An
            // owed allocation is by definition not there yet.
            row.inFile    = !it.idAllocationOwed && !it.id.isEmpty();
            row.hasLayman = !it.layman.isEmpty();
            row.open      = RoadmapRender::isOpen(it.status);   // ANTS-5330
            row.firstLine = it.firstLine;
            out.plannedIds.append(row);
        }
    }

    RoadmapMigrateLoad::Options opts;
    opts.changedAt         = changedAt;
    opts.projectRoot       = projectRoot;
    opts.idFormat          = idFormat;
    opts.borrowTransaction = true;
    // ANTS-5287 — convert deletes nothing: absent items stay orphans and its
    // orphans_present refusal holds. Its snapshot (ANTS-6724) is an undo for
    // the whole store, not a licence to delete one project's rows.
    opts.keepAbsent        = true;

    const auto loaded = RoadmapMigrateLoad::load(store, plan, opts);
    if (!loaded.ok) {
        out.error = loaded.error;
        return out;
    }
    // ANTS-5258 — join the load's per-item outcome onto the rows built from
    // the plan above. Both are indexed by PLAN POSITION, which is what makes
    // the join sound; guarded on size so a future change to either side fails
    // to report rather than reporting the wrong bullet's match.
    if (loaded.itemMatches.size() == plan.items.size()) {
        for (qsizetype i = 0; i < out.plannedIds.size(); ++i)
            out.plannedIds[i].match = loaded.itemMatches.at(i);
    }
    for (const auto &m : loaded.itemMatches)
        if (m.ambiguous) ++out.ambiguousRematches;   // ANTS-5329
    out.idsAllocated  = loaded.idsAllocated;
    out.itemsOrphaned = loaded.itemsOrphaned;
    for (const auto &n : loaded.notes) {
        if (n.code == QLatin1String("id_allocated")
            && out.allocatedIds.size() < maxEchoedIds)
            out.allocatedIds.append(n.detail);
        else if (n.code == QLatin1String("orphaned_item")
                 && out.orphanedIdFolds.size() < maxEchoedIds)
            out.orphanedIdFolds.append(n.detail);
    }
    out.ok = true;
    return out;
}

QJsonObject RoadmapMigrateVerb::deregister(const QString &storePath,
                                           const DeregisterRequest &req) {
    if (req.projectRoot.isEmpty() && req.exportSlug.isEmpty()) {
        return mcp::refusal(QStringLiteral("bad_args"),
                     QStringLiteral("roadmap_migrate: deregister needs a "
                                    "project root or an export_slug to key on"));
    }

    std::optional<RoadmapStore> opened;
    if (QJsonObject refusal = openBulkStore(opened, storePath); !refusal.isEmpty())
        return refusal;
    RoadmapStore &store = *opened;  // NOLINT(bugprone-unchecked-optional-access): openBulkStore always emplaces
    QString err;

    // Both lookups check their ERROR out-param and not just their optional, for
    // run()'s reason: nullopt means BOTH "no such row" and "the query failed",
    // and conflating them here would report a project as unregistered because
    // the query broke — then answer `not_found` to a caller whose project is
    // very much still in the store.
    err.clear();
    std::optional<RoadmapStore::ProjectRow> row;
    if (!req.exportSlug.isEmpty())
        row = store.readProjectBySlug(req.exportSlug, &err);
    else
        row = store.readProjectByRoot(req.projectRoot, &err);
    if (!row && !err.isEmpty()) {
        return mcp::refusal(QStringLiteral("store_failed"),
                     QStringLiteral("roadmap_migrate: could not read the project "
                                    "row: %1").arg(err));
    }
    if (!row) {
        return mcp::refusal(QStringLiteral("not_found"),
                     QStringLiteral("roadmap_migrate: the store holds no project "
                                    "for \"%1\"")
                         .arg(req.exportSlug.isEmpty() ? req.projectRoot
                                                       : req.exportSlug));
    }

    // THE GUARD. Deregistering a project whose files are still there is data
    // loss with no undo: the store is primary and ROADMAP.md is its render, so
    // the rows are the only copy of everything the file does not carry —
    // history, relationships, citations. An absent root is the case this was
    // filed for and needs no ceremony; anything else has to be asked for in so
    // many words. Checked against the STORED root, not the caller's argument,
    // so keying by slug cannot skip it.
    const bool rootPresent =
        !row->root.isEmpty() && QFileInfo::exists(row->root);
    if (rootPresent && !req.confirm) {
        QJsonObject e = mcp::refusal(QStringLiteral("confirm_required"),
            QStringLiteral("roadmap_migrate: \"%1\" still exists on disk, so "
                           "deregistering it would discard the store's own copy "
                           "of this project's history, relationships and "
                           "citations — none of which ROADMAP.md carries. Pass "
                           "confirm:true if that is what you want.")
                .arg(row->root));
        e[QStringLiteral("project_root")] = row->root;
        e[QStringLiteral("export_slug")]  = row->exportSlug;
        return e;
    }

    QJsonObject env;
    env[QStringLiteral("ok")]           = true;
    env[QStringLiteral("op")]           = QStringLiteral("deregister");
    env[QStringLiteral("project_root")] = row->root;
    env[QStringLiteral("export_slug")]  = row->exportSlug;
    env[QStringLiteral("root_exists")]  = rootPresent;

    // A dry run reports what WOULD go and opens no transaction. Counting is a
    // second query rather than a rolled-back delete: this is the one verb whose
    // preview a caller runs precisely because they are afraid of the real call,
    // and a preview that performs the deletion to measure it would be the
    // opposite of reassuring.
    if (req.dryRun) {
        RoadmapStore::DeregisterCounts would;
        if (const auto items = store.countItems(row->projectId, &err))
            would.items = int(*items);
        else if (!err.isEmpty())
            return mcp::refusal(QStringLiteral("store_failed"), err);
        if (const auto secs = store.listSections(row->projectId, &err))
            would.sections = int(secs->size());
        else if (!err.isEmpty())
            return mcp::refusal(QStringLiteral("store_failed"), err);
        env[QStringLiteral("dry_run")]        = true;
        env[QStringLiteral("would_delete")]   = true;
        env[QStringLiteral("items")]          = would.items;
        env[QStringLiteral("sections")]       = would.sections;
        return env;
    }

    // ANTS-5086 — hold the root whose rows go, not the caller's (ANTS-2132
    // § 2.10). The handler owns the hold and releases it after this returns.
    if (req.holdRoot && !req.holdRoot(row->root))
        return rootBusyRefusal(row->root);

    RoadmapStore::DeregisterCounts counts;
    const QString stamp = req.deregisteredAt.isEmpty()
        ? QDateTime::currentDateTimeUtc().toString(Qt::ISODate)
        : req.deregisteredAt;
    if (!store.deregisterProject(row->projectId, stamp, &counts, &err)) {
        return mcp::refusal(QStringLiteral("store_failed"),
                     QStringLiteral("roadmap_migrate: deregister failed and was "
                                    "rolled back whole: %1").arg(err));
    }

    env[QStringLiteral("deregistered")]  = true;
    env[QStringLiteral("items")]         = counts.items;
    env[QStringLiteral("sections")]      = counts.sections;
    env[QStringLiteral("elements")]      = counts.elements;
    env[QStringLiteral("history_rows")]  = counts.history;
    env[QStringLiteral("relationships")] = counts.relationships;
    env[QStringLiteral("citations")]     = counts.citations;
    env[QStringLiteral("feedback_refs")] = counts.feedbackRefs;
    env[QStringLiteral("id_prefixes")]   = counts.idPrefixes;
    return env;
}

QJsonObject RoadmapMigrateVerb::reroot(const QString &storePath, const RerootRequest &req) {
    if (req.exportSlug.isEmpty())
        return mcp::refusal(QStringLiteral("missing_field"),
                     QStringLiteral("roadmap_migrate: reroot needs the export_slug of "
                                    "the project that moved"));
    if (req.newRoot.isEmpty())
        return mcp::refusal(QStringLiteral("bad_args"),
                     QStringLiteral("roadmap_migrate: reroot needs the new root"));

    std::optional<RoadmapStore> opened;
    if (QJsonObject refusal = openBulkStore(opened, storePath); !refusal.isEmpty())
        return refusal;
    RoadmapStore &store = *opened;  // NOLINT(bugprone-unchecked-optional-access): openBulkStore always emplaces
    QString err;

    const auto row = store.readProjectBySlug(req.exportSlug, &err);
    if (!row && !err.isEmpty())
        return mcp::refusal(QStringLiteral("store_failed"),
                     QStringLiteral("roadmap_migrate: could not read the project "
                                    "row: %1").arg(err));
    if (!row)
        return mcp::refusal(QStringLiteral("not_found"),
                     QStringLiteral("roadmap_migrate: the store holds no registered "
                                    "project \"%1\"").arg(req.exportSlug));

    QJsonObject env;
    env[QStringLiteral("ok")]           = true;
    env[QStringLiteral("op")]           = QStringLiteral("reroot");
    env[QStringLiteral("export_slug")]  = row->exportSlug;
    env[QStringLiteral("previous_root")] = row->root;
    env[QStringLiteral("project_root")] = req.newRoot;
    if (row->root == req.newRoot) {   // already there: nothing to do
        env[QStringLiteral("unchanged")] = true;
        return env;
    }

    // Another row holding the new root is a second project, deregistered or
    // not; re-rooting onto it would break `root`'s UNIQUE.
    const auto holder = store.readProjectByRoot(
        req.newRoot, &err, RoadmapStore::Visibility::IncludeDeregistered);
    if (!holder && !err.isEmpty())
        return mcp::refusal(QStringLiteral("store_failed"),
                     QStringLiteral("roadmap_migrate: project lookup failed: %1").arg(err));
    if (holder) {
        // Deregistering frees no root: the row stays, keyed on it.
        QJsonObject e = mcp::refusal(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_migrate: \"%1\" is already the root of project "
                           "\"%2\", and a project keeps its root when deregistered. "
                           "Move this tree to another folder and reroot it there")
                .arg(req.newRoot, holder->exportSlug));
        e[QStringLiteral("holder_export_slug")] = holder->exportSlug;
        return e;
    }

    // THE GUARD, deregister()'s shape. A tree still at the old root makes this
    // a copy, not a move, and re-rooting would take the row from a live tree.
    const bool oldPresent = !row->root.isEmpty() && QFileInfo::exists(row->root);
    env[QStringLiteral("previous_root_exists")] = oldPresent;
    if (oldPresent && !req.confirm) {
        QJsonObject e = mcp::refusal(QStringLiteral("confirm_required"),
            QStringLiteral("roadmap_migrate: \"%1\" still exists on disk, so this "
                           "looks like a copy rather than a move; re-rooting would "
                           "take the project's rows from that tree. Pass "
                           "confirm:true if the new root is the one to keep.")
                .arg(row->root));
        e[QStringLiteral("previous_root")] = row->root;
        e[QStringLiteral("export_slug")]   = row->exportSlug;
        return e;
    }

    if (req.dryRun) {
        env[QStringLiteral("dry_run")]      = true;
        env[QStringLiteral("would_reroot")] = true;
        return env;
    }
    if (req.holdRoot && !req.holdRoot(row->root))
        return rootBusyRefusal(row->root);
    if (!store.setProjectRoot(row->projectId, req.newRoot, &err))
        return mcp::refusal(QStringLiteral("store_failed"),
                     QStringLiteral("roadmap_migrate: reroot failed: %1").arg(err));
    env[QStringLiteral("rerooted")] = true;
    // ANTS-7887 — the terminal owns config.json, so the move of its per-path
    // keys is queued for it. A failed write does not fail the reroot: the
    // store change has already committed.
    if (!req.configMoveDir.isEmpty() && !row->root.isEmpty()) {
        QString moveErr;
        const bool queued =
            ConfigMove::queue(req.configMoveDir, row->root, req.newRoot, &moveErr);
        env[QStringLiteral("config_move_queued")] = queued;
        if (!queued) env[QStringLiteral("config_move_error")] = moveErr;
    }
    return env;
}

QJsonObject RoadmapMigrateVerb::rename(const QString &storePath, const RenameRequest &req) {
    const QString askedName = req.projectName.trimmed();
    if (req.exportSlug.isEmpty() && req.projectName.isEmpty())
        return mcp::refusal(QStringLiteral("missing_field"),
                     QStringLiteral("roadmap_migrate: rename needs a new export_slug, "
                                    "a new project_name, or both"));
    if (!req.exportSlug.isEmpty() && !isValidExportSlug(req.exportSlug))
        return mcp::refusal(QStringLiteral("bad_args"),
                     QStringLiteral("roadmap_migrate: export_slug \"%1\" must start "
                                    "with [a-z0-9] and contain only [a-z0-9-]")
                         .arg(req.exportSlug));
    if (!req.projectName.isEmpty() && askedName.isEmpty())
        return mcp::refusal(QStringLiteral("bad_args"),
                     QStringLiteral("roadmap_migrate: project_name must not be "
                                    "empty after trimming"));

    std::optional<RoadmapStore> opened;
    if (QJsonObject refusal = openBulkStore(opened, storePath); !refusal.isEmpty())
        return refusal;
    RoadmapStore &store = *opened;  // NOLINT(bugprone-unchecked-optional-access): openBulkStore always emplaces
    QString err;

    auto row = store.readProjectByRoot(req.root, &err);
    if (!row && !err.isEmpty())
        return mcp::refusal(QStringLiteral("store_failed"),
                     QStringLiteral("roadmap_migrate: could not read the project "
                                    "row: %1").arg(err));
    if (!row)
        return mcp::refusal(QStringLiteral("not_found"),
                     QStringLiteral("roadmap_migrate: no registered project at \"%1\"; "
                                    "run rename from the project's root (reroot "
                                    "first if its tree moved)").arg(req.root));

    // Read again under the hold: what another rename set in between is what
    // an unnamed field keeps.
    if (!req.dryRun) {
        if (req.holdRoot && !req.holdRoot(row->root))
            return rootBusyRefusal(row->root);
        row = store.readProjectByRoot(req.root, &err);
        if (!row)
            return mcp::refusal(QStringLiteral("store_failed"),
                         QStringLiteral("roadmap_migrate: could not read the project "
                                        "row again: %1").arg(err));
    }

    const QString slug = req.exportSlug.isEmpty() ? row->exportSlug : req.exportSlug;
    const QString name = askedName.isEmpty() ? row->name : askedName;
    QJsonObject env;
    env[QStringLiteral("ok")]                    = true;
    env[QStringLiteral("op")]                    = QStringLiteral("rename");
    env[QStringLiteral("project_root")]          = row->root;
    env[QStringLiteral("previous_export_slug")]  = row->exportSlug;
    env[QStringLiteral("previous_project_name")] = row->name;
    env[QStringLiteral("export_slug")]           = slug;
    env[QStringLiteral("project_name")]          = name;
    if (slug == row->exportSlug && name == row->name) {
        env[QStringLiteral("unchanged")] = true;
        return env;
    }

    if (slug != row->exportSlug) {
        const auto holder = store.readProjectBySlug(
            slug, &err, RoadmapStore::Visibility::IncludeDeregistered);
        if (!holder && !err.isEmpty())
            return mcp::refusal(QStringLiteral("store_failed"),
                         QStringLiteral("roadmap_migrate: project lookup failed: %1").arg(err));
        if (holder) {
            QJsonObject e = mcp::refusal(QStringLiteral("slug_collision"),
                QStringLiteral("roadmap_migrate: export_slug \"%1\" belongs to the "
                               "project at \"%2\"; pick another")
                    .arg(slug, holder->root));
            e[QStringLiteral("holder_root")] = holder->root;
            return e;
        }
        // ANTS-7888 § 2.2 — another project's earlier name; its own is free.
        err.clear();
        const auto aliased = store.resolveSlugOrAlias(slug, &err);
        if (!aliased && !err.isEmpty())
            return mcp::refusal(QStringLiteral("store_failed"),
                         QStringLiteral("roadmap_migrate: project lookup failed: %1").arg(err));
        if (aliased && aliased->viaAlias && aliased->projectId != row->projectId) {
            QJsonObject e = mcp::refusal(QStringLiteral("slug_collision"),
                QStringLiteral("roadmap_migrate: export_slug \"%1\" is an earlier name "
                               "of \"%2\"; pick another")
                    .arg(slug, aliased->exportSlug));
            e[QStringLiteral("alias_of")] = aliased->exportSlug;
            return e;
        }
    }

    if (req.dryRun) {
        env[QStringLiteral("dry_run")]     = true;
        env[QStringLiteral("would_rename")] = true;
        return env;
    }
    if (!store.setProjectIdentity(row->projectId, slug, name, &err))
        return mcp::refusal(QStringLiteral("store_failed"),
                     QStringLiteral("roadmap_migrate: rename failed: %1").arg(err));
    env[QStringLiteral("renamed")] = true;
    return env;
}

RoadmapMigrate::MigrationPlan RoadmapMigrateVerb::planPassText(const QString &path,
                                                               const QString &markdown) {
    RoadmapMigrate::Source src;
    src.path     = path;
    src.markdown = markdown;
    src.format   = QStringLiteral("pass-headings");
    RoadmapMigrate::Discovery disc;
    disc.sources.append(src);
    return RoadmapMigrate::planFrom(disc, QString(), QString());
}

RoadmapMigrate::MigrationPlan RoadmapMigrateVerb::planFoldInText(
    const QString &path, const QString &markdown, const RoadmapParse::IdFormat &fmt) {
    RoadmapMigrate::Source src;
    src.path     = path;
    src.markdown = markdown;
    src.format   = QStringLiteral("ants-v1");
    RoadmapMigrate::Discovery disc;
    disc.sources.append(src);
    return RoadmapMigrate::planFrom(disc, QString(), QString(), fmt);
}
