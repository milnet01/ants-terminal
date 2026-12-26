// ANTS-3758 — the roadmap render. Spec: docs/specs/ANTS-3758-roadmap-render.md

#include "roadmaprender.h"

#include "configbackup.h"     // ConfigWriteLock — ANTS-6483's publish lock

#include "passheadingwrite.h"   // ANTS-4803 — the pass-headings emission
#include "roadmapparse.h"
#include "roadmapstore.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

namespace RoadmapRender {

namespace testing {
void (*beforePublishWrite)() = nullptr;
std::atomic<int> compositions{0};
}  // namespace testing

namespace {

bool fail(QString *error, const QString &msg) {
    if (error)
        *error = msg;
    return false;
}

}  // namespace  (ANTS-3793 — emojiFor is exported; see roadmaprender.h)

QString emojiFor(const QString &status) {
    for (const RoadmapParse::LifecycleStatus &st : RoadmapParse::kStatuses)
        if (status == QLatin1String(st.word))
            return QString::fromUtf8(st.glyph);
    return QString();
}

bool isOpen(const QString &status) {
    for (const RoadmapParse::LifecycleStatus &st : RoadmapParse::kStatuses)
        if (status == QLatin1String(st.word))
            return st.open;
    return false;
}

namespace {

// roadmap-data-model.md § 7.5's membership, for the FILE: every item except an
// `internal` one (ANTS-4977 published `dropped`). Deliberately not exported:
// the store-built read seam keeps an `internal` item, because BulletRecord has
// no visibility field and filtering on one would give roadmap_query a concept
// it has never had (roadmap_read_seam INV-2).
bool isRenderable(const RoadmapStore::ItemWrite &it) {
    return it.visibility != QLatin1String("internal");
}

constexpr QLatin1String kLaymanLabel("Layman:");

// Continuation lines carry two spaces, per roadmap-format.md § 3.5's example.
void appendIndented(QStringList *out, const QString &text) {
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString &l : lines)
        out->append(l.isEmpty() ? QString() : QStringLiteral("  ") + l);
}

// ANTS-4582 — the terminating stop belongs to the FORMAT, not the value.
// roadmap-format.md § 3.5 calls `Evidence:` out as the one key rendered
// WITHOUT one, which makes the stop the format's on every key that gets it.
// So a value that already ends in one is given no second: the parse chops
// exactly one (roadmapparse.cpp, ANTS-3764), and emitting one terminator
// either way is what keeps that pair symmetric. Appending unconditionally
// produced `...that filed it..` on every render of a source supplied as a
// sentence, and the file is generated, so no hand edit could remove it.
QString withStop(const QString &value) {
    return value.endsWith(QLatin1Char('.')) ? value : value + QLatin1Char('.');
}

} // namespace

// ANTS-4803 — the pass-headings dialect's item emission, the sibling of
// bulletText() below.
//
// Deliberately much thinner than the bullet form, and that asymmetry is the
// format's, not an omission. A `#### Pass` block carries a designator, a
// headline, a Status keyword and free body prose; it has no slot for the id
// bracket, the status EMOJI, or the Kind / Source / Lanes / Layman trailers,
// which is exactly what roadmap_log's `pass` argument already documents about
// appending one. Emitting them would produce a file the reader
// (parsePassHeadingBullets) does not read back as it was written, which is the
// one thing a render must not do.
//
// The designator is recovered from the synthesised id, the only place the
// store keeps it.
QString passBlockText(const RoadmapStore::ItemWrite &it) {
    const QString pass = PassHeadingWrite::designatorFromPassId(it.id);
    QString block = PassHeadingWrite::formatPassBlock(
        pass, it.headline.simplified(),
        PassHeadingWrite::passStatusKeyword(it.status), it.body);
    // ANTS-4079 § 2.5 — the dialect's link lines, `- **Blocked-by**: …`,
    // directly after the block's Status line, where import reads them.
    QStringList links;
    for (const QString &type : RoadmapParse::authoredLinkTypes()) {
        const QStringList ids = it.authoredLinks.value(type);
        if (!ids.isEmpty())
            links << QStringLiteral("- **%1**: %2")
                         .arg(RoadmapParse::linkKeyForType(type), ids.join(QStringLiteral(", ")));
    }
    if (links.isEmpty())
        return block;
    QStringList lines = block.split(QLatin1Char('\n'));
    static const QRegularExpression statusLine(
        QStringLiteral("^\\s*[-*]\\s*\\*\\*Status\\*\\*\\s*:"),
        QRegularExpression::CaseInsensitiveOption);
    qsizetype at = 1;   // after the heading when a block has no Status line
    for (qsizetype i = 1; i < lines.size(); ++i)
        if (statusLine.match(lines.at(i)).hasMatch()) { at = i + 1; break; }
    for (qsizetype k = 0; k < links.size(); ++k)
        lines.insert(at + k, links.at(k));
    return lines.join(QLatin1Char('\n'));
}

QString withoutStop(const QString &value) {
    return value.endsWith(QLatin1Char('.')) ? value.chopped(1) : value;
}

QString laymanForStore(const QString &value) {
    return withoutStop(value);
}

QString laymanRendered(const QString &stored) {
    if (stored.endsWith(QLatin1Char('!')) || stored.endsWith(QLatin1Char('?')))
        return stored;
    return stored + QLatin1Char('.');
}

QString priorityLine(const RoadmapParse::Priority &priority) {
    const QString band = QStringLiteral("Priority: %1").arg(priority.band);
    // The Layman rule for the stop: the parse drops exactly one.
    return priority.reason.isEmpty()
        ? band + QLatin1Char('.')
        : band + QStringLiteral(" — ") + laymanRendered(priority.reason);
}

// One bullet in full § 3.5 form.
QString bulletText(const RoadmapStore::ItemWrite &it) {
    // ANTS-5087 — the five decisions, made once, in the one place that owns
    // them. The reasoning for each rider is in trailerLines() below.
    return bulletText(it, trailerLines(it));
}

bool isPassHeadings(const QString &dialect) {
    return dialect == QLatin1String("pass-headings");
}

QString itemText(const RoadmapStore::ItemWrite &it, const QString &dialect) {
    return isPassHeadings(dialect) ? passBlockText(it) : bulletText(it);
}

