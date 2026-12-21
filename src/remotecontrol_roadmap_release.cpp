// ANTS-5315 step 4 — TU 26/30 — roadmap_log op:"place_by_release": file each shipped
// item under the release it shipped in.
// Contract: docs/specs/ANTS-5315-release-sections-migration.md.
//
// Its own TU, beside remotecontrol_roadmap_backfill.cpp, because it is the
// same kind of member: a one-off, store-only migration op that reads git,
// and plans every write before making any.
#include "remotecontrol.h"
#include "remotecontrol_internal.h"
#include "changelogquery.h"
#include "gitwrap.h"
#include "hostexec.h"      // ANTS-5527 — tools run on the host inside a Flatpak
#include "roadmapindex.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <limits>
#include <tuple>

using namespace rcdetail;

namespace {

using RlVerKey = std::tuple<qint64, qint64, qint64>;

// § 2.2 — a release version is exactly X.Y.Z; a `v` is allowed on a tag only.
std::optional<RlVerKey> rlStableKey(const QString &v) {
    static const QRegularExpression rx(QStringLiteral("^(\\d+)\\.(\\d+)\\.(\\d+)$"));
    const auto m = rx.match(v);
    if (!m.hasMatch()) return std::nullopt;
    return RlVerKey{m.captured(1).toLongLong(), m.captured(2).toLongLong(),
                    m.captured(3).toLongLong()};
}

bool rlVersionLess(const QString &a, const QString &b) {
    return rlStableKey(a).value_or(RlVerKey{}) < rlStableKey(b).value_or(RlVerKey{});
}

// ANTS-1878 § 2.3a's ordering key: a patch stream `x` sorts after every
// numbered patch of its minor. create_section uses it via rlReleasePlacement.
RlVerKey rlPlacementKey(const QString &v) {
    const QStringList p = v.split(QLatin1Char('.'));
    const qint64 patch = p.value(2) == QLatin1String("x")
        ? std::numeric_limits<int>::max() : p.value(2).toLongLong();
    return {p.value(0).toLongLong(), p.value(1).toLongLong(), patch};
}

// § 2.2 item 3 — the id a commit subject BEGINS with, read whole (`PASS-43-5`,
// never `PASS-43`), followed by a non-word character or the end of the
// subject. Empty when the subject leads with none.
QString rlSubjectId(const QString &subject) {
    static const QRegularExpression rx(QStringLiteral(
        "^([A-Za-z][A-Za-z0-9_]*-\\d+(?:-\\d+)*(?:-[A-Za-z])?)(?=\\W|$)"));
    const auto m = rx.match(subject);
    return m.hasMatch() ? m.captured(1) : QString();
}

// § 2.2a — the item ids a text cites, literal (`PASS-43-5`) or spelled
// (`Pass 43.2/43.3`), keyed on the project's own prefixes. Only real item ids
// come back, each once, spelled as the store spells it.
class RlCiter {
public:
    explicit RlCiter(const QHash<qint64, RoadmapStore::ItemWrite> &items) {
        static const QRegularExpression prefixOf(QStringLiteral("^(.+?)-\\d"));
        QSet<QString> prefixes;
        for (const auto &it : items) {
            m_ids.insert(it.id.toUpper(), it.id);
            const auto m = prefixOf.match(it.id);
            if (m.hasMatch()) prefixes.insert(QRegularExpression::escape(m.captured(1)));
        }
        if (prefixes.isEmpty()) return;
        const QString alt = QStringList(prefixes.cbegin(), prefixes.cend()).join(QLatin1Char('|'));
        // M.N, not a third number, then an optional `.L` / `-L` letter.
        const QString number =
            QStringLiteral("(\\d+)\\.(\\d+)(?!\\.\\d)(?:[.-]([A-Za-z])(?!\\w))?");
        const auto ci = QRegularExpression::CaseInsensitiveOption;
        m_literal = QRegularExpression(QStringLiteral(
            "(?<![\\w-])((?:%1)-\\d+(?:-\\d+)*(?:-[A-Za-z])?)(?![\\w-])").arg(alt), ci);
        m_spelled = QRegularExpression(
            QStringLiteral("(?<![\\w-])(%1)\\s+").arg(alt) + number, ci);
        m_more  = QRegularExpression(QStringLiteral("\\s*/\\s*") + number);
        m_ready = true;
    }

    QStringList cite(const QString &text) const {
        QStringList out;
        if (!m_ready) return out;
        const auto add = [&](const QString &candidate) {
            const auto it = m_ids.constFind(candidate.toUpper());
            if (it != m_ids.cend() && !out.contains(*it)) out << *it;
        };
        for (auto i = m_literal.globalMatch(text); i.hasNext();) add(i.next().captured(1));
        for (auto i = m_spelled.globalMatch(text); i.hasNext();) {
            const auto m = i.next();
            const QString prefix = m.captured(1);
            // `first` is the capture index of M; N and the letter follow it.
            const auto spelled = [&](const QRegularExpressionMatch &n, int first) {
                QString id = prefix + QLatin1Char('-') + n.captured(first) +
                             QLatin1Char('-') + n.captured(first + 1);
                if (!n.captured(first + 2).isEmpty())
                    id += QLatin1Char('-') + n.captured(first + 2);
                add(id);
            };
            spelled(m, 2);
            // `Pass 43.2/43.3/43.5`: each `/ M.N` straight after cites one more.
            for (qsizetype at = m.capturedEnd(0);;) {
                const auto c = m_more.match(text, at, QRegularExpression::NormalMatch,
                                            QRegularExpression::AnchorAtOffsetMatchOption);
                if (!c.hasMatch()) break;
                spelled(c, 1);
                at = c.capturedEnd(0);
            }
        }
        return out;
    }

private:
    QHash<QString, QString> m_ids;   // upper-cased id -> the store's spelling
    QRegularExpression m_literal, m_spelled, m_more;
    bool m_ready = false;
};

// § 2.2 item 1 — the highest released version in a status text's leading
// clause: the text before its first `. ` or ` — ` outside parentheses.
// Empty when the clause names none.
QString rlStatusVersion(const QString &text, const QSet<QString> &released) {
    static const QString dash = QStringLiteral(" — ");
    qsizetype end = text.size();
    int depth = 0;
    for (qsizetype i = 0; i < text.size() && end == text.size(); ++i) {
        const QChar c = text.at(i);
        if (c == QLatin1Char('(')) ++depth;
        else if (c == QLatin1Char(')')) depth = std::max(0, depth - 1);
        else if (depth == 0 && ((c == QLatin1Char('.') &&
                                 (i + 1 == text.size() || text.at(i + 1).isSpace())) ||
                                QStringView(text).mid(i, dash.size()) == dash))
            end = i;
    }
    static const QRegularExpression ver(
        QStringLiteral("(?<![\\w.])v?(\\d+\\.\\d+\\.\\d+)(?!\\w|\\.\\d)"));
    QString best;
    for (auto it = ver.globalMatch(text.left(end)); it.hasNext();) {
        const QString v = it.next().captured(1);
        if (released.contains(v) && (best.isEmpty() || rlVersionLess(best, v))) best = v;
    }
    return best;
}

// § 2.3 — `0.7.50–0.7.59 — …`: a version, a dash, then another version.
bool rlIsRangeTitle(const QString &title) {
    static const QRegularExpression rx(QStringLiteral(
        "^\\s*v?\\d+\\.\\d+\\.\\d+\\s*[\\x{2013}\\x{2014}-]\\s*v?\\d+\\.\\d+"));
    return rx.match(title).hasMatch();
}

// § 2.3's retitle: the leading version text (everything before the first
// ` — `) moves to the end as ` (<text> wave)`.
QString rlWaveTitle(const QString &title) {
    const QString sep = QStringLiteral(" — ");
    const int at = title.indexOf(sep);
    if (at < 0)
        return QStringLiteral("Release wave (%1)").arg(title.trimmed());
    return QStringLiteral("%1 (%2 wave)")
        .arg(title.mid(at + sep.size()).trimmed(), title.left(at).trimmed());
}

struct RlGitOut {
    QByteArray out;
    bool failed = false;
    QString error;
};

// One git call under the op's shared wall budget (§ 2.5).
RlGitOut rlRunGit(const QString &root, const QStringList &args,
                  const QElapsedTimer &clock, int budgetMs) {
    RlGitOut r;
    QProcess p;
    p.setWorkingDirectory(root);
    p.setProcessChannelMode(QProcess::SeparateChannels);
    HostExec::start(p, QStringLiteral("git"), args);
    if (!p.waitForStarted(2000)) {
        r.failed = true;
        r.error  = QStringLiteral("git failed to start");
        return r;
    }
    while (true) {
        if (clock.elapsed() > budgetMs) {
            p.kill();
            p.waitForFinished(500);
            r.failed = true;
            r.error  = QStringLiteral("git exceeded the %1 s budget").arg(budgetMs / 1000);
            return r;
        }
        if (p.waitForReadyRead(200)) {
            r.out += p.readAllStandardOutput();
            continue;
        }
        if (p.state() == QProcess::NotRunning) {
            r.out += p.readAllStandardOutput();
            break;
        }
    }
    p.waitForFinished(1000);
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        r.failed = true;
        r.error  = QStringLiteral("git %1 exited %2: %3")
                       .arg(args.value(0)).arg(p.exitCode())
                       .arg(QString::fromUtf8(p.readAllStandardError().left(400)).trimmed());
    }
    return r;
}

