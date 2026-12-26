// ANTS-3833 TU 10/31 — feedback_*, spec_log and audit_* verbs, and the
// feedback-file path helpers they share (resolveFeedbackPath, fbNotFound,
// feedbackCallerLeaf).
#include "remotecontrol.h"
#include "mcprefusal.h"
#include "remotecontrol_internal.h"
#include "build_info.h"    // ANTS-4741 — the stale-binary comparison
#include "guithread.h"
#include "feedbackfile.h"        // ANTS-1961 / ANTS-1962
#include "feedbackstore.h"       // ANTS-4513
#include "markdownscan.h"
#include "readlog.h"
#include "readregion.h"          // ANTS-4983 — the shared candidate ranker
#include "speclog.h"             // ANTS-1963
#include "utf8cut.h"   // ANTS-6269
#include "claudeintegration.h"
#include "rootprovider.h"
#include "config.h"    // ANTS-4471 — claude.mcp_feedback_root
#include "pathvalidation.h"
#include "projectsettings.h"    // ANTS-2160 — .ants/project.json overrides
#include "falseposledger.h"
#include "resolvedroot.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include "auditfpledger.h"
#include "auditcachedir.h"
#include "auditcache.h"
#include "auditengine.h"   // ANTS-6363 — the allowlist writer

using namespace rcdetail;  // ANTS-3833

// ----- ANTS-1961 / ANTS-1962 — feedback-file MCP tools --------------
//
// Shared helpers: refusal envelope + target resolution (suffix guard +
// PathValidation with allowOutsideRoot=true). Both verbs are
// m_main-independent — an absolute `path` is used as-is; a relative
// `path` resolves under the caller_cwd canonical (mirrors the
// changelog_log resolution posture, NOT the focused-tab fallback).

namespace rcdetail {

// ANTS-3376 — the caller's project leaf (the caller_cwd basename). Used to
// (a) derive the conventional default path when `path` is omitted and
// (b) rank the caller's own sibling first in a not_found candidate list.
// Empty when caller_cwd is absent / unresolvable.
QString feedbackCallerLeaf(const QJsonObject &req) {
    const QString callerRaw =
        req.value(QStringLiteral("caller_cwd")).toString();
    return QFileInfo(QFileInfo(callerRaw).canonicalFilePath()).fileName();
}

namespace {

// ANTS-3366: a project whose leaf name collides with the convention suffix
// (e.g. "DOOM_Ants" → "DOOM_Ants_Ants_MCP_Feedback.md") derives a path that
// doesn't exist. Rather than leave the not_found envelope a dead end —
// forcing the caller to shell out to `ls | grep feedback` — list the sibling
// *_Ants_MCP_Feedback.md files in the same dir so the correct basename is one
// retry away. Cheap dir read; returns absolute paths in name order.
// ANTS-4471 — and scan the CONFIGURED shared root as well as the derived path's
// own directory, because the derived directory is not always where the corpus
// is. Reported against ~/.claude: the derived path is
// /home/ants/.claude_Ants_MCP_Feedback.md, so the scanned directory is /home/ants,
// which holds no feedback file at all — `cands` came back empty and the
// not_found envelope returned before it could attach either field. The verb was
// never missing the feature; the feature had nothing to find, and the session
// fell back to a shell `ls`.
//
// Two mismatches at once there, which is why the parent-of-caller rule cannot
// reach it: the corpus is on a different filesystem branch entirely, and the
// leaf ".claude" is not the file's "claude_config". No path relationship
// connects the two, so the root has to be told, not derived.
//
// Both directories are scanned, not one or the other: the derived directory is
// right for every project that sits beside the corpus, and dropping it to
// honour the key would break the common case to fix the rare one. Deduped by
// absolute path so a configured root that IS the parent yields one entry, not
// two. Order is deliberate — derived directory first, so ANTS-3376's
// own-file-floats-first ranking still applies to the caller's own neighbours.
QJsonArray feedbackSiblingCandidates(const QString &candidatePath) {
    QJsonArray out;
    QSet<QString> seen;
    const auto scan = [&](const QDir &dir) {
        if (!dir.exists()) return;
        const QStringList names = dir.entryList(
            {QLatin1String("*") + QLatin1String(kFeedbackSuffix)},
            QDir::Files, QDir::Name);
        for (const QString &n : names) {
            const QString abs = dir.absoluteFilePath(n);
            if (seen.contains(abs)) continue;
            seen.insert(abs);
            out.append(abs);
        }
    };
    scan(QFileInfo(candidatePath).absoluteDir());
    // Config is constructed here rather than held: this runs only on a MISS,
    // which is already an error return, so one parse of config.json is cheaper
    // than threading a Config through verbs that are deliberately
    // m_main-independent.
    const QString sharedRoot = Config().claudeMcpFeedbackRoot();
    if (!sharedRoot.isEmpty())
        scan(QDir(sharedRoot));
    return out;
}

// ANTS-3439 — normalize a feedback-file stem (or a checkout-dir leaf) to a
// case- and separator-insensitive token, so a checkout named `Fin_Break`
// matches the `finbreak_Ants_MCP_Feedback.md` its package ships under. Lower-
// cases and drops every non-alphanumeric char (`_`, `-`, spaces, `.`).
QString normalizeFeedbackStem(const QString &s) {
    QString out;
    out.reserve(s.size());
    for (const QChar &c : s)
        if (c.isLetterOrNumber()) out.append(c.toLower());
    return out;
}

// Strip the trailing kFeedbackSuffix from a feedback filename → its stem.
// (`sizeof - 1` = suffix length without the NUL.)
QString feedbackStemOf(const QString &fileName) {
    QString stem = fileName;
    if (stem.endsWith(QLatin1String(kFeedbackSuffix)))
        stem.chop(static_cast<int>(sizeof(kFeedbackSuffix)) - 1);
    return stem;
}

// ANTS-3426 — the conventional feedback basename(s) for a project leaf, most
// preferred first. Normally just "<leaf>_Ants_MCP_Feedback.md". When the leaf
// already ends in "_Ants" (a fork checkout like "DOOM_Ants") that naive form
// DOUBLES the token → "DOOM_Ants_Ants_MCP_Feedback.md", which never exists;
// the real file drops the redundant "_Ants" → "DOOM_Ants_MCP_Feedback.md"
// (the fork's project name is the leaf minus "_Ants"). Return the de-doubled
// name first so it wins on both the read (adopt the existing file) and the
// fresh-create (correct name, no forked history) paths. Deterministic — an
// exact second candidate, not a fuzzy match, so ANTS-3366's "no silent
// fuzzy-accept" non-goal is preserved. (ANTS-3439's normalized scan can't
// catch this: the leaf normalizes to "doomants" but the file stem to "doom".)
QStringList feedbackConventionalNames(const QString &leaf) {
    QStringList names;
    if (leaf.endsWith(QLatin1String("_Ants"), Qt::CaseInsensitive)) {
        QString stem = leaf;
        stem.chop(5);  // strip the trailing "_Ants"
        names << stem + QLatin1String(kFeedbackSuffix);
    }
    names << leaf + QLatin1String(kFeedbackSuffix);
    return names;
}

}  // namespace

// ANTS-3366: augment a feedback not_found envelope with the sibling
// candidate list (+ a one-line hint) when any exist.
// ANTS-3376: when `callerLeaf` is known, float the caller's OWN file
// (`<leaf>_Ants_MCP_Feedback.md`) to the front of `candidates` so the
// obvious retry is first; if no candidate matches the leaf, the siblings
// all belong to OTHER projects — say so (`all_other_projects`) rather than
// implying one fits.
QJsonObject fbNotFound(const QString &message, const QString &resolved,
                       const QString &callerLeaf) {
    QJsonObject e = mcp::refusal(QStringLiteral("not_found"), message);
    QJsonArray cands = feedbackSiblingCandidates(resolved);
    if (cands.isEmpty()) {
        // ANTS-4471 — the reported dead end. `found:false` with no candidates
        // and no hint is equally consistent with "this project has no feedback
        // file yet", "you are one character out in the basename", and "the
        // corpus is not where I looked" — and on the reported repro (~/.claude)
        // it was the third, with the corpus on a different filesystem branch.
        // Say which directories were searched and how to add the one that was
        // not, so the answer is actionable instead of terminal. The session
        // that hit this fell back to a shell `ls`.
        const QString scanned =
            QFileInfo(resolved).absoluteDir().absolutePath();
        const QString sharedRoot = Config().claudeMcpFeedbackRoot();
        e[QStringLiteral("searched")] = sharedRoot.isEmpty()
            ? QJsonArray{ scanned }
            : QJsonArray{ scanned, sharedRoot };
        e[QStringLiteral("hint")] = sharedRoot.isEmpty()
            ? QStringLiteral(
                  "no *%1 file in \"%2\", the only directory searched. If this "
                  "project's feedback file lives elsewhere — the corpus is "
                  "commonly a shared directory that is NOT the parent of "
                  "caller_cwd — set `claude.mcp_feedback_root` in "
                  "~/.config/ants-terminal/config.json to that directory and "
                  "it will be searched too.")
                  .arg(QLatin1String(kFeedbackSuffix), scanned)
            : QStringLiteral(
                  "no *%1 file in \"%2\" or in the configured "
                  "`claude.mcp_feedback_root` (\"%3\"). Check that key points "
                  "at the shared corpus directory.")
                  .arg(QLatin1String(kFeedbackSuffix), scanned, sharedRoot);
        return e;
    }

    bool ownMatch = false;
    bool normMatch = false;   // ANTS-3439 — leaf<->package normalized match
    QString ownName;          // ANTS-3426 — the matched own basename, for the hint
    if (!callerLeaf.isEmpty()) {
        // ANTS-3376 — the caller's own file is "<leaf>_Ants_MCP_Feedback.md".
        // ANTS-3426 — an "_Ants"-suffixed leaf's real file drops the doubled
        // token, so accept the de-doubled convention as the caller's own too
        // (feedbackConventionalNames returns both forms, preferred first).
        const QStringList wantedNames = feedbackConventionalNames(callerLeaf);
        for (int i = 0; i < cands.size(); ++i) {
            const QString base = QFileInfo(cands.at(i).toString()).fileName();
            if (wantedNames.contains(base)) {
                if (i != 0)
                    cands.prepend(cands.takeAt(i));
                ownMatch = true;
                ownName  = base;
                break;
            }
        }
        if (!ownMatch) {
            // ANTS-3439 — the checkout-dir leaf need not equal the file's
            // package-name stem (`Fin_Break` vs `finbreak`). Fall back to a
            // normalized comparison so a normalized-equal sibling is treated
            // as this project's own file, not an "other project".
            const QString normLeaf = normalizeFeedbackStem(callerLeaf);
            for (int i = 0; i < cands.size(); ++i) {
                const QString base =
                    QFileInfo(cands.at(i).toString()).fileName();
                if (normalizeFeedbackStem(feedbackStemOf(base)) == normLeaf) {
                    if (i != 0)
                        cands.prepend(cands.takeAt(i));
                    normMatch = true;
                    break;
                }
            }
        }
    }

    e["candidates"] = cands;
    if (ownMatch) {
        e["hint"] = QStringLiteral(
            "no file at that path; this project's own %1 is listed "
            "first under candidates").arg(ownName);
    } else if (normMatch) {
        e["hint"] = QStringLiteral(
            "no file at that path; this project's own feedback file is "
            "listed first under candidates — its basename normalizes to the "
            "caller leaf \"%1\" (the checkout-dir name and the file's "
            "package-name stem differ; ANTS-3439)").arg(callerLeaf);
    } else if (!callerLeaf.isEmpty()) {
        e["all_other_projects"] = true;
        e["hint"] = QStringLiteral(
            "no file at that path; the %1 sibling *_Ants_MCP_Feedback.md "
            "file(s) all belong to OTHER projects (none matches this "
            "project's leaf \"%2\")").arg(cands.size()).arg(callerLeaf);
    } else {
        e["hint"] = QStringLiteral(
            "no file at that path; %1 sibling *_Ants_MCP_Feedback.md "
            "file(s) exist in the same directory — see candidates")
            .arg(cands.size());
    }
    return e;
}

namespace {

// ANTS-5500 — the repository name from `<root>/.git/config`'s origin URL
// (`https://github.com/milnet01/claude-config.git` -> `claude-config`).
// Read from the file rather than by running git: this is on every
// feedback call's resolve path. Empty when there is no such remote.
QString feedbackOriginRepoName(const QString &root) {
    QFile f(root + QStringLiteral("/.git/config"));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    bool inOrigin = false;
    while (!f.atEnd()) {
        const QString line = QString::fromUtf8(f.readLine()).trimmed();
        if (line.startsWith(QLatin1Char('['))) {
            inOrigin = line == QStringLiteral("[remote \"origin\"]");
            continue;
        }
        if (!inOrigin || !line.startsWith(QStringLiteral("url"))) continue;
        const int eq = line.indexOf(QLatin1Char('='));
        if (eq < 0) continue;
        QString url = line.mid(eq + 1).trimmed();
        if (url.endsWith(QStringLiteral(".git"))) url.chop(4);
        const int cut = int(qMax(url.lastIndexOf(QLatin1Char('/')),
                                 url.lastIndexOf(QLatin1Char(':'))));
        return url.mid(cut + 1);
    }
    return QString();
}

// ANTS-6259 — the feedback file for `leaf` in `dir`, for both the parent
// folder and the configured root. ANTS-3376's default is
// "<leaf>_Ants_MCP_Feedback.md"; ANTS-3426 — a leaf already ending in "_Ants"
// doubles the token, so the de-doubled name is tried first
// (feedbackConventionalNames). The first that exists wins. Otherwise
// ANTS-3439: a checkout folder may not equal the file's package-name stem
// (`Fin_Break` vs `finbreak`), so a sibling whose stem normalises to the
// leaf's is the file. Otherwise the most-preferred name, so a fresh create
// uses the de-doubled basename rather than forking history into a doubled one.
QString pickFeedbackNameIn(const QString &dir, const QString &leaf,
                           bool &existsOut) {
    existsOut = false;
    QString preferred;
    for (const QString &name : feedbackConventionalNames(leaf)) {
        const QString cand = QDir::cleanPath(dir + QLatin1Char('/') + name);
        if (preferred.isEmpty()) preferred = cand;
        if (QFileInfo::exists(cand)) { existsOut = true; return cand; }
    }
    const QString normLeaf = normalizeFeedbackStem(leaf);
    const QDir sdir(dir);
    const QStringList sibs = sdir.entryList(
        {QLatin1String("*") + QLatin1String(kFeedbackSuffix)}, QDir::Files, QDir::Name);
    for (const QString &n : sibs) {
        if (normalizeFeedbackStem(feedbackStemOf(n)) == normLeaf) {
            existsOut = true;
            return sdir.absoluteFilePath(n);
        }
    }
    return preferred;
}

// Whether `dir` holds any *_Ants_MCP_Feedback.md file.
bool holdsFeedbackCorpus(const QString &dir) {
    if (dir.isEmpty()) return false;
    return !QDir(dir).entryList(
        {QLatin1String("*") + QLatin1String(kFeedbackSuffix)},
        QDir::Files).isEmpty();
}

// ANTS-4900 — once a machine carries two dozen feedback files they get a
// folder of their own, so the corpus may sit one level DOWN. Bounded, because
// `dir` may hold every project on the machine.
QString childFeedbackCorpus(const QString &dir) {
    constexpr int kMaxSubdirsProbed = 256;
    const QDir here(dir);
    const QStringList kids =
        here.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (int i = 0; i < kids.size() && i < kMaxSubdirsProbed; ++i) {
        const QString kid = here.absoluteFilePath(kids.at(i));
        if (holdsFeedbackCorpus(kid)) return kid;
    }
    return QString();
}

// The last ancestor the walk below looks at; empty means up to "/". Set only
// by tests, whose temp root has ancestors they do not control.
QString g_feedbackWalkCeiling;

// ANTS-4647 — the nearest ancestor of `dir` holding a corpus, or empty.
QString ancestorFeedbackCorpus(const QString &dir) {
    QDir up(dir);
    while (up.cdUp()) {
        if (holdsFeedbackCorpus(up.absolutePath())) return up.absolutePath();
        if (up.absolutePath() == g_feedbackWalkCeiling) break;
    }
    return QString();
}

// ANTS-4613 — a caller_cwd leaf beginning with a dot (~/.claude) has no
// derivable name: `.claude_Ants_MCP_Feedback.md` could never match the
// `*_Ants_MCP_Feedback.md` glob (ANTS-3714), so nothing would read it.
// ANTS-5500 — the origin remote may name the repository: exactly one sibling
// whose stem normalises to it is the answer. Otherwise refuse, naming the
// siblings as the retry.
bool resolveDotLeafFeedback(const QString &toolName, const QString &rootCanonical,
                            const QString &leaf, FeedbackPath &out) {
    const QString callerParent = QFileInfo(rootCanonical).absolutePath();
    const QJsonArray cands = feedbackSiblingCandidates(
        QDir::cleanPath(callerParent + QLatin1Char('/') + leaf));
    const QString repo = feedbackOriginRepoName(rootCanonical);
    if (!repo.isEmpty()) {
        const QString want = normalizeFeedbackStem(repo);
        QStringList hits;
        for (const auto &c : cands) {
            const QString p = c.toString();
            if (normalizeFeedbackStem(feedbackStemOf(
                    QFileInfo(p).fileName())) == want)
                hits << p;
        }
        if (hits.size() == 1) {
            out.resolved = hits.first();
            out.exists = true;
            out.derived = true;
            out.derivedReason = QStringLiteral(
                "caller_cwd's leaf \"%1\" begins with a dot; the "
                "git origin remote names the repository \"%2\", "
                "and exactly one feedback file matches it")
                    .arg(leaf, repo);
            return true;
        }
    }
    out.err = mcp::refusal(QStringLiteral("bad_args"),
                toolName + QStringLiteral(": \"path\" is required — "
                "caller_cwd's leaf \"%1\" begins with a dot, and a "
                "feedback name derived from it could never match the "
                "*_Ants_MCP_Feedback.md convention. Name the file "
                "explicitly.").arg(leaf));
    if (!cands.isEmpty()) {
        out.err[QStringLiteral("candidates")] = cands;
        out.err[QStringLiteral("hint")] = QStringLiteral(
            "pass one of `candidates` as `path`");
    }
    return false;
}

// ANTS-4647 — caller_cwd's parent holds no corpus but `corpus` does, so a
// derived name would land where no maintainer sweep reads it and start a
// second, empty record. Refuse, naming the corpus's candidates.
bool refuseOutsideFeedbackCorpus(const QString &toolName,
                                 const QString &callerParent,
                                 const QString &leaf, const QString &corpus,
                                 FeedbackPath &out) {
    out.err = mcp::refusal(QStringLiteral("bad_args"),
        toolName + QStringLiteral(": \"path\" is required — "
        "caller_cwd's parent \"%1\" holds no "
        "*%2 file, so the derived name would land where no "
        "maintainer sweep reads it and would start a second, "
        "empty record for \"%3\". The corpus is \"%4\"; name "
        "the file explicitly, or set "
        "`claude.mcp_feedback_root` to that directory and it "
        "will be derived there.")
        .arg(callerParent, QLatin1String(kFeedbackSuffix), leaf, corpus));
    const QJsonArray cands = feedbackSiblingCandidates(
        QDir::cleanPath(corpus + QLatin1Char('/') + leaf));
    if (!cands.isEmpty()) {
        out.err[QStringLiteral("candidates")] = cands;
        out.err[QStringLiteral("hint")] = QStringLiteral(
            "pass one of `candidates` as `path`, or the new "
            "name you want under \"%1\"").arg(corpus);
    }
    return false;
}

// ANTS-3376 — no explicit path: derive `<leaf>_Ants_MCP_Feedback.md` in
// caller_cwd's parent, the shared root (mcp-feedback-files.md ` "File
// location & name"). The attempts, in order: refuse with no resolvable
// caller_cwd; a dot leaf; the file or a normalised sibling in the parent; a
// parent holding a corpus; the configured root; refuse when a child or an
// ancestor holds the corpus instead; otherwise this is the first file.
bool deriveFeedbackPath(const QJsonObject &req, const QString &toolName,
                        FeedbackPath &out) {
    const QString rootCanonical = QFileInfo(
        req.value(QStringLiteral("caller_cwd")).toString()).canonicalFilePath();
    const QString leaf = QFileInfo(rootCanonical).fileName();
    if (rootCanonical.isEmpty() || leaf.isEmpty()) {
        out.err = mcp::refusal(QStringLiteral("bad_args"),
                    toolName + QStringLiteral(": \"path\" is required "
                    "(no resolvable caller_cwd to derive a default)"));
        return false;
    }
    if (leaf.startsWith(QChar('.')))
        return resolveDotLeafFeedback(toolName, rootCanonical, leaf, out);

    const QString callerParent = QFileInfo(rootCanonical).absolutePath();
    out.resolved = pickFeedbackNameIn(callerParent, leaf, out.exists);
    // Only a parent holding no corpus goes on: refusing whenever the file is
    // missing would make the first file of a new corpus impossible.
    if (out.exists || holdsFeedbackCorpus(callerParent)) {
        out.derived = true;
        return true;
    }
    // ANTS-4471 — a declared root redirects rather than refuses: the user
    // has already answered the question (feedback_query_shared_root INV-2).
    const QString declared = Config().claudeMcpFeedbackRoot();
    if (holdsFeedbackCorpus(declared)) {
        out.resolved = pickFeedbackNameIn(declared, leaf, out.exists);
        out.derived = true;
        out.derivedReason = QStringLiteral(
            "caller_cwd's parent \"%1\" holds no feedback file; "
            "derived under claude.mcp_feedback_root \"%2\"")
                .arg(callerParent, declared);
        return true;
    }
    // A child of the parent is nearer than an ancestor, so it goes first.
    QString corpus = childFeedbackCorpus(callerParent);
    if (corpus.isEmpty()) corpus = ancestorFeedbackCorpus(callerParent);
    if (!corpus.isEmpty())
        return refuseOutsideFeedbackCorpus(toolName, callerParent, leaf,
                                           corpus, out);
    out.derived = true;
    return true;
}

}  // namespace

// Resolve + validate the feedback-file `path` arg into `out` (a fresh
// FeedbackPath). On reject, fills `out.err` and returns false.
bool resolveFeedbackPath(const QJsonObject &req, const QString &toolName,
                         FeedbackPath &out) {
    const QString rawPath = req.value(QStringLiteral("path")).toString();
    if (rawPath.isEmpty()) return deriveFeedbackPath(req, toolName, out);
    // Root for the relative case: the caller_cwd canonical dir. Absolute
    // paths bypass it (allowOutsideRoot=true lets the shared-root files,
    // which live outside any project, be accepted). An empty rootCanonical
    // is fine for an absolute path; PathValidation only anchors when
    // allowOutsideRoot=false, which we never pass here.
    const QString callerRaw =
        req.value(QStringLiteral("caller_cwd")).toString();
    const QString rootCanonical =
        QFileInfo(callerRaw).canonicalFilePath();

    const auto check = PathValidation::validatePath(
        rawPath, rootCanonical, toolName, QStringLiteral("path"),
        /*allowOutsideRoot=*/true);
    if (check.bad) { out.err = check.err; return false; }

    // Determine the path to act on. validatePath leaves `resolved` empty
    // for a non-existent path; reconstruct the would-be absolute path so
    // the writer (feedback_log) can create it. For an absolute rawPath we
    // use it directly; for a relative one we join the caller_cwd root.
    QString candidate = check.resolved;
    out.exists = !candidate.isEmpty();
    if (candidate.isEmpty()) {
        const QFileInfo rawFi(rawPath);
        if (rawFi.isAbsolute()) {
            candidate = QDir::cleanPath(rawPath);
        } else if (!rootCanonical.isEmpty()) {
            candidate = QDir::cleanPath(
                rootCanonical + QLatin1Char('/') + rawPath);
        } else {
            // Relative path with no resolvable caller_cwd root.
            out.err = mcp::refusal(QStringLiteral("bad_path"),
                        toolName + QStringLiteral(": relative \"path\" "
                        "needs a resolvable caller_cwd"));
            return false;
        }
    }

    // Suffix guard on the resolved/canonical basename (a symlink or `..`
    // that lands on a non-feedback file is rejected — validatePath has
    // already canonicalised existing paths into `check.resolved`).
    const QString base = QFileInfo(candidate).fileName();
    if (!base.endsWith(QLatin1String(kFeedbackSuffix))) {
        out.err = mcp::refusal(QStringLiteral("not_feedback_file"),
                    toolName + QStringLiteral(": \"path\" basename must "
                    "end in ") + QLatin1String(kFeedbackSuffix));
        return false;
    }

    out.resolved = std::move(candidate);
    return true;
}

}  // namespace rcdetail