std::optional<QString> dialectOf(RoadmapStore &store, qint64 projectId, QString *error) {
    QString err;
    const auto row = store.readProject(projectId, &err);
    if (row)
        return row->sourceFormat;
    // The store's readers set `err` when the QUERY failed and leave it
    // untouched when the query ran and matched nothing.
    if (!err.isEmpty()) {
        if (error)
            *error = err;
        return std::nullopt;
    }
    return QString();
}

QString bulletText(const RoadmapStore::ItemWrite &it, const TrailerLines &emitted) {
    return bulletLines(it, emitted).join(QLatin1Char('\n'));
}

QStringList bulletLines(const RoadmapStore::ItemWrite &it, const TrailerLines &emitted) {
    QStringList lines;
    QString head = QStringLiteral("- ") + emojiFor(it.status);
    if (!it.id.isEmpty())
        head += QStringLiteral(" [") + it.id + QLatin1Char(']');
    // ANTS-4484 — simplified(), not verbatim. A newline inside the stored
    // headline would emit its continuation at COLUMN 0, where markdown reads
    // `+ …` as a new list item and the bullet visibly splits; the next parse
    // then attributes that bullet's trailers to the fragment. The migration's
    // ingest stops NEW rows carrying one, but every store migrated before that
    // still holds them — so the render refuses to emit one rather than trusting
    // the column, and an already-poisoned row is repaired by the next write
    // instead of corrupting the file again.
    head += QStringLiteral(" **") + it.headline.simplified() + QStringLiteral("**");
    lines.append(head);

    if (!it.body.isEmpty()) {
        QString body = it.body;
        if (emitted.plainLaymanAt >= 0) {
            body.insert(emitted.plainLaymanAt + kLaymanLabel.size(), QStringLiteral("**"));
            body.insert(emitted.plainLaymanAt, QStringLiteral("**"));
        }
        appendIndented(&lines, body);
    }
    if (emitted.layman)
        appendIndented(&lines, QStringLiteral("**Layman:** ") + laymanRendered(it.layman));
    // Required piece (INV-12).
    if (emitted.kind)
        appendIndented(&lines, QStringLiteral("Kind: ") + withStop(it.kind));
    if (emitted.source)
        appendIndented(&lines, QStringLiteral("Source: ") + withStop(it.source));
    if (emitted.priority)
        appendIndented(&lines, priorityLine(RoadmapStore::priorityOf(it)));
    if (emitted.lanes)
        appendIndented(&lines, QStringLiteral("Lanes: ") + withStop(it.lanes.join(QStringLiteral(", "))));
    // Rendered WITHOUT a trailing period: paths contain dots, so a sentence
    // period would read as part of the last path (roadmap-format.md § 3.5).
    if (emitted.evidence)
        appendIndented(&lines, QStringLiteral("Evidence: ") + it.evidence.join(QStringLiteral(", ")));
    // ANTS-4079 § 2.5 — the authored links, composed from the rows (and any id
    // extras kept unresolved), after every other trailer, in the type order
    // of § 2.1. Import removes these lines from the body, so they never render
    // twice.
    for (const QString &type : RoadmapParse::authoredLinkTypes()) {
        const QStringList ids = it.authoredLinks.value(type);
        if (!ids.isEmpty())
            appendIndented(&lines, RoadmapParse::linkKeyForType(type) + QStringLiteral(": ")
                                       + withStop(ids.join(QStringLiteral(", "))));
    }

    return lines;
}

QString withPlainLaymanLabel(const QString &text) {
    const QString bold = QStringLiteral("**") + kLaymanLabel + QStringLiteral("**");
    QStringList lines = text.split(QLatin1Char('\n'));
    for (QString &line : lines) {
        const qsizetype at = line.indexOf(bold, 0, Qt::CaseInsensitive);
        if (at < 0 || !line.left(at).trimmed().isEmpty()) continue;
        line.remove(at + bold.size() - 2, 2);
        line.remove(at, 2);
    }
    return lines.join(QLatin1Char('\n'));
}

QStringList TrailerLines::keys() const {
    QStringList out;
    if (layman)   out << QStringLiteral("layman");
    if (kind)     out << QStringLiteral("kind");
    if (source)   out << QStringLiteral("source");
    if (priority) out << QStringLiteral("priority");
    if (lanes)    out << QStringLiteral("lanes");
    if (evidence) out << QStringLiteral("evidence");
    return out;
}

