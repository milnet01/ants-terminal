// ANTS-3809 § 2.1 — the write shape. See roadmapwrite.h for the contract.

#include "roadmapwrite.h"

#include "roadmapparse.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <QStandardPaths>
#include <QStringView>

#include <algorithm>
#include <utility>

namespace RoadmapWrite {

namespace {

// ANTS-5256 — see the forced failure just before store.commit(). Internal linkage:
// the only writer is setForcePostMutateFailForTest() below, which the header
// declares. Mirrors rcdetail::g_forceCounterCommitFail, the seam this project
// already uses for the same job. Never set outside a test.
bool g_forcePostMutateFail = false;

// ANTS-5286 — see setDropFromPostImageForTest(). Never set outside a test.
QString g_dropFromPostImage;

// ANTS-6729 — see setBeforeBeginHookForTest(). Never set outside a test.
std::function<void()> g_beforeBeginHook;
// ANTS-6916 — see setBeforePublishHookForTest(). Never set outside a test.
std::function<void()> g_beforePublishHook;

// Removes every post-image line containing g_dropFromPostImage, so a test can
// make the render look as if it would drop the file's text. A no-op outside
// a test.
void dropFromPostImageForTest(QHash<QString, QString> &postImage) {
    if (g_dropFromPostImage.isEmpty())
        return;
    for (QString &text : postImage) {
        QStringList kept = text.split(u'\n');
        kept.removeIf([](const QString &l) { return l.contains(g_dropFromPostImage); });
        text = kept.join(u'\n');
    }
}


// ANTS-4141 — the ids one file carries, from each bullet's own leading
// `[<PREFIX>-NNNN]` slot.
//
// `idToken` and NOT `id`: BulletRecord::id is positionless, taking the first id
// token found ANYWHERE in the body (roadmapparse.h), so an id-less bullet that
// merely MENTIONS an id would be read as owning it and the guard would refuse a
// render that drops nothing. A file that does not exist yet is one the render
// is about to create, and creating a file drops nothing.
QStringList fileIds(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    QStringList out;
    // ANTS-3771 — deliberately the BARE overload, and INV-13's grep should
    // read this comment rather than flag it. Two reasons, and the second is
    // decisive. This function reads a file that commitAndRender() is about to
    // overwrite, which means the project is MIGRATED — so the file it reads is
    // roadmaprender.cpp's own ants-v1 output, `gfmHere` is false, and the
    // branch a declaration governs cannot run (the same argument INV-6 makes
    // for the store path). And this library links
    // `Qt6::Core Qt6::Sql ants_roadmapparse_lib` and deliberately not
    // ants_core_lib, so ProjectSettings is not reachable from here at all;
    // threading a value down would add a parameter to commitAndRender() and
    // every call site, to carry something that cannot change the answer.
    const auto bullets = RoadmapParse::parseBullets(QString::fromUtf8(f.readAll()));
    out.reserve(bullets.size());
    for (const RoadmapParse::BulletRecord &b : bullets) {
        if (!b.idToken.isEmpty())
            out.append(b.idToken);
        // ANTS-5087 — a pass heading has no leading id slot, so idToken is
        // never set and a hand-added pass block was invisible to the guard.
        // Its id is the one synthesised from the designator, which is also
        // the id the store holds for it.
        else if (RoadmapRender::isPassHeadings(b.format))
            out.append(b.id);
    }
    return out;
}

// Named in the refusal. Capped because the divergence this guard was written
// for is ~200 ids wide and a refusal is not a report: the count is the size of
// the problem, the names are the entry point into it. Both the divergence
// guard's refusal and the Layman-gate refusal use this cap.
constexpr int kNameCap = 25;

// ANTS-4615 — the content of a line with its STYLING removed: lowercase
// alphanumeric words, joined by single spaces, with the status vocabulary
// dropped. `- OK **LOTTO-0001** Headline.` and `- 📋 [LOTTO-0001] **Headline.**`
// both reduce to `lotto 0001 headline`, which is what makes them recognisable
// as the same line in two dialects. Emoji, brackets, asterisks and pipes are
// all non-alphanumeric and fall out for free.
// `keepInProgress` leaves the two-word status in, for text a line break may
// split it across.
QString contentKey(QStringView line, bool keepInProgress = false) {
    // ANTS-6907 — its own vocabulary, not RoadmapParse::kStatuses: it holds
    // other dialects' words (ok, wip, doing) and leaves out `shipped`, so
    // reading the table would change the key of every line holding them.
    static const QSet<QString> kStatusWords = {
        QStringLiteral("ok"),      QStringLiteral("todo"),
        QStringLiteral("wip"),     QStringLiteral("done"),
        QStringLiteral("doing"),   QStringLiteral("deferred"),
        QStringLiteral("planned"), QStringLiteral("considered"),
        QStringLiteral("dropped"),   // ANTS-4977
    };
    // ANTS-5286 — a task-list checkbox is status, not text. Its `x` is a letter,
    // so `- [x] Done thing.` keyed as `x done thing` and never matched its
    // ants-v1 twin: every completed github-task-list bullet read as lost text.
    {
        const QStringView t = line.trimmed();
        if (t.size() >= 5 && (t[0] == u'-' || t[0] == u'*' || t[0] == u'+')
            && t[1] == u' ' && t[2] == u'[' && t[4] == u']'
            && (t[3] == u' ' || t[3] == u'x' || t[3] == u'X'))
            line = t.mid(5);
    }
    QString out, tok;
    const auto flush = [&] {
        if (tok.isEmpty()) return;
        // `in-progress` is one status word in two tokens.
        if (!keepInProgress && tok == QLatin1String("progress") &&
            (out == QLatin1String("in") || out.endsWith(QLatin1String(" in")))) {
            out.chop(out.size() == 2 ? 2 : 3);
        } else if (!kStatusWords.contains(tok)) {
            if (!out.isEmpty()) out += u' ';
            out += tok;
        }
        tok.clear();
    };
    for (const QChar c : line) {
        if (c.isLetterOrNumber()) tok += c.toLower();
        else flush();
    }
    flush();
    return out;
}

constexpr int kLostTextCap = 20;
// ANTS-5382 — lines of drift_sample. Small: it is there to show the KIND of
// difference, and the counts above still say how much there is.
constexpr int kDriftSampleCap = 10;

// ANTS-5382 — the text from the first `## ` heading on. Everything above it is
// the header: the title, the preamble and the generated-file banner.
QStringView bodyAfterHeader(QStringView text) {
    if (text.startsWith(u"## ")) return text;
    const qsizetype at = text.indexOf(u"\n## ");
    return at < 0 ? QStringView() : text.mid(at + 1);
}

// What the file holds that `want` (the store alone) does not reproduce, split
// by whether the line's TEXT survives in some other styling: Drift's fields,
// plus the files that lost text. `cause` is set only by measureDrift().
struct DriftBreakdown : Drift {
    // ANTS-4947 — the files that lost TEXT, so the publish can keep a copy of
    // each. Per file rather than a flag, because a project renders into several
    // and only the ones that actually lose prose are worth keeping.
    QStringList lostFiles;
};

// Adds `d`'s line counts into `into`. The one place a new drift kind is summed.
void addDriftCounts(Drift &into, const Drift &d) {
    into.total        += d.total;
    into.restyled     += d.restyled;
    into.repunctuated += d.repunctuated;
    into.restructured += d.restructured;
    into.lost         += d.lost;
    into.gained       += d.gained;   // ANTS-5350
}

// ANTS-4695 — the line with trailing sentence punctuation and surrounding
// whitespace removed. Two lines equal under this but unequal when trimmed
// differ ONLY in how they end, which is what the Layman: parse does on
// purpose (roadmapparse.cpp drops one trailing period for ANTS-1154 INV-4).
// contentKey() cannot see that difference at all -- it strips every
// non-alphanumeric -- so such a line scored as a dialect restyle, and a
// caller reading `discarded_text_lines: 0` was told their prose was
// untouched while thirty of their sentences were about to change.
QString terminalPunctStripped(QStringView line) {
    QString t = line.trimmed().toString();
    while (!t.isEmpty()) {
        const QChar c = t.back();
        if (c == u'.' || c == u',' || c == u';' || c == u':'
            || c == u'!' || c == u'?')
            t.chop(1);
        else
            break;
    }
    return t;
}

// ANTS-4965 — the line with every whitespace character removed.
QString withoutWhitespace(QStringView line) {
    QString out;
    out.reserve(line.size());
    for (const QChar c : line)
        if (!c.isSpace()) out.append(c);
    return out;
}

// ANTS-4462 / ANTS-4465 — how far `have` (the file on disk) has drifted from
// `want` (what the store alone renders), counted in lines.
//
// A MULTISET of lines, not a diff. Two reasons, and neither is about saving
// effort. An LCS over a 20k-line file is O(n·m) and this runs on every write.
// And the answer a caller needs is "how much text is at stake", which a
// multiset gives exactly: a line the render MOVED is present on both sides and
// scores nothing, so a reflow does not read as data loss, while a line only the
// file has (a hand-edit about to be overwritten) and a line only the render has
// (a hand-DELETION about to be undone) each score one. Both directions count,
// because a deletion silently reverted is the same class of surprise as an
// insertion silently dropped, and reporting only one arm would hand a session
// that hand-deleted a stale line a clean bill of health.
//
// ANTS-4615 — and split by whether the line's TEXT survives. `total` keeps the
// meaning above exactly; `restyled` and `lost` classify the FILE's own lines
// only, so they do not sum to it.
DriftBreakdown driftLines(const QString &have, const QString &want) {
    DriftBreakdown d;
    QHash<QStringView, int> tally;
    const QList<QStringView> wantLines = QStringView(want).split(u'\n');
    tally.reserve(wantLines.size());
    for (QStringView l : wantLines)
        ++tally[l];

    QList<QStringView> fileOnly;
    QList<int> fileOnlyAt;   // ANTS-5327 — each line's index in the file
    int at = 0;
    for (QStringView l : QStringView(have).split(u'\n')) {
        const auto it = tally.find(l);
        if (it != tally.end() && it.value() > 0)
            --it.value();
        else {
            fileOnly.append(l);   // the file holds it; the render will not
            fileOnlyAt.append(at);
        }
        ++at;
    }
    d.total = static_cast<int>(fileOnly.size());
    for (auto it = tally.cbegin(); it != tally.cend(); ++it)
        d.total += it.value();   // the render holds it; the file had lost it

    // Content keys of the lines only the RENDER has. A file-only line whose key
    // is among them is the same text in another dialect — the render is about
    // to restyle it, not delete it. Each match is consumed so two file lines
    // cannot both be excused by one render line.
    // ANTS-4695 — keep the render lines themselves, not just a count, so a
    // match can be compared against the twin that excused it. A count alone
    // cannot tell a dialect restyle from a punctuation edit to the author's
    // own prose, and those are different answers to the question the caller
    // is actually asking.
    QHash<QString, QList<QStringView>> renderKeys;
    for (auto it = tally.cbegin(); it != tally.cend(); ++it)
        for (int n = 0; n < it.value(); ++n)
            renderKeys[contentKey(it.key())].append(it.key());

    // ANTS-5327 — lines with no twin, held back until the reflow check below.
    QList<std::pair<int, QStringView>> unmatched;
    for (qsizetype i = 0; i < fileOnly.size(); ++i) {
        const QStringView l = fileOnly.at(i);
        const auto k = renderKeys.find(contentKey(l));
        if (k != renderKeys.end() && !k.value().isEmpty()) {
            const QStringView twin = k.value().takeLast();
            if (d.sample.size() < kDriftSampleCap)   // ANTS-5382
                d.sample.append({l.toString(), twin.toString()});
            // ANTS-4965 — same characters, different spacing: an indent or an
            // aligned column the render is about to flatten. A benign dialect
            // restyle changes characters, so it never lands here.
            if (l != twin && withoutWhitespace(l) == withoutWhitespace(twin))
                ++d.restructured;
            else if (terminalPunctStripped(l) == terminalPunctStripped(twin)
                && l.trimmed() != twin.trimmed())
                ++d.repunctuated;
            else
                ++d.restyled;
            continue;
        }
        // Blank and whitespace-only lines are layout, not text. Counting them
        // as lost prose would bury the one line that matters under the noise
        // this item exists to remove.
        if (l.trimmed().isEmpty()) continue;
        // ANTS-5286 — nor is a line with no letter or digit, such as a `---`
        // rule a convert drops by design (roadmap_convert INV-13). It holds no
        // text to lose, and counting it would refuse every such convert.
        if (std::none_of(l.begin(), l.end(),
                         [](QChar c) { return c.isLetterOrNumber(); }))
            continue;
        unmatched.append({fileOnlyAt.at(i), l});
    }

    // ANTS-5327 — a line with no twin may still survive as a REFLOW: the render
    // splits a head line carrying its body into head plus continuation, inserts
    // a synthesised id, or re-wraps a paragraph. No single render line matches
    // then, yet every word is still there. So test adjacent unmatched lines as
    // one run against the render's whole word stream, and a failed run line by
    // line. Under three words stays lost: a short phrase can occur by chance
    // in a large render, and a missed loss costs more than a false alarm here.
    // Both keyings, `in progress` dropped and kept: a file line broken between
    // the two words matches only with them kept.
    QString streams[2];   // built only when some line has no twin
    const auto survives = [&](QStringView text) {
        for (const bool keep : {false, true}) {
            const QString key = contentKey(text, keep);
            if (key.count(u' ') < 2) continue;
            QString &stream = streams[keep];
            if (stream.isEmpty())
                stream = QLatin1Char(' ') + contentKey(want, keep) + QLatin1Char(' ');
            if (stream.contains(QLatin1Char(' ') + key + QLatin1Char(' ')))
                return true;
        }
        return false;
    };
    const auto lose = [&](QStringView l) {
        ++d.lost;
        if (d.sample.size() < kDriftSampleCap)   // ANTS-5382 — no render twin
            d.sample.append({l.toString(), QString()});
        if (d.lostText.size() < kLostTextCap)
            d.lostText.append(l.trimmed().toString());
    };
    for (qsizetype s = 0; s < unmatched.size();) {
        qsizetype e = s + 1;
        while (e < unmatched.size()
               && unmatched.at(e).first == unmatched.at(e - 1).first + 1)
            ++e;
        QString run;
        for (qsizetype i = s; i < e; ++i) {
            run += unmatched.at(i).second;
            run += u'\n';
        }
        if (survives(run)) {
            d.restyled += static_cast<int>(e - s);
        } else {
            for (qsizetype i = s; i < e; ++i) {
                const QStringView l = unmatched.at(i).second;
                if (e - s > 1 && survives(l)) ++d.restyled;
                else lose(l);
            }
        }
        s = e;
    }
    // ANTS-5350 — render lines no file line matched: what the render adds.
    // ANTS-5382 — sampled in sorted order, so the same drift samples the same
    // lines on every call (renderKeys is a hash).
    QStringList gainedLines;
    for (auto it = renderKeys.cbegin(); it != renderKeys.cend(); ++it)
        for (QStringView r : it.value())
            if (!r.trimmed().isEmpty()) {
                ++d.gained;
                gainedLines.append(r.toString());
            }
    gainedLines.sort();
    for (const QString &r : std::as_const(gainedLines)) {
        if (d.sample.size() >= kDriftSampleCap) break;
        d.sample.append({QString(), r});
    }
    // ANTS-5382 — the sections match line for line, so every difference sits
    // in the header. A reflowed body line is not sampled (it has no one twin),
    // but it leaves the bodies unequal, so it can never pass as header-only.
    d.headerOnly = d.total > 0 && bodyAfterHeader(have) == bodyAfterHeader(want);
    return d;
}

// The whole check, over the files a render would rewrite. A file that does not
// exist yet is one the render is about to CREATE, and creating a file destroys
// nothing — so it is skipped rather than counted as wholly discarded.
DriftBreakdown externalDrift(const QHash<QString, QString> &preImage) {
    DriftBreakdown all;
    bool everyDriftInHeader = true;   // ANTS-5382
    for (auto it = preImage.cbegin(); it != preImage.cend(); ++it) {
        QFile f(it.key());
        if (!f.open(QIODevice::ReadOnly))
            continue;
        const DriftBreakdown d =
            driftLines(QString::fromUtf8(f.readAll()), it.value());
        addDriftCounts(all, d);
        if (d.lost > 0)
            all.lostFiles.append(it.key());
        for (const QString &t : d.lostText)
            if (all.lostText.size() < kLostTextCap) all.lostText.append(t);
        for (const auto &row : d.sample)                     // ANTS-5382
            if (all.sample.size() < kDriftSampleCap) all.sample.append(row);
        if (d.total > 0 && !d.headerOnly) everyDriftInHeader = false;
    }
    all.headerOnly = all.total > 0 && everyDriftInHeader;
    return all;
}

// ANTS-5087 — how many discarded-text backups the directory keeps. Nothing
// removed one before this, so it grew for the life of the install, on the home
// drive, holding copies of files the user never asked to keep.
//
// A COUNT and not an age: it needs no clock, and it gives "how far back can I
// recover?" an answer that does not depend on when you ask. The directory is
// machine-global, like the store, so the cap is shared across projects.
constexpr int kDiscardedFileCap = 200;

// Oldest first, by modification time — QFile::copy stamps the copy with the
// time it was made, so mtime IS when this backup was taken.
//
// Called AFTER the copies, never before: a write must not delete a backup to
// make room for one that then fails to copy. Best-effort throughout, for the
// same reason keepDiscarded is — a prune that cannot run must not fail a write
// that is otherwise correct.
void pruneDiscarded(const QString &dir) {
    QDir d(dir);
    // QDir::Time sorts NEWEST first, so everything at or past the cap is the
    // tail to drop.
    const QFileInfoList files =
        d.entryInfoList({QStringLiteral("*.bak")}, QDir::Files, QDir::Time);
    for (int i = kDiscardedFileCap; i < files.size(); ++i)
        QFile::remove(files.at(i).absoluteFilePath());
}

// ANTS-4947 — keep the file the publish is about to overwrite.
//
// Only the LOST arm reaches here. A restyled or repunctuated line survives in
// the render in another form, so the store still holds its content; a `lost`
// line is by driftLines()'s own definition text the render reproduces in NO
// styling, which makes the file on disk its only copy. Reporting that in a
// capped twenty-line echo and then destroying it leaves a caller retyping their
// own prose out of a response they may already have dropped.
//
// Written OUTSIDE the project, deliberately. A sibling file would appear in
// `git status` every time this fires, in a repository the caller is typically
// mid-commit on — which is how a safety net becomes something people delete on
// sight. GenericDataLocation is the same root RoadmapStore uses, and this
// library already links only Qt6::Core and Qt6::Sql, so it costs no link edge.
//
// Best-effort: a backup that cannot be written must not fail a write that is
// otherwise correct. The envelope names what was kept, so an empty list says
// nothing was — never that nothing was at stake, which the caller reads from
// `discarded_text_lines` as before.
QStringList keepDiscarded(const QStringList &paths) {
    QStringList kept;
    if (paths.isEmpty())
        return kept;
    const QString base =
        QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (base.isEmpty())
        return kept;
    const QString dir = base + QStringLiteral("/ants-terminal/discarded");
    if (!QDir().mkpath(dir))
        return kept;
    // One stamp for the whole publish, so the files of a single write sort
    // together rather than straddling a second boundary.
    const QString stamp =
        QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmsszzz"));
    for (const QString &path : paths) {
        // The basename alone collides across projects — every one of them calls
        // it ROADMAP.md — so the absolute path is hashed in. Short: this
        // disambiguates, it does not authenticate.
        const QString tag = QString::fromLatin1(
            QCryptographicHash::hash(path.toUtf8(), QCryptographicHash::Sha256)
                .toHex()
                .left(8));
        const QString out = QStringLiteral("%1/%2.%3.%4.bak")
                                .arg(dir, QFileInfo(path).fileName(), tag, stamp);
        if (QFile::exists(out))
            QFile::remove(out);
        if (QFile::copy(path, out))
            kept.append(out);
    }
    pruneDiscarded(dir);
    return kept;
}

// The pre-image both drift checks measure against — measureDrift() and
// commitAndRender()'s step 0 — so the two can never answer differently: a dry
// render of the store as it stands, in `dialect`. Empty when the render fails
// or produces nothing.
//
// ANTS-4628 — under an ENGAGED EMPTY gate scope, so this diagnostic render
// judges nothing. An unset scope would gate it on the whole project, so on
// exactly the projects carrying legacy debt the pre-image came back empty and
// the drift check silently did not run.
QHash<QString, QString> renderPreImage(RoadmapStore &store, qint64 projectId,
                                       const QString &projectRoot,
                                       const QString &liveRoadmapPath,
                                       const QString &dialect) {
    RoadmapRender::Options pre;
    pre.liveRoadmapPath = liveRoadmapPath;
    pre.dialect = dialect;
    pre.dryRun = true;
    pre.gateScope = QSet<qint64>{};
    QHash<QString, QString> preImage;
    if (!RoadmapRender::render(store, projectId, projectRoot, pre, nullptr, &preImage))
        preImage.clear();
    return preImage;
}

// ANTS-4681 — the files the last publish wrote, when every one is still
// byte-identical on disk and the store has not changed since. Such a file is a
// render of the store as it stands, so it holds no hand-edit and no id the
// store never imported: the pre-image comparison and the divergence guard can
// only find nothing in it, and both cost a whole-project pass. nullopt — the
// full checks run — when there is no stamp, an older stamp with no file list,
// or anything has moved.
std::optional<QSet<QString>> filesUnchangedSincePublish(RoadmapStore &store,
                                                        qint64 projectId,
                                                        const QString &projectRoot,
                                                        const QString &liveRoadmapPath) {
    const auto liveAbs = RoadmapRender::resolveLivePath(projectRoot, liveRoadmapPath);
    const auto stamp = liveAbs ? RoadmapRender::readPublishStamp(*liveAbs) : std::nullopt;
    if (!stamp || stamp->files.isEmpty())
        return std::nullopt;
    QSet<QString> unchanged;
    for (auto it = stamp->files.cbegin(); it != stamp->files.cend(); ++it) {
        QFile f(it.key());
        if (!f.open(QIODevice::ReadOnly)
            || QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256) != it.value())
            return std::nullopt;
        unchanged.insert(it.key());
    }
    const auto digest = store.contentDigest(projectId);
    if (!digest || *digest != stamp->storeSha256)
        return std::nullopt;
    return unchanged;
}

// The Layman gate's refusal. The gate names only the items THIS write touched
// (ANTS-4628). The prose names at most kNameCap of them, states the true total
// and points at `gate_failures`, which carries every id (ANTS-5267).
QString gateRefusal(const QStringList &gateFailures) {
    const QStringList namedGate = gateFailures.mid(0, kNameCap);
    return QStringLiteral("the roadmap render refuses this write: %1 open "
                          "item(s) it touches carry no Layman: line (%2%3). Give "
                          "each one a one-sentence summary — a note sets the column "
                          "when `Layman:` is first on its own line, whichever line of "
                          "the note that is, so it can ride along in this same call. "
                          "Only items this "
                          "write touches are judged; the project's other items "
                          "are not, and cannot block it.")
        .arg(gateFailures.size())
        .arg(namedGate.join(QStringLiteral(", ")),
             gateFailures.size() > namedGate.size()
                 ? QStringLiteral(", +%1 more — the full list is "
                                  "in `gate_failures`")
                       .arg(gateFailures.size() - namedGate.size())
                 : QString());
}

// ANTS-4141's divergence guard (see the header): the ids the files `dry` would
// rewrite hold today that `dry` does not render, sorted. Empty when nothing
// would be dropped.
QStringList idsTheRenderWouldDrop(const RoadmapRender::Outcome &dry,
                                  const std::optional<QSet<QString>> &stamped) {
    // Ids are compared folded, as the store compares them: a hand edit that
    // changes only an id's case drops nothing.
    QSet<QString> rendered;
    for (const QString &id : dry.renderedIds)
        rendered.insert(RoadmapParse::foldId(id));
    QStringList dropped;
    QSet<QString> seen;
    // ANTS-5016 — an unchanged file is still a published file whose ids
    // count, so the guard reads both halves and its coverage is unchanged.
    const QStringList owned = dry.filesWritten + dry.filesUnchanged;
    for (const QString &path : owned) {
        if (stamped && stamped->contains(path))   // ANTS-4681
            continue;
        for (const QString &id : fileIds(path)) {
            if (rendered.contains(RoadmapParse::foldId(id)) || seen.contains(id))
                continue;
            seen.insert(id);
            dropped.append(id);
        }
    }
    std::sort(dropped.begin(), dropped.end());
    return dropped;
}

// The divergence guard's refusal, naming at most kNameCap of the ids.
QString wouldDropRefusal(const QStringList &dropped) {
    const QStringList named = dropped.mid(0, kNameCap);
    return QStringLiteral(
               "the roadmap render would DELETE %1 bullet(s) the store "
               "has never imported: %2%3. Nothing was written and the "
               "store is rolled back. To bring them in, delete each "
               "from the file and re-file it with roadmap_log "
               "op:\"append\", passing id_hint to keep an id above the "
               "counter (ANTS-6712). roadmap_migrate also imports "
               "them, but it re-imports every item, so dry-run it "
               "first and read what it would change.")
        .arg(dropped.size())
        .arg(named.join(QStringLiteral(", ")),
             dropped.size() > named.size()
                 ? QStringLiteral(", +%1 more")
                       .arg(dropped.size() - named.size())
                 : QString());
}

}  // namespace