// § 2.2 item 3 — the tag source.
struct RlTagEvidence {
    QHash<QString, QString> versionOf;   // id -> lowest stable tag containing a commit it leads
    QHash<QString, QString> mentionOf;   // id -> lowest stable tag containing a commit citing it
    QSet<QString> untagged;              // ids a commit no stable tag contains leads or cites
    QHash<QString, QString> tagDate;     // version -> the tag's creator date
    int stableTags = 0;
    bool failed = false;
    QString error;
};

RlTagEvidence rlReadTags(const QString &root, const RlCiter &citer, int budgetMs) {
    RlTagEvidence ev;
    // § 4 — not a git repository: the source gives nothing, and that is no error.
    const GitWrap::Result probe =
        GitWrap::run(root, {QStringLiteral("rev-parse"), QStringLiteral("--git-dir")});
    if (!probe.started || probe.exitCode != 0) return ev;

    QElapsedTimer clock;
    clock.start();
    const auto fail = [&ev](const RlGitOut &g) {
        ev.failed = true;
        ev.error  = g.error;
        return ev;
    };
    // %(*objectname) is an annotated tag's commit; a lightweight tag leaves it empty.
    const RlGitOut refs = rlRunGit(root,
        {QStringLiteral("for-each-ref"),
         QStringLiteral("--format=%(refname:short)%09%(creatordate:short)"
                        "%09%(objectname)%09%(*objectname)"),
         QStringLiteral("refs/tags")}, clock, budgetMs);
    if (refs.failed) return fail(refs);

    // A tag with any suffix (`v1.0.0-rc1`) is not a release (INV-11).
    static const QRegularExpression stable(QStringLiteral("^v?(\\d+\\.\\d+\\.\\d+)$"));
    struct Tag { QString version, date; QByteArray commit; };
    QVector<Tag> tags;
    QSet<QString> seen;
    for (const QByteArray &raw : refs.out.split('\n')) {
        const QList<QByteArray> cols = raw.split('\t');
        const auto m = stable.match(QString::fromUtf8(cols.value(0)));
        if (!m.hasMatch() || seen.contains(m.captured(1))) continue;
        seen.insert(m.captured(1));
        const QByteArray peeled = cols.value(3).trimmed();
        tags.push_back({m.captured(1), QString::fromUtf8(cols.value(1)).trimmed(),
                        peeled.isEmpty() ? cols.value(2).trimmed() : peeled});
    }
    std::sort(tags.begin(), tags.end(), [](const Tag &a, const Tag &b) {
        return rlVersionLess(a.version, b.version);
    });
    ev.stableTags = int(tags.size());

    // ANTS-7352 — one `git log --all` with parents, where a `git log <tag>
    // --not <every lower tag>` per tag spawned T processes over T² arguments.
    // Each tag, lowest first, claims the commits it reaches that no lower tag
    // claimed; a claimed commit's ancestors are all claimed, so the walk stops
    // there. That is the per-tag set, and what no tag claims is the old
    // `--all --not <tags>`: every ref, since a release candidate's tag
    // usually sits on a branch of its own.
    const RlGitOut log = rlRunGit(root,
        {QStringLiteral("log"), QStringLiteral("--all"),
         QStringLiteral("--format=%H%x09%P%x09%s"), QStringLiteral("--")},
        clock, budgetMs);
    if (log.failed) return fail(log);
    struct Commit { QList<QByteArray> parents; QString subject; int tag = -1; };
    QVector<Commit> commits;
    QHash<QByteArray, int> at;
    for (const QByteArray &line : log.out.split('\n')) {
        const int t1 = line.indexOf('\t'), t2 = line.indexOf('\t', t1 + 1);
        if (t1 < 0 || t2 < 0) continue;
        at.insert(line.left(t1), int(commits.size()));
        commits.push_back({line.mid(t1 + 1, t2 - t1 - 1).split(' '),
                           QString::fromUtf8(line.mid(t2 + 1)), -1});
    }

    // onId(id, leads): once for a subject's leading id, once per id it cites.
    const auto subjectInto = [&](const QString &subject, const auto &onId) {
        const QString id = rlSubjectId(subject);
        if (!id.isEmpty()) onId(id, true);
        for (const QString &cited : citer.cite(subject)) onId(cited, false);
    };
    for (int ti = 0; ti < tags.size(); ++ti) {
        const Tag &t = tags.at(ti);
        QVector<int> stack;
        if (const int c = at.value(t.commit, -1); c >= 0) stack.push_back(c);
        while (!stack.isEmpty()) {
            Commit &c = commits[stack.takeLast()];
            if (c.tag >= 0) continue;
            c.tag = ti;
            subjectInto(c.subject, [&](const QString &id, bool leads) {
                QHash<QString, QString> &into = leads ? ev.versionOf : ev.mentionOf;
                if (!into.contains(id)) into.insert(id, t.version);
            });
            for (const QByteArray &p : std::as_const(c.parents))
                if (const int pi = at.value(p, -1); pi >= 0 && commits.at(pi).tag < 0)
                    stack.push_back(pi);
        }
        ev.tagDate.insert(t.version, t.date);
    }
    for (const Commit &c : std::as_const(commits))
        if (c.tag < 0)
            subjectInto(c.subject, [&](const QString &id, bool) { ev.untagged.insert(id); });
    return ev;
}

