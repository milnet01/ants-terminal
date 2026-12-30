// ANTS-3833 TU 3/31 — shared roadmap code: the pass-headings
// write ops, the store access every roadmap verb shares (roadmapStoreOrNull,
// roadmapBullets, roadmapWriteTarget), the write-reply fields and the rl*
// helpers the write TUs share. The read surface (cmdRoadmapQuery) is in
// remotecontrol_roadmap_query_verb.cpp.
#include "remotecontrol.h"
#include "roadmapparse.h"   // ANTS-4989
#include <QCoreApplication>   // ANTS-5141 — the GUI thread, to tell a worker apart
#include <QHash>
#include <QMutex>
#include <QThread>            // ANTS-5141 — release the store when its opener finishes
#include <QRegularExpression>
#include "remotecontrol_internal.h"
#include "guithread.h"
#include "projectsettings.h"   // ANTS-3771 — the declared id format
#include "mcpspill.h"        // ANTS-2094 — read_spill
#include "mcpprojection.h"
#include "paginationengine.h"
#include "roadmapfoldin.h"
#include "roadmapclock.h"   // ANTS-4501 § 2.2 — the report reads "today" through the seam
#include "roadmapwrite.h"   // ANTS-4462 — measureDrift, the read-side staleness check
#include "passheadingwrite.h"   // ANTS-2126 — the pass-headings writer (moved from TU 2)
#include "roadmapmigrateload.h"
#include "roadmapmigrateverb.h" // ANTS-5641 — planPassText, so a store append matches a re-import
#include "roadmapbackuphealth.h" // ANTS-5638 — the rebuild's snapshot folder
#include "roadmaprender.h"       // ANTS-5638 — hasGeneratedNotice
#include "config.h"
#include <QDir>
#include <QDateTime>
#include <QFile>
#include <QSaveFile>   // ANTS-4635 — the shared .roadmap-counter cache refresh
#include <QFileInfo>
#include <QTemporaryDir>   // ANTS-6997 — a dry run's throwaway rebuild
#include <iterator>    // ANTS-4543 — std::size over the trailer-key table
#include <algorithm>   // ANTS-4636 — std::max over the two high-water sources

using namespace rcdetail;  // ANTS-3833

// ANTS-4932 § 2.2 — the roadmap_log helpers below were the tail of TU 2. They
// read no window, so they moved here when TU 2 went GUI-side; the
// concatenated order of the RemoteControl text is unchanged.

// ANTS-1932 — to_status synonym resolver. Maps the natural English words
// a caller reaches for first (done/wip/todo/maybe …) onto the canonical
// roadmap_log status. Extracted (ANTS-2126) so the GFM flip path and the
// pass-headings flip path share one map instead of duplicating it.
// ANTS-6287 — any other word comes back lowercased, so "Shipped" resolves
// as "DONE" does.
QString rcdetail::rlCanonicalToStatus(const QString &toStatus) {
    QString lo = toStatus.toLower();
    if (lo == QLatin1String("done")     || lo == QLatin1String("complete") ||
        lo == QLatin1String("completed"))
        return QStringLiteral("shipped");
    if (lo == QLatin1String("wip")      || lo == QLatin1String("in_progress"))
        return QStringLiteral("in-progress");
    if (lo == QLatin1String("todo")     || lo == QLatin1String("open"))
        return QStringLiteral("planned");
    if (lo == QLatin1String("maybe")    || lo == QLatin1String("idea"))
        return QStringLiteral("considered");
    return lo;
}

// ============================ ANTS-2126 ============================
// Pass-headings (`#### Pass N.M`) write handlers. The GFM/ants-v1 write
// paths route here (instead of returning the ANTS-2031 format_mismatch
// refusal) when the target roadmap is pass-headings. Free functions in
// `rcdetail`: each takes (req, roadmapPath, markdown) and writes the roadmap
// unless `dry_run` is set — invoked
// from inside the member handlers at the format-detection gate, so they
// need no test seam of their own (the existing *ForTest seams reach them
// through the gate). The splice/flip primitives live in
// passheadingwrite.{h,cpp}. See docs/specs/ANTS-2126-roadmap-log-heading-format-writer.md.

// Atomic ROADMAP.md write (QSaveFile). No counter side-effect (INV-10).
static bool rcAtomicWriteRoadmap(const QString &path, const QString &content) {
    QSaveFile rw(path);
    if (!rw.open(QIODevice::WriteOnly | QIODevice::Text)) return false;
    const QByteArray utf8 = content.toUtf8();
    return rw.write(utf8) == utf8.size() && rw.commit();
}

// A pass-headings refusal: the error is prefixed with the caller's op.
static QJsonDocument rcPassErr(const QString &op, const QString &code,
                               const QString &message) {
    QJsonObject e;
    e["ok"]     = false;
    e["code"]   = code;
    e["error"]  = QStringLiteral("roadmap_log op:\"%1\": %2").arg(op, message);
    e["format"] = QStringLiteral("pass-headings");
    return QJsonDocument(e);
}

// Validate + render one pass bullet (shared by single + batch append).
namespace {
struct PassAppendItem {
    bool    ok = false;
    QString code;     // refusal code iff !ok
    QString error;    // message iff !ok
    QString block;    // rendered `#### Pass …` block iff ok
    QString synthId;  // reader-synthesised id iff ok
    QStringList bodyScrubbed;   // ANTS-6391 — what the body scrub removed
};
}  // namespace

// ANTS-4354 — `fallbackPass` is the CALL-level `pass`, used when a bullet
// carries none. On the single-append path the bullet object IS the request,
// so nothing changed there. On `append_batch` the bullet is one `bullets[]`
// item with no `pass` slot, and this function was handed it alone — so every
// bullet refused bad_args "pass is required", and supplying the top-level
// `pass` did not help because nothing read it. The refusal was byte-identical
// either way, which is the shape that reads as "I passed it wrong" and
// invites retries that cannot work. So append_batch could write NONE on a
// pass-headings roadmap, not merely all-under-one-heading as the schema
// suggested.
//
// Both halves of the reporter's first option ship: a per-bullet `pass`
// (mirroring how `stable_id` is already per-bullet under
// id_strategy:"stable_prefix"), AND the call-level one as the fallback, so a
// batch of N passes can name N designators or share one.
// ANTS-6372 — the call-level status falls back the same way.
static PassAppendItem rcRenderPassBullet(const QJsonObject &sent,
                                         const QString &fallbackPass = {},
                                         const QString &fallbackStatus = {}) {
    PassAppendItem it;
    QJsonObject b = sent;
    if (const QString why = rlTakeBulletPriority(b, &it.code); !why.isEmpty()) {
        it.error = why;
        return it;
    }
    const QString ownStatus = b.value(QStringLiteral("status")).toString();
    const QString status    = ownStatus.isEmpty() ? fallbackStatus : ownStatus;
    const QString headline = b.value(QStringLiteral("headline")).toString();
    const QString perBullet = b.value(QStringLiteral("pass")).toString();
    const QString pass = perBullet.isEmpty() ? fallbackPass : perBullet;
    if (const QString why = rlFieldOverCap(QStringLiteral("headline"), headline); !why.isEmpty()) {
        it.code = QStringLiteral("too_large");
        it.error = why;
        return it;
    }
    QString body           = b.value(QStringLiteral("body")).toString();
    // INV-3 — status / pass / headline are required; bad_args is the
    // documented missing/ill-shaped-arg code (ANTS-2128 keeps the GFM
    // append path's undocumented missing_field out of this new site).
    if (status.isEmpty()) {
        it.code = QStringLiteral("bad_args");
        it.error = QStringLiteral("status is required"); return it;
    }
    const QString keyword = PassHeadingWrite::passStatusKeyword(status);
    if (keyword.isEmpty()) {
        it.code = QStringLiteral("bad_status");
        it.error = QStringLiteral("unknown status \"%1\" — expected %2")
            .arg(status, rcStatusWords().join(QStringLiteral(" / ")));
        return it;
    }
    if (pass.isEmpty()) {
        it.code = QStringLiteral("bad_args");
        it.error = QStringLiteral("pass is required on a pass-headings "
            "roadmap (e.g. \"43.5\" or \"43.5.B\") — set it per bullet, or "
            "once at the call to share one designator across the batch");
        return it;
    }
    if (!PassHeadingWrite::isValidPassDesignator(pass)) {
        it.code = QStringLiteral("bad_args");
        it.error = QStringLiteral("pass \"%1\" is malformed — expected "
            "^%2$").arg(pass, RoadmapParse::passDesignatorRegex(QLatin1String("\\.")));
        return it;
    }
    if (headline.trimmed().isEmpty()) {
        it.code = QStringLiteral("bad_args");
        it.error = QStringLiteral("headline is required"); return it;
    }
    rcScrubLeakedToolXml(body, it.bodyScrubbed);
    // ANTS-8039 — a pass block has no trailer slots, so the priority is a line
    // of its body, where the reader finds it.
    // rlTakeBulletPriority() took any line out of it, so nothing runs on here.
    if (const int band = b.value(QStringLiteral("priority")).toInt())
        body = rlPassBodyWithPriority(
            body, {band, b.value(QStringLiteral("priority_reason")).toString()}).value_or(body);
    it.block   = PassHeadingWrite::formatPassBlock(pass, headline, keyword, body);
    it.synthId = PassHeadingWrite::passIdFromDesignator(pass);
    it.ok = true;
    return it;
}

// Locate `section` in a pass-headings roadmap. Returns nullptr + fills
// *refusal on miss with every route's refusal (rlSectionSlugRefusal), tagged
// with this format; the section pointer on hit.
static const RoadmapIndex::Section *rcPassFindSection(
        const QVector<RoadmapIndex::Section> &index,
        const QString &section, QJsonDocument *refusal) {
    const auto *sec = RoadmapIndex::findBySlug(index, section);
    if (sec) return sec;
    QJsonObject e = rlSectionSlugRefusal(index, QStringLiteral("section"), section);
    e["format"] = QStringLiteral("pass-headings");
    *refusal = QJsonDocument(e);
    return nullptr;
}

// ANTS-4117 — does this roadmap separate its pass blocks with a `---` rule?
// RetroDB's ~200 passes each end in one, so a block appended without it does
// not close and the next append reads as part of it; that session abandoned
// the verb and hand-edited three passes. Detect rather than assume: a `---`
// whose next non-blank line is a `#### Pass` heading is a block separator and
// nothing else, so a file that does not use them (Ants' own fixtures, and the
// shape ANTS-2126 § 2.2 renders) sees no change at all.
static bool rcPassBlocksUseSeparator(const QString &markdown) {
    const QStringList lines = markdown.split(QChar('\n'));
    for (int i = 0; i < lines.size(); ++i) {
        if (lines.at(i).trimmed() != QStringLiteral("---")) continue;
        for (int j = i + 1; j < lines.size(); ++j) {
            const QString t = lines.at(j).trimmed();
            if (t.isEmpty()) continue;
            if (t.startsWith(QStringLiteral("#### Pass "))) return true;
            break;  // this `---` is some other rule — keep scanning
        }
    }
    return false;
}

// ANTS-7273 — does this text close with a rule: is its last non-blank line
// three or more dashes? The one rule both routes apply, to the section's text
// on the file route and to the last stored item's body on the store route.
static bool rcPassTextClosesWithRule(const QStringList &lines) {
    static const QRegularExpression rxRule(QStringLiteral("^-{3,}$"));
    for (auto it = lines.crbegin(); it != lines.crend(); ++it) {
        const QString t = it->trimmed();
        if (!t.isEmpty()) return rxRule.match(t).hasMatch();
    }
    return false;
}

// ANTS-6734 — does the section's last pass block end in its own rule? Every
// pass append copies the answer: a closed last block means the new blocks
// close too (INV-17's shape); a bare one (RetroDB's) means the rule goes
// between blocks and the new last block is bare. *hasBlock: is there one?
static bool rcPassSectionClosesLast(const QString &markdown,
                                    const RoadmapIndex::Section &sec, bool *hasBlock) {
    const QStringList lines = markdown.split(QChar('\n'));
    *hasBlock = false;
    const int end = std::min<int>(sec.lineEnd, int(lines.size()));
    for (int i = sec.lineStart + 1; i < end; ++i)
        if (lines.at(i).trimmed().startsWith(QStringLiteral("#### Pass "))) *hasBlock = true;
    return *hasBlock &&
           rcPassTextClosesWithRule(lines.mid(sec.lineStart + 1,
                                              std::max(0, end - sec.lineStart - 1)));
}

// Splice `block` (already rendered, no surrounding blanks) at the end of
// the section body, managing one leading/trailing blank line for layout.
// Returns the updated body; *headingIdx0 ← 0-based line of the first
// rendered `####` heading.
static QString rcSplicePassBlock(const QString &markdown,
                                 const RoadmapIndex::Section &sec,
                                 const QString &block, int *headingIdx0) {
    QStringList lines = markdown.split(QChar('\n'));
    const int insertAt = sec.lineEnd;  // 0-indexed, exclusive
    QStringList toInsert;
    bool leadingBlank = false;
    if (insertAt > 0 && insertAt <= lines.size() &&
        !lines.value(insertAt - 1).trimmed().isEmpty()) {
        toInsert << QString();
        leadingBlank = true;
    }
    toInsert += block.split(QChar('\n'));
    if (insertAt < lines.size() &&
        !lines.value(insertAt).trimmed().isEmpty()) {
        toInsert << QString();
    }
    for (int k = toInsert.size() - 1; k >= 0; --k)
        lines.insert(insertAt, toInsert.at(k));
    if (headingIdx0) *headingIdx0 = insertAt + (leadingBlank ? 1 : 0);
    return lines.join(QChar('\n'));
}

// ANTS-4357 — the pass-headings block has no slot for kind / source / lanes /
// layman (ANTS-2126 § 2.2), so those fields are correctly DROPPED on this
// dialect. What was wrong is that the drop was silent: four supplied fields
// went nowhere with ok:true and nothing in the envelope, so a silent drop and
// a faithful write were indistinguishable and the only way to learn was to
// re-read the file. That matters because roadmap-format.md § 3.5 makes `Kind:`
// and `Layman:` REQUIRED parts of a bullet — an author conforming to the
// standard supplies them, the writer drops them, and both the author and every
// later reader believe the roadmap conforms.
//
// Echo, do not refuse: dropping them IS correct here, and refusing would make
// a batch across mixed projects unwritable.
static QJsonArray rcPassIgnoredFields(const QJsonObject &req) {
    QJsonArray out;
    for (const char *k : {"kind", "source", "lanes", "layman", "evidence"}) {
        const QJsonValue v = req.value(QLatin1String(k));
        const bool present = !v.isUndefined() && !v.isNull() &&
                             !(v.isString() && v.toString().isEmpty()) &&
                             !(v.isArray() && v.toArray().isEmpty());
        if (present) out.append(QLatin1String(k));
    }
    return out;
}

// ANTS-6641 — the ids the file's passes already hold. A designator names one
// item, so the file writers refuse a taken one as the store writer does.
static QSet<QString> rcPassIdsIn(const QString &markdown) {
    QSet<QString> ids;
    for (const auto &r : RoadmapParse::parseBullets(markdown))
        ids.insert(r.id);
    return ids;
}

static QString rcPassIdTakenMessage(const QString &id) {
    return QStringLiteral("%1 already exists; a pass designator names one item").arg(id);
}

QJsonDocument rcdetail::cmdRoadmapLogPassAppend(
        const QJsonObject &req, const QString &roadmapPath,
        const QString &markdown) {
    auto err = [](const QString &code, const QString &message) {
        return rcPassErr(QStringLiteral("append"), code, message);
    };
    const QString section = req.value(QStringLiteral("section")).toString();
    const PassAppendItem it = rcRenderPassBullet(req);
    if (!it.ok) return err(it.code, it.error);
    if (rcPassIdsIn(markdown).contains(it.synthId))
        return err(QStringLiteral("id_taken"), rcPassIdTakenMessage(it.synthId));

    const auto index = RoadmapIndex::buildIndex(markdown);
    QJsonDocument refusal;
    const auto *sec = rcPassFindSection(index, section, &refusal);
    if (!sec) return refusal;

    // ANTS-4117 — separate the block the way this section separates its
    // others: closed like them, or with the rule moved onto the block before.
    QString block = it.block;
    QString spliced = block;
    if (rcPassBlocksUseSeparator(markdown)) {
        bool hasBlock = false;
        if (rcPassSectionClosesLast(markdown, *sec, &hasBlock)) {
            block += QStringLiteral("\n\n---");
            spliced = block;
        } else if (hasBlock)
            spliced = QStringLiteral("---\n\n") + block;
    }

    int headingIdx0 = 0;
    const QString updated =
        rcSplicePassBlock(markdown, *sec, spliced, &headingIdx0);

    // The preview and the write share every key but the byte count and, as on
    // the store path (ANTS-6641), the name of the id key.
    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();
    QJsonObject out;
    out["ok"]            = true;
    out[dryRun ? QStringLiteral("would_be_id") : QStringLiteral("id")] = it.synthId;
    // ANTS-4116 — echo the roadmap file actually resolved, not a canonical
    // display name. RetroDB's roadmap is lowercase `roadmap.md`, so
    // echoing "ROADMAP.md" named a file that does not exist in that repo:
    // on a case-sensitive filesystem that reads as "the verb is about to
    // create a second, wrong roadmap", and it cost them the verb.
    out["file"]          = QFileInfo(roadmapPath).fileName();
    out["line"]          = headingIdx0 + 1;
    out["format"]        = QStringLiteral("pass-headings");
    // ANTS-4117 — echo what was actually rendered, not only its size. The
    // pass-headings shape is fixed by ANTS-2126 § 2.2 (canonical Status
    // keyword, body verbatim, no kind/source/lanes/layman slot) and differs
    // from some projects' house style; a caller who did not dry_run first had
    // no way to see that until they re-read the file.
    out["bullet"]        = block;
    const QJsonArray ignored = rcPassIgnoredFields(req);
    if (!ignored.isEmpty()) out["ignored_fields"] = ignored;  // ANTS-4357
    rcPutScrubbed(out, QStringLiteral("body_scrubbed_params"), it.bodyScrubbed);
    const qint64 blockBytes = block.toUtf8().size();

    if (dryRun) {
        out["dry_run"] = true;
        out["bytes"]   = blockBytes;
        return QJsonDocument(out);
    }
    if (!rcAtomicWriteRoadmap(roadmapPath, updated))
        return err(QStringLiteral("roadmap_write_failed"),
            QStringLiteral("atomic write of \"%1\" failed").arg(roadmapPath));
    out["bytes_written"] = blockBytes;
    return QJsonDocument(out);
}