void setForcePostMutateFailForTest(bool on) { g_forcePostMutateFail = on; }
void setDropFromPostImageForTest(const QString &needle) { g_dropFromPostImage = needle; }
void setBeforeBeginHookForTest(std::function<void()> hook) { g_beforeBeginHook = std::move(hook); }
void setBeforePublishHookForTest(std::function<void()> hook) { g_beforePublishHook = std::move(hook); }


// ANTS-4803 — publish in the dialect the project was MIGRATED FROM, read from
// the store rather than declared by the caller. A caller that chose would be a
// second place for the answer to be wrong, and publishing a pass-headings
// project in bullet form would rewrite the whole file into a dialect its own
// reader does not recognise. '' is a pre-bump row and means ants-v1, which is
// what an empty dialect selects in the render.
// ANTS-5087 — nullopt means the LOOKUP FAILED, which is not the same as "no
// dialect recorded" and must not be published as one. The error was discarded
// here and a failure returned an empty string, which the render reads as
// ants-v1: a transient SQL error while reading this one row would have
// rewritten a pass-headings roadmap into bullet form, the exact loss the
// comment above says the store-side lookup exists to prevent. An absent ROW
// still means ants-v1, unchanged — that is the pre-bump case.
// ANTS-4462 — the read half. Deliberately the SAME pre-image render and the
// SAME externalDrift() the write path runs at step 0, so "is my file in sync?"
// and "what would this write overwrite?" can never answer differently. A second
// implementation would be a second answer.
//
// No transaction: render() only reads, and wrapping it would make a read-only
// query contend with writers on the machine-global store.
std::optional<Drift> measureDrift(RoadmapStore &store, qint64 projectId,
                                  const QString &projectRoot,
                                  const QString &liveRoadmapPath) {
    // ANTS-5087 — a dialect the store could not be asked for is no answer, and
    // this check would otherwise report drift computed against the wrong
    // emission. Nothing to report is the honest result.
    const auto dialect = RoadmapRender::dialectOf(store, projectId);
    if (!dialect)
        return std::nullopt;

    const QHash<QString, QString> preImage =
        renderPreImage(store, projectId, projectRoot, liveRoadmapPath, *dialect);
    if (preImage.isEmpty())
        return std::nullopt;
    Drift out = externalDrift(preImage);   // drops lostFiles, which is the write path's
    if (out.total > 0) {
        // ANTS-5381 — compare each side with what the last publish recorded.
        // ANTS-5879 — under the path render() stamped, not the raw option.
        const auto liveAbs = RoadmapRender::resolveLivePath(projectRoot, liveRoadmapPath);
        const auto stamp = liveAbs ? RoadmapRender::readPublishStamp(*liveAbs)
                                   : std::nullopt;
        QFile live(liveAbs.value_or(QString()));
        const auto digest = store.contentDigest(projectId);
        if (!stamp || !digest || !live.open(QIODevice::ReadOnly)) {
            out.cause = QStringLiteral("unknown");
        } else {
            const bool fileMoved =
                QCryptographicHash::hash(live.readAll(), QCryptographicHash::Sha256)
                != stamp->fileSha256;
            const bool storeMoved = *digest != stamp->storeSha256;
            out.cause = fileMoved && storeMoved ? QStringLiteral("file_and_store")
                      : fileMoved               ? QStringLiteral("file")
                      : storeMoved              ? QStringLiteral("store")
                                                : QStringLiteral("renderer");
        }
    }
    return out;
}