// § 2.2 item 2 — the changelog source.
struct RlChangelogEvidence {
    QString relPath;                          // empty: no changelog
    QString format;                           // "markdown" or "yaml"
    QHash<QString, QStringList> cited;        // id -> released versions citing it
    QSet<QString> unreleased;                 // ids cited under [Unreleased]
    QSet<QString> versions;                   // every X.Y.Z release entry
    QHash<QString, QString> headingDate;      // version -> ISO date, when ISO
};

// § 2.2 item 2's YAML shape, read line by line rather than as YAML: a
// column-0 `- version: X.Y.Z` opens an entry, its first indented `date:` dates
// it, and every line up to the next column-0 `- ` is its text.
QHash<QString, QString> rlYamlEntries(const QString &yaml, QHash<QString, QString> *dates) {
    static const QRegularExpression open(
        QStringLiteral("^- version:\\s*['\"]?([^'\"\\s#]+)"));
    static const QRegularExpression dated(
        QStringLiteral("^\\s+date:\\s*['\"]?(\\d{4}-\\d{2}-\\d{2})['\"]?\\s*$"));
    QHash<QString, QStringList> lines;
    QString version;
    for (const QString &line : yaml.split(QLatin1Char('\n'))) {
        if (line.startsWith(QLatin1String("- "))) {
            const auto m = open.match(line);
            version = m.hasMatch() ? m.captured(1) : QString();
            if (!version.isEmpty()) lines[version];
            continue;
        }
        if (version.isEmpty()) continue;
        const auto d = dated.match(line);
        if (d.hasMatch() && !dates->contains(version)) dates->insert(version, d.captured(1));
        lines[version] << line;
    }
    QHash<QString, QString> out;
    for (auto it = lines.cbegin(); it != lines.cend(); ++it)
        out.insert(it.key(), it.value().join(QLatin1Char('\n')));
    return out;
}

RlChangelogEvidence rlReadChangelog(const QString &root, const RlCiter &citer) {
    RlChangelogEvidence ev;
    QString path = findChangelogUnder(root);
    if (path.isEmpty()) path = findYamlChangelogUnder(root);
    if (path.isEmpty()) return ev;
    // The extension decides: findChangelogUnder() honours a project's
    // `changelog` setting, which may name a YAML file (RetroDB's does).
    const bool yaml = path.endsWith(QLatin1String(".yaml"), Qt::CaseInsensitive) ||
                      path.endsWith(QLatin1String(".yml"), Qt::CaseInsensitive);
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return ev;
    ev.relPath = QDir(root).relativeFilePath(path);
    ev.format  = yaml ? QStringLiteral("yaml") : QStringLiteral("markdown");
    const QString text = QString::fromUtf8(f.readAll());
    static const QRegularExpression iso(QStringLiteral("^\\d{4}-\\d{2}-\\d{2}$"));
    // Every citation in an entry counts, not only entries under one of the
    // six categories parse() keeps.
    QHash<QString, QString> byVersion;
    if (yaml) {
        byVersion = rlYamlEntries(text, &ev.headingDate);
        for (auto it = byVersion.cbegin(); it != byVersion.cend(); ++it)
            if (rlStableKey(it.key())) ev.versions.insert(it.key());
    } else {
        for (const ChangelogQuery::VersionInfo &v : ChangelogQuery::parse(text, QString()).versions) {
            if (v.unreleased || !rlStableKey(v.version)) continue;
            ev.versions.insert(v.version);
            if (iso.match(v.date.trimmed()).hasMatch())
                ev.headingDate.insert(v.version, v.date.trimmed());
        }
        byVersion = ChangelogQuery::sectionTextByVersion(text);
    }
    for (auto it = byVersion.cbegin(); it != byVersion.cend(); ++it) {
        const bool unreleased = !yaml && it.key() == QLatin1String("Unreleased");
        if (!unreleased && !rlStableKey(it.key())) continue;
        for (const QString &id : citer.cite(it.value())) {
            if (unreleased) {
                ev.unreleased.insert(id);
            } else {
                QStringList &vs = ev.cited[id];
                if (!vs.contains(it.key())) vs << it.key();
            }
        }
    }
    return ev;
}

// place_by_release's refusal: rlErr, plus a hint when there is one.
QJsonDocument pbErr(const QString &code, const QString &message,
                    const QString &hint = QString()) {
    QJsonObject env = rlErr(code, message).object();
    if (!hint.isEmpty()) env[QStringLiteral("hint")] = hint;
    return QJsonDocument(env);
}

struct RlPlaceArgs {
    bool dryRun = false;
    int sampleLimit = 50;
    QString unknownTitle;   // § 2.3a — empty: the unknown section is off
    bool commitEvidence = true;
};

std::optional<QJsonDocument> rlReadPlaceArgs(const QJsonObject &req, RlPlaceArgs *args) {
    // § 2.1 — dry run first is enforced. Only the wrapper's plan_id re-dispatch
    // carries the mark, and the wrapper strips it from every direct request.
    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();
    if (!dryRun && !req.value(QLatin1String(kPlanApplyKey)).toBool())
        return pbErr(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: place_by_release moves most of a "
                           "project's items in one call, so it applies only a "
                           "plan from its own dry run"),
            QStringLiteral("Send dry_run:true, read the plan, then send its "
                           "plan_id to apply it."));
    args->dryRun = dryRun;
    if (req.contains(QStringLiteral("sample_limit"))) {
        const QJsonValue v = req.value(QStringLiteral("sample_limit"));
        const double d = v.toDouble(-1);
        // Range first: int(d) on a value outside int's range is UB.
        if (!v.isDouble() || d < 1 || d > 200 || d != double(int(d)))
            return pbErr(QStringLiteral("bad_args"),
                QStringLiteral("roadmap_log: sample_limit is a whole number "
                               "from 1 to 200"));
        args->sampleLimit = int(d);
    }
    // § 2.3a — opt-in: where shipped items with no evidence go.
    if (req.contains(QStringLiteral("unknown_section"))) {
        const QJsonValue v = req.value(QStringLiteral("unknown_section"));
        args->unknownTitle = v.toString().trimmed();
        const QString &unknownTitle = args->unknownTitle;
        if (!v.isString() || unknownTitle.isEmpty() || unknownTitle.size() > 200 ||
            unknownTitle.contains(QLatin1Char('\n')))
            return pbErr(QStringLiteral("bad_args"),
                QStringLiteral("roadmap_log: unknown_section is a one-line section "
                               "title of at most 200 characters"));
    }

    // § 2.1 — false: commits place nothing; an untagged one still holds back.
    if (req.contains(QStringLiteral("commit_evidence"))) {
        const QJsonValue v = req.value(QStringLiteral("commit_evidence"));
        if (!v.isBool())
            return pbErr(QStringLiteral("bad_args"),
                QStringLiteral("roadmap_log: commit_evidence is true or false"));
        args->commitEvidence = v.toBool();
    }
    return std::nullopt;
}

