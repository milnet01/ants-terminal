// ANTS-3761 — the roadmap export. Spec §§ 2.3–2.6.
#include "roadmapexport.h"
#include "roadmapparse.h"

#include "configbackup.h"   // ConfigWriteLock (§ 2.6 — reused, not re-invented)
#include "jsoncanonical.h"
#include "roadmapstore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QSqlError>
#include <QSqlQuery>
#include <QTextStream>
#include <QVariant>

#include <algorithm>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <utility>

// ANTS-3819 — the export's route to the store's private raw handle. The
// export / import pair is the store's rebuild path, so it is the one
// production caller trusted with it (see RoadmapStore::db()).
struct RoadmapExport::StoreHandle {
    static QSqlDatabase &db(RoadmapStore &store) { return store.db(); }
};

namespace {

// The item columns held as JSON text, in the column order both the export's
// SELECT and the rebuild's INSERT list them.
constexpr const char *kJsonCols[] = {"lanes", "evidence", "extras", "provenance"};

// Every string comparison in § 2.4 and § 2.5 is UTF-16 code-unit order, which
// is exactly QString::compare — never localeAwareCompare, which varies with
// LC_COLLATE and would make the export machine-dependent. Named so the
// intent survives a reader who knows only that both compile.
inline int cmpCodeUnit(const QString &a, const QString &b) { return a.compare(b); }

bool fail(QString *error, const QString &msg) {
    if (error)
        *error = msg;
    return false;
}

bool failQuery(QString *error, const QSqlQuery &q) {
    return fail(error, QStringLiteral("%1 [%2]").arg(q.lastError().text(), q.lastQuery()));
}

// ---------------------------------------------------------------------------
// Emission

bool emitLine(QIODevice *out, const QJsonObject &o, QString *error) {
    QByteArray line;
    if (!JsonCanonical::serialise(o, &line, error))
        return false;
    // § 2.4 — '\n' after every line, the final one included. No BOM: the file
    // opens with '{' and JCS mandates UTF-8 without saying anything about a
    // mark, so this spec forbids one.
    line.append('\n');
    if (out->write(line) != line.size())
        return fail(error, QStringLiteral("export write failed: %1").arg(out->errorString()));
    return true;
}

// A JSON column (lanes / evidence / extras / provenance / a table payload) is
// STORED canonical by ANTS-3756 § 2.3, so this parse-and-re-serialise is an
// identity — the export copies those bytes rather than transforming them, and
// a column that fails to parse is a row that cannot be serialised (§ 2.4:
// abort and report, never a partial file).
bool jsonColumn(const QString &text, const char *what, QJsonValue *v, QString *error) {
    QJsonParseError pe{};
    const QJsonDocument d = QJsonDocument::fromJson(text.toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError)
        return fail(error, QStringLiteral("%1 is not valid JSON: %2")
                               .arg(QLatin1String(what), pe.errorString()));
    if (d.isArray())
        *v = d.array();
    else if (d.isObject())
        *v = d.object();
    else
        return fail(error, QStringLiteral("%1 is neither an object nor an array")
                               .arg(QLatin1String(what)));
    return true;
}

// ANTS-4908 § 2.2 — a Colony claim is a fact about running sessions on this
// machine: no export carries it and no rebuild takes one in.
QJsonValue withoutColony(const char *column, const QJsonValue &v) {
    if (QLatin1String(column) != QLatin1String("extras") || !v.isObject())
        return v;
    QJsonObject o = v.toObject();
    o.remove(QLatin1String(RoadmapStore::kColonyKey));
    return o;
}

// Insert only when the column holds a value. § 2.4's per-field table: absence
// is omission, and an empty string is a VALUE that gets emitted.
void insertIfPresent(QJsonObject *o, const char *key, const QVariant &v) {
    if (!v.isNull())
        o->insert(QLatin1String(key), v.toString());
}

// ---------------------------------------------------------------------------
// § 2.5 — the id sort

// One maximal run. `numeric` runs hold ASCII digits with leading zeros already
// stripped, so two of them compare by length and then bytewise, which is exact
// numeric ordering with no width limit to overflow.
struct Seg {
    bool numeric = false;
    QString text;
};

struct SortKey {
    QList<Seg> segs;
    QString rawId;          // rule 5's tie-break — the id as authored
    bool quarantined = false;
};

SortKey buildSortKey(const QString &idFold, const QString &rawId, bool quarantined) {
    SortKey k;
    k.rawId = rawId;
    k.quarantined = quarantined;
    // Rule 6 — only `quarantined` ids skip the tuple and sort last among
    // themselves by raw id. `synthesised` ids use the tuple like any other:
    // a synthesised PASS-43-5-B is a real id, and burying it with the junk
    // would bury 144 live items.
    if (quarantined)
        return k;

    // Rule 1 — remove separators BEFORE splitting, which is the whole rule.
    // Splitting on them instead yields (3,"d","e",7) for 3d_e-0007 against
    // (3,"de",7) for 3de-0007, so the two sort differently — the exact outcome
    // the rule exists to prevent.
    QString s;
    s.reserve(idFold.size());
    for (const QChar c : idFold)
        if (c != u'-' && c != u'_')
            s.append(c);

    // ASCII digits, not QChar::isDigit(): isDigit() accepts every Unicode Nd
    // character, and the zero-strip and length compare below both assume
    // ASCII. Ids are ASCII by roadmap-format.md § 3.5.1's grammar, and one
    // that is not is quarantined above.
    const auto isAsciiDigit = [](QChar c) { return c >= u'0' && c <= u'9'; };
    qsizetype i = 0;
    while (i < s.size()) {
        const bool numeric = isAsciiDigit(s.at(i));
        qsizetype j = i;
        while (j < s.size() && isAsciiDigit(s.at(j)) == numeric)
            ++j;
        QString run = s.mid(i, j - i);
        if (numeric) {
            qsizetype z = 0;
            while (z + 1 < run.size() && run.at(z) == u'0')
                ++z;
            run = run.mid(z);
        }
        k.segs.append({numeric, run});
        i = j;
    }
    return k;
}

int cmpSeg(const Seg &a, const Seg &b) {
    // Rule 3 — numeric before alphabetic where the types differ. Not cosmetic:
    // 3D_E is a live prefix, so real ids begin with runs of both types and
    // without this the sort is undefined between two projects.
    if (a.numeric != b.numeric)
        return a.numeric ? -1 : 1;
    if (a.numeric && a.text.size() != b.text.size())
        return a.text.size() < b.text.size() ? -1 : 1;
    return cmpCodeUnit(a.text, b.text);
}

bool lessSortKey(const SortKey &a, const SortKey &b) {
    if (a.quarantined != b.quarantined)
        return !a.quarantined;                       // rule 6
    if (a.quarantined)
        return cmpCodeUnit(a.rawId, b.rawId) < 0;
    const qsizetype n = std::min(a.segs.size(), b.segs.size());
    for (qsizetype i = 0; i < n; ++i)
        if (const int c = cmpSeg(a.segs.at(i), b.segs.at(i)))
            return c < 0;
    if (a.segs.size() != b.segs.size())
        return a.segs.size() < b.segs.size();        // rule 4
    // Rule 5 — required, not defensive: zero-padding is write-side only, so
    // CL-9 and CL-0009 fold to the identical tuple and the sort would
    // otherwise be non-total, making INV-1 fail intermittently.
    return cmpCodeUnit(a.rawId, b.rawId) < 0;
}

// ---------------------------------------------------------------------------
// Row shapes the writer holds in memory. Every one of these is a KEY plus a
// short scalar: what INV-12 rules out is holding the two unbounded columns —
// `item.body` and the `history` table — and both are read one row at a time.

struct SectionRef {
    qint64 id = 0;
    QString slug;
    int depth = 0;
};

struct ItemRef {
    qint64 pk = 0;
    QString idFold;
};

struct RelRow {
    QString type, src, a, b;   // a/b: dst | (dst_project, dst) | dst_path
};

struct TripleRow {
    QString a, b, c;
};

// ---------------------------------------------------------------------------

bool loadSections(QSqlDatabase &db, qint64 projectId, QList<SectionRef> *emitOrder,
                  QList<SectionRef> *slugOrder, QHash<qint64, QString> *slugOf,
                  QString *error) {
    QSqlQuery q(db);
    q.prepare(QStringLiteral("SELECT section_id, slug, parent_id FROM section "
                             "WHERE project_id = ?"));
    q.addBindValue(projectId);
    if (!q.exec())
        return failQuery(error, q);

    QHash<qint64, qint64> parentOf;   // absent => root
    QList<SectionRef> rows;
    while (q.next()) {
        const qint64 id = q.value(0).toLongLong();
        rows.append({id, q.value(1).toString(), 0});
        slugOf->insert(id, q.value(1).toString());
        if (!q.value(2).isNull())
            parentOf.insert(id, q.value(2).toLongLong());
    }

    // Depth is what turns "parents before children" into a sort KEY rather
    // than a constraint — see § 2.4. Walked from parent_id rather than read
    // from `level`, which is the markdown heading level and may skip (## then
    // ####). The bound is the row count: nothing in the schema forbids a
    // parent cycle, and an unbounded walk would hang instead of reporting.
    for (SectionRef &r : rows) {
        qint64 cur = r.id;
        int depth = 0;
        while (parentOf.contains(cur)) {
            if (++depth > rows.size())
                return fail(error, QStringLiteral("section parent cycle at slug '%1'").arg(r.slug));
            cur = parentOf.value(cur);
        }
        r.depth = depth;
    }

    *emitOrder = rows;
    std::sort(emitOrder->begin(), emitOrder->end(), [](const SectionRef &a, const SectionRef &b) {
        if (a.depth != b.depth)
            return a.depth < b.depth;
        return cmpCodeUnit(a.slug, b.slug) < 0;
    });

    // § 2.4 gives `element` a DIFFERENT section ordering — plain slug code-unit
    // order, with no parents-first term. Two orders, deliberately.
    *slugOrder = std::move(rows);
    std::sort(slugOrder->begin(), slugOrder->end(), [](const SectionRef &a, const SectionRef &b) {
        return cmpCodeUnit(a.slug, b.slug) < 0;
    });
    return true;
}

bool loadItems(QSqlDatabase &db, qint64 projectId, QList<ItemRef> *sortOrder,
               QList<ItemRef> *foldOrder, QString *error) {
    QSqlQuery q(db);
    q.prepare(QStringLiteral("SELECT item_pk, id, id_fold, id_origin FROM item "
                             "WHERE project_id = ?"));
    q.addBindValue(projectId);
    if (!q.exec())
        return failQuery(error, q);

    QList<QPair<SortKey, ItemRef>> keyed;
    while (q.next()) {
        ItemRef r{q.value(0).toLongLong(), q.value(2).toString()};
        keyed.append({buildSortKey(r.idFold, q.value(1).toString(),
                                   q.value(3).toString() == QLatin1String("quarantined")),
                      r});
    }
    std::sort(keyed.begin(), keyed.end(),
              [](const auto &a, const auto &b) { return lessSortKey(a.first, b.first); });

    sortOrder->clear();
    for (const auto &kv : keyed)
        sortOrder->append(kv.second);

    // `history`, `feedback_ref` and item-anchored `citation` all key on the
    // folded id in code-unit order, which is NOT § 2.5's tuple order. Two
    // orderings of the same small list, held so those three can stream.
    *foldOrder = *sortOrder;
    std::sort(foldOrder->begin(), foldOrder->end(),
              [](const ItemRef &a, const ItemRef &b) { return cmpCodeUnit(a.idFold, b.idFold) < 0; });
    return true;
}

// The months ("2026-12") in which the project's items changed, oldest first.
bool loadHistoryMonths(QSqlDatabase &db, qint64 projectId, QJsonArray *months, QString *error) {
    QSqlQuery q(db);
    q.prepare(QStringLiteral("SELECT DISTINCT substr(h.changed_at, 1, 7) FROM history h "
                             "JOIN item i ON i.item_pk = h.item_pk "
                             "WHERE i.project_id = ? ORDER BY 1"));
    q.addBindValue(projectId);
    if (!q.exec())
        return failQuery(error, q);
    while (q.next())
        months->append(q.value(0).toString());
    return true;
}

// ANTS-3758 INV-11 — refitted onto RoadmapStore::readProjectBySlug(). This is
// the call site that made the slug-keyed overload necessary: it resolves by
// export_slug and OBTAINS project_id, so a projectId-only reader could not have
// served it.
// `splitHistory` lists the months whose history is in files of their own.
bool writeMeta(RoadmapStore &store, const QString &slug, bool splitHistory, QIODevice *out,
               qint64 *projectId, QString *legendText, QString *error) {
    const auto p = store.readProjectBySlug(slug, error);
    if (!p) {
        // nullopt is both "absent row" and "query failed"; the reader sets
        // *error only in the latter, so an untouched error means absent.
        if (error && error->isEmpty())
            *error = QStringLiteral("no project with export_slug '%1'").arg(slug);
        return false;
    }

    *projectId = p->projectId;
    *legendText = p->legendText;

    QJsonArray months;
    if (splitHistory
        && !loadHistoryMonths(RoadmapExport::StoreHandle::db(store), p->projectId, &months, error))
        return false;

    QJsonObject o;
    o.insert(QStringLiteral("t"), QStringLiteral("meta"));
    o.insert(QStringLiteral("schema"), months.isEmpty()
                                           ? RoadmapExport::kExportSchemaVersion
                                           : RoadmapExport::kSplitExportSchemaVersion);
    if (!months.isEmpty())
        o.insert(QStringLiteral("history"), months);
    o.insert(QStringLiteral("project"), slug);
    o.insert(QStringLiteral("name"), p->name);
    // § 2.3 — no export timestamp. A date inside a byte-identity contract
    // defeats it: two exports of an unchanged store would differ across
    // midnight and every regeneration would churn the committed file.
    return emitLine(out, o, error);
}

bool writeIdPrefixes(QSqlDatabase &db, qint64 projectId, QIODevice *out, QString *error) {
    QSqlQuery q(db);
    q.prepare(QStringLiteral("SELECT prefix, high_water FROM id_prefix WHERE project_id = ?"));
    q.addBindValue(projectId);
    if (!q.exec())
        return failQuery(error, q);

    QList<QPair<QString, qint64>> rows;
    while (q.next())
        rows.append({q.value(0).toString(), q.value(1).toLongLong()});
    std::sort(rows.begin(), rows.end(),
              [](const auto &a, const auto &b) { return cmpCodeUnit(a.first, b.first) < 0; });

    for (const auto &r : rows) {
        QJsonObject o;
        o.insert(QStringLiteral("t"), QStringLiteral("id_prefix"));
        o.insert(QStringLiteral("prefix"), r.first);
        o.insert(QStringLiteral("high_water"), double(r.second));
        if (!emitLine(out, o, error))
            return false;
    }
    return true;
}

bool writeLegend(const QString &legendText, QIODevice *out, QString *error) {
    QJsonValue v;
    if (!jsonColumn(legendText, "project.legend", &v, error))
        return false;
    const QJsonObject legend = v.toObject();
    // § 2.4 — a project with no legend emits ZERO legend lines; the rebuild
    // restores {}, which is the store's default. Records follow § 7.3's
    // DECLARED status order (RoadmapParse::kStatuses), which § 2.4 pins here
    // in place of the alphabetical order the other rows use.
    int emitted = 0;
    for (const RoadmapParse::LifecycleStatus &st : RoadmapParse::kStatuses) {
        const QString key = QLatin1String(st.word);
        if (!legend.contains(key))
            continue;
        QJsonObject o;
        o.insert(QStringLiteral("t"), QStringLiteral("legend"));
        o.insert(QStringLiteral("status"), key);
        o.insert(QStringLiteral("wording"), legend.value(key).toString());
        if (!emitLine(out, o, error))
            return false;
        ++emitted;
    }
    // A key outside § 7.3's enum has no position in the declared order, so
    // there is no rule that would emit it — and silently dropping it would
    // lose a store row. § 2.4's "when a row cannot be serialised": abort.
    if (emitted != legend.size())
        return fail(error, QStringLiteral("project.legend holds a key outside the § 7.3 status enum"));
    return true;
}

bool writeSections(QSqlDatabase &db, const QList<SectionRef> &order,
                   const QHash<qint64, QString> &slugOf, QIODevice *out, QString *error) {
    QSqlQuery q(db);
    q.prepare(QStringLiteral("SELECT title, level, intro, parent_id, position, source_path "
                             "FROM section WHERE section_id = ?"));
    for (const SectionRef &s : order) {
        q.addBindValue(s.id);
        if (!q.exec() || !q.next())
            return failQuery(error, q);

        QJsonObject o;
        o.insert(QStringLiteral("t"), QStringLiteral("section"));
        o.insert(QStringLiteral("slug"), s.slug);
        o.insert(QStringLiteral("title"), q.value(0).toString());
        o.insert(QStringLiteral("level"), q.value(1).toInt());
        // parent and intro are the "always emitted, as null" row of § 2.4.
        o.insert(QStringLiteral("parent"), q.value(3).isNull()
                                               ? QJsonValue()
                                               : QJsonValue(slugOf.value(q.value(3).toLongLong())));
        o.insert(QStringLiteral("intro"),
                 q.value(2).isNull() ? QJsonValue() : QJsonValue(q.value(2).toString()));
        // ANTS-3796 § 2.4 — position is NOT NULL, so it has no absent state and
        // is always emitted. `source` is always emitted AS NULL when unset: the
        // NULL / '' distinction is load-bearing (ANTS-3782 § 2.3), so it joins
        // parent and intro above rather than the omitted-when-absent group. The
        // key drops the _path suffix the way `parent` drops _id; it does not
        // collide with item.source, a different record type.
        o.insert(QStringLiteral("position"), q.value(4).toInt());
        o.insert(QStringLiteral("source"),
                 q.value(5).isNull() ? QJsonValue() : QJsonValue(q.value(5).toString()));
        if (!emitLine(out, o, error))
            return false;
    }
    return true;
}

bool writeItems(QSqlDatabase &db, const QList<ItemRef> &order, QIODevice *out, QString *error) {
    QSqlQuery q(db);
    q.setForwardOnly(true);
    // The index of `lanes`, the first of the kJsonCols, which come last: a
    // column added ahead of them moves this.
    constexpr int kFirstJsonCol = 15;
    q.prepare(QStringLiteral(
        "SELECT id, id_origin, status, headline, layman, kind, source, priority, visibility, "
        "milestone, resolution, body, created, last_modified, shipped, "
        "lanes, evidence, extras, provenance FROM item WHERE item_pk = ?"));

    for (const ItemRef &it : order) {
        q.addBindValue(it.pk);
        if (!q.exec() || !q.next())
            return failQuery(error, q);

        QJsonObject o;
        o.insert(QStringLiteral("t"), QStringLiteral("item"));
        // The AUTHORED spelling declares the item; every reference to it
        // elsewhere carries the fold (§ 2.3). id_fold is never a field.
        o.insert(QStringLiteral("id"), q.value(0).toString());
        o.insert(QStringLiteral("id_origin"), q.value(1).toString());
        o.insert(QStringLiteral("status"), q.value(2).toString());
        o.insert(QStringLiteral("headline"), q.value(3).toString());
        insertIfPresent(&o, "layman", q.value(4));
        o.insert(QStringLiteral("kind"), q.value(5).toString());
        // NOT NULL in the store, so never absent — § 2.4 lists it explicitly
        // because an earlier draft filed it under "omitted", a state the
        // column cannot produce.
        o.insert(QStringLiteral("source"), q.value(6).toString());
        if (!q.value(7).isNull())
            o.insert(QStringLiteral("priority"), q.value(7).toInt());
        o.insert(QStringLiteral("visibility"), q.value(8).toString());
        o.insert(QStringLiteral("milestone"),
                 q.value(9).isNull() ? QJsonValue() : QJsonValue(q.value(9).toString()));
        insertIfPresent(&o, "resolution", q.value(10));
        insertIfPresent(&o, "body", q.value(11));
        insertIfPresent(&o, "created", q.value(12));
        insertIfPresent(&o, "last_modified", q.value(13));
        insertIfPresent(&o, "shipped", q.value(14));

        for (int i = 0; i < int(std::size(kJsonCols)); ++i) {
            QJsonValue v;
            if (!jsonColumn(q.value(kFirstJsonCol + i).toString(), kJsonCols[i], &v, error))
                return false;
            o.insert(QLatin1String(kJsonCols[i]), withoutColony(kJsonCols[i], v));
        }
        // No `section` key: an item's filing is its element row, and a second
        // copy here would be the encoding ANTS-3756 § 2.3 removed.
        if (!emitLine(out, o, error))
            return false;
    }
    return true;
}

// ANTS-3758 INV-11 — refitted off its own LEFT JOIN and onto
// RoadmapStore::listElements(). The query this used to run is now that reader's,
// so the render and the export cannot drift on element ordering.
bool writeElements(RoadmapStore &store, const QList<SectionRef> &slugOrder, QIODevice *out,
                   QString *error) {
    for (const SectionRef &s : slugOrder) {
        const auto rows = store.listElements(s.id, error);
        if (!rows)
            return false;
        for (const RoadmapStore::ElementRow &e : *rows) {
            QJsonObject o;
            o.insert(QStringLiteral("t"), QStringLiteral("element"));
            o.insert(QStringLiteral("section"), s.slug);
            o.insert(QStringLiteral("position"), e.position);
            o.insert(QStringLiteral("kind"), e.kind);
            if (e.kind == QLatin1String("item")) {
                o.insert(QStringLiteral("ref"), e.itemIdFold);
            } else if (e.kind == QLatin1String("table")) {
                QJsonValue v;
                if (!jsonColumn(e.payload.value_or(QString()), "element.payload", &v, error))
                    return false;
                o.insert(QStringLiteral("payload"), v);
            } else {
                // Narration prose is stored as the author's text and emitted
                // as a JSON string, which JCS then escapes like any other
                // (ANTS-3756 § 2.3 — canonicalising prose as JSON is undefined,
                // not merely wasteful). value_or preserves the old
                // QVariant::toString() behaviour on a NULL payload: empty.
                o.insert(QStringLiteral("payload"), e.payload.value_or(QString()));
            }
            if (!emitLine(out, o, error))
                return false;
        }
    }
    return true;
}

// The three `rel` partitions and the two `citation` partitions are read whole
// and sorted here rather than by SQLite, because SQLite's BINARY collation is
// UTF-8 byte order and § 2.4 pins UTF-16 code-unit order — the two disagree on
// any key holding a supplementary-plane character. Each row is a handful of
// short keys, so the memory is a few hundred bytes per relationship; the two
// columns INV-12 is actually about, `item.body` and `history`, stream.
bool writeRelationships(QSqlDatabase &db, qint64 projectId, QIODevice *out, QString *error) {
    struct Partition {
        const char *where;
        const char *select;
        bool crossProject;
        bool document;
    };
    // § 2.4 — same-project item targets, then cross-project, then document.
    // Partitioning BEFORE sorting is what makes the order total: on a document
    // target `dst` is absent, and nothing defines how an absent member
    // collates against a present one.
    static const Partition kPartitions[] = {
        {"r.dst_pk IS NOT NULL", "d.id_fold, ''", false, false},
        {"r.dst_project IS NOT NULL", "r.dst_project, r.dst_id_fold", true, false},
        {"r.dst_path IS NOT NULL", "r.dst_path, ''", false, true},
    };

    for (const Partition &p : kPartitions) {
        QSqlQuery q(db);
        q.prepare(QStringLiteral("SELECT r.type, s.id_fold, %1 FROM relationship r "
                                 "JOIN item s ON s.item_pk = r.src_pk "
                                 "LEFT JOIN item d ON d.item_pk = r.dst_pk "
                                 "WHERE s.project_id = ? AND %2")
                      .arg(QLatin1String(p.select), QLatin1String(p.where)));
        q.addBindValue(projectId);
        if (!q.exec())
            return failQuery(error, q);

        QList<RelRow> rows;
        while (q.next())
            rows.append({q.value(0).toString(), q.value(1).toString(), q.value(2).toString(),
                         q.value(3).toString()});
        std::sort(rows.begin(), rows.end(), [](const RelRow &x, const RelRow &y) {
            if (const int c = cmpCodeUnit(x.type, y.type))
                return c < 0;
            if (const int c = cmpCodeUnit(x.src, y.src))
                return c < 0;
            if (const int c = cmpCodeUnit(x.a, y.a))
                return c < 0;
            return cmpCodeUnit(x.b, y.b) < 0;
        });

        for (const RelRow &r : rows) {
            QJsonObject o;
            o.insert(QStringLiteral("t"), QStringLiteral("rel"));
            o.insert(QStringLiteral("type"), r.type);
            o.insert(QStringLiteral("src"), r.src);
            if (p.document) {
                o.insert(QStringLiteral("dst_path"), r.a);
            } else if (p.crossProject) {
                // The SOURCE project's file carries a cross-project edge, with
                // dst_project naming the far side (§ 2.3). A rebuild that
                // cannot see that project keeps the edge unresolved.
                o.insert(QStringLiteral("dst_project"), r.a);
                o.insert(QStringLiteral("dst"), r.b);
            } else {
                o.insert(QStringLiteral("dst"), r.a);
            }
            if (!emitLine(out, o, error))
                return false;
        }
    }
    return true;
}

bool writeCitations(QSqlDatabase &db, qint64 projectId, const QString &slug, QIODevice *out,
                    QString *error) {
    // Item-anchored rows before doc-anchored rows (§ 2.4).
    for (int pass = 0; pass < 2; ++pass) {
        const bool byItem = pass == 0;
        QSqlQuery q(db);
        q.prepare(byItem
                      ? QStringLiteral("SELECT i.id_fold, c.target_file, c.symbol FROM citation c "
                                       "JOIN item i ON i.item_pk = c.item_pk "
                                       "WHERE c.project_id = ?")
                      : QStringLiteral("SELECT doc_path, target_file, symbol FROM citation "
                                       "WHERE project_id = ? AND doc_path IS NOT NULL"));
        q.addBindValue(projectId);
        if (!q.exec())
            return failQuery(error, q);

        QList<TripleRow> rows;
        while (q.next())
            rows.append({q.value(0).toString(), q.value(1).toString(), q.value(2).toString()});
        std::sort(rows.begin(), rows.end(), [](const TripleRow &x, const TripleRow &y) {
            if (const int c = cmpCodeUnit(x.a, y.a))
                return c < 0;
            if (const int c = cmpCodeUnit(x.b, y.b))
                return c < 0;
            return cmpCodeUnit(x.c, y.c) < 0;
        });

        for (const TripleRow &r : rows) {
            QJsonObject o;
            o.insert(QStringLiteral("t"), QStringLiteral("citation"));
            // `project` is constant across one file and emitted anyway: it
            // LEADS the store's cite_doc_uq index, so INV-2's column diff
            // needs it to tell two projects' README.md citations apart.
            o.insert(QStringLiteral("project"), slug);
            o.insert(QLatin1String(byItem ? "src" : "doc"), r.a);
            o.insert(QStringLiteral("file"), r.b);
            o.insert(QStringLiteral("symbol"), r.c);
            if (!emitLine(out, o, error))
                return false;
        }
    }
    return true;
}

bool writeFeedbackRefs(QSqlDatabase &db, qint64 projectId, QIODevice *out, QString *error) {
    QSqlQuery q(db);
    q.prepare(QStringLiteral("SELECT i.id_fold, f.file FROM feedback_ref f "
                             "JOIN item i ON i.item_pk = f.item_pk WHERE i.project_id = ?"));
    q.addBindValue(projectId);
    if (!q.exec())
        return failQuery(error, q);

    QList<QPair<QString, QString>> rows;
    while (q.next())
        rows.append({q.value(0).toString(), q.value(1).toString()});
    std::sort(rows.begin(), rows.end(), [](const auto &x, const auto &y) {
        if (const int c = cmpCodeUnit(x.first, y.first))
            return c < 0;
        return cmpCodeUnit(x.second, y.second) < 0;
    });

    for (const auto &r : rows) {
        QJsonObject o;
        o.insert(QStringLiteral("t"), QStringLiteral("feedback_ref"));
        o.insert(QStringLiteral("item"), r.first);
        o.insert(QStringLiteral("file"), r.second);
        if (!emitLine(out, o, error))
            return false;
    }
    return true;
}

// Into `out`, or each record into its month's stream when `streams` is given.
bool writeHistory(QSqlDatabase &db, const QList<ItemRef> &foldOrder, QIODevice *out,
                  const RoadmapExport::HistoryStreams &streams, QString *error) {
    // The one unbounded table — ANTS-3756's INV-14 bounds it at 250 MiB, which
    // is far past INV-12's 4 MiB budget, so it streams: the outer loop walks
    // the (small) item list in fold order and SQLite orders within each item.
    // BINARY collation is EXACT here and nowhere else in this file, because
    // changed_at is fixed-width ASCII and seq is an integer.
    QSqlQuery q(db);
    q.setForwardOnly(true);
    q.prepare(QStringLiteral("SELECT changed_at, seq, field, old_value, new_value FROM history "
                             "WHERE item_pk = ? ORDER BY changed_at, seq"));
    for (const ItemRef &it : foldOrder) {
        q.addBindValue(it.pk);
        if (!q.exec())
            return failQuery(error, q);
        while (q.next()) {
            QJsonObject o;
            o.insert(QStringLiteral("t"), QStringLiteral("history"));
            o.insert(QStringLiteral("item"), it.idFold);
            o.insert(QStringLiteral("at"), q.value(0).toString());
            // seq disambiguates two edits to one field within the same second;
            // without it this sort is not total.
            o.insert(QStringLiteral("seq"), q.value(1).toInt());
            o.insert(QStringLiteral("field"), q.value(2).toString());
            // Both nullable, and the first revision of any field has no `old`
            // — the commonest null in § 2.4's table, hence "omitted".
            insertIfPresent(&o, "old", q.value(3));
            insertIfPresent(&o, "new", q.value(4));
            QIODevice *to = streams ? streams(q.value(0).toString().left(7), error) : out;
            if (!to || !emitLine(to, o, error))
                return false;
        }
    }
    return true;
}

// Takes the store rather than the bare connection since ANTS-3758: two of its
// helpers now go through RoadmapStore's readers (INV-11). `db` is still bound
// here so every other helper's call is unchanged.
bool writeAll(RoadmapStore &store, const QString &slug, QIODevice *out,
              const RoadmapExport::HistoryStreams &history, QString *error) {
    QSqlDatabase &db = RoadmapExport::StoreHandle::db(store);
    qint64 projectId = 0;
    QString legendText;
    if (!writeMeta(store, slug, bool(history), out, &projectId, &legendText, error))
        return false;
    if (!writeIdPrefixes(db, projectId, out, error))
        return false;
    if (!writeLegend(legendText, out, error))
        return false;

    QList<SectionRef> sectionsByDepth, sectionsBySlug;
    QHash<qint64, QString> slugOf;
    if (!loadSections(db, projectId, &sectionsByDepth, &sectionsBySlug, &slugOf, error))
        return false;
    if (!writeSections(db, sectionsByDepth, slugOf, out, error))
        return false;

    QList<ItemRef> itemsSorted, itemsByFold;
    if (!loadItems(db, projectId, &itemsSorted, &itemsByFold, error))
        return false;
    if (!writeItems(db, itemsSorted, out, error))
        return false;

    return writeElements(store, sectionsBySlug, out, error)
        && writeRelationships(db, projectId, out, error)
        && writeCitations(db, projectId, slug, out, error)
        && writeFeedbackRefs(db, projectId, out, error)
        && writeHistory(db, itemsByFold, out, history, error);
}

// ---------------------------------------------------------------------------
// Rebuild

// The store's JSON columns are held canonical (ANTS-3756 § 2.3) so that the
// next export copies these bytes rather than transforming them.
//
// It is tempting to treat this as infallible — the value came off a line this
// same serialiser produced. It is not: an export missing the key entirely
// yields Undefined, and swallowing that writes '' into a NOT NULL column,
// producing a store whose next export ABORTS on a row nothing reported. § 2.4
// gives the writer "abort and report, never a partial file"; the reader owes
// the same. Found by mutation — dropping the `provenance` column reddened
// INV-1 as well as INV-2, and only the extra failure was a real defect.
bool canonicalText(const QJsonValue &v, const char *what, QString *out, QString *why) {
    if (v.isUndefined())
        return fail(why, QStringLiteral("the record has no '%1'").arg(QLatin1String(what)));
    QByteArray b;
    if (!JsonCanonical::serialise(v, &b, why))
        return false;
    *out = QString::fromUtf8(b);
    return true;
}

// A key that § 2.4 omits when absent binds as NULL, which is what makes the
// round trip exact: an omitted key and a NULL column are the same state.
QVariant textOrNull(const QJsonObject &o, const char *key) {
    const QJsonValue v = o.value(QLatin1String(key));
    return (v.isUndefined() || v.isNull()) ? QVariant() : QVariant(v.toString());
}

}  // namespace