namespace {

// ANTS-7418 (F162) — commitAndRender's three drift measurements, one function
// each. `checked` false is "nobody looked", never "clean".
struct DriftReading {
    DriftBreakdown drift;
    bool checked = false;
};

// Step 0, before the mutation: the file against a render of the store as it
// stands. Files the publish stamp vouches for need none (ANTS-4681); an
// unreadable dialect skips it (ANTS-5087), since measuring against the wrong
// emission would report every line of the file as drift.
DriftReading preImageDrift(RoadmapStore &store, qint64 projectId,
                           const QString &projectRoot, const QString &liveRoadmapPath,
                           bool stamped) {
    DriftReading r;
    if (stamped) {
        r.checked = true;
        return r;
    }
    const auto dialect = RoadmapRender::dialectOf(store, projectId);
    if (!dialect)
        return r;
    const QHash<QString, QString> preImage =
        renderPreImage(store, projectId, projectRoot, liveRoadmapPath, *dialect);
    if (!preImage.isEmpty()) {
        r.drift = externalDrift(preImage);
        r.checked = true;
    }
    return r;
}

// ANTS-5286 — the AfterMutation path: the file against the render that will
// replace it.
DriftReading postImageDrift(QHash<QString, QString> &postImage) {
    DriftReading r;
    if (postImage.isEmpty())
        return r;
    dropFromPostImageForTest(postImage);
    r.drift = externalDrift(postImage);
    r.checked = true;
    return r;
}

// ANTS-4681 — a file this render owns that the stamp does not cover had no
// pre-image taken, so it is measured against this render. That can also count
// this write's own lines: it over-reports, never under-reports. nullopt when
// the stamp covers every file. externalDrift() skips a file not yet written.
std::optional<DriftBreakdown> unstampedFileDrift(const QHash<QString, QString> &postImage,
                                                 const QSet<QString> &stamped) {
    QHash<QString, QString> uncovered;
    for (auto it = postImage.cbegin(); it != postImage.cend(); ++it)
        if (!stamped.contains(it.key()))
            uncovered.insert(it.key(), it.value());
    if (uncovered.isEmpty())
        return std::nullopt;
    return externalDrift(uncovered);
}

}  // namespace