// Writes rows under key, marking it truncated when total says rows were cut.
void rlCapped(QJsonObject &out, const QString &key, const QJsonArray &rows, int total) {
    out[key] = rows;
    if (total > rows.size()) out[key + QStringLiteral("_truncated")] = true;
}

// A section the plan names: an existing row by its index in document order,
// or the index-th section this run creates.
struct RlSectionRef {
    int index = -1;
    bool created = false;
};

// One place_by_release run: the evidence it read, and the plan it builds from
// that evidence, phase by phase, before anything is written.
class RlPlaceRun {
public:
    struct Marker { bool placedBy = false; bool movedAfter = false; };
    struct Placement { QString version, source; };
    struct Unplaced { qint64 pk; QString reason; };
    struct Retitle { int idx; QString title, slug; };
    struct Created { QString version, title, slug, afterSlug, beforeSlug; };
    struct Move { qint64 pk; QString version, source; int fromIdx; RlSectionRef dest; };

    RlPlaceRun(const RlPlaceArgs &args, const QVector<RoadmapStore::SectionRow> &secs,
               const QHash<qint64, RoadmapStore::ItemWrite> &items,
               const RlChangelogEvidence &cl, const RlTagEvidence &tags)
        : args(args), secs(secs), items(items), cl(cl), tags(tags) {}

    // ---- The section tree, in document order --------------------------------
    // Items in document order, each one's § 2.4 marker, and every released version.
    void indexDocument(const QVector<RoadmapStore::PlacementEvent> &history) {
        for (int i = 0; i < secs.size(); ++i) idxOf.insert(secs.at(i).sectionId, i);

        // Items in document order: by section order, then position.
        order.reserve(items.size());
        for (auto it = items.cbegin(); it != items.cend(); ++it) order << it.key();
        std::sort(order.begin(), order.end(), [&](qint64 a, qint64 b) {
            const auto &ia = itemAt(a), &ib = itemAt(b);
            const int sa = idxOf.value(ia.sectionId, int(secs.size()));
            const int sb = idxOf.value(ib.sectionId, int(secs.size()));
            if (sa != sb) return sa < sb;
            if (ia.position != ib.position) return ia.position < ib.position;
            return a < b;
        });
        for (const qint64 pk : std::as_const(order)) ++ownItems[itemAt(pk).sectionId];

        // § 2.4 — the marker, read back.
        {
            QHash<qint64, int> lastPlaced, lastSection;
            int n = 0;
            for (const RoadmapStore::PlacementEvent &h : history) {
                ++n;
                if (h.field == QLatin1String("placed_by")) lastPlaced[h.itemPk] = n;
                else lastSection[h.itemPk] = n;
            }
            for (auto it = lastPlaced.cbegin(); it != lastPlaced.cend(); ++it)
                markers[it.key()] = {true, lastSection.value(it.key(), 0) > it.value()};
        }

        released = cl.versions;   // § 2.3
        for (auto it = tags.tagDate.cbegin(); it != tags.tagDate.cend(); ++it)
            released.insert(it.key());
    }

    // ---- § 2.2 — where each shipped item belongs ----------------------------
    void placeShippedItems() {
        for (const qint64 pk : std::as_const(order)) {
            const RoadmapStore::ItemWrite &it = itemAt(pk);
            if (it.status != QLatin1String("shipped")) continue;   // INV-5
            QString statusV = rlStatusVersion(it.extras.value(QStringLiteral("source_status")).toString(),
                                              released);
            if (statusV.isEmpty()) statusV = rlStatusVersion(it.resolution, released);
            QStringList cited = cl.cited.value(it.id);
            std::sort(cited.begin(), cited.end(), rlVersionLess);
            if (cited.size() > 1) ++multiCited;
            const QString clV  = cited.value(0);
            const bool commitEvidence = args.commitEvidence;
            const bool leads   = commitEvidence && tags.versionOf.contains(it.id);
            const QString tagV = !commitEvidence ? QString()
                               : leads ? tags.versionOf.value(it.id) : tags.mentionOf.value(it.id);

            // The sources in rank order; the first that speaks wins.
            const std::pair<QString, QString> spoke[] = {
                {QStringLiteral("status"), statusV}, {QStringLiteral("changelog"), clV},
                {leads ? QStringLiteral("tag") : QStringLiteral("mention"), tagV}};
            int speaking = 0;
            bool agree = true;
            for (const auto &[source, v] : spoke) {
                if (v.isEmpty()) continue;
                if (++speaking == 1) placement.insert(pk, {v, source});
                else if (v != placement.value(pk).version) agree = false;
            }
            if (speaking == 0) {
                if (cl.unreleased.contains(it.id) || tags.untagged.contains(it.id)) {
                    unplaced.push_back({pk, QStringLiteral("unreleased")});
                } else if (args.unknownTitle.isEmpty()) {
                    unplaced.push_back({pk, QStringLiteral("no_evidence")});
                } else {
                    noEvidence << pk;
                }
                continue;
            }
            if (speaking < 2) continue;
            ++bothCount;
            const auto pair = [&](const QString &key, const QString &a, const QString &b) {
                if (!a.isEmpty() && !b.isEmpty() && a != b) ++byPair[key];
            };
            pair(QStringLiteral("status_changelog"), statusV, clV);
            pair(QStringLiteral("status_tag"), statusV, tagV);
            pair(QStringLiteral("changelog_tag"), clV, tagV);
            if (agree) continue;
            ++differCount;
            if (disagreementSample.size() < args.sampleLimit) {
                QJsonObject d;
                d[QStringLiteral("id")] = it.id;
                if (!statusV.isEmpty()) d[QStringLiteral("status")]    = statusV;
                if (!clV.isEmpty())     d[QStringLiteral("changelog")] = clV;
                if (!tagV.isEmpty())    d[QStringLiteral("tag")]       = tagV;
                disagreementSample.append(d);
            }
        }
    }