// ---------------------------------------------------------------------------

QString RoadmapExport::historyPath(const QString &exportPath, const QString &month) {
    const QLatin1String ext(".jsonl");
    const QString base = exportPath.endsWith(ext) ? exportPath.chopped(ext.size()) : exportPath;
    return base + QStringLiteral(".history-") + month + ext;
}

bool RoadmapExport::writeProject(RoadmapStore &store, const QString &exportSlug, QIODevice *out,
                                 QString *error, const HistoryStreams &history) {
    if (!store.isOpen())
        return fail(error, QStringLiteral("store is not open"));
    QSqlDatabase db = RoadmapExport::StoreHandle::db(store);

    // § 2.6 — every read inside ONE deferred transaction. Without it a commit
    // landing mid-export tears the file into half pre-change and half
    // post-change, and INV-1 fails against a store nobody corrupted. Deferred
    // rather than the store's usual BEGIN IMMEDIATE: this path only reads, and
    // taking the write lock would block every other writer for the whole run.
    if (!db.transaction())
        return fail(error, QStringLiteral("could not begin the export transaction: %1")
                               .arg(db.lastError().text()));
    const bool ok = writeAll(store, exportSlug, out, history, error);
    db.rollback();   // read-only — there is nothing to commit
    return ok;
}

bool RoadmapExport::exportProject(RoadmapStore &store, const QString &exportSlug,
                                  const QString &destPath, QString *error,
                                  int lockTimeoutMs, QStringList *files) {
    // INV-9 — the lock comes FIRST, before any file exists. The guard is
    // advisory and its header leaves the choice to the caller; proceeding
    // unprotected is not available here, because the model's § 9 makes a
    // silent backup failure worse than no backup: it stops anyone checking.
    ConfigWriteLock lock(destPath, lockTimeoutMs < 0
                                       ? ConfigWriteLock::kDefaultTimeoutMs
                                       : lockTimeoutMs);
    if (!lock.acquired())
        return fail(error, QStringLiteral("could not acquire the export write lock on %1")
                               .arg(destPath));

    // Temp-then-rename(2), inside the lock's scope. QSaveFile is the project's
    // existing form of that (auditcache, buildcache, codebaseindex, docsindex);
    // JsonlFile::writeLinesAtomic is the closer match by shape but takes every
    // line in memory at once, which is exactly what INV-12 forbids.
    QSaveFile f(destPath);
    if (!f.open(QIODevice::WriteOnly))
        return fail(error, QStringLiteral("could not open %1 for writing: %2")
                               .arg(destPath, f.errorString()));
    // ANTS-5622 — one file a month. One that is not committed below removes its
    // own temp file when it goes out of scope.
    std::map<QString, std::unique_ptr<QSaveFile>> months;
    const HistoryStreams monthFile = [&](const QString &month, QString *why) -> QIODevice * {
        std::unique_ptr<QSaveFile> &m = months[month];
        if (m)
            return m.get();
        m = std::make_unique<QSaveFile>(historyPath(destPath, month));
        if (m->open(QIODevice::WriteOnly))
            return m.get();
        fail(why, QStringLiteral("could not open %1 for writing: %2")
                      .arg(m->fileName(), m->errorString()));
        return nullptr;
    };
    if (!writeProject(store, exportSlug, &f, error, monthFile)) {
        // A crash midway through an in-place write truncates the only durable
        // copy of a primary store; cancelWriting() removes the temp instead.
        f.cancelWriting();
        return false;
    }
    QStringList paths;
    for (const auto &[month, m] : months) {
        if (!m->commit()) {
            f.cancelWriting();
            return fail(error, QStringLiteral("could not commit %1: %2")
                                   .arg(m->fileName(), m->errorString()));
        }
        paths << m->fileName();
    }
    if (!f.commit())
        return fail(error, QStringLiteral("could not commit %1: %2").arg(destPath, f.errorString()));
    if (files)
        *files = paths << destPath;
    return true;
}

