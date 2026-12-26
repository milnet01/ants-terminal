// ANTS-3833 TU 5/31 — Changelog verbs.
#include "remotecontrol.h"
#include "remotecontrol_internal.h"
#include "utf8cut.h"   // ANTS-6269
#include "paginationengine.h"
#include "roadmapfoldin.h"
#include "changeloglog.h"
#include "fileturn.h"   // ANTS-6468
#include "pathvalidation.h"
#include "changelogquery.h"
#include "gitwrap.h"
#include "mcprefusal.h"
#include "roadmapledger.h"
#include "roadmapstore.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QSet>

#include <memory>
#include <optional>

using namespace rcdetail;  // ANTS-3833


namespace {

// ANTS-5507 — gather what changelog_query's release check needs from the
// store and git. nullopt with *skipped set when the project is not
// store-backed or the store could not answer: those are skips, not refusals,
// because a markdown-backed project has no ship dates to check.
//
// *since in: the caller's window start, or invalid. Out: the start used —
// by default the newest dated version section, "since the last release".
// Same marker as tools/check-shipped-coverage.sh (ANTS-4765) for a decided
// item.
std::optional<ChangelogQuery::ReleaseFacts> clReleaseFacts(
        RoadmapStore *store, const QString &projectRoot,
        const ChangelogQuery::ParseResult &pr, QDate *since, QString *skipped) {
    if (!store) {
        *skipped = QStringLiteral("the roadmap store is absent or could not be opened");
        return std::nullopt;
    }
    QString err;
    // readProjectByRoot(), not projectIdForRoot(): the id lookup also finds a
    // deregistered project, whose items are gone (ANTS-5366 § 2.3).
    const auto row = store->readProjectByRoot(
        QFileInfo(projectRoot).canonicalFilePath(), &err);
    if (!row) {
        *skipped = QStringLiteral("this project is not registered in the roadmap store");
        return std::nullopt;
    }
    if (!since->isValid())
        for (const ChangelogQuery::VersionInfo &vi : pr.versions) {
            if (vi.unreleased) continue;
            *since = QDate::fromString(vi.date.left(10), Qt::ISODate);
            if (since->isValid()) break;
        }
    if (!since->isValid()) {
        *skipped = QStringLiteral("no dated release section and no `since`, so "
                                  "there is no window to check");
        return std::nullopt;
    }

    ChangelogQuery::ReleaseFacts facts;
    const auto all = store->itemsForDateBackfill(row->projectId, &err);
    const auto shipped = store->idsShippedInWindow(
        row->projectId, *since, QDate::currentDate().addDays(1), &err);
    if (!all || !shipped) {
        *skipped = QStringLiteral("the roadmap store query failed: %1").arg(err);
        return std::nullopt;
    }
    for (const RoadmapStore::DateTarget &t : *all) facts.statusById.insert(t.id, t.status);
    facts.shippedSince = *shipped;
    facts.since = *since;
    for (const QString &id : std::as_const(facts.shippedSince)) {
        const auto pk = store->findItem(row->projectId, id, &err);
        const auto item = pk ? store->readItem(*pk, &err) : std::nullopt;
        if (!item) continue;
        facts.headlineById.insert(id, item->headline);
        if (ChangelogQuery::recordsNoEntryDecision(item->body)) facts.decided << id;
    }

    // Not a repository, or no tags: no tag check, which is no error.
    const GitWrap::Result g = GitWrap::run(
        projectRoot, {QStringLiteral("for-each-ref"),
                      QStringLiteral("--format=%(refname:short)"),
                      QStringLiteral("refs/tags")});
    if (g.started && g.exitCode == 0) {
        facts.latestTag = RoadmapLedger::newestStableTag(g.stdoutBytes);
        if (facts.latestTag.startsWith(QLatin1Char('v'))) facts.latestTag.remove(0, 1);
    }
    return facts;
}

// ANTS-4812 — resolve which changelog to act on, honouring an optional `path`.
//
// Discovery walks up from caller_cwd to the repo boundary, so a project that
// ships a second changelog for a separately-versioned bundled component
// (Vestige's tools/audit/CHANGELOG.md) could not reach it: a nested caller_cwd
// resolved back to the root file. The fallback was a raw edit, which is what
// this verb exists to replace — losing the atomic write, category routing,
// format validation and the [Unreleased] guard on precisely the file most
// likely to drift, because a component changelog is edited least often.
//
// `path` names an EXISTING changelog; it does not create one. Validated with
// the same shape spec_log's `path` uses (ANTS-1295): under the project root,
// allowOutsideRoot=false, so a root-escaping path refuses bad_path rather than
// writing outside the project.
//
// Absent `path` is byte-identical to the previous behaviour, including the
// empty result that lets each caller's own no_changelog / format_mismatch
// branch decide. The Markdown/YAML probe still runs on whatever file is
// handed over, so a nested file in a convention this writer cannot parse
// refuses format_mismatch exactly as it does today.
struct ClTarget {
    bool        bad = false;
    QJsonObject err;
    QString     path;
};

ClTarget resolveChangelogTarget(const QJsonObject &req,
                                const QString &rootCanonical,
                                const QString &verb) {
    ClTarget out;
    const QString pathArg = req.value(QStringLiteral("path")).toString();
    if (pathArg.isEmpty()) {
        out.path = findChangelogUnder(rootCanonical);
        return out;
    }
    const auto check = PathValidation::validatePath(
        pathArg, rootCanonical, verb, QStringLiteral("path"),
        /*allowOutsideRoot=*/false);
    if (check.bad) {
        out.bad = true;
        out.err = check.err;
        return out;
    }
    // validatePath leaves `resolved` empty for a non-existent path; rebuild the
    // in-root absolute form so the existence refusal below names it.
    const QString full = !check.resolved.isEmpty()
        ? check.resolved
        : QDir::cleanPath(rootCanonical + QLatin1Char('/') + pathArg);
    if (!QFileInfo(full).isFile()) {
        out.bad = true;
        QJsonObject env;
        env[QStringLiteral("ok")]    = false;
        env[QStringLiteral("code")]  = QStringLiteral("no_changelog");
        env[QStringLiteral("error")] = QStringLiteral(
            "%1: path \"%2\" is not an existing file — `path` names a changelog "
            "to act on, it does not create one").arg(verb, pathArg);
        out.err = std::move(env);
        return out;
    }
    out.path = full;
    return out;
}

// ANTS-4563 — a MIXED `## [Unreleased]` (dated topics leading, a legacy flat
// tail below) routes to the dated-topic form at the TOP instead of appending
// into that tail. Decided by the user 2026-09-07. Reporting the DISTANCE was
// rejected — it buys a number and leaves the burial — and so was refusing
// outright, because the previous remedy text pointed callers at op:add in the
// first place and that loop is what buried two entries.
//
// Writing a FLAT heading at the top would have been the other reading, and it
// is wrong: a flat heading above the topics flips the section to flat-led,
// after which op:"add_subsection" refuses `flat_section` and the dated write
// path is gone — the ANTS-4356 failure mirrored. Emitting the section's own
// shape keeps both guards agreeing, which is the stated reason the decision
// went this way.
//
// ANTS-5098 — op:"add" and every op:"add_batch" entry share this, so a batch
// on a mixed section routes rather than skipping each entry. `echoLine` is
// what was ACTUALLY written (ANTS-4629): on the routed arm no bullet is
// written at all, so it is taken from the produced body rather than
// re-derived, and cannot drift from the writer.
struct ClRoutedInsert {
    ChangelogLog::InsertResult res;
    bool    routed = false;
    QString echoLine;
};

ClRoutedInsert routeOrInsertUnreleased(const QString &markdown,
                                       const QString &category,
                                       const QString &summary,
                                       const QString &body,
                                       const QString &id,
                                       const QString &bullet) {
    ClRoutedInsert out;
    out.echoLine = bullet;
    const ChangelogLog::UnreleasedShape shape =
        ChangelogLog::classifyUnreleased(markdown);
    out.routed = shape.mixed && shape.datedLeads;
    if (!out.routed) {
        // ANTS-6800 — written in the style the target block already uses.
        const ChangelogLog::BulletStyle style =
            ChangelogLog::unreleasedBulletStyle(markdown, category);
        out.echoLine = ChangelogLog::formatBullet(summary, body, id, style);
        out.res = ChangelogLog::insertUnreleasedEntry(markdown, category,
                                                      out.echoLine, style.blankAfter);
        return out;
    }
    // The id rides the headline, which is where op:"add_subsection" documents
    // ids belonging; `body` becomes the topic's prose. No bullet is emitted,
    // so the summary is written once, not twice.
    const QString headline =
        id.isEmpty() ? summary : QStringLiteral("%1 (%2)").arg(summary, id);
    const auto sub = ChangelogLog::insertUnreleasedSubsection(
        markdown, QDate::currentDate().toString(QStringLiteral("yyyy-MM-dd")),
        category, headline, body, QStringList());
    out.res.ok       = sub.ok;
    out.res.code     = sub.code;
    out.res.error    = sub.error;
    out.res.markdown = sub.markdown;
    out.res.line     = sub.line;
    if (sub.ok && sub.line > 0) {
        const QStringList produced = sub.markdown.split(QLatin1Char('\n'));
        if (sub.line - 1 < produced.size())
            out.echoLine = produced.at(sub.line - 1);
    }
    return out;
}

// The bullet's Layman line, the body add_from_roadmap reuses: it is
// CHANGELOG-voice already. (Never the full bullet body — it carries
// Kind:/Source:/Lanes: metadata.) One copy for the single op and add_batch.
//
// ANTS-1933: rxBoldLayman on the body is tried FIRST because it captures the
// full sentence including the trailing period via greedy (.+). `layman` has
// the period stripped (INV-4), so using it directly produced period-less
// CHANGELOG bodies after ANTS-1861 fixed parseBullets to recognise the bold
// form. The fallback covers plain-form Layman: bullets.
QString rcInheritedLayman(const RoadmapParse::BulletRecord &match) {
    static const QRegularExpression rxBoldLayman(
        QStringLiteral("(?:\\*\\*)?Layman:(?:\\*\\*)?\\s*(.+)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto lm = rxBoldLayman.match(match.body);
    const QString bold = lm.hasMatch() ? lm.captured(1).trimmed() : QString();
    return bold.isEmpty() ? match.layman : bold;
}

// ANTS-6133 — one cited roadmap bullet → the summary, category and body an
// add_from_roadmap entry renders. One copy for the single op and add_batch.
// `summaryOverride` replaces the headline (ANTS-4360) and `body` the Layman
// line; a non-empty `code` is a refusal.
struct RoadmapCitation {
    QString code, error;
    QString summary, category, body, laymanOmitted;
};
RoadmapCitation citeRoadmapBullet(const RoadmapParse::BulletRecord &match,
                                  const QString &id,
                                  const QString &summaryOverride,
                                  const QString &reqCategory,
                                  const QString &body) {
    RoadmapCitation c;
    // ANTS-5098 — the override is caller prose, so it takes op:"add"'s
    // ANTS-4629 guard.
    if (!summaryOverride.isEmpty()) {
        c.error = ChangelogLog::preRenderedSummaryReason(summaryOverride, id);
        if (!c.error.isEmpty()) {
            c.code = QStringLiteral("bad_summary");
            return c;
        }
    }
    // ANTS-1868 / ANTS-2127 — the untruncated headline, folded to one line.
    c.summary = summaryOverride.isEmpty()
        ? rcHeadlineOneline(match.headlineFull.isEmpty() ? match.headline
                                                         : match.headlineFull)
        : summaryOverride;
    c.category = !reqCategory.isEmpty()
        ? reqCategory
        : ChangelogLog::kindToCategory(match.kind);
    c.body = body;
    if (c.body.isEmpty()) {
        c.body = rcInheritedLayman(match);
        // ANTS-5673 — under Fixed, a fix item's Layman line describes the
        // defect; hand it back rather than publish the bug as live.
        if (!ChangelogLog::inheritsLaymanBody(c.category, match.kind)) {
            c.laymanOmitted = c.body;
            c.body.clear();
        }
    }
    return c;
}

// ANTS-6468 — one changelog_log writer at a time on a file, from the read to
// the write (src/fileturn.h). Keyed by the file's canonical path.
FileTurn changelogTurn(const QString &clPath) {
    const QString canonical = QFileInfo(clPath).canonicalFilePath();
    return FileTurn(QStringLiteral("file-turns"),
                    canonical.isEmpty() ? clPath : canonical);
}

// The refusal when the turn could not be had: see
// docs/standards/mcp-error-codes.md § 2, `file_busy`.
QJsonDocument clBusy() {
    QJsonObject e = mcp::refusal(QStringLiteral("file_busy"), QStringLiteral(
        "changelog_log: another call is writing this changelog; retry shortly"));
    e[QStringLiteral("retry_after_ms")] = 250;
    return QJsonDocument(e);
}

// The refusal envelope, the one read and the one atomic write behind every
// changelog_log op. The read and write return the refusal to send, or a
// null document on success.
QJsonDocument clErr(const QString &code, const QString &message) {
    return QJsonDocument(mcp::refusal(code, message));
}

// The leaked tool-XML names a scrub dropped, reported as `scrubbed_params`.
void clSetScrubbed(QJsonObject &out, const QStringList &scrubbed) {
    if (!scrubbed.isEmpty())
        out["scrubbed_params"] = QJsonArray::fromStringList(scrubbed);
}

// Reads the changelog, or returns the refusal naming `tool` (a null document
// on success). Shared by changelog_log's ops and changelog_query.
QJsonDocument clReadFile(const QString &path, QString *content,
                         const QString &tool = QStringLiteral("changelog_log")) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return clErr(QStringLiteral("changelog_read_failed"),
            QStringLiteral("%1: could not read \"%2\"").arg(tool, path));
    }
    *content = QString::fromUtf8(f.readAll());
    return {};
}

// ANTS-7436 — the head of every changelog_log write reply: ok, the op, and the
// changelog's file name.
QJsonObject clReplyHeader(const QString &op, const QString &clPath) {
    QJsonObject out;
    out["ok"]   = true;
    out["op"]   = op;
    out["file"] = clPath.section('/', -1);
    return out;
}

// ANTS-7436 — the roadmap read changelog_log's two roadmap-citing paths share:
// find the ROADMAP.md, open it, then fetch its bullets through `fetch` (the
// caller's roadmapBullets, which is a private member). Each caller decides what
// a missing, unreadable or refused roadmap means.
enum class ClRoadmapRead { Ok, NoRoadmap, ReadFailed, Refused };
struct ClRoadmap {
    ClRoadmapRead status = ClRoadmapRead::NoRoadmap;
    QString path;
    QVector<RoadmapParse::BulletRecord> bullets;
    QJsonDocument refusal;   // set when status is Refused
};
template <typename Fetch>
ClRoadmap clReadRoadmap(const QString &callerCanonical, Fetch &&fetch) {
    ClRoadmap r;
    r.path = findRoadmapUnder(callerCanonical);
    if (r.path.isEmpty()) return r;
    // ANTS-3863 — the read is the provider's, and openFailed() forces the open.
    auto rmText = RoadmapSource::RoadmapText::fromFile(r.path);
    if (rmText.openFailed()) {
        r.status = ClRoadmapRead::ReadFailed;
        return r;
    }
    // ANTS-3793 — the store when this project is migrated, the file's text
    // when it is not; a refusal is surfaced rather than served from markdown.
    RoadmapSource::ReadError why = RoadmapSource::ReadError::None;
    QString err;
    r.bullets = fetch(rmText, &why, &err);
    if (why != RoadmapSource::ReadError::None) {
        QJsonObject srcOut;
        rcRoadmapSourceRefused(srcOut, why, err);
        r.refusal = QJsonDocument(srcOut);
        r.status  = ClRoadmapRead::Refused;
        return r;
    }
    r.status = ClRoadmapRead::Ok;
    return r;
}

QJsonDocument clAtomicWrite(const QString &path, const QByteArray &utf8) {
    QSaveFile cw(path);
    if (!cw.open(QIODevice::WriteOnly | QIODevice::Text)) {
        return clErr(QStringLiteral("changelog_write_failed"),
            QStringLiteral("changelog_log: could not open \"%1\" for "
                           "writing").arg(path));
    }
    if (cw.write(utf8) != utf8.size() || !cw.commit()) {
        return clErr(QStringLiteral("changelog_write_failed"),
            QStringLiteral("changelog_log: atomic write of \"%1\" failed")
                .arg(path));
    }
    return {};
}

// ANTS-6892 — a writing op's last step, after its shared reply fields. A dry
// run adds `dry_run` and the would-be file size as `bytes`; a write saves the
// file and adds its byte counts (ANTS-3723). Returns the reply, or the refusal
// when the write fails.
QJsonDocument clPreviewOrWrite(QJsonObject &out, const QString &clPath,
                               const QString &markdown, bool dryRun) {
    const QByteArray utf8 = markdown.toUtf8();
    if (dryRun) {
        out["dry_run"] = true;
        out["bytes"]   = static_cast<qint64>(utf8.size());
        return QJsonDocument(out);
    }
    const qint64 before = QFileInfo(clPath).size();
    if (const QJsonDocument e = clAtomicWrite(clPath, utf8); !e.isNull())
        return e;
    rcSetWriteBytes(out, before, static_cast<qint64>(utf8.size()));
    return QJsonDocument(out);
}

// ANTS-7994 — the caller_cwd refusals both changelog verbs share. A missing
// caller_cwd refuses `caller_cwd_required` (docs/standards/mcp-tools.md); one
// that is not an existing directory refuses `no_changelog`. `verb` names the
// caller in the message.
QJsonDocument clRequireCaller(const QJsonObject &req, const QString &verb,
                              QString *callerRaw) {
    *callerRaw = req.value(QStringLiteral("caller_cwd")).toString();
    if (callerRaw->isEmpty()) {
        return clErr(QStringLiteral("caller_cwd_required"),
            QStringLiteral("%1: caller_cwd is required").arg(verb));
    }
    return {};
}

QJsonDocument clCanonicalCaller(const QString &verb, const QString &callerRaw,
                                QString *callerCanonical) {
    *callerCanonical = QFileInfo(callerRaw).canonicalFilePath();
    if (callerCanonical->isEmpty()) {
        return clErr(QStringLiteral("no_changelog"),
            QStringLiteral("%1: caller_cwd \"%2\" does not canonicalise "
                           "to an existing directory").arg(verb, callerRaw));
    }
    return {};
}

// Every changelog_log op's opening: caller_cwd to a canonical root, then
// the CHANGELOG.md to write, or the refusal to send (a null document on
// success). An explicit `path` reaches a nested changelog (ANTS-4812).
QJsonDocument clFindChangelog(const QJsonObject &req, const QString &callerRaw,
                              QString *callerCanonical, QString *clPath) {
    if (const QJsonDocument e = clCanonicalCaller(
            QStringLiteral("changelog_log"), callerRaw, callerCanonical);
        !e.isNull())
        return e;
    const auto clTarget = resolveChangelogTarget(
        req, *callerCanonical, QStringLiteral("changelog_log"));
    if (clTarget.bad) return QJsonDocument(clTarget.err);
    *clPath = clTarget.path;
    if (clPath->isEmpty()) {
        // ANTS-2040 — distinguish "no changelog at all" from "found a
        // YAML changelog the Keep-a-Changelog writer can't append to".
        // project_layout discovers data/changelog.yaml &c (ANTS-1574),
        // so a bare no_changelog would mislead a caller whose reader
        // already saw the file. Refuse with format_mismatch + an Edit
        // fallback so they don't chase a phantom-missing changelog.
        const QString yamlPath = findYamlChangelogUnder(*callerCanonical);
        if (!yamlPath.isEmpty()) {
            QJsonObject env;
            env["ok"]     = false;
            env["code"]   = QStringLiteral("format_mismatch");
            env["error"]  = QStringLiteral(
                "changelog_log: \"%1\" is a YAML changelog; the writer "
                "only appends to Keep-a-Changelog Markdown (CHANGELOG.md) "
                "and can't emit this format yet")
                    .arg(yamlPath);
            env["path"]   = yamlPath;
            env["format"] = QStringLiteral("yaml");
            env["hint"]   = QStringLiteral(
                "Edit the YAML changelog directly — append a "
                "`- version:/date:/tags:/body:` block in its schema. "
                "YAML-changelog writes aren't supported by changelog_log "
                "yet (ANTS-2040).");
            return QJsonDocument(env);
        }
        return clErr(QStringLiteral("no_changelog"),
            QStringLiteral("changelog_log: no CHANGELOG.md under \"%1\"")
                .arg(*callerCanonical));
    }
    return {};
}

// ANTS-7436 — what a changelog_log write holds from its opening to its reply.
struct ClWriteOpening {
    QString callerCanonical;
    QString clPath;
    bool dryRun = false;                  // ANTS-2136
    std::unique_ptr<FileTurn> turn;       // ANTS-6468 — one writer at a time
};

// The opening add and add_batch share: find the changelog, read `dry_run`,
// take the file's turn. Returns the refusal to send, or a null document.
QJsonDocument clOpenForWrite(const QJsonObject &req, const QString &callerRaw,
                             ClWriteOpening *open) {
    if (const QJsonDocument e = clFindChangelog(
            req, callerRaw, &open->callerCanonical, &open->clPath);
        !e.isNull())
        return e;
    open->dryRun = req.value(QStringLiteral("dry_run")).toBool();
    open->turn.reset(new FileTurn(changelogTurn(open->clPath)));
    if (!open->turn->held()) return clBusy();
    return {};
}

// ANTS-5246 — op:"amend": one phrase under [Unreleased]. There is no route to
// a released section, because those are frozen records: a caller naming one is
// told so rather than having `version` ignored.
QJsonDocument clAmend(const QJsonObject &req, const QString &clPath, bool dryRun) {
    if (req.contains(QStringLiteral("version"))) {
        return clErr(QStringLiteral("not_unreleased"),
            QStringLiteral("changelog_log: op:amend edits `## [Unreleased]` "
                           "only; a released section is a frozen record"));
    }
    const QString oldText = req.value(QStringLiteral("old_text")).toString();
    if (oldText.trimmed().isEmpty() || !req.contains(QStringLiteral("new_text"))) {
        return clErr(QStringLiteral("missing_field"),
            QStringLiteral("changelog_log: op:amend needs `old_text` and "
                           "`new_text` (empty deletes the phrase)"));
    }
    QString newText = req.value(QStringLiteral("new_text")).toString();
    QStringList scrubbed;
    rcScrubLeakedToolXml(newText, scrubbed);

    QString markdown;
    if (const QJsonDocument e = clReadFile(clPath, &markdown); !e.isNull())
        return e;
    const ChangelogLog::AmendResult res = ChangelogLog::amendUnreleased(
        markdown, oldText, newText, req.value(QStringLiteral("id")).toString());
    if (!res.ok) return clErr(res.code, res.error);

    QJsonObject out = clReplyHeader(QStringLiteral("amend"), clPath);
    out["section"] = QStringLiteral("Unreleased");
    out["line"]    = res.line;
    out["changed"] = res.changed;
    if (res.wrapped) out["wrapped"] = true;
    if (res.lineRemoved) out["line_removed"] = true;
    else out["line_text"] = res.lineText;
    if (res.lineTexts.size() > 1)  // ANTS-6796 — line_text shows only the first
        out["line_texts"] = QJsonArray::fromStringList(res.lineTexts);
    clSetScrubbed(out, scrubbed);

    if (!dryRun && !res.changed) return QJsonDocument(out);
    return clPreviewOrWrite(out, clPath, res.markdown, dryRun);
}

// ANTS-3495 — op:"normalize": reorder the `### <category>` blocks in
// `## [Unreleased]` into canonical Keep-a-Changelog order. No summary/
// body/id/category resolution — it rewrites layout, not content.
// ANTS-3381 completes it: the other half of the ANTS-2125 advisory,
// relocating stray interleaved prose, now runs in the same atomic
// write and is previewed line by line in `moves[]`.
QJsonDocument clNormalize(const QString &clPath, bool dryRun) {
    QString clMarkdown;
    if (const QJsonDocument e = clReadFile(clPath, &clMarkdown); !e.isNull())
        return e;

    const auto res = ChangelogLog::normalizeUnreleased(clMarkdown);
    if (!res.ok) {
        return clErr(res.code, res.error);
    }

    auto orderArr = [](const QStringList &v) {
        QJsonArray a;
        for (const QString &s : v) a.append(s);
        return a;
    };
    // ANTS-3381 — normalize now folds stray prose into the bullet above
    // it, so anything the scanner still sees is prose a fold could not
    // reach: a heading sits between it and the nearest bullet, and
    // indenting it would not put it under that bullet at all. Say which
    // case this is rather than repeating the pre-3381 "separate
    // follow-up" line, which no longer describes anything pending.
    auto proseAdvisory = [](int line) {
        return QStringLiteral(
            "changelog_log: `## [Unreleased]` still interleaves "
            "non-heading prose between `### ` blocks (first at line %1). "
            "op:normalize folds stray prose into the bullet above it, but "
            "this line is separated from that bullet by a heading, so "
            "there is no bullet to fold it into — tidy it by hand or "
            "leave in place.").arg(line);
    };
    // ANTS-3381 — the fold preview. Unconditional (dry_run and write
    // alike): the failure mode the accepted policy tolerates is a
    // stand-alone paragraph being absorbed by the entry above it, and
    // this list is the only thing that surfaces it.
    auto movesArr = [](const QVector<ChangelogLog::ProseMove> &v) {
        QJsonArray a;
        for (const auto &m : v) {
            QJsonObject o;
            o["from_line"]  = m.from_line;
            o["under_line"] = m.under_line;
            o["text"]       = m.text;
            a.append(o);
        }
        return a;
    };

    QJsonObject out = clReplyHeader(QStringLiteral("normalize"), clPath);
    out["changed"]      = res.changed;
    out["order_before"] = orderArr(res.order_before);
    out["order_after"]  = orderArr(res.order_after);
    out["prose_moved"]  = res.prose_moves.size();
    if (!res.prose_moves.isEmpty())
        out["moves"] = movesArr(res.prose_moves);
    if (res.malformed_section)
        out["advisory"] = proseAdvisory(res.malformed_line);

    // An already-canonical section writes nothing.
    if (!dryRun && !res.changed) {
        out["bytes"] = static_cast<qint64>(res.markdown.toUtf8().size());
        return QJsonDocument(out);
    }
    // ANTS-3723 — a reorder adds no content, so its bytes_written is 0; a
    // fold adds two indent spaces per relocated line, and a merge drops a
    // heading.
    return clPreviewOrWrite(out, clPath, res.markdown, dryRun);
}

// ANTS-4363 — op:"release": CLOSE `## [Unreleased]` into a version block
// and open a fresh empty one above it. The one changelog edit every
// release makes, and the only one the verb did not own — so a file the
// verb otherwise writes had its version headings typed by hand, at the
// highest-stakes moment. A project whose release workflow greps
// `^## \[<version>\]` for release notes publishes an EMPTY body when
// that heading is a character out.
QJsonDocument clRelease(const QJsonObject &req, const QString &clPath, bool dryRun) {
    const QString version = req.value(QStringLiteral("version")).toString();
    const QString relDate = req.value(QStringLiteral("date")).toString();

    QString clMarkdown;
    if (const QJsonDocument e = clReadFile(clPath, &clMarkdown); !e.isNull())
        return e;

    // ANTS-5484 — `dated:true` closes under `## <date>` for a project
    // with no versions. It names no version, so passing one is a
    // contradiction the caller must resolve, not one the verb picks.
    const bool dated = req.value(QStringLiteral("dated")).toBool(false);
    if (dated && !version.trimmed().isEmpty()) {
        return clErr(QStringLiteral("bad_args"),
            QStringLiteral("changelog_log: `dated:true` closes under the "
                           "date alone, so it takes no `version`"));
    }
    // ANTS-5522 — the release's `**Theme:**` line. A dated close may
    // merge into a section that already exists, so it has no one place
    // for a theme and refuses one.
    const QJsonValue themeArg = req.value(QStringLiteral("theme"));
    if (!themeArg.isUndefined() && !themeArg.isString())
        return clErr(QStringLiteral("bad_args"),
            QStringLiteral("changelog_log: `theme` must be a string"));
    const QString theme = themeArg.toString().trimmed();
    if (dated && !theme.isEmpty())
        return clErr(QStringLiteral("bad_args"),
            QStringLiteral("changelog_log: `dated:true` takes no `theme`"));
    const auto res = dated
        ? ChangelogLog::closeUnreleasedDated(clMarkdown, relDate)
        : ChangelogLog::closeUnreleased(clMarkdown, version, relDate, theme);
    if (!res.ok) return clErr(res.code, res.error);

    QJsonObject out = clReplyHeader(QStringLiteral("release"), clPath);
    if (dated) {
        out["dated"]  = true;
        out["merged"] = res.merged;
    } else {
        out["version"] = version.trimmed();
        if (!theme.isEmpty()) out["theme"] = theme;
    }
    out["heading"]       = res.heading;
    // ANTS-4833 — on the dry run as well as the write. It is the release
    // path's only unpredictable field, so previewing everything except it
    // leaves the caller unable to see which date the heading will carry —
    // and that date is what a release-notes grep keys on.
    out["date"]          = res.date;
    out["line"]          = res.line;
    // The closed section's content, because a caller wants it as release
    // notes immediately — otherwise they re-read the file they just wrote.
    //
    // ANTS-4561 — capped by default, because a large `[Unreleased]` made
    // the reply too big for a tool result. A cut body says so and how to
    // read the rest.
    {
        const QByteArray fullBody = res.released_body.toUtf8();
        // max_body_bytes: default 16384; 0 or less = no cap; any other
        // value is moved into [2000, 1 MiB], and a moved one is reported.
        constexpr qint64 kDefaultCap = 16384;
        constexpr qint64 kMinCap     = 2000;
        constexpr qint64 kMaxCap     = 1048576;   // 1 MiB
        qint64 cap = kDefaultCap;
        const QJsonValue mbv = req.value(QStringLiteral("max_body_bytes"));
        if (mbv.isDouble()) {
            const qint64 want = static_cast<qint64>(mbv.toDouble());
            if (want <= 0)            cap = 0;     // explicit opt-out
            else if (want < kMinCap)  cap = kMinCap;
            else if (want > kMaxCap)  cap = kMaxCap;
            else                      cap = want;
            if (want > 0 && cap != want)   // ANTS-7075
                out["max_body_bytes_effective"] = cap;
        }
        if (cap > 0 && fullBody.size() > cap) {
            // Cut the bytes, not a QString a character at a time — this
            // body can be 600 KB.
            const QByteArray headBytes = Utf8Cut::prefix(fullBody, cap);
            out["released_body"] =
                QString::fromUtf8(headBytes) +
                QStringLiteral("\n\n... [released_body truncated at %1 of "
                               "%2 bytes — read the whole section with "
                               "read_region section=\"%3\", or pass "
                               "max_body_bytes (0 for no cap)] ...")
                    .arg(cap)
                    .arg(fullBody.size())
                    .arg(res.heading);
            out["released_body_truncated"] = true;
            out["released_body_bytes"]     =
                static_cast<qint64>(fullBody.size());
        } else {
            out["released_body"] = res.released_body;
        }
    }

    out["written"] = !dryRun;
    return clPreviewOrWrite(out, clPath, res.markdown, dryRun);
}

// ANTS-3584 — op:"add_subsection": write a DATED feature-grouped block
// (`### <date> <Category> — <headline>` + prose + bullets) at the TOP of
// `## [Unreleased]`, for changelogs grouped by dated topic rather than flat
// categories (Vestige/3D_Engine house style). Opt-in; the flat add /
// add_from_roadmap paths are unchanged.
QJsonDocument clAddSubsection(const QJsonObject &req, const QString &clPath,
                              bool dryRun) {
    QString headline = req.value(QStringLiteral("headline")).toString();
    if (headline.trimmed().isEmpty()) {
        return clErr(QStringLiteral("missing_field"),
            QStringLiteral("changelog_log: op:\"add_subsection\" requires "
                           "`headline`"));
    }
    QString category = req.value(QStringLiteral("category")).toString();
    if (category.isEmpty()) {
        const QString kind = req.value(QStringLiteral("kind")).toString();
        if (kind.isEmpty()) {
            return clErr(QStringLiteral("missing_field"),
                QStringLiteral("changelog_log: op:\"add_subsection\" "
                               "requires `category` or `kind` (to derive "
                               "it)"));
        }
        category = ChangelogLog::kindToCategory(kind);
    }
    // The block leads with the date (newest-first); default to today.
    QString date = req.value(QStringLiteral("date")).toString().trimmed();
    if (date.isEmpty())
        date = QDate::currentDate().toString(QStringLiteral("yyyy-MM-dd"));
    // ANTS-5148 — changelog_query reads a heading as a dated topic only
    // when QDate parses its date (ANTS-3533 § 3), so refuse one it cannot.
    if (!QDate::fromString(date, QStringLiteral("yyyy-MM-dd")).isValid()) {
        return clErr(QStringLiteral("bad_args"),
            QStringLiteral("changelog_log: op:\"add_subsection\" `date` "
                           "\"%1\" is not a yyyy-MM-dd date")
                .arg(date.left(64)));
    }
    QString subBody = req.value(QStringLiteral("body")).toString();

    // Render optional bullets — each a bare string summary, or an object
    // {summary (required), body?, id?}. Empty summaries are skipped.
    QStringList bulletBlocks;
    QStringList scrubbed;   // ANTS-6637 — reported, as op:"add" does
    const QJsonArray bulletsArr =
        req.value(QStringLiteral("bullets")).toArray();
    for (const QJsonValue &bv : bulletsArr) {
        QString bs, bb, bid;
        if (bv.isString()) {
            bs = bv.toString();
        } else if (bv.isObject()) {
            const QJsonObject bo = bv.toObject();
            bs  = bo.value(QStringLiteral("summary")).toString();
            bb  = bo.value(QStringLiteral("body")).toString();
            bid = bo.value(QStringLiteral("id")).toString();
        }
        if (bs.trimmed().isEmpty()) continue;
        rcScrubLeakedToolXml(bs, scrubbed);
        rcScrubLeakedToolXml(bb, scrubbed);
        bulletBlocks.append(ChangelogLog::formatBullet(bs, bb, bid));
    }

    rcScrubLeakedToolXml(headline, scrubbed);
    rcScrubLeakedToolXml(subBody, scrubbed);

    QString clMarkdown;
    if (const QJsonDocument e = clReadFile(clPath, &clMarkdown); !e.isNull())
        return e;

    const auto res = ChangelogLog::insertUnreleasedSubsection(
        clMarkdown, date, category, headline, subBody, bulletBlocks);
    if (!res.ok) {
        return clErr(res.code, res.error);
    }

    const QString heading = QStringLiteral("### %1 %2 — %3")
                                .arg(date, category, headline.trimmed());
    QJsonObject out = clReplyHeader(QStringLiteral("add_subsection"), clPath);
    out["category"] = category;
    out["date"]     = date;
    out["heading"]  = heading;
    out["line"]     = res.line;
    out["section"]  = QStringLiteral("Unreleased");   // as op:"add" names it
    clSetScrubbed(out, scrubbed);
    out["written"]  = !dryRun;
    return clPreviewOrWrite(out, clPath, res.markdown, dryRun);
}

// One flat entry for op:"add" or op:"add_from_roadmap", before it is
// rendered as a bullet.
struct ClEntry {
    QString summary, body, id, category;
    QString laymanOmitted;   // ANTS-5673
};

// op:"add" — the entry's summary and category from the call's own arguments.
// `entry.id` and `entry.body` are already set. A refusal comes back non-null.
QJsonDocument clResolveAdd(const QJsonObject &req, ClEntry &entry) {
    const QString reqCategory = req.value(QStringLiteral("category")).toString();
    const QString &id = entry.id;
    QString &summary  = entry.summary;
    QString &category = entry.category;
    summary = req.value(QStringLiteral("summary")).toString();
    if (summary.isEmpty()) {
        return clErr(QStringLiteral("missing_field"),
            QStringLiteral("changelog_log: op:\"add\" requires "
                           "`summary`"));
    }
    // ANTS-4629 — refuse a summary that already carries this verb's own
    // rendering, rather than wrapping it twice and reporting ok:true.
    {
        const QString why =
            ChangelogLog::preRenderedSummaryReason(summary, id);
        if (!why.isEmpty()) {
            return clErr(QStringLiteral("bad_summary"),
                QStringLiteral("changelog_log: %1").arg(why));
        }
    }
    if (!reqCategory.isEmpty()) {
        category = reqCategory;
    } else {
        const QString kind =
            req.value(QStringLiteral("kind")).toString();
        if (kind.isEmpty()) {
            return clErr(QStringLiteral("missing_field"),
                QStringLiteral("changelog_log: op:\"add\" requires "
                               "`category` or `kind` (to derive it)"));
        }
        category = ChangelogLog::kindToCategory(kind);
    }
    return {};
}

// Render `entry` as a bullet and insert it under `## [Unreleased]`.
QJsonDocument clInsertEntry(const QString &op, ClEntry entry, const QString &clPath,
                            bool dryRun) {
    QString &summary = entry.summary;
    QString &body    = entry.body;
    const QString &id            = entry.id;
    const QString &category      = entry.category;
    const QString &laymanOmitted = entry.laymanOmitted;

    // Scrub leaked tool-call XML from both fields (parity with
    // roadmap_log body handling).
    QStringList scrubbed;
    rcScrubLeakedToolXml(summary, scrubbed);
    rcScrubLeakedToolXml(body, scrubbed);

    const QString bullet = ChangelogLog::formatBullet(summary, body, id);

    QString clMarkdown;
    if (const QJsonDocument e = clReadFile(clPath, &clMarkdown); !e.isNull())
        return e;

    // ANTS-4563 — a mixed section routes to the dated-topic form at the top;
    // routeOrInsertUnreleased holds the decision and its reasons.
    const ClRoutedInsert routedInsert = routeOrInsertUnreleased(
        clMarkdown, category, summary, body, id, bullet);
    const ChangelogLog::InsertResult &res = routedInsert.res;
    const bool routeToSubsection = routedInsert.routed;
    if (!res.ok) {
        return clErr(res.code, res.error);
    }
    const QString &echoLine = routedInsert.echoLine;

    QJsonObject out = clReplyHeader(op, clPath);
    out["category"]         = category;
    out["line"]             = res.line;
    out["created_category"] = res.created_category;
    out["section"] = QStringLiteral("Unreleased");   // ANTS-4847
    // ANTS-4629 — echo what is written, on the write as on the preview, so a
    // malformed bullet is visible without a re-read.
    out["bullet"]           = echoLine;
    // ANTS-4563 — a routed write changed SHAPE, so it says so. Silence here
    // would leave a caller unable to tell it from a flat insert, and
    // `bullet` then carries a dated heading rather than a bullet.
    if (routeToSubsection) out["routed_to_subsection"] = true;
    if (!id.isEmpty()) out["id"] = id;
    if (!laymanOmitted.isEmpty())
        out["layman_body_omitted"] = laymanOmitted;   // ANTS-5673
    // ANTS-2125 — non-blocking advisory: the Unreleased section already
    // interleaves non-heading prose between its `### ` category blocks, so
    // the layout is malformed. Surface it (parity with roadmap_log
    // possible_duplicates) so the caller can tidy it before the insert
    // compounds it.
    if (res.malformed_section) {
        out["advisory"] = changelogMalformedAdvisory(
            res.malformed_line, /*plural=*/false, /*applied=*/!dryRun);
    }
    clSetScrubbed(out, scrubbed);
    return clPreviewOrWrite(out, clPath, res.markdown, dryRun);  // ANTS-2136
}

}  // namespace