// How the feedback verbs read a roadmap's ids: the ✅ status mark, and an
// id's prefix ("ANTS" of "ANTS-12").
static QString fbShippedMark() { return QString::fromUtf8("\xE2\x9C\x85"); }

static QString fbIdPrefix(const QString &id) {
    const int dash = id.lastIndexOf(QLatin1Char('-'));
    return dash > 0 ? id.left(dash) : id;
}

// ANTS-3802 — the cross-repo id resolver feedback_query uses (compact_resolved
// shared it until ANTS-4513 retired that op). A *_Ants_MCP_Feedback.md file is
// by construction written from one project ABOUT another project's tooling, so
// its ids are never the caller's, and resolving only against caller_cwd's
// ROADMAP would leave them unresolved.
//
// Cost-gated on a foreign id being present; RAM-bounded — at most ONE full
// roadmap parse per distinct foreign prefix, retaining only the mapped foreign
// ids, discarded after. No persistent cache (a rare triage-time path). The
// caller's own roadmap is skipped.
//
// Returns id → {status, resolved_from, shipped_date?}.
//
// ANTS-3793 — a member rather than a free function now, and only because of
// that: each sibling roadmap it opens belongs to a project that may itself be
// migrated, so the read goes through the owner wrapper, which needs a
// RemoteControl to hold the store connection. Nothing else about it changed.
QHash<QString, QJsonObject> RemoteControl::rlResolveForeignFeedbackIds(
    const QString &feedbackFilePath,     // its parent dir is the shared root
    const QString &callerRoadmapPath,    // skipped when encountered
    const QSet<QString> &callerPrefixes,
    const QStringList &wantedIds,
    const QSet<QString> &alreadyResolved) const {
    // An EMPTY callerPrefixes means "the caller owns no prefixes" — because it
    // has no roadmap, or none with ids — which makes every wanted id foreign
    // rather than none of them. The inherited form returned early here, and
    // that is precisely the branch a contributor project hits: no local
    // roadmap, every id another project's, nothing resolved.
    QHash<QString, QJsonObject> foreignResolved;

    QSet<QString> neededForeignIds;
    QSet<QString> foreignPrefixes;
    for (const QString &id : wantedIds) {
        if (alreadyResolved.contains(id)) continue;
        const QString pfx = fbIdPrefix(id);
        if (!callerPrefixes.contains(pfx)) {
            neededForeignIds.insert(id);
            foreignPrefixes.insert(pfx);
        }
    }
    if (foreignPrefixes.isEmpty())
        return foreignResolved;

    // ANTS-4905 — the owning project is a SIBLING of the feedback file, which
    // held while the corpus WAS the shared root. Move the corpus into a
    // directory of its own — which is what happens once a machine carries two
    // dozen feedback files — and that directory has no project subdirs at all,
    // so nothing resolves and every id falls back to foreign_repo. Measured
    // 2026-09-06 from ~/.claude: 64 of 64.
    //
    // So: the corpus directory first, then its parent. Ordered, because the
    // first hit for a prefix wins and the nearer directory is the better
    // guess; deduped, so the pre-move layout still scans one directory once.
    // Nothing is resolved from a project that does not OWN the prefix — the
    // head sniff below is unchanged and is what decides ownership.
    QStringList searchRoots;
    const QString corpusDir = QFileInfo(feedbackFilePath).absolutePath();
    searchRoots << corpusDir;
    const QString corpusParent = QFileInfo(corpusDir).absolutePath();
    if (!corpusParent.isEmpty() && corpusParent != corpusDir)
        searchRoots << corpusParent;

    QStringList subs;                 // absolute paths, in search order
    QSet<QString> seenSub;
    for (const QString &rootPath : searchRoots) {
        const QDir rootDir(rootPath);
        const QStringList names =
            rootDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        for (const QString &name : names) {
            const QString abs = rootDir.absoluteFilePath(name);
            if (seenSub.contains(abs)) continue;
            seenSub.insert(abs);
            subs << abs;
        }
    }
    for (const QString &sub : subs) {
        if (foreignPrefixes.isEmpty()) break;  // every prefix owned
        const QString subCanon = QFileInfo(sub).canonicalFilePath();
        const QString sibRoadmap =
            subCanon.isEmpty() ? QString() : findRoadmapUnder(subCanon);
        if (sibRoadmap.isEmpty() || sibRoadmap == callerRoadmapPath)
            continue;
        QFile sf(sibRoadmap);
        if (!sf.open(QIODevice::ReadOnly | QIODevice::Text))
            continue;
        // Cheap ownership sniff from the file head — no full parse.
        const QByteArray head = sf.read(32 * 1024);
        const QString sibPrefix = rlDetectCounterPrefix(QString::fromUtf8(head));
        if (sibPrefix.isEmpty() || !foreignPrefixes.contains(sibPrefix)) {
            sf.close();
            continue;
        }
        sf.close();
        // ANTS-3863 — the sibling's text as a provider rather than a readAll().
        // This resolver wants ids, so a migrated sibling costs the detector's
        // window and not its 3 MiB body; the head sniff above already had its
        // own bounded read and is untouched.
        auto sibText = RoadmapSource::RoadmapText::fromFile(sibRoadmap);
        const QString sibLeaf = QFileInfo(subCanon).fileName();
        // ANTS-3793 — the sibling's own store when IT is migrated. A refusal
        // skips this sibling rather than parsing its markdown: INV-1's "served
        // neither" is a skip here, and this resolver is best-effort by design.
        RoadmapSource::ReadError sibWhy = RoadmapSource::ReadError::None;
        QString sibErr;
        const auto sibBullets = roadmapBullets(subCanon, sibText,
                                               /*includeArchive=*/false,
                                               &sibWhy, &sibErr);
        if (sibWhy != RoadmapSource::ReadError::None)
            continue;
        for (const auto &b : sibBullets) {
            if (b.id.isEmpty() || !neededForeignIds.contains(b.id))
                continue;
            QJsonObject fr;
            fr[QStringLiteral("status")]        = b.status;
            fr[QStringLiteral("resolved_from")] = sibLeaf;
            if (b.status == fbShippedMark()) {
                const QString d = FeedbackFile::shipDateFromRoadmapBody(b.body);
                if (!d.isEmpty())
                    fr[QStringLiteral("shipped_date")] = d;
            }
            foreignResolved.insert(b.id, fr);  // later row wins
        }
        foreignPrefixes.remove(sibPrefix);
    }
    return foreignResolved;
}