QJsonDocument rcdetail::cmdRoadmapLogPassAppendBatch(
        const QJsonObject &req, const QString &roadmapPath,
        const QString &markdown) {
    const QString section = req.value(QStringLiteral("section")).toString();
    const QJsonArray bullets = req.value(QStringLiteral("bullets")).toArray();

    const auto index = RoadmapIndex::buildIndex(markdown);
    QJsonDocument refusal;
    const auto *sec = rcPassFindSection(index, section, &refusal);
    if (!sec) return refusal;

    QJsonArray applied, skipped;
    QStringList renderedBlocks;
    const bool useSeparator = rcPassBlocksUseSeparator(markdown);  // ANTS-4117
    // ANTS-6641 — the file's ids, then each one this batch accepts, so two
    // bullets naming one pass cannot both apply.
    QSet<QString> taken = rcPassIdsIn(markdown);
    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();
    for (int i = 0; i < bullets.size(); ++i) {
        PassAppendItem it = rcRenderPassBullet(
            rlWithCallPriority(bullets.at(i).toObject(), req),
            req.value(QStringLiteral("pass")).toString(),     // ANTS-4354
            req.value(QStringLiteral("status")).toString());  // ANTS-6372
        if (it.ok && taken.contains(it.synthId)) {
            it.ok    = false;
            it.code  = QStringLiteral("id_taken");
            it.error = rcPassIdTakenMessage(it.synthId);
        }
        if (!it.ok) {
            QJsonObject s;
            s["bullet_index"] = i;
            s["input_index"]  = i;   // ANTS-7801 — one key across *_batch ops
            s["code"]         = it.code;
            s["error"]        = it.error;
            skipped.append(s);
            continue;
        }
        taken.insert(it.synthId);
        renderedBlocks << it.block;
        QJsonObject a;
        a["bullet_index"] = i;
        a[dryRun ? QStringLiteral("would_be_id") : QStringLiteral("id")] = it.synthId;
        rcPutScrubbed(a, QStringLiteral("body_scrubbed_params"), it.bodyScrubbed);
        applied.append(a);
    }
    // ANTS-6734 — every block but the last takes a rule; the last takes one
    // only where the section closes its own last block, and where it does not,
    // that block gains the rule instead.
    QString leadingRule;
    bool closeLast = false;
    if (useSeparator) {
        bool hasBlock = false;
        closeLast = rcPassSectionClosesLast(markdown, *sec, &hasBlock);
        if (hasBlock && !closeLast) leadingRule = QStringLiteral("---\n\n");
    }
    for (qsizetype k = 0; k < renderedBlocks.size(); ++k) {
        if (useSeparator && (closeLast || k + 1 < renderedBlocks.size()))
            renderedBlocks[k] += QStringLiteral("\n\n---");
        QJsonObject a = applied.at(k).toObject();
        a["bullet"] = renderedBlocks.at(k);   // ANTS-4117
        applied[k] = a;
    }

    auto envelope = [&](qint64 bytesWritten) {
        QJsonObject out;
        out["ok"]            = true;
        out["op"]            = QStringLiteral("append_batch");
        out["format"]        = QStringLiteral("pass-headings");
        out["file"]          = QFileInfo(roadmapPath).fileName();   // ANTS-4116
        out["applied"]       = applied;
        out["applied_count"] = applied.size();
        out["skipped"]       = skipped;
        out["skipped_count"] = skipped.size();
        if (bytesWritten >= 0) out["bytes_written"] = bytesWritten;
        if (dryRun) out["dry_run"] = true;   // ANTS-7273 — the all-refused reply too
        return QJsonDocument(out);
    };

    // INV-14 — an all-invalid batch leaves the file untouched.
    if (renderedBlocks.isEmpty()) return envelope(-1);

    const QString combined = leadingRule + renderedBlocks.join(QStringLiteral("\n\n"));
    int headingIdx0 = 0;
    const QString updated =
        rcSplicePassBlock(markdown, *sec, combined, &headingIdx0);

    if (dryRun) return envelope(-1);
    if (!rcAtomicWriteRoadmap(roadmapPath, updated))
        return rcPassErr(QStringLiteral("append_batch"),
                         QStringLiteral("roadmap_write_failed"),
                         QStringLiteral("atomic write of \"%1\" failed").arg(roadmapPath));
    return envelope(static_cast<qint64>(combined.toUtf8().size()));
}

// ANTS-5641 — op:"append" / op:"append_batch" on a pass-headings roadmap the
// STORE serves. Each block is rendered exactly as the file writer above renders
// it, then planned by RoadmapMigrate::planFrom — the planner roadmap_migrate
// runs — so the stored row, provenance included, is the one a re-import of the
// rendered file would produce. Where the file closes its blocks with `---`, the
// store holds that rule at the END of the previous block's body (RetroDB's
// PASS-59-89 ends "\n\n---", the last block of its section has none). Where
// the section's last item is bare it gains one; the new blocks follow
// rcPassSectionClosesLast()'s rule.
QJsonDocument rcdetail::rlPassStoreAppend(const QJsonObject &req, bool batch,
                                          RoadmapStore &store, qint64 projectId,
                                          const QString &callerCanonical,
                                          const QString &roadmapPath,
                                          const QString &markdown) {
    const QString opName = batch ? QStringLiteral("append_batch")
                                 : QStringLiteral("append");
    auto err = [&](const QString &code, const QString &message) {
        return rcPassErr(opName, code, message);
    };
    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();
    const QString section = req.value(QStringLiteral("section")).toString();
    QString seamErr;
    const auto sectionId = store.findSection(projectId, section, &seamErr);
    if (!sectionId && !seamErr.isEmpty())   // a failed read, not a miss (ANTS-6734)
        return err(QStringLiteral("store_failed"), seamErr);
    if (!sectionId)
        return err(QStringLiteral("section_not_found"),
            QStringLiteral("section \"%1\" is not in the roadmap store").arg(section));
    const auto elements = store.listElements(*sectionId, &seamErr);
    if (!elements)
        return err(QStringLiteral("store_failed"), seamErr);
    int maxPos = -1;
    qint64 lastItemPk = 0;
    for (const RoadmapStore::ElementRow &e : *elements) {
        if (e.position > maxPos) {
            maxPos = e.position;
            lastItemPk = e.kind == QLatin1String("item") ? e.itemPk : 0;
        }
    }

    QJsonArray inputs;
    if (batch)
        inputs = req.value(QStringLiteral("bullets")).toArray();
    else
        inputs.append(req);
    const QString fallbackPass =
        batch ? req.value(QStringLiteral("pass")).toString() : QString();
    const QString fallbackStatus =
        batch ? req.value(QStringLiteral("status")).toString() : QString();

    struct Planned {
        int index = 0;
        QString block;
        RoadmapStore::ItemWrite w;
    };
    QVector<Planned> planned;
    QJsonArray skipped;
    QSet<QString> seen;
    for (int i = 0; i < inputs.size(); ++i) {
        QString code, message;
        const PassAppendItem it = rcRenderPassBullet(
            rlWithCallPriority(inputs.at(i).toObject(), req), fallbackPass, fallbackStatus);
        RoadmapMigrate::MigrationPlan plan;
        if (!it.ok) {
            code = it.code;
            message = it.error;
        } else if (seen.contains(it.synthId) || store.findItem(projectId, it.synthId)) {
            code = QStringLiteral("id_taken");
            message = rcPassIdTakenMessage(it.synthId);
        } else {
            // The parser classifies a file as pass-headings only on two Pass
            // headings and two Status lines (detectRoadmapFormat's 2+2 rule),
            // so a lone block plans as nothing. A throw-away block ahead of it
            // meets the rule; only the item carrying this id is kept.
            const QString filler = it.synthId == QLatin1String("PASS-0-0")
                ? QStringLiteral("#### Pass 0.1 x\n- **Status**: todo\n\n")
                : QStringLiteral("#### Pass 0.0 x\n- **Status**: todo\n\n");
            plan = RoadmapMigrateVerb::planPassText(roadmapPath, filler + it.block);
            plan.items.removeIf([&](const RoadmapMigrate::PlannedItem &p) {
                return p.id != it.synthId;
            });
            if (plan.items.size() != 1) {
                code = QStringLiteral("plan_failed");
                message = QStringLiteral("the block did not plan as the one item %1 "
                                         "(planned %2 item(s), first id \"%3\")")
                              .arg(it.synthId).arg(plan.items.size())
                              .arg(plan.items.isEmpty() ? QString()
                                                        : plan.items.first().id);
            } else if (!plan.items.first().links.isEmpty()) {
                // The load turns link lines into relationship rows; this route
                // writes none, so taking them would drop them in silence.
                code = QStringLiteral("bad_args");
                message = QStringLiteral("link lines (`- **Blocked-by**:` and kin) "
                                         "are not written by a store append yet; "
                                         "append without them, then use op:\"link\"");
            }
        }
        if (!code.isEmpty()) {
            if (!batch)
                return err(code, message);
            QJsonObject s;
            s["bullet_index"] = i;
            s["input_index"]  = i;   // ANTS-7801 — one key across *_batch ops
            s["code"]         = code;
            s["error"]        = message;
            skipped.append(s);
            continue;
        }
        seen.insert(it.synthId);

        RoadmapStore::ItemWrite w = RoadmapMigrateLoad::itemWriteFrom(
            plan.items.first(), projectId, it.synthId, *sectionId);
        // ANTS-4501 § 2.2 — dated at insert, as the ants-v1 store append does.
        w.created      = rlStampToday();
        w.lastModified = w.created;
        if (w.status == QLatin1String("shipped"))
            w.shipped = w.created;
        w.provenance.insert(QStringLiteral("created"), QStringLiteral("store-generated"));
        w.provenance.insert(QStringLiteral("last_modified"),
                            QStringLiteral("store-generated"));
        if (!w.shipped.isEmpty())
            w.provenance.insert(QStringLiteral("shipped"), QStringLiteral("store-generated"));
        planned.append({i, it.block, w});
    }

    // An all-refused batch writes nothing, as the file writer's INV-14 does.
    if (planned.isEmpty()) {
        QJsonObject out;
        out["ok"]            = true;
        out["op"]            = opName;
        out["format"]        = QStringLiteral("pass-headings");
        out["file"]          = QFileInfo(roadmapPath).fileName();
        out["applied"]       = QJsonArray();
        out["applied_count"] = 0;
        out["skipped"]       = skipped;
        out["skipped_count"] = skipped.size();
        if (dryRun) out["dry_run"] = true;
        return QJsonDocument(out);
    }

    // ANTS-6734 — the file path's rule (rcPassSectionClosesLast): a section
    // whose last block closes gets closed blocks; otherwise that block gains
    // the rule and the new last block stays bare.
    const bool useSeparator = rcPassBlocksUseSeparator(markdown);
    bool closeLast = false;
    QString prevId, prevBody, prevNewBody;
    if (useSeparator && lastItemPk) {
        const auto prev = store.readItem(lastItemPk, &seamErr);
        if (!prev)
            return err(QStringLiteral("store_failed"), seamErr);
        if (rcPassTextClosesWithRule(prev->body.split(QChar('\n')))) {
            closeLast = true;
        } else {
            prevId      = prev->id;
            prevBody    = prev->body;
            prevNewBody = prev->body + QStringLiteral("\n\n---");
        }
    }
    for (qsizetype k = 0; k < planned.size(); ++k) {
        planned[k].w.position = maxPos + 1 + int(k);
        if (useSeparator && (closeLast || k + 1 < planned.size()))
            planned[k].w.body += QStringLiteral("\n\n---");
    }

    HistoryContext hist;   // ANTS-3822 — the separator is an edit; the inserts are not
    hist.changedAt = rlHistoryStamp();
    const auto mutate = [&](QString *e) -> bool {
        if (!prevNewBody.isEmpty()) {
            if (!store.setItemField(lastItemPk, QStringLiteral("body"), prevNewBody,
                                    QStringLiteral("store-generated"), e))
                return false;
            hist.record(lastItemPk, QStringLiteral("body"), prevBody, prevNewBody);
        }
        for (const Planned &p : std::as_const(planned))
            if (!store.putItem(p.w, e))
                return false;
        return rlFlushHistory(store, hist, e);
    };

    QStringList ids;
    for (const Planned &p : std::as_const(planned))
        ids << p.w.id;
    RoadmapRender::Outcome outcome;
    QString writeErr;
    const auto r = RoadmapWrite::commitAndRender(
        store, projectId, rcProjectRootFor(callerCanonical), roadmapPath, dryRun,
        mutate, &outcome, &writeErr);
    QJsonObject env;
    if (rcRoadmapWriteRefused(env, r, writeErr, outcome,
                              dryRun ? ids : QStringList{}))
        return QJsonDocument(env);
    rlAttachHistoryNote(env, store, hist);

    const QString idKey = dryRun ? QStringLiteral("would_be_id") : QStringLiteral("id");
    env["ok"]     = true;
    env["op"]     = opName;
    env["format"] = QStringLiteral("pass-headings");
    env["file"]   = QFileInfo(roadmapPath).fileName();   // ANTS-4116
    if (batch) {
        QJsonArray applied;
        for (const Planned &p : std::as_const(planned)) {
            QJsonObject a;
            a["bullet_index"] = p.index;
            a[idKey]          = p.w.id;
            a["bullet"]       = p.block;   // ANTS-4117
            applied.append(a);
        }
        env["applied"]       = applied;
        env["applied_count"] = applied.size();
        env["skipped"]       = skipped;
        env["skipped_count"] = skipped.size();
    } else {
        env[idKey]    = planned.first().w.id;
        env["bullet"] = planned.first().block;   // ANTS-4117
        const QJsonArray ignored = rcPassIgnoredFields(req);
        if (!ignored.isEmpty()) env["ignored_fields"] = ignored;   // ANTS-4357
    }
    // Reported because it edits an item the caller did not name.
    if (!prevId.isEmpty())
        env["separator_added_to"] = prevId;
    rcRoadmapWriteFields(env, outcome, dryRun);   // ANTS-4463
    if (dryRun)
        env["dry_run"] = true;
    return QJsonDocument(env);
}

// Serves op:"flip" AND op:"annotate" (the member gate routes both here,
// reading op from req — mirrors cmdRoadmapLogFlip).
QJsonDocument rcdetail::cmdRoadmapLogPassFlip(
        const QJsonObject &req, const QString &roadmapPath,
        const QString &markdown) {
    const bool annotateMode =
        req.value(QStringLiteral("op")).toString() ==
            QStringLiteral("annotate");
    auto err = [&](const QString &code, const QString &message) {
        return rcPassErr(annotateMode ? QStringLiteral("annotate")
                                      : QStringLiteral("flip"), code, message);
    };
    const QString locId = req.value(QStringLiteral("id")).toString();
    const QString locHeadline =
        req.value(QStringLiteral("headline")).toString();
    // INV-3 — a locator is required; a pass is addressed by its
    // synthesised `PASS-N-M` id or its heading tail.
    if (locId.isEmpty() && locHeadline.isEmpty())
        return err(QStringLiteral("bad_args"),
            QStringLiteral("needs a locator — `id` (PASS-N-M) or `headline`"));

    PassHeadingWrite::WriteResult r;
    QString toKeyword;
    QStringList scrubbed;   // ANTS-6391 — reported in the reply below
    if (annotateMode) {
        QString note = req.value(QStringLiteral("note")).toString();
        // ANTS-6387 — the GFM path's ANTS-1995 cap, before the backtracking scrub.
        if (note.size() > kRcMaxNoteChars)
            return err(QStringLiteral("too_large"),
                QStringLiteral("note exceeds %1-char cap (got %2)")
                    .arg(kRcMaxNoteChars).arg(note.size()));
        rcScrubLeakedToolXml(note, scrubbed);
        // INV-8 — empty note → bad_args (deliberately the documented code,
        // diverging from the GFM annotate guard's missing_field; ANTS-2128).
        if (note.isEmpty())
            return err(QStringLiteral("bad_args"),
                QStringLiteral("a non-empty `note` is required"));
        r = PassHeadingWrite::annotatePass(markdown, locId, locHeadline, note);
    } else {
        const QString toStatus =
            req.value(QStringLiteral("to_status")).toString();
        if (toStatus.isEmpty())
            return err(QStringLiteral("bad_args"),
                QStringLiteral("to_status is required"));
        toKeyword = PassHeadingWrite::passStatusKeyword(
            rlCanonicalToStatus(toStatus));
        if (toKeyword.isEmpty())
            return err(QStringLiteral("bad_status"),
                QStringLiteral("unknown to_status \"%1\"").arg(toStatus));
        r = PassHeadingWrite::flipPassStatus(markdown, locId, locHeadline,
                                             toKeyword);
    }
    if (!r.ok)
        return err(r.code, QStringLiteral("no pass matched the locator"));

    // ANTS-2136 — a dry run that returns ok:true proves the locator resolves
    // on a pass-headings roadmap, and writes nothing.
    const qint64 newBytes = r.markdown.toUtf8().size();
    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();
    QJsonObject out = rlFlipReply({
        .annotate = annotateMode, .format = QStringLiteral("pass-headings"),
        .file = QFileInfo(roadmapPath).fileName(),   // ANTS-4116
        .line = r.headingLine, .id = r.matchedId,
        .toStatus = toKeyword,   // empty under annotate
        .noteGiven = annotateMode, .noteLine = r.changedLine,
        .scrubbed = scrubbed, .dryRun = dryRun, .bytes = newBytes});
    if (dryRun)
        return QJsonDocument(out);

    const qint64 sizeBefore = QFileInfo(roadmapPath).size();   // ANTS-3702
    if (!rcAtomicWriteRoadmap(roadmapPath, r.markdown))
        return err(QStringLiteral("roadmap_write_failed"),
            QStringLiteral("atomic write of \"%1\" failed").arg(roadmapPath));
    rcSetWriteBytes(out, sizeBefore, newBytes);
    return QJsonDocument(out);
}