// ANTS-3808 § 2.3, amended by ANTS-4505 — each trailer key is emitted from its
// column UNLESS the body already DECLARES that key line-initially, WHATEVER the
// value. Presence, not value equality, and the reversal is a change in the
// world rather than a change of mind. Value equality was one-directional: the
// render appends its block at the END of the bullet and the parser takes the
// last line-initial match, so once a column held a wrong value it wrote that
// value to the tail, the next migration read it back, and a human correcting
// the real trailer line in place was silently ignored, permanently. The file is
// the authoring surface; an edit to it that can never take effect is a defect
// however canonical the column is.
//
// What made presence unsafe has been closed since: `rlBodyShadows()` refuses
// the only two ops that set a column independently of the body they ship with
// (append / append_batch), ANTS-4504 masks inline code spans so a QUOTED key
// declares nothing, and `anchored` keeps a mid-sentence mention from
// suppressing at all. Stored bodies carry no indent (§ 2.1), so `anchored` is
// exact for all five keys.
//
// INV-12 still holds as written on either rule: it asserts against the RENDERED
// TEXT, and whichever branch the test takes, the required `Kind:` piece is in
// the output exactly once. `offset >= 0` is what keeps that true — an ABSENT
// key must never suppress, or the required line would vanish.
TrailerLines trailerLines(const RoadmapStore::ItemWrite &it) {
    // One accessor call per bullet, reused across all five comparisons: calling
    // it per key would be five passes and up to thirty matches per bullet.
    const RoadmapParse::TrailerValues tv = RoadmapParse::trailerValuesIn(it.body);
    const auto shadows = [](const RoadmapParse::TrailerMatch &m) {
        return m.offset >= 0 && m.anchored;
    };

    TrailerLines out;
    // The base rule for all five: the column has a value and the body does not
    // already declare that key at a line start.
    out.layman   = !it.layman.isEmpty()   && !shadows(tv.layman);
    if (shadows(tv.layman)) {
        const qsizetype at = it.body.lastIndexOf(
            kLaymanLabel, tv.layman.offset - 1, Qt::CaseInsensitive);
        if (at >= 0 && (at == 0 || it.body.at(at - 1) != QLatin1Char('*')))
            out.plainLaymanAt = at;
    }
    // ANTS-4505 — one rule for the two list-valued keys too, where they used to
    // need their own. They compared ELEMENT BY ELEMENT because comparing a
    // pre-split string against a joined column diverges on separator spacing
    // alone — a hazard of comparing values at all. Presence compares none, so
    // `tv.lanesList` / `tv.evidenceList` are no longer read here; they stay on
    // the accessor for their other consumers.
    out.lanes    = !it.lanes.isEmpty()    && !shadows(tv.lanes);
    out.evidence = !it.evidence.isEmpty() && !shadows(tv.evidence);
    out.priority = it.priority && RoadmapParse::priorityIn(it.body).band == 0;

    // The `kind` rider, and it is not symmetry-breaking for its own sake:
    // matchLastIn() takes `kind` only among candidates the vocabulary
    // recognises, but when NO capture is recognised it returns the last match
    // RAW, so that makeItem()'s unmapped branch still sees it. Under presence
    // that raw capture would suppress — a residual whose only line-initial
    // `Kind:` is an unrecognised fragment would drop the recognised column
    // line, leave the fragment as the file's only `Kind:`, and the next parse
    // would adopt it, degrading the column one migration at a time with nothing
    // reporting it. The other four keys have no closed value set, so there is no
    // "unrecognised" state for them to be in.
    out.kind = !(shadows(tv.kind) && RoadmapParse::isRecognisedKind(tv.kind.value));

    // ANTS-4065 § 2.4 — a `source` the IMPORT supplied is not written back into
    // the file. `roadmap-format.md` § 3.5.3 makes `planned` the default, so
    // rendering it turns "this bullet said nothing" into "this bullet says
    // planned", and the next import reads it as asserted: 363 lines the first
    // real migration invented.
    //
    // The test is `!= "defaulted"`, NOT `== "asserted"`, and the direction is
    // the whole finding. `provenance` is NOT NULL DEFAULT '{}', so a row written
    // by anything other than makeItem() — roadmap_log op:append, for one —
    // carries no `source` key at all; tested for equality with "asserted" every
    // such row would silently lose its Source: line. ABSENT provenance means
    // "not a defaultable field", never "defaulted".
    //
    // Scoped to `source` alone. `layman`, `lanes` and `evidence` never carry a
    // provenance entry, so a rule phrased over "not asserted" would suppress
    // three fields § 3.5 defines — a larger loss than the one this prevents.
    const bool assertedSource =
        it.provenance.value(QStringLiteral("source")).toString()
            != QLatin1String("defaulted");
    out.source = !it.source.isEmpty() && !shadows(tv.source) && assertedSource;

    return out;
}

// ANTS-4555 — a store-backed roadmap file is generated, but nothing in it
// said so, and it is a normal tracked file whose name invites editing; a hand
// edit is discarded by the next write. One comment line under the format
// marker says so in the file itself, where a person or a session reads it. It
// renders as nothing, and a re-import that carries it into the root intro is
// not given a second copy.
QString generatedNotice() {
    return QStringLiteral("<!-- ") + RoadmapParse::kGeneratedNoticeTag
         + QStringLiteral(". Edit it with roadmap_log; hand edits are discarded by "
                          "the next write. -->");
}

// The same window withGeneratedNotice() searches: the notice sits directly
// under the format marker, or opens a pass-headings file.
bool hasGeneratedNotice(const QString &text) {
    return RoadmapParse::headLineWith(text.left(4096).split(QLatin1Char('\n')),
                                      RoadmapParse::kGeneratedNoticeTag) >= 0;
}

