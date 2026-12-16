// ANTS-3833 TU 1/29 — Shared helpers. The dispatcher and the --remote socket
// are GUI-side, at the head of TU 2 (ANTS-4932 § 2.2).
//
// ANTS-4125 — add an include only when THIS TU names the symbol; a verb body
// that lives in a sibling takes its header with it.
#include <limits>
#include "remotecontrol.h"
#include "readregion.h"   // ANTS-4700 — shared clipToBytes
#include "gitrepo.h"      // ANTS-6187 — rcGitDirOf's body
#include "remotecontrol_internal.h"  // ANTS-3833 — shared rcdetail helpers
#include "localsockethub.h"  // ANTS-5144 — one listener per path, shared
#include "mcpspill.h"        // ANTS-2094 — read_spill
#include "mcpprojection.h"
#include "pathvalidation.h"     // ANTS-6434 — changelog containment
#include "projectsettings.h"    // ANTS-2160 — .ants/project.json overrides
#include "projectlayoutengine.h"  // ANTS-7271 — kRoadmapCandidates
#include "resolvedroot.h"
#include "utf8cut.h"         // ANTS-6905 — surrogate-safe QString cuts
#include "roadmapparse.h"
#include "roadmapindex.h"
#include "roadmapfoldin.h"   // ANTS-6876 — rlIdCounter's corpus floor
#include "markdownscan.h"    // ANTS-4404 — fence extents, shared with the walk
#include "wrapmatch.h"   // ANTS-4550 — the wrapped-match rule
#include "verifyengine.h"
#include "verifytrust.h"
#include "debuglog.h"
#include "secureio.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QTimeZone>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QDate>
#include <QSaveFile>
#include <algorithm>
#include <QHash>
#include <QJsonArray>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QRegularExpression>
#include <QCollator>
#include <QLocale>
#include <QSet>
#include <QStandardPaths>
#include <QThread>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <QCryptographicHash>
#include <QScopeGuard>
#include <QPointer>
#include <QTimer>
#include <cmath>     // ANTS-5158 — std::lround

// safeToUnlinkLocalSocket lives in secureio.h (ANTS-1132), shared with the
// Claude hook and MCP server start paths.

using namespace rcdetail;  // ANTS-3833