Result commitAndRender(RoadmapStore &store, qint64 projectId,
                       const QString &projectRoot,
                       const QString &liveRoadmapPath, bool dryRun,
                       const std::function<bool(QString *)> &mutate,
                       RoadmapRender::Outcome *outcome,
                       QString *error, LaymanGate gate, DriftBasis basis) {
    if (error)
        error->clear();

    // A rollback that itself refuses is folded into the caller's failure rather
    // than reported. SQLite leaves the transaction open when a COMMIT fails, so
    // the rollback is the right call and normally succeeds; rollback() "refuses
    // when none is open", so the one case where it does not is the one where
    // there is nothing left to roll back. Reporting a second failure there
    // would tell the caller about the recovery instead of about the fault —
    // hence no error argument, which also keeps *error holding the real fault.
    const auto rollbackAndReturn = [&store](Result r) {
        store.rollback();
        return r;
    };

    // Step 0 — ANTS-4462 / ANTS-4465, the PRE-IMAGE. Render the store as it
    // stands, before the mutation touches it, and measure how far the file on
    // disk has drifted from it.
    //
    // Why a second render and not a diff of the one below: the step-3 render
    // runs AFTER the mutation, so its text differs from the file by the change
    // this call was made to write. Diffing that would flag every healthy write.
    // The pre-image differs from the file by nothing BUT what arrived from
    // outside the store — a hand-edit (ANTS-4465) or a store that fell behind
    // the file (ANTS-4462's data-loss half) — which is the one question worth
    // asking a moment before the publish overwrites it.
    //
    // Nor is raw mtime a substitute: this sequence writes the store and THEN
    // the file, so after every healthy write the file is the newer of the two
    // and an mtime test reports stale on every project.
    //
    // Diagnostic only. A failure here is swallowed — `error` is deliberately
    // not passed, so a pre-image that cannot be built leaves the caller's own
    // error channel clean — and the write proceeds with
    // `externalEditsChecked:false`, which reads as "nobody looked" rather than
    // as "clean". Refusing on drift was considered and rejected: it is the
    // render_gate_unmet shape, where one hand-edit anywhere bricks every op on
    // the project, and these two items ask to be TOLD, not blocked.
    const bool measureBefore = (basis == DriftBasis::BeforeMutation);
    // ANTS-4681 — files the publish stamp vouches for need neither the
    // pre-image nor the divergence guard's reparse; see the helper.
    const auto stamped = measureBefore
        ? filesUnchangedSincePublish(store, projectId, projectRoot, liveRoadmapPath)
        : std::nullopt;
    DriftReading reading = measureBefore
        ? preImageDrift(store, projectId, projectRoot, liveRoadmapPath, stamped.has_value())
        : DriftReading{};

    // Step 1 — ANTS-5087. BEGIN IMMEDIATE opens HERE, after the pre-image, so
    // the write transaction spans the validating render only, which is what
    // ANTS-3809 § 4 says it spans. The pre-image reads the store as it stands
    // and the mutation has not run, so the measurement is identical on either
    // side of this line; all that changes is how long the lock is held. It was
    // held across two render walks and externalDrift()'s file reparse.
    // ANTS-6729 — test only. Run a copy: the hook may clear itself.
    if (const auto hook = g_beforeBeginHook)
        hook();
    if (!store.begin(error))
        return Result::StoreFailed;

    // ANTS-4947 — filled only once the commit has succeeded and the publish is
    // about to run, so a dry run and every aborted write leave it empty. That is
    // the ANTS-4463 tense rule applied to a file: nothing was overwritten, so
    // nothing was kept.
    QStringList keptBackups;

    // ANTS-4844 — filled in the one window where the mutated rows exist; see
    // RoadmapRender::Outcome::touchedBullets.
    QMap<QString, QString> touchedBullets;

    // Every Outcome that leaves this function carries the measurement, so the
    // envelope sees it whichever render produced the rest of the fields. It
    // only fills the caller's *outcome; writing the files is step 8. It
    // reads `reading` and `keptBackups` when CALLED, so the dry render's call
    // reports no backups and the published render's call reports them.
    const auto reportOutcome = [&](const RoadmapRender::Outcome &o) {
        if (!outcome)
            return;
        *outcome = o;
        const DriftBreakdown &drift = reading.drift;
        outcome->externalEditsChecked     = reading.checked;
        outcome->externalEditLines        = drift.total;
        outcome->externalRestyledLines    = drift.restyled;
        outcome->externalRepunctuatedLines = drift.repunctuated;
        outcome->externalRestructuredLines = drift.restructured;
        outcome->externalTextLines        = drift.lost;
        outcome->externalLostText         = drift.lostText;
        outcome->externalLostTextTruncated = drift.lost > drift.lostText.size();
        outcome->externalLostBackups      = keptBackups;
        outcome->touchedBullets           = touchedBullets;   // ANTS-4844
    };

    // Step 2 — the op's own store writes.
    if (!mutate(error))
        return rollbackAndReturn(Result::StoreFailed);

    // Step 3 — validate with a DRY render, before the commit. This is the
    // ordering INV-1 is about: render() commits its own files, so validating
    // with the real one would leave files staged behind a store that then
    // rolled back.
    // ANTS-5087 — refuse rather than guess. This is the dialect the file is
    // REWRITTEN in, so a lookup that failed used to fall back to ants-v1 and
    // publish a pass-headings roadmap as bullets — the whole file, into a
    // dialect its own reader does not recognise, with ok:true. The store is
    // rolled back and nothing is written.
    const auto dialect = RoadmapRender::dialectOf(store, projectId);
    if (!dialect) {
        if (error && error->isEmpty()) {
            *error = QStringLiteral("the roadmap store could not be asked which "
                                    "dialect project %1 was migrated from; "
                                    "nothing was written")
                         .arg(projectId);
        }
        return rollbackAndReturn(Result::StoreFailed);
    }

    RoadmapRender::Options opts;
    opts.liveRoadmapPath = liveRoadmapPath;
    opts.dialect = *dialect;
    opts.dryRun = true;
    // ANTS-4628 / ANTS-3758 § 2.5 — the Layman gate judges what THIS write
    // touched, taken from the store rather than declared by the caller. Read
    // after mutate() and before the commit, which is the only window in which
    // the set is both complete and still present.
    //
    // Whole-project scoping was withdrawn because it is self-blocking: the gate
    // runs after the mutation, so on a project carrying legacy debt every write
    // was refused by items it never touched — the repairs included, which is
    // ANTS-4434's deadlock. An `op:render` mutates nothing, so this set is
    // empty and it publishes, which is how a project that has never been
    // rendered gets its ids into the file at all (ANTS-4628).
    opts.gateScope = store.itemsWrittenSinceBegin();
    // ANTS-5256 — op:"convert" only. The scope above is correct and stays
    // correct; what the exemption says is that the RULE does not apply to a
    // migration. Offenders come back in Outcome::laymanMissing and the render
    // publishes. See RoadmapRender::Options::laymanGateAdvisory.
    opts.laymanGateAdvisory = (gate == LaymanGate::Exempt);

    // ANTS-4844 — the rendered bullet for each item this write touched, taken
    // in the SAME window and for the same reason the scope above is: after
    // mutate() and before the commit is the only point at which the mutated row
    // exists. A dry run rolls back before this function returns, so an envelope
    // builder rendering the bullet afterwards would render the PRE-write state
    // — a preview that is confidently wrong, which is the defect this fixes
    // rather than reproduces.
    //
    // op:"flip" EDITS an existing bullet where op:"append" adds a new one, so it
    // is the higher-stakes of the two and had the weaker preview: the only way
    // to see what it produced was to run it for real and read the file back,
    // which is what dry_run exists to avoid.
    //
    // Per DIALECT, because the two emit different blocks and rendering an
    // ants-v1 bullet for a pass-headings project would preview text that file
    // will never contain (ANTS-4803).
    //
    // Capped: a flip_batch can touch many items, and an unbounded echo would
    // put the whole project in an envelope. The cap is silent because the
    // per-item bullets are an aid, not an accounting array — `flipped[]`
    // already names every item the batch touched.
    {
        constexpr int kMaxTouchedBullets = 25;
        // ANTS-7266 — in item_pk order, so the capped echo shows the same
        // items every run; a QSet's order moves with the hash seed.
        QList<qint64> scope(opts.gateScope->cbegin(), opts.gateScope->cend());
        std::sort(scope.begin(), scope.end());
        for (qint64 pk : std::as_const(scope)) {
            if (touchedBullets.size() >= kMaxTouchedBullets)
                break;
            const auto row = store.readItem(pk, nullptr);
            if (!row || row->id.isEmpty())
                continue;
            touchedBullets.insert(row->id, RoadmapRender::itemText(*row, *dialect));
        }
    }

    // The dry render itself. Its text is the post-image the AfterMutation and
    // stamped measurements read; a pre-image alone needs none.
    const bool wantPostImage = !measureBefore || stamped.has_value();
    QHash<QString, QString> postImage;
    RoadmapRender::Composition built;   // ANTS-6916 — what step 8 publishes
    const auto dry = RoadmapRender::render(store, projectId, projectRoot, opts, error,
                                           wantPostImage ? &postImage : nullptr, &built);
    if (!dry)
        return rollbackAndReturn(Result::RenderFailed);
    if (!measureBefore)
        reading = postImageDrift(postImage);   // replaces step 0's, which this path skipped
    if (stamped)
        if (const auto unstamped = unstampedFileDrift(postImage, *stamped))
            reading.drift = *unstamped;
    // Set before the gate check: GateUnmet's envelope is built from
    // `gateFailures`, so the refusal path needs the Outcome as much as the
    // success path does.
    reportOutcome(*dry);

    // Step 4 — the Layman gate.
    if (!dry->gateFailures.isEmpty()) {
        if (error && error->isEmpty())
            *error = gateRefusal(dry->gateFailures);
        return rollbackAndReturn(Result::GateUnmet);
    }

    // Step 5 — ANTS-4141's divergence guard. See the header for why this sits
    // here and what it deliberately does not cover. Before `dryRun` returns, so
    // a preview reports the refusal a real call would hit, as the gate above
    // already does.
    if (const QStringList dropped = idsTheRenderWouldDrop(*dry, stamped);
        !dropped.isEmpty()) {
        if (error)
            *error = wouldDropRefusal(dropped);
        return rollbackAndReturn(Result::WouldDrop);
    }

    // Step 6 — the caller wanted a preview. Everything above ran, so *outcome
    // carries the whole would-be result; nothing is committed on either the
    // store or the file (INV-7).
    // A dry run's success returns through the rollback too.
    if (dryRun)
        return rollbackAndReturn(Result::Ok);

    // ANTS-5256 — test-only, and the last statement before the point of no
    // return, which is the whole point: everything above it really ran, so
    // a failure here exercises the rollback of a COMPLETED mutation.
    //
    // It exists because the two invariants that need this window (convert's
    // INV-2 inert-on-failure and INV-4 ids-stable-across-commit) used to force
    // their failure with the render's Layman gate, and this item exempted
    // convert from that gate — so both cases would have gone green by losing
    // their trigger rather than by holding. Borrowing whichever business rule
    // happens to refuse today is what made them fragile; a seam named for the
    // window cannot be invalidated by a rule change.
    if (g_forcePostMutateFail) {
        if (error && error->isEmpty())
            *error = QStringLiteral("forced post-mutate failure (test seam)");
        return rollbackAndReturn(Result::StoreFailed);
    }

    // ANTS-6916 — read inside the write transaction, after this write's own
    // rows, where no other connection can commit; an equal reading at the
    // publish proves the store still holds what the dry render built. Read
    // after the commit, another session's commit could land first and pass
    // for this one's.
    const auto builtAt = store.writeMark();

    // Step 7 — commit the store.
    if (!store.commit(error))
        return rollbackAndReturn(Result::StoreFailed);

    // ANTS-4947 — the last moment the overwritten text still exists. After the
    // render below, the only copy of a `lost` line is whatever was kept here.
    keptBackups = keepDiscarded(reading.drift.lostFiles);

    // Step 8 — publish the dry render's text; RoadmapRender::publish()
    // renders again only if another session committed since (ANTS-6916). The
    // store is committed from here on and STAYS so on failure: see the header
    // for why leaving the file stale-behind is the deliberate answer rather
    // than a gap.
    if (const auto hook = g_beforePublishHook)
        hook();
    opts.dryRun = false;
    const auto published = RoadmapRender::publish(store, projectId, projectRoot, opts,
                                                  built, builtAt, error);
    if (published)
        reportOutcome(*published);
    if (!published || !published->committed) {
        if (error && error->isEmpty()) {
            *error = published
                ? QStringLiteral("the roadmap store committed, but the render wrote "
                                 "only %1 of its files; re-run the render")
                      .arg(published->filesWritten.size())
                : QStringLiteral("the roadmap store committed, but the render did "
                                 "not run; re-run the render");
        }
        return Result::PublishFailed;
    }
    return Result::Ok;
}

} // namespace RoadmapWrite