namespace {

// The status legend is stored STRUCTURED (roadmap-data-model.md § 5.1 — status
// value → that project's wording), so rendering it is the inverse of the
// migration's parse, not a verbatim replay: emitting `project.legend`'s JSON
// into markdown would publish a JSON object. Key order is
// RoadmapParse::kStatuses', which the export also uses, so two renders of one
// store agree (INV-7) and a re-load reproduces the same object (INV-1).
//
// ANTS-4977 — no legend migrated before 🚫 existed holds `dropped`, so a
// stored legend that lacks it gets a default row. A project with no stored
// legend still renders none.
QString renderLegend(const QJsonObject &legend) {
    QStringList lines;
    if (legend.isEmpty())
        return QString();
    for (const RoadmapParse::LifecycleStatus &st : RoadmapParse::kStatuses) {
        const QString key = QLatin1String(st.word);
        const QString glyph = QString::fromUtf8(st.glyph);
        if (!legend.contains(key)) {
            if (key == QLatin1String("dropped"))
                lines.append(QStringLiteral("- ") + glyph
                             + QStringLiteral(" Dropped (closed, not done)"));
            continue;
        }
        lines.append(QStringLiteral("- ") + glyph + QLatin1Char(' ')
                     + legend.value(key).toString());
    }
    return lines.join(QLatin1Char('\n'));
}

// § 3.1's marker. The live file REPLAYS it out of the synthetic root's intro;
// only a file with no root section of its own is given this constant (see the
// per-file assembly below).
QString formatMarker() {
    return QString(RoadmapParse::kFormatMarker);
}

// ANTS-5501 — `atTop` is the pass-headings case: that dialect carries no
// format marker (ANTS-5230), so the notice opens the file instead. It stays
// an HTML comment, which detectRoadmapFormat() reads past.
QString withGeneratedNotice(const QString &text, bool atTop = false) {
    QStringList lines = text.split(QLatin1Char('\n'));
    if (RoadmapParse::headLineWith(lines, RoadmapParse::kGeneratedNoticeTag) >= 0)
        return text;
    const int markerAt = RoadmapParse::headLineWith(lines, RoadmapParse::kFormatMarkerName);
    if (markerAt < 0) {
        if (!atTop)
            return text;
        lines.insert(0, QString());
        lines.insert(0, generatedNotice());
        return lines.join(QLatin1Char('\n'));
    }
    lines.insert(markerAt + 1, generatedNotice());
    return lines.join(QLatin1Char('\n'));
}

// ANTS-5638 — roadmap-format.md § 3.5.1's header mark, on the line directly
// under the notice. A mark already there is replaced, and an empty `markLine`
// removes it, so the line always comes fresh from the store and never twice.
QString withIdMark(const QString &text, const QString &markLine) {
    QStringList lines = text.split(QLatin1Char('\n'));
    const int i = RoadmapParse::headLineWith(lines, RoadmapParse::kGeneratedNoticeTag);
    if (i < 0)
        return text;
    // The literal repeats roadmapparse.cpp's kIdMarkOpen, which is private there.
    const bool had = i + 1 < lines.size()
        && lines.at(i + 1).startsWith(QLatin1String("<!-- ants-roadmap-id-high-water:"));
    if (had && markLine.isEmpty())
        lines.removeAt(i + 1);
    else if (had)
        lines[i + 1] = markLine;
    else if (!markLine.isEmpty())
        lines.insert(i + 1, markLine);
    return lines.join(QLatin1Char('\n'));
}

bool hasMarkerInHead(const QString &text) {
    return RoadmapParse::headLineWith(text.split(QLatin1Char('\n')),
                                      RoadmapParse::kFormatMarkerName) >= 0;
}

// ANTS-3832 — a `table` element is the one kind the render SERIALISES rather
// than replays. Its payload is roadmap-data-model.md § 5.2's canonical
// {header, rows} JSON, not the author's bytes, so emitting it verbatim (as
// § 2.2 used to say) writes raw JSON where the rows belong.
//
// The separator row is delimiter rather than content, so the migration never
// stored one and it is synthesised here. A cell is spelled by
// RoadmapParse::escapeTableCell(), which the migration's reader inverts
// exactly — the escaping has to be invertible or INV-1's round-trip fails on
// the first pipe-bearing cell. A newline cannot be spelled in a GFM row
// invertibly at all, which is why it is folded to `<br>` at the WRITE boundary
// (roadmap_log's bundle_row) and never reaches here.
QString tableRow(const QJsonArray &cells) {
    QStringList out;
    out.reserve(int(cells.size()));
    for (const QJsonValue &c : cells)
        out.append(RoadmapParse::escapeTableCell(c.toString()));
    return QStringLiteral("| ") + out.join(QStringLiteral(" | ")) + QStringLiteral(" |");
}

// A payload the store accepted but this cannot render is corrupt, and the
// render REFUSES it rather than emitting a malformed table — the same posture
// INV-9 takes on a store that disagrees with itself, and the one that would
// have caught this defect had it existed.
std::optional<QString> tableText(const QString &payload, QString *error) {
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(payload.toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        fail(error, QStringLiteral("table payload is not a JSON object: %1").arg(pe.errorString()));
        return std::nullopt;
    }
    const QJsonObject o = doc.object();
    const QJsonArray header = o.value(QStringLiteral("header")).toArray();
    const QJsonArray rows = o.value(QStringLiteral("rows")).toArray();
    if (header.isEmpty()) {
        fail(error, QStringLiteral("table payload carries no \"header\" columns"));
        return std::nullopt;
    }

    QStringList lines;
    lines.append(tableRow(header));
    lines.append(QStringLiteral("|") + QStringLiteral(" --- |").repeated(int(header.size())));
    for (int i = 0; i < rows.size(); ++i) {
        const QJsonArray cells = rows.at(i).toArray();
        if (cells.size() != header.size()) {
            // ANTS-5386 — say which row, by number and first cell, or the
            // author cannot find it. An unescaped `|` is the usual cause.
            fail(error, QStringLiteral("table row %1 (first cell \"%2\") has %3 "
                                       "cells against %4 columns")
                            .arg(i + 1)
                            .arg(cells.isEmpty() ? QString()
                                                 : cells.at(0).toString().left(60))
                            .arg(cells.size()).arg(header.size()));
            return std::nullopt;
        }
        lines.append(tableRow(cells));
    }
    return lines.join(QLatin1Char('\n'));
}

// INV-13. Both source_path and liveRoadmapPath go through this: the live
// roadmap is the one path every project uses, and exempting it would hollow the
// invariant out. Canonicalises BOTH sides — canonicalising only one computes a
// path out of the project (the ANTS-3782 § 2.4 lesson, on the write side).
bool resolveUnderRoot(const QString &root, const QString &rel, bool create,
                      QString *abs, QString *error) {
    if (rel.isEmpty())
        return fail(error, QStringLiteral("empty render path is a refusal, not a default"));

    const QString canonRoot = QFileInfo(root).canonicalFilePath();
    if (canonRoot.isEmpty())
        return fail(error, QStringLiteral("project root does not exist: %1").arg(root));
    const auto underRoot = [&canonRoot](const QString &p) {
        return p == canonRoot || p.startsWith(canonRoot + QLatin1Char('/'));
    };
    const auto escapes = [&]() {
        return fail(error, QStringLiteral("render path escapes the project root: %1").arg(rel));
    };

    const QString joined = QDir::cleanPath(
        QFileInfo(rel).isAbsolute() ? rel : QDir(canonRoot).filePath(rel));
    const QFileInfo fi(joined);

    // ANTS-5087 — containment is decided from the nearest directory that
    // exists, BEFORE any is created. mkpath ran first, so an escaping path
    // created its directories outside the root before being refused, and a
    // dry run created them too.
    QString probe = fi.absolutePath();
    while (!QFileInfo::exists(probe)) {
        const QString up = QFileInfo(probe).absolutePath();
        if (up == probe)
            break;
        probe = up;
    }
    const QString canonProbe = QFileInfo(probe).canonicalFilePath();
    if (canonProbe.isEmpty() || !underRoot(canonProbe))
        return escapes();

    QDir parent = fi.dir();
    if (!parent.exists()) {
        if (!create) {
            // Nothing below the probe exists, so nothing there is a symlink.
            *abs = QDir::cleanPath(canonProbe + QLatin1Char('/')
                                   + QDir(probe).relativeFilePath(fi.absoluteFilePath()));
            return true;
        }
        if (!parent.mkpath(QStringLiteral(".")))
            return fail(error, QStringLiteral("could not create directory: %1").arg(parent.path()));
    }

    const QString canonParent = QFileInfo(parent.path()).canonicalFilePath();
    if (canonParent.isEmpty())
        return fail(error, QStringLiteral("could not resolve directory: %1").arg(parent.path()));

    const QString resolved = QDir(canonParent).filePath(fi.fileName());
    if (!underRoot(resolved))
        return escapes();
    // ANTS-5087 — QSaveFile writes through a symlink to its target, so an
    // existing leaf is judged by where it points.
    if (QFileInfo(resolved).isSymLink()) {
        const QString target = QFileInfo(resolved).canonicalFilePath();
        if (target.isEmpty() || !underRoot(target))
            return escapes();
    }
    if (QFileInfo::exists(resolved) && !QFileInfo(resolved).isFile())
        return fail(error, QStringLiteral("render target is not a regular file: %1").arg(resolved));

    *abs = resolved;
    return true;
}

// The stored legend's markdown block (empty when it has no rows), or nullopt
// with *error set when the stored text does not parse.
//
// ANTS-5087 — a legend that does not parse used to yield an empty object,
// renderLegend() an empty string, and the published file no legend at all: the
// block vanished with nothing said. The next migration then reads a file with
// no legend, and the loss becomes permanent.
//
// Refused rather than reported, because render()'s contract is that the render
// is lossy in MEMBERSHIP only and never in detail. It cannot fire on a healthy
// project: setLegend() takes a QJsonObject, so nothing reachable through the
// store can write a value that fails to parse. One setLegend() call repairs it.
std::optional<QString> legendBlock(const QString &legendText, qint64 projectId,
                                   QString *error) {
    QJsonParseError perr{};
    const QJsonDocument legendDoc = QJsonDocument::fromJson(legendText.toUtf8(), &perr);
    if (perr.error != QJsonParseError::NoError || !legendDoc.isObject()) {
        fail(error,
             QStringLiteral("project %1 holds a status legend this render "
                            "cannot read (%2); publishing would drop it "
                            "from the file and the next migration would "
                            "lose it for good")
                 .arg(projectId)
                 .arg(perr.error != QJsonParseError::NoError
                          ? perr.errorString()
                          : QStringLiteral("not a JSON object")));
        return std::nullopt;
    }
    return renderLegend(legendDoc.object());
}

// ANTS-6483 — taken by every real render from before its first store read to
// after its last file write. false, with *error set, on timeout.
bool lockPublish(std::optional<ConfigWriteLock> &lock, RoadmapStore &store,
                 qint64 projectId, QString *error) {
    lock.emplace(QFileInfo(store.path()).absolutePath()
                     + QStringLiteral("/roadmap-publish-%1").arg(projectId),
                 kPublishLockTimeoutMs);
    if (lock->acquired())
        return true;
    fail(error, QStringLiteral("another publish of this roadmap held its lock for "
                               "%1 s; the roadmap file was not rewritten; re-run the render")
                    .arg(kPublishLockTimeoutMs / 1000));
    return false;
}

// Reads the store and builds every file's text; opens no file. A gate failure
// returns engaged, with gateFailures set and no text.
std::optional<Composition> compose(RoadmapStore &store, qint64 projectId,
                                   const QString &projectRoot, const Options &opts,
                                   QString *error) {
    ++testing::compositions;
    // ANTS-4803 — only the per-ITEM emission differs between dialects.
    const bool passHeadings = isPassHeadings(opts.dialect);

    const auto project = store.readProject(projectId, error);
    if (!project) {
        if (error && error->isEmpty())
            *error = QStringLiteral("no project with id %1").arg(projectId);
        return std::nullopt;
    }

    const auto sections = store.listSectionsOrdered(projectId, error);
    if (!sections)
        return std::nullopt;
    const auto itemRefs = store.listItems(projectId, error);
    if (!itemRefs)
        return std::nullopt;

    // Read every item once, in ONE query (ANTS-3816 / ANTS-5087). The gate, the
    // membership filter and the bullets all need the full row, and listItems()
    // carries only the matching key. This was a readItem() per item — the N+1
    // roadmapstore.h measured as most of an equivalent whole-project read's
    // work, and the N+1 ANTS-3809 § 4 named this reader as the remedy for.
    auto allItems = store.readItems(projectId, error);
    if (!allItems)
        return std::nullopt;

    // Rows are MOVED into itemOf below, not copied: § 4 costs itemOf at about
    // one roadmap's text, and holding the query's copy alongside it would
    // double that for the length of the walk. A moved-from entry stays in
    // allItems as an empty shell, which nothing reads.
    QHash<qint64, RoadmapStore::ItemWrite> itemOf;
    Outcome out;
    for (const RoadmapStore::ItemRef &ref : *itemRefs) {
        // INV-4 — an unfiled item has no element row and so no place in any
        // section. Rendered nowhere and counted nowhere is the silent loss § 2.4
        // refuses to permit, so this is a refusal rather than a skip.
        if (ref.sectionId == 0) {
            fail(error, QStringLiteral("item %1 is filed in no section").arg(ref.idFold));
            return std::nullopt;
        }
        const auto row = allItems->find(ref.itemPk);
        if (row == allItems->end()) {
            // listItems() just named this item_pk, so no row for it is a store
            // inconsistency and not a missing item. readItem() reported this as
            // a bare nullopt with no message, which reached the caller as "the
            // render did not run"; naming it costs nothing.
            fail(error, QStringLiteral("item %1 has no row").arg(ref.idFold));
            return std::nullopt;
        }
        const RoadmapStore::ItemWrite *it = &*row;
        if (!isRenderable(*it)) {
            ++out.itemsExcluded;
            continue;
        }
        // INV-5 — collect every offender rather than stopping at the first:
        // one refusal naming all of them is actionable, a first-failure is not.
        // Who is judged, in order:
        //
        // - Not at all in a pass-headings emission (ANTS-4803): a `#### Pass`
        //   block has no Layman slot, so the gate could never pass there.
        // - Every open item under laymanGateAdvisory (ANTS-5256, ANTS-5330):
        //   op:"convert" collects the same offenders into laymanMissing and
        //   proceeds; the scope does not apply, because its reply says the next
        //   write to ANY of them is refused.
        // - Otherwise only the gate's scope (ANTS-4628 / § 2.5): unset judges
        //   every item; an engaged scope judges its members. Tested as
        //   `!opts.gateScope ||`, not as emptiness, because an engaged EMPTY
        //   scope must judge nothing (the `op:render` case).
        if (!passHeadings && isOpen(it->status) && it->layman.isEmpty()
            && (opts.laymanGateAdvisory || !opts.gateScope
                || opts.gateScope->contains(ref.itemPk))) {
            (opts.laymanGateAdvisory ? out.laymanMissing : out.gateFailures)
                .append(it->id.isEmpty() ? ref.idFold : it->id);
        }
        // Last use of `it` — see the move note above.
        itemOf.insert(ref.itemPk, std::move(*row));
    }

    // ANTS-5256 — sorted whether or not the gate blocks, so the advisory
    // report has the same stable order the refusal has always had.
    std::sort(out.laymanMissing.begin(), out.laymanMissing.end());
    if (!out.gateFailures.isEmpty()) {
        std::sort(out.gateFailures.begin(), out.gateFailures.end());
        out.itemsRendered = int(itemOf.size());
        return Composition{out, {}, {}, {}};   // engaged, no text — INV-5
    }

    // § 2.2 — document order is sectionOrderLess()'s (position, slug), now
    // applied by listSectionsOrdered() at the store surface (ANTS-3818).
    const QVector<RoadmapStore::SectionRow> &ordered = *sections;

    // § 2.3 — route each section to its file, preserving the order above.
    QStringList fileOrder;
    QHash<QString, QVector<RoadmapStore::SectionRow>> byFile;
    for (const RoadmapStore::SectionRow &s : ordered) {
        QString abs;
        if (!resolveUnderRoot(projectRoot, s.sourcePath.value_or(opts.liveRoadmapPath), !opts.dryRun, &abs, error))
            return std::nullopt;
        if (!byFile.contains(abs))
            fileOrder.append(abs);
        byFile[abs].append(s);
    }

    QString liveAbs;
    if (!resolveUnderRoot(projectRoot, opts.liveRoadmapPath, !opts.dryRun, &liveAbs, error))
        return std::nullopt;

    // ANTS-5638 — only the bullet dialect carries the mark: the rebuild that
    // reads it serves ants-v1 alone, and a github-task-list row renders as
    // bullets too, so it reads back as ants-v1 and is served the same way.
    QString idMark;
    if (!passHeadings) {
        const auto pairs = store.idHighWaterMark(projectId, error);
        if (!pairs)
            return std::nullopt;
        idMark = RoadmapParse::formatIdHighWaterMark(*pairs);
    }

    // Every section's elements in one query rather than one per section, and
    // each section's level from the rows already in hand, so INV-9's parent
    // check reads no row per section either.
    const auto elementsOf = store.listProjectElements(projectId, error);
    if (!elementsOf)
        return std::nullopt;
    QHash<qint64, int> levelOf;
    levelOf.reserve(ordered.size());
    for (const RoadmapStore::SectionRow &s : ordered)
        levelOf.insert(s.sectionId, s.level);

    // § 2.8 + § 2.2 — assemble each file. Exactly one blank line between
    // blocks; the file ends with exactly one newline.
    QHash<QString, QString> contentOf;
    for (const QString &path : fileOrder) {
        QStringList blocks;
        bool sawRoot = false;

        // ANTS-4780 — `value()` returns a copy that SHARES with the hash, so
        // a non-const range-for detaches and deep-copies the section vector
        // once per file, on every render. A named const local takes the const
        // begin() instead. Deliberately not std::as_const(byFile.value(path)):
        // that references a temporary this C++20 range-for does not
        // lifetime-extend, which dangles.
        const QVector<RoadmapStore::SectionRow> rows = byFile.value(path);
        for (const RoadmapStore::SectionRow &s : rows) {
            const bool isRoot = s.level == 0;
            if (isRoot) {
                sawRoot = true;
                // Replayed verbatim: it already carries § 3.1's marker and the
                // H1, because the migration builds intros from raw source lines
                // and filters neither. Emitting our own would duplicate both.
                if (!s.intro.isEmpty())
                    blocks.append(s.intro);
                if (!project->legendText.isEmpty() && path == liveAbs) {
                    const auto legend = legendBlock(project->legendText, projectId, error);
                    if (!legend)
                        return std::nullopt;
                    if (!legend->isEmpty())
                        blocks.append(*legend);
                }
            } else {
                // INV-9 — level is emitted, parent_id is only checked.
                if (s.parentId) {
                    int parentLevel = levelOf.value(*s.parentId, -1);
                    if (parentLevel < 0) {
                        const auto parent = store.readSection(*s.parentId, error);
                        if (!parent)
                            return std::nullopt;
                        parentLevel = parent->level;
                    }
                    if (s.level != parentLevel + 1) {
                        fail(error, QStringLiteral("section '%1' has level %2 under a parent at level %3")
                                        .arg(s.slug).arg(s.level).arg(parentLevel));
                        return std::nullopt;
                    }
                }
                blocks.append(QString(s.level, QLatin1Char('#')) + QLatin1Char(' ') + s.title);
                if (!s.intro.isEmpty())
                    blocks.append(s.intro);
            }
            ++out.sectionsRendered;

            // ANTS-3817 widened SectionRow with its own id, so the per-section
            // findSection() and its "vanished between reads" error path are both
            // gone — one read cannot race itself.
            const auto elements = elementsOf->constFind(s.sectionId);
            if (elements == elementsOf->constEnd())
                continue;

            // INV-10 — one pass in stored position order, so narration and
            // tables stay interleaved with items rather than being grouped.
            for (const RoadmapStore::ElementRow &e : *elements) {
                if (e.kind == QLatin1String("item")) {
                    const auto it = itemOf.constFind(e.itemPk);
                    if (it == itemOf.constEnd())
                        continue;   // excluded by INV-4; already counted
                    blocks.append(itemText(*it, opts.dialect));
                    ++out.itemsRendered;
                    if (!it->id.isEmpty())
                        out.renderedIds.append(it->id);   // ANTS-4141
                } else if (e.kind == QLatin1String("table")) {
                    // Serialised, not replayed — the store holds § 5.2's
                    // canonical JSON here rather than the author's bytes
                    // (ANTS-3832).
                    const auto text = tableText(e.payload.value_or(QString()), error);
                    if (!text) {
                        // ANTS-5386 — and which section it is in.
                        if (error)
                            *error = QStringLiteral("section '%1': %2").arg(s.slug, *error);
                        return std::nullopt;
                    }
                    blocks.append(*text);
                } else if (e.payload) {
                    // Narration: verbatim — never re-wrapped, never
                    // re-canonicalised. The store holds the author's bytes and
                    // INV-1 and INV-7 both rest on the render having no
                    // opinion about them.
                    blocks.append(*e.payload);
                }
            }
        }

        QString text = assembleFile(blocks.join(QStringLiteral("\n\n")),
                                    FileHead{passHeadings, sawRoot, path == liveAbs, idMark});
        contentOf.insert(path, text);
    }

    return Composition{out, fileOrder, contentOf, liveAbs};
}

// Writes what compose() built: each file whose bytes changed, then the publish
// stamp. Under dryRun it only reports which files it would write.
std::optional<Outcome> writeComposition(RoadmapStore &store, qint64 projectId,
                                        const Options &opts, const Composition &c,
                                        QString *error) {
    Outcome out = c.outcome;
    const QStringList &fileOrder = c.fileOrder;
    const QHash<QString, QString> &contentOf = c.contentOf;
    const QString &liveAbs = c.liveAbs;

    if (!opts.dryRun && testing::beforePublishWrite)
        testing::beforePublishWrite();

    // ANTS-5016 — a file whose rendered bytes are already on disk is not
    // rewritten. Every owned file used to be rewritten on every write, which
    // bumped the archives' mtimes and named them in filesWritten, so a caller
    // staging from that list staged no-ops. The comparison only reads, so a dry
    // run still changes nothing (INV-14) and reports the split a real pass makes.
    QStringList toWrite;
    for (const QString &path : std::as_const(fileOrder)) {
        QFile current(path);
        if (current.open(QIODevice::ReadOnly)
            && current.readAll() == contentOf.value(path).toUtf8())
            out.filesUnchanged.append(path);
        else
            toWrite.append(path);
    }
    out.filesWritten = toWrite;
    if (opts.dryRun) {
        // INV-14 — nothing is opened, so nothing can change, not even an mtime.
        out.committed = true;
        return out;
    }

    // § 2.7 / INV-6 — stage every file before committing any, so no failure in
    // rendering, gating or serialising can leave a half-updated project.
    std::vector<std::unique_ptr<QSaveFile>> staged;
    staged.reserve(size_t(toWrite.size()));
    // ANTS-4780 — `out.filesWritten = toWrite` above shares toWrite's data, so
    // a non-const loop here would detach it.
    for (const QString &path : std::as_const(toWrite)) {
        auto f = std::make_unique<QSaveFile>(path);
        if (!f->open(QIODevice::WriteOnly | QIODevice::Text)) {
            fail(error, QStringLiteral("could not open %1: %2").arg(path, f->errorString()));
            return std::nullopt;   // pre-commit: nothing has landed
        }
        const QByteArray bytes = contentOf.value(path).toUtf8();
        if (f->write(bytes) != bytes.size()) {
            fail(error, QStringLiteral("could not write %1: %2").arg(path, f->errorString()));
            return std::nullopt;
        }
        staged.push_back(std::move(f));
    }

    // The one window staging cannot close: commit() is per file, so a failure
    // here can land some of them. § 2.7 reports it rather than hiding it — and
    // reporting needs a channel that survives, which nullopt is not.
    QStringList landed;
    for (int i = 0; i < toWrite.size(); ++i) {
        if (!staged[size_t(i)]->commit()) {
            fail(error, QStringLiteral("commit failed for %1 after %2 file(s) had landed")
                            .arg(toWrite.at(i)).arg(landed.size()));
            out.filesWritten = landed;
            out.committed = false;
            return out;   // ENGAGED, so filesWritten survives
        }
        landed.append(toWrite.at(i));
    }

    out.filesWritten = landed;
    out.committed = true;
    // ANTS-5381 — stamped on EVERY committed real render, an unchanged file
    // included: the render just confirmed these bytes are what the store says.
    // ANTS-5879 — keyed by liveAbs, as contentOf is; the raw option can be
    // relative, which never matched and so never stamped.
    if (contentOf.contains(liveAbs))
        writePublishStamp(liveAbs, contentOf, store.contentDigest(projectId));
    return out;
}

// ANTS-6916 — whether `built` still says what the store says: nothing was
// written since `builtAt` was read, and each file resolves, its folders
// created now, to the path the dry render chose without creating them.
bool stillCurrent(RoadmapStore &store, const QString &projectRoot,
                  const Composition &built,
                  const std::optional<RoadmapStore::WriteMark> &builtAt) {
    const auto now = builtAt ? store.writeMark() : std::nullopt;
    if (!now || *now != *builtAt)
        return false;
    for (const QString &path : built.fileOrder) {
        QString abs;
        if (!resolveUnderRoot(projectRoot, path, true, &abs, nullptr) || abs != path)
            return false;
    }
    return true;
}

} // namespace