QJsonDocument rcdetail::cmdRoadmapLogPassFlipBatch(
        const QJsonObject &req, const QString &roadmapPath,
        const QString &markdown, bool annotateMode) {
    const QString canon =
        rlCanonicalToStatus(req.value(QStringLiteral("to_status")).toString());
    // ANTS-4470 — empty under annotate_batch, and unused there: the gate
    // refuses a to_status on that op, so there is no status to resolve.
    const QString keyword = PassHeadingWrite::passStatusKeyword(canon);
    const QString opName = annotateMode ? QStringLiteral("annotate_batch")
                                        : QStringLiteral("flip_batch");
    const QJsonArray locators = req.value(QStringLiteral("locators")).toArray();

    QString md = markdown;
    QJsonArray flipped, skipped;
    for (int i = 0; i < locators.size(); ++i) {
        const QJsonObject loc = locators.at(i).toObject();
        const QString locId = loc.value(QStringLiteral("id")).toString();
        const QString locHeadline =
            loc.value(QStringLiteral("headline")).toString();
        if (locId.isEmpty() && locHeadline.isEmpty()) {
            QJsonObject s;
            s["locator_index"] = i;
            s["input_index"]   = i;   // ANTS-7801
            s["code"]          = QStringLiteral("missing_field");
            s["error"]         = QStringLiteral("locator needs one of "
                "id / headline");
            skipped.append(s);
            continue;
        }
        QString note = loc.value(QStringLiteral("note")).toString();
        // ANTS-6387 — the GFM path's ANTS-1995 cap, per locator, before the
        // backtracking scrub further down.
        if (note.size() > kRcMaxNoteChars) {
            QJsonObject s;
            s["locator_index"] = i;
            s["input_index"]   = i;   // ANTS-7801
            s["code"]          = QStringLiteral("too_large");
            s["error"]         = QStringLiteral("note exceeds %1-char cap (got %2)")
                                     .arg(kRcMaxNoteChars).arg(note.size());
            skipped.append(s);
            continue;
        }
        QStringList sc;   // ANTS-6391 — reported on this locator's row
        rcScrubLeakedToolXml(note, sc);   // before the empty test (ANTS-6734)
        // ANTS-4470 — an annotate with no note writes nothing; refused per
        // locator, as on the GFM/ants-v1 batch path.
        if (annotateMode && note.isEmpty()) {
            QJsonObject s;
            s["locator_index"] = i;
            s["input_index"]   = i;   // ANTS-7801
            s["code"]          = QStringLiteral("missing_field");
            s["error"]         = QStringLiteral("op:\"annotate_batch\" requires "
                "a non-empty `note` on every locator");
            skipped.append(s);
            continue;
        }
        // ANTS-4470 — under annotate the status surgery is skipped entirely.
        // The locator must still RESOLVE, so the note has somewhere to land and
        // an unmatched locator is still reported; annotatePass is what resolves
        // it in that case.
        QString matchedId;
        if (!annotateMode) {
            PassHeadingWrite::WriteResult r =
                PassHeadingWrite::flipPassStatus(md, locId, locHeadline, keyword);
            if (!r.ok) {
                QJsonObject s;
                s["locator_index"] = i;
                s["input_index"]   = i;   // ANTS-7801
                s["code"]          = r.code;
                s["error"]         = QStringLiteral("locator matched no pass");
                skipped.append(s);
                continue;
            }
            md = r.markdown;
            matchedId = r.matchedId;
        }
        bool noteFailed = false;
        QString noteCode;
        if (!note.isEmpty()) {
            PassHeadingWrite::WriteResult an =
                PassHeadingWrite::annotatePass(md, locId, locHeadline, note);
            if (annotateMode && !an.ok) {
                QJsonObject s;
                s["locator_index"] = i;
                s["input_index"]   = i;   // ANTS-7801
                s["code"]          = an.code;
                s["error"]         = QStringLiteral("locator matched no pass");
                skipped.append(s);
                continue;
            }
            if (an.ok) {
                md = an.markdown;
                if (matchedId.isEmpty()) matchedId = an.matchedId;
            } else {
                // ANTS-6392 — the flip landed but its note did not; say so.
                noteFailed = true;
                noteCode   = an.code;
            }
        }
        QJsonObject f;
        f["locator_index"] = i;
        f["id"]            = matchedId;
        rcPutScrubbed(f, QStringLiteral("note_scrubbed_params"), sc);
        if (noteFailed) {
            f["note_failed"] = true;
            f["note_code"]   = noteCode;
        }
        flipped.append(f);
    }

    // ANTS-3702 — `before` < 0 means nothing was written (INV-14).
    auto envelope = [&](qint64 before, qint64 after) {
        QJsonObject out;
        out["ok"]            = true;
        out["op"]            = opName;                       // ANTS-4470
        out["format"]        = QStringLiteral("pass-headings");
        out["file"]          = QFileInfo(roadmapPath).fileName();   // ANTS-4116
        out["flipped"]       = flipped;
        out["flipped_count"] = flipped.size();
        out["skipped"]       = skipped;
        out["skipped_count"] = skipped.size();
        if (before >= 0) rcSetWriteBytes(out, before, after);
        return QJsonDocument(out);
    };

    // INV-14 — nothing applied → file untouched.
    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();
    if (flipped.isEmpty() || dryRun) {
        QJsonObject out = envelope(-1, 0).object();
        if (dryRun) {   // the keys rlWriteBatchFile's preview carries
            out["dry_run"]          = true;
            out["would_flip_count"] = out.take(QStringLiteral("flipped_count"));
            out["bytes"]            = static_cast<qint64>(md.toUtf8().size());
        }
        return QJsonDocument(out);
    }
    const qint64 sizeBefore = QFileInfo(roadmapPath).size();   // ANTS-3702
    if (!rcAtomicWriteRoadmap(roadmapPath, md))
        return rcPassErr(opName, QStringLiteral("roadmap_write_failed"),
                         QStringLiteral("atomic write of \"%1\" failed").arg(roadmapPath));
    return envelope(sizeBefore, static_cast<qint64>(md.toUtf8().size()));
}
// ========================== end ANTS-2126 ==========================

// ANTS-1922 — id-ordering for bundles mode. Compares the integer
// suffix of an ANTS-NNNN id ascending (so ANTS-999 precedes ANTS-1000,
// which a plain string sort inverts); falls back to a lexicographic
// compare on the full id for any non-conforming id or an equal suffix.
// One rule, three call-sites (items[] sort, bundle size-tie-break,
// bundle_label lowest-id fallback) so the envelope is byte-stable.
bool rcdetail::rcRoadmapIdLess(const QString &a, const QString &b) {
    auto suffix = [](const QString &id, bool *ok) -> qlonglong {
        const int dash = id.lastIndexOf(QLatin1Char('-'));
        if (dash < 0 || dash + 1 >= id.size()) { *ok = false; return 0; }
        // ANTS-4500 § 4.4 — step past the synthesis namespace's `S` so a
        // synthesised id orders by its own number. Without this it falls to the
        // lexicographic branch below, which puts `-S10000` before `-S9999`.
        int start = dash + 1;
        if (id.at(start) == QLatin1Char('S') && start + 1 < id.size())
            ++start;
        return id.mid(start).toLongLong(ok);
    };
    bool okA = false, okB = false;
    const qlonglong na = suffix(a, &okA);
    const qlonglong nb = suffix(b, &okB);
    if (okA && okB) {
        if (na != nb) return na < nb;
        return a < b;   // equal numeric suffix → lexicographic tie-break
    }
    return a < b;       // non-conforming id → lexicographic
}

// ANTS-1922 — scan a cached (whole) bullet body for the FIRST
// line carrying a directional gate/blocker marker; return it trimmed
// then capped to ≤160 chars (empty = no marker). A "line" is the text
// between `\n` separators. Match is a case-folded substring test per
// line; the `until` rule additionally requires `lands` or `ships` on
// the same line, in any order. `blocks ` is deliberately NOT a marker
// (an item that blocks others is itself actionable, and the bare verb
// false-fires on prose like "blocks the cursor"). Only `blocked by` and
// the `until`+(`lands`|`ships`) rule are INV-locked (INV-5); the rest
// are best-effort.
QString rcdetail::rcExtractGateNote(const QString &body) {
    static const QStringList markers = {
        QStringLiteral("blocked by"), QStringLiteral("gated"),
        QStringLiteral("depends on"), QStringLiteral("waiting on"),
        QStringLiteral("parked"),     QStringLiteral("superseded"),
        // ANTS-3389 — the imperative prose form ("Wait for P10 to close"),
        // which no -ing/participle marker above catches.
        QStringLiteral("wait for "),
    };
    const QStringList lines = body.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        const QString lower = line.toLower();
        bool hit = false;
        for (const QString &m : markers) {
            if (lower.contains(m)) { hit = true; break; }
        }
        if (!hit && lower.contains(QStringLiteral("until ")) &&
            (lower.contains(QStringLiteral("lands")) ||
             lower.contains(QStringLiteral("ships")))) {
            hit = true;
        }
        if (hit) {
            QString note = line.trimmed();
            if (note.size() > 160) note.truncate(160);
            return note;
        }
    }
    return QString();
}

RoadmapStore *RemoteControl::roadmapStoreFor(const QString &projectRoot, QString *root,
                                             RoadmapSource::ReadError *openWhy,
                                             QString *error) const {
    *openWhy = RoadmapSource::ReadError::None;
    *root = rcProjectRootFor(projectRoot);
    if (root->isEmpty())
        return nullptr;
    return roadmapStoreOrNull(openWhy, error);
}

// ANTS-3793 § 2.1 — the owner wrapper. See remotecontrol.h for the contract;
// the two rules discharged here are § 2.2's first and second, in that order.
QVector<RoadmapParse::BulletRecord>
RemoteControl::roadmapBullets(const QString &projectRoot,
                              RoadmapSource::RoadmapText &text,
                              bool includeArchive,
                              RoadmapSource::ReadError *why,
                              QString *error,
                              const QSet<QString> *onlySlugs) const {
    if (why)
        *why = RoadmapSource::ReadError::None;
    if (error)
        error->clear();

    // A caller with no project root cannot ask the marker anything — passing
    // "" would turn every focused-tab call into a refusal. idFormatFor() below
    // reads .ants/project.json at the resolved root (ANTS-4884).
    QString root;
    RoadmapSource::ReadError openWhy = RoadmapSource::ReadError::None;
    RoadmapStore *store = roadmapStoreFor(projectRoot, &root, &openWhy, error);
    if (openWhy != RoadmapSource::ReadError::None) {
        if (why)
            *why = openWhy;
        return {};
    }
    if (store) {
        RoadmapSource::ReadError seamWhy = RoadmapSource::ReadError::None;
        auto records = RoadmapSource::bulletsFor(
            *store, root, text, includeArchive,
            &seamWhy, error,
            ProjectSettings::idFormatFor(root),   // ANTS-3771
            onlySlugs);
        if (why)
            *why = seamWhy;
        if (records)
            return *records;
        // nullopt with a reason is a refusal and never a fallback (INV-1);
        // nullopt with None means "not migrated", which falls through.
        if (seamWhy != RoadmapSource::ReadError::None)
            return {};
    }
    // ANTS-3863 — the line that makes the laziness pay. It is reached only when
    // the project is NOT migrated, which is the one case where the whole file
    // was always going to be needed.
    // ANTS-3771 — the declaration the seam above was given, so the two
    // outcomes cannot resolve one bullet to two ids (INV-13). The resolved
    // `root`, so a subdirectory caller reads .ants/project.json (ANTS-5923).
    return RoadmapParse::parseBullets(
        text.full(), ProjectSettings::idFormatFor(root));
}

std::optional<QVector<RoadmapParse::BulletRecord>>
RemoteControl::roadmapBulletsForTrace(const QString &rootCanonical, QString *error) const {
    if (error) error->clear();
    const QString path = findRoadmapUnder(rootCanonical);
    if (path.isEmpty()) return std::nullopt;
    auto text = RoadmapSource::RoadmapText::fromFile(path);
    RoadmapSource::ReadError why = RoadmapSource::ReadError::None;
    QString err;
    auto bullets = roadmapBullets(rootCanonical, text, /*includeArchive=*/false, &why, &err);
    if (why != RoadmapSource::ReadError::None || text.openFailed()) {
        if (error) *error = err.isEmpty() ? QStringLiteral("could not read %1").arg(path) : err;
        return std::nullopt;
    }
    return bullets;
}

// ANTS-3793 § 2.2 rules 1 and 2, discharged once for both readers above. The
// decision itself lives in the free storeFor() so INV-1's two unmigrated cases
// have a driver that needs no RemoteControl; this member owns only the caching.
//
// Absence is NOT remembered: a store that does not exist yet costs one stat per
// call to re-check, and remembering it would serve markdown for the rest of the
// session to a project migrated in between. An OPEN connection is remembered —
// that is the term § 4's p95 budget is built on.
RoadmapStore *RemoteControl::roadmapStoreOrNull(RoadmapSource::ReadError *why,
                                                QString *error) const {
    if (m_roadmapStore)
        return m_roadmapStore.get();
    RoadmapSource::ReadError openWhy = RoadmapSource::ReadError::None;
    QString openErr;
    m_roadmapStore = RoadmapSource::storeFor(
        RoadmapStore::defaultPath(), &openWhy, &openErr,
        // ANTS-3822 § 2.3.2 — production takes the default; only a test lowers it.
        m_roadmapHistoryCap < 0 ? RoadmapStore::kDefaultHistoryCapBytes
                                : m_roadmapHistoryCap);
    if (openWhy != RoadmapSource::ReadError::None) {
        if (why)
            *why = openWhy;
        if (error)
            *error = std::move(openErr);
        return nullptr;
    }
    // ANTS-5141 — a QSqlDatabase connection may be used only on the thread
    // that opened it. Opened on a worker (the MCP dispatch lane), release it
    // when that worker finishes; QThread::finished is emitted on the worker
    // itself, before the shutdown join returns. Otherwise ~RemoteControl would
    // close it on the GUI thread.
    QObject::disconnect(m_roadmapStoreRelease);
    QThread *const opener = QThread::currentThread();
    if (QCoreApplication::instance() &&
        opener != QCoreApplication::instance()->thread()) {
        m_roadmapStoreRelease = connect(
            opener, &QThread::finished, this,
            [this] { m_roadmapStore.reset(); }, Qt::DirectConnection);
    }
    return m_roadmapStore.get();
}

// ANTS-3822 § 2.3.2 — here rather than inline in the header, because discarding
// the cached store needs RoadmapStore complete.
void RemoteControl::setRoadmapHistoryCapForTest(qint64 bytes) {
    m_roadmapHistoryCap = bytes;
    m_roadmapStore.reset();
}

bool RemoteControl::openRoadmapStoreForTest() {
    return roadmapStoreOrNull(nullptr, nullptr) != nullptr;
}

bool RemoteControl::flushHistoryForTest(RoadmapStore &store,
                                        const QString &changedAt,
                                        qint64 itemPk, const QString &field,
                                        const QString &oldValue,
                                        const QString &newValue,
                                        QString *error) {
    rcdetail::HistoryContext hist;
    hist.changedAt = changedAt;
    hist.record(itemPk, field, oldValue, newValue);
    return rcdetail::rlFlushHistory(store, hist, error);
}

// ANTS-3793 § 2.2 — the dispatch on its own. See remotecontrol.h for the one
// site that needs it and why it cannot ask by reading.
bool RemoteControl::roadmapStoreServes(const QString &projectRoot,
                                       RoadmapSource::RoadmapText &text,
                                       RoadmapSource::ReadError *why,
                                       QString *error) const {
    if (why)
        *why = RoadmapSource::ReadError::None;
    if (error)
        error->clear();
    QString root;
    RoadmapSource::ReadError localWhy = RoadmapSource::ReadError::None;
    RoadmapStore *store = roadmapStoreFor(projectRoot, &root, &localWhy, error);
    const bool served =
        store && RoadmapSource::migratedProject(*store, root, text, error,
                                                &localWhy).has_value();
    if (why)
        *why = localWhy;
    return served;
}