// ANTS-1961 — feedback_query: return the un-triaged delta + mapped IDs.
// ANTS-3376 — a derived path is reported as such; ANTS-5500 adds the reason
// where the derivation was not the plain leaf convention.
static void fbMarkDerived(QJsonObject &out, const QString &reason) {
    out[QStringLiteral("path_derived")] = true;
    if (!reason.isEmpty())
        out[QStringLiteral("path_derived_reason")] = reason;
}

// ANTS-6637 — the most entries one batch array takes per call: changelog_log
// add_batch's cap (ANTS-5098), so no array is bounded only by the transport.
static constexpr qsizetype kMaxBatchEntries = 200;

static QJsonObject batchTooLarge(const QString &what, qsizetype got) {
    return mcp::refusal(QStringLiteral("bad_args"),
        QStringLiteral("%1 takes at most %2 entries per call; got %3")
            .arg(what).arg(kMaxBatchEntries).arg(got));
}

// ANTS-4513 § 4.7 — the store every feedback verb reads and writes. A fresh
// connection per call, as session_message opens one: § 4.4's BEGIN IMMEDIATE
// needs a connection with no transaction of its own already open. A store
// that does not open is a refusal; there is no file fallback, which would be
// the second storage path § 3 rules out.
static std::unique_ptr<RoadmapStore> fbOpenStore(const QString &verb,
                                                 QJsonObject *refusal) {
    auto store = std::make_unique<RoadmapStore>(RoadmapStore::defaultPath());
    QString err;
    if (store->open(&err)) return store;
    *refusal = mcp::refusal(QStringLiteral("store_failed"),
                     QStringLiteral("%1: cannot open the roadmap store: %2")
                         .arg(verb, err));
    return nullptr;
}

// The project root the write verbs spec_log, audit_falsepos_log and
// audit_dismiss act on: caller_cwd's canonical path, empty when it does not
// resolve. m_main-independent, like roadmap_log and feedback_log. For a present
// caller_cwd it is the path resolveCallerCwdRoot returns (its Case-2/3 both
// yield QFileInfo(callerCwd).canonicalFilePath()); that resolver also falls
// back to a tab and so is not used here.
static QString fbCallerRoot(const QJsonObject &req) {
    return QFileInfo(req.value(QStringLiteral("caller_cwd")).toString())
        .canonicalFilePath();
}

// A FeedbackStore refusal as the verb's envelope. `notFound` is the op's own
// wording for a reporter with neither a row nor a file.
static QJsonObject fbStoreRefusal(const FeedbackStore::Result &r,
                                  const QString &verb, const QString &notFound,
                                  const QString &path, const QString &callerLeaf) {
    if (r.code == QStringLiteral("not_found"))
        return fbNotFound(notFound, path, callerLeaf);
    QJsonObject e = mcp::refusal(r.code, verb + QStringLiteral(": ") + r.message);
    if (r.code == QStringLiteral("confirm_required")) {
        e[QStringLiteral("store_bytes")] = r.storeBytes;
        e[QStringLiteral("file_bytes")]  = r.fileBytes;
    }
    return e;
}

namespace {

// ANTS-3478 — the caller project's roadmap, read once into the lookups a
// mapped id's status needs.
struct FbRoadmapIndex {
    QHash<QString, QString> idToStatus;
    QHash<QString, QString> idToShipDate;   // ANTS-3504 — ✅ ids' ship-date
    // ANTS-3518 — the caller roadmap's own id-prefixes, so a mapped id
    // whose prefix is absent here can be flagged cross-repo ("foreign_repo")
    // rather than the ambiguous "unknown".
    QSet<QString> callerPrefixes;
};

FbRoadmapIndex fbIndexRoadmap(
    const QVector<RoadmapParse::BulletRecord> &bullets) {
    FbRoadmapIndex idx;
    for (const auto &b : bullets) {
        if (b.id.isEmpty() || !RoadmapIndex::isCanonicalId(b.id))
            continue;
        idx.idToStatus.insert(b.id, b.status);  // later wins (live row)
        idx.callerPrefixes.insert(fbIdPrefix(b.id));  // ANTS-3518
        // ANTS-3504 — capture the ship-date for ✅ ids so a
        // contributor can compare it against their
        // server_build.build_date.
        if (b.status == fbShippedMark()) {
            const QString d =
                FeedbackFile::shipDateFromRoadmapBody(b.body);
            if (!d.isEmpty()) idx.idToShipDate.insert(b.id, d);
            else idx.idToShipDate.remove(b.id);
        }
    }
    return idx;
}

// feedback_query's mapped_id_status rows, and the flags its notes hang on.
struct FbMappedIdStatus {
    QJsonArray statusArr;
    bool anyForeign = false;   // some id is marked "foreign_repo"
    bool anyStale   = false;   // some id is flagged possibly_stale_binary
    bool anyUndated = false;   // ... because it shipped with no date
};

// Each mapped id's status: the caller roadmap's, else the owning sibling's
// (`foreignResolved`), else "foreign_repo" or "unknown". `buildDate` is this
// binary's, for the stale-binary flag.
FbMappedIdStatus fbMappedIdStatus(
    const QStringList &mappedIds, const FbRoadmapIndex &idx,
    const QHash<QString, QJsonObject> &foreignResolved, const QString &buildDate) {
    FbMappedIdStatus st;
    for (const QString &id : mappedIds) {
        QJsonObject o;
        QString status = idx.idToStatus.value(id, QString());
        if (status.isEmpty()) {
            // ANTS-3518 — an id absent from the caller roadmap is either
            // archived (same repo, migrated to CHANGELOG) or cross-repo.
            // Feedback files are authored in consumer projects but cite
            // ANTS ids that live in the Ants Terminal roadmap, so resolving
            // against the caller roadmap always misses them. When the id's
            // prefix isn't among the caller roadmap's own prefixes, mark it
            // "foreign_repo" (not "unknown") so a consumer session doesn't
            // misread a shipped suggestion as never-shipped. (finbreak
            // 2026-07-14.) The prefix set is empty when the caller roadmap
            // was unreadable — fall back to "unknown" there.
            if (foreignResolved.contains(id)) {
                // ANTS-3519 — resolved from the owning sibling roadmap.
                status = foreignResolved.value(id)
                             .value(QStringLiteral("status")).toString();
            } else if (!idx.callerPrefixes.isEmpty() &&
                !idx.callerPrefixes.contains(fbIdPrefix(id))) {
                status = QStringLiteral("foreign_repo");
                st.anyForeign = true;
            } else {
                status = QStringLiteral("unknown");
            }
        }
        o[QStringLiteral("id")]     = id;
        o[QStringLiteral("status")] = status;
        // ANTS-3519 — a cross-repo resolved id carries resolved_from (+ its
        // ship date if ✅). ANTS-3504 — otherwise the caller-roadmap ship
        // date, present only on ✅ ids with a parseable Resolved date
        // (never on non-✅ / dateless ids; never fabricated).
        if (foreignResolved.contains(id)) {
            const QJsonObject fr = foreignResolved.value(id);
            o[QStringLiteral("resolved_from")] =
                fr.value(QStringLiteral("resolved_from"));
            if (fr.contains(QStringLiteral("shipped_date")))
                o[QStringLiteral("shipped_date")] =
                    fr.value(QStringLiteral("shipped_date"));
        } else if (status == fbShippedMark() && idx.idToShipDate.contains(id)) {
            o[QStringLiteral("shipped_date")] = idx.idToShipDate.value(id);
        }
        st.statusArr.append(o);
    }
    // ANTS-4741 — do the stale-binary comparison rather than describe it.
    //
    // This verb already carries `shipped_date`, and its own description
    // told the caller to fetch session_orient's `server_build.build_date`
    // and compare. Both operands are server-side at reply time, so the
    // second call bought nothing — and the guidance lived on a different
    // verb from the one surfacing the ship date.
    //
    // SAME-DAY SETS THE FLAG. `shipped_date` has no time component, so a
    // fix that shipped after the running build was made is indistinguishable
    // from one that shipped before it when the dates match — and same-day
    // is the case most likely to be misread. Flagging it is the safe
    // direction: the cost of a false flag is one extra check, the cost of a
    // missed one is a maintainer's triage cycle on a fix that already
    // shipped.
    for (QJsonValueRef v : st.statusArr) {
        QJsonObject o = v.toObject();
        const QString shipped =
            o.value(QStringLiteral("shipped_date")).toString();
        // ANTS-4843 — a SHIPPED id with no parseable ship date is exactly
        // the case the comparison cannot rule out, and skipping it left the
        // flag silent where a session most needed it. Flag it, and name
        // why, so it reads differently from a dated same-day ship.
        if (shipped.isEmpty() && !buildDate.isEmpty()
            && o.value(QStringLiteral("status")).toString() == fbShippedMark()) {
            o[QStringLiteral("possibly_stale_binary")] = true;
            o[QStringLiteral("stale_check")] = QStringLiteral("no_shipped_date");
            st.anyStale = true;
            st.anyUndated = true;
            v = o;
            continue;
        }
        if (shipped.isEmpty() || buildDate.isEmpty()) continue;
        if (shipped >= buildDate) {   // ISO dates compare lexically
            o[QStringLiteral("possibly_stale_binary")] = true;
            st.anyStale = true;
            v = o;
        }
    }
    return st;
}

}  // namespace