// A file with no root section of its own has no stored marker to
// replay, so it gets the renderer's constant. INV-8 holds for every
// file either way.
//
// That is a file with no PRE-HEADING CONTENT, not every archive
// (corrected under ANTS-3806, which had read the empty-slug root as one
// row per project). Each source's root takes `ctx.prefix` as its slug —
// "" live, "<M>-<N>" for an archive — so an archive that has a preamble
// stores it and replays it here; `walkSource()` drops the root only
// when its source put nothing in it, and that file lands on this line.
//
// ANTS-5230 — never on a pass-headings file. The marker says
// `ants-roadmap-format: 1`, and detectRoadmapFormat() returns ants-v1
// the moment it sees one, so a published pass-headings roadmap stopped
// reading as itself and every roadmap_query refused. It had been left
// in place because it masked ANTS-5231's compounding Status line;
// formatPassBlock() now fills the author's line as the slot, so the
// two are fixed together.
//
// ANTS-7418 (F163) — the order is fixed: the marker, then the notice under it
// (withGeneratedNotice() places it after the marker), then the id mark under
// the notice (withIdMark() places it after the notice and adds nothing to a
// file without one). The marker is ensured first, so an ants-v1 file always
// has the notice the mark needs.
QString assembleFile(const QString &body, const FileHead &head) {
    QString text = body;
    if (!head.passHeadings && (!head.storedMarker || !hasMarkerInHead(text)))
        text = formatMarker() + QStringLiteral("\n\n") + text;
    text = withGeneratedNotice(text, head.passHeadings);   // ANTS-4555, ANTS-5501
    if (!head.passHeadings && head.live)
        text = withIdMark(text, head.idMark);               // ANTS-5638
    if (!text.endsWith(QLatin1Char('\n')))
        text += QLatin1Char('\n');
    return text;
}