namespace {

// ANTS-7419 (F152) — the rebuild, one reader per record type. Each reader
// undoes its writer above (writeItems, writeSections, ...) for one record of
// the export file. A reader returns the abort message, or nullopt when the
// record landed.
using Refusal = std::optional<QString>;

// What the readers share across the file's records.
struct Restore {
    RoadmapStore &store;
    QSqlDatabase db;
    QString root;
    qint64 reviveProjectId = 0;
    int lineNo = 0;
    qint64 projectId = 0;
    QJsonObject legend{};
    QHash<QString, qint64> sectionIdOf{};   // slug   -> section_id
    QHash<QString, qint64> itemPkOf{};      // id_fold -> item_pk
    QStringList historyMonths{};            // each in a file of its own
    // ANTS-7338 — one prepared statement per record type, reused for every
    // record of that type rather than prepared again per record.
    QHash<QString, QSqlQuery> statements{};

    QSqlQuery &prepared(const QString &sql) {
        auto it = statements.find(sql);
        if (it == statements.end()) {
            it = statements.insert(sql, QSqlQuery(db));
            it->prepare(sql);
        }
        return *it;
    }
    QString atLine(const QString &msg) const {
        return QStringLiteral("line %1: %2").arg(lineNo).arg(msg);
    }
};

Refusal execOrRefuse(QSqlQuery &q) {
    if (q.exec())
        return std::nullopt;
    return q.lastError().text();
}

// "INSERT INTO <table> (<cols>) VALUES (?, ...)", one placeholder per column.
QString insertSql(const QString &table, const QStringList &cols) {
    QStringList marks;
    marks.fill(QStringLiteral("?"), cols.size());
    return QStringLiteral("INSERT INTO %1 (%2) VALUES (%3)")
        .arg(table, cols.join(QStringLiteral(", ")), marks.join(QStringLiteral(", ")));
}

Refusal restoreMeta(Restore &r, const QJsonObject &o) {
    const int schema = o.value(QStringLiteral("schema")).toInt();
    if (schema != RoadmapExport::kExportSchemaVersion
        && schema != RoadmapExport::kSplitExportSchemaVersion)
        return QStringLiteral("line %1: export schema %2, this binary knows %3 and %4")
            .arg(r.lineNo)
            .arg(schema)
            .arg(RoadmapExport::kExportSchemaVersion)
            .arg(RoadmapExport::kSplitExportSchemaVersion);
    // A month becomes part of a file name, so nothing else is taken for one.
    static const QRegularExpression kMonth(QStringLiteral("\\A[0-9]{4}-[0-9]{2}\\z"));
    for (const auto months = o.value(QStringLiteral("history")).toArray(); const auto &m : months) {
        if (!kMonth.match(m.toString()).hasMatch())
            return r.atLine(QStringLiteral("'%1' is not a history month").arg(m.toString()));
        r.historyMonths << m.toString();
    }
    // root is NULL: it is store-local and deliberately unexported
    // (§ 2.3), which is why ANTS-3756 makes the column nullable.
    // ANTS-5244 — a restore binds the caller's root here, in the same
    // insert, so `root TEXT UNIQUE` refuses a root already held and
    // the rollback leaves nothing half-restored.
    if (r.reviveProjectId) {
        // ANTS-5366 § 2.6 — the same project returning to its own
        // deregistered row. Keyed on all three so a row that is not
        // that one, or is live, revives nothing and aborts.
        QSqlQuery &q = r.prepared(QStringLiteral(
            "UPDATE project SET name = ?, legend = '{}', deregistered_at = NULL "
            "WHERE project_id = ? AND root = ? AND export_slug = ? "
            "AND deregistered_at IS NOT NULL"));
        q.addBindValue(o.value(QStringLiteral("name")).toString());
        q.addBindValue(r.reviveProjectId);
        q.addBindValue(r.root);
        q.addBindValue(o.value(QStringLiteral("project")).toString());
        if (const Refusal refused = execOrRefuse(q))
            return refused;
        if (q.numRowsAffected() != 1)
            return QStringLiteral("project %1 is not a deregistered row "
                                  "holding this root and slug")
                .arg(r.reviveProjectId);
        r.projectId = r.reviveProjectId;
        return std::nullopt;
    }
    // ANTS-7888 § 2.2 — another project's earlier name is taken.
    const QString slug = o.value(QStringLiteral("project")).toString();
    QString aliasErr;
    const auto held = r.store.resolveSlugOrAlias(slug, &aliasErr);
    if (!aliasErr.isEmpty())
        return aliasErr;
    if (held && held->viaAlias)
        return QStringLiteral("project \"%1\" is an earlier name of "
                              "\"%2\" in this store")
            .arg(slug, held->exportSlug);
    QSqlQuery &q = r.prepared(QStringLiteral(
        "INSERT INTO project (root, name, export_slug, legend) VALUES (?, ?, ?, '{}')"));
    q.addBindValue(r.root.isEmpty() ? QVariant(QMetaType(QMetaType::QString))
                                    : QVariant(r.root));
    q.addBindValue(o.value(QStringLiteral("name")).toString());
    q.addBindValue(o.value(QStringLiteral("project")).toString());
    if (const Refusal refused = execOrRefuse(q))
        return refused;
    r.projectId = q.lastInsertId().toLongLong();
    return std::nullopt;
}

Refusal restoreIdPrefix(Restore &r, const QJsonObject &o) {
    QSqlQuery &q = r.prepared(QStringLiteral(
        "INSERT INTO id_prefix (project_id, prefix, high_water) VALUES (?, ?, ?)"));
    q.addBindValue(r.projectId);
    q.addBindValue(o.value(QStringLiteral("prefix")).toString());
    q.addBindValue(qint64(o.value(QStringLiteral("high_water")).toDouble()));
    return execOrRefuse(q);
}

// Gathered here, written once the file is read (the legend is one column).
Refusal restoreLegend(Restore &r, const QJsonObject &o) {
    r.legend.insert(o.value(QStringLiteral("status")).toString(),
                    o.value(QStringLiteral("wording")));
    return std::nullopt;
}

Refusal restoreSection(Restore &r, const QJsonObject &o) {
    const QJsonValue parent = o.value(QStringLiteral("parent"));
    // ANTS-3796 § 2.4 — both fields are always emitted, so their
    // absence aborts the import; the same rule INV-2 already records
    // for `provenance`. Deliberately no lenient path: defaulting a
    // missing position to 0 would silently flatten the document order
    // of every project restored from an older export — the precise
    // failure this column exists to stop, arriving through the door
    // built to tolerate it. An export written before this change clears
    // the `meta` gate — that gate keys on the export's own record
    // version, which this change did not move (§ 2.4) — and is refused
    // here instead, which names the actual problem where a version
    // mismatch would only say the binary is too new.
    if (!o.value(QStringLiteral("position")).isDouble())
        return r.atLine(QStringLiteral("section record's position is missing "
                                       "or not a number"));
    if (!o.contains(QStringLiteral("source")))
        return r.atLine(QStringLiteral("section record is missing source"));
    QSqlQuery &q = r.prepared(QStringLiteral("INSERT INTO section (project_id, slug, title, level, intro, "
                                             "parent_id, position, source_path) "
                                             "VALUES (?, ?, ?, ?, ?, ?, ?, ?)"));
    q.addBindValue(r.projectId);
    q.addBindValue(o.value(QStringLiteral("slug")).toString());
    q.addBindValue(o.value(QStringLiteral("title")).toString());
    q.addBindValue(o.value(QStringLiteral("level")).toInt());
    q.addBindValue(textOrNull(o, "intro"));
    q.addBindValue(parent.isNull() ? QVariant()
                                   : QVariant(r.sectionIdOf.value(parent.toString())));
    // The EXPORTED value, never a recomputed one — not the insertion
    // ordinal and not the (depth, slug) rank loadSections() already has
    // in hand. Recomputing either is what INV-1 exists to catch.
    q.addBindValue(o.value(QStringLiteral("position")).toInt());
    // NOT textOrNull(): that helper folds an omitted key onto a NULL
    // column, which is right for every other text field and wrong here.
    // JSON `null` is the live roadmap and `""` is an unplaceable path
    // stored anyway (ANTS-3782 § 2.3) — two states, and a default-
    // constructed QString binds as SQL NULL, so `""` has to be
    // normalised the way setSectionSource() normalises it.
    const QJsonValue src = o.value(QStringLiteral("source"));
    q.addBindValue(src.isNull()
                       ? QVariant()
                       : QVariant(src.toString().isNull() ? QString::fromUtf8("")
                                                          : src.toString()));
    if (const Refusal refused = execOrRefuse(q))
        return refused;
    r.sectionIdOf.insert(o.value(QStringLiteral("slug")).toString(),
                         q.lastInsertId().toLongLong());
    return std::nullopt;
}

// The item columns after project_id, in INSERT order, each read from the
// record key of the same name; the kJsonCols follow them.
enum class ItemValue { Text, TextOrNull, IntOrNull };
struct ItemColumn {
    const char *name;
    ItemValue as;
};
constexpr ItemColumn kItemColumns[] = {
    {"id", ItemValue::Text},          {"id_origin", ItemValue::Text},
    {"status", ItemValue::Text},      {"headline", ItemValue::Text},
    {"layman", ItemValue::TextOrNull}, {"kind", ItemValue::Text},
    {"source", ItemValue::Text},      {"priority", ItemValue::IntOrNull},
    {"visibility", ItemValue::Text},  {"milestone", ItemValue::TextOrNull},
    {"resolution", ItemValue::TextOrNull}, {"body", ItemValue::TextOrNull},
    {"created", ItemValue::TextOrNull}, {"last_modified", ItemValue::TextOrNull},
    {"shipped", ItemValue::TextOrNull}};

QVariant itemValue(const QJsonObject &o, const ItemColumn &c) {
    const QString key = QLatin1String(c.name);
    switch (c.as) {
    case ItemValue::Text:
        return o.value(key).toString();
    case ItemValue::TextOrNull:
        return textOrNull(o, c.name);
    case ItemValue::IntOrNull:
        return o.contains(key) ? QVariant(o.value(key).toInt()) : QVariant();
    }
    return QVariant();
}

Refusal restoreItem(Restore &r, const QJsonObject &o) {
    // ANTS-5304 — the file may be hand-edited or older than the guard.
    if (const QString id = o.value(QStringLiteral("id")).toString();
        !RoadmapParse::isAsciiId(id))
        return r.atLine(RoadmapParse::nonAsciiIdError(id));
    static const QString sql = [] {
        QStringList cols{QStringLiteral("project_id")};
        for (const ItemColumn &c : kItemColumns)
            cols << QLatin1String(c.name);
        for (const char *key : kJsonCols)
            cols << QLatin1String(key);
        return insertSql(QStringLiteral("item"), cols);
    }();
    QSqlQuery &q = r.prepared(sql);
    q.addBindValue(r.projectId);
    for (const ItemColumn &c : kItemColumns)
        q.addBindValue(itemValue(o, c));
    for (const char *key : kJsonCols) {
        QString text, why;
        if (!canonicalText(withoutColony(key, o.value(QLatin1String(key))), key, &text, &why))
            return r.atLine(why);
        q.addBindValue(text);
    }
    if (const Refusal refused = execOrRefuse(q))
        return refused;
    r.itemPkOf.insert(RoadmapParse::foldId(o.value(QStringLiteral("id")).toString()),
                      q.lastInsertId().toLongLong());
    return std::nullopt;
}

Refusal restoreElement(Restore &r, const QJsonObject &o) {
    const QString kind = o.value(QStringLiteral("kind")).toString();
    QVariant payload;
    if (kind == QLatin1String("table")) {
        QString text, why;
        if (!canonicalText(o.value(QStringLiteral("payload")), "payload", &text, &why))
            return r.atLine(why);
        payload = text;
    } else if (kind != QLatin1String("item"))
        payload = o.value(QStringLiteral("payload")).toString();
    QSqlQuery &q = r.prepared(QStringLiteral("INSERT INTO element (section_id, position, kind, item_pk, "
                                             "payload) VALUES (?, ?, ?, ?, ?)"));
    q.addBindValue(r.sectionIdOf.value(o.value(QStringLiteral("section")).toString()));
    q.addBindValue(o.value(QStringLiteral("position")).toInt());
    q.addBindValue(kind);
    q.addBindValue(kind == QLatin1String("item")
                       ? QVariant(r.itemPkOf.value(o.value(QStringLiteral("ref")).toString()))
                       : QVariant());
    q.addBindValue(payload);
    return execOrRefuse(q);
}

Refusal restoreRelationship(Restore &r, const QJsonObject &o) {
    QSqlQuery &q = r.prepared(QStringLiteral(
        "INSERT INTO relationship (type, src_pk, dst_pk, dst_project, dst_id_fold, "
        "dst_path) VALUES (?, ?, ?, ?, ?, ?)"));
    q.addBindValue(o.value(QStringLiteral("type")).toString());
    q.addBindValue(r.itemPkOf.value(o.value(QStringLiteral("src")).toString()));
    const bool crossProject = o.contains(QStringLiteral("dst_project"));
    const bool document = o.contains(QStringLiteral("dst_path"));
    if (const QString dst = o.value(QStringLiteral("dst")).toString();
        crossProject && !RoadmapParse::isAsciiId(dst))   // ANTS-5304
        return r.atLine(RoadmapParse::nonAsciiIdError(dst));
    q.addBindValue(crossProject || document
                       ? QVariant()
                       : QVariant(r.itemPkOf.value(o.value(QStringLiteral("dst")).toString())));
    q.addBindValue(crossProject ? QVariant(o.value(QStringLiteral("dst_project")).toString())
                                : QVariant());
    q.addBindValue(crossProject ? QVariant(o.value(QStringLiteral("dst")).toString())
                                : QVariant());
    q.addBindValue(document ? QVariant(o.value(QStringLiteral("dst_path")).toString())
                            : QVariant());
    return execOrRefuse(q);
}

Refusal restoreCitation(Restore &r, const QJsonObject &o) {
    const bool byItem = o.contains(QStringLiteral("src"));
    QSqlQuery &q = r.prepared(QStringLiteral("INSERT INTO citation (project_id, item_pk, doc_path, "
                                             "target_file, symbol) VALUES (?, ?, ?, ?, ?)"));
    q.addBindValue(r.projectId);
    q.addBindValue(byItem ? QVariant(r.itemPkOf.value(o.value(QStringLiteral("src")).toString()))
                          : QVariant());
    q.addBindValue(byItem ? QVariant() : QVariant(o.value(QStringLiteral("doc")).toString()));
    q.addBindValue(o.value(QStringLiteral("file")).toString());
    q.addBindValue(o.value(QStringLiteral("symbol")).toString());
    return execOrRefuse(q);
}

Refusal restoreFeedbackRef(Restore &r, const QJsonObject &o) {
    QSqlQuery &q = r.prepared(QStringLiteral("INSERT INTO feedback_ref (item_pk, file) VALUES (?, ?)"));
    q.addBindValue(r.itemPkOf.value(o.value(QStringLiteral("item")).toString()));
    q.addBindValue(o.value(QStringLiteral("file")).toString());
    return execOrRefuse(q);
}

// Inserted directly rather than through appendHistory(): that path
// enforces INV-14's cap because it APPENDS a revision, and a
// rebuild restores rows that were already inside the cap when they
// were written. Refusing them would make a store at its bound
// unrebuildable from its own backup.
Refusal restoreHistory(Restore &r, const QJsonObject &o) {
    QSqlQuery &q = r.prepared(QStringLiteral("INSERT INTO history (item_pk, changed_at, seq, field, "
                                             "old_value, new_value) VALUES (?, ?, ?, ?, ?, ?)"));
    q.addBindValue(r.itemPkOf.value(o.value(QStringLiteral("item")).toString()));
    q.addBindValue(o.value(QStringLiteral("at")).toString());
    q.addBindValue(o.value(QStringLiteral("seq")).toInt());
    q.addBindValue(o.value(QStringLiteral("field")).toString());
    q.addBindValue(textOrNull(o, "old"));
    q.addBindValue(textOrNull(o, "new"));
    return execOrRefuse(q);
}

// Each record type's reader, by the record's "t".
using Reader = Refusal (*)(Restore &, const QJsonObject &);
const QHash<QString, Reader> &readers() {
    static const QHash<QString, Reader> r{
        {QStringLiteral("meta"), restoreMeta},
        {QStringLiteral("id_prefix"), restoreIdPrefix},
        {QStringLiteral("legend"), restoreLegend},
        {QStringLiteral("section"), restoreSection},
        {QStringLiteral("item"), restoreItem},
        {QStringLiteral("element"), restoreElement},
        {QStringLiteral("rel"), restoreRelationship},
        {QStringLiteral("citation"), restoreCitation},
        {QStringLiteral("feedback_ref"), restoreFeedbackRef},
        {QStringLiteral("history"), restoreHistory}};
    return r;
}

// Restores every record of `in`, one line at a time for the same reason the
// writer streams (§ 4). `only` names the one record type a history file holds.
Refusal readRecords(Restore &r, QIODevice *in, const QString &only = QString()) {
    r.lineNo = 0;
    while (!in->atEnd()) {
        const QByteArray raw = in->readLine();
        ++r.lineNo;
        if (raw.trimmed().isEmpty())
            continue;

        QJsonParseError pe{};
        const QJsonDocument doc = QJsonDocument::fromJson(raw, &pe);
        if (pe.error != QJsonParseError::NoError || !doc.isObject())
            return QStringLiteral("line %1 is not a JSON object: %2")
                .arg(r.lineNo)
                .arg(pe.errorString());
        const QJsonObject o = doc.object();
        const QString t = o.value(QStringLiteral("t")).toString();
        if (!only.isEmpty() && t != only)
            return r.atLine(QStringLiteral("a %1 record in a %2 file").arg(t, only));

        // ANTS-7267 — every record binds to the project `meta` opens, so it
        // comes first and once. A second one would open a second project.
        if (t == QLatin1String("meta") && r.projectId)
            return r.atLine(QStringLiteral("a second meta record"));
        if (t != QLatin1String("meta") && !r.projectId)
            return r.atLine(QStringLiteral("a %1 record before the meta record").arg(t));

        const auto reader = readers().constFind(t);
        if (reader == readers().cend())
            return r.atLine(QStringLiteral("unknown record type '%1'").arg(t));
        if (Refusal refused = (*reader)(r, o))
            return refused;
    }
    return std::nullopt;
}

// ANTS-5622 — restores the months `meta` listed, each from its own file.
Refusal readHistoryMonths(Restore &r, const RoadmapExport::HistoryStreams &history) {
    for (const QString &month : std::as_const(r.historyMonths)) {
        QString why = QStringLiteral("no history files were given");
        QIODevice *in = history ? history(month, &why) : nullptr;
        if (!in)
            return QStringLiteral("cannot restore the history of %1: %2").arg(month, why);
        if (const Refusal refused = readRecords(r, in, QStringLiteral("history")))
            return QStringLiteral("history of %1, %2").arg(month, *refused);
    }
    return std::nullopt;
}

}  // namespace