    // ---- § 2.3 — release sections ------------------------------------------
    void chooseReleaseSections() {
        for (int i = 0; i < secs.size(); ++i) {
            if (secs.at(i).level != 2) continue;
            const QString v = RoadmapIndex::versionOfTitle(secs.at(i).title);
            if (!v.isEmpty() && !v.endsWith(QLatin1String(".x"))) versionLed.insert(i, v);
        }
        for (auto it = versionLed.cbegin(); it != versionLed.cend(); ++it)
            subtrees.insert(it.key(), rcSubtreeIds(secs, it.key()));
        ledOrder = versionLed.keys();
        std::sort(ledOrder.begin(), ledOrder.end());

        // Rule 1 — a version-led section holding an item this op placed there.
        for (const int i : std::as_const(ledOrder)) {
            const QString v = versionLed.value(i);
            if (!released.contains(v) || established.contains(v)) continue;
            for (const qint64 pk : std::as_const(order))
                if (markers.value(pk).placedBy && subtrees[i].contains(itemAt(pk).sectionId)) {
                    established.insert(v, i);
                    break;
                }
        }
        for (auto it = placement.cbegin(); it != placement.cend(); ++it)
            if (humanPlaced(it.key(), it->version)) humanCandidate.insert(it.key());
        QSet<QString> wanted;
        for (auto it = placement.cbegin(); it != placement.cend(); ++it)
            if (!humanCandidate.contains(it.key())) wanted.insert(it->version);
        wantedOrder = QStringList(wanted.cbegin(), wanted.cend());
        std::sort(wantedOrder.begin(), wantedOrder.end(), rlVersionLess);

        for (const QString &v : std::as_const(wantedOrder)) {
            if (established.contains(v)) {
                releaseIdx.insert(v, established.value(v));
                reuseRule.insert(v, QStringLiteral("established"));
                continue;
            }
            const int found = reusableSection(v);
            if (found >= 0) {
                releaseIdx.insert(v, found);
                reuseRule.insert(v, QStringLiteral("reusable"));
            } else {
                toCreate << v;
            }
        }
    }

    // Retitles — every version-led section for a released version that is not
    // its release section.
    std::optional<QJsonDocument> planRetitles() {
        QSet<int> releaseSet;
        for (auto it = releaseIdx.cbegin(); it != releaseIdx.cend(); ++it) releaseSet.insert(it.value());

        // Every slug the project will hold, so a retitle or creation can refuse a
        // collision rather than invent a suffix (retitle_section's rule).
        for (const auto &s : secs) slugs.insert(s.slug);

        for (const int i : std::as_const(ledOrder)) {
            if (!released.contains(versionLed.value(i)) || releaseSet.contains(i)) continue;
            const RoadmapStore::SectionRow &s = secs.at(i);
            const QString title = rlWaveTitle(s.title);
            // An archive's slugs carry its `M-N-` prefix (rotate_minor); keep it.
            const QString oldBase = RoadmapIndex::slugifyHeading(s.title);
            const QString prefix = (s.slug != oldBase && s.slug.endsWith(oldBase))
                ? s.slug.left(s.slug.size() - oldBase.size()) : QString();
            const QString slug = prefix + RoadmapIndex::slugifyHeading(title);
            slugs.remove(s.slug);
            if (slug.isEmpty() || slugs.contains(slug))
                return pbErr(QStringLiteral("bad_args"),
                    QStringLiteral("roadmap_log: retitling \"%1\" to \"%2\" gives the "
                                   "slug \"%3\", which another section holds; nothing "
                                   "was written").arg(s.title, title, slug));
            slugs.insert(slug);
            retitleOf.insert(i, int(retitles.size()));
            retitles.push_back({i, title, slug});
        }
        return std::nullopt;
    }

    // Rule 3 — new sections, placed by ANTS-1878 § 2.3a among the live level-2
    // titles as they stand after the retitles, plus those already created.
    // `layout` is the final section order.
    std::optional<QJsonDocument> planNewReleaseSections() {
        for (int i = 0; i < secs.size(); ++i) layout << RlSectionRef{i, false};
        for (const QString &v : std::as_const(toCreate)) {
            QString date = tags.tagDate.value(v);
            if (date.isEmpty()) date = cl.headingDate.value(v);
            const QString title = date.isEmpty()
                ? QStringLiteral("%1 — released").arg(v)
                : QStringLiteral("%1 — released %2").arg(v, date);
            const QString slug = RoadmapIndex::slugifyHeading(title);
            if (slugs.contains(slug))
                return pbErr(QStringLiteral("bad_args"),
                    QStringLiteral("roadmap_log: the new release section \"%1\" would "
                                   "take the slug \"%2\", which another section holds; "
                                   "nothing was written").arg(title, slug));
            slugs.insert(slug);

            QVector<int> h2;   // positions in `layout`
            QStringList h2Versions;
            for (int p = 0; p < layout.size(); ++p) {
                if (!isLive2(layout.at(p))) continue;
                h2 << p;
                h2Versions << RoadmapIndex::versionOfTitle(titleOf(layout.at(p)));
            }
            const RlReleasePlace place =
                rlReleasePlacement(h2Versions, v, /*fallbackToEnd=*/true);
            Created c{v, title, slug, QString(), QString()};
            const int afterPos  = place.after  >= 0 ? h2.at(place.after)  : -1;
            const int beforePos = place.before >= 0 ? h2.at(place.before) : -1;
            int insertAt = int(layout.size());
            if (beforePos >= 0) {
                insertAt   = beforePos;
                c.beforeSlug = slugOf(layout.at(beforePos));
            } else if (afterPos >= 0) {
                c.afterSlug = slugOf(layout.at(afterPos));
                insertAt    = pastDeeper(afterPos);
            }
            addCreated(c, insertAt);
        }
        for (int k = 0; k < created.size(); ++k) createdOf.insert(created.at(k).version, k);
        return std::nullopt;
    }

    // § 2.3a — the unknown section: the first level-2 section titled exactly
    // `unknownTitle`, or one created after the last version-led live level-2
    // section once some item needs it (ensureUnknownCreated).
    void findUnknownSection() {
        if (noEvidence.isEmpty()) return;
        for (int i = 0; i < secs.size() && !unknown; ++i)
            if (secs.at(i).level == 2 && titleNow(i) == args.unknownTitle)
                unknown = RlSectionRef{i, false};
        if (unknown) unknownSubtree = rcSubtreeIds(secs, unknown->index);
    }

    // ---- The moves -----------------------------------------------------------
    std::optional<QJsonDocument> planMoves() {
        for (const qint64 pk : std::as_const(order)) {
            const auto p = placement.constFind(pk);
            if (p == placement.cend()) continue;
            const qint64 sid = itemAt(pk).sectionId;
            const int rIdx = releaseIdx.value(p->version, -1);
            if (rIdx >= 0 && subtrees[rIdx].contains(sid)) { ++alreadyPlaced; continue; }
            if (humanCandidate.contains(pk)) {
                unplaced.push_back({pk, QStringLiteral("human_placed")});
                continue;
            }
            const RlSectionRef dest = rIdx >= 0
                ? RlSectionRef{rIdx, false}
                : RlSectionRef{createdOf.value(p->version, -1), true};
            moves.push_back({pk, p->version, p->source, idxOf.value(sid, -1), dest});
        }
        // § 2.3a — after the release moves, so `moves` keeps them first.
        for (const qint64 pk : std::as_const(noEvidence)) {
            const qint64 sid = itemAt(pk).sectionId;
            if (unknownSubtree.contains(sid)) { ++alreadyPlaced; continue; }
            if (humanPlaced(pk, QString())) {
                unplaced.push_back({pk, QStringLiteral("human_placed")});
                continue;
            }
            if (const auto refused = ensureUnknownCreated()) return *refused;
            moves.push_back({pk, QString(), QStringLiteral("none"), idxOf.value(sid, -1),
                             *unknown});
        }
        for (const Move &m : std::as_const(moves)) ++leaving[itemAt(m.pk).sectionId];
        return std::nullopt;
    }