QJsonDocument RemoteControl::cmdFeedbackQuery(const QJsonObject &req) {
    FeedbackPath fp;
    if (!resolveFeedbackPath(req, QStringLiteral("feedback_query"), fp))
        return QJsonDocument(fp.err);
    const QString &resolved = fp.resolved;
    // ANTS-4513 § 4.6 — the answer comes from the store, importing the file on
    // first touch. A reporter is found when it has a row, file or not.
    QJsonObject storeRefusal;
    const auto fbStore = fbOpenStore(QStringLiteral("feedback_query"), &storeRefusal);
    if (!fbStore) return QJsonDocument(storeRefusal);
    const FeedbackStore::Result loaded = FeedbackStore::load(*fbStore, resolved);
    if (!loaded.code.isEmpty())
        return QJsonDocument(mcp::refusal(loaded.code,
                                   QStringLiteral("feedback_query: ") + loaded.message));
    if (!loaded.found) {
        QJsonObject nf = fbNotFound(
            QStringLiteral("feedback_query: \"%1\" does not exist")
                .arg(resolved),
            resolved, feedbackCallerLeaf(req));
        // ANTS-4104 — "nobody has filed anything here yet" is the state EVERY
        // project starts in, and reporting it down the failure channel left a
        // caller — told to read the un-triaged tail before filing — deciding
        // whether the failure was real, with no way to tell "never filed" from
        // "the derived path is wrong" short of reading the hint prose. found
        // says it in a field that can be branched on; the candidates + hint that
        // made the old refusal useful are carried over unchanged. An EXPLICIT
        // path that does not resolve stays ok:false — that one is a caller
        // error, not an empty state. ANTS-3587 made the same call for
        // session_orient's absent ROADMAP.
        if (!fp.derived) return QJsonDocument(nf);
        nf[QStringLiteral("ok")]     = true;
        nf[QStringLiteral("reason")] = nf.value(QStringLiteral("error")).toString();
        nf.remove(QStringLiteral("error"));
        nf.remove(QStringLiteral("code"));
        nf[QStringLiteral("path")]                   = resolved;
        fbMarkDerived(nf, fp.derivedReason);
        nf[QStringLiteral("found")]                  = false;
        nf[QStringLiteral("delta")]                  = QString();
        nf[QStringLiteral("delta_present")]          = false;
        nf[QStringLiteral("delta_line_count")]       = 0;
        nf[QStringLiteral("mapped_ids")]             = QJsonArray();
        nf[QStringLiteral("maintainer_block_count")] = 0;
        nf[QStringLiteral("truncated")]              = false;
        return QJsonDocument(nf);
    }
    const FeedbackFile::ParseResult pr = FeedbackFile::parse(loaded.content);

    // Byte cap on the emitted delta (default 512 KiB, 4 MiB ceiling —
    // ANTS-1855 read-tool defaults). Keep the HEAD of the delta.
    int maxBytes = req.value(QStringLiteral("max_bytes")).toInt(0);
    if (maxBytes <= 0) maxBytes = ReadLog::kDefaultBytesCap;
    if (maxBytes > ReadLog::kMaxBytesCeiling)
        maxBytes = ReadLog::kMaxBytesCeiling;

    QString delta = pr.delta;
    bool truncated = false;
    {
        const QByteArray utf8 = delta.toUtf8();
        if (utf8.size() > maxBytes) {
            // ANTS-5098 — the head keeps every whole character that fits,
            // and the string is encoded once.
            delta = QString::fromUtf8(Utf8Cut::prefix(utf8, maxBytes));
            truncated = true;
        }
    }

    QJsonObject out;
    out["ok"]                    = true;
    // ANTS-4104 — the field the never-filed envelope sets to false. Always
    // present on a success, so one branch covers both.
    out["found"]                 = true;
    out["path"]                  = resolved;
    if (fp.derived) fbMarkDerived(out, fp.derivedReason);  // ANTS-3376
    out["delta"]                 = delta;
    out["delta_present"]         = pr.deltaPresent;
    out["delta_line_count"]      = pr.deltaLineCount;
    out["delta_start_line"]      = pr.deltaStartLine;
    out["mapped_ids"]            = QJsonArray::fromStringList(pr.mappedIds);
    out["maintainer_block_count"] = pr.maintainerBlockCount;
    out["last_maintainer_line"]  = pr.lastMaintainerLine;
    out["truncated"]             = truncated;
    // § 4.5 — the file was edited outside the verbs; this answer is the store's.
    if (loaded.drift) out["export_drift"] = true;

    // ANTS-3478 — resolve each mapped id's LIVE status from the caller
    // project's ROADMAP.md, so the triager sees at a glance which assigned
    // findings are 📋 / 🚧 / ✅ without a second roadmap_query per id. Cost-
    // gated on a non-empty mapped_ids (a fresh / untriaged file reads nothing);
    // parsed ONCE into an id→status map (not one parse per id). An id absent
    // from the live roadmap renders "unknown" (it may have archived to
    // CHANGELOG / docs/roadmap) — never silently "shipped". Best-effort: an
    // absent/unreadable roadmap leaves every id "unknown" rather than failing
    // the read.
    if (!pr.mappedIds.isEmpty()) {
        FbRoadmapIndex idx;
        const QString callerRaw =
            req.value(QStringLiteral("caller_cwd")).toString();
        const QString callerCanonical = callerRaw.isEmpty()
            ? QString() : QFileInfo(callerRaw).canonicalFilePath();
        const QString roadmapPath = callerCanonical.isEmpty()
            ? QString() : findRoadmapUnder(callerCanonical);
        if (!roadmapPath.isEmpty()) {
            auto rmText = RoadmapSource::RoadmapText::fromFile(roadmapPath);
            // ANTS-3863 — openFailed() forces the open, so this guard is the
            // QFile::open() one it replaces, in the same place.
            if (!rmText.openFailed()) {
                // ANTS-3793 — the caller project's store when it is migrated.
                // Best-effort like the rest of this block: a refusal leaves
                // every mapped id "unknown", which is what an unreadable
                // roadmap already produces, and never falls back to markdown.
                RoadmapSource::ReadError srcWhy =
                    RoadmapSource::ReadError::None;
                QString srcErr;
                const auto rmBullets = roadmapBullets(callerCanonical,
                                                      rmText,
                                                      /*includeArchive=*/false,
                                                      &srcWhy, &srcErr);
                idx = fbIndexRoadmap(rmBullets);
            }
        }
        // ANTS-3519 — resolve foreign-prefix mapped ids (absent from the
        // caller roadmap, prefix not among its own) against the sibling
        // project whose roadmap OWNS that prefix. Feedback files live at the
        // shared root; the owning roadmap (e.g. Ants Terminal for ANTS-*) is a
        // sibling subdir. Cost and memory bounds: see
        // rlResolveForeignFeedbackIds.
        QSet<QString> alreadyResolved;
        for (auto it = idx.idToStatus.constBegin(); it != idx.idToStatus.constEnd(); ++it)
            alreadyResolved.insert(it.key());
        const QHash<QString, QJsonObject> foreignResolved =
            rlResolveForeignFeedbackIds(resolved, roadmapPath, idx.callerPrefixes,
                                        pr.mappedIds, alreadyResolved);

        const QString buildDate = QString::fromLatin1(ANTS_BUILD_DATE);
        const FbMappedIdStatus st =
            fbMappedIdStatus(pr.mappedIds, idx, foreignResolved, buildDate);
        out["mapped_id_status"] = st.statusArr;
        // ANTS-4079 § 2.4 / ANTS-3748 — a cited id that was split into parts
        // reports them, so "the parent shipped" is not read as "all of it did".
        // mapped_id_status keeps its meaning: the id's own status. Read from the
        // machine-global store, where every migrated project's rows live.
        {
            QJsonObject partsById;
            RoadmapSource::ReadError why = RoadmapSource::ReadError::None;
            if (RoadmapStore *store = roadmapStoreOrNull(&why, nullptr)) {
                for (const QString &id : pr.mappedIds) {
                    const auto t = store->resolveLinkTarget(0, id);
                    if (!t || !t->itemPk)
                        continue;
                    const auto rows = store->linksFor(*t->itemPk);
                    if (!rows)
                        continue;
                    QJsonArray parts;
                    for (const auto &r : *rows)
                        if (r.reverse && r.type == QLatin1String("splits-from"))
                            parts.append(QJsonObject{
                                {QStringLiteral("id"), r.id},
                                {QStringLiteral("status"), rcStatusEmoji(r.status)}});
                    if (!parts.isEmpty())
                        partsById.insert(id, parts);
                }
            }
            if (!partsById.isEmpty())
                out[QStringLiteral("mapped_id_parts")] = partsById;
        }
        if (st.anyStale) {
            out[QStringLiteral("server_build_date")]   = buildDate;
            out[QStringLiteral("server_build_commit")] =
                QString::fromLatin1(ANTS_BUILD_COMMIT);
            out[QStringLiteral("possibly_stale_binary_hint")] = QStringLiteral(
                "one or more ids shipped on or after this server binary was "
                "built (%1), so the running MCP does NOT necessarily carry "
                "their fix. Verify against a relaunched build before "
                "re-reporting any of them as still broken — a same-day ship "
                "sets this flag, because shipped_date has no time component to "
                "compare against the build time.").arg(buildDate)
                + (st.anyUndated
                       ? QStringLiteral(
                             " An id marked stale_check:\"no_shipped_date\" is "
                             "shipped but has no Resolved date, so the "
                             "comparison could not run for it.")
                       : QString());
        }
        if (st.anyForeign)
            out[QStringLiteral("mapped_id_status_note")] = QStringLiteral(
                "Some mapped ids belong to a different project's roadmap "
                "(their id-prefix is absent from this project's ROADMAP.md) and "
                "are marked \"foreign_repo\" rather than resolved. ANTS-* ids "
                "live in the Ants Terminal roadmap — check there for live "
                "status.");
    }

    // ANTS-3448 — marker-aware v2 delta. `format_version` (0/1/2/…) lets a
    // caller see which rule produced the delta; `suspected_untagged[]` lists
    // v2 `### ` finding-shaped blocks a hand editor left with no
    // `**Proposed ID:**` line (empty on v1 / a clean v2 file). Both additive.
    out["format_version"]        = pr.formatVersion;
    // ANTS-4702 — a version this build does not define is a fact the caller
    // can act on, not something to widen past in silence. The delta rule is
    // "v2 or higher", so such a file parses and every verb works; the marker
    // is still wrong, and the failure would land on whichever verb first
    // gates on an exact version, far from the file that caused it. Rides the
    // true arm only, like every other diagnostic here. Same shape as
    // spec_lint's skipped[] and doc_integrity's *_suppressed counters: a
    // widening the caller cannot see reads as a clean pass.
    if (pr.formatVersion > FeedbackFile::kMaxKnownFormatVersion) {
        out["format_version_unrecognised"] = true;
        out["format_version_hint"] = QStringLiteral(
            "this file declares format version %1; this build defines up to "
            "%2 (see docs/standards/mcp-feedback-files.md). It was read under "
            "the v2 rule, which is what \"v2 or higher\" means — the delta is "
            "sound, the marker is not.")
                .arg(pr.formatVersion)
                .arg(FeedbackFile::kMaxKnownFormatVersion);
    }
    QJsonArray suspected;
    for (const FeedbackFile::SuspectedFinding &sf : pr.suspectedUntagged) {
        QJsonObject o;
        o[QStringLiteral("heading")] = sf.heading;
        o[QStringLiteral("line")]    = sf.line;
        suspected.append(o);
    }
    out["suspected_untagged"]    = suspected;

    // ANTS-3631 — the awaiting subset. ALWAYS emitted, empty array included,
    // for the reason `sections_checked` is never omitted when false: a caller
    // cannot tell an absent key from "no outstanding questions", and this one
    // is the maintainer's outstanding-question list. It is a SUBSET of the
    // delta, not a partition of it — an awaiting finding appears in both,
    // because the reporter must see the question and the maintainer must see
    // that it is still unanswered.
    QJsonArray awaiting;
    for (const FeedbackFile::AwaitingFinding &af : pr.awaiting) {
        QJsonObject o;
        o[QStringLiteral("heading")]  = af.heading;
        o[QStringLiteral("line")]     = af.line;
        o[QStringLiteral("question")] = af.question;
        awaiting.append(o);
    }
    out["awaiting"]              = awaiting;

    // ANTS-3371 — opt-in maintainer tracking rows. The recurring
    // "mark my prior suggestions that shipped" workflow needs per-item
    // status, which `mapped_ids` (a flat ID list) can't give. When
    // include_tracking is set, surface every maintainer-table data row
    // [{item, ids, status, notes?}] in document order across all
    // maintainer blocks (later rows supersede earlier ones for the same
    // ID) — saves a full-file Read + table hand-parse.
    if (req.value(QStringLiteral("include_tracking")).toBool(false)) {
        QJsonArray tracking;
        for (const FeedbackFile::TrackingRow &tr : pr.trackingRows) {
            QJsonObject o;
            o[QStringLiteral("item")]   = tr.item;
            o[QStringLiteral("ids")]    = QJsonArray::fromStringList(tr.ids);
            o[QStringLiteral("status")] = tr.status;
            if (!tr.notes.isEmpty()) o[QStringLiteral("notes")] = tr.notes;
            tracking.append(o);
        }
        out[QStringLiteral("tracking")] = tracking;
    }
    // The `etag` field is injected centrally by the dispatch site
    // (ClaudeIntegration::applyEtagPattern) for tools listed in
    // isEtagSupportedTool — it is the sha256 of this envelope, which
    // changes iff the file content (and thus the delta) changes.
    return QJsonDocument(out);
}

void RemoteControl::setFeedbackWalkCeilingForTest(const QString &dir) {
    rcdetail::g_feedbackWalkCeiling = QFileInfo(dir).canonicalFilePath();
}

// ANTS-1962 — test seam for the export write. ANTS-4513 moved the write into
// FeedbackStore, so the seam forwards there.
void RemoteControl::setForceFeedbackWriteFailForTest(bool on) {
    FeedbackStore::setForceExportFailForTest(on);
}

// assign_id's refusal, single and batch. target_ambiguous lists the colliding
// lines; target_not_found (ANTS-4983) the closest headings, for the caller to
// copy, since it was copying one when it missed.
static QJsonObject fbAssignRefusal(const FeedbackFile::AssignResult &ar,
                                   const QString &heading) {
    if (ar.code == QStringLiteral("target_ambiguous")) {
        QJsonObject e = mcp::refusal(ar.code,
            QStringLiteral("feedback_log: assign_id heading matches %1 `### ` "
                           "blocks; pass heading_line").arg(ar.candidates.size()));
        QJsonArray lines;
        for (const int line : ar.candidates) lines.append(line);
        e[QStringLiteral("candidates")] = lines;
        return e;
    }
    QJsonObject e = mcp::refusal(ar.code,
        QStringLiteral("feedback_log: assign_id found no `### ` finding matching "
                       "\"%1\"").arg(heading));
    QStringList slugs;   // file order, which the ranker breaks ties by
    QHash<QString, QString> headingBySlug;
    for (const QString &h : ar.headings) {
        const QString slug = MarkdownScan::headingSlug(h);
        if (headingBySlug.contains(slug)) continue;
        slugs.append(slug);
        headingBySlug.insert(slug, h);
    }
    QJsonArray nearest;
    for (const QString &slug :
         ReadRegion::rankSectionCandidates(MarkdownScan::headingSlug(heading), slugs))
        nearest.append(headingBySlug.value(slug));
    if (!nearest.isEmpty()) e[QStringLiteral("candidates")] = nearest;
    return e;
}

// The ids these ops write are the ones the Ants MCP maintainer assigns at
// triage, from this project's roadmap, so only an ANTS id is accepted.
// Another project's ids are only ever read (rlResolveForeignFeedbackIds).
static bool fbIsAntsId(const QString &id) {
    static const QRegularExpression re(QStringLiteral("^ANTS-[0-9]+$"));
    return re.match(id).hasMatch();
}

// Control characters become spaces and the ends are trimmed, so a free-text
// field stays on one line of the feedback file.
static QString fbSingleLine(QString text) {
    static const QRegularExpression ctrlRe(QStringLiteral("[\\x00-\\x1F]"));
    text.replace(ctrlRe, QStringLiteral(" "));
    return text.trimmed();
}

// ANTS-4671 — the disposition composition, extracted so op:"assign_id" and
// op:"assign_id_batch" cannot answer one assignment differently. Every rule
// here was previously inline in assign_id and is unchanged: exactly one of
// ids / closure / awaiting, the ^ANTS-[0-9]+$ id gate with first-occurrence
// de-duplication, and the control-character fold that keeps the written line
// single-line.
//
// Returns true on success. On failure it fills *err with the bad_args
// envelope the single op used to return directly, so the batch can put that
// same envelope into skipped[] rather than inventing a second wording.
static bool fbComposeAssignValue(const QJsonObject &a, QString *value,
                                 bool *isClosure, QString *note,
                                 QJsonObject *err) {
    const QJsonArray idsArr = a.value(QStringLiteral("ids")).toArray();
    const bool hasIds     = !idsArr.isEmpty();
    const bool hasClosure = a.contains(QStringLiteral("closure")) &&
                            a.value(QStringLiteral("closure")).isString();
    const bool hasAwaiting = a.contains(QStringLiteral("awaiting")) &&
                             a.value(QStringLiteral("awaiting")).isString();
    const int dispositions = int(hasIds) + int(hasClosure) + int(hasAwaiting);
    if (dispositions != 1) {
        *err = mcp::refusal(
            QStringLiteral("bad_args"),
            QStringLiteral("feedback_log: assign_id needs exactly one of a "
                           "non-empty \"ids\" array, a \"closure\" string, "
                           "or an \"awaiting\" question string (got %1)")
                .arg(dispositions));
        return false;
    }

    if (hasIds) {
        QStringList idList;   // de-duplicated, keeping first occurrence
        for (const QJsonValue &v : idsArr) {
            const QString id = v.toString().trimmed();
            if (!fbIsAntsId(id)) {
                *err = mcp::refusal(
                    QStringLiteral("bad_args"),
                    QStringLiteral("feedback_log: assign_id \"ids\" entries "
                                   "must match ^ANTS-[0-9]+$ (got \"%1\")")
                        .arg(id));
                return false;
            }
            if (!idList.contains(id)) idList.append(id);
        }
        *value = idList.join(QStringLiteral(", "));
    } else if (hasAwaiting) {
        const QString q = fbSingleLine(a.value(QStringLiteral("awaiting")).toString());
        *value = q.isEmpty()
                     ? QStringLiteral("_(awaiting reporter)_")
                     : QString::fromUtf8("_(awaiting reporter \xE2\x80\x94 ")
                           + q + QStringLiteral(")_");
    } else {
        const QString reason = fbSingleLine(a.value(QStringLiteral("closure")).toString());
        *value = reason.isEmpty()
                     ? QStringLiteral("n/a")
                     : QString::fromUtf8("n/a \xE2\x80\x94 ") + reason;
    }
    *isClosure = hasClosure;

    *note = fbSingleLine(a.value(QStringLiteral("note")).toString());
    return true;
}

// What one feedback_log call carries to its op: the request, the resolved
// feedback path, and the pieces every op reads from them.
struct FbLogCall {
    const QJsonObject &req;
    const FeedbackPath &fp;
    QString op;
    bool dryRun;
    QString leaf;
    QJsonDocument withPath(QJsonObject out) const {
        out[QStringLiteral("ok")]   = true;
        out[QStringLiteral("op")]   = op;
        out[QStringLiteral("path")] = fp.resolved;
        if (fp.derived) fbMarkDerived(out, fp.derivedReason);  // ANTS-3376
        return QJsonDocument(out);
    }
};

// ANTS-4513 § 4.5 — settle a hand-edited export by keeping the file's text.
static QJsonDocument fbLogReimport(const FbLogCall &c) {
    const QJsonObject &req = c.req;
    const QString &resolved = c.fp.resolved;
    const QString &leaf = c.leaf;
    QJsonObject refusal;
    const auto store = fbOpenStore(QStringLiteral("feedback_log"), &refusal);
    if (!store) return QJsonDocument(refusal);
    const FeedbackStore::Result r = FeedbackStore::reimport(
        *store, resolved, req.value(QStringLiteral("confirm")).toBool());
    if (!r.code.isEmpty())
        return QJsonDocument(fbStoreRefusal(r, QStringLiteral("feedback_log"),
            QStringLiteral("feedback_log: reimport on an absent file"),
            resolved, leaf));
    QJsonObject out;
    out[QStringLiteral("changed")]  = r.changed;
    out[QStringLiteral("imported")] = r.imported;
    return c.withPath(out);
}