bool RoadmapExport::rebuildProject(RoadmapStore &store, QIODevice *in, QString *error,
                                   const QString &root, qint64 reviveProjectId,
                                   const HistoryStreams &history) {
    if (!store.isOpen())
        return fail(error, QStringLiteral("store is not open"));
    QSqlDatabase db = RoadmapExport::StoreHandle::db(store);

    // BEGIN IMMEDIATE, never plain BEGIN (ANTS-3756 § 2.5): a deferred
    // transaction that reads and then writes must upgrade to a write lock, and
    // SQLite returns SQLITE_BUSY on that upgrade WITHOUT honouring busy_timeout.
    QSqlQuery begin(db);
    if (!begin.exec(QStringLiteral("BEGIN IMMEDIATE")))
        return failQuery(error, begin);

    const auto abort = [&](const QString &msg) {
        QSqlQuery(db).exec(QStringLiteral("ROLLBACK"));
        return fail(error, msg);
    };

    Restore r{store, db, root, reviveProjectId};
    if (const Refusal refused = readRecords(r, in))
        return abort(*refused);
    if (const Refusal refused = readHistoryMonths(r, history))
        return abort(*refused);
    const qint64 projectId = r.projectId;
    const QJsonObject &legend = r.legend;

    if (!projectId)
        return abort(QStringLiteral("the export has no meta record"));

    if (!legend.isEmpty()) {
        QSqlQuery q(db);
        q.prepare(QStringLiteral("UPDATE project SET legend = ? WHERE project_id = ?"));
        q.addBindValue(RoadmapStore::canonicalJson(legend));
        q.addBindValue(projectId);
        if (!q.exec())
            return abort(q.lastError().text());
    }

    QSqlQuery commit(db);
    if (!commit.exec(QStringLiteral("COMMIT")))
        return abort(commit.lastError().text());
    return true;
}