    bool anythingToWrite() const {
        return !moves.isEmpty() || !created.isEmpty() || !retitles.isEmpty();
    }

    // ---- One write: commitAndRender's mutate step -----------------------------
    bool write(RoadmapStore &store, qint64 projectId, HistoryContext &hist,
               bool *overCap, QString *e) const {
        for (const Retitle &r : std::as_const(retitles))
            if (!store.setSectionSlug(secs.at(r.idx).sectionId, r.slug, e)) return false;
        QHash<int, qint64> createdId;
        for (int k = 0; k < created.size(); ++k) {
            const auto id = store.addSection(projectId, created.at(k).slug,
                                             created.at(k).title, 2, 0, std::nullopt, e);
            if (!id) return false;
            createdId.insert(k, *id);
        }
        // Renumber in `layout` order, writing only rows that change.
        for (int p = 0; p < layout.size(); ++p) {
            const RlSectionRef en = layout.at(p);
            if (en.created) {
                if (!store.updateSection(createdId.value(en.index), created.at(en.index).title,
                                         2, p, std::nullopt, e))
                    return false;
                continue;
            }
            const RoadmapStore::SectionRow &s = secs.at(en.index);
            if (s.position == p && !retitleOf.contains(en.index)) continue;
            if (!store.updateSection(s.sectionId, titleNow(en.index), s.level, p, s.parentId, e))
                return false;
        }
        QHash<qint64, int> nextPos;
        for (const Move &m : std::as_const(moves)) {
            const qint64 dest = m.dest.created ? createdId.value(m.dest.index)
                                               : secs.at(m.dest.index).sectionId;
            if (!nextPos.contains(dest)) {
                int maxPos = -1;
                if (!m.dest.created) {
                    const auto els = store.listElements(dest, e);
                    if (!els) return false;
                    for (const RoadmapStore::ElementRow &el : *els)
                        maxPos = std::max(maxPos, el.position);
                }
                nextPos.insert(dest, maxPos);
            }
            const RoadmapStore::ItemWrite &it = itemAt(m.pk);
            if (it.sectionId != 0 && !store.unfileItem(m.pk, e)) return false;
            if (!store.fileItem(m.pk, dest, ++nextPos[dest], e)) return false;
            // § 2.4 — the `section` row amend_field writes, then the marker.
            hist.record(m.pk, QStringLiteral("section"),
                        m.fromIdx >= 0 ? secs.at(m.fromIdx).slug : QString(),
                        slugOf(m.dest));
            hist.record(m.pk, QStringLiteral("placed_by"), QString(),
                        QStringLiteral("place_by_release"));
            if (!rlStampModified(store, m.pk, e)) return false;
        }
        // § 2.4 — the marker is what every later run reads, and over the cap
        // rlFlushHistory() would drop it while reporting success.
        if (!hist.pending.isEmpty() && store.historyWouldExceedCap(hist.pendingBytes())) {
            *overCap = true;
            *e = QStringLiteral("place_by_release: its history rows would exceed the "
                                "store's history cap, and without them a later run "
                                "cannot tell its own placements from a human's");
            return false;
        }
        return rlFlushHistory(store, hist, e);
    }

    // ---- § 2.6 — the reply ---------------------------------------------------
    // The items: moved, placed by each source, and left where they are.
    void replyItems(QJsonObject &env) const {
        const int sampleLimit = args.sampleLimit;
        QJsonArray moved;
        for (const Move &m : std::as_const(moves)) {
            if (moved.size() >= sampleLimit) break;
            QJsonObject o;
            o[QStringLiteral("id")]      = itemAt(m.pk).id;
            o[QStringLiteral("from")]    = m.fromIdx >= 0 ? secs.at(m.fromIdx).slug : QString();
            o[QStringLiteral("to")]      = slugOf(m.dest);
            o[QStringLiteral("version")] = m.version.isEmpty() ? QJsonValue(QJsonValue::Null)
                                                               : QJsonValue(m.version);
            o[QStringLiteral("source")]  = m.source;
            moved.append(o);
        }
        env[QStringLiteral("moved_count")] = int(moves.size());
        rlCapped(env, QStringLiteral("moved"), moved, int(moves.size()));
        env[QStringLiteral("already_placed_count")] = alreadyPlaced;
        // Every placed item but the ones a human placed, moved or already there.
        QJsonObject bySource{{QStringLiteral("status"), 0}, {QStringLiteral("changelog"), 0},
                             {QStringLiteral("tag"), 0}, {QStringLiteral("mention"), 0}};
        for (auto it = placement.cbegin(); it != placement.cend(); ++it)
            if (!humanCandidate.contains(it.key()))
                bySource[it->source] = bySource.value(it->source).toInt() + 1;
        env[QStringLiteral("placed_by_source")] = bySource;

        QJsonArray unplacedRows;
        QJsonObject byReason{{QStringLiteral("unreleased"), 0}, {QStringLiteral("no_evidence"), 0},
                             {QStringLiteral("human_placed"), 0}};
        for (const Unplaced &u : std::as_const(unplaced)) {
            byReason[u.reason] = byReason.value(u.reason).toInt() + 1;
            if (unplacedRows.size() >= sampleLimit) continue;
            const int si = idxOf.value(itemAt(u.pk).sectionId, -1);
            QJsonObject o;
            o[QStringLiteral("id")]      = itemAt(u.pk).id;
            o[QStringLiteral("reason")]  = u.reason;
            o[QStringLiteral("section")] = si >= 0 ? slugNow(si) : QString();
            unplacedRows.append(o);
        }
        env[QStringLiteral("unplaced_count")] = int(unplaced.size());
        rlCapped(env, QStringLiteral("unplaced"), unplacedRows, int(unplaced.size()));
        env[QStringLiteral("unplaced_by_reason")] = byReason;
    }