// ANTS-3533 — changelog_query: read-only structured CHANGELOG.md reader,
// the symmetric read side of changelog_log. Mirrors cmdRoadmapQuery's
// arg/mode/refusal discipline. See docs/specs/ANTS-3533-changelog-query-read-verb-mirror.md.
QJsonDocument RemoteControl::cmdChangelogQuery(const QJsonObject &req) {
    const QString verb = QStringLiteral("changelog_query");
    QString callerRaw;
    if (const QJsonDocument e = clRequireCaller(req, verb, &callerRaw); !e.isNull())
        return e;
    QString callerCanonical;
    if (const QJsonDocument e = clCanonicalCaller(verb, callerRaw, &callerCanonical);
        !e.isNull())
        return e;

    // Refusals run in the Precedence order of ANTS-3533 § 2.3. The numbers
    // below are step labels and are not consecutive; the `section` alias's
    // bad_args sits in step (7).
    // (1) path resolution — no_changelog / format_mismatch.
    // ANTS-4812 — an explicit `path` wins over discovery; the read side takes
    // it too, or it cannot check what the write side just wrote.
    const auto clTarget = resolveChangelogTarget(
        req, callerCanonical, QStringLiteral("changelog_query"));
    if (clTarget.bad) return QJsonDocument(clTarget.err);
    const QString clPath = clTarget.path;
    if (clPath.isEmpty()) {
        if (!findYamlChangelogUnder(callerCanonical).isEmpty())
            return clErr(QStringLiteral("format_mismatch"),
                         QStringLiteral("changelog_query: found a YAML changelog; "
                                        "only Keep-a-Changelog Markdown (CHANGELOG.md) "
                                        "is read"));
        return clErr(QStringLiteral("no_changelog"),
                     QStringLiteral("changelog_query: no CHANGELOG.md found under \"%1\"")
                         .arg(callerCanonical));
    }

    // (2) bad_mode.
    const QString mode =
        req.value(QStringLiteral("mode")).toString(QStringLiteral("entries"));
    static const QStringList kModes = { QStringLiteral("entries"),
                                        QStringLiteral("version_index"),
                                        QStringLiteral("headline_only"),
                                        QStringLiteral("lint"),
                                        QStringLiteral("claim") };
    if (!kModes.contains(mode)) {
        QJsonObject env;
        env[QStringLiteral("ok")]       = false;
        env[QStringLiteral("code")]     = QStringLiteral("bad_mode");
        env[QStringLiteral("error")]    =
            QStringLiteral("changelog_query: unknown mode \"%1\"").arg(mode.left(64));
        env[QStringLiteral("accepted")] = QJsonArray::fromStringList(kModes);
        // ANTS-4754 — the accepted list alone is a dead end for the commonest
        // wrong guess. A caller after one version's entries reaches for
        // mode:"unreleased", gets a list that does not contain it, and concludes
        // no such filter exists — the argument it wants is `version`, and it has
        // worked all along. Measured: that reasoning produced a roadmap item
        // proposing a filter the verb already had.
        env[QStringLiteral("hint")] = QStringLiteral(
            "narrowing to ONE version block is the `version` argument, not a "
            "mode — pass version:\"Unreleased\" (or a bare token like "
            "\"0.7.107\"), which composes with every mode above.");
        return QJsonDocument(env);
    }

    // (4) id / ids parse — id+ids → bad_args; >100 → bad_args (§ 2.3).
    // ANTS-5146 — a present `id` or `ids` of the wrong JSON type is malformed,
    // not absent. Reading it as absent fell through to the full list, the
    // ANTS-3541 failure INV-8 forbids. JSON null still reads as absent.
    {
        const QJsonValue idv  = req.value(QStringLiteral("id"));
        const QJsonValue idsv = req.value(QStringLiteral("ids"));
        const auto present = [](const QJsonValue &v) {
            return !v.isUndefined() && !v.isNull();
        };
        if ((present(idv) && !idv.isString()) ||
            (present(idsv) && !idsv.isString() && !idsv.isArray()))
            return clErr(QStringLiteral("bad_args"),
                         QStringLiteral("changelog_query: `id` must be a string "
                                        "and `ids` an array or a string"));
    }
    const QString singleId = req.value(QStringLiteral("id")).toString().trimmed();
    const bool hasId = !singleId.isEmpty();
    QStringList reqIds;
    bool hasIds = false;
    {
        const QJsonValue idsv = req.value(QStringLiteral("ids"));
        if (idsv.isArray()) {
            const QJsonArray a = idsv.toArray();
            hasIds = !a.isEmpty();
            for (const QJsonValue &v : a) {
                const QString s = v.toString().trimmed();
                if (!s.isEmpty() && !reqIds.contains(s)) reqIds << s;
            }
        } else if (idsv.isString() && !idsv.toString().trimmed().isEmpty()) {
            hasIds = true;
            // ANTS-4784 — compiled once, not per call.
            static const QRegularExpression kIdListSep(
                QStringLiteral("[,\\s]+"));
            const auto parts =
                idsv.toString().split(kIdListSep, Qt::SkipEmptyParts);
            for (const QString &s : parts)
                if (!reqIds.contains(s)) reqIds << s;
        }
    }
    if (hasId && hasIds)
        return clErr(QStringLiteral("bad_args"),
                     QStringLiteral("changelog_query: pass either id or ids, not both"));
    if (reqIds.size() > 100)
        return clErr(QStringLiteral("bad_args"),
                     QStringLiteral("changelog_query: ids exceeds 100 entries"));
    const bool idMode = hasId || hasIds;

    // (5) bad_mode_combo — id/ids + version_index, or + lint.
    if (idMode && (mode == QLatin1String("version_index") ||
                   mode == QLatin1String("lint") ||
                   mode == QLatin1String("claim")))
        return clErr(QStringLiteral("bad_mode_combo"),
                     QStringLiteral("changelog_query: id/ids cannot combine with "
                                    "mode:%1").arg(mode));

    // --- parse (mtime+TTL cache, single-slot, path-keyed) ---
    const QFileInfo fi(clPath);
    const qint64 mtime = fi.lastModified().toMSecsSinceEpoch();
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const bool fresh = (m_changelogCachePath == clPath) &&
                       (m_changelogCacheMtimeMs == mtime) && mtime != 0 &&
                       (nowMs - m_changelogCacheStampMs <= kRoadmapCacheTtlMs);
    if (!fresh) {
        // ANTS-6989 — an unreadable file would parse as empty: no entries.
        QString md;
        if (const QJsonDocument e =
                clReadFile(clPath, &md, QStringLiteral("changelog_query"));
            !e.isNull())
            return e;
        // Prefix P = project roadmap prefix (ANTS-3533 § 3). Sniff from
        // the ROADMAP.md at the repo root; fall back to "ANTS".
        const QString roadmapPath = findRoadmapUnder(callerCanonical);
        const QString roadmapDir = roadmapPath.isEmpty()
            ? callerCanonical
            : QFileInfo(roadmapPath).absolutePath();
        const QString prefix =
            RoadmapFoldIn::sniffIdPrefix(roadmapDir, QStringLiteral("ANTS"));
        m_changelogCache       = ChangelogQuery::parse(md, prefix);
        m_changelogCachePrefix = prefix;
        m_changelogCachePath   = clPath;
        m_changelogCacheMtimeMs = mtime;
        m_changelogCacheStampMs = nowMs;
    }
    const ChangelogQuery::ParseResult &pr = m_changelogCache;

    // (7) bad_version — version filter matching no block (normalise Unreleased).
    // ANTS-3618 — `section` is accepted as an alias for `version`. Callers
    // arriving from roadmap_query reach for its vocabulary and pass
    // `section:"Unreleased"`; that landed in ignored_args[] and the verb
    // cheerfully returned every entry, which reads as "the filter found
    // everything" rather than "the filter was never applied". A CHANGELOG's
    // `## [X.Y.Z]` blocks ARE its sections, so the alias is exact — and a
    // value that is not a version still self-corrects, because the
    // bad_version refusal below lists the versions that do exist.
    QString versionFilter = req.value(QStringLiteral("version")).toString();
    const QString sectionAlias = req.value(QStringLiteral("section")).toString();
    if (!sectionAlias.isEmpty()) {
        if (!versionFilter.isEmpty() && versionFilter != sectionAlias) {
            QJsonObject env;
            env[QStringLiteral("ok")]    = false;
            env[QStringLiteral("code")]  = QStringLiteral("bad_args");
            env[QStringLiteral("error")] = QStringLiteral(
                "changelog_query: `section` is an alias for `version`; pass "
                "one or the other, not two different values (version=\"%1\", "
                "section=\"%2\")").arg(versionFilter.left(64),
                                       sectionAlias.left(64));
            return QJsonDocument(env);
        }
        versionFilter = sectionAlias;
    }
    const bool hasVersionFilter = !versionFilter.isEmpty();
    if (hasVersionFilter &&
        versionFilter.compare(QStringLiteral("Unreleased"), Qt::CaseInsensitive) == 0)
        versionFilter = QStringLiteral("Unreleased");
    if (hasVersionFilter) {
        bool exists = false;
        QStringList tokens;
        for (const ChangelogQuery::VersionInfo &vi : pr.versions) {
            tokens << vi.version;
            if (vi.version == versionFilter) exists = true;
        }
        // ANTS-5738 — a git tag names its section: "v0.7.117" is 0.7.117.
        if (!exists && versionFilter.startsWith(QLatin1Char('v')) &&
            tokens.contains(versionFilter.mid(1))) {
            versionFilter.remove(0, 1);
            exists = true;
        }
        if (!exists) {
            QJsonObject env;
            env[QStringLiteral("ok")]       = false;
            env[QStringLiteral("code")]     = QStringLiteral("bad_version");
            env[QStringLiteral("error")]    =
                QStringLiteral("changelog_query: no version block \"%1\"")
                    .arg(versionFilter.left(64));
            env[QStringLiteral("versions")] = QJsonArray::fromStringList(tokens);
            return QJsonDocument(env);
        }
    }

    // (8) bad_category — validate in every mode (validate-then-ignore, § 2.4).
    const QString category = req.value(QStringLiteral("category")).toString();
    if (!category.isEmpty() && !ChangelogLog::isValidCategory(category)) {
        QJsonObject env;
        env[QStringLiteral("ok")]       = false;
        env[QStringLiteral("code")]     = QStringLiteral("bad_category");
        env[QStringLiteral("error")]    =
            QStringLiteral("changelog_query: unknown category \"%1\"")
                .arg(category.left(64));
        env[QStringLiteral("accepted")] =
            QJsonArray::fromStringList(ChangelogLog::canonicalCategories());
        return QJsonDocument(env);
    }

    // ANTS-5543 — the READ-ONLY format check a push gate runs. It reads the
    // file itself rather than the parse cache: the parse drops exactly the
    // lines this reports. `findings` is always present, empty when clean,
    // because `ants-mcpd --call --exit-code` keys on it.
    if (mode == QLatin1String("lint")) {
        // ANTS-7811 — `kinds` keeps the findings of those kinds; counts still
        // cover the whole run. An unknown kind refuses: a typo must not read
        // as a clean pass. Null or an empty array is no filter.
        QSet<QString> kinds;
        if (const QJsonValue kv = req.value(QStringLiteral("kinds"));
            !kv.isUndefined() && !kv.isNull()) {
            if (!kv.isArray())
                return clErr(QStringLiteral("bad_args"),
                             QStringLiteral("changelog_query: kinds takes an array "
                                            "of finding kinds"));
            for (const QJsonValue &v : kv.toArray()) {
                const QString k = v.toString();
                if (!ChangelogQuery::lintKinds().contains(k))
                    return clErr(QStringLiteral("bad_args"),
                                 QStringLiteral("changelog_query: unknown lint kind "
                                                "\"%1\"; known: %2")
                                     .arg(k.left(64), ChangelogQuery::lintKinds().join(
                                                          QStringLiteral(", "))));
                kinds.insert(k);
            }
        }
        // ANTS-6637 — an unreadable file would lint as empty: a clean pass.
        QString md;
        if (const QJsonDocument e =
                clReadFile(clPath, &md, QStringLiteral("changelog_query"));
            !e.isNull())
            return e;
        const QString relPath = QDir(callerCanonical).relativeFilePath(clPath);
        QList<DocFinding::Finding> fs = ChangelogQuery::lint(
            md, relPath, hasVersionFilter ? versionFilter : QString());
        QJsonObject out;
        // ANTS-5507 — `release:true` adds the checks that need the roadmap
        // store and git. Opt-in, so the format gate's findings do not move.
        if (req.value(QStringLiteral("release")).toBool(false)) {
            QDate since;
            const QString sinceArg = req.value(QStringLiteral("since")).toString();
            if (!sinceArg.isEmpty()) {
                since = QDate::fromString(sinceArg, Qt::ISODate);
                // ANTS-7306 — or a release tag ("v1.2.0" / "1.2.0"): the
                // window starts at that version section's date.
                if (!since.isValid()) {
                    const QString ver = sinceArg.startsWith(QLatin1Char('v'))
                        ? sinceArg.mid(1) : sinceArg;
                    for (const ChangelogQuery::VersionInfo &vi : pr.versions)
                        if (!vi.unreleased && vi.version == ver) {
                            since = QDate::fromString(vi.date.left(10), Qt::ISODate);
                            break;
                        }
                }
                if (!since.isValid())
                    return clErr(QStringLiteral("bad_args"),
                                 QStringLiteral("changelog_query: since takes a "
                                                "YYYY-MM-DD date or a release tag "
                                                "with a dated section; \"%1\" is "
                                                "neither").arg(sinceArg));
            }
            RoadmapSource::ReadError storeWhy = RoadmapSource::ReadError::None;
            QString skipped;
            auto facts = clReleaseFacts(
                roadmapStoreOrNull(&storeWhy, nullptr),
                rcProjectRootFor(callerCanonical), pr, &since, &skipped);
            if (facts) {
                // ANTS-7874 — a named window widens the cited check too.
                if (!sinceArg.isEmpty()) facts->citedSince = since;
                // Format findings first, then these: emission order is the order
                // a reader works through them.
                QStringList described;
                const QList<DocFinding::Finding> rf = ChangelogQuery::releaseLint(
                    md, m_changelogCachePrefix, relPath,
                    hasVersionFilter ? versionFilter : QString(), *facts, &described);
                for (DocFinding::Finding finding : rf) {
                    finding.emissionIndex = int(fs.size());
                    fs.append(finding);
                }
                QJsonObject rel;
                rel[QStringLiteral("since")] = since.toString(Qt::ISODate);
                rel[QStringLiteral("shipped_in_window")] = int(facts->shippedSince.size());
                rel[QStringLiteral("decided")]    = int(facts->decided.size());
                rel[QStringLiteral("latest_tag")] = facts->latestTag;
                // ANTS-8018 — uncited, but an entry's words match: said, so a
                // wrong match is not a silent pass.
                if (!described.isEmpty())
                    rel[QStringLiteral("described_without_id")] =
                        QJsonArray::fromStringList(described);
                out[QStringLiteral("release")] = rel;
            } else {
                // Said, never a silent clean pass: a check that did not run
                // must not read as one that found nothing.
                out[QStringLiteral("release_skipped")] = skipped;
            }
        }
        out[QStringLiteral("ok")]       = true;
        out[QStringLiteral("path")]     = clPath;
        out[QStringLiteral("mode")]     = mode;
        out[QStringLiteral("counts")]   = DocFinding::countsByVerbAndKind(fs);
        if (!kinds.isEmpty())
            fs.removeIf([&kinds](const DocFinding::Finding &finding) {
                return !kinds.contains(finding.kind);
            });
        if (req.value(QStringLiteral("ids_only")).toBool(false))   // ANTS-8012
            fs = ChangelogQuery::foldReleaseIds(fs, m_changelogCachePrefix);
        out[QStringLiteral("findings")] = DocFinding::toJson(fs);
        if (hasVersionFilter) out[QStringLiteral("version")] = versionFilter;
        return QJsonDocument(out);
    }

    // (9) offset / limit shape (bad_args).
    int offset = 0;
    if (req.contains(QStringLiteral("offset"))) {
        const QJsonValue v = req.value(QStringLiteral("offset"));
        const double d = v.toDouble(-1);
        if (!v.isDouble() || d < 0 || d != std::floor(d))
            return clErr(QStringLiteral("bad_args"),
                         QStringLiteral("changelog_query: offset must be a "
                                        "non-negative integer"));
        offset = static_cast<int>(d);
    }
    int limitArg = -1;
    bool passedLimit = false;
    if (req.contains(QStringLiteral("limit"))) {
        const QJsonValue v = req.value(QStringLiteral("limit"));
        const double d = v.toDouble(0);
        if (!v.isDouble() || d < 1 || d != std::floor(d))
            return clErr(QStringLiteral("bad_args"),
                         QStringLiteral("changelog_query: limit must be an "
                                        "integer >= 1"));
        limitArg = static_cast<int>(d);
        passedLimit = true;
    }

    const bool headlineOnly = (mode == QLatin1String("headline_only"));
    const bool includeBody  = req.value(QStringLiteral("include_body")).toBool(false);

    auto entryToJson = [&](const ChangelogQuery::Entry &e) {
        QJsonObject o;
        o[QStringLiteral("version")]  = e.version;
        o[QStringLiteral("category")] = e.category;
        o[QStringLiteral("ids")]      = QJsonArray::fromStringList(e.ids);
        if (headlineOnly) {
            o[QStringLiteral("text_oneline")] = e.text.simplified();
        } else {
            o[QStringLiteral("date")]       = e.date;
            o[QStringLiteral("unreleased")] = e.unreleased;
            o[QStringLiteral("text")]       = e.text;
            if (includeBody && !e.body.isEmpty())
                o[QStringLiteral("body")] = e.body;
        }
        return o;
    };

    QJsonObject out;
    out[QStringLiteral("ok")]   = true;
    out[QStringLiteral("path")] = clPath;
    out[QStringLiteral("mode")] = mode;

    if (mode == QLatin1String("version_index")) {
        QJsonArray versions;
        for (const ChangelogQuery::VersionInfo &vi : pr.versions) {
            if (hasVersionFilter && vi.version != versionFilter) continue;
            QJsonObject o;
            o[QStringLiteral("version")]     = vi.version;
            o[QStringLiteral("date")]        = vi.date;
            o[QStringLiteral("unreleased")]  = vi.unreleased;
            o[QStringLiteral("entry_count")] = vi.entry_count;
            if (vi.uncategorised_count > 0)  // ANTS-7811 — absent means none
                o[QStringLiteral("uncategorised_count")] = vi.uncategorised_count;
            QJsonObject cats;
            for (const auto &p : vi.categories) cats[p.first] = p.second;
            o[QStringLiteral("categories")] = cats;
            versions << o;
        }
        const PaginationEngine::PageResult page =
            PaginationEngine::pageBullets(versions, offset,
                                          passedLimit ? limitArg : -1, {},
                                          PaginationEngine::pageCapBytes(req));
        out[QStringLiteral("versions")] = page.slice;
        out[QStringLiteral("count")]    = page.slice.size();
        out[QStringLiteral("total")]    = page.total;
        out[QStringLiteral("offset")]   = page.offset;
        if (page.truncated) {
            out[QStringLiteral("truncated")]   = true;
            out[QStringLiteral("next_offset")] = page.nextOffset;
        }
        if (hasVersionFilter) out[QStringLiteral("version")] = versionFilter;
        return QJsonDocument(out);
    }

    // ANTS-5738 — did a claim ship by a release? The caller judges the match
    // from the lines quoted; `found` says only that one was near enough.
    if (mode == QLatin1String("claim")) {
        const QString claim = req.value(QStringLiteral("query")).toString().left(400);
        const ChangelogQuery::ClaimResult r =
            ChangelogQuery::checkClaim(pr, versionFilter, claim);
        if (r.words.isEmpty())
            return clErr(QStringLiteral("bad_args"),
                         QStringLiteral("changelog_query: mode:claim needs `query`, "
                                        "the claim in words"));
        QJsonArray matches;
        for (const ChangelogQuery::ClaimMatch &m : r.matches) {
            if (!category.isEmpty() && m.entry.category != category) continue;
            QJsonObject o;
            o[QStringLiteral("version")]  = m.entry.version;
            o[QStringLiteral("date")]     = m.entry.date;
            o[QStringLiteral("category")] = m.entry.category;
            o[QStringLiteral("ids")]      = QJsonArray::fromStringList(m.entry.ids);
            o[QStringLiteral("text")]     = m.entry.text;
            o[QStringLiteral("lines")]    = QJsonArray::fromStringList(m.lines);
            if (!m.missing.isEmpty())
                o[QStringLiteral("missing_words")] =
                    QJsonArray::fromStringList(m.missing);
            matches << o;
        }
        const PaginationEngine::PageResult page = PaginationEngine::pageBullets(
            matches, offset, passedLimit ? limitArg : 10, {},
            PaginationEngine::pageCapBytes(req));
        out[QStringLiteral("version")] = r.version;
        out[QStringLiteral("words")]   = QJsonArray::fromStringList(r.words);
        out[QStringLiteral("found")]   = page.total > 0;
        out[QStringLiteral("matches")] = page.slice;
        out[QStringLiteral("count")]   = page.slice.size();
        out[QStringLiteral("total")]   = page.total;
        out[QStringLiteral("offset")]  = page.offset;
        if (page.truncated) {
            out[QStringLiteral("truncated")]   = true;
            out[QStringLiteral("next_offset")] = page.nextOffset;
        }
        return QJsonDocument(out);
    }

    // entries / headline_only.
    QString needle = req.value(QStringLiteral("query")).toString();
    if (needle.size() > 200) needle.truncate(200);
    needle = needle.toLower();

    QJsonArray arr;
    QStringList matchedIds, missingIds;
    if (idMode) {
        const QStringList requested = hasId ? QStringList{ singleId } : reqIds;
        QSet<QString> realIds;
        QHash<QString, QString> ciToReal;
        for (const ChangelogQuery::Entry &e : pr.entries)
            for (const QString &id : e.ids) {
                realIds.insert(id);
                ciToReal.insert(id.toLower(), id);
            }
        // bad_case — SINGULAR id only, case-only mismatch (§ 2.3).
        if (hasId && !realIds.contains(singleId)) {
            const auto it = ciToReal.constFind(singleId.toLower());
            if (it != ciToReal.constEnd()) {
                QJsonObject env;
                env[QStringLiteral("ok")]           = false;
                env[QStringLiteral("code")]         = QStringLiteral("bad_case");
                env[QStringLiteral("error")]        =
                    QStringLiteral("changelog_query: id \"%1\" differs only by "
                                   "case from \"%2\"").arg(singleId, it.value());
                env[QStringLiteral("canonical_id")] = it.value();
                return QJsonDocument(env);
            }
        }
        QSet<QString> reqExact(requested.begin(), requested.end());
        for (const QString &r : requested)
            (realIds.contains(r) ? matchedIds : missingIds) << r;
        for (const ChangelogQuery::Entry &e : pr.entries) {
            bool hit = false;
            for (const QString &id : e.ids)
                if (reqExact.contains(id)) { hit = true; break; }
            if (hit) arr << entryToJson(e);
        }
    } else {
        for (const ChangelogQuery::Entry &e : pr.entries) {
            if (hasVersionFilter && e.version != versionFilter) continue;
            if (!category.isEmpty() && e.category != category) continue;
            if (!needle.isEmpty() &&
                !e.text.toLower().contains(needle) &&
                !e.body.toLower().contains(needle))
                continue;
            arr << entryToJson(e);
        }
    }

    // ANTS-3576 — auto-downshift the fat entries[] to the lean headline_only
    // shape when it would truncate (mirrors ANTS-3543 for roadmap_query), so a
    // scanning caller keeps every entry's version/ids instead of losing the
    // tail. Gated off when the caller already asked for lean rows
    // (headline_only) or explicitly wants bodies (include_body). The
    // version_index site above has no lean form and stays 3-arg.
    const bool wantDownshift = !headlineOnly && !includeBody;
    PaginationEngine::PageResult page;
    if (idMode) {
        // ANTS-5147 — an id lookup OVERRIDES pagination (ANTS-3533 § 2.4,
        // INV-5), as roadmap_query's does: the caller wants every entry citing
        // the id, and `ids` is capped at 100. offset / limit were shape-checked
        // above and are ignored here.
        page.slice = arr;
        page.total = int(arr.size());
    } else {
        page = PaginationEngine::pageBullets(
            arr, offset, passedLimit ? limitArg : -1,
            wantDownshift
                ? PaginationEngine::RowProjector(&rcProjectChangelogHeadlineOnly)
                : PaginationEngine::RowProjector{},
            PaginationEngine::pageCapBytes(req));
    }
    out[QStringLiteral("entries")] = page.slice;
    out[QStringLiteral("count")]   = page.slice.size();
    out[QStringLiteral("total")]   = page.total;
    out[QStringLiteral("offset")]  = page.offset;
    if (page.truncated) {
        out[QStringLiteral("truncated")]   = true;
        out[QStringLiteral("next_offset")] = page.nextOffset;
    }
    // ANTS-3576 — emit only when a downshift fired (truthy-only, like
    // truncated). Rows are then headline-shaped and the tail is complete.
    if (page.downshifted) out[QStringLiteral("downshifted")] = true;
    if (hasVersionFilter)   out[QStringLiteral("version")]  = versionFilter;
    if (!category.isEmpty()) out[QStringLiteral("category")] = category;
    if (idMode) {
        if (hasId) out[QStringLiteral("id")]  = singleId;
        else       out[QStringLiteral("ids")] = QJsonArray::fromStringList(reqIds);
        out[QStringLiteral("matched_ids")] = QJsonArray::fromStringList(matchedIds);
        out[QStringLiteral("missing_ids")] = QJsonArray::fromStringList(missingIds);
        out[QStringLiteral("found")]       = (page.total > 0);
    }
    return QJsonDocument(out);
}