// ANTS-3809 § 2.1 — the write-side dispatch. See remotecontrol.h for the
// contract; it is deliberately roadmapStoreOrNull() plus migratedProject() and
// nothing more, so it cannot disagree with roadmapBullets() about whether a
// project is migrated.
std::optional<RemoteControl::RoadmapWriteTarget>
RemoteControl::roadmapWriteTarget(const QString &projectRoot,
                                  RoadmapSource::RoadmapText &text,
                                  RoadmapSource::ReadError *why,
                                  QString *error) const {
    if (why)
        *why = RoadmapSource::ReadError::None;
    if (error)
        error->clear();
    QString root;
    RoadmapSource::ReadError localWhy = RoadmapSource::ReadError::None;
    RoadmapStore *store = roadmapStoreFor(projectRoot, &root, &localWhy, error);
    if (localWhy != RoadmapSource::ReadError::None) {
        if (why)
            *why = localWhy;
        return std::nullopt;
    }
    if (!store)
        return std::nullopt;

    const auto projectId = RoadmapSource::migratedProject(
        *store, root, text, error, &localWhy);
    if (why)
        *why = localWhy;
    if (!projectId)
        return std::nullopt;
    // ANTS-4953 — refused by NAME. Before this a worktree outside the project
    // was stopped only by the render's containment check, whose message sent
    // the caller to fix a path, and a worktree INSIDE the project (Claude
    // Code's own isolation puts them there) was not stopped at all.
    if (const QString main = rcWorktreeMainCheckout(projectRoot); !main.isEmpty()) {
        if (why)
            *why = RoadmapSource::ReadError::WorktreeWrite;
        if (error)
            *error = rcWorktreeWriteMessage(main);
        return std::nullopt;
    }
    return RoadmapWriteTarget{store, *projectId};
}

std::optional<RemoteControl::RoadmapWriteTarget>
RemoteControl::writeTargetOrRefusal(const QString &projectRoot,
                                    RoadmapSource::RoadmapText &text,
                                    QJsonDocument *refusal) const {
    RoadmapSource::ReadError why = RoadmapSource::ReadError::None;
    QString err;
    auto target = roadmapWriteTarget(projectRoot, text, &why, &err);
    if (QJsonObject out; rcdetail::rcRoadmapSourceRefused(out, why, err))
        *refusal = QJsonDocument(out);
    return target;
}

std::optional<RemoteControl::RoadmapWriteTarget>
RemoteControl::writeTargetOrRefusal(const QString &projectRoot, const QString &markdown,
                                    QJsonDocument *refusal) const {
    auto text = RoadmapSource::RoadmapText::fromMemory(markdown);
    return writeTargetOrRefusal(projectRoot, text, refusal);
}

// Here and not beside cmdRoadmapMigrate(): that TU must never reach the
// process-owned Interactive store (ANTS-3855 INV-2(b)), and this lookup does.
std::optional<QJsonObject>
RemoteControl::roadmapRebuildIfAbsent(const QString &callerCanonical,
                                      const QString &roadmapPath,
                                      RoadmapRebuildPreview *preview) {
    const QString root = rcProjectRootFor(callerCanonical);
    if (root.isEmpty() || roadmapPath.isEmpty() || RoadmapMigrateVerb::isTransientRoot(root))
        return std::nullopt;

    // A store that will not open, or a lookup that fails, is the write path's
    // to report: roadmapWriteTarget() meets the same store next. NO store file
    // is the fresh machine itself, and holds no row for anyone; run() below
    // creates it.
    RoadmapSource::ReadError why = RoadmapSource::ReadError::None;
    QString err;
    RoadmapStore *store = roadmapStoreOrNull(&why, &err);
    if (why != RoadmapSource::ReadError::None)
        return std::nullopt;
    if (store) {
        err.clear();
        if (store->readProjectByRoot(root, &err, RoadmapStore::Visibility::IncludeDeregistered)
            || !err.isEmpty())
            return std::nullopt;
    }

    // The two file conditions, cheapest first: the notice sits in the head.
    QFile f(roadmapPath);
    if (!f.open(QIODevice::ReadOnly))
        return std::nullopt;
    if (!RoadmapRender::hasGeneratedNotice(QString::fromUtf8(f.peek(4096))))
        return std::nullopt;
    bool signal = false;
    const QString format = RoadmapParse::detectRoadmapFormat(
        QString::fromUtf8(f.readAll()).split(QLatin1Char('\n')), &signal);
    if (format != QLatin1String("ants-v1") || !signal)
        return std::nullopt;

    // The same request cmdRoadmapMigrate() builds with no arguments, plus the
    // mark. No exclusive hold: the caller's shared hold already bars a
    // roadmap_migrate on this root, and two rebuilds racing serialise on the
    // store's transaction, where the second is an ordinary re-run.
    const QString leaf = QDir(root).dirName();
    RoadmapMigrateVerb::Request r;
    r.projectRoot = root;
    r.projectName = leaf;
    r.exportSlug  = RoadmapMigrateVerb::defaultExportSlug(leaf);
    r.changedAt   = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    r.raiseIdMark = true;
    const RoadmapBackupHealth::SnapshotDest dest = RoadmapBackupHealth::snapshotDest(
        Config().claudeRoadmapSnapshotDir(), RoadmapBackupHealth::stateDir(),
        RoadmapStore::defaultPath());
    r.snapshotDir       = dest.folder;
    r.snapshotDirSource = dest.source;

    // ANTS-6997 — a dry run. The live store's own dry run commits nothing and
    // takes no snapshot (INV-7), and gives the preview the refusals the real
    // rebuild would meet, such as a slug another root owns. With no store file
    // there is nothing to check, and a dry run must not create one.
    QString storePath = RoadmapStore::defaultPath();
    QJsonObject out;
    if (preview) {
        r.backup = false;
        if (QFileInfo::exists(storePath)) {
            RoadmapMigrateVerb::Request check = r;
            check.dryRun = true;
            out = RoadmapMigrateVerb::run(storePath, check);
        }
        if (out.isEmpty() || out.value(QStringLiteral("ok")).toBool()) {
            preview->dir = std::make_shared<QTemporaryDir>();
            storePath = preview->dir->filePath(QStringLiteral("preview.sqlite"));
            out = {};
        }
    }
    if (out.isEmpty())
        out = RoadmapMigrateVerb::run(storePath, r);
    if (out.value(QStringLiteral("ok")).toBool() && preview) {
        auto previewStore = std::make_shared<RoadmapStore>(storePath);
        QString openErr;
        std::optional<qint64> id;
        if (previewStore->open(&openErr))
            id = previewStore->projectIdForRoot(root, &openErr);
        if (!id) {
            out = QJsonObject{{QStringLiteral("ok"), false},
                              {QStringLiteral("code"), QStringLiteral("store_failed")},
                              {QStringLiteral("error"), openErr.isEmpty()
                                   ? QStringLiteral("the preview store holds no row")
                                   : openErr}};
        } else {
            preview->store = previewStore;
            preview->projectId = *id;
        }
    }
    if (!out.value(QStringLiteral("ok")).toBool()) {
        QJsonObject e = out;
        e[QStringLiteral("error")] =
            QStringLiteral("roadmap_log: this machine's store has no row for \"%1\", so "
                           "it was to be rebuilt from \"%2\" before allocating, and the "
                           "rebuild failed: %3. Nothing was written.")
                .arg(root, roadmapPath, out.value(QStringLiteral("error")).toString());
        // The migrate error's remedy names roadmap_migrate's arguments, which
        // roadmap_log does not take. Say which verb, for both causes.
        if (out.value(QStringLiteral("code")).toString() == QLatin1String("slug_collision"))
            e[QStringLiteral("error")] = e.value(QStringLiteral("error")).toString()
                + QStringLiteral(" If the project moved from that root, run roadmap_migrate "
                                 "here with op:\"reroot\". If both trees stay, write the "
                                 "roadmap from that root.");
        return e;
    }
    QJsonObject rebuilt;
    rebuilt[QStringLiteral("ok")]   = true;
    rebuilt[QStringLiteral("from")] = roadmapPath;
    rebuilt[QStringLiteral("items_inserted")] = out.value(QStringLiteral("items_inserted"));
    for (const char *key : {"id_mark", "backup_path"})
        if (out.contains(QLatin1String(key)))
            rebuilt[QLatin1String(key)] = out.value(QLatin1String(key));
    return rebuilt;
}

// ANTS-3793 § 2.1 — the ReadError → refusal-envelope mapping, once for the
// whole verb layer. Returns true when it filled `out` with a refusal, so a
// read site reads `if (rcRoadmapSourceRefused(...)) return QJsonDocument(out);`.
//
// The codes are docs/standards/mcp-error-codes.md's, and the two failure kinds
// stay distinct because they send the user to different files: StoreFailed is
// the STORE not opening, SourceUnrecognised is the store being fine and the
// ROADMAP.md being absent, empty or mangled.
bool rcdetail::rcRoadmapSourceRefused(QJsonObject &out,
                                   RoadmapSource::ReadError why,
                                   const QString &err) {
    switch (why) {
    case RoadmapSource::ReadError::None:
        return false;
    case RoadmapSource::ReadError::TooLarge:
        out["ok"] = false;
        out["error"] = err.isEmpty()
            ? QStringLiteral("roadmap store project exceeds the read ceiling")
            : err;
        out["code"] = QStringLiteral("too_large");
        return true;
    case RoadmapSource::ReadError::StoreFailed:
        out["ok"] = false;
        out["error"] = err.isEmpty()
            ? QStringLiteral("could not read the roadmap store")
            : err;
        out["code"] = QStringLiteral("read_failed");
        return true;
    case RoadmapSource::ReadError::SourceUnrecognised:
        out["ok"] = false;
        out["error"] = err.isEmpty()
            ? QStringLiteral("migrated project, but its roadmap text is "
                             "unrecognisable")
            : err;
        out["code"] = QStringLiteral("unrecognised_format");
        // ANTS-1463 — every unrecognised_format envelope carries both.
        out["expected_format"] = kUnrecognisedFormatExpected();
        out["hint"] = kUnrecognisedFormatHint();
        return true;
    case RoadmapSource::ReadError::WorktreeWrite:   // ANTS-4953
        out["ok"] = false;
        out["error"] = err.isEmpty()
            ? QStringLiteral("roadmap writes are refused from a git worktree; "
                             "write from the main checkout")
            : err;
        out["code"] = QStringLiteral("worktree_write");
        return true;
    }
    return false;
}

// ─── ANTS-3809 — the store-backed write path, shared by every op ──────────

// ANTS-5369 — records `lost` as the text the latest write to `file` discarded,
// and returns whether the previous write to it discarded the same text. The
// record is process-wide, so call this once per real write: a second call for
// the same write reports a repeat that never happened.
static bool rcRecordDiscardIsRepeat(const QString &file, const QStringList &lost) {
    static QMutex mutex;
    static QHash<QString, size_t> lastDiscard;
    const size_t digest = qHash(lost.join(QLatin1Char('\n')));
    const QMutexLocker lock(&mutex);
    const auto it = lastDiscard.constFind(file);
    const bool repeated = it != lastDiscard.constEnd() && *it == digest;
    lastDiscard.insert(file, digest);
    return repeated;
}

void rcdetail::rcRoadmapWriteFields(QJsonObject &out,
                                    const RoadmapRender::Outcome &outcome,
                                    bool dryRun, bool semanticWrite) {
    // ANTS-4463 — see remotecontrol_internal.h for why the tense matters.
    if (dryRun) {
        out[QStringLiteral("dry_run")]    = true;
        out[QStringLiteral("would_write")] =
            QJsonArray::fromStringList(outcome.filesWritten);
        // ANTS-5283 — would_write names only files whose bytes differ
        // (ANTS-5016), so this is the answer to "is a render owed?". Stated
        // outright because would_discard_external_edits:false was read as it.
        out[QStringLiteral("would_change")] = !outcome.filesWritten.isEmpty();
    } else {
        out[QStringLiteral("files_written")] =
            QJsonArray::fromStringList(outcome.filesWritten);
    }
    // ANTS-5016 — files the render left alone because their bytes already
    // matched. A comparison result, not a write claim, so one name serves a
    // real run and a dry run.
    if (!outcome.filesUnchanged.isEmpty())
        out[QStringLiteral("files_unchanged")] =
            QJsonArray::fromStringList(outcome.filesUnchanged);
    out[QStringLiteral("items_rendered")] = outcome.itemsRendered;

    // ANTS-4462 / ANTS-4465 — what the publish overwrote that the store never
    // held. Absent when nothing measured it, because false would claim the file
    // was clean when in fact nobody looked (the ANTS-4463 lesson, in the other
    // direction: there a present field asserted an action that never happened).
    //
    // Tense follows the same rule as the two fields above. The count rides only
    // on the true arm: on a healthy project it is always zero, and a zero
    // emitted on every write is a field nobody reads.
    if (outcome.externalEditsChecked) {
        // ANTS-4729 — the BOOLEAN asks whether the publish overwrote content
        // the file held, so it is computed from the file's own classified
        // lines. externalEditLines is two-directional: it also counts lines the
        // RENDER holds and the file lacks, and those are additions, which can
        // never be something the publish discarded.
        //
        // The reported case is the format-marker header on a project whose file
        // was rendered before that marker existed: two render-only lines, a
        // true flag, and every content counter zero. This is documented as the
        // one place a silently discarded hand-edit surfaces, so a session is
        // told to stop and investigate whenever it fires — and an investigation
        // that routinely finds the renderer's own output is how the flag stops
        // being read.
        //
        // The TOTAL is deliberately unchanged. ANTS-4462 is explicit that
        // deciding which differences are cosmetic is not this check's
        // judgement, so `discarded_edit_lines` still counts every differing
        // line in both directions; only the claim made ABOUT it is narrowed.
        const bool any = (outcome.externalRestyledLines
                          + outcome.externalRepunctuatedLines
                          + outcome.externalRestructuredLines
                          + outcome.externalTextLines) > 0;
        // ANTS-4984 — the check measures a divergence between the file and
        // the render; it cannot know a hand edit caused it (a stale render or
        // a store that fell behind looks the same). The new key names only
        // what was measured. ANTS-5613 — the old key's one release as an
        // alias (0.7.114) is over, so it is no longer emitted.
        out[dryRun ? QStringLiteral("would_overwrite_file_text")
                   : QStringLiteral("publish_overwrote_file_text")] = any;
        if (any) {
            out[dryRun ? QStringLiteral("would_discard_edit_lines")
                       : QStringLiteral("discarded_edit_lines")] =
                outcome.externalEditLines;
            // ANTS-4957 — the flag above is also true on a stale render nobody
            // edited (a `git checkout` of ROADMAP.md, say), where the publish
            // loses nothing and IS the recovery. One key names the worst thing
            // at stake, so a caller branches once instead of reading a zero
            // and the absence of another key.
            out[dryRun ? QStringLiteral("would_discard_reason")
                       : QStringLiteral("discard_reason")] =
                outcome.externalTextLines > 0         ? QStringLiteral("text_lost")
              : outcome.externalRestructuredLines > 0 ? QStringLiteral("structure")
              : outcome.externalRepunctuatedLines > 0 ? QStringLiteral("punctuation")
                                                      : QStringLiteral("restyle_only");
            // ANTS-5399 — layout drift only: this write re-laid-out the whole
            // file, and its own change is buried in that diff. Publishing the
            // re-layout alone first keeps the next write small. Not where text
            // was lost (rendering first loses it too; discard_hint covers that)
            // and not on render / convert, which are the re-layout.
            if (semanticWrite && outcome.externalTextLines == 0) {
                out[dryRun ? QStringLiteral("would_drift_hint")
                           : QStringLiteral("drift_hint")] = dryRun
                    ? QStringLiteral(
                          "The file has drifted from the store in layout only, "
                          "so this write would re-lay-out the whole file around "
                          "its change. Run roadmap_log op:\"render\" first and "
                          "commit that alone; this write then lands as a small "
                          "diff.")
                    : QStringLiteral(
                          "The file had drifted from the store in layout only, "
                          "so this write re-laid-out the whole file around its "
                          "change. Next time, run roadmap_log op:\"render\" "
                          "first and commit that alone, so the write is a "
                          "small diff.");
            }
            // ANTS-4615 — the breakdown. One number could not be acted on: 84
            // drifted lines were 24 bullets restyled into the canonical id form
            // and ONE sentence that no longer existed anywhere. Rides on the
            // same true arm as the total, for the same reason — a breakdown
            // present on every write is a breakdown nobody reads.
            out[dryRun ? QStringLiteral("would_discard_restyled_lines")
                       : QStringLiteral("discarded_restyled_lines")] =
                outcome.externalRestyledLines;
            // ANTS-4695 — a punctuation-only change to the author's own prose
            // is neither of the two above. The Layman: parse drops one
            // trailing period by design, so a project whose Layman lines were
            // hand-authored with periods sees every one of them change on the
            // first render -- and contentKey() cannot see punctuation at all,
            // so all of them scored as `restyled` while `discarded_text_lines`
            // read 0. That is the field a caller checks before allowing the
            // overwrite, so the one number that made the render look safe was
            // the one hiding the change.
            if (outcome.externalRepunctuatedLines > 0) {
                out[dryRun ? QStringLiteral("would_discard_repunctuated_lines")
                           : QStringLiteral("discarded_repunctuated_lines")] =
                    outcome.externalRepunctuatedLines;
            }
            // ANTS-4965 — whitespace-only changes: a nested list or an aligned
            // table flattened. It used to score as restyling, beside benign
            // dialect rewrites, so the preview read as safe.
            if (outcome.externalRestructuredLines > 0) {
                out[dryRun ? QStringLiteral("would_discard_structure_lines")
                           : QStringLiteral("discarded_structure_lines")] =
                    outcome.externalRestructuredLines;
            }
            out[dryRun ? QStringLiteral("would_discard_text_lines")
                       : QStringLiteral("discarded_text_lines")] =
                outcome.externalTextLines;
            // ANTS-4839 — whose text is it? A project keeping a frozen branch
            // sees a large `text_lost` figure on an ordinary one-item write,
            // because the file there is an older publication of this same
            // store and every bullet has moved on since. The fields were
            // honest and unreadable: a caller who does not know that commits a
            // large unrelated diff into whatever change they were making.
            //
            // The claim is FREE and exact, not a heuristic. ANTS-4141's guard
            // refuses the write outright when the file holds a bullet the
            // store has never imported, and it runs before the dry-run return
            // as well — so reaching this line at all proves every id in the
            // file is one the store holds.
            //
            // What it deliberately does NOT claim is that nothing was lost. A
            // hand-edited BODY belongs to a known bullet, so it lands here too,
            // and saying "safe" would be the ANTS-4522 failure in a new place:
            // a reassurance that reads as coverage. It narrows the population
            // and points at the two fields that answer the rest.
            if (outcome.externalTextLines > 0) {
                out[dryRun ? QStringLiteral("would_discard_hint")
                           : QStringLiteral("discard_hint")] = QStringLiteral(
                    "Every bullet in the file is one the store holds — a bullet "
                    "it had never imported would have refused this write "
                    "outright (render_would_drop). So these lines are an OLDER "
                    "PUBLICATION of this same store, which is the ordinary "
                    "case on a branch whose roadmap is behind. It does NOT "
                    "follow that nothing was lost: a hand-edited body belongs "
                    "to a known bullet and lands here too. Read "
                    "`discarded_text` for the lines themselves, and "
                    "`discarded_backup_paths` for where the overwritten file "
                    "was kept.");
            }
            if (!outcome.externalLostText.isEmpty()) {
                // The text itself, not just its size. A count alone still
                // leaves the caller grepping for a sentence they have to
                // remember writing, which is how ANTS-4596 was found.
                out[dryRun ? QStringLiteral("would_discard_text")
                           : QStringLiteral("discarded_text")] =
                    QJsonArray::fromStringList(outcome.externalLostText);
                if (outcome.externalLostTextTruncated) {
                    out[dryRun ? QStringLiteral("would_discard_text_truncated")
                               : QStringLiteral("discarded_text_truncated")] = true;
                }
                // ANTS-5369 — the same text discarded by the previous write to
                // this file means a session is restoring it by hand and the
                // store keeps removing it. Remembered per file for the life of
                // the process, which is what the reported loop needed.
                if (!dryRun && !outcome.filesWritten.isEmpty()) {
                    if (rcRecordDiscardIsRepeat(outcome.filesWritten.first(),
                                                outcome.externalLostText)) {
                        out[QStringLiteral("discard_repeated")] = true;
                        out[QStringLiteral("discard_repeated_hint")] = QStringLiteral(
                            "The previous write to this roadmap discarded the "
                            "same text. It is being restored by hand and removed "
                            "each time; write it into the store instead: "
                            "op:\"set_preamble\" for the title and preamble, "
                            "op:\"set_intro\" for a section's intro, "
                            "op:\"set_body\" or op:\"amend_body\" for an item.");
                    }
                }
            }
            // ANTS-4947 — where the overwritten file was kept. The echo above
            // is capped at twenty lines and is the caller's only copy of prose
            // the render reproduces nowhere; a report of destroyed text that
            // leaves nothing to restore it from is what made this loss silent
            // in practice even though a field announced it.
            //
            // No dry-run twin: a preview overwrites nothing, so there is no
            // backup to name and a future-tense key would promise a file that
            // is never written. Absent also when the copy failed — the list
            // says what WAS kept, never what was at stake, which
            // `discarded_text_lines` already answers.
            if (!outcome.externalLostBackups.isEmpty()) {
                out[QStringLiteral("discarded_backup_paths")] =
                    QJsonArray::fromStringList(outcome.externalLostBackups);
            }
        }
    }
}