// ANTS-4646(b) — set_title: rewrite the H1's project name. The FILENAME is
// derived from caller_cwd's leaf and is always right; the H1 was writable
// by no op, so a rename left the title contradicting the filename.
static QJsonDocument fbLogSetTitle(const FbLogCall &c) {
    const QJsonObject &req = c.req;
    const QString &resolved = c.fp.resolved;
    const bool dryRun = c.dryRun;
    const QString &leaf = c.leaf;
    const QString wanted =
        req.value(QStringLiteral("title")).toString().trimmed();
    if (wanted.isEmpty()) {
        return QJsonDocument(mcp::refusal(
            QStringLiteral("bad_args"),
            QStringLiteral("feedback_log: set_title requires a non-empty "
                           "\"title\" (the project name, not the whole "
                           "heading)")));
    }
    QJsonObject refusal;
    const auto store = fbOpenStore(QStringLiteral("feedback_log"), &refusal);
    if (!store) return QJsonDocument(refusal);
    FeedbackFile::SetTitleResult tr;
    const FeedbackStore::Result r = FeedbackStore::write(
        *store, resolved, QString(), dryRun,
        [&](const QString &in, bool, QString *text) {
            tr = FeedbackFile::setTitle(in, wanted);
            *text = tr.newContent;
            return tr.code.isEmpty();
        });
    if (r.code == QStringLiteral("edit_refused")) {
        return QJsonDocument(mcp::refusal(
            tr.code,
            QStringLiteral("feedback_log: set_title found no `# ` heading "
                           "in \"%1\" — the format fixes the H1's "
                           "position and this verb will not invent one")
                .arg(resolved)));
    }
    if (!r.code.isEmpty())
        return QJsonDocument(fbStoreRefusal(r, QStringLiteral("feedback_log"),
            QStringLiteral("feedback_log: set_title on an absent file "
                           "(nothing to retitle)"), resolved, leaf));
    QJsonObject out;
    out[QStringLiteral("dry_run")]   = dryRun;
    // `changed:false` on an already-correct title is a SUCCESS, not a
    // refusal — a rename script must be re-runnable.
    out[QStringLiteral("changed")]   = tr.changed;
    out[QStringLiteral("old_title")] = tr.oldTitle;
    out[QStringLiteral("new_title")] = tr.newTitle;
    return c.withPath(out);
}

// ANTS-4671 — assign_id_batch: the single op's body with the content
// threaded through one write. Per-assignment failures land in skipped[]
// and cost only their own assignment, because a heading is matched
// verbatim and one mistyped heading must not cost the batch the rest.
static QJsonDocument fbLogAssignIdBatch(const FbLogCall &c) {
    const QJsonObject &req = c.req;
    const QString &resolved = c.fp.resolved;
    const bool dryRun = c.dryRun;
    const QString &leaf = c.leaf;
    const QJsonArray assignments =
        req.value(QStringLiteral("assignments")).toArray();
    if (assignments.isEmpty()) {
        return QJsonDocument(mcp::refusal(
            QStringLiteral("bad_args"),
            QStringLiteral("feedback_log: assign_id_batch requires a "
                           "non-empty \"assignments\" array")));
    }
    if (assignments.size() > kMaxBatchEntries)
        return QJsonDocument(batchTooLarge(
            QStringLiteral("feedback_log: \"assignments\""), assignments.size()));
    QJsonObject refusal;
    const auto store = fbOpenStore(QStringLiteral("feedback_log"), &refusal);
    if (!store) return QJsonDocument(refusal);

    QJsonArray applied, skipped;
    bool anyChange = false;
    const FeedbackStore::Result r = FeedbackStore::write(
        *store, resolved, QString(), dryRun,
        [&](const QString &in, bool, QString *text) {
            QString content = in;
            int index = -1;
            for (const QJsonValue &av : assignments) {
                ++index;
                const QJsonObject a = av.toObject();
                auto skip = [&](const QJsonObject &e) {
                    QJsonObject row = e;
                    row[QStringLiteral("index")]   = index;
                    row[QStringLiteral("heading")] =
                        a.value(QStringLiteral("heading")).toString();
                    skipped.append(row);
                };
                const QString heading =
                    a.value(QStringLiteral("heading")).toString();
                if (heading.trimmed().isEmpty()) {
                    skip(mcp::refusal(QStringLiteral("bad_args"),
                         QStringLiteral("feedback_log: assign_id requires a "
                                        "non-empty \"heading\" (the target "
                                        "`### ` finding line)")));
                    continue;
                }
                QString value, note;
                bool isClosure = false;
                QJsonObject cerr;
                if (!fbComposeAssignValue(a, &value, &isClosure, &note, &cerr)) {
                    skip(cerr);
                    continue;
                }
                FeedbackFile::AssignTarget tgt;
                tgt.heading     = heading;
                tgt.headingLine = a.value(QStringLiteral("heading_line")).toInt(-1);
                tgt.value       = value;
                tgt.isClosure   = isClosure;
                tgt.note        = note;
                const FeedbackFile::AssignResult ar =
                    FeedbackFile::assignId(content, tgt);
                if (!ar.code.isEmpty()) {
                    skip(fbAssignRefusal(ar, heading));
                    continue;
                }
                // Each assignment sees the previous one's result, so two
                // to one finding behave as two separate calls would.
                content = ar.newContent;
                if (ar.changed) anyChange = true;
                QJsonObject row;
                row[QStringLiteral("index")]    = index;
                row[QStringLiteral("heading")]  = ar.heading;
                row[QStringLiteral("line")]     = ar.line;
                row[QStringLiteral("value")]    = ar.value;
                row[QStringLiteral("inserted")] = ar.inserted;
                row[QStringLiteral("changed")]  = ar.changed;
                if (ar.noteWritten) row[QStringLiteral("note_written")] = true;
                applied.append(row);
            }
            *text = std::move(content);
            return !applied.isEmpty();
        });
    // ANTS-4470's rule, kept: an all-failed batch is a refusal, not a
    // success reporting nothing.
    if (r.code == QStringLiteral("edit_refused")) {
        QJsonObject e = mcp::refusal(
            QStringLiteral("bad_args"),
            QStringLiteral("feedback_log: assign_id_batch applied no "
                           "assignment — every one was refused"));
        rcSetAllRefusedSkipped(e, skipped);
        return QJsonDocument(e);
    }
    if (!r.code.isEmpty())
        return QJsonDocument(fbStoreRefusal(r, QStringLiteral("feedback_log"),
            QStringLiteral("feedback_log: assign_id_batch on an absent file"),
            resolved, leaf));
    QJsonObject out;
    out[QStringLiteral("dry_run")]       = dryRun;
    out[QStringLiteral("applied")]       = applied;
    out[QStringLiteral("applied_count")] = applied.size();
    out[QStringLiteral("skipped")]       = skipped;
    out[QStringLiteral("skipped_count")] = skipped.size();
    out[QStringLiteral("changed")]       = anyChange;
    return c.withPath(out);
}

// assign_id: fill one finding's Proposed ID line.
static QJsonDocument fbLogAssignId(const FbLogCall &c) {
    const QJsonObject &req = c.req;
    const QString &resolved = c.fp.resolved;
    const bool dryRun = c.dryRun;
    const QString &leaf = c.leaf;
    const QString heading =
        req.value(QStringLiteral("heading")).toString();
    if (heading.trimmed().isEmpty()) {
        return QJsonDocument(mcp::refusal(
            QStringLiteral("bad_args"),
            QStringLiteral("feedback_log: assign_id requires a non-empty "
                           "\"heading\" (the target `### ` finding line)")));
    }
    // ANTS-4671 — composition, validation and the control-char folds live
    // in fbComposeAssignValue so this op and assign_id_batch cannot answer
    // one assignment differently.
    QString value, note;
    bool hasClosure = false;
    {
        QJsonObject cerr;
        if (!fbComposeAssignValue(req, &value, &hasClosure, &note, &cerr))
            return QJsonDocument(cerr);
    }
    QJsonObject refusal;
    const auto store = fbOpenStore(QStringLiteral("feedback_log"), &refusal);
    if (!store) return QJsonDocument(refusal);

    FeedbackFile::AssignTarget tgt;
    tgt.heading     = heading;
    tgt.headingLine = req.value(QStringLiteral("heading_line")).toInt(-1);
    tgt.value       = std::move(value);
    tgt.isClosure   = hasClosure;
    tgt.note        = std::move(note);
    FeedbackFile::AssignResult ar;
    const FeedbackStore::Result r = FeedbackStore::write(
        *store, resolved, QString(), dryRun,
        [&](const QString &in, bool, QString *text) {
            ar = FeedbackFile::assignId(in, tgt);
            *text = ar.newContent;
            return ar.code.isEmpty();
        });
    if (r.code == QStringLiteral("edit_refused"))
        return QJsonDocument(fbAssignRefusal(ar, heading));
    if (!r.code.isEmpty())
        return QJsonDocument(fbStoreRefusal(r, QStringLiteral("feedback_log"),
            QStringLiteral("feedback_log: assign_id on an absent file"),
            resolved, leaf));
    QJsonObject out;
    out[QStringLiteral("dry_run")]     = dryRun;
    out[QStringLiteral("heading")]     = ar.heading;
    out[QStringLiteral("line")]        = ar.line;
    out[QStringLiteral("value")]       = ar.value;
    out[QStringLiteral("inserted")]    = ar.inserted;
    out[QStringLiteral("changed")]     = ar.changed;
    // ANTS-3571 — echo whether a note bullet was rendered.
    if (ar.noteWritten) out[QStringLiteral("note_written")] = true;
    out[QStringLiteral("bytes_delta")] = static_cast<qint64>(ar.bytesDelta);
    return c.withPath(out);
}

// append_finding: add a block of findings to the file (or create it).
static QJsonDocument fbLogAppendFinding(const FbLogCall &c) {
    const QJsonObject &req = c.req;
    const QString &resolved = c.fp.resolved;
    const bool dryRun = c.dryRun;
    const QString &leaf = c.leaf;
    // append_finding. date: default to today; an explicit value must match
    // YYYY-MM-DD.
    QString date = req.value(QStringLiteral("date")).toString();
    if (date.isEmpty()) {
        date = QDate::currentDate().toString(QStringLiteral("yyyy-MM-dd"));
    } else {
        static const QRegularExpression dateRe(
            QStringLiteral("^\\d{4}-\\d{2}-\\d{2}$"));
        if (!dateRe.match(date).hasMatch()) {
            return QJsonDocument(mcp::refusal(
                QStringLiteral("bad_args"),
                QStringLiteral("feedback_log: \"date\" must be "
                               "YYYY-MM-DD")));
        }
    }
    const QJsonArray findingsArr =
        req.value(QStringLiteral("findings")).toArray();
    if (findingsArr.isEmpty()) {
        return QJsonDocument(mcp::refusal(
            QStringLiteral("bad_args"),
            QStringLiteral("feedback_log: append_finding requires a "
                           "non-empty \"findings\" array")));
    }
    if (findingsArr.size() > kMaxBatchEntries)
        return QJsonDocument(batchTooLarge(
            QStringLiteral("feedback_log: \"findings\""), findingsArr.size()));
    RcScrubLog scrub;
    const auto clean = [&scrub](const QJsonObject &o, const QString &key) {
        QString text = o.value(key).toString();
        scrub.scrub(text);
        return text;
    };
    QVector<FeedbackFile::Finding> findings;
    for (const QJsonValue &v : findingsArr) {
        const QJsonObject fo = v.toObject();
        FeedbackFile::Finding fnd;
        fnd.title = clean(fo, QStringLiteral("title"));
        if (fnd.title.isEmpty()) {
            return QJsonDocument(mcp::refusal(
                QStringLiteral("bad_args"),
                QStringLiteral("feedback_log: every finding needs a "
                               "non-empty \"title\"")));
        }
        fnd.what         = clean(fo, QStringLiteral("what"));
        fnd.repro        = clean(fo, QStringLiteral("repro"));
        fnd.impact       = clean(fo, QStringLiteral("impact"));
        fnd.suggestedFix = clean(fo, QStringLiteral("suggested_fix"));
        findings.append(fnd);
    }
    const QString block = FeedbackFile::renderFindingBlock(
        date, req.value(QStringLiteral("session_label")).toString(),
        req.value(QStringLiteral("heading_level")).toString(QStringLiteral("h2"))
            == QStringLiteral("h1"),
        clean(req, QStringLiteral("note")), findings);

    // § 4.3 — a reporter with no row and no file is registered here, from the
    // skeleton; <Project> is the basename minus the suffix.
    QString project = QFileInfo(resolved).fileName();
    project.chop(static_cast<int>(qstrlen(kFeedbackSuffix)));
    const QString skeleton = FeedbackFile::skeleton(project);

    QJsonObject refusal;
    const auto store = fbOpenStore(QStringLiteral("feedback_log"), &refusal);
    if (!store) return QJsonDocument(refusal);
    qint64 bytesAppended = 0;
    const FeedbackStore::Result r = FeedbackStore::write(
        *store, resolved, skeleton, dryRun,
        [&](const QString &in, bool created, QString *text) {
            // A new file is the skeleton with the block straight after it,
            // byte for byte what the file-backed create wrote (INV-9).
            QString full = in;
            if (!created && !full.isEmpty()) {
                if (!full.endsWith(QLatin1Char('\n'))) full += QLatin1Char('\n');
                // A blank-line separator before the appended block.
                if (!full.endsWith(QStringLiteral("\n\n")))
                    full += QLatin1Char('\n');
            }
            full += block;
            bytesAppended = (created ? skeleton + block : block).toUtf8().size();
            *text = std::move(full);
            return true;
        });
    if (!r.code.isEmpty())
        return QJsonDocument(fbStoreRefusal(r, QStringLiteral("feedback_log"),
            QStringLiteral("feedback_log: \"%1\" does not exist").arg(resolved),
            resolved, leaf));
    QJsonObject out;
    if (dryRun) out[QStringLiteral("dry_run")] = true;
    out[QStringLiteral("bytes_appended")] = bytesAppended;
    out[QStringLiteral("date")]           = date;
    out[QStringLiteral("created")]        = r.created;   // would-create on a dry run
    scrub.addTo(out);
    return c.withPath(out);
}

// The ops feedback_log takes, in one place: the dispatch and the "op must be"
// refusal both read this list.
struct FbLogOp {
    const char *name;
    QJsonDocument (*run)(const FbLogCall &);
};
static const FbLogOp kFbLogOps[] = {
    {"append_finding",  fbLogAppendFinding},
    {"assign_id",       fbLogAssignId},
    {"assign_id_batch", fbLogAssignIdBatch},   // ANTS-4671
    {"set_title",       fbLogSetTitle},
    {"reimport",        fbLogReimport},        // ANTS-4513 § 4.5
};

static QString fbLogOpNamesForRefusal() {
    QStringList quoted;
    for (const FbLogOp &o : kFbLogOps)
        quoted.append(QStringLiteral("\"%1\"").arg(QLatin1String(o.name)));
    const QString last = quoted.takeLast();
    return quoted.join(QStringLiteral(", ")) + QStringLiteral(" or ") + last;
}