// ANTS-1548 — changelog_log. Renders one Keep-a-Changelog bullet and
// splices it under the right category in `## [Unreleased]`. m_main-
// independent (caller_cwd + filesystem only), same as the flip path.
QJsonDocument RemoteControl::cmdChangelogLog(const QJsonObject &req) {
    QString callerRaw;
    if (const QJsonDocument e = clRequireCaller(
            req, QStringLiteral("changelog_log"), &callerRaw);
        !e.isNull())
        return e;
    QString op =
        req.value(QStringLiteral("op")).toString(QStringLiteral("add"));
    // ANTS-4475 — accept the sibling verb's spelling. roadmap_log calls this
    // act `append` and this verb calls it `add`, and each already accepts a
    // batch variant under the OTHER convention's stem (append_batch /
    // add_batch) — which is exactly what makes the cross-spelling feel
    // natural. A LocalWebServerManager session wrote both calls in one message
    // and was refused on the spelling alone. Aliasing on the ANTS-3698
    // precedent (roadmap_query accepts `filter` for `status`); the refusal
    // below keeps naming the canonical form, so nothing learns the alias as
    // the primary name.
    if (op == QStringLiteral("append"))       op = QStringLiteral("add");
    else if (op == QStringLiteral("append_batch"))
                                              op = QStringLiteral("add_batch");
    // ANTS-2044 — batch path: N entries, one read + one atomic commit.
    if (op == QStringLiteral("add_batch")) {
        return cmdChangelogLogAddBatch(req);
    }
    if (op != QStringLiteral("add") &&
        op != QStringLiteral("add_from_roadmap") &&
        op != QStringLiteral("add_subsection") &&
        op != QStringLiteral("release") &&
        op != QStringLiteral("normalize") &&
        op != QStringLiteral("amend")) {
        return clErr(QStringLiteral("bad_mode"),
            QStringLiteral("changelog_log: unknown op \"%1\" — expected "
                           "\"add\" (default), \"add_from_roadmap\", "
                           "\"add_batch\", \"add_subsection\", "
                           "\"release\", \"normalize\", or \"amend\"")
                .arg(op));
    }

    ClWriteOpening opening;
    if (const QJsonDocument e = clOpenForWrite(req, callerRaw, &opening);
        !e.isNull())
        return e;
    const QString &callerCanonical = opening.callerCanonical;
    const QString &clPath = opening.clPath;
    // ANTS-2136 — dry_run preview: compute the would-be insert without
    // touching CHANGELOG.md (parity with roadmap_log dry_run).
    const bool dryRun = opening.dryRun;

    if (op == QStringLiteral("amend")) return clAmend(req, clPath, dryRun);

    if (op == QStringLiteral("normalize")) return clNormalize(clPath, dryRun);
    if (op == QStringLiteral("release")) return clRelease(req, clPath, dryRun);
    if (op == QStringLiteral("add_subsection"))
        return clAddSubsection(req, clPath, dryRun);

    // add / add_from_roadmap: resolve the entry, then insert it.
    ClEntry entry;
    entry.id   = req.value(QStringLiteral("id")).toString();
    entry.body = req.value(QStringLiteral("body")).toString();
    if (op == QStringLiteral("add")) {
        if (const QJsonDocument e = clResolveAdd(req, entry); !e.isNull())
            return e;
    } else if (op == QStringLiteral("add_from_roadmap")) {
        const QString &id = entry.id;
        const QString reqCategory =
            req.value(QStringLiteral("category")).toString();
        // Reuse the ROADMAP bullet's prose.
        if (id.isEmpty()) {
            return clErr(QStringLiteral("missing_field"),
                QStringLiteral("changelog_log: op:\"add_from_roadmap\" "
                               "requires `id` (the [PROJ-NNNN] to cite)"));
        }
        const ClRoadmap rm = clReadRoadmap(callerCanonical,
            [this, &callerCanonical](RoadmapSource::RoadmapText &text,
                                     RoadmapSource::ReadError *why,
                                     QString *err) {
                return roadmapBullets(callerCanonical, text,
                                      /*includeArchive=*/false, why, err);
            });
        const QString &rmPath = rm.path;
        if (rm.status == ClRoadmapRead::NoRoadmap) {
            return clErr(QStringLiteral("no_roadmap"),
                QStringLiteral("changelog_log: op:\"add_from_roadmap\" "
                               "needs a ROADMAP.md under \"%1\"")
                    .arg(callerCanonical));
        }
        if (rm.status == ClRoadmapRead::ReadFailed) {
            return clErr(QStringLiteral("roadmap_read_failed"),
                QStringLiteral("changelog_log: could not read \"%1\"")
                    .arg(rmPath));
        }
        if (rm.status == ClRoadmapRead::Refused) return rm.refusal;
        const auto &bullets = rm.bullets;
        const RoadmapParse::BulletRecord *match = nullptr;
        for (const auto &cand : bullets) {
            if (cand.id == id) { match = &cand; break; }
        }
        if (!match) {
            return clErr(QStringLiteral("id_not_in_roadmap"),
                QStringLiteral("changelog_log: id \"%1\" not found in "
                               "%2 (case-sensitive)").arg(id, rmPath));
        }
        // ANTS-4360 — an explicit `summary` OVERRIDES the roadmap headline,
        // mirroring `body`'s long-standing behaviour. A 📋 bullet names the
        // DEFECT, because that is what a planned bullet is for; copied
        // verbatim under `### Fixed` it reads as if the bug is still present
        // — present tense, no "fixed" / "no longer". `Kind: fix` bullets are
        // the common case for this op, so that was the majority path, and it
        // failed quietly: the verb reported ok and the category routing was
        // correct, so nothing prompted a re-read. Callers hand-edited the
        // rendered line immediately after the write, which is exactly the
        // round-trip this op exists to remove.
        //
        // Reporter's preference (b): keep inheriting category and id from the
        // roadmap — the parts a caller has no reason to restate — and let the
        // prose be rewritten in changelog voice.
        const RoadmapCitation cite = citeRoadmapBullet(
            *match, id,
            req.value(QStringLiteral("summary")).toString().trimmed(),
            reqCategory, entry.body);
        if (!cite.code.isEmpty()) {
            return clErr(cite.code,
                QStringLiteral("changelog_log: %1").arg(cite.error));
        }
        entry.summary       = cite.summary;
        entry.category      = cite.category;
        entry.body          = cite.body;
        entry.laymanOmitted = cite.laymanOmitted;
    } else {
        // An op admitted by the guard above with no handler of its own.
        return clErr(QStringLiteral("bad_op_combo"),
            QStringLiteral("changelog_log: op \"%1\" has no handler").arg(op));
    }

    return clInsertEntry(op, entry, clPath, dryRun);
}