// ANTS-4635 — see remotecontrol_internal.h for why this is shared and why it
// is best-effort. Every early return leaves the envelope untouched: the two
// counter fields are reported when the cache MOVES, so their absence says it
// did not, and nothing here can fail an append that already landed.
void rcdetail::rcRoadmapReconcileCounterCache(QJsonObject &env,
                                              const QString &counterPath,
                                              qint64 allocated) {
    if (allocated <= 0 || !QFile::exists(counterPath))
        return;
    qint64 cached = 0;
    QFile cr(counterPath);
    if (cr.open(QIODevice::ReadOnly)) {
        cached = QString::fromUtf8(cr.readAll().trimmed()).toLongLong();
        cr.close();
    }
    if (allocated <= cached)
        return;
    QSaveFile cw(counterPath);
    if (!cw.open(QIODevice::WriteOnly | QIODevice::Text))
        return;
    const QByteArray cv = (QString::number(allocated) + QChar('\n')).toUtf8();
    if (cw.write(cv) == cv.size() && cw.commit()) {
        env[QStringLiteral("counter_advanced_to")]   = allocated;  // ANTS-2179
        env[QStringLiteral("counter_advanced_past")] = cached;     // ANTS-4493
        // ANTS-4969 — on the store path the STORE allocated the id and this
        // file is a cache kept in step for readers that predict the next id.
        // The two fields above read as the allocation source; this says the
        // file only mirrors it. The markdown path, where the counter IS the
        // source, never reaches this helper and never carries the marker.
        env[QStringLiteral("counter_mirrored")]      = true;
    }
}

void rcdetail::rcSetAllRefusedSkipped(QJsonObject &out, const QJsonArray &skipped) {
    out[QStringLiteral("skipped_count")] = skipped.size();
    // The row minus what echoes the caller's own input: the caller already
    // holds those, and every entry failed. Anything else a row carries, such
    // as near-miss candidates, makes the rows differ and keeps them all.
    const auto key = [](const QJsonValue &v) {
        QJsonObject o = v.toObject();
        for (const char *echo : {"index", "locator_index", "bullet_index", "input_index", "id",
                                 "heading", "heading_line"})
            o.remove(QLatin1String(echo));
        return o;
    };
    bool uniform = skipped.size() > 1;
    for (qsizetype i = 1; uniform && i < skipped.size(); ++i)
        uniform = key(skipped.at(i)) == key(skipped.first());
    if (!uniform) {
        out[QStringLiteral("skipped")] = skipped;
        return;
    }
    out[QStringLiteral("skipped")]         = QJsonArray{skipped.first()};
    out[QStringLiteral("skipped_uniform")] = true;
}

// § 7's code table, once for the whole verb layer. Mirrors
// rcRoadmapSourceRefused() above and reads the same way at a call site:
// `if (rcRoadmapWriteRefused(out, r, err, outcome)) return QJsonDocument(out);`
//
// Every failing value carries a genuinely different remedy — fill in the
// missing Layman lines, import what the store is missing (ANTS-4141), fix the
// store's contents, fix the store file, re-run the render — which is why they
// are five codes and not one.
bool rcdetail::rcRoadmapWriteRefused(QJsonObject &out, RoadmapWrite::Result r,
                                  const QString &err,
                                  const RoadmapRender::Outcome &outcome,
                                  const QStringList &previewOwnIds) {
    const auto fail = [&out, &err](const char *code, const char *fallback) {
        out[QStringLiteral("ok")] = false;
        out[QStringLiteral("error")] = err.isEmpty() ? QString::fromLatin1(fallback) : err;
        out[QStringLiteral("code")] = QString::fromLatin1(code);
        return true;
    };
    switch (r) {
    case RoadmapWrite::Result::Ok:
        return false;
    case RoadmapWrite::Result::GateUnmet:
        // ANTS-4628 — the gate judges the items this write touched, so every
        // named id is one the caller is already editing. Naming them is still
        // what makes the refusal actionable; what changed is that the list can
        // no longer contain an item the caller has never heard of.
        // ANTS-4593 — a dry run runs `mutate` inside the transaction and rolls
        // it back (ANTS-4548), so the caller's candidate row IS in the store
        // when the gate evaluates, and its id was reported verbatim beside
        // genuine ones. That id exists nowhere afterwards: a caller greps for
        // it, finds nothing, and cannot tell a bad input from a diverged
        // store. The two need different actions — fix the call, versus go and
        // repair the roadmap — so they are reported under different keys.
        //
        // `previewOwnIds` is empty on every real write, where the row is real
        // and belongs in gate_failures, so that shape is untouched.
        {
        QStringList theirs;
        QStringList ours;
        for (const QString &id : outcome.gateFailures) {
            if (previewOwnIds.contains(id)) ours.append(id);
            else                            theirs.append(id);
        }
        out[QStringLiteral("gate_failures")] =
            QJsonArray::fromStringList(theirs);
        if (!previewOwnIds.isEmpty()) {
            out[QStringLiteral("request_gate_failures")] =
                QJsonArray::fromStringList(ours);
        }
        // When the ONLY offender is the row this call is proposing, the
        // refusal is about the arguments, not about the roadmap. Say so
        // instead of pointing at an id that will never exist.
        if (!ours.isEmpty() && theirs.isEmpty()) {
            out[QStringLiteral("ok")]    = false;
            out[QStringLiteral("code")]  = QStringLiteral("render_gate_unmet");
            out[QStringLiteral("error")] = QStringLiteral(
                "the roadmap render refuses this write: the item this call "
                "would append carries no Layman: line. Add a one-sentence "
                "`layman` summary and re-send. The id in "
                "`request_gate_failures` is this preview's own candidate and "
                "is rolled back — do not look for it in the roadmap.");
            return true;
        }
        // Reached only when RoadmapWrite left `err` empty — it normally sets a
        // fuller message naming the ids and the remedy. Kept in step with it.
        return fail("render_gate_unmet",
                    "the roadmap render refuses this write: an open item it "
                    "touches carries no Layman: line");
        }
    case RoadmapWrite::Result::WouldDrop:
        // ANTS-4141. No array beside it: unlike the gate, the offenders are
        // named in `error` itself, with the remedy, because the set is ~200
        // wide in the case this was written for.
        return fail("render_would_drop",
                    "the roadmap render would delete bullets the store has "
                    "never imported");
    case RoadmapWrite::Result::RenderFailed:
        return fail("render_failed", "the roadmap render failed");
    case RoadmapWrite::Result::StoreFailed:
        return fail("store_failed", "the roadmap store write failed");
    case RoadmapWrite::Result::PublishFailed:
        // § 2.1 step 7: the store IS committed and stays so. The envelope says
        // which files landed precisely so a caller can tell a total failure
        // from ANTS-3758 § 2.7's partial commit.
        out[QStringLiteral("files_written")] =
            QJsonArray::fromStringList(outcome.filesWritten);
        return fail("write_failed",
                    "the roadmap store committed, but the render did not land");
    }
    return false;
}

// The five trailer keys in ONE place: the item column, where the key sits in a
// TrailerValues, and — for the two list-valued ones — the split form and the
// ItemWrite column to compare against. § 2.5 and § 2.6 both walk exactly this
// set, and two copies of it would be two answers to "which keys are trailer
// keys".
//
// ANTS-4576 — and what an UN-declared column becomes, which is the DDL's answer
// rather than this file's. `layman` is nullable; `lanes` and `evidence` are
// NOT NULL DEFAULT '[]'; `kind` and `source` are NOT NULL with no default. A
// single rule ("clear it") reached the engine on four of the five and came back
// as a raw `NOT NULL constraint failed: item.kind`.
namespace {
enum class RlUndeclare {
    ClearToNull,   // nullable: absence is a value it can hold
    EmptyList,     // NOT NULL DEFAULT '[]': the empty list IS its absent state
    Keep,          // NOT NULL, no default: it HAS no absent state
};
}  // namespace
namespace {
struct RlTrailerKey {
    const char *field;
    RoadmapParse::TrailerMatch RoadmapParse::TrailerValues::*match;
    // nullptr on the three scalar keys; set on lanes/evidence, whose stored
    // form is a JSON array and not the raw capture.
    QStringList RoadmapParse::TrailerValues::*list;
    QString     RoadmapStore::ItemWrite::*col;
    QStringList RoadmapStore::ItemWrite::*colList;
    RlUndeclare undeclare;
};
}  // namespace
static const RlTrailerKey kRlTrailerKeys[] = {
    {"kind",   &RoadmapParse::TrailerValues::kind,   nullptr,
     &RoadmapStore::ItemWrite::kind,   nullptr, RlUndeclare::Keep},
    {"layman", &RoadmapParse::TrailerValues::layman, nullptr,
     &RoadmapStore::ItemWrite::layman, nullptr, RlUndeclare::ClearToNull},
    {"source", &RoadmapParse::TrailerValues::source, nullptr,
     &RoadmapStore::ItemWrite::source, nullptr, RlUndeclare::Keep},
    {"lanes",  &RoadmapParse::TrailerValues::lanes,
     &RoadmapParse::TrailerValues::lanesList,  nullptr,
     &RoadmapStore::ItemWrite::lanes, RlUndeclare::EmptyList},
    {"evidence", &RoadmapParse::TrailerValues::evidence,
     &RoadmapParse::TrailerValues::evidenceList, nullptr,
     &RoadmapStore::ItemWrite::evidence, RlUndeclare::EmptyList},
};

// The stored form of a list-valued trailer column: a JSON array of strings.
// setItemField() takes a QString for every field and treats it as JSON for
// lanes/evidence — it parses, refuses unless it is an array of strings, and
// canonicalises itself (ANTS-3767), so a caller that pre-canonicalises is
// merely doing it twice and one that passes the joined prose form ("a, b") is
// refused as "not JSON".
static QString rlJsonArrayText(const QStringList &list) {
    return QString::fromUtf8(
        QJsonDocument(QJsonArray::fromStringList(list)).toJson(QJsonDocument::Compact));
}

// What `body` yields for one trailer key, in the same form the column stores.
static QString rlBodyValueFor(const RoadmapParse::TrailerValues &tv,
                              const RlTrailerKey &k) {
    if ((tv.*(k.match)).value.isEmpty())
        return QString();
    return k.list ? rlJsonArrayText(tv.*(k.list)) : (tv.*(k.match)).value;
}

// § 2.5 — refuse a trailer-column write the body arriving in the same request
// would hide. Returns true when the op must refuse, filling *error with the
// message a caller can act on.
//
// The predicate is VALUE DIFFERENCE alone, over all five keys, and `anchored`
// is deliberately not part of it. A rendered bullet is head line, then body,
// then the canonical trailer lines, and every one of the five matchers takes
// its FIRST match over that text — so a body occurrence is reached before the
// column's own line whatever either looks like. Gating on `anchored == false`
// would exempt the commonest shadowing shape there is: a stale `Kind:`
// continuation line, which begins a line and so is anchored == true.
//
// `anchored` still earns its place — in the MESSAGE, where it picks between
// the two remedies the caller is owed.
static QString rlColumnFormOf(const RlTrailerKey &k, QString value);

// A raw `Kind:` value as the column stores it, by the migration's own mapper
// (roadmap-data-model.md § 7.4); empty when nothing recognises it.
static QString rlCanonicalKind(const QString &raw) {
    QString folded = raw.trimmed().toLower();
    if (RoadmapParse::canonicalKinds().contains(folded))
        return folded;
    return RoadmapParse::mappedKind(folded);
}

static bool rlBodyShadows(const RoadmapParse::TrailerValues &tv,
                          const QString &body, const RlTrailerKey &k,
                          const QString &supplied, QString *error) {
    const QString fromBody = rlBodyValueFor(tv, k);
    // Value difference, not presence. A migrated item's body agrees with its
    // columns by construction (ANTS-3808 § 2.3.1), so the ordinary bullet
    // carrying its own `Kind:` line does not refuse. Compared in the column's
    // form, so `Kind: Bug.` agrees with kind "fix" (ANTS-6734), and an old
    // review name with the name `source` was corrected to (ANTS-8038).
    if (fromBody.isEmpty() || rlColumnFormOf(k, fromBody) == supplied
        || (QLatin1String(k.field) == QLatin1String("source")
            && RoadmapParse::correctedSource(fromBody) == supplied))
        return false;
    if (!error)
        return true;

    const RoadmapParse::TrailerMatch &m = tv.*(k.match);
    // The shadowing text itself: from the capture to the end of its line.
    QString quoted;
    if (m.offset >= 0 && m.offset <= body.size()) {
        const int nl = body.indexOf(QLatin1Char('\n'), m.offset);
        const int lineStart = body.lastIndexOf(QLatin1Char('\n'), m.offset) + 1;
        quoted = body.mid(lineStart, (nl < 0 ? body.size() : nl) - lineStart).trimmed();
        if (quoted.size() > 160)
            quoted.truncate(160);
    }
    *error = QStringLiteral(
                 "the body shadows the `%1` column: it yields \"%2\" while this "
                 "request writes \"%3\", and a re-parse reaches the body first. %4 "
                 "(shadowing text: %5)")
                 .arg(QString::fromLatin1(k.field), fromBody, supplied,
                      m.anchored
                          ? QStringLiteral("Delete or correct that stale trailer "
                                           "line in the body")
                          // ANTS-4424 asked for "put the backticks IMMEDIATELY
                          // around the key", because the guard was three
                          // fixed-length lookbehinds and a key nested inside a
                          // LONGER span was still read as a trailer — hit
                          // in-session by a body writing `` `query:'Source:'` ``.
                          //
                          // ANTS-4504 shipped the repair that note called for:
                          // trailerValuesIn() masks every inline code span
                          // before matching, so a key ANYWHERE inside one
                          // declares nothing and cannot be the shadowing match.
                          // The advice is plain backticks again, and telling a
                          // caller to move backticks they already have would
                          // now send them nowhere.
                          : QStringLiteral("Reword that mention, or wrap the "
                                           "key in backticks — a key inside a "
                                           "code span is not read as a "
                                           "trailer"),
                      quoted);
    return true;
}