namespace rcdetail {
// ANTS-4447 — the directories a resolver may probe, nearest first, ending
// at the closest ancestor holding a `.git`.
//
// The walk used to test `.git` AFTER probing each level, which bounds it
// only when a repo actually exists. With no `.git` anywhere above, the loop
// ran toward the filesystem root probing every ancestor, so a caller whose
// caller_cwd was a non-git directory could resolve — and, on a write verb,
// APPEND — into an unrelated ancestor project's roadmap. No repo means no
// project boundary, so there is nothing safe to walk and only the caller's
// own directory is probed.
static QStringList repoBoundedAncestors(const QString &canonicalRoot) {
    if (canonicalRoot.isEmpty()) return {};
    QStringList chain;
    QString dir = canonicalRoot;
    for (int depth = 0; depth < 64 && !dir.isEmpty(); ++depth) {
        chain << dir;
        if (QFileInfo::exists(dir + QStringLiteral("/.git")))
            return chain;                    // repo root reached — bounded
        const QString parent = QFileInfo(dir).path();
        if (parent == dir) break;            // filesystem root, still no repo
        dir = parent;
    }
    return { canonicalRoot };                // unbounded — do not leave home
}

// ANTS-3350 — find a project file from the project root or any subfolder,
// nearest first, never past the repo boundary (ANTS-4447). ANTS-5667 — each
// folder is probed through its `repo_root`, so an outer folder holding its
// clone one level down reads the clone's file. The roadmap and changelog
// finders share this walk (ANTS-6231). *ownerDir gets the folder probed.
template <typename Probe>
static QString findUpToRepo(const QString &canonicalRoot, Probe probeDir,
                            QString *ownerDir = nullptr) {
    for (const QString &dir : repoBoundedAncestors(canonicalRoot)) {
        const QString repo = ProjectSettings::repoRootOf(dir);
        const QString hit = probeDir(repo);
        if (!hit.isEmpty()) {
            if (ownerDir)
                *ownerDir = repo;
            return hit;
        }
    }
    return {};
}

// ANTS-1459 — shared path list for ROADMAP.md discovery under a
// project root. roadmap_query and roadmap_log both call this helper
// so we don't duplicate the path-widening list (and so neither
// function body trips the per-function-size regression guard in
// tests/features/mcp_roadmap_unrecognised_format/).
//
// Common subdirs probed:
//   ./, docs/, docs/private/, docs/internal/, .github/
// Surfaced by a RetroArch CC session 2026-05-17 where the project
// kept its roadmap at docs/private/ROADMAP.md and the prior
// "repo-root only" search returned no_roadmap_loaded.
QString findRoadmapUnder(const QString &canonicalRoot, QString *ownerDir) {
    if (ownerDir)
        ownerDir->clear();
    if (canonicalRoot.isEmpty()) return {};
    // Single-directory probe: .ants/project.json roadmap override (ANTS-2160)
    // then project_layout's candidate list under `dir` (ANTS-7271).
    auto probeDir = [](const QString &dir) -> QString {
        if (const auto rm = ProjectSettings::load(dir).roadmap) {
            const QString c = dir + QLatin1Char('/') + *rm;
            if (QFileInfo(c).isFile()) return c;
        }
        for (const QString &n : ProjectLayoutEngine::kRoadmapCandidates) {
            const QString rel = ProjectLayoutEngine::caseInsensitiveResolve(dir, n);
            if (!rel.isEmpty() && QFileInfo(dir + QLatin1Char('/') + rel).isFile())
                return dir + QLatin1Char('/') + rel;
        }
        return {};
    };
    // ANTS-4882 — *ownerDir is the project root the roadmap was resolved under,
    // and the store keys a project on exactly that. It is NOT the roadmap
    // file's own directory: the candidate list also matches docs/ and .github/.
    return findUpToRepo(canonicalRoot, probeDir, ownerDir);
}

RlRoadmapFile rlLocateRoadmap(const QString &callerRaw) {
    RlRoadmapFile r;
    r.callerCanonical = QFileInfo(callerRaw).canonicalFilePath();
    if (r.callerCanonical.isEmpty()) {
        r.code  = QStringLiteral("no_roadmap");
        r.error = QStringLiteral("roadmap_log: caller_cwd \"%1\" does not "
                                 "canonicalise to an existing directory").arg(callerRaw);
        return r;
    }
    r.roadmapPath = findRoadmapUnder(r.callerCanonical, &r.projectRootDir);
    if (r.roadmapPath.isEmpty()) {
        r.code  = QStringLiteral("no_roadmap");
        r.error = QStringLiteral("roadmap_log: no ROADMAP.md under \"%1\"")
                      .arg(r.callerCanonical);
        return r;
    }
    QFile rf(r.roadmapPath);
    if (!rf.open(QIODevice::ReadOnly | QIODevice::Text)) {
        r.code  = QStringLiteral("roadmap_read_failed");
        r.error = QStringLiteral("roadmap_log: could not read \"%1\"").arg(r.roadmapPath);
        return r;
    }
    r.markdown = QString::fromUtf8(rf.readAll());
    return r;
}

QString rcGitDirOf(const QString &dotGit) { return GitRepo::gitDirOf(dotGit); }   // ANTS-6187

// ANTS-4887 — a git WORKTREE of a registered project. The store keys a project
// on the main checkout's path, so a worktree is a different path with no row:
// every roadmap verb fell through to the markdown path, and ROADMAP.md there is
// generated output. A dry-run flip returned ok:true with write_path "patch" —
// the write would edit the worktree's own file, the store would not record it,
// and the next render from the main checkout would erase it. Reported by a
// session using the roadmap as the ONLY coordination state between two parallel
// sessions, where a claim written that way is invisible and then silently lost.
//
// No subprocess: git encodes this in the tree. A worktree's `.git` is a FILE
// reading `gitdir: <main>/.git/worktrees/<name>`, so dropping the last two
// components gives the main checkout's `.git` and its parent is the root.
// `git rev-parse --git-common-dir` answers the same question and costs a
// process on a path several read verbs take.
//
// rcLinkedMainCheckout is empty unless every step holds: a `.git` FILE, a
// parsable gitdir, and a `/worktrees/<name>` tail whose `gitdir` file names
// this `.git` back. rcMainCheckoutOf also needs the main checkout to hold a
// roadmap, and returns `dir` otherwise. So a non-worktree, and a worktree
// whose main checkout is gone, behave exactly as before.
QString rcLinkedMainCheckout(const QString &dir) {
    const QString dotGit = dir + QStringLiteral("/.git");
    if (!QFileInfo(dotGit).isFile())
        return {};                        // ordinary checkout, or no repo
    const QString gitDir = rcGitDirOf(dotGit);
    if (gitDir.isEmpty())
        return {};
    const QFileInfo wt(gitDir);
    // <main>/.git/worktrees/<name> — the parent's own parent is <main>/.git.
    if (wt.dir().dirName() != QStringLiteral("worktrees"))
        return {};
    // ANTS-6643 — git writes the worktree's own `.git` path back into
    // <gitDir>/gitdir. Without that match, a `.git` file unpacked from an
    // archive could claim any project and key this folder's writes to it.
    QFile back(gitDir + QStringLiteral("/gitdir"));
    if (!back.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};
    const QString backRef = QFileInfo(QDir(gitDir).absoluteFilePath(
        QString::fromUtf8(back.readLine()).trimmed())).canonicalFilePath();
    if (backRef.isEmpty() || backRef != QFileInfo(dotGit).canonicalFilePath())
        return {};
    QDir common = wt.dir();               // .../.git/worktrees
    if (!common.cdUp())                   // .../.git
        return {};
    const QString mainRoot =
        QFileInfo(common.absolutePath()).dir().absolutePath();
    return QFileInfo(mainRoot).canonicalFilePath();
}

static QString rcMainCheckoutOf(const QString &dir) {
    QString canonical = rcLinkedMainCheckout(dir);   // not const: returned by move
    // Only when the main checkout is really the project: without this a
    // worktree of a repository that holds no roadmap would be redirected to a
    // root that answers nothing.
    if (canonical.isEmpty() || findRoadmapUnder(canonical).isEmpty())
        return dir;
    return canonical;
}

QString rcWorktreeMainCheckout(const QString &path) {
    if (path.isEmpty())
        return {};
    QString owner;
    findRoadmapUnder(path, &owner);
    const QString root = owner.isEmpty() ? path : owner;
    const QString main = rcMainCheckoutOf(root);
    return main == root ? QString() : main;
}

// ANTS-4884 — the project root a path belongs to. The store keys a project on
// its canonical ROOT, and every verb hands the dispatchers its caller_cwd,
// which is at or below that root: from a subdirectory the lookup matched no row
// and the dispatcher read "not migrated", taking the markdown path against a
// file the store renders.
//
// Returns `path` unchanged when nothing at or above it holds a roadmap, so a
// caller outside any project behaves exactly as before — the resolution can
// only turn a miss into a hit.
QString rcProjectRootFor(const QString &path) {
    if (path.isEmpty())
        return path;
    QString owner;
    findRoadmapUnder(path, &owner);
    const QString root = owner.isEmpty() ? path : owner;
    return rcMainCheckoutOf(root);
}

// ANTS-1548 — CHANGELOG.md resolver, same shape as findRoadmapUnder.
QString findChangelogUnder(const QString &canonicalRoot) {
    if (canonicalRoot.isEmpty()) return {};
    // ANTS-6434 — a candidate counts only when it resolves inside the folder it
    // was found in: a cloned repository's CHANGELOG.md can be a symlink to any
    // file, and the writers rewrite through it. The project.json override is
    // already held inside the root by ProjectSettings::load.
    auto probeDir = [](const QString &dir) -> QString {
        const auto inside = [&dir](const QString &c) {
            return PathValidation::isInsideProject(dir, c);
        };
        // ANTS-2160 — .ants/project.json changelog override.
        if (const auto cl = ProjectSettings::load(dir).changelog) {
            const QString c = dir + QLatin1Char('/') + *cl;
            if (QFileInfo(c).isFile()) return c;
        }
        static const QStringList kCandidates = {
            QStringLiteral("CHANGELOG.md"),
            QStringLiteral("changelog.md"),
            QStringLiteral("Changelog.md"),
            QStringLiteral("docs/CHANGELOG.md"),
            QStringLiteral("docs/changelog.md"),
        };
        for (const QString &n : kCandidates) {
            const QString c = dir + QLatin1Char('/') + n;
            if (QFileInfo::exists(c) && inside(c)) return c;
        }
        return {};
    };
    return findUpToRepo(canonicalRoot, probeDir);
}

// ANTS-2040 — YAML-changelog resolver. project_layout already
// discovers these (ANTS-1574: RetroDB-style structured changelogs at
// data/changelog.yaml, plus root-level CHANGELOG.{yaml,yml}), but the
// Keep-a-Changelog writer (findChangelogUnder above) only matches
// Markdown. When the Markdown probe misses, changelog_log uses this to
// distinguish "no changelog at all" (no_changelog) from "found a YAML
// changelog the writer can't append to yet" (format_mismatch).
QString findYamlChangelogUnder(const QString &canonicalRoot) {
    if (canonicalRoot.isEmpty()) return {};
    // Mirrors the YAML subset of projectlayoutengine.cpp's
    // kChangelogCandidates so reader/writer discovery stay in lockstep.
    static const QStringList kYamlCandidates = {
        QStringLiteral("CHANGELOG.yaml"),
        QStringLiteral("CHANGELOG.yml"),
        QStringLiteral("data/changelog.yaml"),
        QStringLiteral("data/changelog.yml"),
        QStringLiteral("data/CHANGELOG.yaml"),
        QStringLiteral("data/CHANGELOG.yml"),
    };
    // ANTS-6393 — the same walk findChangelogUnder takes, so a YAML changelog
    // above the caller reads as format_mismatch, not as none.
    return findUpToRepo(canonicalRoot, [](const QString &dir) -> QString {
        for (const QString &n : kYamlCandidates) {
            const QString c = dir + QLatin1Char('/') + n;
            if (QFileInfo::exists(c)) return c;
        }
        return {};
    });
}

// ANTS-1463 — canonical hint emitted on every unrecognised_format
// refusal envelope across roadmap_query (bullets + section_index
// modes) and roadmap_log (append + flip terminal branches). One
// constant defeats per-site copy-drift; the test in
// tests/features/mcp_roadmap_unrecognised_format/ asserts the
// hint carries both bullet-format signatures (`- [ ]` for GFM
// and the 📋 emoji byte sequence for ants-v1) so a rewording
// that drops either trips the regression guard. Emoji codepoints
// are inline UTF-8 byte escapes.
const QString &kUnrecognisedFormatHint() {
    static const QString v = QStringLiteral(
        "Roadmap content didn't match GFM-task-list "
        "(`- [ ]` / `- [x]`) or Ants-v1 emoji-status "
        "(`- \xF0\x9F\x93\x8B/\xF0\x9F\x9A\xA7/"
        "\xE2\x9C\x85/\xF0\x9F\x92\xAD/\xF0\x9F\x9A\xAB [PROJ-NNNN]`) bullet "
        "formats. See docs/standards/roadmap-format.md for the "
        "Ants-v1 spec; reformat the roadmap, write a converter, "
        "or edit the markdown directly.");
    return v;
}

// ANTS-1463 — expected_format[] array on every unrecognised_format
// envelope so callers can branch on a single field regardless of
// which verb refused.
QJsonArray kUnrecognisedFormatExpected() {
    QJsonArray a;
    a.append(QStringLiteral("GFM-task-list"));
    a.append(QStringLiteral("Ants-v1 emoji"));
    return a;
}

// ANTS-2031 — roadmap_log's writers only emit GFM / ants-v1 bullets.
// A `#### Pass N.M` heading roadmap (ANTS-1530) parses fine on the
// READ side, so the unrecognised_format gate (which fires on zero
// parsed bullets) never trips — and an unguarded write would splice a
// GFM/ants-v1 bullet into a heading file, corrupting its format.
// parseBullets classifies the whole doc as one format, so a single
// pass-headings record means the file is pass-headings.
bool rcBulletsArePassHeadings(
        const QVector<RoadmapParse::BulletRecord> &parsed) {
    for (const auto &rec : parsed) {
        if (rec.format == QStringLiteral("pass-headings")) return true;
    }
    return false;
}

// ANTS-2031 — refusal envelope steering the caller to Edit. The
// minimum-viable support the bullet asks for until a heading-format
// writer exists. `op` names the refused verb for a precise message.
QJsonDocument rcPassHeadingsWriteRefusal(const QString &path,
                                         const QString &op) {
    QJsonObject env;
    env["ok"]     = false;
    env["code"]   = QStringLiteral("format_mismatch");
    env["error"]  = QStringLiteral(
        "roadmap_log op:\"%1\": \"%2\" is a `#### Pass N.M` heading "
        "roadmap; the writer only emits GFM / ants-v1 bullets and "
        "can't splice these without corrupting the heading format")
            .arg(op, path);
    env["path"]   = path;
    env["format"] = QStringLiteral("pass-headings");
    env["hint"]   = QStringLiteral(
        "Edit the file directly: append a `#### Pass N.M …` heading "
        "with its `- **Status**:` bullets, or change the sub-bullet's "
        "Status line in place. Heading-format writes aren't supported "
        "by roadmap_log yet (ANTS-2031).");
    return QJsonDocument(env);
}

// ANTS-1517 — per-bullet body truncation cap. 2 KiB strikes a
// balance between "long enough to capture the rationale of a typical
// roadmap bullet" and "short enough that 500 bullets × 2 KiB stays
// under the response soft cap". Callers needing the verbatim full
// body should follow up with a targeted Read.
constexpr int kRoadmapQueryBodyCap = 2000;
// The three body caps, as they stand since ANTS-4630:
//   * kRoadmapQueryBodyCap (above) — list and section emission.
//   * kRoadmapQueryBodyStoreCap — the most an id/ids fetch may raise
//     max_body_bytes to (ANTS-3402); an ids[] fetch shares it across its ids.
//   * kRoadmapQueryBodyCacheCap — the cache keeps each body whole. Eliding at
//     cache-build put the middle of a long body out of reach of every
//     argument. Memory stays bounded: Σ bodies ≤ the roadmap file.
// A single-id fetch has its own ceiling, kRoadmapQueryBodySingleIdCap below.
constexpr int kRoadmapQueryBodyStoreCap = 16384;
constexpr int kRoadmapQueryBodyCacheCap = std::numeric_limits<int>::max();

// ANTS-4630 — emission ceiling for a fetch naming exactly ONE id. The inline
// budget is not what the store cap was protecting on that path: a payload this
// large offloads to a spill file, and the caller pages it. Kept finite so a
// pathological body still has a bound. A wide ids[] fetch keeps the 16 KiB
// ceiling, so one call cannot pull N oversized bodies inline.
constexpr int kRoadmapQueryBodySingleIdCap = 1024 * 1024;   // 1 MiB

// ANTS-3736 — a truncated body keeps its HEAD *and* its TAIL. On a long-lived
// epic the body is an append-only progress log: the head says what the item
// IS, the tail says where it currently STANDS. Head-only truncation dropped
// exactly the part a caller asking "what is the state of this?" needs, and
// nothing in the envelope said the omitted part was the NEWER part — a DOOM
// fetch returned "NEXT: implement L1c then L1d" for work that had shipped
// three days earlier. Raising max_body_bytes could not rescue it: a body past
// the 16 KiB store cap lost its tail in the CACHE, so no emission-time cap
// could reach it. Fixed at both truncation sites for that reason.
//
// The marker is a fixed string carrying no counts, so it stays byte-stable
// across calls (prompt-cache / ETag friendly) and a second elision at
// emission cannot render a stale count.
//
// ANTS-4091 — it also names the remedy. Saying only that text was elided left
// the caller with no route to the omitted span, and the span that goes is the
// MIDDLE — where a bullet's resume plan sits. Still count-free, for the
// byte-stability reason above.
static const QString &kBodyElisionMarker() {
    static const QString m = QStringLiteral(
        "\n\n… [body elided — tail follows; refetch by id with "
        "max_body_bytes for more] …\n\n");
    return m;
}

// Chars of a truncated body reserved for its tail. Capped at cap/3 as well,
// so a small cap still leads with the head rather than becoming tail-only.
constexpr int kRoadmapQueryBodyTailCap = 1024;

// head + marker + tail, sized to land on `cap`. Falls back to a plain head clip
// when `cap` is too small to carry both ends plus the marker.
//
// ANTS-6904 — the lengths count UTF-16 units, so a cut can fall inside a
// surrogate pair. Each cut steps back off the pair instead, landing one unit
// under `cap`: a lone half is invalid Unicode, and a strict JSON reader
// refuses the whole reply.
//
// ANTS-4904 — `fromEnd` keeps the END instead, with the marker at the FRONT.
// A long-lived bullet is an append-only progress log, so the sentence a
// resuming session wants ("remaining on this item: …") is the LAST paragraph.
// The 1 KiB tail above is a fixed sliver of it; raising max_body_bytes to get
// more raises the head with it, and the reply then spills, at which point the
// preview drops the body entirely. Measured by finbreak: three calls and a
// hand-picked byte offset to read one closing paragraph — and an offset
// guessed too high misses the note with nothing in the envelope saying so.
static QString rcElideBody(const QString &body, int cap, bool fromEnd = false) {
    const QString &marker = kBodyElisionMarker();
    const auto head = [&body](qsizetype n) { return Utf16Cut::prefix(body, n); };
    const auto tail = [&body](qsizetype n) { return Utf16Cut::suffix(body, n); };
    if (fromEnd) {
        const int tailLen = cap - marker.size();
        if (tailLen <= 0) return tail(cap);
        return marker + tail(tailLen);
    }
    const int tailLen = qMin(kRoadmapQueryBodyTailCap, cap / 3);
    const int headLen = cap - tailLen - marker.size();
    if (headLen <= 0) return head(cap);
    return head(headLen) + marker + tail(tailLen);
}

// Always populate body + body_truncated on every cached bullet
// (regardless of the caller's include_body preference), so a later
// call that DOES want include_body doesn't need to rebuild the cache.
// rcStripBodyFields below removes them just before emission when
// include_body is false. Cache builders pass kRoadmapQueryBodyCacheCap,
// so the cached body is whole.
void rcSetBodyFields(QJsonObject &o, const QString &body,
                     int cap) {
    if (body.size() > cap) {
        o["body"] = rcElideBody(body, cap);   // ANTS-3736 — head + tail
        o["body_truncated"] = true;
        // ANTS-4904 — the WHOLE body's size, so a caller can tell what
        // fraction it is holding rather than inferring one. Set here, where
        // the untruncated body is in hand; rcCapBodyFields below never
        // overwrites it, because by then the body may already be a slice.
        o["body_bytes"] = body.size();
    } else {
        o["body"] = body;
    }
}

// ANTS-3402 — truncate cached (whole) body fields to `cap` at emission.
// Every path that emits from the cache (list at kRoadmapQueryBodyCap, id/ids
// at their max_body_bytes) runs this so the wire payload honours its cap. An
// existing body_truncated:true is kept (the OR keeps the flag monotonic).
void rcCapBodyFields(QJsonArray &arr, int cap, bool fromEnd) {
    for (int i = 0; i < arr.size(); ++i) {
        QJsonObject o = arr.at(i).toObject();
        const auto it = o.constFind(QStringLiteral("body"));
        if (it == o.constEnd()) continue;
        const QString body = it->toString();
        if (body.size() > cap) {
            // ANTS-3736 — head + tail here too. The cache holds whole bodies
            // (kRoadmapQueryBodyCacheCap, ANTS-4630), so this elides the full
            // text once.
            o["body"] = rcElideBody(body, cap, fromEnd);
            o["body_truncated"] = true;
            // ANTS-4904 — only when nobody upstream knew better. The cache
            // holds whole bodies (kRoadmapQueryBodyCacheCap), so on the
            // targeted path this IS the true size; where a smaller cap
            // already truncated it, rcSetBodyFields has recorded the real one
            // and this must not overwrite it with a slice's length.
            if (!o.contains(QStringLiteral("body_bytes")))
                o["body_bytes"] = body.size();
            arr.replace(i, o);
        }
    }
}

// Strip body fields from a paginated bullets slice before envelope
// assembly. No-op if the bullets predate ANTS-1517 (older cached
// entries simply have no `body` field to remove).
void rcStripBodyFields(QJsonArray &arr) {
    for (int i = 0; i < arr.size(); ++i) {
        QJsonObject o = arr.at(i).toObject();
        if (o.contains(QStringLiteral("body")) ||
            o.contains(QStringLiteral("body_truncated")) ||
            // ANTS-4813 — it describes lines INSIDE `body`, so it goes with
            // it. Left behind, it would answer a question about text the
            // reply does not carry.
            o.contains(QStringLiteral("composed_trailers"))) {
            o.remove(QStringLiteral("body"));
            o.remove(QStringLiteral("body_truncated"));
            o.remove(QStringLiteral("composed_trailers"));
            arr.replace(i, o);
        }
    }
}

// ANTS-1876 — clip a single text-bearing field to at most `cap` UTF-8
// bytes (the ellipsis is counted INSIDE the budget — see ANTS-1876
// INV-2). Returns the clipped form; fields whose unclipped UTF-8 form
// already fits are returned verbatim (no ellipsis added). The UTF-8
// continuation-byte check (0x80..0xBF) backs up to the prior code-
// point boundary, so we never emit a half-character.
static QString rcClipMatchBytes(const QString &s, int cap) {
    // ANTS-4700 — the body moved to ReadRegion::clipToBytes so read_region's
    // per-line clip and this one cannot drift on the marker. A caller strips
    // or greps for that marker, so two implementations would be two contracts.
    return ReadRegion::clipToBytes(s, cap);
}

// ANTS-1876 — apply `max_match_bytes` clip to every text-bearing
// field in the matches array: each match's `text` (or `headline`,
// post-rename) and every `text` field inside its `context_before`
// / `context_after` arrays. `also_at` carries no text and is
// untouched. Pipeline step 3 (after dedup, before headline_only
// rename + context drop).
void rcClipMatchTextFields(QJsonArray &matches, int cap) {
    if (cap <= 0) return;
    for (int i = 0; i < matches.size(); ++i) {
        QJsonObject m = matches.at(i).toObject();
        if (m.contains(QStringLiteral("text"))) {
            m[QStringLiteral("text")] =
                rcClipMatchBytes(m.value(QStringLiteral("text"))
                                     .toString(), cap);
        }
        for (const auto &arrKey :
             {QStringLiteral("context_before"),
              QStringLiteral("context_after")}) {
            if (!m.contains(arrKey)) continue;
            QJsonArray ctx = m.value(arrKey).toArray();
            for (int j = 0; j < ctx.size(); ++j) {
                QJsonObject c = ctx.at(j).toObject();
                if (c.contains(QStringLiteral("text"))) {
                    c[QStringLiteral("text")] =
                        rcClipMatchBytes(c.value(QStringLiteral("text"))
                                             .toString(), cap);
                }
                ctx.replace(j, c);
            }
            m[arrKey] = ctx;
        }
        matches.replace(i, m);
    }
}

// ANTS-1876 — apply `headline_only:true` projection to every match.
// Pipeline step 4 (after clip): rename `text` → `headline`, drop
// `context_before` / `context_after`. `also_at` (which has no
// `text` to begin with) is untouched.
void rcApplyHeadlineOnly(QJsonArray &matches) {
    for (int i = 0; i < matches.size(); ++i) {
        QJsonObject m = matches.at(i).toObject();
        const QString text =
            m.value(QStringLiteral("text")).toString();
        m.remove(QStringLiteral("text"));
        m.remove(QStringLiteral("context_before"));
        m.remove(QStringLiteral("context_after"));
        m[QStringLiteral("headline")] = text;
        matches.replace(i, m);
    }
}

// The three ID sniffers below look at this many parsed bullets, so they agree
// on what a roadmap's "existing ids" are.
constexpr int kIdSniffBullets = 50;

// ANTS-1877 — sniff the existing roadmap for stable-prefix bullet
// IDs (e.g. "Sh4", "MT8" — anything matching rlStableIdShape that is NOT
// a counter id like ANTS-0042). Returns the first matching id within the first
// kIdSniffBullets parsed bullets, or empty string when none. Used by
// cmdRoadmapLogAppend to surface a helpful hint when the
// .roadmap-counter is missing AND the project uses stable IDs the
// allocator doesn't currently support.
// ANTS-4849 — see remotecontrol_internal.h. The lookahead is the guard that
// actually matters (a value with no letter is a bare number, and no locator
// could tell one from a counter ID); the leading class allows a digit, which
// is what `id_prefix` has always done.
const QRegularExpression &rlStableIdShape() {
    static const QRegularExpression rx = []{
        QRegularExpression r(QLatin1Char('^')
            + RoadmapParse::idPrefixPattern(QLatin1String("+")) + QLatin1Char('$'));
        r.optimize();
        return r;
    }();
    return rx;
}

QString rlDetectStablePrefixId(const QString &markdown,
                               const RoadmapParse::IdFormat &fmt) {
    static const QRegularExpression antsRe(
        QStringLiteral("^ANTS-[0-9]+$"));
    const QRegularExpression &stableRe = rlStableIdShape();   // ANTS-4849
    const auto bullets = RoadmapParse::parseBullets(markdown, fmt);
    const int upTo = std::min<int>(bullets.size(), kIdSniffBullets);
    for (int i = 0; i < upTo; ++i) {
        const QString id = bullets.at(i).id;
        if (id.isEmpty()) continue;
        if (antsRe.match(id).hasMatch()) continue;
        if (stableRe.match(id).hasMatch()) return id;
    }
    return QString();
}

// ANTS-3397 — true when any of the first kIdSniffBullets bullets carries a
// non-empty id (of any shape: counter-style ANTS-NNNN, a project
// prefix, or a stable string). Lets the counter allocator tell a
// greenfield roadmap (no ids of any kind → safe to auto-init
// .roadmap-counter at 0) apart from a roadmap that already allocated
// ids but lost its counter file (a real desync we keep refusing).
bool rlRoadmapHasAnyBulletId(const QString &markdown,
                             const RoadmapParse::IdFormat &fmt) {
    const auto bullets = RoadmapParse::parseBullets(markdown, fmt);
    const int upTo = std::min<int>(bullets.size(), kIdSniffBullets);
    for (int i = 0; i < upTo; ++i)
        if (!bullets.at(i).id.isEmpty()) return true;
    return false;
}

// ANTS-2054 — infer the dominant counter-style ID prefix from the
// existing roadmap so op:append / op:append_batch render
// `[<prefix>-NNNN]` matching the project (e.g. "mame-curator-1073")
// instead of the hardcoded "ANTS-1073". Scans the first
// kIdSniffBullets parsed bullets for ids of shape ^(<prefix>)-(<digits>)$ and returns the
// most common prefix; empty when none found, in which case the caller
// falls back to rlLeafDirPrefix, the folder name (see
// rlResolveCounterPrefix). The
// prefix is the run before the FINAL `-digits`, so "mame-curator-1065"
// → "mame-curator" and "ANTS-2057" → "ANTS".
// A counter id, capturing (1) its prefix and (2) its number. ANTS-3492 — the
// prefix may be digit-led if it holds a letter (3D_E-0042).
static const QRegularExpression &counterIdRe() {
    static const QRegularExpression rx(QStringLiteral("^(")
        + RoadmapParse::idPrefixPattern() + QStringLiteral(")-([0-9]{1,8})$"));
    return rx;
}

QString rlDetectCounterPrefix(const QString &markdown,
                              const RoadmapParse::IdFormat &fmt) {
    const QRegularExpression &counterRe = counterIdRe();
    const auto bullets = RoadmapParse::parseBullets(markdown, fmt);
    const int upTo = std::min<int>(bullets.size(), kIdSniffBullets);
    QHash<QString, int> counts;
    QString best;
    int bestN = 0;
    for (int i = 0; i < upTo; ++i) {
        const QString id = bullets.at(i).id;
        if (id.isEmpty()) continue;
        const auto m = counterRe.match(id);
        if (!m.hasMatch()) continue;
        const int n = ++counts[m.captured(1)];
        if (n > bestN) { bestN = n; best = m.captured(1); }
    }
    return best;
}

// ANTS-2076 — id_prefix arg shape; op:flip's prefix_hint shares it
// (ANTS-6236). A caller can pin a lowercase or mixed-case project
// prefix (e.g. "mame-curator", "DOOM").
// ANTS-3492 — prefix may be digit-led if it contains ≥1 letter (3D_E);
// a letter-free prefix (2026) is still rejected. {0,15} cap unchanged.
// ANTS-3498 — the same grammar as RoadmapParse::isIdPrefix, which
// RoadmapFoldIn::isValidIdPrefix asks; both are built from idPrefixPattern.
const QRegularExpression kIdPrefixShape(QLatin1Char('^')
    + RoadmapParse::idPrefixPattern(QLatin1String("{0,15}")) + QLatin1Char('$'));

std::optional<QJsonDocument> rlValidateIdPrefix(const QString &arg,
                                                const QString &label) {
    if (arg.isEmpty() || kIdPrefixShape.match(arg).hasMatch())
        return std::nullopt;
    return rlErr(QStringLiteral("bad_args"),
        QStringLiteral("roadmap_log: %1 \"%2\" must contain a letter and be "
                       "1-16 chars of [A-Za-z0-9_-] (e.g. ANTS, 3D_E)")
            .arg(label, sanitiseEcho(arg)));
}

// ANTS-2076 — project-default counter-ID prefix derived from the
// caller's leaf directory (RoadmapParse::leafIdPrefix) — the same source
// op:flip already uses for caret-anchor prefixes. Used as the
// op:append / op:append_batch fallback when no explicit id_prefix is
// given AND the roadmap has no existing counter IDs to sniff, so a
// fresh project (DOOM_Ants → "DOOM") gets a project-shaped prefix
// instead of the hardcoded "ANTS".
static QString rlLeafDirPrefix(const QString &callerCanonical) {
    return RoadmapParse::leafIdPrefix(QFileInfo(callerCanonical).fileName());
}

// ANTS-2076 — resolve the counter-ID prefix for op:append /
// append_batch. Precedence: explicit id_prefix (caller override, empty
// when not given) > prefix sniffed from existing roadmap IDs
// (rlDetectCounterPrefix, ANTS-2054) > project-dir default
// (rlLeafDirPrefix). The id_prefix arg is expected pre-validated
// against kIdPrefixShape by the caller.
QString rlResolveCounterPrefix(const QString &idPrefixArg,
                               const QString &markdown,
                               const QString &callerCanonical,
                               bool *guessed) {
    if (guessed) *guessed = false;
    if (!idPrefixArg.isEmpty()) return idPrefixArg;
    // ANTS-3771 § 2.3 — the declaration, ABOVE the sniff. It has to be HERE as
    // well as in rlStoreCounterPrefix(): that function inserts the declaration
    // above the STORE ROW and then delegates the rest of the chain to this one,
    // and an UNMIGRATED project reaches this function directly with no store
    // row in the picture at all. Putting it in only one of the two gives a
    // declaring project its declared prefix once it has migrated and a sniffed
    // one before — two id families in one project, which is the outcome § 2.3
    // exists to prevent.
    const RoadmapParse::IdFormat fmt = ProjectSettings::idFormatFor(callerCanonical);
    if (!fmt.prefix.isEmpty()) return fmt.prefix;
    // ANTS-6643 — the sniff reads ids the way the project declares them (INV-13).
    QString sniffed = rlDetectCounterPrefix(markdown, fmt);
    if (!sniffed.isEmpty()) return sniffed;
    if (guessed) *guessed = true;
    return rlLeafDirPrefix(callerCanonical);
}

QJsonObject rlGuessedPrefixAdvisory(const QString &prefix) {
    QJsonObject warn;
    warn[QStringLiteral("code")] = QStringLiteral("id_prefix_guessed");
    warn[QStringLiteral("prefix")] = prefix;
    warn[QStringLiteral("message")] = QStringLiteral(
        "This project declares no id prefix and has no ids, so \"%1\" was "
        "taken from the folder name. Ids are permanent. To pin a different "
        "one, run project_settings op:\"set\" id_format:{prefix:\"…\"} "
        "before the first write, or pass id_prefix.").arg(prefix);
    return warn;
}

// ANTS-2179 — highest numeric suffix among existing [pfx-NNNN] bullet ids
// in the parsed roadmap. The op:append / op:append_batch paths reconcile
// their .roadmap-counter against this: the counter is only a hint, and if
// it lags the file (a manual roadmap edit, a cross-tool append, a counter
// reset) then counter+1 would reissue a live id and silently violate
// roadmap-format.md's never-reuse-ids invariant. The bullets are already
// parsed at every call site (preflightBullets), so this is a free in-memory
// scan. Returns 0 when no id matches `pfx`.
// A synthesised `PFX-S0042` id (ANTS-4500) is skipped on purpose: it counts
// from its own counter, and no `PFX-NNNN` id it allocates can equal one.
qint64 rlMaxExistingIdForPrefix(
        const QVector<RoadmapParse::BulletRecord> &bullets,
        const QString &pfx) {
    const QRegularExpression &idRe = counterIdRe();
    qint64 maxN = 0;
    for (const auto &b : bullets) {
        if (b.id.isEmpty()) continue;
        const auto m = idRe.match(b.id);
        if (!m.hasMatch() || m.captured(1) != pfx) continue;
        bool ok = false;
        const qint64 n = m.captured(2).toLongLong(&ok);
        if (ok && n > maxN) maxN = n;
    }
    return maxN;
}

// ANTS-7272 — the markdown path's id width, by RoadmapStore's vote.
int rlCounterIdWidth(const QVector<RoadmapParse::BulletRecord> &bullets,
                     const QString &pfx) {
    const QRegularExpression &idRe = counterIdRe();
    QStringList suffixes;
    for (const auto &b : bullets) {
        const auto m = idRe.match(b.id);
        if (m.hasMatch() && m.captured(1) == pfx) suffixes << m.captured(2);
    }
    return RoadmapStore::counterIdWidthOf(suffixes);
}

qint64 rlMaxGfmAnchorForPrefix(const QVector<GfmBullet> &bullets,
                               const QString &prefix) {
    const QString want = prefix.toLower() + QLatin1Char('-');
    qint64 maxN = 0;
    for (const auto &b : bullets) {
        if (!b.anchor.startsWith(want, Qt::CaseInsensitive)) continue;
        bool ok = false;
        const qint64 n = b.anchor.mid(want.size()).toLongLong(&ok);
        if (ok && n > maxN) maxN = n;
    }
    return maxN;
}

bool rlWriteCounter(const QString &counterPath, qint64 value) {
    QSaveFile cw(counterPath);
    if (!cw.open(QIODevice::WriteOnly | QIODevice::Text)) return false;
    const QByteArray cv = QByteArray::number(value) + '\n';
    if (cw.write(cv) != cv.size()) return false;
    if (g_forceCounterCommitFail) {
        // ANTS-1433 test seam: drop the staged temp file, leaving the
        // original .roadmap-counter untouched as a real commit failure would.
        cw.cancelWriting();
        return false;
    }
    return cw.commit();
}

RlCounter rlReadCounter(const QString &counterPath) {
    RlCounter c;
    QFile cf(counterPath);
    if (!cf.open(QIODevice::ReadOnly | QIODevice::Text)) {
        c.state = QFile::exists(counterPath) ? RlCounter::State::Unreadable
                                             : RlCounter::State::Missing;
        return c;
    }
    const QByteArray raw = cf.readAll().trimmed();
    if (raw.isEmpty()) {
        c.state = RlCounter::State::Empty;
        return c;
    }
    bool ok = false;
    const qint64 v = QString::fromUtf8(raw).toLongLong(&ok);
    c.state = ok ? RlCounter::State::Value : RlCounter::State::NotANumber;
    if (ok) c.value = v;
    return c;
}

QString RlCounter::error(const QString &counterPath) const {
    return state == State::NotANumber
        ? QStringLiteral("roadmap_log: .roadmap-counter is not a number")
        : QStringLiteral("roadmap_log: could not read .roadmap-counter at \"%1\"")
              .arg(counterPath);
}

std::optional<QJsonDocument> rlIdCounter(const RlCounter &read,
                                         const QString &counterPath,
                                         const QString &markdown,
                                         const RoadmapParse::IdFormat &fmt,
                                         bool dryRun, qint64 *counter) {
    // ANTS-1877 — present but unreadable or not a number keeps the older code,
    // for any caller branching on it.
    if (read.failed())
        return rlErr(QStringLiteral("counter_read_failed"), read.error(counterPath));
    // Touched but never initialised.
    if (read.state == RlCounter::State::Empty)
        return rlErr(QStringLiteral("counter_missing"),
            QStringLiteral("roadmap_log: .roadmap-counter at "
                           "\"%1\" is empty — initialise with: "
                           "echo 0 > %1").arg(counterPath));
    if (read.state == RlCounter::State::Value) {
        *counter = read.value;
        return std::nullopt;
    }
    // ANTS-3450 — absent, as on a fresh clone: recover the high-water mark
    // from the committed corpus (ROADMAP + CHANGELOG + docs/roadmap/*.md).
    // corpusHighWater returns 0 both for a greenfield roadmap (ids start at
    // <prefix>-0001) and for a stable-string-id project; in the second, a
    // roadmap that carries ids is a desync worth refusing.
    const qint64 seed =
        RoadmapFoldIn::corpusHighWater(QFileInfo(counterPath).absolutePath());
    if (seed == 0 && rlRoadmapHasAnyBulletId(markdown, fmt))
        return rlErr(QStringLiteral("counter_missing"),
            QStringLiteral("roadmap_log: .roadmap-counter does not exist at "
                           "\"%1\" and no counter-style ids were found to "
                           "recover a high-water mark from — restore it "
                           "with: echo <highest-id> > %1").arg(counterPath));
    // ANTS-4691 — a dry run must not touch disk: a refused preview once left
    // an untracked counter behind. It reports the id a real call would use.
    // ANTS-7271 — through rlWriteCounter, so the commit-failure seam reaches it.
    if (!dryRun && !rlWriteCounter(counterPath, seed))
        return rlErr(QStringLiteral("counter_write_failed"),
            QStringLiteral("roadmap_log: could not auto-create "
                           ".roadmap-counter at \"%1\"").arg(counterPath));
    *counter = seed;
    return std::nullopt;
}

// ANTS-2055 — collect the child-subsection slugs of `sec`: any indexed
// heading deeper than `sec` whose heading line falls inside sec's span.
// op:append / op:append_batch splice at sec.lineEnd; for a `##`
// milestone whose body is `###` subsections that lands the bullet past
// the last `###` child AND past the milestone's closing `---`, in the
// dead zone before the next `##` — where roadmap_query then mis-attributes
// it to the last child slug. A non-empty result means "ambiguous target":
// the caller must pick a leaf child slug (or create a new one). Empty →
// `sec` is a leaf and the append proceeds.
QStringList rcSectionChildSlugs(
        const QVector<RoadmapIndex::Section> &index,
        const RoadmapIndex::Section &sec) {
    QStringList children;
    for (const auto &c : index) {
        if (c.level > sec.level &&
            c.lineStart > sec.lineStart &&
            c.lineStart < sec.lineEnd) {
            children.append(c.slug);
        }
    }
    return children;
}

// ANTS-2055 — shared refusal envelope for an append into a parent
// section that has subsections. Lists the child slugs so the caller can
// re-target a leaf (or op:create_section a new one).
QJsonDocument rcSectionHasSubsectionsRefusal(const QString &slug,
                                             const QStringList &children) {
    QJsonObject env;
    env["ok"]    = false;
    env["code"]  = QStringLiteral("section_has_subsections");
    env["error"] = QStringLiteral(
        "roadmap_log: section \"%1\" has subsections — appending here "
        "would drop the bullet past the last child heading. Re-target "
        "one of its child slugs, or op:create_section a new one.")
            .arg(slug);
    env["section"]      = slug;
    env["child_slugs"]  = QJsonArray::fromStringList(children);
    return QJsonDocument(env);
}

// ANTS-1881 — project each bullet object to exactly the four-key set
// {id, status, headline_oneline, section_slug} for
// mode:"headline_only". Mutates in place. Rollup / narrator bullets
// keep their natural emptiness (id:"" for both; headline_oneline:""
// only for rollups whose source `headline` is empty) — INV-2.
// ANTS-4837 — the caller-chosen row shape, and the per-row equivalent of
// `fields`. Two reported gaps, one mechanism: rcProjectHeadlineOnly's four keys
// are the MODE's contract (ANTS-4699) and `kind` is unobtainable there, while
// the wide shape a caller falls back to emits `headline` and `headline_oneline`
// as byte-identical strings on a single-line headline. `fields` reaches
// top-level envelope keys only, so neither was addressable.
//
// A key absent from a row is simply not emitted, never emitted null. These row
// shapes are already gated — `evidence`, `anchor`, `bold_id`, `format` and
// `headline_full` each appear only when they apply — so absence is the normal
// case, and a null would invent a value the roadmap has not got.
//
// `available` collects the union of keys actually seen, which is what makes a
// misspelling legible: a name in the request and not in the union is reported
// rather than silently dropping every row to {}.
void rcProjectBulletFields(QJsonArray &arr, const QStringList &keep,
                           QStringList *available) {
    QSet<QString> seen;
    for (int i = 0; i < arr.size(); ++i) {
        const QJsonObject src = arr.at(i).toObject();
        for (auto it = src.constBegin(); it != src.constEnd(); ++it)
            seen.insert(it.key());
        QJsonObject p;
        for (const QString &k : keep) {
            const auto v = src.constFind(k);
            if (v != src.constEnd())
                p.insert(k, v.value());
        }
        arr.replace(i, p);
    }
    if (available) {
        *available = QStringList(seen.constBegin(), seen.constEnd());
        available->sort();
    }
}

void rcProjectHeadlineOnly(QJsonArray &arr) {
    for (int i = 0; i < arr.size(); ++i) {
        const QJsonObject src = arr.at(i).toObject();
        QJsonObject p;
        p[QStringLiteral("id")] =
            src.value(QStringLiteral("id"));
        p[QStringLiteral("status")] =
            src.value(QStringLiteral("status"));
        p[QStringLiteral("headline_oneline")] =
            src.value(QStringLiteral("headline_oneline"));
        p[QStringLiteral("section_slug")] =
            src.value(QStringLiteral("section_slug"));
        arr.replace(i, p);
    }
}

// ANTS-5703 — the default list row: the four headline_only keys plus the
// gated keys that warn a caller, kept only where the row carries them. A
// synthetic or inferred id is not one to cite, and headline_full is the
// title the 120-character headline cut. headline_only keeps its exact four
// keys (ANTS-1881 INV-2), so this is a separate projector.
void rcProjectListDefault(QJsonArray &arr) {
    static const char *const kGated[] = {"headline_full", "synthetic",
                                         "id_inferred"};
    for (int i = 0; i < arr.size(); ++i) {
        const QJsonObject src = arr.at(i).toObject();
        QJsonArray one{src};
        rcProjectHeadlineOnly(one);
        QJsonObject p = one.at(0).toObject();
        for (const char *k : kGated) {
            const QString key = QLatin1String(k);
            if (src.contains(key)) p[key] = src.value(key);
        }
        arr.replace(i, p);
    }
}

// ANTS-3576 — project each changelog entry object to the lean
// mode:"headline_only" shape {version, category, ids, text_oneline}.
// Mutates in place. Mirrors cmdChangelogQuery's entryToJson headlineOnly
// branch so an auto-downshift (ANTS-3543) of the fat entries[] yields
// byte-identical rows to a native headline_only call. text_oneline =
// text.simplified() (the fat entry stores the full multi-line `text`).
void rcProjectChangelogHeadlineOnly(QJsonArray &arr) {
    for (int i = 0; i < arr.size(); ++i) {
        const QJsonObject src = arr.at(i).toObject();
        QJsonObject p;
        p[QStringLiteral("version")]  = src.value(QStringLiteral("version"));
        p[QStringLiteral("category")] = src.value(QStringLiteral("category"));
        p[QStringLiteral("ids")]      = src.value(QStringLiteral("ids"));
        p[QStringLiteral("text_oneline")] =
            src.value(QStringLiteral("text")).toString().simplified();
        arr.replace(i, p);
    }
}

// ANTS-1521 — collapse a possibly multi-line headline to a single
// line: \r and \n become spaces, then runs of whitespace collapse to
// one space, then trim. Used to populate the `headline_oneline`
// companion field on every bullet emission site so an LLM caller
// concatenating headlines into prose gets a clean string without
// having to post-process every consumer. Keep `headline` intact for
// disk-parity.
QString rcHeadlineOneline(const QString &headline) {
    if (headline.isEmpty()) return QString();
    QString s;
    s.reserve(headline.size());
    bool prevSpace = false;
    for (QChar c : headline) {
        const bool isWs = c.isSpace() || c == QChar('\n') ||
                          c == QChar('\r') || c == QChar('\t');
        if (isWs) {
            if (!prevSpace) s.append(QChar(' '));
            prevSpace = true;
        } else {
            s.append(c);
            prevSpace = false;
        }
    }
    return s.trimmed();
}

// ANTS-2075 — when the parser capped the headline at 120 chars (long
// narrator bullets), also emit the untruncated `headline_full` so a
// roadmap_log headline locator — which hashes the FULL disk headline —
// is usable from the same roadmap_query result without a second read.
// Omitted when no truncation occurred, keeping the common-case payload
// lean.
void rcMaybeEmitHeadlineFull(QJsonObject &o,
                             const RoadmapParse::BulletRecord &b) {
    if (!b.headlineFull.isEmpty() && b.headlineFull != b.headline) {
        o[QStringLiteral("headline_full")] = b.headlineFull;
    }
}

// ANTS-3382 — echo the bullet's `Evidence:` file paths when present.
// Additive + gated: omitted entirely when the bullet has no evidence, so
// the common-case payload is unchanged. Called from every roadmap_query
// bullet-fill site (the same posture as the inline `lanes` emit).
void rcMaybeEmitEvidence(QJsonObject &o,
                         const RoadmapParse::BulletRecord &b) {
    if (b.evidence.isEmpty()) return;
    QJsonArray ev;
    for (const QString &p : b.evidence) ev.append(p);
    o[QStringLiteral("evidence")] = ev;
}

// ANTS-4813 — which of `body`'s trailing lines the RENDER wrote, rather than
// an author. The two halves are edited by different ops — amend_body reaches
// stored prose and only amend_field reaches a column — and nothing in the
// reply distinguished them, so a caller passing a line back verbatim was
// refused on text it had just read. Absent when nothing was composed, so the
// field's presence is the signal and its absence is not a missing answer.
void rcMaybeEmitComposedTrailers(QJsonObject &o,
                                 const RoadmapParse::BulletRecord &b) {
    if (b.composedTrailers.isEmpty()) return;
    QJsonArray ct;
    for (const QString &k : b.composedTrailers) ct.append(k);
    o[QStringLiteral("composed_trailers")] = ct;
}

// ANTS-2080 — confirm-after compact echo for roadmap_log write verbs.
// When the caller passes return:"headline_only", the success envelope
// carries `post_bullets`: the just-touched bullet(s) in the same compact
// {id, status, headline_oneline} shape roadmap_query mode:headline_only
// emits — folding the verify read into the write. `status` is the word
// form (planned, in-progress and so on), not the emoji.
bool rcReturnHeadlineOnly(const QJsonObject &req) {
    return req.value(QStringLiteral("return")).toString() ==
           QStringLiteral("headline_only");
}
QJsonObject rcCompactBullet(const QString &id, const QString &statusWord,
                            const QString &headline) {
    QJsonObject o;
    o[QStringLiteral("id")]               = id;
    o[QStringLiteral("status")]           = statusWord;
    o[QStringLiteral("headline_oneline")] = rcHeadlineOneline(headline);
    return o;
}

// Every status walker, flipper and mapper in the roadmap verbs reads
// RoadmapParse::kStatuses (ANTS-6215), so a new status is added there once.
using RoadmapParse::LifecycleStatus;
using RoadmapParse::kStatuses;

// The status emoji that starts at `pos` in `line`, or empty.
static QString rcStatusEmojiAt(const QString &line, int pos) {
    for (const LifecycleStatus &st : kStatuses) {
        const QString e = QString::fromUtf8(st.glyph);
        if (QStringView(line).mid(pos, e.size()) == e) return e;
    }
    return QString();
}

// ANTS-2089 — a status emoji's word, for the post_bullets compact echo
// (rcCompactBullet wants the word). Already-word / unknown input passes
// through unchanged.
QString rcStatusWord(const QString &emoji) {
    for (const LifecycleStatus &st : kStatuses)
        if (emoji == QString::fromUtf8(st.glyph)) return QLatin1String(st.word);
    return emoji;
}

// ANTS-4466 — the inverse of rcStatusWord, for the store path's flip/annotate
// envelope. The store holds status as a lifecycle WORD; the envelope's
// from_status / to_status are emoji, and until this existed the only emoji in
// hand on that path came from the parsed FILE — which is what let a reverted
// ROADMAP.md be reported as the committed result (the store had ✅, the file
// 📋, and the envelope said 📋 while the render correctly restored ✅).
//
// Pass-through on already-emoji / unknown input, mirroring rcStatusWord's own
// contract; a caller that must refuse an unknown status tests for that.
QString rcStatusEmoji(const QString &word) {
    for (const LifecycleStatus &st : kStatuses)
        if (word == QLatin1String(st.word)) return QString::fromUtf8(st.glyph);
    return word;
}

// ANTS-5358 — a lifecycle word or emoji to the (emoji, word) pair a flip
// target carries; false on anything else. Shared by op:"flip" and
// op:"flip_batch", so the two cannot accept different spellings.
bool rcResolveStatus(const QString &s, QString *emoji, QString *word) {
    for (const LifecycleStatus &st : kStatuses) {
        const QString w = QLatin1String(st.word);
        const QString e = QString::fromUtf8(st.glyph);
        if (s == w || s == e) { *emoji = e; *word = w; return true; }
    }
    return false;
}

// The lifecycle words, or their emoji, in § 7.3's order, for the "expected …"
// text of a bad_status refusal.
QStringList rcStatusWords() {
    QStringList out;
    for (const LifecycleStatus &st : kStatuses)
        out.append(QLatin1String(st.word));
    return out;
}
QStringList rcStatusGlyphs() {
    QStringList out;
    for (const LifecycleStatus &st : kStatuses)
        out.append(QString::fromUtf8(st.glyph));
    return out;
}

// ANTS-1743 — sanitise a single-line bullet field (headline / layman /
// source) before splicing it into ROADMAP.md. rcHeadlineOneline folds
// embedded \n/\r/\t + whitespace runs to single spaces so a stray
// newline can't split the bullet and break the markdown; this then
// drops any leftover C0 or C1 control char or DEL rcHeadlineOneline doesn't
// treat as whitespace (ANTS-6233 added C1, U+0080-U+009F), and caps length so
// a pathological field can't bloat the file. `body` is exempt — it is intentionally multi-line.
QString rcSanitizeBulletField(const QString &in, int maxLen) {
    const QString folded = rcHeadlineOneline(in);
    QString out;
    out.reserve(folded.size());
    for (QChar c : folded) {
        const ushort u = c.unicode();
        if (u < 0x20 || (u >= 0x7f && u <= 0x9f)) continue;
        out.append(c);
    }
    if (maxLen > 0 && out.size() > maxLen) {
        // ANTS-6643 — leave room for the `…`, and never cut a surrogate pair:
        // the lengths are UTF-16 units, and a lone half is invalid text.
        out.truncate(Utf16Cut::prefixLength(out, maxLen - 1));
        out = out.trimmed();
        out.append(QChar(0x2026));  // …
    }
    return out;
}

// ANTS-1688 — cap on each duplicate id's occurrences[]; see rcComputeDuplicateIds.
constexpr int kDuplicateOccurrencesCap = 3;

// ANTS-1907 — per-section ETag. Hash of the section's sliced UTF-8
// bytes (SHA-256, first 16 hex chars) — matches the "byte range + file
// content" key proposed in the roadmap bullet without dragging in the
// file-level etag (the file etag flips on ANY edit; the per-section
// etag is invariant under edits to OTHER sections, which is the
// whole point). 16 hex chars = 64 bits of collision space — same
// budget the dispatch-layer file ETag uses. Stable across runs (no salt).
QString rcComputeSectionEtag(const QString &slice) {
    return QString::fromUtf8(
        QCryptographicHash::hash(slice.toUtf8(),
                                 QCryptographicHash::Sha256)
            .toHex().left(16));
}

// ANTS-1696 — classify a section slice (raw markdown) when
// parseBullets returned zero entries. Counts non-blank,
// non-heading, non-bullet content lines; declares the shape
// "table" iff any such line begins with `|` (after a leading
// whitespace strip), else "prose". Empty slice → "empty" with
// non_bullet_lines:0; emit-time skips when shape == "empty"
// (the existing back-compat envelope shape is preserved). The
// list comprehension stays in one pass so the helper costs
// O(slice size) on the rare emit-empty branch.
QJsonObject rcSectionShape(const QString &slice) {
    int nonBullet = 0;
    bool sawPipe = false;
    const QStringList lines = slice.split(QChar('\n'));
    for (const QString &raw : lines) {
        const QString trimmed = raw.trimmed();
        if (trimmed.isEmpty()) continue;
        // Skip headings (#, ##, ###, …) — section-marker rows.
        if (trimmed.startsWith(QChar('#'))) continue;
        // Skip bullet rows (any of -, *, +). parseBullets accepts
        // exactly these for ants-v1; GFM uses the same three. A
        // single-char line "-" is unlikely but still a non-bullet
        // content line, so require the dash + space.
        if (trimmed.startsWith(QStringLiteral("- ")) ||
            trimmed.startsWith(QStringLiteral("* ")) ||
            trimmed.startsWith(QStringLiteral("+ "))) {
            continue;
        }
        // Skip numbered-list rows (1. 2. 10. etc.). Same rationale.
        bool isNumberedList = false;
        if (trimmed.size() >= 3 && trimmed.at(0).isDigit()) {
            int i = 1;
            while (i < trimmed.size() && trimmed.at(i).isDigit()) ++i;
            if (i < trimmed.size() && trimmed.at(i) == QChar('.') &&
                i + 1 < trimmed.size() &&
                trimmed.at(i + 1) == QChar(' ')) {
                isNumberedList = true;
            }
        }
        if (isNumberedList) continue;
        ++nonBullet;
        if (trimmed.startsWith(QChar('|'))) sawPipe = true;
    }
    QJsonObject out;
    if (nonBullet == 0) {
        out[QStringLiteral("shape")] = QLatin1String("empty");
        out[QStringLiteral("non_bullet_lines")] = 0;
        return out;
    }
    out[QStringLiteral("shape")] =
        sawPipe ? QLatin1String("table") : QLatin1String("prose");
    out[QStringLiteral("non_bullet_lines")] = nonBullet;
    return out;
}

// ANTS-1882 — filter a duplicate-ids descriptor array (the shape
// produced by `rcComputeDuplicateIds` below) to only entries whose
// `occurrences[]` array contains at least one bullet inside the
// named section. Used by the `roadmap_query` section path so the
// duplicate_ids field is section-scoped (preserves per-section ETag
// invariance — when section B's duplicates change but foo doesn't
// have any duplicates, foo's response doesn't carry them). Returns
// an empty array when no duplicates involve the section.
QJsonArray rcFilterDuplicateIdsForSection(const QJsonArray &dupes,
                                          const QString &sectionSlug) {
    if (dupes.isEmpty() || sectionSlug.isEmpty()) return QJsonArray();
    QJsonArray out;
    for (const auto &v : dupes) {
        const QJsonObject entry = v.toObject();
        const QJsonArray occs =
            entry.value(QStringLiteral("occurrences")).toArray();
        bool relevant = false;
        for (const auto &o : occs) {
            if (o.toObject().value(QStringLiteral("section_slug"))
                    .toString() == sectionSlug) {
                relevant = true;
                break;
            }
        }
        if (relevant) out.append(entry);
    }
    return out;
}

// ANTS-1646 — walk a bullet-cache array and return an array of
// duplicate-ID descriptors. Each descriptor names an ID that
// appeared on more than one bullet (rollups + narrators with empty
// IDs are excluded) and lists the occurrences (section_slug +
// status) so a caller can decide whether the collision is a real
// drift bug or an intentional cross-section tracking cite. Output
// shape per duplicate:
//   { "id": "ANTS-NNNN",
//     "occurrences": [{ "section_slug": "...", "status": "..." }, ...] }
// IDs in the result preserve first-seen order so the array is
// stable across calls on the same cache. The whole array stays
// empty on a clean roadmap; cmdRoadmapQuery's emission gate suppresses
// the field entirely in that case so the envelope shape is unchanged
// for the common path.
//
// ANTS-1688 — two refinements for large legacy-format roadmaps:
//  (1) Correctness: key only on canonical allocated IDs
//      (RoadmapIndex::isCanonicalId). The GFM adapter (ANTS-1428)
//      synthesises 10-char content-hash nonces for bullets without a
//      [PROJ-NNNN] token, and surfaces Obsidian `^anchor` tokens; both
//      previously collided wholesale and surfaced as bogus duplicate
//      IDs (a `35ra39wbn1` reported 7×).
//  (2) Payload shrink: cap occurrences[] at kDuplicateOccurrencesCap
//      and record the dropped tail in a per-ID `truncated_count` so a
//      genuine large collision set can't blow the response-size budget.
QJsonArray rcComputeDuplicateIds(const QJsonArray &bullets) {
    QJsonArray out;
    if (bullets.isEmpty()) return out;
    QHash<QString, QJsonArray> occurrencesById;
    QStringList firstSeenOrder;
    for (const auto &v : bullets) {
        const QJsonObject o = v.toObject();
        const QString id = o.value(QStringLiteral("id")).toString();
        if (id.isEmpty()) continue;   // rollups + narrators
        // ANTS-1688 excluded every non-canonical id, to stop the GFM
        // adapter's 10-char content-hash NONCES over-reporting (a
        // `35ra39wbn1` surfaced as a 7× duplicate and drove the
        // section_index envelope to ~55 KB). ANTS-4546 keeps the nonces out
        // and lets the AUTHORED ids back in, because `synthetic` is the
        // property that actually separates the two — the reader sets it on
        // exactly the ids it invented.
        //
        // What that costs is the field's old frame, "ids that collided past
        // the .roadmap-counter guard", and it is worth it: on a GFM roadmap
        // two bullets leading with the same bold span (`**Photo mode**`,
        // twice in 3D_Engine) BOTH carry that id, roadmap_query said
        // nothing, and roadmap_log then refused `bullet_ambiguous` — the
        // read side handing out an id that provably cannot address either
        // bullet, with the failure arriving at write time. An id that
        // addresses two bullets is what a caller needs to know, which is
        // also what the field's name says.
        if (!RoadmapIndex::isCanonicalId(id) &&
            o.value(QStringLiteral("synthetic")).toBool(false)) continue;
        QJsonObject occ;
        occ[QStringLiteral("section_slug")] =
            o.value(QStringLiteral("section_slug")).toString();
        occ[QStringLiteral("status")] =
            o.value(QStringLiteral("status")).toString();
        if (!occurrencesById.contains(id)) {
            firstSeenOrder.append(id);
        }
        occurrencesById[id].append(occ);
    }
    for (const QString &id : firstSeenOrder) {
        const QJsonArray &occs = occurrencesById.value(id);
        if (occs.size() < 2) continue;
        QJsonObject entry;
        entry[QStringLiteral("id")] = id;
        // ANTS-1688 — emit at most the cap; record any dropped tail.
        if (occs.size() > kDuplicateOccurrencesCap) {
            QJsonArray capped;
            for (int i = 0; i < kDuplicateOccurrencesCap; ++i) {
                capped.append(occs.at(i));
            }
            entry[QStringLiteral("occurrences")] = capped;
            entry[QStringLiteral("truncated_count")] =
                occs.size() - kDuplicateOccurrencesCap;
        } else {
            entry[QStringLiteral("occurrences")] = occs;
        }
        out.append(entry);
    }
    return out;
}

// ANTS-1995 — cap on caller-supplied `note` length before it reaches
// rcScrubLeakedToolXml's lazy [\s\S]*? backtracking regex. A note packed
// with many unclosed <parameter …> openers makes the globalMatch O(n²),
// a same-UID slow-regex DoS via roadmap_log op:flip_batch / annotate.
// 4 KiB is far above any real annotation; bodies (op:append) keep their
// own size handling and are not routed through this cap.
constexpr int kRcMaxNoteChars = 4096;
// ANTS-4841 — op:"set_body" takes a WHOLE body, not a fragment, so the note
// cap refused the long bodies the op exists to rescue. Sized above every body
// the store held when it was set; the scrub stays bounded at this length.
constexpr int kRcMaxSetBodyChars = 65536;

// ANTS-3640 — neutralise a code fence the prose opens and never closes.
//
// Bodies and notes are written as continuation lines indented two spaces
// under their bullet, and that indent saves nobody: CommonMark opens a
// fence at `^ {0,3}(```|~~~)`. So one quoted-but-unclosed fence opener in a body swallows every
// bullet below it until the next stray fence. That is not hypothetical:
// ANTS-3635's body quoted a fence opener, ANTS-3638's quoted another, and
// the pair fenced off ANTS-3637 between them — surfacing two ops later as
// an anchor_unsafe_context refusal naming the innocent bullet.
//
// Only an UNCLOSED opener is escaped. A body quoting a whole balanced code
// block leaves the file well-formed, and quoting one is a legitimate thing
// to do, so it passes through untouched. The escape is CommonMark's
// backslash form — `\``` renders as a literal ``` and opens nothing — and
// it also falls outside `fenceOpenerChar`'s scan, so both readers agree on
// the repaired line.
//
// ANTS-4450 — the scan is MarkdownScan's, not a local toggle. The hand-rolled
// one this replaced disagreed with the walkers on all three rules that decide
// what closes a fence: it `trimmed()`, so any indent opened one; it ignored
// the opener's CHARACTER, so a `~~~` line closed a ``` block; and it ignored
// RUN LENGTH, so a ``` line closed a ```` block. The last was harmless only
// while `fenceMask` was wrong the same way — ANTS-3678 taught it CommonMark
// § 4.5 and left this guard behind, after which a body quoting fence syntax
// was written unescaped and fenced off every bullet under it (ANTS-4823).
static void rcEscapeUnclosedFence(QString &text) {
    if (!text.contains(QLatin1Char('`')) && !text.contains(QLatin1Char('~')))
        return;
    QStringList ls = text.split(QChar('\n'));
    // Loop, because escaping one opener can promote a line that was fence
    // CONTENT into a live opener: a ```` block holding a ``` line is the
    // ordinary way a document quotes fence syntax, and neutralising the outer
    // one exposes the inner. Each pass escapes exactly one line and an escaped
    // line can never open a fence again, so this terminates in at most one
    // pass per line.
    bool changed = false;
    for (;;) {
        int openerLine = -1;   // 1-based line of an unclosed opener, else -1
        MarkdownScan::fenceMask(ls, &openerLine);
        if (openerLine < 1 || openerLine > ls.size()) break;
        QString &l = ls[openerLine - 1];
        // Indent is spaces only — `fenceOpenerChar` accepts no other kind, so
        // the backslash lands immediately before the fence run.
        int at = 0;
        while (at < l.size() && l.at(at) == QLatin1Char(' ')) ++at;
        l.insert(at, QLatin1Char('\\'));
        changed = true;
    }
    if (changed) text = ls.join(QChar('\n'));
}

// ANTS-3640 — the fenced-bullet refusals name the bullet being edited,
// which is never where the fix goes: that bullet is innocent, some earlier
// line opened a fence and swallowed it. Appended to those messages so the
// reader is pointed at the line they actually have to repair. Empty when
// the opener is unknown (older walk results), so the message degrades to
// its pre-ANTS-3640 wording rather than claiming a bogus line.
QString rcFenceOpenerHint(int fenceOpenLine) {
    if (fenceOpenLine < 0) return {};
    return QStringLiteral(" — the fence opens at line %1")
        .arg(fenceOpenLine + 1);
}

// ANTS-1424 / ANTS-1717 — strip leaked tool-call XML wrappers from a
// body/note string before it lands in ROADMAP.md. Some harnesses
// serialise sibling array/object params as literal
// `<parameter name="X">…</parameter>` blocks inside the prose; this
// removes those (and stray `</body>` / `</invoke>` closers), records
// recognised sibling names in `scrubbedNames` so the caller can warn
// that a typed argument was lost, collapses blank-line runs, and trims
// trailing whitespace. Hoisted out of cmdRoadmapLogAppend's local
// lambda (ANTS-1717) so the flip/annotate note path scrubs identically.
void rcScrubLeakedToolXml(QString &text, QStringList &scrubbedNames,
                          int *unnamedRemovals, QStringList *removedFragments) {
    if (text.isEmpty()) return;
    // ANTS-4938 — bounds on the echo. A handful of short fragments answers
    // "what went"; echoing an unbounded set would reproduce inside the warning
    // the very cost the warning is meant to save.
    constexpr int kMaxEchoedFragments = 8;
    constexpr int kMaxFragmentChars   = 120;
    const auto recordFragment = [&](QString frag) {
        if (!removedFragments || frag.isEmpty()) return;
        if (removedFragments->size() >= kMaxEchoedFragments) return;
        frag = frag.simplified();
        if (frag.size() > kMaxFragmentChars) {
            frag.truncate(Utf16Cut::prefixLength(frag, kMaxFragmentChars));
            frag.append(QStringLiteral("…"));
        }
        if (!frag.isEmpty() && !removedFragments->contains(frag))
            removedFragments->append(frag);
    };
    // ANTS-4572 — count only the removals that report themselves nowhere
    // else. A matched pair already surfaces as `lost_parameters`.
    const auto removeCounting = [&](const QRegularExpression &re) {
        if (!unnamedRemovals) { text.remove(re); return; }
        const QString before = text;
        // ANTS-4938 — read the matches BEFORE removing them, so the warning
        // carries the text rather than only a tally of it.
        if (removedFragments) {
            auto mit = re.globalMatch(text);
            while (mit.hasNext()) recordFragment(mit.next().captured(0));
        }
        text.remove(re);
        if (text != before) ++*unnamedRemovals;
    };
    // Matched <parameter name="X">…</parameter> pairs. [\s\S] spans
    // newlines (QRegularExpression '.' doesn't by default).
    // ANTS-7004 — each attribute run is capped at 256 characters, and the
    // unquoted name is possessive. Unbounded, an opener with a long name or
    // no `>` backtracked through every split of the name against the rest,
    // so four 6000-character openers took half a second. A real leaked
    // opener's attributes are a short name; one running past the cap is
    // not read as a tag.
    static const QRegularExpression pairRx(
        QStringLiteral("<parameter\\s+name=(?:\"([^\"]{0,256})\"|"
                       "'([^']{0,256})'|([^\\s>]{1,256}+))[^>]{0,256}>"
                       "[\\s\\S]*?</parameter>"),
        QRegularExpression::CaseInsensitiveOption);
    // ANTS-6643 — a pair ends at a `</parameter>`, so only the text up to the
    // last one is searched. An opener after it would scan to the end and fail,
    // and a body full of unclosed openers made that quadratic.
    static const QLatin1String kCloseTag("</parameter>");
    const qsizetype lastClose = text.lastIndexOf(kCloseTag, -1, Qt::CaseInsensitive);
    if (lastClose >= 0) {
        const qsizetype pairsEnd = lastClose + kCloseTag.size();
        QString pairs = text.left(pairsEnd);
        auto it = pairRx.globalMatch(pairs);
        while (it.hasNext()) {
            const auto m = it.next();
            QString name = m.captured(1);
            if (name.isEmpty()) name = m.captured(2);
            if (name.isEmpty()) name = m.captured(3);
            if (!name.isEmpty() && !scrubbedNames.contains(name)) {
                scrubbedNames.append(name);
            }
        }
        pairs.remove(pairRx);
        text = pairs + text.mid(pairsEnd);
    }
    static const QRegularExpression reOrphanOpen(
        QStringLiteral("<parameter\\s+name=[^>]{0,256}>"),   // ANTS-7004 cap
        QRegularExpression::CaseInsensitiveOption);
    removeCounting(reOrphanOpen);
    static const QRegularExpression reOrphanClose(
        QStringLiteral("</parameter>"),
        QRegularExpression::CaseInsensitiveOption);
    removeCounting(reOrphanClose);
    static const QRegularExpression reStrayBody(
        QStringLiteral("</body>"),
        QRegularExpression::CaseInsensitiveOption);
    removeCounting(reStrayBody);
    static const QRegularExpression reCloseTag(
        QStringLiteral("</invoke>"),
        QRegularExpression::CaseInsensitiveOption);
    removeCounting(reCloseTag);
    static const QRegularExpression reBlankRun(QStringLiteral("\\n{3,}"));
    text.replace(reBlankRun, QStringLiteral("\n\n"));
    QStringList ls = text.split(QChar('\n'));
    for (QString &l : ls) {
        while (!l.isEmpty() && (l.endsWith(QChar(' ')) ||
                                l.endsWith(QChar('\t')))) {
            l.chop(1);
        }
    }
    text = ls.join(QChar('\n'));
    // ANTS-3703 — a bare XML-ish tag sitting at the very START or END of the
    // text is leakage, not prose: a truncated tool-call wrapper is the
    // commonest shape a leak takes, and a stray `</note>` reached ROADMAP.md
    // verbatim before this. Only the edges are stripped; markup mid-sentence
    // is legitimate prose and stays untouched. Looped so a doubled leak
    // (`</note></invoke>`) clears in one call.
    static const QRegularExpression reEdgeTag(
        QStringLiteral("\\A\\s*</?[a-z][a-z0-9_-]*\\s*>|"
                       "</?[a-z][a-z0-9_-]*\\s*>\\s*\\z"),
        QRegularExpression::CaseInsensitiveOption);
    // ANTS-4609 — peeling the CLOSING tag off the edge exposes the OPENING
    // half of the same pair, alone on its line with its scalar: `<compact>true`
    // survived the loop above, because by then the trailing token is `true` and
    // not a tag. A half-scrub is worse than none — the caller reads ok:true on a
    // verb documented to scrub and never re-reads the file. So an opening tag is
    // the same token class as a closing one; what bounds it is the SHAPE of the
    // rest of the line. Only a lone scalar after the tag marks a leaked
    // parameter, so `<div> wrapper is the culprit` is prose and stays.
    static const QRegularExpression reEdgeOpenScalarLine(
        QStringLiteral("\\A\\s*<[a-z][a-z0-9_-]*\\s*>[^\\s`<>]*[ \\t]*(?:\\n|\\z)|"
                       "(?:\\A|\\n)[ \\t]*<[a-z][a-z0-9_-]*\\s*>[^\\s`<>]*\\s*\\z"),
        QRegularExpression::CaseInsensitiveOption);
    for (;;) {
        const QString before = text;  // NOLINT(performance-unnecessary-copy-initialization): text changes below
        removeCounting(reEdgeTag);
        removeCounting(reEdgeOpenScalarLine);
        if (text == before) break;
    }
    rcEscapeUnclosedFence(text);   // ANTS-3640
    while (text.endsWith(QChar('\n'))) text.chop(1);
}

// ANTS-3417 — strip trailing spaces/tabs from an emitted roadmap line so
// the writer's output is pre-commit-clean by construction. Without it, an
// empty body/note continuation line renders as the bare 2-space hang indent
// ("  ") — trailing whitespace that the ubiquitous trim-trailing-whitespace
// pre-commit hook rejects, forcing a re-stage + re-commit after every write.
QString rcRightStrip(QString s) {
    while (s.endsWith(QLatin1Char(' ')) || s.endsWith(QLatin1Char('\t')))
        s.chop(1);
    return s;
}

// ANTS-3702 — `bytes_written` must mean the same thing on every roadmap_log
// op: the bytes this operation ADDED to ROADMAP.md. op:append reported the
// appended bullet (a delta), but every whole-file-rewrite op — flip,
// flip_batch, amend_body and the pass-heading variants — reported the size of
// the rewritten file, so six short annotate-only notes came back as a 459 KB
// write and the field could not serve the cheap "did this write roughly what
// I asked?" check it invites. The whole-file figure is still reported, as
// `file_bytes`. A pure status flip legitimately writes 0 added bytes (the
// emoji swap is byte-for-byte the same width) — that is the honest number.
//
// ANTS-3723 — the same helper now serves changelog_log, which had the other
// convention on every op: a ~700-byte entry came back as 1150003, CHANGELOG.md's
// exact size, with no `file_bytes` to disambiguate. Identical field names
// carrying opposite meanings across two sibling verbs is worse than either
// convention alone, because the reason a session trusts one number is that the
// pair agree. ANTS-3702 fixed this inside roadmap_log and stopped at that verb.
//
// ANTS-3724 — spec_log was the last write verb on the old convention; it now
// routes through here too, so every ROADMAP/CHANGELOG/spec write reports the
// same two fields with the same meanings.
void rcSetWriteBytes(QJsonObject &out, qint64 before, qint64 after) {
    out[QStringLiteral("bytes_written")] = after - before;
    out[QStringLiteral("file_bytes")]    = after;
}

// Where the body starting at `from` ends: the first non-blank line that starts
// in column 0 (the next bullet / heading / `---`), or EOF. Blank lines inside
// the body are spanned, so a multi-paragraph body or a blank-line-separated
// nested list stays one body.
static int rcBodyEnd(const QStringList &lines, int from) {
    int end = from;
    while (end < lines.size()) {
        const QString &ln = lines.at(end);
        if (!ln.isEmpty() && !ln.at(0).isSpace()) break;
        ++end;
    }
    return end;
}

// ANTS-1717/1793 — append `note` as indented continuation line(s) at
// the end of the body of the bullet whose headline sits at
// `headlineLine`. Format-agnostic: the body of both ants-v1 and
// GFM-task-list bullets is the indented continuation run rcBodyEnd()
// bounds. The note inherits the bullet's
// existing continuation indent when it has one, else a 2-space hang
// (matching op:"append"'s body treatment). Blank lines inside a
// multi-line note stay blank (no trailing-space lint). Returns the
// 0-based index of the first inserted line.
//
// ANTS-3440 — retry idempotency: when the exact rendered note already
// occupies the trailing body lines immediately before the insertion
// point, the append is skipped and `*alreadyPresent` (when supplied) is
// set true; the return value then points at the first line of the
// existing copy. See the dedup rationale block below.
int appendBodyNote(QStringList &lines, int headlineLine,
                   const QString &note, bool *alreadyPresent) {
    if (alreadyPresent) *alreadyPresent = false;
    // ANTS-3696 — the note goes after the WHOLE body, not its first
    // paragraph, so the `Kind:`/`Source:` trailer never sits below it.
    int insertAt = rcBodyEnd(lines, headlineLine + 1);
    // The indent of the first non-blank body line, if it has one.
    QString indent = QStringLiteral("  ");
    for (int i = headlineLine + 1; i < insertAt; ++i) {
        const QString &ln = lines.at(i);
        if (ln.trimmed().isEmpty()) continue;
        int w = 0;
        while (w < ln.size() && ln.at(w) == QLatin1Char(' ')) ++w;
        if (w > 0) indent = ln.left(w);
        break;
    }
    // Back up over the blank line(s) separating this bullet from the next, so
    // the note lands against the last real body line rather than adrift in
    // the gap (where the bullet walkers would read it as a sibling's).
    while (insertAt > headlineLine + 1 &&
           lines.at(insertAt - 1).trimmed().isEmpty()) {
        --insertAt;
    }
    const QStringList noteLines = note.split(QChar('\n'));
    // Render each note line exactly as it will be written, so the dedup
    // compare below is byte-exact against a previously-appended copy.
    // ANTS-3417 — a whitespace-only note line collapses to "" (no dangling
    // indent); a real line is right-stripped so no trailing whitespace
    // reaches ROADMAP.md.
    QStringList rendered;
    rendered.reserve(noteLines.size());
    for (const QString &nl : noteLines) {
        rendered.append(nl.trimmed().isEmpty()
                            ? QString()
                            : rcRightStrip(indent + nl));
    }
    // ANTS-3440 — retry idempotency. A flip/annotate that committed to
    // disk but surfaced to the caller as a (client-side) transport
    // timeout gets retried; the status flip is naturally idempotent
    // (emoji→same emoji) but a second note append is not. If the exact
    // rendered note already occupies the trailing body lines immediately
    // before the insertion point, this IS that retry — skip the insert
    // and report it, so the resolution note is never duplicated. The
    // compare is byte-exact and bounded to this bullet's body (blockStart
    // must stay at/after the first body line), so a legitimately different
    // note (new date, reworded) never false-dedups.
    const int blockStart = insertAt - static_cast<int>(rendered.size());
    if (blockStart >= headlineLine + 1) {
        bool identical = true;
        for (int k = 0; k < rendered.size(); ++k) {
            if (lines.at(blockStart + k) != rendered.at(k)) {
                identical = false;
                break;
            }
        }
        if (identical) {
            if (alreadyPresent) *alreadyPresent = true;
            return blockStart;
        }
    }
    for (int k = 0; k < rendered.size(); ++k) {
        lines.insert(insertAt + k, rendered.at(k));
    }
    return insertAt;
}

// ANTS-3406 — replace the substring `oldText` with `newText` inside the
// continuation body of the bullet whose headline sits at `headlineLine`.
// The body span is the run rcBodyEnd() bounds, as for appendBodyNote(), so a
// match can never leak into a sibling bullet or touch the headline. Requires
// exactly one occurrence across the span: returns the total count found;
// only on a unique match (count == 1) is the replacement applied in place,
// *matchedLine set to the 0-based line the match STARTS on, and *wrapped
// set to whether it spanned a line break. On a 0- or multi-match `lines`
// is left untouched so the caller can refuse without a rollback.
// `oldText` must be non-empty (the caller enforces this) and is matched
// verbatim (case-sensitive) apart from its whitespace runs — ANTS-4550
// gives those WrapMatch's wrapped rule, so a phrase straddling the ~70-col
// hard wrap is reached, on a second pass taken only when the exact match
// found nothing.
int amendBodyExact(QStringList &lines, int headlineLine,
                   const QString &oldText, const QString &newText,
                   int *matchedLine, bool *wrapped) {
    if (wrapped) *wrapped = false;
    // ANTS-3467 — spanning blank lines reaches a blank-line-separated nested
    // sub-list; blank lines hold no oldText, so that is safe.
    const int spanEnd = rcBodyEnd(lines, headlineLine + 1);
    const int spanStart = headlineLine + 1;
    if (spanEnd <= spanStart) return 0;

    // ANTS-4550 — the match itself is WrapMatch's, exact pass first and the
    // wrapped pass only on a miss. Matching the joined span rather than each
    // line in turn is what lets a phrase straddling the ~70-col hard wrap be
    // amended in one call instead of N single-line calls whose joint result
    // is checked by nothing (the ANTS-4097 hazard). Indent::MatchLineIndent
    // keeps ANTS-3752's rule for a multi-line `newText`.
    const QStringList span = lines.mid(spanStart, spanEnd - spanStart);
    const WrapMatch::Patch p = WrapMatch::patchOnce(
        span.join(QLatin1Char('\n')), oldText, newText,
        WrapMatch::Indent::MatchLineIndent);
    // ANTS-4612 — a wrapped hit whose span crosses a structured line (column
    // alignment, a new list item) is a block, not a hard wrap. -1 rather than
    // 0: the phrase WAS
    // found, and reporting it absent sends the caller hunting for text that is
    // there. `lines` is untouched, so the caller refuses without a rollback.
    if (p.structuredBlock) return -1;
    if (p.hits != 1) return p.hits;   // 0 → not found, >1 → ambiguous

    // Splice the patched span back. A wrapped match re-flows the lines it
    // spanned into one, so the line COUNT can shrink — every index the
    // caller uses afterwards is derived from the list below, not carried
    // across this call.
    const QStringList patched = p.text.split(QLatin1Char('\n'));
    for (int i = spanEnd - 1; i >= spanStart; --i) lines.removeAt(i);
    for (int i = 0; i < patched.size(); ++i)
        lines.insert(spanStart + i, patched.at(i));

    if (matchedLine) *matchedLine = spanStart + p.line;
    if (wrapped)     *wrapped     = p.wrapped;
    return 1;
}

// ANTS-1462 — render a header-inventory envelope from a built
// RoadmapIndex. Used by cmdRoadmapQuery as a fall-through when the
// bullet parser yields zero entries but the file still has ##/###
// headings (RetroArch-style table-plus-sections roadmaps). The
// envelope mirrors the section_index-mode response shape so
// callers can branch on `mode` alone. Inventory capped at
// kHeaderInventoryMax to defend against a malformed file with
// thousands of headings; overflow drops the tail and the envelope
// carries truncated:true.
constexpr int kHeaderInventoryMax = 200;

QJsonObject buildHeaderInventoryEnvelope(
    const QVector<RoadmapIndex::Section> &index,
    const QString &path,
    qint64 bytes,
    bool syncRequested) {
    QJsonObject env;
    env["ok"]    = true;
    env["mode"]  = QStringLiteral("header_inventory_fallback");
    env["path"]  = path;
    env["bytes"] = bytes;
    QJsonArray sections;
    const int cap = qMin(index.size(), kHeaderInventoryMax);
    for (int i = 0; i < cap; ++i) {
        const RoadmapIndex::Section &s = index.at(i);
        QJsonObject o;
        o["slug"]     = s.slug;
        o["headline"] = s.headingText;
        o["level"]    = s.level;
        sections.append(o);
    }
    env["sections"]        = sections;
    env["count"]           = cap;
    env["truncated"]       = (index.size() > kHeaderInventoryMax);
    env["hint"]            = QStringLiteral(
        "no GFM/Ants-v1 bullets parsed; section inventory "
        "emitted instead — use Read for the full markdown.");
    env["expected_format"] = kUnrecognisedFormatExpected();
    // ANTS-4860 — this is a THIRD return arm, and ANTS-4730's contract is
    // that an absent `sync_checked` means only that check_sync was not
    // requested. Answering it here keeps that true on every arm: the two
    // the ANTS-4818 comment enumerates are not all of them, and a caller
    // who asked and got nothing back was left reading their own omission.
    // Nothing parsed, so there are no bullets to compare against the store.
    if (syncRequested) {
        env["sync_checked"] = false;
        env["sync_not_checked_reason"] = QStringLiteral(
            "header_inventory_fallback: no bullets parsed, so there is "
            "nothing to compare against the store");
    }
    return env;
}

// ANTS-3388 — structural signature for `<verb> <path>`-template bullets
// (e.g. "Author src/mame_curator/<mod>/spec.md"), whose discriminating
// tokens are all paths/filenames the clustering denoiser strips — leaving
// them un-clusterable by shared-token overlap. The signature keeps the
// leading verb + the first and last path segments + segment count, so
// per-module template bullets that vary only in a middle path segment
// share it, while a different template (different verb / root / leaf /
// depth) does not. Empty when the headline is not template-shaped (no
// alphabetic leading verb, or no multi-segment path token). Cheap: one
// normalise + split, computed once per bullet.
QString rcStructuralStem(const QString &headline) {
    const QStringList toks = RoadmapParse::normaliseHeadline(headline)
                                 .split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (toks.size() < 2) return {};
    const QString &verb = toks.first();
    for (const QChar c : verb)
        if (!c.isLetter()) return {};   // a real action word, not a path/number
    for (int i = 1; i < toks.size(); ++i) {
        if (!toks[i].contains(QLatin1Char('/'))) continue;
        const QStringList segs =
            toks[i].split(QLatin1Char('/'), Qt::SkipEmptyParts);
        if (segs.size() < 2) continue;
        return verb + QLatin1Char('|') + segs.first() + QLatin1Char('|') +
               segs.last() + QLatin1Char('|') + QString::number(segs.size());
    }
    return {};   // no path token ⟹ not a <verb> <path> template
}

// ANTS-3387 — classify a roadmap id/locator token that is bracket-token
// SHAPED (a `<prefix>-<digits>` id, as authored in `[PREFIX-NNNN]`) but
// fails the canonical PROJ-NNNN gate — the letter-led
// `[A-Za-z][A-Za-z0-9_-]*-\d+` of roadmap-format.md § 3.5.1 (ANTS-1405
// INV-4). A token like `3D_E-0022` (digit-leading prefix) never parses as
// a project id, so the parser assigns that bullet a synthetic content-hash
// id and the authored token is unaddressable on BOTH the read (id/ids) and
// write (flip/annotate) locator paths. Returning a bare found:false /
// bullet_not_found reads as "the item vanished"; callers use this to emit
// a targeted bad_id_format that names the real cause. Returns true iff the
// token is id-ISH but non-canonical (the only divergence from the gate is a
// non-letter lead char), so a genuinely-absent conforming id (INV-4) and a
// non-id-shaped string both correctly return false.
bool rcIsNonconformingIdToken(const QString &tok) {
    static const QRegularExpression kIdIsh(
        QStringLiteral("^[A-Za-z0-9][A-Za-z0-9_-]*-\\d+$"));
    // ANTS-3492 — kCanonical widens to "contains a letter" (3D_E-0042 is
    // canonical); kIdIsh above stays digit-permissive — do NOT widen it, or
    // this guard collapses to X && !X ≡ always-false. A letter-free id-shaped
    // token (2026-07) stays non-canonical → bad_id_format, as before.
    static const QRegularExpression kCanonical(QLatin1Char('^')
        + RoadmapParse::idPrefixPattern() + QStringLiteral("-\\d+$"));
    return kIdIsh.match(tok).hasMatch() &&
           !kCanonical.match(tok).hasMatch();
}

// ANTS-1922 — token-Jaccard ratio of two already-tokenised headlines,
// or -1.0 when fewer than `minShared` tokens overlap (the stop-word
// floor: a sub-floor pair returns -1.0, which fails every caller's
// `>=` threshold, so callers apply ONLY their ratio threshold and must
// not re-implement a separate count check). 2nd call-site of the
// rcComputePossibleDuplicates scoring (Rule-of-Three extract); the
// dup-detector keeps its 0.60 gate, bundles clustering uses 0.50, the
// ✅-sibling check uses 0.60.
double rcHeadlineJaccard(const QSet<QString> &tokA,
                         const QSet<QString> &tokB,
                         int minShared) {
    if (tokA.isEmpty() || tokB.isEmpty()) return -1.0;
    const QSet<QString> &small = (tokA.size() <= tokB.size()) ? tokA : tokB;
    const QSet<QString> &large = (tokA.size() <= tokB.size()) ? tokB : tokA;
    int inter = 0;
    for (const QString &t : small) {
        if (large.contains(t)) ++inter;
    }
    if (inter < minShared) return -1.0;
    const int uni = tokA.size() + tokB.size() - inter;
    if (uni <= 0) return -1.0;
    return static_cast<double>(inter) / uni;
}

namespace {
QSet<QString> rcTokenSet(const QString &norm) {
    const QStringList list = norm.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    return QSet<QString>(list.begin(), list.end());
}
// A token set as one hashable key: equal sets give equal keys.
QString rcTokenKey(const QSet<QString> &tokens) {
    QStringList sorted(tokens.begin(), tokens.end());
    sorted.sort();
    return sorted.join(QLatin1Char(' '));
}
}  // namespace

RcHeadlineIndex rcHeadlineIndex(const QVector<RoadmapParse::BulletRecord> &existing) {
    RcHeadlineIndex ix;
    ix.entries.reserve(existing.size());
    for (const auto &rec : existing) {
        if (rec.headline.isEmpty()) continue;
        const QString norm = RoadmapParse::normaliseHeadline(rec.headline);
        if (norm.isEmpty()) continue;
        RcHeadlineIndex::Entry e{rec.id, rec.headline, RoadmapParse::fnv1a64(norm),
                                 rcTokenSet(norm)};
        const int at = int(ix.entries.size());
        if (!ix.firstByHash.contains(e.hash))   // the first holder answers
            ix.firstByHash.insert(e.hash, at);
        const QString key = rcTokenKey(e.tokens);
        if (!ix.firstByTokens.contains(key))
            ix.firstByTokens.insert(key, at);
        ix.entries.append(std::move(e));
    }
    return ix;
}

// ANTS-4487 § 4.5 — the exact-match refusal (contract in
// remotecontrol_internal.h), unlike the advisory list below. The advisory
// scores 100 on an equal normalised hash, or on a token Jaccard that rounds
// to 1.00; below 199 distinct tokens only equal token sets round that high
// (198/199 rounds to 99), so two lookups answer it. ANTS-7352.
QString rcExactDuplicateId(const RcHeadlineIndex &ix, const QString &newHeadline) {
    const QString norm = RoadmapParse::normaliseHeadline(newHeadline);
    if (norm.isEmpty()) return {};
    const QSet<QString> tokens = rcTokenSet(norm);
    if (tokens.isEmpty()) return {};
    if (tokens.size() >= 199) {
        for (const QJsonValue &v : rcComputePossibleDuplicates(ix, newHeadline)) {
            const QJsonObject o = v.toObject();
            if (o.value(QStringLiteral("score")).toInt() == 100)
                return o.value(QStringLiteral("id")).toString();
        }
        return {};
    }
    const int byHash   = ix.firstByHash.value(RoadmapParse::fnv1a64(norm), -1);
    const int byTokens = ix.firstByTokens.value(rcTokenKey(tokens), -1);
    const int hit = byHash < 0 ? byTokens
                  : byTokens < 0 ? byHash : std::min(byHash, byTokens);
    return hit < 0 ? QString() : ix.entries.at(hit).id;
}

QString rcExactDuplicateId(const QVector<RoadmapParse::BulletRecord> &existing,
                           const QString &newHeadline) {
    return rcExactDuplicateId(rcHeadlineIndex(existing), newHeadline);
}

// ANTS-2043 — soft near-duplicate CONTENT detector for op:append /
// append_batch. Ants already flags exact duplicate IDs
// (rcComputeDuplicateIds, canonical-ID collisions); this catches two
// bullets that *say* nearly the same thing so a caller doesn't re-file
// an existing item. Reuses the existing normalise + hash machinery: an
// exact normalised-headline match scores 100; otherwise a token Jaccard
// overlap (shared tokens / union of tokens) gates at 60 % with a
// ≥2-shared-token floor so two short headlines sharing a stop-word pair
// don't false-fire. Non-blocking — the verb still appends; the result
// is an advisory list returned in the success envelope. Top 5 by score.
QJsonArray rcComputePossibleDuplicates(
        const QVector<RoadmapParse::BulletRecord> &existing,
        const QString &newHeadline) {
    return rcComputePossibleDuplicates(rcHeadlineIndex(existing), newHeadline);
}

QJsonArray rcComputePossibleDuplicates(const RcHeadlineIndex &ix,
                                       const QString &newHeadline) {
    const QString normNew = RoadmapParse::normaliseHeadline(newHeadline);
    if (normNew.isEmpty()) return {};
    const quint64 hashNew = RoadmapParse::fnv1a64(normNew);
    const QSet<QString> tokNew = rcTokenSet(normNew);
    if (tokNew.isEmpty()) return {};

    struct Cand { QString id; QString headline; int score = 0; };
    QVector<Cand> cands;
    for (const RcHeadlineIndex::Entry &rec : ix.entries) {
        int score = 0;
        if (rec.hash == hashNew) {
            score = 100;  // exact normalised match
        } else {
            const QSet<QString> &tokEx = rec.tokens;
            // ANTS-1922 — extracted scoring (was an inline inter/uni loop
            // + ≥2-token floor + 0.60 gate here). rcHeadlineJaccard returns
            // -1.0 below the floor, so the >= 0.60 test subsumes the old
            // `inter >= 2` guard; behaviour is unchanged.
            const double jac = rcHeadlineJaccard(tokNew, tokEx);
            if (jac >= 0.60) {
                score = static_cast<int>(std::lround(jac * 100.0));
            }
        }
        if (score > 0) cands.append({rec.id, rec.headline, score});
    }
    std::sort(cands.begin(), cands.end(),
              [](const Cand &a, const Cand &b) { return a.score > b.score; });
    QJsonArray out;
    const int cap = std::min<int>(cands.size(), 5);
    for (int i = 0; i < cap; ++i) {
        // Collapse multi-line headlines + bound the echo (parity with
        // headline_oneline; keeps the advisory payload small).
        QString hl = rcHeadlineOneline(cands[i].headline);
        if (hl.size() > 120) {
            hl.truncate(Utf16Cut::prefixLength(hl, 119));
            hl.append(QChar(0x2026));
        }
        QJsonObject o;
        o["id"]       = cands[i].id;
        o["headline"] = hl;
        o["score"]    = cands[i].score;
        out.append(o);
    }
    return out;
}

// ANTS-3378 — the single canonical headline a GFM bullet is reported by.
// The write-path walker (walkGfmBullets) stores the RAW post-checkbox
// head: `**AX11. Audio device hot-swap** — automatically re-route audio`,
// markdown emphasis + bold-ID label + em-dash tail intact. roadmap_query
// (roadmapparse.cpp) reports a *de-marked-up* headline: the
// post-em-dash prose when a `**ID** — text` split exists, else the bold
// span / plain head, in both cases with the `**` emphasis and any trailing
// caret anchor removed. A caller copies THAT token, so the flip headline
// locator must derive the same form, with the reader's splitOnEmDash +
// stripTrailingCaretAnchor. `rawHead` is a walker's trimmed head, so a
// separator always has text after it.
QString rcGfmCanonicalHeadline(const QString &rawHead) {
    const QString tail = RoadmapParse::splitOnEmDash(rawHead);
    QString s = tail.isEmpty() ? rawHead : tail;  // post-em-dash prose
    s.remove(QStringLiteral("**"));          // de-markup
    return RoadmapParse::stripTrailingCaretAnchor(s).trimmed();
}

// ANTS-3378 — every distinct headline form the flip locator will accept
// for one GFM bullet. A caller may pass the canonical headline
// roadmap_query reports (the common case the old matcher missed), but the
// legacy raw head, the de-marked-up whole head, and the bold-ID label all
// stay valid. Returns normalised match hashes; the matcher tests the
// locator's hash for membership.
QSet<quint64> rcGfmHeadlineMatchHashes(const QString &rawHead,
                                       const QString &boldId) {
    QSet<quint64> hashes;
    auto add = [&](const QString &s) {
        const QString n = RoadmapParse::normaliseHeadline(RoadmapParse::stripTrailingCaretAnchor(s));
        if (!n.isEmpty()) hashes.insert(RoadmapParse::fnv1a64(n));
    };
    add(rawHead);                                  // legacy raw head
    QString deMark = rawHead;
    deMark.remove(QStringLiteral("**"));
    add(deMark);                                   // de-marked whole head
    add(rcGfmCanonicalHeadline(rawHead));          // post-em-dash prose
    if (!boldId.isEmpty()) add(boldId);            // bold-ID label
    return hashes;
}


// ANTS-4404 — fence extents are MarkdownScan's (ANTS-3603), never a local
// `trimmed().startsWith("```")` toggle. The hand-rolled test both walkers
// carried was wrong the same two ways ANTS-4403 removed from the migration
// walk: it ignored CommonMark § 4.5, which forbids a backtick in a BACKTICK
// fence's info string precisely so that ```` ```python ```` — how a document
// quotes fence syntax — stays a paragraph (ANTS-3655); and it bounded the
// indent nowhere.
//
// Unlike the migration's, these two feed `insideFenced`, which every
// roadmap_log write op consults. So the cost here was not a short read but a
// WRITE OUTAGE: one qualifying line at this project's own ROADMAP.md:31099
// opened a fence nothing closed, and flip / flip_batch / annotate /
// amend_body / amend_headline then refused anchor_unsafe_context on every
// bullet below it — naming that innocent line as the cause.
static QVector<bool> rcFenceExtents(const QStringList &lines) {
    return MarkdownScan::fenceMask(lines);
}

// Opening line of the masked run each line belongs to, -1 outside a fence.
// A maximal masked run is one fenced block, opener .. closer; an unterminated
// opener runs to end-of-input, the same leniency the local scanners had.
// Derived from the mask rather than re-scanned, so the opener rule is stated
// once — the shape ANTS-4403 settled on in roadmapmigrate.cpp's walkSource().
static QVector<int> rcFenceOpenerOf(const QVector<bool> &fenced) {
    QVector<int> openerOf(fenced.size(), -1);
    for (int i = 0; i < fenced.size(); ++i) {
        if (!fenced.at(i)) continue;
        int j = i;
        while (j + 1 < fenced.size() && fenced.at(j + 1)) ++j;
        for (int k = i; k <= j; ++k) openerOf[k] = i;
        i = j;
    }
    return openerOf;
}

// ANTS-4823 repair 2 — a fence opened inside one bullet's body ends with that
// body. It cannot reach a LATER bullet.
//
// The write-side guard (rcEscapeUnclosedFence) and the opener hint only cover
// text written THROUGH the verb. A hand-written or legacy roadmap can still
// carry a body that opens a fence and never closes it, and the whole-file mask
// then reads every bullet below it as fenced — so one bad body made most of the
// file unwritable and the refusal named an innocent bullet.
//
// A bullet's body is a bounded region: the continuation lines indented under
// it, ending at the first following line that is neither blank nor indented.
// A fence opened inside one cannot legitimately enclose anything past that
// boundary, so masking beyond it is dropped.
//
// A fence opened in SECTION PROSE is left alone: it is inside no bullet's body,
// and a bullet under it is genuinely fenced. That is the case
// tests/features/roadmap_log_fence_span INV-2 pins, and this must not weaken
// it — which is why the test is on the opener's position, not on whether the
// fence happens to be unterminated.
template <typename Bullet>
static void rcScopeFencesToBullets(const QStringList &lines, QVector<Bullet> &bullets) {
    if (bullets.isEmpty()) return;
    // Lines belonging to some bullet's body. The bullet's own line is excluded
    // — it starts with "- ", so it can never be the fence opener.
    QVector<bool> inBody(lines.size(), false);
    for (const Bullet &b : bullets) {
        const int end = rcBodyEnd(lines, b.firstLine + 1);
        for (int i = b.firstLine + 1; i < end; ++i) inBody[i] = true;
    }
    for (Bullet &b : bullets) {
        if (!b.insideFenced || b.fenceOpenLine < 0) continue;
        if (!inBody.value(b.fenceOpenLine)) continue;
        b.insideFenced  = false;
        b.fenceOpenLine = -1;
    }
}

QVector<GfmBullet> walkGfmBullets(const QStringList &lines,
                                  const RoadmapParse::IdFormat &fmt) {
    QVector<GfmBullet> out;
    // ANTS-3771 § 2.5 — compiled once per walk, never per bullet.
    QRegularExpression declRx;
    bool haveDecl = false;
    if (!fmt.pattern.isEmpty() &&
        fmt.pattern.toUtf8().size() <= RoadmapParse::kIdFormatPatternMaxBytes) {
        declRx.setPattern(fmt.pattern);
        if (declRx.isValid()) { declRx.optimize(); haveDecl = true; }
    }
    const QVector<bool> fenced = rcFenceExtents(lines);
    const QVector<int>  openerOf = rcFenceOpenerOf(fenced);
    for (int i = 0; i < lines.size(); ++i) {
        const QString &ln = lines.at(i);
        if (!ln.startsWith(QStringLiteral("- [ ]")) &&
            !ln.startsWith(QStringLiteral("- [x]")) &&
            !ln.startsWith(QStringLiteral("- [X]"))) {
            continue;
        }
        GfmBullet b;
        b.firstLine     = i;
        b.headlineLine  = i;
        b.insideFenced  = fenced.value(i);
        b.fenceOpenLine = fenced.value(i) ? openerOf.value(i, -1) : -1;

        // Parse status from checkbox char.
        const QChar cb = ln.size() > 3 ? ln.at(3) : QChar(' ');
        if (cb == QLatin1Char('x') || cb == QLatin1Char('X')) {
            b.status = QStringLiteral("✅");
        } else {
            b.status = QStringLiteral("📋");
        }
        // Head = post-`- [ ] ` strip (6 chars; tolerate missing space).
        QString head = ln.mid(5).trimmed();
        // Inline emoji prefix overrides checkbox state.
        auto tryStrip = [&](const char *emoji) {
            const QString e = QString::fromUtf8(emoji);
            if (head.startsWith(e)) {
                b.status = e;
                head.remove(0, e.size());
                while (!head.isEmpty() && head.front().isSpace())
                    head.remove(0, 1);
                return true;
            }
            return false;
        };
        for (const LifecycleStatus &st : kStatuses)
            if (tryStrip(st.glyph)) break;

        QString boldId;
        if (RoadmapParse::extractBoldId(head, &boldId)) {
            b.boldId = boldId;
            // ANTS-3771 — the same resolution fillBulletRecord() performs, on
            // the same input (extractBoldId's output, trailing `.` chopped and
            // trimmed). Capture group 1 when the pattern has
            // one, else the whole match; an empty resolution is no match, so
            // an id is never emptied (§ 5).
            if (haveDecl) {
                const auto m = declRx.match(boldId);
                if (m.hasMatch()) {
                    const QString cand =
                        (declRx.captureCount() >= 1 ? m.captured(1)
                                                    : m.captured(0)).trimmed();
                    if (!cand.isEmpty()) b.boldId = cand;
                }
            }
        }
        b.headline = head;
        b.anchor   = RoadmapParse::extractCaretAnchor(ln);

        // Walk continuation lines (2-space indent, non-metadata) to
        // find the last headline-content line. Stops at blank, next
        // bullet, or a metadata key. The headline content line is the
        // anchor injection target.
        static const QRegularExpression rxMeta(QStringLiteral(
            "^\\s+\\*\\*?(Lanes|Kind|Source|Layman|Evidence)"
            ":\\*?\\*?"));
        for (int j = i + 1; j < lines.size(); ++j) {
            const QString &cont = lines.at(j);
            if (cont.trimmed().isEmpty()) break;
            if (cont.startsWith(QStringLiteral("- ")) ||
                cont.startsWith(QStringLiteral("* "))) break;
            if (!cont.startsWith(QLatin1Char(' '))) break;
            if (rxMeta.match(cont).hasMatch()) break;
            b.headlineLine = j;
            // anchor on a continuation line wins over the checkbox
            // line (per spec § Anchor placement, anchor goes on the
            // *last* line of the headline content).
            const QString contAnchor = RoadmapParse::extractCaretAnchor(cont);
            if (!contAnchor.isEmpty()) b.anchor = contAnchor;
        }
        out.append(b);
    }
    rcScopeFencesToBullets(lines, out);
    return out;
}

// Apply a status flip + (optional) anchor injection to `lines` in
// place. The bullet must be located in `lines` already.
//
// statusEmoji is the target Ants emoji ("✅"/"📋"/"🚧"/"💭"/"🚫"); the
// adapter encodes ✅ as `[x]`, 🚫 as `[x] 🚫` (ANTS-4977), and the other
// three as `[ ]` + (for 🚧/💭) an inline emoji prefix. Existing inline emoji prefixes are
// stripped before re-emission so the line carries exactly the
// requested status state.
//
// anchorToInject is non-empty iff the locator decided anchor
// injection is required (neither bold-ID nor existing anchor).
void applyGfmFlip(QStringList &lines,
                  const GfmBullet &b,
                  const QString &statusEmoji,
                  const QString &anchorToInject) {
    // 1) Rewrite the checkbox line. The line shape is
    //    `- [ ]<space><possible-inline-emoji><space><headline>`
    // or `- [x]<space><headline>`. Strip the checkbox and any
    // leading status emoji from `head`, then re-emit per
    // `statusEmoji`.
    QString line = lines.at(b.firstLine);
    QString head;
    if (line.size() >= 5) head = line.mid(5);
    // Trim a leading space to normalise — re-added on emit.
    while (!head.isEmpty() && head.front().isSpace()) head.remove(0, 1);
    // Strip any inline status emoji prefix.
    for (const LifecycleStatus &st : kStatuses) {
        const QString e = QString::fromUtf8(st.glyph);
        if (head.startsWith(e)) {
            head.remove(0, e.size());
            while (!head.isEmpty() && head.front().isSpace())
                head.remove(0, 1);
            break;
        }
    }
    // Build the new line.
    QString rewritten;
    if (statusEmoji == QStringLiteral("✅")) {
        rewritten = QStringLiteral("- [x] ") + head;
    } else if (statusEmoji == QStringLiteral("📋")) {
        rewritten = QStringLiteral("- [ ] ") + head;
    } else if (statusEmoji == QString::fromUtf8(RoadmapParse::kEmojiDropped)) {
        // ANTS-4977 — closed, so the box is checked; the marker says how.
        rewritten = QStringLiteral("- [x] ") + statusEmoji + QLatin1Char(' ') + head;
    } else {
        // 🚧 / 💭 ride as inline-emoji prefix on an unchecked box.
        rewritten = QStringLiteral("- [ ] ") + statusEmoji +
                    QLatin1Char(' ') + head;
    }
    lines[b.firstLine] = rewritten;

    // 2) Inject the anchor on b.headlineLine. If headlineLine ==
    //    firstLine the rewritten line is the target; otherwise the
    //    continuation line is. Anchor is " ^prefix-NNNN" appended at
    //    the end. Whitespace before the caret is the single space
    //    spec § Anchor placement requires.
    if (anchorToInject.isEmpty()) return;
    const int targetIdx = b.headlineLine;
    QString target = lines.at(targetIdx);
    // Trim trailing whitespace before appending the anchor.
    while (!target.isEmpty() && target.back().isSpace()) target.chop(1);
    target += QLatin1Char(' ') + QStringLiteral("^") + anchorToInject;
    lines[targetIdx] = std::move(target);
}


// Match the bracket-ID token that immediately follows the status
// emoji + space. Anchored loosely; the walker checks the prefix
// explicitly before invoking this.
// ANTS-2051 — the write parser must accept the bracket ids the READ path
// does (RoadmapParse::idTokenPattern()), so the prefix comes from the same
// source. The one deliberate difference is the {1,8} digit bound, a sanity
// ceiling.
static const QRegularExpression rxAntsV1IdBracket(QStringLiteral("\\[(")
    + RoadmapParse::idPrefixPattern() + QStringLiteral("-S?\\d{1,8})\\]"));

QVector<AntsV1Bullet> walkAntsV1Bullets(const QStringList &lines) {
    QVector<AntsV1Bullet> out;
    const QVector<bool> fenced = rcFenceExtents(lines);
    const QVector<int>  openerOf = rcFenceOpenerOf(fenced);
    for (int i = 0; i < lines.size(); ++i) {
        const QString &ln = lines.at(i);
        if (!ln.startsWith(QStringLiteral("- "))) continue;
        // Status emoji sits at position 2 (just past "- ").
        const QString emoji = rcStatusEmojiAt(ln, 2);
        if (emoji.isEmpty()) continue;
        const int afterEmoji = 2 + emoji.size();
        // Expect a space, then optionally a [PROJ-NNNN] id bracket.
        if (ln.size() <= afterEmoji + 1 ||
            ln.at(afterEmoji) != QLatin1Char(' ')) {
            continue;
        }
        AntsV1Bullet b;
        b.firstLine     = i;
        b.insideFenced  = fenced.value(i);
        b.fenceOpenLine = fenced.value(i) ? openerOf.value(i, -1) : -1;
        // ANTS-2059 — the id bracket is OPTIONAL. A fully id-less bullet
        // (`- 📋 **Headline.**`, no bracket at all) is still a real
        // ants-v1 bullet: the READ path (parseBullets) synthesises an id
        // for it and roadmap_query reads it, so the write path must parse
        // it too — flip/flip_batch/annotate resolve ants-v1 bullets by
        // headline + line_range, neither of which needs an id. When no
        // valid bracket follows the emoji, leave b.id empty and take the
        // whole post-emoji remainder as the headline. (ANTS-2051 relaxed
        // only the bracket's leading-letter case but kept the bracket
        // itself mandatory, leaving id-less roadmaps read-only to flip.)
        int headStart = afterEmoji + 1;
        if (ln.at(afterEmoji + 1) == QLatin1Char('[')) {
            const QRegularExpressionMatch m =
                rxAntsV1IdBracket.match(ln, afterEmoji);
            if (m.hasMatch() && m.capturedStart(0) == afterEmoji + 1) {
                b.id      = m.captured(1);
                headStart = m.capturedEnd(0);
            } else if (const auto lb = RoadmapParse::leadBracketIdPattern().match(
                           ln.mid(afterEmoji + 1));
                       lb.hasMatch()) {
                // ANTS-7271 — the dash-less `[Cl9]` the reader indexes.
                b.id      = lb.captured(1);
                headStart = afterEmoji + 1 + int(lb.capturedEnd(0));
            }
        }
        b.status = emoji;
        // Headline: post-id text (or post-emoji when id-less), strip
        // leading space + bold wrapper.
        QString head = ln.mid(headStart).trimmed();
        // ANTS-4109 — the bold-ID form (`- 📋 **LOTTO-0019** …`). The
        // bracket above was the only id shape this walker knew, so on a
        // roadmap whose ids are bold every bullet came back id-less and
        // roadmap_log's `id` locator matched zero of them — while
        // roadmap_query resolved the same id fine, because the READ path
        // extracts it (roadmapparse.cpp fillBulletRecord's native branch).
        // Mirror that branch's rule exactly: adopt the leading bold token
        // only when it is ID-SHAPED (a single whitespace-free token), so a
        // bold-prose narrator (`- 🚧 **In-progress thing.**`) stays id-less.
        // Additive — the headline is left as it was, so a caller already
        // locating these bullets by `headline` keeps working.
        if (b.id.isEmpty()) {
            QString boldCand;
            if (RoadmapParse::extractBoldId(head, &boldCand)) {
                static const QRegularExpression rxIdShaped(
                    QStringLiteral("^[A-Za-z][A-Za-z0-9_.-]*$"));
                if (rxIdShaped.match(boldCand).hasMatch()) b.id = boldCand;
            }
        }
        if (head.startsWith(QStringLiteral("**"))) {
            head.remove(0, 2);
            const int closeIdx = head.indexOf(QStringLiteral("**"));
            if (closeIdx >= 0) head = head.left(closeIdx);
        }
        b.headline = head.trimmed();
        out.append(b);
    }
    rcScopeFencesToBullets(lines, out);
    return out;
}

// Apply a status-emoji swap in place. No anchor injection, no counter
// consumption. Just replace the emoji byte sequence.
void applyAntsV1Flip(QStringList &lines, const AntsV1Bullet &b,
                     const QString &targetEmoji) {
    QString line = lines.at(b.firstLine);
    const QString oldEmoji = rcStatusEmojiAt(line, 2);
    if (oldEmoji.isEmpty()) return;  // the walker only yields status bullets
    line.remove(2, oldEmoji.size());
    line.insert(2, targetEmoji);
    lines[b.firstLine] = std::move(line);
}

}  // namespace rcdetail