namespace rcdetail {
// ANTS-2044 — resolve one add_batch entry into (category, rendered
// bullet, id). Mode is auto-detected: a `summary` makes it an `add`
// (needs `category` or `kind`); an `id` with no `summary` makes it an
// `add_from_roadmap` (pulls the cited bullet's headline + Layman from
// `roadmapBullets` through citeRoadmapBullet, as the single op does). The
// single path keys on the explicit top-level `op`; this auto-detect is a
// deliberately different contract, so a `summary` here never overrides a
// cited headline.
namespace {
struct ClBatchEntryResult {
    bool    ok = false;
    QString code, error;       // per-entry refusal iff !ok
    QString id, category, bullet;  // valid iff ok
    // ANTS-5098 — the parts the bullet was rendered from, so a mixed section
    // can route the entry to the dated-topic form as op:"add" does.
    QString summary, body;
    QString laymanOmitted;   // ANTS-5673
    QStringList scrubbed;    // ANTS-6637 — the leaked tool-XML names dropped
};
}  // namespace

static ClBatchEntryResult resolveClBatchEntry(
        const QJsonObject &e,
        const QVector<RoadmapParse::BulletRecord> &roadmapBullets,
        ClRoadmapRead roadmapStatus) {
    ClBatchEntryResult r;
    const QString summary0 = e.value(QStringLiteral("summary")).toString();
    const QString id0      = e.value(QStringLiteral("id")).toString();
    const QString reqCategory =
        e.value(QStringLiteral("category")).toString();
    QString body = e.value(QStringLiteral("body")).toString();
    QString summary, category;

    if (!summary0.isEmpty()) {
        summary = summary0;
        // ANTS-4629 — same guard as op:"add", as a per-entry skip. The live
        // malformed entries this was filed for went in as a batch, so refusing
        // the whole call would be the wrong shape.
        const QString why = ChangelogLog::preRenderedSummaryReason(summary, id0);
        if (!why.isEmpty()) {
            r.code  = QStringLiteral("bad_summary");
            r.error = why;
            return r;
        }
        if (!reqCategory.isEmpty()) {
            category = reqCategory;
        } else {
            const QString kind = e.value(QStringLiteral("kind")).toString();
            if (kind.isEmpty()) {
                r.code  = QStringLiteral("missing_field");
                r.error = QStringLiteral(
                    "add entry needs `category` or `kind` (to derive it)");
                return r;
            }
            category = ChangelogLog::kindToCategory(kind);
        }
    } else if (!id0.isEmpty()) {
        if (roadmapStatus == ClRoadmapRead::ReadFailed) {
            r.code  = QStringLiteral("roadmap_read_failed");
            r.error = QStringLiteral(
                "entry cites id \"%1\" (add_from_roadmap) but ROADMAP.md "
                "could not be read").arg(id0);
            return r;
        }
        if (roadmapStatus != ClRoadmapRead::Ok) {
            r.code  = QStringLiteral("no_roadmap");
            r.error = QStringLiteral(
                "entry cites id \"%1\" (add_from_roadmap) but no ROADMAP.md "
                "is present").arg(id0);
            return r;
        }
        const RoadmapParse::BulletRecord *match = nullptr;
        for (const auto &cand : roadmapBullets) {
            if (cand.id == id0) { match = &cand; break; }
        }
        if (!match) {
            r.code  = QStringLiteral("id_not_in_roadmap");
            r.error = QStringLiteral(
                "id \"%1\" not found in ROADMAP (case-sensitive)").arg(id0);
            return r;
        }
        // No override: an entry carrying `summary` is an `add` (above).
        const RoadmapCitation cite =
            citeRoadmapBullet(*match, id0, QString(), reqCategory, body);
        summary         = cite.summary;
        category        = cite.category;
        body            = cite.body;
        r.laymanOmitted = cite.laymanOmitted;
    } else {
        r.code  = QStringLiteral("missing_field");
        r.error = QStringLiteral(
            "entry needs `summary` (add) or `id` (add_from_roadmap)");
        return r;
    }

    // Pre-validate category so a bad explicit `category` reads as a clear
    // per-entry skip rather than surfacing later as an insert refusal.
    if (!ChangelogLog::isValidCategory(category)) {
        r.code  = QStringLiteral("bad_category");
        r.error = QStringLiteral(
            "\"%1\" is not a Keep-a-Changelog category").arg(category);
        return r;
    }

    // Parity with the single op (drop leaked tool XML).
    rcScrubLeakedToolXml(summary, r.scrubbed);
    rcScrubLeakedToolXml(body, r.scrubbed);

    r.ok       = true;
    r.id       = id0;
    r.category = std::move(category);
    r.summary  = summary;
    r.body     = body;
    r.bullet   = ChangelogLog::formatBullet(summary, body, id0);
    return r;
}
}  // namespace rcdetail