// § 2.6 — after an op writes `body`, re-derive from the NEW body every trailer
// column the same request did not itself supply, and write each one that
// changed.
//
// This is what makes § 1's render gate remediable: `Layman:` is a body line in
// markdown and a column in the store, so an annotate that adds the line but not
// the column would leave the gate failing forever with no op able to clear it.
//
// `supplied` names the keys the request set itself — empty for annotate,
// amend_body and a flip carrying a note; up to five for append. A supplied key
// is the caller's and is left alone: a request with layman:"X" and a body with
// no `Layman:` line must store "X", not clear the column to match the body.
//
// The OLD body is what makes clearing safe, and dropping it inverts the rule
// one op later and invisibly. Stated the short way — "clear whatever the new
// body does not yield" — an append that supplied layman:"X" with a body
// carrying no `Layman:` line has that column cleared by the very next annotate.
// Every single-op test passes; the two-op sequence is where it shows. So a
// column is cleared ONLY when the body it replaced also yielded that key.
bool rcdetail::rlDeriveTrailerColumns(RoadmapStore &store, qint64 itemPk,
                                   const RoadmapStore::ItemWrite &before,
                                   const QString &newBody,
                                   const QSet<QString> &supplied,
                                   HistoryContext *hist, QString *error,
                                   QStringList *kept, QString *code) {
    const RoadmapParse::TrailerValues oldTv = RoadmapParse::trailerValuesIn(before.body);
    const RoadmapParse::TrailerValues newTv = RoadmapParse::trailerValuesIn(newBody);
    for (const RlTrailerKey &k : kRlTrailerKeys) {
        const QString field = QString::fromLatin1(k.field);
        if (supplied.contains(field))
            continue;
        const QString oldValue = rlBodyValueFor(oldTv, k);
        QString newValue = rlBodyValueFor(newTv, k);   // ANTS-4576 canonicalises `kind`
        if (oldValue.isEmpty() && newValue.isEmpty())
            continue;  // untouched — it came from a request argument or the
                       // migration, and this op has no opinion about it.

        const QString current =
            k.colList ? rlJsonArrayText(before.*(k.colList)) : before.*(k.col);
        if (!newValue.isEmpty()) {
            // ANTS-4576 — `kind` is a CLOSED vocabulary the column CHECKs, and
            // the capture arrives raw: `Kind: Fix.` and the mapped alias
            // `Kind: bug.` are both recognised by the parser and both refused
            // by the engine. Canonicalise with the migration's own mapper
            // (roadmap-data-model.md § 7.4, applied and not restated), and say
            // so in words when nothing recognises it — the alternative is the
            // engine's `CHECK constraint failed: kind IN (...)`, which quotes
            // 21 values and not the one the caller wrote.
            // `kind` alone has a closed vocabulary; the Keep test adds nothing
            // to the field test.
            if (k.undeclare == RlUndeclare::Keep && field == QLatin1String("kind")) {
                if (const QString canonical = rlCanonicalKind(newValue);
                    !canonical.isEmpty()) {
                    newValue = canonical;
                } else {
                    if (error) {
                        QStringList kinds = RoadmapParse::canonicalKinds().values();
                        kinds.sort();
                        *error = QStringLiteral(
                                     "the body declares `Kind: %1`, which is not one of "
                                     "the accepted kinds (%2). Nothing was written. Use "
                                     "one of those, or — if the line is prose rather "
                                     "than a declaration — wrap `Kind:` in backticks or "
                                     "reword it so it does not begin the line.")
                                     .arg(newValue, kinds.join(QStringLiteral(", ")));
                    }
                    // ANTS-4577 — the only refusal in this function that is the
                    // caller's rather than the engine's. mcp-error-codes.md § 1
                    // already owns this condition under `bad_kind` ("a `kind`
                    // enum doesn't match the recognised set"), so the code is
                    // picked from the taxonomy rather than minted: the value is
                    // the same value, the remedy is the same remedy, and the
                    // only difference is that it arrived in the body instead of
                    // an argument. Every other `return false` below is a store
                    // write that failed, which IS `store_failed`.
                    if (code)
                        *code = QStringLiteral("bad_kind");
                    return false;
                }
            }
            if (current == newValue)
                continue;  // § 2.6 writes each one that CHANGED.
            if (!store.setItemField(itemPk, field, newValue,
                                    QStringLiteral("asserted"), error))
                return false;
            // ANTS-3822 — recorded AFTER the write succeeds, so a refused write
            // leaves no revision claiming it happened. `current` may be empty
            // where the column held nothing; normalise that to a null QString so
            // the row stores SQL NULL rather than '' (§ 2.1).
            if (hist)
                hist->record(itemPk, field,
                             current.isEmpty() ? QString() : current, newValue);
        } else {
            // The body carried it and the write removed it. ANTS-4576 — what
            // that MEANS is the column's own storage contract, and reading it
            // as "clear" on all five was a raw `NOT NULL constraint failed`
            // on four of them.
            if (k.undeclare == RlUndeclare::Keep) {
                // NOT NULL with no default: the column has no absent state, so
                // a body that stopped declaring the key cannot mean the item
                // has none. Keeping loses nothing — the render emits a trailer
                // line from the column exactly when the body does NOT declare
                // that key at a line start, so the deleted line comes back
                // canonically and the file still says what the column says.
                if (kept && !current.isEmpty())
                    kept->append(field);
                continue;
            }
            if (current.isEmpty() || current == QLatin1String("[]"))
                continue;
            if (k.undeclare == RlUndeclare::EmptyList) {
                // NOT NULL DEFAULT '[]'. The empty array is what "no lanes"
                // is stored as, so this is a real clear and not a fudge — the
                // one thing it must not be is NULL, which the schema refuses.
                const QString empty = QStringLiteral("[]");
                if (!store.setItemField(itemPk, field, empty,
                                        QStringLiteral("asserted"), error))
                    return false;
                if (hist)
                    hist->record(itemPk, field, current, empty);
                continue;
            }
            // Nullable. clearItemField(), never an empty setItemField():
            // putItem() binds an empty value as SQL NULL while setItemField()
            // binds the string it is given, and ANTS-3761's INV-2 column diff
            // reads '' and NULL as different.
            if (!store.clearItemField(itemPk, field, QStringLiteral("asserted"), error))
                return false;
            // A clear IS a change, and its new value is absence — a null
            // QString, so the row stores SQL NULL (§ 2.1). Recording it as ""
            // would claim the column now holds an empty string, which is a
            // different stored value.
            if (hist)
                hist->record(itemPk, field, current, QString());
        }
    }
    // ANTS-4079 § 2.6 — the converted links follow the new body in the same
    // transaction: relates-to from `Dependencies:`, specified-by from `Spec:`.
    // A value no row can hold is kept in extras.unconverted_dependencies.
    QStringList unconverted;
    if (!store.syncConvertedLinks(itemPk, newBody, &unconverted, error)) {
        if (code)
            *code = QStringLiteral("store_failed");
        return false;
    }
    QJsonObject extras = before.extras;
    if (unconverted.isEmpty())
        extras.remove(QStringLiteral("unconverted_dependencies"));
    else
        extras.insert(QStringLiteral("unconverted_dependencies"),
                      QJsonArray::fromStringList(unconverted));
    if (extras != before.extras) {
        const QString oldText = RoadmapStore::canonicalJson(before.extras);
        const QString newText = RoadmapStore::canonicalJson(extras);
        if (!store.setItemField(itemPk, QStringLiteral("extras"), newText,
                                QStringLiteral("asserted"), error))
            return false;
        if (hist)
            hist->record(itemPk, QStringLiteral("extras"), oldText, newText);
    }

    // ANTS-8039 — a set priority follows a line the body gains, changes or
    // loses. An item with no column value keeps the line as body text, which is
    // where a read finds it.
    const RoadmapParse::Priority declared = RoadmapParse::priorityIn(newBody);
    if (before.priority && !(declared == RoadmapParse::priorityIn(before.body))
        && !(declared == RoadmapStore::priorityOf(before)))
        return rlWritePriority(store, itemPk, before, declared, hist, error);
    return true;
}

QJsonObject rcdetail::rlWithCallPriority(QJsonObject bullet, const QJsonObject &call) {
    const QString band = QStringLiteral("priority"), reason = QStringLiteral("priority_reason");
    if (!bullet.contains(band) && !bullet.contains(reason))
        for (const QString &k : {band, reason})
            if (call.contains(k)) bullet[k] = call.value(k);
    return bullet;
}

// Where the closing `---` rule of a pass block's body starts, the blank lines
// above it included; the body's size when it has none.
static qsizetype rlClosingRuleStart(const QString &body) {
    qsizetype at = body.size();
    while (at > 0 && body.at(at - 1).isSpace())
        --at;
    const qsizetype dashesEnd = at;
    while (at > 0 && body.at(at - 1) == QLatin1Char('-'))
        --at;
    if (dashesEnd - at < 3 || at == 0 || body.at(at - 1) != QLatin1Char('\n'))
        return body.size();
    while (at > 0 && body.at(at - 1).isSpace())
        --at;
    return at;
}

std::optional<QString> rcdetail::rlPassBodyWithPriority(const QString &body,
                                                        const RoadmapParse::Priority &priority) {
    if (RoadmapParse::priorityIn(body) == priority)
        return body;
    const qsizetype ruleAt = rlClosingRuleStart(body);
    std::optional<QString> text = RoadmapParse::withoutPriorityLines(body.left(ruleAt));
    if (!text)
        return std::nullopt;
    if (priority.band > 0) {
        while (!text->isEmpty() && text->back().isSpace())
            text->chop(1);
        if (!text->isEmpty())
            *text += QStringLiteral("\n\n");
        *text += RoadmapRender::priorityLine(priority);
    }
    return *text + body.mid(ruleAt);
}

QString rcdetail::rlPriorityRunsOnMessage() {
    return QStringLiteral(
        "the `Priority:` line in the body is directly followed by more text, so taking it out "
        "could change what that text says. Put a blank line after it, or remove it, in the body "
        "(op:\"amend_body\" for a stored item), then set `priority`");
}

QString rcdetail::rlPriorityText(const RoadmapParse::Priority &p) {
    if (p.band == 0)
        return {};
    return p.reason.isEmpty() ? QString::number(p.band)
                              : QStringLiteral("%1 — %2").arg(p.band).arg(p.reason);
}

bool rcdetail::rlWritePriority(RoadmapStore &store, qint64 itemPk,
                               const RoadmapStore::ItemWrite &before,
                               const RoadmapParse::Priority &priority,
                               HistoryContext *hist, QString *error) {
    if (!store.setItemPriority(itemPk, priority, QStringLiteral("asserted"), error))
        return false;
    if (hist)
        hist->record(itemPk, QStringLiteral("priority"),
                     rlPriorityText(RoadmapStore::priorityOf(before)),
                     rlPriorityText(priority));
    return true;
}

QString rcdetail::rlReadPriorityArgs(const QJsonObject &args, RoadmapParse::Priority *out,
                                     QString *code) {
    *out = {};
    *code = QStringLiteral("bad_args");
    const QJsonValue band   = args.value(QStringLiteral("priority"));
    const QJsonValue reason = args.value(QStringLiteral("priority_reason"));
    if (!reason.isUndefined() && !reason.isNull() && !reason.isString())
        return QStringLiteral("`priority_reason` takes one line of text");
    const QString text = RoadmapRender::withoutStop(
        rcSanitizeBulletField(reason.toString(), 0).simplified());
    if (const QString why = rlFieldOverCap(QStringLiteral("priority_reason"), text); !why.isEmpty()) {
        *code = QStringLiteral("too_large");
        return why;
    }
    if (band.isUndefined() || band.isNull())
        return text.isEmpty() ? QString()
                              : QStringLiteral("`priority_reason` needs `priority` beside it");
    const int value = band.toInt(0);   // 0 for a string or a fraction too
    if (value < 1 || value > 5)
        return QStringLiteral("`priority` takes a whole number from 1 (highest) to 5");
    const RoadmapParse::Priority p{value, text};
    // A reason that names another trailer key, say, would not read back.
    if (!(RoadmapParse::priorityIn(RoadmapRender::priorityLine(p)) == p))
        return QStringLiteral("`priority_reason` cannot be written on one `Priority:` line; "
                              "leave out trailer keys such as `Kind:`");
    *out = p;
    return {};
}

QString rcdetail::rlTakeBulletPriority(QJsonObject &bullet, QString *code) {
    RoadmapParse::Priority p;
    QString refusal;
    if (const QString why = rlReadPriorityArgs(bullet, &p, &refusal); !why.isEmpty()) {
        *code = refusal;
        return why;
    }
    bullet.remove(QStringLiteral("priority_reason"));
    if (p.band == 0)
        return {};
    if (!p.reason.isEmpty())
        bullet[QStringLiteral("priority_reason")] = p.reason;
    const QString body = bullet.value(QStringLiteral("body")).toString();
    const auto without = RoadmapParse::withoutPriorityLines(body);
    if (!without) {
        *code = QStringLiteral("priority_line_runs_on");
        return rlPriorityRunsOnMessage();
    }
    if (*without != body)
        bullet[QStringLiteral("body")] = *without;
    return {};
}

// A body value in the column's stored form: a kind through rlCanonicalKind, as
// rlDeriveTrailerColumns() stores it; anything else, and an unknown kind, raw.
static QString rlColumnFormOf(const RlTrailerKey &k, QString value) {
    if (QLatin1String(k.field) == QLatin1String("kind")) {
        if (const QString canonical = rlCanonicalKind(value); !canonical.isEmpty())
            return canonical;
    }
    return value;
}

static QString rlColumnValue(const RoadmapStore::ItemWrite &w, const RlTrailerKey &k) {
    return k.colList ? rlJsonArrayText(w.*(k.colList)) : w.*(k.col);
}

// True when `stripped` drops only copies of the columns: for every key whose
// body value the strip changes, the stripped body no longer declares it and the
// old value equals the column. A value left in the stripped prose would take
// over on the next re-parse, so the strip would change the key rather than drop
// a copy of the column.
static bool rlStripDropsOnlyColumnCopies(const RoadmapStore::ItemWrite &w,
                                         const QString &stripped) {
    const RoadmapParse::Priority oldPriority = RoadmapParse::priorityIn(w.body);
    if (!(RoadmapParse::priorityIn(stripped) == oldPriority)
        && !(oldPriority == RoadmapStore::priorityOf(w)))
        return false;
    const RoadmapParse::TrailerValues oldTv = RoadmapParse::trailerValuesIn(w.body);
    const RoadmapParse::TrailerValues newTv = RoadmapParse::trailerValuesIn(stripped);
    for (const RlTrailerKey &k : kRlTrailerKeys) {
        const QString oldValue = rlBodyValueFor(oldTv, k);
        const QString newValue = rlBodyValueFor(newTv, k);
        if (oldValue == newValue)
            continue;  // the strip did not touch this key
        if (!newValue.isEmpty() || rlColumnFormOf(k, oldValue) != rlColumnValue(w, k))
            return false;
    }
    return true;
}

std::optional<QString> rcdetail::rlRedundantTrailerRunStripped(
        const RoadmapStore::ItemWrite &w, bool *conflict) {
    if (conflict)
        *conflict = false;
    QString stripped = RoadmapParse::stripTrailingTrailerLines(
        w.body, w.priority ? RoadmapParse::PriorityLines::Strip
                           : RoadmapParse::PriorityLines::Keep);
    if (stripped == w.body)
        return std::nullopt;
    if (!rlStripDropsOnlyColumnCopies(w, stripped)) {
        if (conflict)
            *conflict = true;
        return std::nullopt;
    }
    return stripped;
}

// ANTS-4543 — a key declared at a line start MORE than once renders every copy,
// and stripTrailingTrailerLines() reaches only a trailing run. Remove each
// one-key declaration line whose value equals the column, for a key the body
// declares at least twice; the render then composes the one line. A key
// declared once is the author's and stays wherever it sits.
std::optional<QString> rcdetail::rlRepeatedTrailerDeclarationsStripped(
        const RoadmapStore::ItemWrite &w, bool *conflict) {
    if (conflict)
        *conflict = false;
    if (w.body.isEmpty())
        return std::nullopt;
    const QStringList lines = w.body.split(QLatin1Char('\n'));

    // Per line: the one key it declares at its start, or -1. A line naming
    // two keys is not a bare declaration and is never removed.
    QVector<int> keyOf(lines.size(), -1);
    QVector<QString> valueOf(lines.size());
    QHash<int, int> declared;
    constexpr int kKeys = int(std::size(kRlTrailerKeys));
    for (int i = 0; i < lines.size(); ++i) {
        const RoadmapParse::TrailerValues tv = RoadmapParse::trailerValuesIn(lines.at(i));
        int found = -1, keys = 0;
        for (int k = 0; k < kKeys; ++k) {
            const RoadmapParse::TrailerMatch &m = tv.*(kRlTrailerKeys[k].match);
            if (m.value.isEmpty()) continue;
            ++keys;
            if (m.offset >= 0 && m.anchored) found = k;
        }
        if (keys != 1 || found < 0) continue;
        keyOf[i]   = found;
        valueOf[i] = rlBodyValueFor(tv, kRlTrailerKeys[found]);
        declared[found] += 1;
    }

    QStringList kept;
    bool removed = false;
    for (int i = 0; i < lines.size(); ++i) {
        const int k = keyOf.at(i);
        if (k >= 0 && declared.value(k) >= 2
            && rlColumnFormOf(kRlTrailerKeys[k], valueOf.at(i))
                   == rlColumnValue(w, kRlTrailerKeys[k])) {
            removed = true;
            continue;
        }
        kept.append(lines.at(i));
    }
    if (!removed)
        return std::nullopt;
    while (!kept.isEmpty() && kept.last().trimmed().isEmpty())
        kept.removeLast();
    while (!kept.isEmpty() && kept.first().trimmed().isEmpty())
        kept.removeFirst();
    QString stripped = kept.join(QLatin1Char('\n'));
    if (!rlStripDropsOnlyColumnCopies(w, stripped)) {
        if (conflict)
            *conflict = true;
        return std::nullopt;
    }
    return stripped;
}