RemoteControl::RemoteControl(MainWindow *main, QObject *parent,
                             ants::RootProvider *roots)
    : QObject(parent), m_main(main), m_roots(roots) {}

void RemoteControl::setVerifyTrustClient(
        std::unique_ptr<VerifyTrust::Client> c) {
    m_verifyTrustClient = std::move(c);
}

RemoteControl::~RemoteControl() {
    // ANTS-5144 — detach only: other windows may still serve the server.
    if (m_server) {
        if (auto *hub = ants::LocalSocketHub::existing())
            hub->detach(m_socketPath, this);
        m_server = nullptr;
    }
}

// ANTS-5208 — the caches live at most kRoadmapCacheTtlMs, but nothing freed
// them, so the last parse of the whole roadmap stayed resident between calls.
// Assigning empty values releases the storage; clear() keeps a QList's.
void RemoteControl::releaseIdleCaches() {
    m_roadmapCachePath.clear();
    m_roadmapCacheMtimeMs = 0;
    m_roadmapCacheStampMs = 0;
    m_roadmapCacheBullets = QJsonArray();
    m_roadmapCacheDuplicateIds = QJsonArray();
    m_roadmapCacheSource.clear();
    m_roadmapCacheFileMaxId = 0;
    m_roadmapCacheStoreHighWater = 0;
    m_roadmapIndex = {};
    m_roadmapSectionCache = {};
    m_roadmapSectionShape = {};
    m_roadmapSectionEtags = {};
    m_roadmapSectionLru = {};
    m_changelogCachePath.clear();
    m_changelogCacheMtimeMs = 0;
    m_changelogCacheStampMs = 0;
    m_changelogCache = {};
    m_changelogCachePrefix.clear();
    m_coldEyesCachePath.clear();   // ANTS-7348
    m_coldEyesCacheStampMs = 0;
    m_coldEyesCache = {};
    RoadmapParse::releaseParseMemo();
}

QString RemoteControl::roadmapFileFor(const QString &canonicalDir) {
    return rcdetail::findRoadmapUnder(canonicalDir);   // ANTS-5667
}