RoadmapExport::ExportAllResult RoadmapExport::exportAllProjects(RoadmapStore &store,
                                                                const QString &dir) {
    ExportAllResult r;
    QString err;
    const QVector<RoadmapStore::ProjectRow> projects = store.listProjects(&err);
    if (!err.isEmpty()) {
        r.error = QStringLiteral("could not list projects: %1").arg(err);
        return r;
    }
    // INV-5 — an empty list is a fault. Read as "no projects", the orphan pass
    // below would delete every export in the directory.
    if (projects.isEmpty()) {
        r.error = QStringLiteral("the store lists no projects; nothing exported or removed");
        return r;
    }
    if (!QDir().mkpath(dir)) {
        r.error = QStringLiteral("could not create %1").arg(dir);
        return r;
    }

    QSet<QString> current;   // the file names this run wrote
    for (const RoadmapStore::ProjectRow &p : projects) {
        QString e;
        QStringList files;
        if (exportProject(store, p.exportSlug,
                          dir + QLatin1Char('/') + p.exportSlug + QStringLiteral(".jsonl"), &e,
                          -1, &files))
            r.written << p.exportSlug;
        else
            r.failed << QStringLiteral("%1: %2").arg(p.exportSlug, e);  // INV-3
        for (const QString &f : std::as_const(files))
            current.insert(QFileInfo(f).fileName());
    }

    // INV-6 — orphans only after a clean run, and only *.jsonl directly in dir.
    // The lock files exportProject leaves beside each export never match.
    if (!r.failed.isEmpty())
        return r;
    for (const QString &name :
         QDir(dir).entryList({QStringLiteral("*.jsonl")}, QDir::Files | QDir::Hidden)) {
        if (current.contains(name))
            continue;
        if (QFile::remove(dir + QLatin1Char('/') + name))
            r.removed << name;
        else
            r.failed << QStringLiteral("%1: could not remove orphan export").arg(name);
    }
    return r;
}