void rcdetail::rlAttachHistoryNote(QJsonObject &env, const RoadmapStore &store,
                                   const HistoryContext &hist) {
    if (hist.skippedRows <= 0)
        return;
    env[QStringLiteral("history_note")] =
        QStringLiteral("history cap reached (%1 bytes); %2 history row(s) not recorded")
            .arg(store.historyCapBytes())
            .arg(hist.skippedRows);
}

QString rcdetail::rlHistoryStamp() {
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
}

// ANTS-3822 § 2.3 — the all-or-nothing flush. Header carries the contract.
bool rcdetail::rlFlushHistory(RoadmapStore &store, HistoryContext &hist,
                              QString *error) {
    if (hist.pending.isEmpty())
        return true;

    // Asked ONCE for the whole op, which is what stops a revision landing with
    // some of its fields. Over the cap: nothing is written, the count is
    // reported, and the op still succeeds.
    if (store.historyWouldExceedCap(hist.pendingBytes())) {
        hist.skippedRows += int(hist.pending.size());
        hist.pending.clear();
        return true;
    }

    // seq is scoped per (item_pk, changed_at), so each item numbers from its own
    // stored maximum — never one counter across the op, which on a batch would
    // give the second item's rows the first item's numbering.
    QHash<qint64, int> nextSeq;
    for (const HistoryContext::Row &r : std::as_const(hist.pending)) {
        if (!nextSeq.contains(r.itemPk)) {
            QString seqErr;
            const auto stored = store.maxHistorySeq(r.itemPk, hist.changedAt, &seqErr);
            if (!seqErr.isEmpty()) {
                if (error) *error = std::move(seqErr);
                return false;
            }
            nextSeq.insert(r.itemPk, stored.value_or(-1) + 1);
        }
        int &seq = nextSeq[r.itemPk];
        if (!store.appendHistory(r.itemPk, hist.changedAt, seq, r.field,
                                 r.oldValue, r.newValue, error)) {
            // Not the cap — the batch was measured against it above and fit. So
            // this is a real failure and it aborts the op, per § 2.3's second
            // branch. Swallowing it is the silently-dropped revision INV-14
            // forbids, reported as a successful write.
            return false;
        }
        ++seq;
    }
    hist.pending.clear();
    return true;
}

// § 2.2's body append — the whole of `annotate`, and of `flip` when it carries
// a note. Simpler on the store path than in markdown: item.body is already
// exactly the continuation span the markdown helper has to go and find, and it
// is held dedented to its common edge (collectBulletBody(), ANTS-4554), so
// appendBodyNote()'s indent-sniffing and end-of-run walk both drop out. The
// render's appendIndented() puts the two spaces back on the way out; a line
// indented deeper than the edge keeps the difference.
//
// The caller scrubs and caps the note first, exactly as the markdown path does.
QString rcdetail::rlAppendBodyNote(const QString &body, const QString &note) {
    QString out = body;
    while (out.endsWith(QLatin1Char('\n')) || out.endsWith(QLatin1Char(' ')))
        out.chop(1);
    if (out.isEmpty())
        return note;
    return out + QLatin1Char('\n') + note;
}

bool rcdetail::rlBodyHoldsNote(const QString &body, const QString &note) {
    if (note.isEmpty()) return false;
    const QStringList have = body.split(QLatin1Char('\n'));
    const QStringList want = note.split(QLatin1Char('\n'));
    for (qsizetype i = 0; i + want.size() <= have.size(); ++i) {
        bool run = true;
        for (qsizetype k = 0; run && k < want.size(); ++k)
            run = have.at(i + k).trimmed() == want.at(k).trimmed();
        if (run) return true;
    }
    return false;
}

// § 2.2 — a located BulletRecord becomes an item_pk. Two steps, because one
// does not cover the corpus.
//
// Step 1 is the point lookup on the id the caller was shown. Step 2 exists
// because it provably misses two reachable shapes and refusing them would be a
// regression: ANTS-3793 § 2.1.1 fills rec.id from the RENDERED HEAD LINE and
// not from the id column, so an item whose column is empty takes its rec.id
// from an id-shaped headline token, and one carrying an off-grammar quarantined
// id whose prose cites another [ID] re-parses to the citation. findItem() keys
// on the column and misses both.
//
// The fallback keys on headlineFull — the stored headline unchanged — so it
// compares equal to ItemRef::headline without a truncation allowance.
//
// Fills *code with the same two refusals the markdown path's `headline` locator
// already makes.
std::optional<qint64> rcdetail::rlStoreItemPk(RoadmapStore &store, qint64 projectId,
                                           const RoadmapParse::BulletRecord &rec,
                                           QString *code, QString *error) {
    if (!rec.id.isEmpty()) {
        if (const auto pk = store.findItem(projectId, rec.id, error))
            return pk;
    }
    const auto refs = store.listItems(projectId, error);
    if (!refs) {
        if (code)
            *code = QStringLiteral("store_failed");
        return std::nullopt;
    }
    std::optional<qint64> hit;
    for (const auto &ref : *refs) {
        if (ref.headline != rec.headlineFull)
            continue;
        if (hit) {
            if (code)
                *code = QStringLiteral("bullet_ambiguous");
            if (error)
                *error = QStringLiteral("more than one bullet matches that headline");
            return std::nullopt;
        }
        hit = ref.itemPk;
    }
    if (!hit) {
        if (code)
            *code = QStringLiteral("bullet_not_found");
        if (error)
            *error = QStringLiteral("no bullet matches that locator");
    }
    return hit;
}

rcdetail::LocateOutcome rcdetail::rlLocateTarget(RoadmapStore &store, qint64 projectId,
                                                 const QString &locId,
                                                 const QString &locHeadline,
                                                 const QStringList &fileIds,
                                                 const QStringList &fileHeadlines,
                                                 HeadlineLocatorIndex *index) {
    LocateOutcome out;
    QString err;
    const auto headlineHash = [](const QString &h) {
        return RoadmapParse::fnv1a64(RoadmapParse::normaliseHeadline(h));
    };
    const quint64 need = headlineHash(locHeadline);
    HeadlineLocatorIndex ownIndex;
    HeadlineLocatorIndex &ix = index ? *index : ownIndex;
    if (!locId.isEmpty()) {
        const auto pk = store.findItem(projectId, locId, &err);
        if (!pk && !err.isEmpty()) {
            out.code  = QStringLiteral("store_failed");
            out.error = std::move(err);
            return out;
        }
        if (pk) out.itemPk = *pk;
    } else if (!locHeadline.isEmpty()) {
        if (!ix.built) {
            const auto refs = store.listItems(projectId, &err);
            if (!refs) {
                out.code  = QStringLiteral("store_failed");
                out.error = std::move(err);
                return out;
            }
            for (const auto &ref : *refs)
                ix.storePks[headlineHash(ref.headline)].append(ref.itemPk);
            ix.built = true;
        }
        const QVector<qint64> hits = ix.storePks.value(need);
        if (hits.size() > 1) {
            out.code   = QStringLiteral("bullet_ambiguous");
            out.error  = QStringLiteral(
                "roadmap_log: that headline matches %1 items in this project's "
                "store — narrow with `id`").arg(hits.size());
            return out;
        }
        if (hits.size() == 1) out.itemPk = hits.first();
    }
    if (out.itemPk) {
        const auto item = store.readItem(out.itemPk, &err);
        if (!item) {
            out.itemPk = 0;
            out.code   = QStringLiteral("store_failed");
            out.error  = std::move(err);
            return out;
        }
        out.id       = item->id;
        out.headline = item->headline;
        out.status   = item->status;
        return out;
    }
    // § 4.4 — the file is ahead of the store, which the render's divergence
    // guard would refuse anyway; say so instead of reporting absence.
    const QString locator = locId.isEmpty() ? locHeadline : locId;
    if (!locId.isEmpty()) {
        out.inFileOnly = fileIds.contains(locId);
    } else if (ix.built) {
        if (!ix.fileHashed) {
            for (const QString &h : fileHeadlines) ix.fileHashes.insert(headlineHash(h));
            ix.fileHashed = true;
        }
        out.inFileOnly = ix.fileHashes.contains(need);
    } else {   // an empty headline locator, which built no index
        for (const QString &h : fileHeadlines)
            if (headlineHash(h) == need) out.inFileOnly = true;
    }
    out.code  = QStringLiteral("bullet_not_found");
    out.error = out.inFileOnly
        ? QStringLiteral("roadmap_log: \"%1\" is in ROADMAP.md but not in this "
                         "project's store. The store is the source of truth for "
                         "this project, so the write would drop it. Run "
                         "roadmap_migrate to import it, then retry.").arg(locator)
        : QStringLiteral("roadmap_log: no item in this project's roadmap store "
                         "matches \"%1\"").arg(locator);
    return out;
}

// § 2.3 — the high-water the store path allocates from: a forward to
// RoadmapStore::allocationFloor (ANTS-5087), which documents its two-column
// rule. No text scan: a migrated project's file is rendered from these rows,
// and an example id in its prose once read as the high water (ANTS-4631).
// The un-migrated markdown path still floors to the corpus, and must: with
// no project row there is no column to ask.
std::optional<qint64> rcdetail::rlStoreIdHighWater(
        RoadmapStore &store, qint64 projectId, const QString &prefix, QString *error) {
    QString why;
    const qint64 floor = store.allocationFloor(projectId, prefix, &why);
    // A floor that could not be read is partial, and would reissue held ids.
    if (!why.isEmpty()) {
        if (error)
            *error = why;
        return std::nullopt;
    }
    return floor;
}

namespace rcdetail {
constexpr qint64 kIdHintMaxJump = 1000000;   // ANTS-6640
}  // namespace rcdetail

QString rcdetail::rlIdHintTooHighMessage(qint64 hint, qint64 highWater) {
    return QStringLiteral("id_hint %1 is more than %2 above the high-water %3 "
                          "— pick a value of at most %4 or omit the hint")
        .arg(hint).arg(kIdHintMaxJump).arg(highWater).arg(highWater + kIdHintMaxJump);
}

// § 2.3 — the prefix idHighWater() is keyed on. idPrefixFor() takes the place
// of rlResolveCounterPrefix()'s markdown SNIFF step: it is the store's own
// record of the project's prefix, and it is a better answer than re-sniffing
// text. It returns nullopt when the project has no id_prefix row — an absent
// row, explicitly not an error, and a narrower condition than "no id-bearing
// item", since the row is written by raiseIdHighWater() and a project migrated
// in without an allocation ever running has ids and no row.
//
// An EXPLICIT id_prefix argument still wins, because that is what the shipped
// argument is documented to do ("overrides BOTH the prefix sniffed from
// existing IDs and the project-dir default"); on nullopt the whole markdown
// resolution applies unchanged.
QString rcdetail::rlStoreCounterPrefix(RoadmapStore &store, qint64 projectId,
                                    const QString &idPrefixArg,
                                    RoadmapSource::RoadmapText &text,
                                    const QString &callerCanonical,
                                    bool *guessed) {
    if (guessed) *guessed = false;
    if (!idPrefixArg.isEmpty())
        return idPrefixArg;
    // ANTS-5667 INV-9 — from an outer folder declaring `repo_root`, both the
    // declaration and the folder-name default below are the repo root's.
    const QString root = ProjectSettings::repoRootOf(callerCanonical);
    // ANTS-3771 § 2.3 — new step 2, ABOVE the store row. The store row records
    // what THIS STORE has allocated; the declaration records what the PROJECT
    // has decided, and where they disagree the project is right and the row is
    // a stale artefact of a migration. An explicit id_prefix argument still
    // wins (INV-7) — it is documented to override everything.
    QString declared =
        ProjectSettings::idFormatFor(root).prefix;
    if (!declared.isEmpty())
        return declared;
    QString ignored;
    if (const auto pfx = store.idPrefixFor(projectId, &ignored)) {
        if (!pfx->isEmpty())
            return *pfx;
    }
    // ANTS-3863 — the ONE full() below the seam, and it is deliberately here:
    // sniffing the prefix out of the corpus needs every byte, and a migrated
    // project normally has a stored prefix and never reaches this line.
    return rlResolveCounterPrefix(idPrefixArg, text.full(), root, guessed);
}

// ANTS-3771 — see remotecontrol_internal.h for what each of these three owes.
QJsonDocument rcdetail::rlWrappedBlockErr() {
    QJsonObject o;
    o[QStringLiteral("ok")]    = false;
    o[QStringLiteral("code")]  = QStringLiteral("body_match_wrapped_block");
    o[QStringLiteral("error")] = QStringLiteral(
        "roadmap_log: `old_text` spans a hard-wrapped break whose lines are "
        "indented differently \u2014 an aligned or nested block, which "
        "re-flowing would collapse. Amend one line of it, or rewrite the "
        "block so it does not depend on column alignment");
    o[QStringLiteral("hint")]  = QStringLiteral(
        "amend one line of the block, or rewrite it so it does not depend on "
        "column alignment");
    return QJsonDocument(o);
}

RoadmapParse::IdFormat rcdetail::rlDecl(const QString &root) {
    return ProjectSettings::idFormatFor(root);
}

QVector<RoadmapParse::BulletRecord> rcdetail::rlParse(const QString &markdown,
                                                      const QString &root) {
    return RoadmapParse::parseBullets(markdown, rlDecl(root));
}

// parseBulletLines() tags a record pass-headings only on the branch
// detectRoadmapFormat() routes there, so a document the scan calls anything
// else cannot answer true.
bool rcdetail::rlIsPassHeadings(const QString &markdown, const QString &root) {
    return RoadmapParse::detectRoadmapFormat(markdown.split(QLatin1Char('\n')))
               == QLatin1String("pass-headings")
        && rcBulletsArePassHeadings(rlParse(markdown, root));
}

// § 2.3 — see the declaration for the two tests, the two codes, and why this is
// gated on the project having declared.
QString rcdetail::rlDeclaredIdRefusal(const QString &writtenId,
                                      const RoadmapParse::IdFormat &fmt,
                                      QString *code) {
    const auto refuse = [&](const QString &c, const QString &msg) {
        if (code) *code = c;
        return msg;
    };
    if (code) code->clear();
    if (!fmt.isDeclared() || writtenId.isEmpty())
        return QString();

    // Row 1. The universal grammar, spelled from RoadmapParse::idTokenPattern()
    // rather than restated, OR the declared pattern matching the WHOLE token.
    // The declared arm never narrows: it can only accept more.
    static const QRegularExpression kUniversal(
        QStringLiteral("\\A(?:") + RoadmapParse::idTokenPattern() +
        QStringLiteral(")\\z"));
    bool accepted = kUniversal.match(writtenId).hasMatch();
    if (!accepted && !fmt.pattern.isEmpty()) {
        const QRegularExpression declared(
            QLatin1String(RoadmapParse::kIdFormatMatchLimit) +
            QStringLiteral("\\A(?:") + fmt.pattern + QStringLiteral(")\\z"));
        accepted = declared.isValid() && declared.match(writtenId).hasMatch();
    }
    if (!accepted) {
        return refuse(QStringLiteral("bad_id_format"),
            QStringLiteral("id \"%1\" is accepted neither by "
                           "roadmap-format.md § 3.5.1's grammar (a "
                           "letter-bearing prefix, then `-`, then digits) nor "
                           "by this project's declared `id_format.pattern` — "
                           "see .ants/project.json").arg(writtenId));
    }

    // Row 2. The prefix, when one is declared. `pattern` takes no part here:
    // it is authored against a bold lead-in, and running it over a bracket id
    // would reject a conforming ANTS-0042 (§ 2.3).
    if (!fmt.prefix.isEmpty()) {
        const int cut = writtenId.lastIndexOf(QLatin1Char('-'));
        const QString pfx = cut > 0 ? writtenId.left(cut) : writtenId;
        if (pfx != fmt.prefix) {
            return refuse(QStringLiteral("id_format_mismatch"),
                QStringLiteral("id \"%1\" has the prefix \"%2\", but this "
                               "project declares `id_format.prefix` = \"%3\" "
                               "in .ants/project.json").arg(writtenId, pfx, fmt.prefix));
        }
    }
    return QString();
}

// ANTS-4532 — see remotecontrol_internal.h for why this is single-line only
// and why it must run after the trailer guard.
QString rcdetail::rlWrapNote(const QString &note) {
    if (note.contains(QLatin1Char('\n'))) return note;
    // ~70 columns, which is what the corpus around it uses.
    constexpr int kCols = 70;
    const QStringList words = note.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    QStringList lines;
    QString cur;
    for (const QString &w : words) {
        if (!cur.isEmpty() && cur.size() + 1 + w.size() > kCols) {
            lines << cur;
            cur.clear();
        }
        if (!cur.isEmpty()) cur += QLatin1Char(' ');
        cur += w;   // a word longer than the column budget takes its own line
    }
    if (!cur.isEmpty()) lines << cur;
    return lines.join(QLatin1Char('\n'));
}