// ANTS-5377 — the reverse write loop makes a category's LAST entry the one that
// physically adds its heading, but the caller reads the file top-down: report
// the entry that sits directly under the new heading. `applied` is in input
// order. A routed entry writes a dated topic, not a bullet, so it never takes
// the flag.
static void reportCreatedCategoryOnFirstEntry(QJsonArray &applied) {
    QSet<QString> created;
    for (const auto &v : applied) {
        const QJsonObject a = v.toObject();
        if (a.value(QStringLiteral("created_category")).toBool())
            created.insert(a.value(QStringLiteral("category")).toString());
    }
    for (int k = 0; k < applied.size(); ++k) {
        QJsonObject a = applied.at(k).toObject();
        if (a.contains(QStringLiteral("routed_to_subsection")))
            continue;
        a[QStringLiteral("created_category")] =
            created.remove(a.value(QStringLiteral("category")).toString());
        applied.replace(k, a);
    }
}

// ANTS-2044 — changelog_log op:"add_batch". N entries, one read + one
// atomic QSaveFile commit (parity with roadmap_log op:append_batch,
// ANTS-1879). Each entry is resolved by resolveClBatchEntry above;
// per-entry failures land in skipped[] while valid entries still apply.
// Each entry routes or inserts exactly as op:"add" would (ANTS-5098), and
// the file reads in input order (ANTS-4854). m_main-independent.
QJsonDocument RemoteControl::cmdChangelogLogAddBatch(const QJsonObject &req) {
    QString callerRaw;
    if (const QJsonDocument e = clRequireCaller(
            req, QStringLiteral("changelog_log"), &callerRaw);
        !e.isNull())
        return e;
    if (!req.value(QStringLiteral("entries")).isArray() ||
        req.value(QStringLiteral("entries")).toArray().isEmpty()) {
        return clErr(QStringLiteral("bad_args"),
            QStringLiteral("changelog_log: op:\"add_batch\" needs a "
                           "non-empty `entries` array"));
    }
    const QJsonArray entries =
        req.value(QStringLiteral("entries")).toArray();
    // ANTS-5098 — one call, one atomic commit, and every entry scanned; the
    // array had no cap.
    constexpr qsizetype kMaxBatchEntries = 200;
    if (entries.size() > kMaxBatchEntries) {
        return clErr(QStringLiteral("bad_args"),
            QStringLiteral("changelog_log: op:\"add_batch\" takes at most %1 "
                           "entries per call; got %2").arg(kMaxBatchEntries)
                                                   .arg(entries.size()));
    }
    ClWriteOpening opening;
    if (const QJsonDocument e = clOpenForWrite(req, callerRaw, &opening);
        !e.isNull())
        return e;
    const QString &callerCanonical = opening.callerCanonical;
    const QString &clPath = opening.clPath;
    // ANTS-2136 — dry_run preview, parity with the single op.
    const bool dryRun = opening.dryRun;

    // Parse ROADMAP once, only if any entry is id-only (add_from_roadmap).
    QVector<RoadmapParse::BulletRecord> roadmapBullets;
    ClRoadmapRead roadmapStatus = ClRoadmapRead::NoRoadmap;
    bool roadmapNeeded = false;
    for (const QJsonValue &v : entries) {
        const QJsonObject e = v.toObject();
        if (e.value(QStringLiteral("summary")).toString().isEmpty() &&
            !e.value(QStringLiteral("id")).toString().isEmpty()) {
            roadmapNeeded = true;
            break;
        }
    }
    if (roadmapNeeded) {
        // A missing or unreadable roadmap just leaves the entries uncited.
        ClRoadmap rm = clReadRoadmap(callerCanonical,
            [this, &callerCanonical](RoadmapSource::RoadmapText &text,
                                     RoadmapSource::ReadError *why,
                                     QString *err) {
                return this->roadmapBullets(
                    callerCanonical, text, /*includeArchive=*/false, why,
                    err);
            });
        if (rm.status == ClRoadmapRead::Refused) return rm.refusal;
        roadmapStatus = rm.status;
        if (rm.status == ClRoadmapRead::Ok)
            roadmapBullets = std::move(rm.bullets);
    }

    QString markdown;
    if (const QJsonDocument e = clReadFile(clPath, &markdown); !e.isNull())
        return e;

    QJsonArray applied;   // [{index, id?, category, line}]
    QJsonArray skipped;   // [{index, code, error}]
    // ANTS-2125 — capture the malformed-section advisory from the first
    // applied insert; it sees the original (pre-batch) section, so its
    // verdict reflects the body the caller is about to compound.
    bool malformedSection = false;
    bool anyCreatedCategory = false;   // ANTS-3804 — envelope-level rollup
    int  malformedLine = -1;
    // ANTS-4854 — apply in REVERSE input order. Every insert prepends to the
    // top of its category, so applying [E0, E1] forwards left E1 above E0:
    // the batch came out backwards from the array the caller wrote. That did
    // satisfy the old contract of byte-identity with N sequential op:add
    // calls, and no caller checks that property while every caller reads the
    // file. Inserting from the end leaves the file reading in input order.
    //
    // `applied[]` is still emitted in INPUT order below, because a caller
    // diffing against its own array indexes by position; only the write order
    // is reversed. Sequential-equivalence is deliberately withdrawn as an
    // ORDERING claim (the feature spec's INV-4 says so): a batch is one act
    // with an order the caller wrote down, where N calls are N acts.
    QVector<QJsonObject> appliedByIndex(entries.size());
    QVector<bool>        appliedHas(entries.size(), false);
    for (int i = entries.size() - 1; i >= 0; --i) {
        const QJsonObject e = entries.at(i).toObject();
        const ClBatchEntryResult er =
            resolveClBatchEntry(e, roadmapBullets, roadmapStatus);
        if (!er.ok) {
            QJsonObject s;
            s["index"] = i;
            s["code"]  = er.code;
            s["error"] = er.error;
            skipped.append(s);
            continue;
        }
        // ANTS-5098 — the same route-or-insert as op:"add", re-classified per
        // entry against the accumulated body. A routed entry inserts at the
        // top of [Unreleased], so the reverse loop still reads in input order.
        const ClRoutedInsert routedInsert = routeOrInsertUnreleased(
            markdown, er.category, er.summary, er.body, er.id, er.bullet);
        const ChangelogLog::InsertResult &res = routedInsert.res;
        if (!res.ok) {
            QJsonObject s;
            s["index"] = i;
            s["code"]  = res.code;
            s["error"] = res.error;
            skipped.append(s);
            continue;
        }
        if (!malformedSection && res.malformed_section) {
            malformedSection = true;
            malformedLine = res.malformed_line;
        }
        markdown = res.markdown;  // accumulate; written last-entry-first
        QJsonObject a;
        a["index"]    = i;
        if (!er.id.isEmpty()) a["id"] = er.id;
        a["category"] = er.category;
        a["line"]     = res.line;
        // ANTS-3804 — report whether THIS entry created its `### <category>`
        // heading. The single-op path has always emitted created_category and
        // this one emitted nothing at all, so a caller reading the batch
        // envelope saw an absent field — which most JSON clients render as
        // false. Vestige read that as "the tool created no heading", deleted a
        // heading the tool had in fact created, and lost content that only
        // version control brought back.
        //
        // Per entry rather than only in aggregate: in a batch the FIRST entry
        // for a category creates the heading and later ones insert into it, so
        // a single envelope-level flag cannot say which entry did what.
        a["created_category"] = res.created_category;
        if (res.created_category) anyCreatedCategory = true;
        if (routedInsert.routed) a["routed_to_subsection"] = true;  // ANTS-5098
        if (!er.laymanOmitted.isEmpty())
            a["layman_body_omitted"] = er.laymanOmitted;   // ANTS-5673
        clSetScrubbed(a, er.scrubbed);                     // ANTS-6637
        // ANTS-4395 — stash the bullet so the line can be RE-RESOLVED against
        // the final markdown below. `res.line` is correct at insert time and
        // goes stale the moment a later entry lands in the same category:
        // insertion is at the category head, so entry 1 takes entry 0's line
        // and pushes it down. A two-entry batch therefore reported the same
        // line for both, and only the first could ever be right.
        // ANTS-5098 — a routed entry wrote a dated heading, not the bullet.
        a["_bullet_head"] = routedInsert.echoLine.split(QChar('\n')).value(0);
        // ANTS-4854 — hold by index; the loop runs backwards and `applied`
        // must come out in input order. Doing it here rather than sorting
        // afterwards also keeps the ANTS-4395 line-claiming below walking the
        // file top-down, which is the order the entries now sit in.
        appliedByIndex[i] = a;
        appliedHas[i]     = true;
    }
    for (int i = 0; i < appliedByIndex.size(); ++i)
        if (appliedHas.at(i)) applied.append(appliedByIndex.at(i));
    reportCreatedCategoryOnFirstEntry(applied);
    // ANTS-4854 — and `skipped[]` for the same reason: it is keyed by `index`
    // precisely so a caller can line it up against its own array, and the
    // reversed write order would otherwise hand back 2, 1, 0.
    {
        QJsonArray ordered;
        for (int i = 0; i < entries.size(); ++i)
            for (const QJsonValue &sv : skipped)
                if (sv.toObject().value(QStringLiteral("index")).toInt() == i)
                    ordered.append(sv);
        skipped = ordered;
    }

    // ANTS-4395 — resolve each applied entry's line against the FINAL
    // markdown. A caller using the returned `line` to cite or re-read the
    // entry it just wrote read the wrong one for every entry after the first;
    // the single-entry op:"add" path was always correct, which is why this
    // went unnoticed.
    {
        const QStringList finalLines = markdown.split(QChar('\n'));
        QSet<int> claimed;
        for (int k = 0; k < applied.size(); ++k) {
            QJsonObject a = applied.at(k).toObject();
            const QString head =
                a.take(QStringLiteral("_bullet_head")).toString();
            if (head.isEmpty()) { applied.replace(k, a); continue; }
            // First unclaimed exact match. Two entries CAN render identical
            // heads (the same summary filed twice), so claiming keeps them
            // from collapsing onto one line.
            for (int ln = 0; ln < finalLines.size(); ++ln) {
                if (claimed.contains(ln)) continue;
                if (finalLines.at(ln) != head) continue;
                a[QStringLiteral("line")] = ln + 1;   // 1-based
                claimed.insert(ln);
                break;
            }
            applied.replace(k, a);
        }
    }

    QJsonObject out = clReplyHeader(QStringLiteral("add_batch"), clPath);
    out["applied"]          = applied;
    out["applied_count"]    = applied.size();
    out["skipped"]          = skipped;
    out["skipped_count"]    = skipped.size();
    out["created_category"] = anyCreatedCategory;   // ANTS-3804
    out["section"] = QStringLiteral("Unreleased");   // ANTS-4847
    if (malformedSection) {
        out["advisory"] = changelogMalformedAdvisory(
            malformedLine, /*plural=*/true, /*applied=*/!dryRun);
    }
    // ANTS-2136 — dry_run: skip the commit, report what WOULD apply.
    // `bytes` reflects the accumulated markdown size (0 when nothing
    // applied, parity with the write path's bytes_written).
    if (dryRun) {
        out["dry_run"] = true;
        out["bytes"]   = applied.isEmpty()
            ? static_cast<qint64>(0)
            : static_cast<qint64>(markdown.toUtf8().size());
        return QJsonDocument(out);
    }
    // Only touch the file when at least one entry applied — an all-skip
    // batch leaves CHANGELOG.md untouched.
    const qint64 clBefore = QFileInfo(clPath).size();   // ANTS-3723
    qint64 clAfter = clBefore;
    if (!applied.isEmpty()) {
        const QByteArray utf8 = markdown.toUtf8();
        if (const QJsonDocument e = clAtomicWrite(clPath, utf8); !e.isNull())
            return e;
        clAfter = utf8.size();
    }
    rcSetWriteBytes(out, clBefore, clAfter);
    return QJsonDocument(out);
}