    // The sections: created, reused, retitled and emptied.
    void replySections(QJsonObject &env) const {
        const int sampleLimit = args.sampleLimit;
        // ANTS-7350 — the sections_* arrays obey sample_limit too. Uncut, an
        // array's length is its count, so *_count is sent only beside a cut one.
        const auto cappedSections = [&](const QString &key, const QJsonArray &rows) {
            QJsonArray kept;
            for (const QJsonValue &v : rows) {
                if (kept.size() >= sampleLimit) break;
                kept.append(v);
            }
            rlCapped(env, key, kept, int(rows.size()));
            if (rows.size() > sampleLimit) env[key + QStringLiteral("_count")] = int(rows.size());
        };
        QJsonArray createdRows;
        for (const Created &c : std::as_const(created)) {
            QJsonObject o;
            o[QStringLiteral("slug")]          = c.slug;
            o[QStringLiteral("title")]         = c.title;
            o[QStringLiteral("after_section")] = c.afterSlug;
            if (!c.beforeSlug.isEmpty()) o[QStringLiteral("before_section")] = c.beforeSlug;
            createdRows.append(o);
        }
        cappedSections(QStringLiteral("sections_created"), createdRows);
        QJsonArray reusedRows;
        for (const QString &v : std::as_const(wantedOrder)) {
            if (!releaseIdx.contains(v)) continue;
            QJsonObject o;
            o[QStringLiteral("slug")]    = slugNow(releaseIdx.value(v));
            o[QStringLiteral("version")] = v;
            o[QStringLiteral("rule")]    = reuseRule.value(v);
            reusedRows.append(o);
        }
        cappedSections(QStringLiteral("sections_reused"), reusedRows);
        QJsonArray retitledRows;
        for (const Retitle &r : std::as_const(retitles)) {
            QJsonObject o;
            o[QStringLiteral("from_slug")] = secs.at(r.idx).slug;
            o[QStringLiteral("to_slug")]   = r.slug;
            o[QStringLiteral("from")]      = secs.at(r.idx).title;
            o[QStringLiteral("to")]        = r.title;
            retitledRows.append(o);
        }
        cappedSections(QStringLiteral("sections_retitled"), retitledRows);
        QJsonArray emptied;
        for (int i = 0; i < secs.size(); ++i) {
            const int own = ownItems.value(secs.at(i).sectionId);
            if (own > 0 && leaving.value(secs.at(i).sectionId) == own) emptied.append(slugNow(i));
        }
        cappedSections(QStringLiteral("sections_emptied"), emptied);
    }

    // Where the sources disagreed, and which sources were read.
    void replyEvidence(QJsonObject &env) const {
        QJsonObject dis;
        dis[QStringLiteral("both_count")]   = bothCount;
        dis[QStringLiteral("differ_count")] = differCount;
        QJsonObject pairs;
        for (auto it = byPair.cbegin(); it != byPair.cend(); ++it) pairs[it.key()] = it.value();
        dis[QStringLiteral("by_pair")]      = pairs;
        dis[QStringLiteral("sample")]       = disagreementSample;
        if (differCount > disagreementSample.size()) dis[QStringLiteral("sample_truncated")] = true;
        env[QStringLiteral("disagreements")]     = dis;
        env[QStringLiteral("multi_cited_count")] = multiCited;
        QJsonObject sources;
        sources[QStringLiteral("changelog")] =
            cl.relPath.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(cl.relPath);
        sources[QStringLiteral("changelog_format")] =
            cl.format.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(cl.format);
        sources[QStringLiteral("stable_tags")] = tags.stableTags;
        sources[QStringLiteral("commit_evidence")] = args.commitEvidence;
        env[QStringLiteral("sources")] = sources;
    }

private:
    // A reference into `items`, never QHash::value()'s copy of a whole row: the
    // plan's loops read it per item per section. Every pk is one of its keys;
    // the end check is for GCC, which cannot prove it (ANTS-6818).
    const RoadmapStore::ItemWrite &itemAt(qint64 pk) const {
        static const RoadmapStore::ItemWrite kAbsent{};
        const auto it = items.constFind(pk);
        return it != items.constEnd() ? *it : kAbsent;
    }

    // § 2.4 — an item stays as human_placed when someone moved it after this
    // op placed it, or filed it unmarked in an established release section
    // other than its own version's. The release moves and § 2.3a's
    // no-evidence moves share this one rule.
    bool humanPlaced(qint64 pk, const QString &version) {
        const Marker m = markers.value(pk);
        if (m.placedBy) return m.movedAfter;
        const qint64 sid = itemAt(pk).sectionId;
        for (auto e = established.cbegin(); e != established.cend(); ++e)
            if (e.key() != version && subtrees[e.value()].contains(sid)) return true;
        return false;
    }

    // Rule 2 — every item left in its subtree after the moves belongs to v
    // or was placed by a human. -1 when no version-led section qualifies.
    int reusableSection(const QString &v) {
        for (const int i : std::as_const(ledOrder)) {
            if (versionLed.value(i) != v || rlIsRangeTitle(secs.at(i).title)) continue;
            bool ok = true;
            for (const qint64 pk : std::as_const(order)) {
                if (!subtrees[i].contains(itemAt(pk).sectionId)) continue;
                if (humanCandidate.contains(pk)) continue;
                const auto p = placement.constFind(pk);
                if (p == placement.cend()) { ok = false; break; }   // stays, not v
                // A placed item for another release moves out.
            }
            if (ok) return i;
        }
        return -1;
    }

    QString titleNow(int i) const {
        return retitleOf.contains(i) ? retitles.at(retitleOf.value(i)).title : secs.at(i).title;
    }
    QString slugNow(int i) const {
        return retitleOf.contains(i) ? retitles.at(retitleOf.value(i)).slug : secs.at(i).slug;
    }
    QString titleOf(RlSectionRef s) const {
        return s.created ? created.at(s.index).title : titleNow(s.index);
    }
    QString slugOf(RlSectionRef s) const {
        return s.created ? created.at(s.index).slug : slugNow(s.index);
    }
    bool isLive2(RlSectionRef s) const {
        return s.created || (!secs.at(s.index).sourcePath && secs.at(s.index).level == 2);
    }

    // The `layout` position just past the entry at `afterPos` and its deeper
    // sections (ANTS-4848), in its own file.
    int pastDeeper(int afterPos) const {
        int insertAt = afterPos + 1;
        const RlSectionRef anchor = layout.at(afterPos);
        for (int p = afterPos + 1; p < layout.size(); ++p) {
            const RlSectionRef e = layout.at(p);
            if (e.created) break;
            if (!anchor.created && secs.at(e.index).sourcePath != secs.at(anchor.index).sourcePath)
                continue;
            if (secs.at(e.index).level <= 2) break;
            insertAt = p + 1;
        }
        return insertAt;
    }

    RlSectionRef addCreated(const Created &c, int insertAt) {
        created.push_back(c);
        const RlSectionRef ref{int(created.size()) - 1, true};
        layout.insert(insertAt, ref);
        return ref;
    }