// ANTS-1962 — feedback_log. ANTS-4513 — every write goes through the store
// (FeedbackStore::write, § 4.4); the text edits are FeedbackFile's, unchanged.
QJsonDocument RemoteControl::cmdFeedbackLog(const QJsonObject &req) {
    FeedbackPath fp;
    if (!resolveFeedbackPath(req, QStringLiteral("feedback_log"), fp))
        return QJsonDocument(fp.err);

    const QString op = req.value(QStringLiteral("op")).toString();
    // ANTS-4513 § 4.6 — ops that kept a file tidy or served format version 1.
    // The store made each unnecessary, so each refuses and writes nothing.
    static const QStringList kRetired = {
        QStringLiteral("compact_resolved"), QStringLiteral("compact_shipped"),
        QStringLiteral("prune_tracking"),   QStringLiteral("append_tracking"),
        QStringLiteral("migrate_v2"),       QStringLiteral("set_format_version")};
    if (kRetired.contains(op)) {
        return QJsonDocument(mcp::refusal(
            QStringLiteral("retired"),
            QStringLiteral("feedback_log: op \"%1\" is retired. The feedback "
                           "corpus now lives in the roadmap store (ANTS-4513), "
                           "which made it unnecessary.").arg(op)));
    }
    for (const FbLogOp &o : kFbLogOps) {
        if (op != QLatin1String(o.name)) continue;
        const FbLogCall call{req, fp, op,
                             req.value(QStringLiteral("dry_run")).toBool(),
                             feedbackCallerLeaf(req)};
        return o.run(call);
    }
    return QJsonDocument(mcp::refusal(
        QStringLiteral("bad_mode"),
        QStringLiteral("feedback_log: op must be %1").arg(fbLogOpNamesForRefusal())));
}

// ----- ANTS-1963 — spec_log MCP tool --------------------------------

static bool g_forceSpecWriteFail = false;
void RemoteControl::setForceSpecWriteFailForTest(bool on) {
    g_forceSpecWriteFail = on;
}

QJsonDocument RemoteControl::cmdSpecLog(const QJsonObject &req) {
    auto slErr = [](const QString &code, const QString &message) {
        return QJsonDocument(mcp::refusal(code, message));
    };

    // ANTS-6771 — the op is checked first, so a wrong op is named as such
    // rather than as an argument it would have needed.
    const QString op = req.value(QStringLiteral("op")).toString();
    // ANTS-4959 — both Status ops echo the value they started from.
    const bool statusOp = op == QStringLiteral("set_status") ||
                          op == QStringLiteral("append_status");
    if (!statusOp &&
        op != QStringLiteral("append_loop") &&
        op != QStringLiteral("append_inv")) {
        return slErr(QStringLiteral("bad_mode"),
                     QStringLiteral("spec_log: op must be \"set_status\", "
                                    "\"append_status\", \"append_loop\", or "
                                    "\"append_inv\""));
    }

    const QString id      = req.value(QStringLiteral("id")).toString();
    const QString pathArg = req.value(QStringLiteral("path")).toString();
    if (id.isEmpty() && pathArg.isEmpty()) {
        return slErr(QStringLiteral("bad_id"),
                     QStringLiteral("spec_log: pass \"id\" or \"path\""));
    }
    if (!id.isEmpty() && pathArg.isEmpty() && !isValidSpecId(id)) {
        return slErr(QStringLiteral("bad_id"),
                     QStringLiteral("spec_log: id must match <PREFIX>-NNNN "
                                    "(e.g. ANTS-1963, DOOM-0009), optionally "
                                    "with a topic suffix as invariant_check "
                                    "returns it (LOTTO-0014-http-surface), "
                                    "phase_<NN>_<topic>, or a numeric "
                                    "<NN>-<topic> (e.g. 17-emission-model)"));
    }

    // Root: caller_cwd canonical (m_main-independent, mirrors
    // changelog_log). Empty → no_project.
    const QString rootCanonical = fbCallerRoot(req);
    if (rootCanonical.isEmpty()) {
        return slErr(QStringLiteral("no_project"),
                     QStringLiteral("spec_log: project root unresolved"));
    }

    QString rel, full;
    if (!pathArg.isEmpty()) {
        // ANTS-1295 — route the path arg through PathValidation
        // (allowOutsideRoot=false; specs live in-root). A malformed or
        // root-escaping path → bad_path.
        const auto check = PathValidation::validatePath(
            pathArg, rootCanonical, QStringLiteral("spec_log"),
            QStringLiteral("path"), /*allowOutsideRoot=*/false);
        if (check.bad) return QJsonDocument(check.err);
        if (!check.resolved.isEmpty()) {
            full = check.resolved;
        } else {
            // Non-existent (validatePath leaves resolved empty); rebuild
            // the in-root absolute path so the not_found check below
            // fires with the right message.
            full = QDir::cleanPath(
                rootCanonical + QLatin1Char('/') + pathArg);
        }
        rel = pathArg;
    } else {
        const bool isPhase = id.startsWith(QStringLiteral("phase_"));
        // ANTS-2160 — specs_dir override (phase routing unchanged).
        const QString specsDir = ProjectSettings::specsDirOf(rootCanonical);
        const QString dirRel = isPhase ? QStringLiteral("docs/phases/")
                                        : specsDir + QLatin1Char('/');
        // ANTS-3356 — exact `<id>.md`, then a `<id>-*.md` glob so a
        // topic-suffixed project spec (DOOM-0009-path-tracer.md) resolves.
        rel  = resolveSpecRelForId(rootCanonical, dirRel, id);
        full = rootCanonical + QLatin1Char('/') + rel;
        // ANTS-6434 — the spec the id names may be a symlink out of the root.
        if (QFileInfo::exists(full) && !PathValidation::isInsideProject(rootCanonical, full))
            return slErr(QStringLiteral("bad_path"),
                         QStringLiteral("spec_log: %1 resolves outside the project").arg(rel));
    }

    QFileInfo fi(full);
    if (!fi.exists() || !fi.isFile()) {
        return slErr(QStringLiteral("not_found"),
                     QStringLiteral("spec_log: %1 does not exist")
                         .arg(rel));
    }

    QFile f(full);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return slErr(QStringLiteral("read_failed"),
                     QStringLiteral("spec_log: cannot open %1").arg(rel));
    }
    const QString content = QString::fromUtf8(f.readAll());
    f.close();

    SpecLog::EditResult res;
    QString followedFrom;   // ANTS-5346 — the spec whose pointer was followed
    RcScrubLog scrub;
    const auto clean = [&scrub](const QJsonValue &value) {
        QString text = value.toString();
        scrub.scrub(text);
        return text;
    };
    if (op == QStringLiteral("set_status")) {
        const QString status = clean(req.value(QStringLiteral("status")));
        if (status.isEmpty()) {
            return slErr(QStringLiteral("bad_args"),
                         QStringLiteral("spec_log: set_status requires a "
                                        "non-empty \"status\""));
        }
        // ANTS-4136 — opt in to keeping the field's continuation lines, so
        // changing one word does not delete the review history wrapped
        // underneath it. Off by default: the old behaviour stays byte-exact
        // for every existing caller.
        res = SpecLog::setStatus(
            content, status,
            req.value(QStringLiteral("preserve_body")).toBool(false));
    } else if (op == QStringLiteral("append_status")) {
        const QString text = clean(req.value(QStringLiteral("status")));
        if (text.trimmed().isEmpty()) {
            return slErr(QStringLiteral("bad_args"),
                         QStringLiteral("spec_log: append_status requires a "
                                        "non-empty \"status\" (the text to add)"));
        }
        res = SpecLog::appendStatus(content, text);
    } else if (op == QStringLiteral("append_loop")) {
        const QString label =
            req.value(QStringLiteral("loop_label")).toString();
        const QString body = clean(req.value(QStringLiteral("body")));
        // ANTS-4364 — the TABLE form. One string per column, ordered to match
        // the table's own header; the engine refuses rather than writing a
        // bullet into a table.
        QStringList loopCells;
        for (const auto cells = req.value(QStringLiteral("cells")).toArray();
             const QJsonValue &cv : cells)
            loopCells.append(clean(cv));
        if (loopCells.isEmpty() && (label.isEmpty() || body.isEmpty())) {
            return slErr(QStringLiteral("bad_args"),
                         QStringLiteral("spec_log: append_loop requires "
                                        "\"loop_label\" and \"body\" (bullet "
                                        "form) or \"cells\" (table form)"));
        }
        // ANTS-5346 — a loop-log section that only links the log's own file
        // (documentation.md § 9.1) sends the row there. One hop: the linked
        // file is not searched for a pointer of its own.
        QString logContent = content;
        const QString pointer = SpecLog::loopLogPointer(content);
        if (!pointer.isEmpty()) {
            const QString target = loopLogPath(
                rootCanonical, QFileInfo(full).absolutePath(), pointer);
            const QString targetRel = QDir(rootCanonical).relativeFilePath(target);
            if (targetRel == QStringLiteral("..") ||
                targetRel.startsWith(QStringLiteral("../")))
                return slErr(QStringLiteral("bad_path"),
                             QStringLiteral("spec_log: %1's loop log points at "
                                            "%2, outside the project. Nothing "
                                            "was written.").arg(rel, pointer));
            if (!QFileInfo(target).isFile())
                return slErr(QStringLiteral("not_found"),
                             QStringLiteral("spec_log: %1's loop log points at "
                                            "%2, which does not exist. Nothing "
                                            "was written.").arg(rel, targetRel));
            QFile lf(target);
            if (!PathValidation::openInsideProject(lf, rootCanonical, target))
                return slErr(QStringLiteral("bad_path"),
                             QStringLiteral("spec_log: %1's loop log points at "
                                            "%2, which resolves outside the "
                                            "project. Nothing was written.")
                                 .arg(rel, targetRel));
            logContent = QString::fromUtf8(lf.readAll());
            followedFrom = rel;
            rel  = targetRel;
            full = target;
        }
        res = SpecLog::appendLoop(logContent, label, body, loopCells);
    } else {  // append_inv
        const QString invId =
            req.value(QStringLiteral("inv_id")).toString();
        const QString body = clean(req.value(QStringLiteral("body")));
        static const QRegularExpression invRe(
            QStringLiteral("^INV-[0-9]+$"));
        if (!invRe.match(invId).hasMatch()) {
            return slErr(QStringLiteral("bad_args"),
                         QStringLiteral("spec_log: \"inv_id\" must match "
                                        "INV-N"));
        }
        if (body.isEmpty()) {
            return slErr(QStringLiteral("bad_args"),
                         QStringLiteral("spec_log: append_inv requires "
                                        "\"body\""));
        }
        const QString test = clean(req.value(QStringLiteral("test")));
        res = SpecLog::appendInv(content, invId, body, test);
    }

    if (!res.ok) {
        // The pure layer carries only structural codes
        // (unrecognised_format / bad_args), surfaced verbatim.
        return slErr(res.code, res.error);
    }

    const QByteArray utf8 = res.content.toUtf8();

    QJsonObject out;
    out["ok"]   = true;
    out["op"]   = op;
    if (!id.isEmpty()) out["id"] = id;
    out["path"] = rel;
    out["line"] = res.line;
    // ANTS-4114 — set_status echoes the value it replaced. A project whose
    // standard defines its own Status vocabulary otherwise learns of a wrong
    // value at its lint gate minutes later; the replaced value makes the
    // mismatch visible in the write's own envelope.
    if (statusOp) {
        out["previous_status"] = res.previousValue;
        out["new_status"]      = res.newValue;   // ANTS-6364
        if (res.inserted) out["inserted"] = true;   // ANTS-5690
    }
    // ANTS-4353/4364 — say which SHAPE was written and which DIRECTION
    // was inferred, so a caller can see which way the row went instead of
    // re-reading the file to find out.
    if (!res.rowShape.isEmpty()) out["row_shape"] = res.rowShape;
    if (!res.rowOrder.isEmpty()) out["row_order"] = res.rowOrder;
    // ANTS-5346 — `path` is the file written; this names the spec that led there.
    if (!followedFrom.isEmpty()) out["followed_from"] = followedFrom;
    scrub.addTo(out);

    // ANTS-2136 — dry_run: spec_log is section-routed (set_status rewrites
    // the Status line in place; append_loop / append_inv splice at a
    // computed section end, synthesising a heading when absent), so the
    // landing `line` and resulting size aren't knowable in advance.
    // Preview them without writing the spec (parity with roadmap_log /
    // changelog_log dry_run).
    if (req.value(QStringLiteral("dry_run")).toBool()) {
        out["dry_run"] = true;
        out["bytes"]   = static_cast<qint64>(utf8.size());
        return QJsonDocument(out);
    }

    // ANTS-3724 — capture the pre-write size so bytes_written can be the
    // ADDED-bytes delta rather than the rewritten file, matching roadmap_log
    // (ANTS-3702) and changelog_log (ANTS-3723). spec_log was the last write
    // verb on the old convention.
    const qint64 specBefore = QFileInfo(full).size();

    QSaveFile sf(full);
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Text)) {
        return slErr(QStringLiteral("write_failed"),
                     QStringLiteral("spec_log: cannot open %1 for writing")
                         .arg(rel));
    }
    bool committed = (sf.write(utf8) == utf8.size());
    if (committed) {
        if (g_forceSpecWriteFail) {
            sf.cancelWriting();
            committed = false;
        } else {
            committed = sf.commit();
        }
    }
    if (!committed) {
        return slErr(QStringLiteral("write_failed"),
                     QStringLiteral("spec_log: atomic write of %1 failed")
                         .arg(rel));
    }

    rcSetWriteBytes(out, specBefore, static_cast<qint64>(utf8.size()));
    return QJsonDocument(out);
}