int RoadmapExport::runExportCommand(const QString &storePath, const QString &dir,
                                    QTextStream &out) {
    // INV-4 — RoadmapStore::open() creates a missing file, so check first.
    if (!QFileInfo::exists(storePath)) {
        out << "export-roadmaps: no roadmap store at " << storePath << '\n';
        out.flush();
        return 2;
    }
    RoadmapStore store(storePath, RoadmapStore::kDefaultHistoryCapBytes,
                       RoadmapStore::Access::Bulk);
    QString err;
    if (!store.open(&err)) {
        out << "export-roadmaps: cannot open " << storePath << ": " << err << '\n';
        out.flush();
        return 2;
    }

    const ExportAllResult r = exportAllProjects(store, dir);
    for (const QString &slug : r.written)
        out << "wrote " << dir << '/' << slug << ".jsonl\n";
    for (const QString &f : r.failed)
        out << "FAILED " << f << '\n';
    for (const QString &name : r.removed)
        out << "removed orphan " << dir << '/' << name << '\n';
    if (!r.error.isEmpty())
        out << "export-roadmaps: " << r.error << '\n';
    out.flush();
    return (r.error.isEmpty() && r.failed.isEmpty()) ? 0 : 1;
}

int RoadmapExport::runImportCommand(const QString &storePath, const QString &file,
                                    const QString &root, QTextStream &out) {
    const auto failWith = [&out](int code, const QString &msg) {
        out << "import-roadmap: " << msg << '\n';
        out.flush();
        return code;
    };

    // INV-4 — both arguments are checked before open(), which creates a
    // missing store.
    QFile in(file);
    if (!in.open(QIODevice::ReadOnly))
        return failWith(2, QStringLiteral("cannot read %1: %2").arg(file, in.errorString()));
    // The canonical form registerProject() stores, so projectIdForRoot() finds it.
    const QFileInfo rootInfo(root);
    const QString canonicalRoot = rootInfo.isDir() ? rootInfo.canonicalFilePath() : QString();
    if (canonicalRoot.isEmpty())
        return failWith(2, QStringLiteral("%1 is not an existing directory").arg(root));

    // The export's slug, from its leading `meta` record (§ 2.4), so a refusal
    // names the project. A malformed file is left to rebuildProject() to refuse.
    const QString slug = QJsonDocument::fromJson(in.readLine())
                             .object().value(QStringLiteral("project")).toString();
    if (!in.seek(0))
        return failWith(2, QStringLiteral("cannot rewind %1").arg(file));

    RoadmapStore store(storePath, RoadmapStore::kDefaultHistoryCapBytes,
                       RoadmapStore::Access::Bulk);
    QString err;
    if (!store.open(&err))
        return failWith(2, QStringLiteral("cannot open %1: %2").arg(storePath, err));

    // INV-3 — never overwrite. The UNIQUE columns would refuse either case
    // inside rebuildProject(); checking first lets the message say what to do.
    // ANTS-5366 § 2.6 — the readers that see deregistered rows, so a row
    // holding BOTH this root and this slug while deregistered is the same
    // project returning, and the restore revives it rather than refusing.
    // ANTS-6648 — a FAILED lookup is not "absent": the readers set `err` only
    // when the query failed, and the import does not go on past one.
    err.clear();
    const auto byRoot = store.readProjectByRoot(
        canonicalRoot, &err, RoadmapStore::Visibility::IncludeDeregistered);
    if (!byRoot && !err.isEmpty())
        return failWith(2, QStringLiteral("cannot look up %1 in %2: %3")
                               .arg(canonicalRoot, storePath, err));
    const auto bySlug = slug.isEmpty()
        ? std::optional<RoadmapStore::ProjectRow>()
        : store.readProjectBySlug(slug, &err,
                                  RoadmapStore::Visibility::IncludeDeregistered);
    if (!bySlug && !err.isEmpty())
        return failWith(2, QStringLiteral("cannot look up project \"%1\" in %2: %3")
                               .arg(slug, storePath, err));
    const bool holdsBoth = byRoot && bySlug && byRoot->projectId == bySlug->projectId;
    qint64 reviveId = 0;
    if (holdsBoth && !byRoot->deregisteredAt.isEmpty()) {
        reviveId = byRoot->projectId;
    } else {
        // Deregistering frees neither root nor slug (§ 2.2), so that remedy
        // is offered only where it leads to a revival: one row holding both.
        const QString remedy = holdsBoth
            ? QStringLiteral("; remove it first with roadmap_migrate op:\"deregister\" "
                             "from its root, or restore into another store")
            : QStringLiteral("; restore into another store");
        const auto tag = [](const RoadmapStore::ProjectRow &p) {
            return p.deregisteredAt.isEmpty() ? QString() : QStringLiteral(" (deregistered)");
        };
        if (byRoot)
            return failWith(1, QStringLiteral("%1%2 is already registered in %3%4")
                                   .arg(canonicalRoot, tag(*byRoot), storePath, remedy));
        if (bySlug)
            return failWith(1, QStringLiteral("project \"%1\"%2 is already in %3%4")
                                   .arg(slug, tag(*bySlug), storePath, remedy));
        // ANTS-7888 § 2.2 — an earlier name of another project is held too.
        err.clear();
        const auto aliased = slug.isEmpty()
            ? std::optional<RoadmapStore::SlugTarget>()
            : store.resolveSlugOrAlias(slug, &err);
        if (!aliased && !err.isEmpty())
            return failWith(2, QStringLiteral("cannot look up project \"%1\" in %2: %3")
                                   .arg(slug, storePath, err));
        if (aliased && aliased->viaAlias)
            return failWith(1, QStringLiteral("project \"%1\" is an earlier name of \"%2\" "
                                              "in %3; restore into another store")
                                   .arg(slug, aliased->exportSlug, storePath));
    }

    // ANTS-5622 — the history files lie beside the export.
    QFile monthFile;
    const HistoryStreams history = [&](const QString &month, QString *why) -> QIODevice * {
        monthFile.close();
        monthFile.setFileName(historyPath(file, month));
        if (monthFile.open(QIODevice::ReadOnly))
            return &monthFile;
        fail(why, QStringLiteral("cannot read %1: %2")
                      .arg(monthFile.fileName(), monthFile.errorString()));
        return nullptr;
    };
    if (!rebuildProject(store, &in, &err, canonicalRoot, reviveId, history))
        return failWith(1, QStringLiteral("%1: %2").arg(file, err));

    out << "restored " << slug << " from " << file << " into " << storePath
        << ", tied to " << canonicalRoot << '\n'
        << "next: run roadmap_log op:\"render\" from " << canonicalRoot
        << " to rewrite its roadmap file\n";
    out.flush();
    return 0;
}