std::optional<Outcome> render(RoadmapStore &store, qint64 projectId,
                              const QString &projectRoot, const Options &opts,
                              QString *error, QHash<QString, QString> *contentOut,
                              Composition *compositionOut) {
    if (error)
        error->clear();
    std::optional<ConfigWriteLock> publishLock;
    if (!opts.dryRun && !lockPublish(publishLock, store, projectId, error))
        return std::nullopt;
    const auto c = compose(store, projectId, projectRoot, opts, error);
    if (!c)
        return std::nullopt;
    if (!c->outcome.gateFailures.isEmpty())
        return c->outcome;   // engaged, filesWritten empty — INV-5
    // ANTS-4462 / ANTS-4465 — before the write phase, so a dry render hands
    // back the same bytes a real one would.
    if (contentOut)
        *contentOut = c->contentOf;
    if (compositionOut)
        *compositionOut = *c;
    return writeComposition(store, projectId, opts, *c, error);
}

std::optional<Outcome> publish(RoadmapStore &store, qint64 projectId,
                               const QString &projectRoot, const Options &opts,
                               const Composition &built,
                               const std::optional<RoadmapStore::WriteMark> &builtAt,
                               QString *error) {
    if (error)
        error->clear();
    std::optional<ConfigWriteLock> publishLock;
    if (!lockPublish(publishLock, store, projectId, error))
        return std::nullopt;
    if (stillCurrent(store, projectRoot, built, builtAt))
        return writeComposition(store, projectId, opts, built, error);
    const auto fresh = compose(store, projectId, projectRoot, opts, error);
    if (!fresh)
        return std::nullopt;
    if (!fresh->outcome.gateFailures.isEmpty())
        return fresh->outcome;
    return writeComposition(store, projectId, opts, *fresh, error);
}