namespace {

// One record's fields. `item` is the call itself on the single form and one
// element of entries[] on the batch (ANTS-7801), where every field but claim
// and rationale falls back to the call's.
ants::falsepos::LedgerEntry afEntry(const QJsonObject &item, const QJsonObject &req) {
    const auto shared = [&](const char *key) {
        const QString k = QLatin1String(key);
        return (item.contains(k) ? item.value(k) : req.value(k)).toString();
    };
    ants::falsepos::LedgerEntry e;
    e.reviewKind = shared("review_kind");
    e.lane       = shared("lane");
    e.claim      = item.value(QStringLiteral("claim")).toString();
    e.rationale  = item.value(QStringLiteral("rationale")).toString();
    e.topic      = shared("topic");
    e.loggedBy   = shared("logged_by");
    // timestamp defaults to today; buildRecord validates a present value.
    e.timestamp  = shared("timestamp");
    if (e.timestamp.isEmpty())
        e.timestamp = QDate::currentDate()
                          .toString(QStringLiteral("yyyy-MM-dd"));
    if (e.loggedBy.isEmpty())
        e.loggedBy = QStringLiteral("cc-session");
    return e;
}

// ANTS-4105 — say, on the wire, which ledger this is. A session that logged
// six tool findings here and re-ran audit_run watched all six come back: this
// file is prose-grain brief material for the AI reviewers, and the engine's
// suppressions:"auto" filters on the FINGERPRINT ledger that audit_dismiss
// writes. Both are working as designed; nothing said so, and /audit names
// this verb as the preferred route. The two are not merged — their keys
// differ (a prose claim vs a file+rule+message hash), so matching one against
// the other would be fuzzy by construction.
void afPutLedgerNotes(QJsonObject &out) {
    out["consumed_by"] = QStringLiteral(
        "review-code and check-code, plus the cold_eyes_brief and "
        "test_audit_brief verbs (ANTS-5595)");
    out["hint"] = QStringLiteral(
        "this ledger does NOT suppress audit_run findings — to dismiss a "
        "static-analysis TOOL finding so later sweeps drop it, call "
        "audit_dismiss (it writes .audit_cache/learned-fp.jsonl, which is "
        "what suppressions:\"auto\" reads)");
}

// ANTS-7801 — entries[]: N records in one call, appended in one open. Every
// entry is validated first; a bad one lands in skipped[] by its input_index
// and costs only itself. A batch that applied nothing is a refusal, as on
// audit_dismiss.
QJsonDocument afLogBatch(const QJsonObject &req, const QString &root, bool dryRun) {
    const auto refuse = [](const QString &message) {
        return QJsonDocument(mcp::refusal(QStringLiteral("bad_args"),
                                          QStringLiteral("audit_falsepos_log: ") + message));
    };
    for (const char *key : {"claim", "rationale"}) {
        if (req.contains(QLatin1String(key)))
            return refuse(QStringLiteral("`%1` belongs to one record, so it goes "
                                         "inside each entry, not beside `entries`")
                              .arg(QLatin1String(key)));
    }
    const QJsonArray entries = req.value(QStringLiteral("entries")).toArray();
    if (entries.isEmpty())
        return refuse(QStringLiteral("`entries` must be a non-empty array"));
    if (entries.size() > kMaxBatchEntries)
        return QJsonDocument(batchTooLarge(QStringLiteral("audit_falsepos_log: `entries`"),
                                           entries.size()));

    QList<QByteArray> records;
    QJsonArray applied, skipped;
    for (int i = 0; i < entries.size(); ++i) {
        const ants::falsepos::LedgerEntry e = afEntry(entries.at(i).toObject(), req);
        QByteArray record;
        QString why;
        if (!ants::falsepos::buildRecord(e, &record, &why)) {
            QJsonObject row = mcp::refusal(QStringLiteral("bad_args"),
                                           QStringLiteral("audit_falsepos_log: ") + why);
            row.remove(QStringLiteral("ok"));
            row["input_index"] = i;
            skipped.append(row);
            continue;
        }
        records.append(record);
        QJsonObject row;
        row["input_index"] = i;
        row["review_kind"] = e.reviewKind;
        row["timestamp"]   = e.timestamp;
        applied.append(row);
    }
    if (records.isEmpty()) {
        QJsonObject e = mcp::refusal(QStringLiteral("bad_args"),
            QStringLiteral("audit_falsepos_log: applied no entry — every one "
                           "was refused"));
        rcSetAllRefusedSkipped(e, skipped);
        return QJsonDocument(e);
    }
    const ants::falsepos::AppendResult r =
        ants::falsepos::appendRecords(root, records, dryRun);
    if (!r.ok)
        return QJsonDocument(mcp::refusal(r.code,
            QStringLiteral("audit_falsepos_log: ") + r.message));

    QJsonObject out;
    out["ok"]             = true;
    if (dryRun) out["dry_run"] = true;
    out["path"]           = root + QStringLiteral("/.ants_review_falsepos.jsonl");
    out["bytes_appended"] = r.bytesAppended;
    out["created"]        = r.created;
    out["applied"]        = applied;
    out["applied_count"]  = applied.size();
    out["skipped"]        = skipped;
    out["skipped_count"]  = skipped.size();
    afPutLedgerNotes(out);
    return QJsonDocument(out);
}

// ANTS-7927 — op "remove" and "replace": the record whose claim is `claim`.
QJsonDocument afRewrite(const QJsonObject &req, const QString &root, bool replace, bool dryRun) {
    const auto refuse = [](const QString &code, const QString &message) {
        return QJsonDocument(mcp::refusal(code, QStringLiteral("audit_falsepos_log: ") + message));
    };
    const QString claim = req.value(QStringLiteral("claim")).toString();
    if (claim.isEmpty())
        return refuse(QStringLiteral("bad_args"),
                      QStringLiteral("`claim` names the record, as the ledger holds it"));
    const QString kind = req.value(QStringLiteral("review_kind")).toString();
    const ants::falsepos::Change change = [&](ants::falsepos::LedgerEntry held, QByteArray *record,
                                              QString *why) {
        if (!replace) return true;   // an empty record removes the line
        const auto take = [&req](const char *key, QString *field) {
            const QJsonValue v = req.value(QLatin1String(key));
            if (v.isString()) *field = v.toString();
        };
        take("new_claim", &held.claim);
        take("rationale", &held.rationale);
        take("lane", &held.lane);
        take("topic", &held.topic);
        take("logged_by", &held.loggedBy);
        held.reviewKind = kind;
        held.timestamp = req.value(QStringLiteral("timestamp")).toString(
            QDate::currentDate().toString(QStringLiteral("yyyy-MM-dd")));
        return ants::falsepos::buildRecord(held, record, why);
    };
    const ants::falsepos::RewriteResult r =
        ants::falsepos::rewriteRecord(root, kind, claim, change, dryRun);
    if (!r.ok) return refuse(r.code, r.message);

    QJsonObject out;
    out["ok"]      = true;
    if (dryRun) out["dry_run"] = true;
    out["path"]    = root + QStringLiteral("/.ants_review_falsepos.jsonl");
    out["op"]      = replace ? QStringLiteral("replace") : QStringLiteral("remove");
    out["claim"]   = r.before.claim;
    out["line"]    = r.line;
    out["records"] = r.recordsLeft;
    // The record as it was, so a wrong removal can be appended again.
    out["before"]  = QJsonObject{{QStringLiteral("review_kind"), r.before.reviewKind},
                                 {QStringLiteral("lane"), r.before.lane},
                                 {QStringLiteral("rationale"), r.before.rationale},
                                 {QStringLiteral("topic"), r.before.topic},
                                 {QStringLiteral("timestamp"), r.before.timestamp},
                                 {QStringLiteral("logged_by"), r.before.loggedBy}};
    return QJsonDocument(out);
}

}  // namespace

// ANTS-2129 — audit_falsepos_log: append a confirmed false positive to
// <root>/.ants_review_falsepos.jsonl via the atomic O_APPEND in
// ants::falsepos::appendEntry. See docs/specs/ANTS-2129-audit-falsepos-log-mcp-write.md.
QJsonDocument RemoteControl::cmdAuditFalseposLog(const QJsonObject &req) {
    auto afErr = [](const QString &code, const QString &message) {
        return QJsonDocument(mcp::refusal(code, message));
    };

    // Root from caller_cwd alone (m_main-independent, see fbCallerRoot).
    const QString root = fbCallerRoot(req);
    if (root.isEmpty()) {
        return afErr(QStringLiteral("no_project"),
            QStringLiteral("audit_falsepos_log: caller_cwd does not resolve "
                           "to an existing project directory"));
    }

    // ANTS-2227 — dry_run: validate + build the record + decide create/append,
    // return the would-be result without the O_APPEND write.
    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();
    // ANTS-7927 — take back, or restate, a record whose code has gone.
    const QString op = req.contains(QStringLiteral("op"))
        ? req.value(QStringLiteral("op")).toString()
        : QStringLiteral("append");
    if (op == QLatin1String("remove") || op == QLatin1String("replace")) {
        for (const char *key : op == QLatin1String("remove")
                 ? QList<const char *>{"entries", "rationale", "new_claim"}
                 : QList<const char *>{"entries"})
            if (req.contains(QLatin1String(key)))
                return afErr(QStringLiteral("bad_op_combo"),
                    QStringLiteral("audit_falsepos_log: `%1` does not belong to op \"%2\"")
                        .arg(QLatin1String(key), op));
        return afRewrite(req, root, op == QLatin1String("replace"), dryRun);
    }
    if (op != QLatin1String("append"))
        return afErr(QStringLiteral("bad_mode"),
            QStringLiteral("audit_falsepos_log: op must be \"append\", \"remove\" or \"replace\""));
    if (req.contains(QStringLiteral("entries")))
        return afLogBatch(req, root, dryRun);
    const ants::falsepos::LedgerEntry e = afEntry(req, req);
    const ants::falsepos::AppendResult r =
        ants::falsepos::appendEntry(root, e, dryRun);
    if (!r.ok) {
        return afErr(r.code,
            QStringLiteral("audit_falsepos_log: ") + r.message);
    }

    QJsonObject out;
    out["ok"]             = true;
    if (dryRun) out["dry_run"] = true;
    out["path"]           =
        root + QStringLiteral("/.ants_review_falsepos.jsonl");
    out["bytes_appended"] = r.bytesAppended;
    out["created"]        = r.created;
    out["timestamp"]      = r.timestamp;
    out["review_kind"]    = e.reviewKind;
    afPutLedgerNotes(out);
    return QJsonDocument(out);
}

// ANTS-1713 — audit_dismiss: record a learned-false-positive verdict into
// <root>/.audit_cache/learned-fp.jsonl from a Claude Code session. Deferred
// v2 of ANTS-1708, which shipped the ledger + the GUI recording path but no
// MCP write side — so only the Audit dialog could teach the ledger, and a
// session that had just reasoned a finding to be a false positive had no way
// to say so. Both audit_run (ANTS-1820) and the dialog read this ledger, so
// one dismissal suppresses the finding on every later sweep.
//
// Distinct from audit_falsepos_log above: that is the PROSE ledger the
// review skills read (.ants_review_falsepos.jsonl, claim + rationale); this
// is the FINGERPRINT ledger the audit engine filters on.
namespace {

struct AdParsed {
    ants::auditfp::RecordRequest request;
    bool computed = false;
    QString message;   // the finding looked up in the last run, for the reply
};

// ANTS-7923 — the last audit_run's findings, read once, on the first look.
class AdLastRun {
public:
    explicit AdLastRun(const QString &root) : m_root(root) {}

    QJsonArray findings() {
        if (!m_loaded) {
            const QJsonObject run = AuditCache::loadManifest(m_root).lastRun;
            m_findings = AuditCache::loadFindingsSidecar(
                m_root, run.value(QStringLiteral("findings_file")).toString());
            m_loaded = true;
        }
        return m_findings;
    }

    // The one finding `rule` names in `file` (at `line`, when not 0), as the
    // run recorded it. `rule` is the finding's own rule, its tool, or the id a
    // line-based tool writes in brackets after its message. Empty with *error
    // set when none or several match.
    QJsonObject find(const QString &rule, const QString &file, int line, QString *error) {
        const QDir root(m_root);
        const auto relative = [&root](const QString &path) {
            return QDir::cleanPath(QDir::isAbsolutePath(path) ? root.relativeFilePath(path) : path);
        };
        QMap<QString, QJsonObject> byFingerprint;   // one finding may repeat on many lines
        const QJsonArray all = findings();
        for (const QJsonValue v : all) {
            const QJsonObject f = v.toObject();
            const QString message = f.value(QStringLiteral("message")).toString();
            if (f.value(QStringLiteral("rule")).toString() != rule
                && f.value(QStringLiteral("tool")).toString() != rule
                && !message.contains(QLatin1Char('[') + rule + QLatin1Char(']')))
                continue;
            if (relative(f.value(QStringLiteral("file")).toString()) != relative(file)) continue;
            if (line > 0 && f.value(QStringLiteral("line")).toInt() != line) continue;
            byFingerprint.insert(f.value(QStringLiteral("fp")).toString(), f);
        }
        byFingerprint.remove(QString());
        if (byFingerprint.size() == 1) return byFingerprint.first();
        const QString where = line > 0 ? QStringLiteral("%1:%2").arg(file).arg(line) : file;
        if (byFingerprint.isEmpty()) {
            *error = QStringLiteral("audit_dismiss: the last audit_run recorded no \"%1\" finding "
                                    "in %2; pass `message` as the tool wrote it")
                         .arg(rule, where);
            return {};
        }
        QStringList rows;
        for (const QJsonObject &f : std::as_const(byFingerprint))
            rows << QStringLiteral("line %1: %2").arg(f.value(QStringLiteral("line")).toInt())
                        .arg(f.value(QStringLiteral("message")).toString().left(160));
        *error = QStringLiteral("audit_dismiss: the last audit_run recorded %1 different \"%2\" "
                                "findings in %3; pass `line` or `message` for one of: %4")
                     .arg(byFingerprint.size()).arg(rule, where, rows.mid(0, 5).join(QStringLiteral(" | ")));
        return {};
    }