    std::optional<QJsonDocument> ensureUnknownCreated() {
        if (unknown) return std::nullopt;
        const QString &unknownTitle = args.unknownTitle;
        const QString slug = RoadmapIndex::slugifyHeading(unknownTitle);
        if (slug.isEmpty() || slugs.contains(slug))
            return pbErr(QStringLiteral("bad_args"),
                QStringLiteral("roadmap_log: the unknown section \"%1\" would take the "
                               "slug \"%2\", which another section holds; nothing was "
                               "written").arg(unknownTitle, slug));
        slugs.insert(slug);
        int afterPos = -1, lastLive2 = -1;
        for (int p = 0; p < layout.size(); ++p) {
            if (!isLive2(layout.at(p))) continue;
            lastLive2 = p;
            if (!RoadmapIndex::versionOfTitle(titleOf(layout.at(p))).isEmpty()) afterPos = p;
        }
        if (afterPos < 0) afterPos = lastLive2;
        Created c{QString(), unknownTitle, slug, QString(), QString()};
        int insertAt = int(layout.size());
        if (afterPos >= 0) {
            c.afterSlug = slugOf(layout.at(afterPos));
            insertAt    = pastDeeper(afterPos);
        }
        unknown = addCreated(c, insertAt);
        return std::nullopt;
    }

    const RlPlaceArgs &args;
    const QVector<RoadmapStore::SectionRow> &secs;
    const QHash<qint64, RoadmapStore::ItemWrite> &items;
    const RlChangelogEvidence &cl;
    const RlTagEvidence &tags;

    QHash<qint64, int> idxOf;          // section id -> index in `secs`
    QVector<qint64> order;             // items in document order
    QHash<qint64, int> ownItems;       // section -> items filed directly in it
    QHash<qint64, Marker> markers;
    QSet<QString> released;

    QHash<qint64, Placement> placement;
    QVector<Unplaced> unplaced;
    QVector<qint64> noEvidence;        // § 2.3a's candidates, in document order
    int bothCount = 0, differCount = 0, multiCited = 0;
    QHash<QString, int> byPair{{QStringLiteral("status_changelog"), 0},
                               {QStringLiteral("status_tag"), 0},
                               {QStringLiteral("changelog_tag"), 0}};
    QJsonArray disagreementSample;

    QHash<int, QString> versionLed;    // section index -> numbered version
    QHash<int, QSet<qint64>> subtrees;
    QList<int> ledOrder;
    QHash<QString, int> established;
    QSet<qint64> humanCandidate;
    QStringList wantedOrder;
    QHash<QString, int> releaseIdx;    // version -> existing section index
    QHash<QString, QString> reuseRule;
    QStringList toCreate;

    QSet<QString> slugs;
    QVector<Retitle> retitles;
    QHash<int, int> retitleOf;
    QVector<RlSectionRef> layout;
    QVector<Created> created;
    QHash<QString, int> createdOf;
    std::optional<RlSectionRef> unknown;
    QSet<qint64> unknownSubtree;

    QVector<Move> moves;
    int alreadyPlaced = 0;
    QHash<qint64, int> leaving;
};


}  // namespace

RlReleasePlace rcdetail::rlReleasePlacement(const QStringList &versions,
                                           const QString &want,
                                           bool fallbackToEnd) {
    const RlVerKey w = rlPlacementKey(want);
    int lower = -1, higher = -1;
    RlVerKey lowerKey{}, higherKey{};
    for (int k = 0; k < versions.size(); ++k) {
        if (versions.at(k).isEmpty()) continue;
        const RlVerKey key = rlPlacementKey(versions.at(k));
        if (key < w) {
            if (lower < 0 || lowerKey < key) { lower = k; lowerKey = key; }
        } else if (higher < 0 || key < higherKey) {
            higher = k; higherKey = key;
        }
    }
    RlReleasePlace r;
    if (lower >= 0)        r.after  = lower;
    else if (higher > 0)   r.after  = higher - 1;
    else if (higher == 0)  r.before = 0;
    else if (fallbackToEnd && !versions.isEmpty())
        r.after = int(versions.size()) - 1;   // no version-led section: the end
    return r;
}

QJsonDocument RemoteControl::cmdRoadmapLogPlaceByRelease(const QJsonObject &req) {
    RlPlaceArgs args;
    if (const auto refused = rlReadPlaceArgs(req, &args)) return *refused;
    const bool dryRun = args.dryRun;

    QString root, roadmapPath;
    QJsonDocument refusal;
    const auto target = roadmapSectionOpTarget(req, &root, &roadmapPath, &refusal);
    if (!target) {
        return rlStoreOnlyOpRefusal(refusal, root, roadmapPath,
                                    QStringLiteral("place_by_release needs a store-served project"),
                                    QStringLiteral("Run roadmap_migrate first."));
    }
    RoadmapStore &store    = *target->store;
    const qint64 projectId = target->projectId;

    QString err;
    const auto sectionsOpt = store.listSectionsOrdered(projectId, &err);
    if (!sectionsOpt) return pbErr(QStringLiteral("store_failed"), err);
    const auto itemsOpt = store.readItems(projectId, &err);
    if (!itemsOpt) return pbErr(QStringLiteral("store_failed"), err);
    const QHash<qint64, RoadmapStore::ItemWrite> &items = *itemsOpt;
    const auto historyOpt = store.placementHistory(projectId, &err);
    if (!historyOpt) return pbErr(QStringLiteral("store_failed"), err);

    const RlCiter citer(items);
    const RlChangelogEvidence cl = rlReadChangelog(root, citer);
    // ANTS-5095 — 50 s, under the client's 60 s timeout. Nothing is written
    // until every source has been read.
    const RlTagEvidence tags = rlReadTags(root, citer, 50000);
    if (tags.failed)
        return pbErr(QStringLiteral("git_failed"),
            QStringLiteral("roadmap_log: place_by_release could not read the tags "
                           "— %1").arg(tags.error));

    RlPlaceRun run(args, *sectionsOpt, items, cl, tags);
    run.indexDocument(*historyOpt);
    run.placeShippedItems();
    run.chooseReleaseSections();
    if (const auto refused = run.planRetitles()) return *refused;
    if (const auto refused = run.planNewReleaseSections()) return *refused;
    run.findUnknownSection();
    if (const auto refused = run.planMoves()) return *refused;

    // ---- One write -----------------------------------------------------------
    HistoryContext hist;
    hist.changedAt = rlHistoryStamp();
    bool overCap = false;
    const auto mutate = [&](QString *e) -> bool {
        return run.write(store, projectId, hist, &overCap, e);
    };

    QJsonObject env;
    const bool anything = run.anythingToWrite();
    RoadmapRender::Outcome outcome;
    if (anything) {
        QString writeErr;
        const auto r = RoadmapWrite::commitAndRender(
            store, projectId, root, roadmapPath, dryRun, mutate, &outcome, &writeErr);
        if (rcRoadmapWriteRefused(env, r, writeErr, outcome)) {
            if (overCap) env[QStringLiteral("code")] = QStringLiteral("store_failed");
            return QJsonDocument(env);
        }
    }

    // ---- § 2.6 — the reply ---------------------------------------------------
    env[QStringLiteral("ok")] = true;
    env[QStringLiteral("op")] = QStringLiteral("place_by_release");
    if (dryRun) env[QStringLiteral("dry_run")] = true;
    run.replyItems(env);
    run.replySections(env);
    run.replyEvidence(env);
    if (anything) {
        rlAttachHistoryNote(env, store, hist);
        rcRoadmapWriteFields(env, outcome, dryRun);   // ANTS-4463
    }
    return QJsonDocument(env);
}