std::optional<QString> resolveLivePath(const QString &projectRoot,
                                       const QString &liveRoadmapPath) {
    QString abs;
    if (!resolveUnderRoot(projectRoot, liveRoadmapPath, false, &abs, nullptr))
        return std::nullopt;
    return abs;
}

QString publishStampPath(const QString &liveAbsPath) {
    const QString base =
        QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (base.isEmpty() || liveAbsPath.isEmpty())
        return {};
    // Every project calls its file ROADMAP.md, so the absolute path is hashed.
    const QByteArray key = QFileInfo(liveAbsPath).absoluteFilePath().toUtf8();
    return QStringLiteral("%1/ants-terminal/render-stamps/%2.json")
        .arg(base, QString::fromLatin1(
                       QCryptographicHash::hash(key, QCryptographicHash::Sha256)
                           .toHex()
                           .left(16)));
}

void writePublishStamp(const QString &liveAbsPath,
                       const QHash<QString, QString> &contentOf,
                       const std::optional<QByteArray> &storeDigest) {
    const QString path = publishStampPath(liveAbsPath);
    if (path.isEmpty())
        return;
    // A digest that could not be taken leaves no stamp, rather than one that
    // would later blame the store for a change it never had.
    if (!storeDigest) {
        QFile::remove(path);
        return;
    }
    const auto sha = [](const QString &text) {
        return QString::fromLatin1(
            QCryptographicHash::hash(text.toUtf8(), QCryptographicHash::Sha256).toHex());
    };
    QJsonObject files;
    for (auto it = contentOf.cbegin(); it != contentOf.cend(); ++it)
        files[it.key()] = sha(it.value());
    QJsonObject o;
    o[QStringLiteral("path")] = QFileInfo(liveAbsPath).absoluteFilePath();
    o[QStringLiteral("file_sha256")] = sha(contentOf.value(liveAbsPath));
    o[QStringLiteral("store_sha256")] = QString::fromLatin1(storeDigest->toHex());
    o[QStringLiteral("files")] = files;
    if (!QDir().mkpath(QFileInfo(path).path()))
        return;
    QSaveFile f(path);
    if (f.open(QIODevice::WriteOnly)) {
        f.write(QJsonDocument(o).toJson(QJsonDocument::Compact));
        f.commit();
    }
}

std::optional<PublishStamp> readPublishStamp(const QString &liveAbsPath) {
    QFile f(publishStampPath(liveAbsPath));
    if (!f.open(QIODevice::ReadOnly))
        return std::nullopt;
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    const auto digest = [](const QJsonValue &v) {
        return QByteArray::fromHex(v.toString().toLatin1());
    };
    PublishStamp s;
    s.fileSha256 = digest(o.value(QStringLiteral("file_sha256")));
    s.storeSha256 = digest(o.value(QStringLiteral("store_sha256")));
    if (s.fileSha256.size() != 32 || s.storeSha256.size() != 32)
        return std::nullopt;
    const QJsonObject files = o.value(QStringLiteral("files")).toObject();
    for (auto it = files.constBegin(); it != files.constEnd(); ++it) {
        const QByteArray d = digest(it.value());
        if (d.size() != 32)
            return std::nullopt;
        s.files.insert(it.key(), d);
    }
    return s;
}

} // namespace RoadmapRender