// ANTS-4079 § 2.5 — the message for a link line in caller text. The rows are
// the truth and the render composes the line, so a hand-written one would be
// overwritten on the next write; op:"link" is where the fact goes.
static QString rlLinkLineShadowMessage(const char *argName) {
    return QStringLiteral(
        "`%1` declares a link line (Splits-from:, Blocked-by:, Duplicate-of: or "
        "Supersedes: followed by ids). Links are relationship rows: write them "
        "with roadmap_log op:\"link\", and the render composes the line. Prose "
        "that is not an id list after the key is not a declaration.")
        .arg(QString::fromLatin1(argName));
}

// ANTS-4549 — caller prose may declare a trailer key only in the shape the
// RENDERER writes one: the label first on its line. Anywhere else the key sits
// in running prose, and reading it as metadata is the defect. Returns true when
// the op must refuse, filling *error with the message.
//
// ANTS-4576 — the text is a `note` (annotate / flip / flip_batch) or an
// amend_body `new_text`, and `argName` says which. Both are prose the caller
// wrote about the item, both land in the body, and § 2.6 re-parses what lands:
// one rule, named in the message for the argument it fired on.
//
// The note is appended to the bullet's body, and § 2.6 then re-derives every
// trailer column from that new body — so a bare `Kind:` mid-sentence is read as
// a declaration and the words after it are written to the column. Reported
// against AI_Prompts/AIPR-0033, where it produced an invalid kind and the
// store's CHECK constraint refused the whole write. That refusal was luck: a
// following word inside the 21 accepted kinds would have SUCCEEDED and silently
// re-kinded the item, and the other four keys have no CHECK at all.
//
// Why POSITION and not the value comparison rlBodyShadows() uses: a note has no
// column argument to compare against, and blanket-refusing every declaration
// would break § 2.6's own reason for existing — an annotate whose note carries
// a `Layman:` line is the only way to fill that column on a migrated item, and
// the render gates on it. The two shapes are distinguishable without asking the
// caller: a deliberate declaration is written as its own line, exactly as the
// render emits it, and prose that happens to name a key is not. Leading
// whitespace is allowed, so a caller indenting their line is not caught out.
//
// Two of the five patterns (`Layman:`, `Evidence:`) are anchored already and
// cannot match mid-line at all, so this never fires on them — that is the
// parser's rule, kept rather than second-guessed: a guard stricter than the
// parser refuses notes that were never at risk.
//
// ANTS-4504's code-span masking is what makes the remedy cheap: a key inside
// backticks declares nothing, so wrapping it is a one-character fix.
bool rcdetail::rlNoteDeclaresTrailer(const QString &note, QString *error,
                                     const char *argName) {
    if (note.isEmpty())
        return false;
    if (RoadmapParse::declaresLinkLine(note)) {   // ANTS-4079 § 2.5
        if (error)
            *error = rlLinkLineShadowMessage(argName);
        return true;
    }
    for (const RlTrailerKey &k : kRlTrailerKeys) {
        const RoadmapParse::TrailerValues tv = RoadmapParse::trailerValuesIn(note);
        const QString fromNote = rlBodyValueFor(tv, k);
        if (fromNote.isEmpty())
            continue;
        const RoadmapParse::TrailerMatch &m = tv.*(k.match);
        if (m.offset < 0 || m.offset > note.size())
            continue;
        // Everything on the line before the VALUE must be the label itself.
        // Computed off the capture rather than off TrailerMatch::anchored,
        // which is false for an indented un-anchored key (`  Kind: fix.`) —
        // the shape a caller writing a declaration by hand actually produces.
        const QString field = QString::fromLatin1(k.field);
        const QString label = field.left(1).toUpper() + field.mid(1);
        const int lineStart = note.lastIndexOf(QLatin1Char('\n'), m.offset) + 1;
        const QString before = note.mid(lineStart, m.offset - lineStart);
        const QRegularExpression labelOnly(
            QStringLiteral("^\\s*(?:\\*\\*)?%1:(?:\\*\\*)?\\s*$").arg(label),
            QRegularExpression::CaseInsensitiveOption);
        if (labelOnly.match(before).hasMatch())
            continue;   // a declaration in the render's own shape — allowed
        // ANTS-5397 — a pass-headings Status line declares its Lanes mid-line
        // by design (`- **Status**: planned (date). Lanes: a, b.`); there the
        // key is the declaration, not prose. Lanes only, on that line only.
        static const QRegularExpression statusLine(
            QStringLiteral("^\\s*- \\*\\*Status\\*\\*:"));
        if (field == QLatin1String("lanes") && statusLine.match(before).hasMatch())
            continue;
        if (!error)
            return true;
        QString quoted = note.mid(lineStart,
                                  (note.indexOf(QLatin1Char('\n'), m.offset) < 0
                                       ? note.size()
                                       : note.indexOf(QLatin1Char('\n'), m.offset))
                                      - lineStart).trimmed();
        if (quoted.size() > 160)
            quoted.truncate(160);
        *error = QStringLiteral(
                     "`%5` names the `%1` trailer key mid-line, so a re-parse "
                     "of the resulting body would read \"%2\" as that column's "
                     "value. `%5` is prose: wrap the key in backticks (`%3:`), "
                     "which declares nothing, or reword the mention. To DECLARE "
                     "the key deliberately, put `%3:` first on its own line, as "
                     "the render writes it. (offending text: %4)")
                     .arg(field, fromNote, label, quoted,
                          QString::fromLatin1(argName));
        return true;
    }
    return false;
}

void rcdetail::rlAddWarning(QJsonObject &env, const QJsonObject &warn) {
    QJsonArray arr = env.value(QStringLiteral("warnings")).toArray();
    arr.append(warn);
    env[QStringLiteral("warnings")] = arr;
}

QJsonObject rcdetail::rlEvidenceAdvisory(const QStringList &notPathShaped) {
    if (notPathShaped.isEmpty()) return {};
    QJsonArray vals;
    for (const QString &e : notPathShaped) vals.append(e);
    QJsonObject warn;
    warn[QStringLiteral("code")] = QStringLiteral("evidence_not_path_shaped");
    warn[QStringLiteral("message")] = QStringLiteral(
        "roadmap-format 3.5 defines every Evidence: element as a path, and the "
        "field is split on commas — so prose written here is stored as several "
        "fragments rather than as the sentence you wrote. Move the explanation "
        "into the body and leave Evidence: for paths.");
    warn[QStringLiteral("elements")] = vals;
    return warn;
}

QJsonObject rcdetail::rlReviewKindAdvisory(const QString &kind) {
    if (!RoadmapParse::isRetiredReviewKind(kind)) return {};
    QJsonObject warn;
    warn[QStringLiteral("code")] = QStringLiteral("kind_ignores_review_provenance");
    warn[QStringLiteral("message")] = QStringLiteral(
        "roadmap-format.md 3.5.3: Source: says an item came from a review, so "
        "a finding takes its natural kind, `fix` for a fix. `review-fix` and "
        "`audit-fix` stay valid on old items. Written as given.");
    warn[QStringLiteral("suggested_kind")] = QStringLiteral("fix");
    return warn;
}

QJsonObject rcdetail::rlSourceAdvisory(const QString &source) {
    const RoadmapParse::SourceOrigin origin = RoadmapParse::sourceOrigin(source);
    QJsonObject warn;
    if (origin.exactAlias) {
        warn[QStringLiteral("code")] = QStringLiteral("source_normalized");
        warn[QStringLiteral("message")] = QStringLiteral(
            "`source` used an old name for a review; it was written under the "
            "current one (roadmap-format.md 3.5.3)");
        warn[QStringLiteral("from")] = source;
        warn[QStringLiteral("to")]   = RoadmapParse::correctedSource(source);
    } else if (origin.unrecognised) {
        warn[QStringLiteral("code")] = QStringLiteral("unknown_review_source");
        warn[QStringLiteral("message")] = QStringLiteral(
            "`source` looks like a review but is not a name roadmap-format.md "
            "3.5.3 lists; written as given. Use one of `known`, or "
            "review-external-<who>, with the date after it.");
        warn[QStringLiteral("source")]      = source;
        warn[QStringLiteral("from_review")] = origin.fromReview;
        warn[QStringLiteral("known")] =
            QJsonArray::fromStringList(RoadmapParse::canonicalReviewSources());
    }
    return warn;
}

QJsonArray rcdetail::rlCorrectBulletSource(QJsonObject &bullet) {
    QJsonArray warnings;
    const QString source = bullet.value(QStringLiteral("source")).toString();
    if (const QJsonObject warn = rlSourceAdvisory(source); !warn.isEmpty())
        warnings.append(warn);
    const QString fixed = RoadmapParse::correctedSource(source);
    if (fixed != source)
        bullet[QStringLiteral("source")] = fixed;

    // The body's own `Source:` line too: a body that disagrees with the
    // argument is refused, and the caller wrote the two alike. A mention inside
    // a sentence is prose and stays. Only the name is replaced, so a value that
    // wraps keeps its line breaks.
    QString body = bullet.value(QStringLiteral("body")).toString();
    const RoadmapParse::TrailerMatch m = RoadmapParse::trailerValuesIn(body).source;
    const RoadmapParse::SourceOrigin origin = RoadmapParse::sourceOrigin(m.value);
    if (m.anchored && origin.exactAlias) {
        body.replace(m.offset, origin.name.size(), origin.canonical);
        bullet[QStringLiteral("body")] = body;
        QJsonObject warn = rlSourceAdvisory(m.value);
        warn[QStringLiteral("in")] = QStringLiteral("body");
        warnings.append(warn);
    }
    return warnings;
}

void rcdetail::rlAddWarningsById(QJsonObject &env,
                                 const QVector<QPair<QString, QJsonObject>> &byId) {
    QVector<QJsonObject> distinct;
    QVector<QJsonArray>  ids;
    for (const auto &[id, warn] : byId) {
        if (warn.isEmpty()) continue;
        qsizetype at = distinct.indexOf(warn);
        if (at < 0) {
            at = distinct.size();
            distinct.append(warn);
            ids.append(QJsonArray());
        }
        ids[at].append(id);
    }
    for (qsizetype i = 0; i < distinct.size(); ++i) {
        distinct[i][QStringLiteral("bullets")] = ids.at(i);
        rlAddWarning(env, distinct.at(i));
    }
}

int rcdetail::rlFieldCap(const QString &field) {
    if (field == QLatin1String("source")) return 200;
    if (field == QLatin1String("priority_reason")) return 300;
    if (field == QLatin1String("layman")) return 1000;
    if (field == QLatin1String("headline") || field == QLatin1String("lanes")
        || field == QLatin1String("evidence"))
        return 500;
    return 0;
}

QString rcdetail::rlFieldOverCap(const QString &field, const QString &value) {
    const int cap = rlFieldCap(field);
    const qsizetype size = rcSanitizeBulletField(value, 0).size();
    if (cap == 0 || size <= cap) return {};
    const bool isList = field == QLatin1String("lanes") || field == QLatin1String("evidence");
    return QStringLiteral("%1 is %2 characters, over the %3 cap. Shorten it, or put "
                          "the detail in the body")
        .arg(isList ? QStringLiteral("one `%1` element").arg(field)
                    : QStringLiteral("`%1`").arg(field))
        .arg(size).arg(cap);
}

QString rcdetail::rlBulletFieldOverCap(const QJsonObject &bullet) {
    for (const char *name : {"headline", "layman", "source", "lanes", "evidence"}) {
        const QString field = QLatin1String(name);
        const QJsonValue v = bullet.value(field);
        const QJsonArray values = v.isArray() ? v.toArray() : QJsonArray{v};
        for (const QJsonValue &one : values)
            if (const QString why = rlFieldOverCap(field, one.toString()); !why.isEmpty())
                return why;
    }
    return {};
}

QStringList rcdetail::rlSanitisedListArg(const QJsonArray &elements) {
    QStringList out;
    for (const auto &v : elements) {
        QString p = rcSanitizeBulletField(v.toString(), rlFieldCap(QStringLiteral("evidence")));
        p.replace(QChar('\n'), QChar(' '));
        p.replace(QChar(','), QChar(' '));
        p = p.trimmed();
        if (!p.isEmpty()) out.append(p);
    }
    return out;
}

QJsonObject rcdetail::rlEvidenceAdvisoryForReq(const QJsonObject &bulletReq) {
    // Sanitised as the render sanitises it, so the advisory judges the
    // element that will actually be stored — the comma fold in particular
    // turns one prose sentence into one ugly element rather than several.
    QStringList bad;
    for (const QString &p :
         rlSanitisedListArg(bulletReq.value(QStringLiteral("evidence")).toArray()))
        if (!rlEvidenceLooksLikePath(p)) bad << p;
    return rlEvidenceAdvisory(bad);
}

bool rcdetail::rlEvidenceLooksLikePath(const QString &element) {
    if (element.contains(QLatin1Char('/')) || element.contains(QLatin1Char('\\')))
        return true;
    // A filename-style extension: a dot followed by a short alphanumeric run at
    // the very end. Keeps `shot.png` at the repo root, which carries no
    // separator and is legitimate evidence.
    static const QRegularExpression ext(QStringLiteral("\\.[A-Za-z0-9]{1,8}$"));
    return ext.match(element).hasMatch();
}

// § 2.5 and § 2.6 for the two ops that carry column arguments — `append` and
// `append_batch` — filling one item's `body`, its five trailer columns and the
// provenance for both. Shared because `append_batch` must run it inside its
// per-bullet validation loop (a body_shadowed refusal is per BULLET, § 2.5, and
// has to happen before ids are assigned or the accepted bullets' ids would not
// be contiguous — § 2.3) while `append` runs it once.
//
// The order is per KEY and not per op. A key the request SUPPLIES is the
// caller's, is written as given, and is shadow-checked against the body
// arriving in the same request. A key the request OMITS is derived from that
// body and is never shadow-checked — it came from the body, so the body cannot
// contradict it. That is also what lets a caller create an item whose `Layman:`
// line lives in the body without repeating it as an argument.
//
// Returns false with *error set on a body_shadowed refusal.
bool rcdetail::rlFillItemBody(const QJsonObject &bulletReq,
                           RoadmapStore::ItemWrite &w,
                           QStringList &scrubbedNames, QString *error,
                           int *unnamedRemovals,
                           QStringList *evidenceNotPathShaped,
                           QStringList *removedFragments) {
    // Scrubbed exactly as formatRoadmapBullet() scrubs it on the markdown path.
    QString body = bulletReq.value(QStringLiteral("body")).toString();
    rcScrubLeakedToolXml(body, scrubbedNames, unnamedRemovals,
                         removedFragments);   // ANTS-4938
    if (RoadmapParse::declaresLinkLine(body)) {   // ANTS-4079 § 2.5
        if (error)
            *error = rlLinkLineShadowMessage("body");
        return false;
    }
    const RoadmapParse::TrailerValues tv = RoadmapParse::trailerValuesIn(body);
    w.body = body;

    QJsonObject provenance = w.provenance;
    for (const RlTrailerKey &k : kRlTrailerKeys) {
        const QString field = QString::fromLatin1(k.field);
        QString     scalar;
        QStringList list;
        if (k.list) {
            // lanes / evidence. Each element gets the same sanitising the
            // render applies to `evidence`, so the column holds what a one-line
            // trailer could carry. ANTS-6641 — `lanes` too: stored raw, a
            // newline in one published an extra line in ROADMAP.md.
            list = rlSanitisedListArg(bulletReq.value(field).toArray());
        } else {
            // kind is enum-checked by the caller and written verbatim; source
            // and layman take the same caps the render applies.
            const QString v = bulletReq.value(field).toString();
            if (!v.isEmpty())
                scalar = (field == QLatin1String("kind"))
                             ? v
                             : rcSanitizeBulletField(v, rlFieldCap(field));
            // ANTS-4955 — the column holds a Layman value without its stop.
            if (field == QLatin1String("layman"))
                scalar = RoadmapRender::laymanForStore(scalar);
        }

        const bool given = k.list ? !list.isEmpty() : !scalar.isEmpty();
        if (given) {
            const QString stored = k.list ? rlJsonArrayText(list) : scalar;
            if (rlBodyShadows(tv, body, k, stored, error))
                return false;
        } else {
            scalar = (tv.*(k.match)).value;
            if (k.list) list = tv.*(k.list);
        }
        if (k.colList) w.*(k.colList) = list;
        else           w.*(k.col)     = scalar;
        // ANTS-4527 — report, never refuse. Checked on the FINAL list, so it
        // covers both the `evidence` argument and the fallback to a body's own
        // `Evidence:` line.
        if (evidenceNotPathShaped && field == QLatin1String("evidence"))
            for (const QString &e : list)
                if (!rlEvidenceLooksLikePath(e))
                    evidenceNotPathShaped->append(e);
        if (!(k.list ? list.isEmpty() : scalar.isEmpty()))
            provenance.insert(field, QStringLiteral("asserted"));
    }
    if (!body.isEmpty())
        provenance.insert(QStringLiteral("body"), QStringLiteral("asserted"));
    // ANTS-8039 — checked by rlTakeBulletPriority(), which took any
    // `Priority:` line out of the body too.
    if (const int band = bulletReq.value(QStringLiteral("priority")).toInt()) {
        RoadmapStore::setPriorityOf(
            w, {band, bulletReq.value(QStringLiteral("priority_reason")).toString()});
        provenance.insert(QStringLiteral("priority"), QStringLiteral("asserted"));
    }
    w.provenance = std::move(provenance);
    return true;
}