    // ANTS-7976 — the code at each place the finding `fingerprint` was
    // reported, or only at `line` when not 0: as the last run read it, else
    // as `file` holds it now. Empty when that is not known for every place.
    QStringList contexts(const QString &fingerprint, const QString &file, int line) {
        QStringList out;
        const QJsonArray all = findings();
        for (const QJsonValue v : all) {
            const QJsonObject f = v.toObject();
            if (f.value(QStringLiteral("fp")).toString() != fingerprint) continue;
            if (line > 0 && f.value(QStringLiteral("line")).toInt() != line) continue;
            const QString context = f.value(QStringLiteral("ctx")).toString();
            if (context.isEmpty()) {
                out.clear();
                break;
            }
            if (!out.contains(context)) out << context;
        }
        if (!out.isEmpty()) return out;
        const QString now = ants::auditfp::Ledger(m_root).contextAt(file, line);
        return now.isEmpty() ? QStringList{} : QStringList{now};
    }

private:
    QString m_root;
    bool m_loaded = false;
    QJsonArray m_findings;
};

// One finding's arguments. `item` is the call itself on the single form and
// one element of entries[] on the batch, where `rule`, `reason` and
// `replace_reason` fall back to the call's. Returns the bad_args message, or
// an empty string on success. `revoke` is the call's op: it needs no rule
// beside a fingerprint, since the ledger holds the rule.
QString adParse(const QJsonObject &item, const QJsonObject &req, bool revoke,
                AdLastRun &lastRun, AdParsed *out) {
    const auto shared = [&](const QString &key) {
        return item.contains(key) ? item.value(key) : req.value(key);
    };

    QString rule = shared(QStringLiteral("rule")).toString().trimmed();
    QString fingerprint =
        item.value(QStringLiteral("fingerprint")).toString().trimmed();
    if (rule.isEmpty() && (!revoke || fingerprint.isEmpty())) {
        return QStringLiteral("audit_dismiss: `rule` is required (the audit "
                              "check id the finding came from)");
    }

    // Two input shapes: a caller-supplied fingerprint, or (file, message)
    // from which the server computes it. Computing server-side is the
    // preferred form — it guarantees the same hash the engine will look up.
    static const QRegularExpression rxFp(QStringLiteral("^[0-9a-f]{16}$"));
    const QString file = item.value(QStringLiteral("file")).toString();
    const int line = item.value(QStringLiteral("line")).toInt();
    if (!fingerprint.isEmpty()) {
        if (!rxFp.match(fingerprint).hasMatch()) {
            return QStringLiteral("audit_dismiss: `fingerprint` must be 16 "
                                  "lowercase hex chars (got \"%1\")")
                .arg(fingerprint);
        }
    } else {
        const QString message =
            item.value(QStringLiteral("message")).toString();
        if (file.isEmpty()) {
            return QStringLiteral("audit_dismiss: pass either `fingerprint`, "
                                  "or `file` with `message` so the server "
                                  "can compute it, or `file` alone for a finding "
                                  "of the last audit_run");
        }
        if (message.isEmpty()) {
            QString error;
            const QJsonObject found = lastRun.find(rule, file, line, &error);
            if (found.isEmpty()) return error;
            fingerprint  = found.value(QStringLiteral("fp")).toString();
            rule         = found.value(QStringLiteral("rule")).toString();
            out->message = found.value(QStringLiteral("message")).toString();
        } else {
            fingerprint = ants::auditfp::computeFingerprint(file, rule, message);
        }
        out->computed = true;
    }

    if (!revoke)
        out->request.entry.contexts = lastRun.contexts(fingerprint, file, line);
    out->request.entry.fingerprint = std::move(fingerprint);
    out->request.entry.rule        = rule;
    out->request.entry.reason      = shared(QStringLiteral("reason")).toString();
    out->request.revoke        = revoke;
    out->request.replaceReason =
        shared(QStringLiteral("replace_reason")).toBool();
    if (revoke && out->request.replaceReason) {
        return QStringLiteral("audit_dismiss: `replace_reason` belongs to "
                              "op \"dismiss\"");
    }
    if (out->request.replaceReason
        && out->request.entry.reason.trimmed().isEmpty()) {
        return QStringLiteral("audit_dismiss: `replace_reason` needs a "
                              "non-empty `reason` to replace the stored one "
                              "with");
    }
    return {};
}

// What one finding's reply says, on both forms. `reason` and `timestamp` are
// what the ledger holds, which is not what the caller sent when nothing was
// written; `not_recorded` has neither.
QJsonObject adResultFields(const AdParsed &parsed,
                           const ants::auditfp::RecordResult &result) {
    using ants::auditfp::RecordOutcome;
    QJsonObject o;
    o["fingerprint"] = result.entry.fingerprint;
    // True when the server derived the fingerprint from (file, rule, message)
    // rather than taking the caller's — lets a caller confirm the hash it
    // will need if it wants to reference the entry later.
    o["computed"]    = parsed.computed;
    if (!parsed.message.isEmpty()) o["message"] = parsed.message;   // ANTS-7923
    if (result.outcome == RecordOutcome::NotRecorded) {
        o["outcome"] = QStringLiteral("not_recorded");
        o["hint"] = QStringLiteral("no dismissal in force has this fingerprint, "
                                   "so nothing was written; send rule, file and "
                                   "message as they were dismissed");
        return o;
    }
    o["rule"]        = result.entry.rule;
    o["reason"]      = result.entry.reason;
    o["timestamp"]   = result.entry.timestamp;
    const bool lapses = !result.entry.contexts.isEmpty();
    if (!parsed.request.revoke) o["lapses_on_change"] = lapses;   // ANTS-7976
    const bool keptReason = !parsed.request.entry.reason.isEmpty()
        && parsed.request.entry.reason != result.entry.reason;
    const QString keptReasonHint = QStringLiteral(
        "the stored reason was kept; pass replace_reason:true to replace it");
    switch (result.outcome) {
    case RecordOutcome::Recorded:
        o["outcome"] = QStringLiteral("recorded");
        if (!lapses)
            o["hint"] = QStringLiteral("this stays hidden even if the code changes: the last "
                                       "audit_run does not say which code it was reported on. "
                                       "To have it lapse then, revoke it and dismiss it again "
                                       "with `file` and `line`");
        else if (keptReason)
            o["hint"] = keptReasonHint;
        break;
    case RecordOutcome::AlreadyRecorded:
        o["outcome"] = QStringLiteral("already_recorded");
        if (keptReason)
            o["hint"] = keptReasonHint;
        else if (lapses && parsed.request.entry.contexts.isEmpty())
            o["hint"] = QStringLiteral("only the places dismissed before stay hidden: the last "
                                       "audit_run does not say where this was reported. If it "
                                       "is reported again, dismiss it with `file` and `line`");
        break;
    case RecordOutcome::ReasonReplaced:
        o["outcome"] = QStringLiteral("reason_replaced");
        break;
    case RecordOutcome::Revoked:
        o["outcome"] = QStringLiteral("revoked");
        break;
    case RecordOutcome::NotRecorded:
        break;  // returned above
    }
    return o;
}

// The Audit dialog hides a finding by .audit_suppress as well as by the ledger.
// This verb does not edit that file, so a reply that revoked something says
// what it did not lift. Empty when the file is absent or empty.
QString adDialogStillHidesHint(const QString &root) {
    if (QFileInfo(root + QStringLiteral("/.audit_suppress")).size() <= 0) return {};
    return QStringLiteral("a finding suppressed in the Audit dialog stays hidden "
                          "there until its code changes or its entry is removed "
                          "from .audit_suppress; "
                          "audit_run does not read that file");
}

QJsonObject adWriteFailed(const QString &path) {
    return mcp::refusal(QStringLiteral("write_failed"),
        QStringLiteral("audit_dismiss: could not append to %1").arg(path));
}

// ANTS-6363 — path_glob + line_regex: one .audit_allowlist.json entry that
// hides a class of findings, in files added later too.
QJsonObject adAllowClass(const QJsonObject &req, const QString &root, bool revoke, bool dryRun) {
    const auto refuse = [](const char *code, const QString &why) {
        return mcp::refusal(QLatin1String(code), QStringLiteral("audit_dismiss: ") + why);
    };
    const QString path = root + QStringLiteral("/.audit_allowlist.json");
    if (revoke)
        return refuse("bad_op_combo", QStringLiteral("op \"revoke\" lifts one finding's dismissal; "
                                                     "to lift a class, remove its entry from %1").arg(path));
    for (const char *key : {"fingerprint", "file", "message", "line", "entries", "replace_reason"}) {
        if (req.contains(QLatin1String(key)))
            return refuse("bad_args", QStringLiteral("`%1` does not go with `path_glob` and "
                                                     "`line_regex`, which name a class of findings")
                                          .arg(QLatin1String(key)));
    }
    QMap<QString, QString> given;
    for (const char *key : {"rule", "path_glob", "line_regex", "reason"}) {
        const QString value = req.value(QLatin1String(key)).toString();
        if (value.trimmed().isEmpty())
            return refuse("bad_args", QStringLiteral("a class of findings needs a non-empty `%1`; "
                                                     "`rule`, `path_glob`, `line_regex` and "
                                                     "`reason` are all required")
                                          .arg(QLatin1String(key)));
        given[QLatin1String(key)] = value;
    }
    const QString rule = given.value("rule").trimmed();
    const QString glob = given.value("path_glob");
    const QString regex = given.value("line_regex");

    using AuditEngine::AllowlistAdd;
    const AllowlistAdd added = AuditEngine::addAllowlistEntry(path, rule, glob, regex,
                                                              given.value("reason"), dryRun);
    switch (added) {
    case AllowlistAdd::BadPattern:
        return refuse("bad_args", QStringLiteral("`line_regex` does not compile, or could take "
                                                 "exponential time: %1").arg(regex));
    case AllowlistAdd::Unreadable:
        return refuse("read_failed", QStringLiteral("%1 is not a readable allowlist, so it was "
                                                    "left alone").arg(path));
    case AllowlistAdd::WriteFailed:
        return refuse("write_failed", QStringLiteral("could not write %1; another writer may "
                                                     "hold it").arg(path));
    case AllowlistAdd::Added:
    case AllowlistAdd::AlreadyThere:
        break;
    }

    QJsonObject out{{"ok", true}, {"path", path}, {"rule", rule}, {"path_glob", glob},
                    {"line_regex", regex},
                    {"outcome", added == AllowlistAdd::Added ? QStringLiteral("recorded")
                                                             : QStringLiteral("already_recorded")}};
    if (dryRun) out["dry_run"] = true;
    const QList<AuditEngine::AllowlistEntry> one{
        {rule, AuditEngine::globToRegex(glob),
         QRegularExpression(AuditEngine::hardenUserRegex(regex)), QString()}};
    const QList<AuditEngine::AllowlistEntry> anyMessage{
        {rule, one.first().pathRegex, QRegularExpression(QString()), QString()}};
    int covers = 0;
    int cutShort = 0;   // may match in the part of the message the run did not keep
    const QJsonArray last = AdLastRun(root).findings();
    for (const QJsonValue v : last) {
        const QJsonObject f = v.toObject();
        const QString file = f.value("file").toString();
        const QString message = f.value("message").toString();
        if (AuditEngine::allowlisted(one, f.value("rule").toString(), file, message))
            ++covers;
        else if (message.endsWith(QStringLiteral("…"))
                 && AuditEngine::allowlisted(anyMessage, f.value("rule").toString(), file, message))
            ++cutShort;
    }
    out["covers_last_run"] = covers;
    if (cutShort > 0) {
        out["cut_short"] = cutShort;
        out["hint"] = QStringLiteral("`cut_short` findings of the last audit_run were kept with "
                                     "a shortened message, so the entry may cover them too");
    } else if (covers == 0 && !last.isEmpty() && added == AllowlistAdd::Added)
        out["hint"] = QStringLiteral("the last audit_run reported nothing this covers; check that "
                                     "`rule` and `path_glob` are spelled as audit_run reports them");
    return out;
}

// ANTS-5603 — entries[]: N findings in one lock, one read and one write. A bad
// entry lands in skipped[] and costs only itself; a batch that applied nothing
// is a refusal, as on feedback_log's assign_id_batch. The skipped rows differ:
// here (and on audit_falsepos_log) a row drops the refusal's `ok`, while
// assign_id_batch rows keep ok:false.
QJsonObject adRecordBatch(const QJsonObject &req, const QString &root,
                          const QString &path, bool revoke, bool dryRun) {
    for (const char *key : {"fingerprint", "file", "message", "line"}) {
        if (req.contains(QLatin1String(key))) {
            return mcp::refusal(QStringLiteral("bad_args"),
                QStringLiteral("audit_dismiss: `%1` names one finding, so it "
                               "goes inside each entry, not beside `entries`")
                    .arg(QLatin1String(key)));
        }
    }
    const QJsonArray entries = req.value(QStringLiteral("entries")).toArray();
    if (entries.isEmpty()) {
        return mcp::refusal(QStringLiteral("bad_args"),
            QStringLiteral("audit_dismiss: `entries` must be a non-empty array"));
    }
    if (entries.size() > kMaxBatchEntries)
        return batchTooLarge(QStringLiteral("audit_dismiss: `entries`"), entries.size());

    AdLastRun lastRun(root);
    QList<AdParsed> parsed;
    QList<int> indexes;
    QJsonArray skipped;
    for (int i = 0; i < entries.size(); ++i) {
        AdParsed p;
        const QJsonObject item = entries.at(i).toObject();
        const QString error = item.contains(QStringLiteral("op"))
            ? QStringLiteral("audit_dismiss: `op` goes beside `entries`, not "
                             "inside one; it applies to the whole call")
            : adParse(item, req, revoke, lastRun, &p);
        if (!error.isEmpty()) {
            QJsonObject row = mcp::refusal(QStringLiteral("bad_args"), error);
            row.remove(QStringLiteral("ok"));
            row["index"] = i;
            skipped.append(row);
            continue;
        }
        parsed.append(p);
        indexes.append(i);
    }
    if (parsed.isEmpty()) {
        QJsonObject e = mcp::refusal(QStringLiteral("bad_args"),
            QStringLiteral("audit_dismiss: applied no entry — every one was "
                           "refused"));
        rcSetAllRefusedSkipped(e, skipped);
        return e;
    }

    QList<ants::auditfp::RecordRequest> requests;
    for (const AdParsed &p : parsed) requests.append(p.request);
    const auto results = ants::auditfp::recordEntries(root, requests, dryRun);
    if (!results) return adWriteFailed(path);

    QJsonArray applied;
    bool changed = false;
    bool revoked = false;
    for (qsizetype i = 0; i < results->size(); ++i) {
        QJsonObject row = adResultFields(parsed.at(i), results->at(i));
        row["index"] = indexes.at(i);
        applied.append(row);
        const ants::auditfp::RecordOutcome outcome = results->at(i).outcome;
        changed = changed
            || (outcome != ants::auditfp::RecordOutcome::AlreadyRecorded
                && outcome != ants::auditfp::RecordOutcome::NotRecorded);
        revoked = revoked || outcome == ants::auditfp::RecordOutcome::Revoked;
    }

    QJsonObject out;
    out["ok"]            = true;
    if (dryRun) out["dry_run"] = true;
    out["path"]          = path;
    out["applied"]       = applied;
    out["applied_count"] = applied.size();
    out["skipped"]       = skipped;
    out["skipped_count"] = skipped.size();
    out["changed"]       = changed;
    if (const QString hint = revoked ? adDialogStillHidesHint(root) : QString();
        !hint.isEmpty())
        out["hint"] = hint;
    return out;
}

}  // namespace

QJsonDocument RemoteControl::cmdAuditDismiss(const QJsonObject &req) {
    // caller_cwd is Required by contract, so the canonical path is all we
    // need (no tab fallback).
    const QString root = fbCallerRoot(req);
    if (root.isEmpty()) {
        return QJsonDocument(mcp::refusal(QStringLiteral("no_project"),
            QStringLiteral("audit_dismiss: caller_cwd does not resolve to "
                           "an existing project directory")));
    }

    const QString path =
        AuditCacheDir::path(root) + QStringLiteral("/learned-fp.jsonl");
    // dry_run: validate + compute + report the would-be record without the
    // append (ANTS-2227's convention on the sibling write verbs).
    const bool dryRun = req.value(QStringLiteral("dry_run")).toBool();

    // ANTS-5410 — op "revoke" lifts a dismissal that proved wrong.
    // A present `op` that is not a string reads as "", which is no op.
    const QString op = req.contains(QStringLiteral("op"))
        ? req.value(QStringLiteral("op")).toString()
        : QStringLiteral("dismiss");
    const bool revoke = op == QLatin1String("revoke");
    if (!revoke && op != QLatin1String("dismiss")) {
        return QJsonDocument(mcp::refusal(QStringLiteral("bad_mode"),
            QStringLiteral("audit_dismiss: op must be \"dismiss\" or \"revoke\"")));
    }
    if (revoke && req.value(QStringLiteral("replace_reason")).toBool()) {
        return QJsonDocument(mcp::refusal(QStringLiteral("bad_op_combo"),
            QStringLiteral("audit_dismiss: `replace_reason` belongs to op "
                           "\"dismiss\"")));
    }
    // loadEntries reads an unreadable ledger as an empty one, which would answer
    // not_recorded while the dismissal still stands.
    if (revoke && QFileInfo::exists(path) && !QFile(path).open(QIODevice::ReadOnly)) {
        return QJsonDocument(mcp::refusal(QStringLiteral("read_failed"),
            QStringLiteral("audit_dismiss: could not read %1").arg(path)));
    }

    if (req.contains(QStringLiteral("path_glob")) || req.contains(QStringLiteral("line_regex")))
        return QJsonDocument(adAllowClass(req, root, revoke, dryRun));
    if (req.contains(QStringLiteral("entries")))
        return QJsonDocument(adRecordBatch(req, root, path, revoke, dryRun));

    AdParsed parsed;
    AdLastRun lastRun(root);
    const QString error = adParse(req, req, revoke, lastRun, &parsed);
    if (!error.isEmpty())
        return QJsonDocument(mcp::refusal(QStringLiteral("bad_args"), error));

    const auto results =
        ants::auditfp::recordEntries(root, {parsed.request}, dryRun);
    if (!results) return QJsonDocument(adWriteFailed(path));

    QJsonObject out = adResultFields(parsed, results->first());
    out["ok"]   = true;
    if (dryRun) out["dry_run"] = true;
    out["path"] = path;
    if (results->first().outcome == ants::auditfp::RecordOutcome::Revoked) {
        if (const QString hint = adDialogStillHidesHint(root); !hint.isEmpty())
            out["hint"] = hint;
    }
    return QJsonDocument(out);
}

