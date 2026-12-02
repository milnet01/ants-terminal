// Implementation: see debtsweepengine.h for the contract.
//
// Detector pattern: each is a top-level QString → QList<Finding>
// pure function, file IO constrained to projectPath, git invocations
// via QProcess with stdout caps + 30 s timeout. No persistent state.

#include "debtsweepengine.h"
#include "processdrain.h"   // ANTS-6525

#include "featurecoverage.h"
#include "filecontentcache.h"  // ANTS-5056 — shared, locked file cache
#include "roadmapfoldin.h"  // ANTS-3497 — shared renderId() for padded, project-prefixed IDs
#include "hostexec.h"   // ANTS-5527 — tools run on the host inside a Flatpak

#include <QByteArray>
#include <QChar>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStringList>

namespace DebtSweepEngine {

namespace {

// stdout cap for git invocations. Defensive — a massive diff or
// log would otherwise pin RAM during scanAll.
constexpr int kGitStdoutCap     = 1 * 1024 * 1024;   // 1 MiB
constexpr int kGitLogCap        = 4 * 1024 * 1024;   // 4 MiB
constexpr int kGitFilelistCap   = 256 * 1024;        // 256 KiB
constexpr int kGitTimeoutMs     = 30000;
constexpr int kPackagingScriptTimeoutMs = 30000;
constexpr int kPackagingScriptStdoutCap = 1 * 1024 * 1024;   // 1 MiB

// The files both TODO detectors (c and e) scan.
const QStringList &todoScanGlobs() {
    static const QStringList globs = {
        QStringLiteral("*.cpp"), QStringLiteral("*.h"),
        QStringLiteral("*.py"),  QStringLiteral("*.js"),
        QStringLiteral("*.ts"),  QStringLiteral("*.tsx"),
        QStringLiteral("*.go"),  QStringLiteral("*.rs"),
    };
    return globs;
}

// A TODO/FIXME/XXX/HACK marker followed by `:` or `(`; NOTE: is not one.
const QRegularExpression &todoMarkerRe() {
    static const QRegularExpression re(
        QStringLiteral(R"(\b(TODO|FIXME|XXX|HACK)\b\s*[:(])"));
    return re;
}

// Maximum entries in a `git diff --name-only` result we'll iterate.
// 500 paths is generous — anything above is a release/refactor mega-
// diff that wants a different tool.
constexpr int kMaxDiffPaths = 500;

// ANTS-5056 — the review engines' shared cache, locked and byte-bounded.
QString slurpUtf8(const QString &absPath) {
    return FileContentCache::slurpUtf8(absPath);
}

// ANTS-5101 — where runGit records a git that did not finish, so scanAll can
// report it instead of reading the empty output as "nothing found". Set per
// detector by scanAll; null outside it (a detector called directly).
thread_local QStringList *tGitFailures = nullptr;

void noteGitFailure(const QStringList &args, const QString &why) {
    if (tGitFailures)
        tGitFailures->append(QStringLiteral("git %1 %2")
                                 .arg(args.value(0), why));
}

// Run a git command in projectPath; return stdout (capped).
// Returns empty QString on timeout / non-zero exit / process error. A
// timeout, crash or failure to start is also recorded (ANTS-5101); a
// non-zero exit is not, since `git describe` exits non-zero by design.
QString runGit(const QString &projectPath,
               const QStringList &args,
               int stdoutCap = kGitStdoutCap) {
    QProcess p;
    p.setWorkingDirectory(projectPath);
    p.setProcessChannelMode(QProcess::SeparateChannels);
    HostExec::start(p, QStringLiteral("git"), args);
    if (!p.waitForStarted(2000)) {
        noteGitFailure(args, QStringLiteral("did not start"));
        return {};
    }
    // ANTS-6525 — read as git writes, so the cap bounds memory too.
    const ProcessDrain::Result r =
        ProcessDrain::run(p, kGitTimeoutMs, stdoutCap, ProcessDrain::Keep::Head);
    if (r.timedOut) {
        noteGitFailure(args, QStringLiteral("timed out after %1 s")
                                 .arg(kGitTimeoutMs / 1000));
        return {};
    }
    if (p.exitStatus() != QProcess::NormalExit) {
        noteGitFailure(args, QStringLiteral("crashed"));
        return {};
    }
    return QString::fromUtf8(r.bytes);
}

// Resolve sinceRef. Empty input → `git describe --tags --abbrev=0`,
// or `HEAD~10` if no tags exist. Returns the resolved ref.
QString resolveSinceRef(const QString &projectPath, const QString &sinceRef) {
    if (!sinceRef.isEmpty()) return sinceRef;
    QString tag = runGit(
        projectPath,
        {QStringLiteral("describe"), QStringLiteral("--tags"),
         QStringLiteral("--abbrev=0")}).trimmed();
    if (!tag.isEmpty()) return tag;
    return QStringLiteral("HEAD~10");
}

// Diffed file list, capped + filtered by extension globs (raw `--`
// args passed through to git).
QStringList diffedFiles(const QString &projectPath,
                        const QString &since,
                        const QStringList &extGlobs) {
    QStringList args = {
        QStringLiteral("diff"),
        QStringLiteral("--name-only"),
        since + QStringLiteral("..HEAD"),
        QStringLiteral("--"),
    };
    for (const QString &g : extGlobs) args << g;
    const QString out = runGit(projectPath, args, kGitFilelistCap);
    QStringList rows;
    const QStringList lines = out.split('\n', Qt::SkipEmptyParts);
    for (const QString &l : lines) {
        const QString t = l.trimmed();
        if (t.isEmpty()) continue;
        rows << t;
        if (rows.size() >= kMaxDiffPaths) break;
    }
    return rows;
}

// git ls-files restricted to the given pathspecs; capped + split.
QStringList lsFiles(const QString &projectPath, const QStringList &globs,
                    int cap = 5000) {
    QStringList args = {QStringLiteral("ls-files")};
    for (const QString &g : globs) args << g;
    const QString out = runGit(projectPath, args, kGitStdoutCap);
    if (out.isEmpty()) return {};
    QStringList rows = out.split('\n', Qt::SkipEmptyParts);
    if (rows.size() > cap) rows = rows.mid(0, cap);
    return rows;
}

// Test-fixture subtrees deliberately embed the very patterns the
// code-quality detectors hunt for — an orphan Q_UNUSED, a QString::null,
// a statement after `return;` — as conformance inputs. Scanning them is a
// guaranteed false positive (ROADMAP ANTS-3344), so orphan_q_unused /
// obsolete_qstring_idiom / dead_branch_after_return skip these two trees.
// This is distinct from obsolete_qstring's definitional self-match on the
// engine's own source, which stays a per-detector special-case below.
bool isFixtureData(const QString &rel) {
    return rel.startsWith(QStringLiteral("tests/features/"))
           || rel.contains(QStringLiteral("/tests/features/"))
           || rel.startsWith(QStringLiteral("tests/audit_fixtures/"))
           || rel.contains(QStringLiteral("/tests/audit_fixtures/"));
}

// The per-file code-drift loop: list the tracked .cpp/.h files, read each
// through the cache, run `scan` on it. `skip`, when set, drops a path before
// it is read; a new per-file exclusion goes there.
using FileScan = QList<Finding> (*)(const QString &relPath, const QString &body);
QList<Finding> scanTrackedSources(const QString &projectPath, FileScan scan,
                                  bool (*skip)(const QString &rel) = nullptr) {
    const QStringList files = lsFiles(
        projectPath, {QStringLiteral("*.cpp"), QStringLiteral("*.h")});
    QList<Finding> out;
    for (const QString &rel : files) {
        if (skip && skip(rel)) continue;
        const QString body = slurpUtf8(projectPath + QChar('/') + rel);
        if (body.isEmpty()) continue;
        out += scan(rel, body);
    }
    return out;
}

}  // anonymous

// ---------------------------------------------------------------------------
// Code drift (a) — stale type-name comments
// ---------------------------------------------------------------------------

QList<Finding> detectStaleTypeComments(
    const QString &projectPath, const ScanOptions &opt) {
    const QString since = resolveSinceRef(projectPath, opt.sinceRef);
    // Narrower than todoScanGlobs(): Go and Rust were left out when this
    // detector shipped (ANTS-1113), and no reason was recorded.
    static const QStringList kExts = {
        QStringLiteral("*.cpp"), QStringLiteral("*.h"),
        QStringLiteral("*.py"),  QStringLiteral("*.js"),
        QStringLiteral("*.ts"),  QStringLiteral("*.tsx"),
    };
    const QStringList files = diffedFiles(projectPath, since, kExts);
    if (files.isEmpty()) return {};

    bool truncated = false;
    const QString blob = FeatureCoverage::buildProjectSourceBlob(
        projectPath, FeatureCoverage::BlobOptions{.truncatedOut = &truncated});
    if (blob.isEmpty()) return {};
    // ANTS-5067 — index the blob once. ANTS-5057's memo below still earns its
    // keep (it skips the lookup entirely for a repeated token), but it could
    // only ever amortise the FIRST scan of each distinct token, and that scan
    // was linear in the whole blob. Measured on this project's drift lanes,
    // which ask the same predicate: 17.1 s of scanning became 0.39 s indexed.
    const FeatureCoverage::SourceIndex index =
        FeatureCoverage::buildSourceIndex(blob);
    const QSet<QString> &stop = FeatureCoverage::specStopwords();

    // Bare-comment-token regex: leading-cap CamelCase ≥4 chars. The
    // capitalisation requirement is deliberate — bare lowercase words
    // in comments are usually prose, not type names.
    static const QRegularExpression kBareTokenRe(
        QStringLiteral(R"(\b([A-Z][A-Za-z0-9_]{3,})\b)"));
    static const QRegularExpression kLineCommentRe(
        QStringLiteral(R"(//(.*)$)"));
    // Block-comment: greedy match across lines is overkill here —
    // we scan line-by-line and treat any `/*` … `*/` segment as
    // comment text. For the v1 detector we keep it line-local
    // (multi-line block comments contribute their per-line content).
    static const QRegularExpression kBlockCommentChunkRe(
        QStringLiteral(R"(/\*(.*?)\*/)"));
    static const QRegularExpression kBlockCommentTailRe(
        QStringLiteral(R"(/\*(.*)$)"));
    static const QRegularExpression kBlockCommentHeadRe(
        QStringLiteral(R"(^(.*?)\*/)"));

    QList<Finding> out;
    // ANTS-5057 — each existsInSource() call scans the whole blob, and one
    // token recurs across many comments; answer each once per run.
    QHash<QString, bool> inSource;
    for (const QString &rel : files) {
        const QString abs = projectPath + QChar('/') + rel;
        QFile f(abs);
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QString body = QString::fromUtf8(f.readAll());
        f.close();
        const QStringList lines = body.split('\n');

        bool inBlock = false;
        for (int i = 0; i < lines.size(); ++i) {
            // Skip the first 12 lines (typical license / copyright).
            if (i < 12) continue;
            const QString &raw = lines.at(i);

            QString commentText;
            if (inBlock) {
                const auto m = kBlockCommentHeadRe.match(raw);
                if (m.hasMatch()) {
                    commentText += m.captured(1);
                    inBlock = false;
                } else {
                    commentText += raw;
                }
            } else {
                // Block-comment chunks on this line.
                auto it = kBlockCommentChunkRe.globalMatch(raw);
                while (it.hasNext()) {
                    const auto m = it.next();
                    commentText += QChar(' ');
                    commentText += m.captured(1);
                }
                // Trailing block-comment opener (no close on same line).
                const auto t = kBlockCommentTailRe.match(raw);
                if (t.hasMatch()) {
                    commentText += QChar(' ');
                    commentText += t.captured(1);
                    inBlock = true;
                }
                // Line comment.
                const auto lc = kLineCommentRe.match(raw);
                if (lc.hasMatch()) {
                    commentText += QChar(' ');
                    commentText += lc.captured(1);
                }
            }
            if (commentText.isEmpty()) continue;

            QSet<QString> seenThisLine;
            auto it = kBareTokenRe.globalMatch(commentText);
            while (it.hasNext()) {
                const auto m = it.next();
                const QString tok = m.captured(1);
                if (stop.contains(tok)) continue;
                if (seenThisLine.contains(tok)) continue;
                seenThisLine.insert(tok);
                auto known = inSource.constFind(tok);
                if (known == inSource.constEnd())
                    known = inSource.insert(tok, FeatureCoverage::existsInSource(index, tok));
                if (*known) continue;
                Finding fnd;
                fnd.category    = QStringLiteral("code_drift");
                fnd.detectorId  = QStringLiteral("stale_type_comment");
                fnd.file        = rel;
                fnd.line        = i + 1;
                fnd.message     = QStringLiteral(
                    "comment references `%1` but no match in project source"
                ).arg(tok);
                out.append(fnd);
            }
        }
    }
    // ANTS-7030 — as the drift lanes do (ANTS-6652): a blob that left a file
    // out makes a type named only there read as stale, so say so once.
    if (truncated && !out.isEmpty()) {
        const FeatureCoverage::BlobOptions bounds;
        Finding note;
        note.category   = QStringLiteral("code_drift");
        note.detectorId = QStringLiteral("stale_type_comment");
        note.message    = QStringLiteral(
            "the source index is incomplete (a file over %1 MiB or past the "
            "%2 MiB total was not read), so a type named only there reads as "
            "stale").arg(bounds.maxFileBytes >> 20).arg(bounds.maxBlobBytes >> 20);
        out.prepend(note);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Code drift (c) — TODO/FIXME added in scope
// ---------------------------------------------------------------------------

QList<Finding> detectAddedTodos(
    const QString &projectPath, const ScanOptions &opt) {
    const QString since = resolveSinceRef(projectPath, opt.sinceRef);
    QStringList args = {
        QStringLiteral("diff"),
        QStringLiteral("--unified=0"),
        since + QStringLiteral("..HEAD"),
        QStringLiteral("--"),
    };
    args << todoScanGlobs();
    const QString diff = runGit(projectPath, args, kGitStdoutCap);
    if (diff.isEmpty()) return {};

    static const QRegularExpression kFileRe(
        QStringLiteral(R"(^\+\+\+ b/(.+)$)"));
    static const QRegularExpression kHunkRe(
        QStringLiteral(R"(^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@)"));

    QList<Finding> out;
    QString currentFile;
    int currentLine = 0;
    const QStringList lines = diff.split('\n');
    for (const QString &raw : lines) {
        if (raw.startsWith(QStringLiteral("+++ "))) {
            const auto m = kFileRe.match(raw);
            currentFile = m.hasMatch() ? m.captured(1) : QString();
            currentLine = 0;
            continue;
        }
        if (raw.startsWith(QStringLiteral("@@"))) {
            const auto m = kHunkRe.match(raw);
            if (m.hasMatch()) {
                currentLine = m.captured(1).toInt();
            }
            continue;
        }
        if (raw.startsWith(QStringLiteral("+++ ")) ||
            raw.startsWith(QStringLiteral("--- "))) {
            continue;
        }
        if (currentFile.isEmpty()) continue;
        if (raw.startsWith(QChar('+'))) {
            const QString line = raw.mid(1);
            const auto m = todoMarkerRe().match(line);
            if (m.hasMatch()) {
                Finding fnd;
                fnd.category   = QStringLiteral("code_drift");
                fnd.detectorId = QStringLiteral("added_todo");
                fnd.file       = currentFile;
                fnd.line       = currentLine;
                QString preview = line.trimmed();
                if (preview.size() > 80) preview = preview.left(77) + QStringLiteral("...");
                fnd.message    = preview;
                out.append(fnd);
            }
            ++currentLine;
        } else if (!raw.startsWith(QChar('-'))) {
            // Context line in unified=0 mode (rare); advance.
            ++currentLine;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Code drift (d) — orphan Q_UNUSED / (void)x; markers
// ---------------------------------------------------------------------------

QList<Finding> detectOrphanQUnused(
    const QString &projectPath, const ScanOptions & /*opt*/) {
    const QString files = runGit(
        projectPath,
        {QStringLiteral("ls-files"),
         QStringLiteral("*.cpp"), QStringLiteral("*.h")},
        kGitStdoutCap);
    if (files.isEmpty()) return {};

    static const QRegularExpression kQUnusedRe(
        QStringLiteral(R"(Q_UNUSED\(\s*([A-Za-z_][A-Za-z0-9_]*)\s*\))"));
    static const QRegularExpression kVoidCastRe(
        QStringLiteral(R"(\(void\)\s*([A-Za-z_][A-Za-z0-9_]*)\s*;)"));

    QList<Finding> out;
    int processed = 0;
    const QStringList paths = files.split('\n', Qt::SkipEmptyParts);
    for (const QString &rel : paths) {
        if (++processed > 5000) break;
        if (isFixtureData(rel)) continue;
        const QString abs = projectPath + QChar('/') + rel;
        const QString body = slurpUtf8(abs);
        if (body.isEmpty()) continue;
        const QStringList lines = body.split('\n');

        // Per-marker pass: find Q_UNUSED(x) / (void)x;, then check
        // for any plausible declaration of `x` anywhere in this file.
        struct Marker { int line{}; QString varname; };
        QList<Marker> markers;
        for (int i = 0; i < lines.size(); ++i) {
            // Skip comment-only lines: doc comments that *name* the markers
            // (e.g. "// find Q_UNUSED(x) / (void)x;") are documentation, not
            // live markers — scanning them is a self-match false positive.
            const QString t = lines.at(i).trimmed();
            if (t.startsWith(QStringLiteral("//"))
                || t.startsWith(QStringLiteral("*"))
                || t.startsWith(QStringLiteral("/*")))
                continue;
            auto it = kQUnusedRe.globalMatch(lines.at(i));
            while (it.hasNext()) {
                const auto m = it.next();
                markers.append({i + 1, m.captured(1)});
            }
            auto vit = kVoidCastRe.globalMatch(lines.at(i));
            while (vit.hasNext()) {
                const auto m = vit.next();
                markers.append({i + 1, m.captured(1)});
            }
        }
        if (markers.isEmpty()) continue;

        for (const Marker &mk : markers) {
            // Plausible-declaration check. We look for any of:
            //   - `<typeword> <varname>` (auto/int/bool/.../typename Foo)
            //   - typed param/decl: `Foo &varname`, `Foo *varname`, etc.
            //   - lambda capture: `[..., varname, ...]` between `[` `]`
            // Only SOME declaration has to match. A declaration shape these
            // patterns miss is the dangerous mistake: it emits an
            // auto-fixable finding whose fix deletes a valid marker. Matching
            // too much only hides a real orphan, so the patterns err broad.
            const QString &v = mk.varname;
            const QRegularExpression typedDecl(
                QStringLiteral(R"(\b(?:auto|int|bool|float|double|char|short|long|size_t|int32_t|int64_t|uint32_t|uint64_t|qint8|qint16|qint32|qint64|quint8|quint16|quint32|quint64|qlonglong|qulonglong|qreal|qsizetype|uchar|ushort|uint|ulong|const|volatile|unsigned|signed|void)\b[^;{=,)]*\b%1\b)").arg(QRegularExpression::escape(v)));
            const QRegularExpression typedCustom(
                QStringLiteral(R"(\b[A-Z][A-Za-z_0-9]*\s*[*&]?\s*\b%1\b\s*[;,)=])").arg(QRegularExpression::escape(v)));
            const QRegularExpression lambdaCap(
                QStringLiteral(R"(\[[^\]]*\b%1\b[^\]]*\])").arg(QRegularExpression::escape(v)));
            if (typedDecl.match(body).hasMatch() || typedCustom.match(body).hasMatch()
                || lambdaCap.match(body).hasMatch())
                continue;  // declared

            Finding fnd;
            fnd.category    = QStringLiteral("code_drift");
            fnd.detectorId  = QStringLiteral("orphan_q_unused");
            fnd.file        = rel;
            fnd.line        = mk.line;
            fnd.message     = QStringLiteral(
                "Q_UNUSED(%1) — no declaration of %1 in this file").arg(v);
            fnd.suggestedFix = QStringLiteral("<delete the marker line>");
            fnd.autoFixable = true;
            out.append(fnd);
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Code drift (e) — stale TODO/FIXME (git-blame age)  [ANTS-1358]
// ---------------------------------------------------------------------------

namespace {

// Parse `git blame --line-porcelain` into final-line → committer-time
// (epoch seconds). With --line-porcelain the commit headers repeat for
// every line, so a single forward pass suffices.
// ANTS-5101 — blames only `lines` (one `-L n,n` each, in chunks), not the
// whole file: the whole-file output was capped at kGitLogCap after being
// buffered, so on a large file every TODO past the cap went unchecked.
QHash<int, qint64> blameCommitterTimes(const QString &projectPath,
                                       const QString &relPath,
                                       const QList<int> &lines) {
    QHash<int, qint64> times;
    static const QRegularExpression headerRe(
        QStringLiteral(R"(^[0-9a-f]{40} \d+ (\d+))"));
    constexpr int kRangesPerCall = 200;
    for (qsizetype from = 0; from < lines.size(); from += kRangesPerCall) {
        QStringList args = {QStringLiteral("blame"),
                            QStringLiteral("--line-porcelain")};
        for (qsizetype k = from;
             k < lines.size() && k < from + kRangesPerCall; ++k)
            args << QStringLiteral("-L%1,%1").arg(lines.at(k));
        args << QStringLiteral("--") << relPath;
        const QString out = runGit(projectPath, args, kGitLogCap);
        int curLine = -1;
        for (const QString &l : out.split('\n')) {
            const auto h = headerRe.match(l);
            if (h.hasMatch()) {
                curLine = h.captured(1).toInt();
                continue;
            }
            if (curLine > 0 && l.startsWith(QStringLiteral("committer-time "))) {
                times.insert(curLine, l.mid(15).trimmed().toLongLong());
            }
        }
    }
    return times;
}

}  // anonymous

QList<Finding> detectStaleTodos(
    const QString &projectPath, const ScanOptions &opt) {
    if (opt.staleTodoMaxAgeDays <= 0) return {};
    const QStringList files = lsFiles(projectPath, todoScanGlobs());
    if (files.isEmpty()) return {};

    const qint64 nowSec = QDateTime::currentSecsSinceEpoch();
    const qint64 thresholdSec =
        static_cast<qint64>(opt.staleTodoMaxAgeDays) * 86400;

    QList<Finding> out;
    for (const QString &rel : files) {
        const QString body = slurpUtf8(projectPath + QChar('/') + rel);
        if (body.isEmpty()) continue;
        const QStringList lines = body.split('\n');
        QList<int> hitLines;
        for (int i = 0; i < lines.size(); ++i) {
            if (todoMarkerRe().match(lines.at(i)).hasMatch())
                hitLines << (i + 1);
        }
        if (hitLines.isEmpty()) continue;

        const QHash<int, qint64> times =
            blameCommitterTimes(projectPath, rel, hitLines);
        if (times.isEmpty()) continue;  // non-git / blame failure → skip file
        for (int ln : std::as_const(hitLines)) {
            const auto it = times.constFind(ln);
            if (it == times.constEnd()) continue;
            const qint64 ageSec = nowSec - it.value();
            if (ageSec < thresholdSec) continue;
            Finding fnd;
            fnd.category   = QStringLiteral("code_drift");
            fnd.detectorId = QStringLiteral("stale_todo");
            fnd.file       = rel;
            fnd.line       = ln;
            QString preview = lines.at(ln - 1).trimmed();
            if (preview.size() > 80) preview = preview.left(77) + QStringLiteral("...");
            fnd.message    = QStringLiteral("%1 (unchanged for %2 days)")
                                 .arg(preview)
                                 .arg(ageSec / 86400);
            out.append(fnd);
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Code drift (f) — duplicate #include  [ANTS-1358]
// ---------------------------------------------------------------------------

namespace detail {

QList<Finding> scanDuplicateIncludes(const QString &relPath,
                                     const QString &body) {
    static const QRegularExpression kIncludeRe(
        QStringLiteral(R"(^\s*#\s*include\s+(["<][^">]*[">]))"));
    QList<Finding> out;
    QHash<QString, int> firstLineOf;
    int ppDepth = 0;
    const QStringList lines = body.split('\n');
    for (int i = 0; i < lines.size(); ++i) {
        const QString &raw = lines.at(i);
        const QString t = raw.trimmed();
        // Track preprocessor conditional nesting so we never flag an
        // include duplicated across mutually-exclusive #if branches.
        if (t.startsWith(QStringLiteral("#if"))) { ++ppDepth; continue; }
        if (t.startsWith(QStringLiteral("#endif"))) {
            if (ppDepth > 0) --ppDepth;
            continue;
        }
        if (t.startsWith(QStringLiteral("#el"))) continue;  // #else/#elif
        if (ppDepth != 0) continue;
        const auto m = kIncludeRe.match(raw);
        if (!m.hasMatch()) continue;
        const QString key = m.captured(1);
        const auto it = firstLineOf.constFind(key);
        if (it == firstLineOf.constEnd()) {
            firstLineOf.insert(key, i + 1);
            continue;
        }
        Finding fnd;
        fnd.category     = QStringLiteral("code_drift");
        fnd.detectorId   = QStringLiteral("duplicate_include");
        fnd.file         = relPath;
        fnd.line         = i + 1;
        fnd.message      = QStringLiteral(
            "duplicate #include %1 (first at line %2)")
                               .arg(key)
                               .arg(it.value());
        fnd.suggestedFix = QStringLiteral("<delete the redundant include line>");
        fnd.autoFixable  = true;
        out.append(fnd);
    }
    return out;
}

}  // namespace detail

QList<Finding> detectDuplicateIncludes(
    const QString &projectPath, const ScanOptions & /*opt*/) {
    return scanTrackedSources(projectPath, detail::scanDuplicateIncludes);
}

// ---------------------------------------------------------------------------
// Code drift (g) — obsolete Qt6 QString idioms  [ANTS-1358]
// ---------------------------------------------------------------------------

namespace {

// Removed-in-Qt6 idiom → mechanical replacement. The find patterns are
// anchored to *code* usage — `(?=\s*\()` for the call forms, a
// quote-excluding lookbehind for `QString::null` — so a quoted mention
// of the idiom name (e.g. this very table, parsed as source) is not a
// match. Callers additionally strip `//` line-comments before scanning.
struct QtIdiom {
    QRegularExpression find;
    QString            replace;
    QString            label;
};
const QList<QtIdiom> &obsoleteQtIdioms() {
    static const QList<QtIdiom> tbl = {
        {QRegularExpression(QStringLiteral(R"((?<![\w"])QString::null\b(?!"))")),
         QStringLiteral("QString()"), QStringLiteral("QString::null")},
        {QRegularExpression(QStringLiteral(R"(\btoAscii\b(?=\s*\())")),
         QStringLiteral("toLatin1"),  QStringLiteral("toAscii")},
        {QRegularExpression(QStringLiteral(R"(\bfromAscii\b(?=\s*\())")),
         QStringLiteral("fromLatin1"), QStringLiteral("fromAscii")},
    };
    return tbl;
}

// Drop a trailing `//` line-comment (best-effort: ignores `//` that
// appears after the first double-quote, to avoid cutting at a `//`
// inside a string literal).
QString stripLineComment(const QString &s) {
    const int q = s.indexOf(QChar('"'));
    const int c = s.indexOf(QStringLiteral("//"));
    if (c >= 0 && (q < 0 || c < q)) return s.left(c);
    return s;
}

}  // anonymous

namespace detail {

QList<Finding> scanObsoleteQStringIdioms(const QString &relPath,
                                         const QString &body) {
    QList<Finding> out;
    const QStringList lines = body.split('\n');
    for (int i = 0; i < lines.size(); ++i) {
        const QString code = stripLineComment(lines.at(i));
        QString hit;
        QString repl;
        for (const QtIdiom &idiom : obsoleteQtIdioms()) {
            if (idiom.find.match(code).hasMatch()) {
                hit = idiom.label;
                repl = idiom.replace;
                break;
            }
        }
        if (hit.isEmpty()) continue;
        Finding fnd;
        fnd.category     = QStringLiteral("code_drift");
        fnd.detectorId   = QStringLiteral("obsolete_qstring_idiom");
        fnd.file         = relPath;
        fnd.line         = i + 1;
        fnd.message      = QStringLiteral("obsolete Qt6 idiom `%1` → `%2`")
                               .arg(hit, repl);
        fnd.suggestedFix = repl;
        fnd.autoFixable  = true;
        out.append(fnd);
    }
    return out;
}

}  // namespace detail

QList<Finding> detectObsoleteQStringIdioms(
    const QString &projectPath, const ScanOptions & /*opt*/) {
    return scanTrackedSources(
        projectPath, detail::scanObsoleteQStringIdioms,
        [](const QString &rel) {
            // This engine's own source *names* the obsolete idioms as data
            // (the obsoleteQtIdioms() table + its anchored regex literals).
            // Those are definitions, not occurrences-in-use, so excluding
            // the engine file is the correct semantics — not a silenced
            // finding. No other detector has this definitional self-match.
            return isFixtureData(rel)
                || rel.endsWith(QStringLiteral("src/debtsweepengine.cpp"))
                || rel.endsWith(QStringLiteral("src/debtsweepengine.h"));
        });
}

// ---------------------------------------------------------------------------
// Code drift (h) — statement after unconditional control-flow exit
// ---------------------------------------------------------------------------

namespace detail {

QList<Finding> scanDeadBranchAfterReturn(const QString &relPath,
                                         const QString &body) {
    // The whole line (after stripping a trailing // comment) is solely
    // an unconditional exit. Conditional forms (`if (x) return;`) carry
    // a leading keyword and won't match.
    static const QRegularExpression kExitRe(
        QStringLiteral(R"(^(return(\s+[^;]*)?;|break;|continue;|throw(\s+[^;]*)?;)$)"));

    const QStringList lines = body.split('\n');
    // Strip a trailing line-comment conservatively (skips when a quote
    // precedes the //, to avoid butchering string content).
    auto stripComment = [](const QString &s) -> QString {
        const int q = s.indexOf(QChar('"'));
        const int c = s.indexOf(QStringLiteral("//"));
        if (c >= 0 && (q < 0 || c < q)) return s.left(c);
        return s;
    };
    auto isCommentOrBlank = [](const QString &t) -> bool {
        return t.isEmpty() || t.startsWith(QStringLiteral("//"))
               || t.startsWith(QStringLiteral("/*"))
               || t.startsWith(QStringLiteral("*"));
    };
    // A structural token that legitimately follows an exit (block close,
    // switch label, preprocessor, else, continuation).
    static const QRegularExpression kLabelOnlyRe(
        QStringLiteral(R"(^[A-Za-z_]\w*\s*:\s*$)"));
    auto isStructural = [&](const QString &t) -> bool {
        if (t.startsWith(QChar('}')) || t.startsWith(QChar('#'))
            || t.startsWith(QChar(')')) || t.startsWith(QChar(','))
            || t.startsWith(QStringLiteral("*/"))
            || t.startsWith(QStringLiteral("else"))
            || t.startsWith(QStringLiteral("case"))
            || t.startsWith(QStringLiteral("default")))
            return true;
        // A bare `label:` (goto target) — but not `foo::bar` (note ::).
        if (kLabelOnlyRe.match(t).hasMatch()
            && !t.contains(QStringLiteral("::")))
            return true;
        return false;
    };

    QList<Finding> out;
    for (int i = 0; i < lines.size(); ++i) {
        const QString exitLine = stripComment(lines.at(i)).trimmed();
        if (!kExitRe.match(exitLine).hasMatch()) continue;
        // The exit may be the brace-less body of a preceding control-flow
        // header (`if (..)\n  return;`): the following statement then runs
        // when the branch is not taken, so it is NOT dead. Detect via the
        // previous non-blank/non-comment line — a header ends in `)` (an
        // `if`/`for`/`while` condition, possibly multi-line) or is `else`/`do`.
        {
            int p = i - 1;
            while (p >= 0
                   && isCommentOrBlank(stripComment(lines.at(p)).trimmed()))
                --p;
            if (p >= 0) {
                const QString prev = stripComment(lines.at(p)).trimmed();
                if (prev.endsWith(QChar(')'))
                    || prev == QStringLiteral("else")
                    || prev.endsWith(QStringLiteral("else"))
                    || prev == QStringLiteral("do"))
                    continue;
            }
        }
        // Find the next non-blank, non-comment line.
        int j = i + 1;
        while (j < lines.size() && isCommentOrBlank(lines.at(j).trimmed()))
            ++j;
        if (j >= lines.size()) continue;
        const QString next = lines.at(j).trimmed();
        if (isStructural(next)) continue;
        Finding fnd;
        fnd.category   = QStringLiteral("code_drift");
        fnd.detectorId = QStringLiteral("dead_branch_after_return");
        fnd.file       = relPath;
        fnd.line       = j + 1;
        QString preview = next;
        if (preview.size() > 80) preview = preview.left(77) + QStringLiteral("...");
        fnd.message    = QStringLiteral(
            "statement after `%1` is unreachable: %2")
                             .arg(exitLine, preview);
        out.append(fnd);
    }
    return out;
}

}  // namespace detail

QList<Finding> detectDeadBranchAfterReturn(
    const QString &projectPath, const ScanOptions & /*opt*/) {
    return scanTrackedSources(projectPath, detail::scanDeadBranchAfterReturn,
                              isFixtureData);
}

// ---------------------------------------------------------------------------
// Test coverage gap — INV-N markers without test references
// ---------------------------------------------------------------------------

QList<Finding> detectMissingInvariantTests(
    const QString &projectPath, const ScanOptions & /*opt*/) {
    const QString featuresRoot =
        projectPath + QStringLiteral("/tests/features");
    QDir d(featuresRoot);
    if (!d.exists()) return {};

    static const QRegularExpression kInvRe(
        QStringLiteral(R"(\bINV-([0-9][0-9a-zA-Z]*)\b)"));

    QList<Finding> out;
    const QFileInfoList subdirs = d.entryInfoList(
        QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo &sub : subdirs) {
        const QString specPath = sub.filePath() + QStringLiteral("/spec.md");
        if (!QFileInfo::exists(specPath)) continue;
        const QString specText = slurpUtf8(specPath);
        if (specText.isEmpty()) continue;

        // Collect (id → first line in spec).
        QStringList ids;
        QList<int> lineOf;
        QSet<QString> seen;
        const QStringList specLines = specText.split('\n');
        for (int i = 0; i < specLines.size(); ++i) {
            auto it = kInvRe.globalMatch(specLines.at(i));
            while (it.hasNext()) {
                const auto m = it.next();
                const QString id = m.captured(1);
                if (seen.contains(id)) continue;
                seen.insert(id);
                ids << id;
                lineOf << (i + 1);
            }
        }
        if (ids.isEmpty()) continue;

        // Concatenate all test_* files in the dir.
        QString testsBlob;
        QDir tdir(sub.filePath());
        const QStringList testGlobs = {
            QStringLiteral("test_*.cpp"), QStringLiteral("test_*.py"),
            QStringLiteral("test_*.js"),  QStringLiteral("test_*.go"),
            QStringLiteral("test_*.rs"),  QStringLiteral("test_*.sh"),
            QStringLiteral("test_*.bash"),
        };
        const QFileInfoList testFiles =
            tdir.entryInfoList(testGlobs,
                               QDir::Files | QDir::NoDotAndDotDot);
        for (const QFileInfo &tf : testFiles) {
            testsBlob += slurpUtf8(tf.filePath());
            testsBlob += QChar('\n');
        }

        const QString relSpec =
            QDir(projectPath).relativeFilePath(specPath);
        for (int i = 0; i < ids.size(); ++i) {
            // ANTS-3693 — match the CITATION with the hyphen optional. A test
            // that carries the invariant id in its FUNCTION NAME has to drop
            // the hyphen (`test_INV8a_import_stamps_all_rows`), because
            // `INV-8a` is not a legal identifier in C++, Python, Go, Rust or
            // JS — so the commonest way a test names its invariant was the one
            // shape this detector could not see. Fin Break measured 67
            // findings on their corpus, 65 of them false, dominated by exactly
            // this. Relaxing the citation match only ever matches MORE, so it
            // carries none of the false-negative risk ANTS-3343 declined on
            // the DECLARATION side — the two are different halves of the
            // check and that decision is untouched.
            // NB `\b` cannot be the left guard here: `_` is a word character,
            // so `test_INV8a_` has NO boundary before `INV` and the very shape
            // this fix exists for would still miss. An explicit
            // not-alphanumeric lookbehind admits the `_` separator while still
            // rejecting a longer id's tail, and the trailing lookahead stops
            // `INV-80` from standing in for `INV-8`.
            const QRegularExpression citeRe(
                QStringLiteral(R"((?<![A-Za-z0-9])INV-?)")
                + QRegularExpression::escape(ids.at(i))
                + QStringLiteral(R"((?![0-9A-Za-z]))"));
            if (testsBlob.contains(citeRe)) continue;
            Finding fnd;
            fnd.category    = QStringLiteral("test_coverage");
            fnd.detectorId  = QStringLiteral("missing_inv_test");
            fnd.file        = relSpec;
            fnd.line        = lineOf.at(i);
            fnd.message     = QStringLiteral(
                "INV-%1 declared in spec.md but no test_*.{cpp,py,js,go,rs,sh,bash} in this dir mentions it"
            ).arg(ids.at(i));
            out.append(fnd);
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Doc drift (a) — ROADMAP ✅ items without commit subject mention
// ---------------------------------------------------------------------------

QList<Finding> detectRoadmapShippedWithoutCommit(
    const QString &projectPath, const ScanOptions &opt) {
    const QString roadmapPath = projectPath + QStringLiteral("/ROADMAP.md");
    if (!QFileInfo::exists(roadmapPath)) return {};
    const QString body = slurpUtf8(roadmapPath);
    if (body.isEmpty()) return {};

    // Window scoping (ANTS-3342). Without it the detector re-checked every
    // ✅ item in the whole ROADMAP against `git log`, so ~433 pre-convention
    // shipped items — whose IDs predate the commit-subject convention and so
    // never appear in any commit — re-surfaced on every sweep. Restrict the
    // candidates to items that were *flipped to ✅ within `since..HEAD`*:
    // diff ROADMAP.md over the window and take the IDs whose ✅ line was
    // added but not also removed (a bare remove+add is a position-is-priority
    // reorder of an already-shipped item, not a fresh flip).
    const QString since = resolveSinceRef(projectPath, opt.sinceRef);
    const QString diff = runGit(
        projectPath,
        {QStringLiteral("diff"), QStringLiteral("--unified=0"),
         since + QStringLiteral("..HEAD"),
         QStringLiteral("--"), QStringLiteral("ROADMAP.md")},
        kGitStdoutCap);
    if (diff.isEmpty()) return {};  // empty window, or not a git checkout

    static const QRegularExpression kAddedShippedRe(
        QStringLiteral("^\\+- ✅ \\[(ANTS-\\d+)\\]"));
    static const QRegularExpression kRemovedShippedRe(
        QStringLiteral("^-- ✅ \\[(ANTS-\\d+)\\]"));
    QSet<QString> addedShipped, removedShipped;
    const QStringList diffLines = diff.split('\n');
    for (const QString &dl : diffLines) {
        const auto am = kAddedShippedRe.match(dl);
        if (am.hasMatch()) { addedShipped.insert(am.captured(1)); continue; }
        const auto rm = kRemovedShippedRe.match(dl);
        if (rm.hasMatch()) removedShipped.insert(rm.captured(1));
    }
    addedShipped.subtract(removedShipped);
    if (addedShipped.isEmpty()) return {};  // nothing freshly shipped in-window

    // U+2705 ✅ embedded directly; QString literal is UTF-16 so the
    // emoji is one code-point match. (Earlier UTF-8-byte variant
    // `kShippedRe` was dead — removed.)
    static const QRegularExpression kShippedReUtf16(
        QStringLiteral("^- ✅ \\[(ANTS-\\d+)\\]"));

    // Scan the live file for line numbers, keeping only in-window IDs.
    QList<QPair<QString, int>> ids;
    const QStringList lines = body.split('\n');
    for (int i = 0; i < lines.size(); ++i) {
        const auto m = kShippedReUtf16.match(lines.at(i));
        if (m.hasMatch() && addedShipped.contains(m.captured(1))) {
            ids.append({m.captured(1), i + 1});
        }
    }
    if (ids.isEmpty()) return {};

    const QString log = runGit(
        projectPath,
        {QStringLiteral("log"), QStringLiteral("--all"),
         QStringLiteral("--format=%s")},
        kGitLogCap);
    if (log.isEmpty()) return {};  // not a git checkout

    QList<Finding> out;
    for (const auto &p : std::as_const(ids)) {
        // ANTS-6646 — whole id only: a substring test let an ANTS-1250
        // subject count as mentioning ANTS-125.
        const QRegularExpression idRe(QStringLiteral("\\b%1\\b")
                                          .arg(QRegularExpression::escape(p.first)));
        if (idRe.match(log).hasMatch()) continue;
        Finding fnd;
        fnd.category    = QStringLiteral("doc_drift");
        fnd.detectorId  = QStringLiteral("shipped_without_commit");
        fnd.file        = QStringLiteral("ROADMAP.md");
        fnd.line        = p.second;
        fnd.message     = QStringLiteral(
            "%1 is ✅ in ROADMAP but no commit subject mentions it"
        ).arg(p.first);
        out.append(fnd);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Doc drift (b) — CHANGELOG [Unreleased] bullets citing files not in diff
// ---------------------------------------------------------------------------

QList<Finding> detectChangelogStaleBullets(
    const QString &projectPath, const ScanOptions &opt) {
    const QString clogPath = projectPath + QStringLiteral("/CHANGELOG.md");
    if (!QFileInfo::exists(clogPath)) return {};
    const QString body = slurpUtf8(clogPath);
    if (body.isEmpty()) return {};

    // Find [Unreleased] section. If absent → silent self-disable.
    const QStringList lines = body.split('\n');
    int start = -1, end = lines.size();
    for (int i = 0; i < lines.size(); ++i) {
        if (lines.at(i).startsWith(QStringLiteral("## [Unreleased]"))) {
            start = i;
        } else if (start >= 0 && lines.at(i).startsWith(QStringLiteral("## "))) {
            end = i;
            break;
        }
    }
    if (start < 0) return {};

    // Resolve diff scope. ANTS-6646 — a base git cannot resolve (HEAD~10 on
    // a young repo, or no checkout) gives an empty diff, and a capped one an
    // incomplete diff; flagging against either reports bullets that are fine.
    const QString since = resolveSinceRef(projectPath, opt.sinceRef);
    if (runGit(projectPath, {QStringLiteral("rev-parse"), QStringLiteral("--verify"),
                             QStringLiteral("--quiet"),
                             since + QStringLiteral("^{commit}")})
            .trimmed().isEmpty())
        return {};
    const QStringList diffPaths = diffedFiles(projectPath, since, {});
    if (diffPaths.size() >= kMaxDiffPaths) return {};
    QSet<QString> diffSet(diffPaths.begin(), diffPaths.end());

    static const QRegularExpression kFilePathInBacktick(
        QStringLiteral(R"(`([a-zA-Z0-9_./-]+\.(?:cpp|h|md|json|yml|yaml|py|sh))`)"));

    QList<Finding> out;
    for (int i = start + 1; i < end; ++i) {
        const QString s = lines.at(i).trimmed();
        if (!s.startsWith(QStringLiteral("- "))) continue;
        QStringList cited;
        auto it = kFilePathInBacktick.globalMatch(s);
        while (it.hasNext()) {
            const auto m = it.next();
            cited << m.captured(1);
        }
        if (cited.isEmpty()) continue;
        bool any = false;
        QString flagged;
        for (const QString &c : std::as_const(cited)) {
            if (diffSet.contains(c)) { any = true; break; }
            if (flagged.isEmpty()) flagged = c;
        }
        if (any) continue;
        Finding fnd;
        fnd.category    = QStringLiteral("doc_drift");
        fnd.detectorId  = QStringLiteral("stale_changelog_bullet");
        fnd.file        = QStringLiteral("CHANGELOG.md");
        fnd.line        = i + 1;
        fnd.message     = QStringLiteral(
            "[Unreleased] bullet cites `%1` but it's not in git diff %2..HEAD"
        ).arg(flagged, since);
        out.append(fnd);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Code drift (i) — dead suppression directive  [ANTS-3743]
// ---------------------------------------------------------------------------
//
// Reported by Fin Break, which carried 20 `# noqa: E501` comments while its
// ruff select list never enabled E501. Each one reads as a reviewed,
// deliberate suppression and suppresses nothing — the worst shape for a
// marker, because it looks like the decision was already made.
//
// Ground truth is the project's own config, so no judgement is involved,
// which is the bar ANTS-3743 set for admitting a new detector to a set already
// running ~94% false positive.
//
// Scoped to ruff on purpose. Adding flake8 / eslint / clang-tidy multiplies the
// config shapes that must be parsed correctly, and a MISREAD config here does
// not merely miss a finding — it invents one against working code.

namespace detail {

// A ruff selector matches a code by PREFIX: `E` and `E5` both enable E501.
bool selectorEnables(const QStringList &selectors, const QString &code) {
    for (const QString &s : selectors)
        if (!s.isEmpty() && code.startsWith(s)) return true;
    return false;
}

QList<Finding> scanDeadSuppressions(const QString &relPath, const QString &body,
                                    const QStringList &selectors) {
    if (selectors.isEmpty()) return {};   // caller decides; never guess
    // `# noqa: E501, F401` / `# noqa:E501`. A BARE `# noqa` suppresses
    // everything and is therefore never dead — it must not match.
    static const QRegularExpression kNoqa(
        QStringLiteral(R"(#\s*noqa\s*:\s*([A-Z]+[0-9]+(?:\s*,\s*[A-Z]+[0-9]+)*))"),
        QRegularExpression::CaseInsensitiveOption);
    QList<Finding> out;
    const QStringList lines = body.split('\n');
    for (int i = 0; i < lines.size(); ++i) {
        const auto m = kNoqa.match(lines.at(i));
        if (!m.hasMatch()) continue;
        const QStringList codes = m.captured(1).split(
            ',', Qt::SkipEmptyParts);
        for (const QString &raw : codes) {
            const QString code = raw.trimmed().toUpper();
            if (code.isEmpty() || selectorEnables(selectors, code)) continue;
            Finding f;
            f.category   = QStringLiteral("code_drift");
            f.detectorId = QStringLiteral("dead_suppression");
            f.file       = relPath;
            f.line       = i + 1;
            f.message    = QStringLiteral(
                "`# noqa: %1` suppresses a rule ruff never enables — no "
                "selector in the configured select list (%2) is a prefix of "
                "%1, so this reads as a reviewed suppression but suppresses "
                "nothing").arg(code, selectors.join(QStringLiteral(", ")));
            f.suggestedFix = QStringLiteral(
                "Delete the directive, or add a selector that enables %1 if "
                "the rule was meant to be on.").arg(code);
            out.append(f);
        }
    }
    return out;
}

// The `select` / `extend-select` arrays ruff is actually configured with, or an
// EMPTY list when none can be read confidently — at which point the detector
// stands down. There is no TOML parser in the tree and ruff's *implicit*
// defaults ("E4", "E7", "E9", "F") would have to be modelled to reason about a
// config that omits select entirely; a wrong model there is pure false
// positive against code that is fine. An explicit list is the only input this
// trusts.
//
// `ALL` also stands the detector down: it enables every rule, so nothing is
// dead.
QStringList parseRuffSelectors(const QString &toml, bool needRuffTable) {
    static const QRegularExpression kTable(QStringLiteral(R"(^\s*\[([^\]]+)\])"));
    static const QRegularExpression kKey(
        QStringLiteral(R"(^\s*(?:extend-)?select\s*=\s*(.*)$)"));
    QStringList out;
    bool inScope = !needRuffTable;   // ruff.toml: keys sit at top level
    const QStringList lines = toml.split('\n');
    for (int i = 0; i < lines.size(); ++i) {
        const auto t = kTable.match(lines.at(i));
        if (t.hasMatch()) {
            const QString name = t.captured(1).trimmed();
            inScope = !needRuffTable
                   || name == QStringLiteral("tool.ruff")
                   || name == QStringLiteral("tool.ruff.lint");
            continue;
        }
        if (!inScope) continue;
        const auto k = kKey.match(lines.at(i));
        if (!k.hasMatch()) continue;
        // The array may wrap; accumulate until the closing bracket.
        QString arr = k.captured(1);
        for (int j = i + 1; j < lines.size() && !arr.contains(']'); ++j)
            arr += lines.at(j);
        static const QRegularExpression kItem(QStringLiteral(R"(["']([^"']+)["'])"));
        auto it = kItem.globalMatch(arr);
        while (it.hasNext()) {
            const QString v = it.next().captured(1).trimmed().toUpper();
            if (v == QStringLiteral("ALL")) return {};
            if (!v.isEmpty() && !out.contains(v)) out << v;
        }
    }
    return out;
}

}  // namespace detail

QList<Finding> detectDeadSuppressions(
    const QString &projectPath, const ScanOptions & /*opt*/) {
    // pyproject.toml needs the [tool.ruff*] table; a dedicated ruff.toml puts
    // the same keys at the top level.
    QStringList selectors = detail::parseRuffSelectors(
        slurpUtf8(projectPath + QStringLiteral("/pyproject.toml")), true);
    for (const QString &f : {QStringLiteral("/ruff.toml"),
                             QStringLiteral("/.ruff.toml")}) {
        if (!selectors.isEmpty()) break;
        selectors = detail::parseRuffSelectors(
            slurpUtf8(projectPath + f), false);
    }
    if (selectors.isEmpty()) return {};

    QList<Finding> out;
    for (const QString &rel : lsFiles(projectPath, {QStringLiteral("*.py")})) {
        const QString body = slurpUtf8(projectPath + QChar('/') + rel);
        if (body.isEmpty()) continue;
        out += detail::scanDeadSuppressions(rel, body, selectors);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Packaging drift (b) — dependency pin DISAGREEMENT  [ANTS-3743]
// ---------------------------------------------------------------------------
//
// Reported by Fin Break, which carried `pyinstaller==6.21.0` in five build
// paths with nothing keeping them in step. packaging_drift's only other
// heuristic delegates to a project-supplied script, so a project without that
// script had no packaging coverage at all.
//
// Scope call, made deliberately and narrower than the request: this reports a
// **disagreement**, never mere duplication. ANTS-3743's own bar for admitting a
// detector was "an unambiguous ground truth to diff against, and no judgement".
// Two pins of the same package at different versions meets that bar — one of
// them is wrong. N pins that AGREE is a lockstep *hazard*, and deciding whether
// it needs a test is exactly the judgement this sweep is not for; flagging it
// would add N findings per package to a detector set already running ~94% false
// positive. The hazard half stays filed rather than shipped half-thought.

namespace detail {

// `name==1.2.3` occurrences, as (package, line, version).
//
// The version must carry at least one DOT (`\d+\.\d+…`), which is what keeps
// this out of the false-positive bucket the whole detector set is judged by.
// Requiring merely "starts with a digit" was measured against this repo's own
// tree and matched `target==0`, `unrel==0` and `depth == 0` inside embedded awk
// — integer comparisons read as package pins. Those happened to stay silent
// here because the copies agreed, which is luck, not a guard: one `target==0`
// beside one `target==1` would have emitted a finding about a variable.
//
// The cost is a dotless pin (`pkg==2`), which is legal and rare. Accepted
// deliberately: a missed finding costs nothing, and a finding against a shell
// variable costs the caller's trust in every other finding.
QList<VersionPin> extractVersionPins(const QString &body) {
    static const QRegularExpression kPin(
        QStringLiteral(R"(\b([A-Za-z][A-Za-z0-9._-]{1,63})\s*==\s*([0-9]+\.[0-9][0-9A-Za-z.+-]*))"));
    QList<VersionPin> out;
    const QStringList lines = body.split('\n');
    for (int i = 0; i < lines.size(); ++i) {
        const QString &l = lines.at(i);
        if (l.trimmed().startsWith('#')) continue;   // commented-out pin
        auto it = kPin.globalMatch(l);
        while (it.hasNext()) {
            const auto m = it.next();
            out.append({m.captured(1).toLower(), i + 1, m.captured(2)});
        }
    }
    return out;
}

}  // namespace detail

QList<Finding> detectDepPinMismatch(
    const QString &projectPath, const ScanOptions & /*opt*/) {
    // The manifest is the pin of record. requirements*.txt only — pyproject's
    // `dependencies` list uses range specifiers far more often than `==`, and
    // reading a range as a pin would invent a mismatch against working config.
    const QStringList manifests =
        lsFiles(projectPath, {QStringLiteral("requirements*.txt"),
                              QStringLiteral("*/requirements*.txt")});
    QHash<QString, QPair<QString, QString>> pinOfRecord;  // pkg -> (ver, file)
    for (const QString &rel : manifests) {
        for (const detail::VersionPin &p : detail::extractVersionPins(
                 slurpUtf8(projectPath + QChar('/') + rel))) {
            if (!pinOfRecord.contains(p.package))
                pinOfRecord.insert(p.package, {p.version, rel});
        }
    }

    // Everywhere else a pin can be hardcoded: build scripts, CI, containers.
    // Deliberately NOT *.md — a doc quoting an older version is prose drift,
    // a different (and much noisier) question than a build path disagreeing.
    const QSet<QString> manifestSet(manifests.begin(), manifests.end());
    QList<Finding> out;
    QHash<QString, QPair<QString, QString>> firstSeen;  // pkg -> (ver, "file:line")
    for (const QString &rel : lsFiles(projectPath, {
             QStringLiteral("*.sh"), QStringLiteral("*.yml"),
             QStringLiteral("*.yaml"), QStringLiteral("*.ps1"),
             QStringLiteral("*.bat"), QStringLiteral("*.cfg"),
             QStringLiteral("*.ini"), QStringLiteral("Dockerfile*"),
             QStringLiteral("*/Dockerfile*")})) {
        if (manifestSet.contains(rel)) continue;
        for (const detail::VersionPin &p : detail::extractVersionPins(
                 slurpUtf8(projectPath + QChar('/') + rel))) {
            const QString where = QStringLiteral("%1:%2").arg(rel, QString::number(p.line));
            const auto rec = pinOfRecord.constFind(p.package);
            if (rec != pinOfRecord.constEnd()) {
                if (rec->first == p.version) continue;   // in step
                Finding f;
                f.category   = QStringLiteral("packaging_drift");
                f.detectorId = QStringLiteral("dep_pin_mismatch");
                f.file       = rel;
                f.line       = p.line;
                f.message    = QStringLiteral(
                    "`%1==%2` disagrees with the pin of record `%1==%3` in %4 "
                    "— one of the two is wrong, and nothing keeps them in step")
                    .arg(p.package, p.version, rec->first, rec->second);
                f.suggestedFix = QStringLiteral(
                    "Match %1, or move the pin into the manifest and read it "
                    "from there.").arg(rec->second);
                out.append(f);
                continue;
            }
            // No manifest entry: two hardcoded copies that disagree are still
            // an unambiguous defect, and this is the shape a project whose
            // build tools live outside requirements.txt actually has.
            const auto seen = firstSeen.constFind(p.package);
            if (seen == firstSeen.constEnd()) {
                firstSeen.insert(p.package, {p.version, where});
                continue;
            }
            if (seen->first == p.version) continue;
            Finding f;
            f.category   = QStringLiteral("packaging_drift");
            f.detectorId = QStringLiteral("dep_pin_mismatch");
            f.file       = rel;
            f.line       = p.line;
            f.message    = QStringLiteral(
                "`%1==%2` here but `%1==%3` at %4, and neither is in a "
                "manifest — the two copies have already diverged")
                .arg(p.package, p.version, seen->first, seen->second);
            f.suggestedFix = QStringLiteral(
                "Pick one version and put it in a manifest both paths read.");
            out.append(f);
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Packaging drift — wraps packaging/check-version-drift.sh
// ---------------------------------------------------------------------------

QList<Finding> runPackagingDrift(
    const QString &projectPath, const ScanOptions & /*opt*/) {
    const QString script =
        projectPath + QStringLiteral("/packaging/check-version-drift.sh");
    QFileInfo fi(script);
    if (!fi.exists() || !fi.isFile() || !fi.isExecutable()) return {};

    QProcess p;
    p.setWorkingDirectory(projectPath);
    p.setProcessChannelMode(QProcess::SeparateChannels);
    HostExec::start(p, QStringLiteral("bash"), {QStringLiteral("packaging/check-version-drift.sh")});
    if (!p.waitForStarted(2000)) return {};
    // ANTS-6525 — read as the script writes, keeping the first
    // kPackagingScriptStdoutCap.
    const ProcessDrain::Result r = ProcessDrain::run(
        p, kPackagingScriptTimeoutMs, kPackagingScriptStdoutCap,
        ProcessDrain::Keep::Head);
    if (r.timedOut) return {};
    const QString s = QString::fromUtf8(r.bytes);

    static const QRegularExpression kDriftLine(
        QStringLiteral(R"(^([^:]+):(\d+):\s*(.*)$)"));
    QList<Finding> rows;
    const QStringList lines = s.split('\n', Qt::SkipEmptyParts);
    for (const QString &l : lines) {
        const auto m = kDriftLine.match(l);
        if (!m.hasMatch()) continue;
        Finding fnd;
        fnd.category    = QStringLiteral("packaging_drift");
        fnd.detectorId  = QStringLiteral("version_drift");
        fnd.file        = m.captured(1);
        fnd.line        = m.captured(2).toInt();
        fnd.message     = m.captured(3).trimmed();
        rows.append(fnd);
    }
    return rows;
}


// ---------------------------------------------------------------------------
// scanAll
// ---------------------------------------------------------------------------

QList<Finding> scanAll(
    const QString &projectPath, const ScanOptions &opt) {
    QList<Finding> out;
    // ANTS-5101 — each detector runs with a failure list; a git that did not
    // finish becomes a git_failed finding under that detector's category, one
    // per category, so an incomplete result is never mistaken for a clean one.
    using Detector = QList<Finding> (*)(const QString &, const ScanOptions &);
    QStringList failedCategories;
    QHash<QString, QStringList> failuresByCategory;
    const auto run = [&](const char *category, Detector fn) {
        QStringList failures;
        tGitFailures = &failures;
        out += fn(projectPath, opt);
        tGitFailures = nullptr;
        if (failures.isEmpty()) return;
        const QString cat = QString::fromLatin1(category);
        if (!failuresByCategory.contains(cat)) failedCategories << cat;
        failuresByCategory[cat] += failures;
    };
    // triagePrompt's per-category guidance names detectors by hand; a
    // detector added here whose findings are not auto-fixable needs a
    // guidance line there too.
    if (opt.includeCodeDrift) {
        run("code_drift", detectStaleTypeComments);
        run("code_drift", detectAddedTodos);
        run("code_drift", detectOrphanQUnused);
        run("code_drift", detectStaleTodos);
        run("code_drift", detectDuplicateIncludes);
        run("code_drift", detectObsoleteQStringIdioms);
        run("code_drift", detectDeadBranchAfterReturn);
        run("code_drift", detectDeadSuppressions);
    }
    if (opt.includeTestCoverage) {
        run("test_coverage", detectMissingInvariantTests);
    }
    if (opt.includeDocDrift) {
        run("doc_drift", detectRoadmapShippedWithoutCommit);
        run("doc_drift", detectChangelogStaleBullets);
    }
    if (opt.includePackagingDrift) {
        run("packaging_drift", runPackagingDrift);
        run("packaging_drift", detectDepPinMismatch);
    }
    for (const QString &cat : std::as_const(failedCategories)) {
        QStringList why = failuresByCategory.value(cat);
        why.removeDuplicates();
        Finding f;
        f.category   = cat;
        f.detectorId = QStringLiteral("git_failed");
        f.message    = QStringLiteral("%1; these results are incomplete")
                           .arg(why.join(QStringLiteral("; ")));
        out << f;
    }
    return out;
}

// ---------------------------------------------------------------------------
// applyMechanicalFix
// ---------------------------------------------------------------------------

ApplyVerdict applyMechanicalFix(
    const QString &projectPath, const Finding &finding, bool dryRun) {
    ApplyVerdict v;
    if (!finding.autoFixable) {
        v.errorCode = QStringLiteral("not_fixable");
        v.errorMessage = QStringLiteral(
            "detector did not flag this finding as auto-fixable");
        return v;
    }
    // Auto-fix table: the detectors whose fix is byte-deterministic.
    // stale_todo / dead_branch_after_return are flag-only (no entry).
    static const QSet<QString> kFixable = {
        QStringLiteral("orphan_q_unused"),
        QStringLiteral("duplicate_include"),
        QStringLiteral("obsolete_qstring_idiom"),
    };
    if (!kFixable.contains(finding.detectorId)) {
        v.errorCode = QStringLiteral("not_fixable");
        v.errorMessage = QStringLiteral(
            "no fix table entry for detector '%1'").arg(finding.detectorId);
        return v;
    }

    const QString abs = projectPath + QChar('/') + finding.file;
    QFile in(abs);
    if (!in.open(QIODevice::ReadOnly)) {
        v.errorCode = QStringLiteral("io_error");
        v.errorMessage = in.errorString();
        return v;
    }
    const QByteArray raw = in.readAll();
    in.close();
    const QString body = QString::fromUtf8(raw);
    // ANTS-5101 — the edit is applied to the file's BYTES, line for line.
    // Joining the decoded text and re-encoding it rewrote every non-UTF-8
    // byte in the file as U+FFFD. Splitting both on '\n' keeps the two lists
    // aligned: no UTF-8 decode error consumes or produces a newline.
    QList<QByteArray> rawLines = raw.split('\n');
    const QFile::Permissions origPerms = QFileInfo(abs).permissions();

    QStringList kept = body.split('\n');
    if (finding.line < 1 || finding.line > kept.size()) {
        v.errorCode = QStringLiteral("file_changed");
        v.errorMessage = QStringLiteral(
            "marker no longer on line %1; re-scan required").arg(finding.line);
        return v;
    }
    const int idx = finding.line - 1;
    const QString &target = kept.at(idx);

    auto staleVerdict = [&]() {
        v.errorCode = QStringLiteral("file_changed");
        v.errorMessage = QStringLiteral(
            "marker no longer on line %1; re-scan required").arg(finding.line);
    };

    if (finding.detectorId == QStringLiteral("orphan_q_unused")) {
        static const QRegularExpression kMarkerRe(
            QStringLiteral(R"(Q_UNUSED\(\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)|\(void\)\s*([A-Za-z_][A-Za-z0-9_]*)\s*;)"));
        // ANTS-6646 — the finding's message names the variable; a marker for
        // a different one now on this line means the file moved under us.
        static const QRegularExpression kNamedRe(
            QStringLiteral(R"(Q_UNUSED\(\s*([A-Za-z_][A-Za-z0-9_]*)\s*\))"));
        const QString wanted = kNamedRe.match(finding.message).captured(1);
        bool onLine = false;
        for (auto it = kMarkerRe.globalMatch(target); it.hasNext() && !onLine;) {
            const auto m = it.next();
            const QString name = m.captured(1).isEmpty() ? m.captured(2) : m.captured(1);
            onLine = wanted.isEmpty() || name == wanted;
        }
        if (!onLine) { staleVerdict(); return v; }
        kept.removeAt(idx);
        rawLines.removeAt(idx);
    } else if (finding.detectorId == QStringLiteral("duplicate_include")) {
        static const QRegularExpression kIncludeRe(
            QStringLiteral(R"(^\s*#\s*include\s+(["<][^">]*[">]))"));
        const auto m = kIncludeRe.match(target);
        if (!m.hasMatch()) { staleVerdict(); return v; }
        // Confirm the include is still a duplicate (an earlier line
        // includes the same header) before deleting.
        const QString key = m.captured(1);
        bool earlierDup = false;
        for (int i = 0; i < idx; ++i) {
            const auto e = kIncludeRe.match(kept.at(i));
            if (e.hasMatch() && e.captured(1) == key) { earlierDup = true; break; }
        }
        if (!earlierDup) { staleVerdict(); return v; }
        kept.removeAt(idx);
        rawLines.removeAt(idx);
    } else {  // obsolete_qstring_idiom
        QString rewritten = target;
        bool any = false;
        for (const QtIdiom &idiom : obsoleteQtIdioms()) {
            if (idiom.find.match(rewritten).hasMatch()) {
                rewritten.replace(idiom.find, idiom.replace);
                any = true;
            }
        }
        if (!any) { staleVerdict(); return v; }
        kept[idx] = rewritten;
        rawLines[idx] = rewritten.toUtf8();
    }

    const QByteArray newBody = rawLines.join('\n');

    // ANTS-2227 — dry_run: the patch passed every guard and a patched
    // body was computed; report it would apply but skip the write. Shares
    // the full validate-and-patch path above so the preview can't drift
    // from the real fix.
    if (dryRun) {
        v.wouldApply = true;
        return v;
    }

    QSaveFile out(abs);
    if (!out.open(QIODevice::WriteOnly)) {
        v.errorCode = QStringLiteral("io_error");
        v.errorMessage = out.errorString();
        return v;
    }
    if (out.write(newBody) != newBody.size()) {
        v.errorCode = QStringLiteral("io_error");
        v.errorMessage = out.errorString();
        return v;
    }
    if (!out.commit()) {
        v.errorCode = QStringLiteral("io_error");
        v.errorMessage = out.errorString();
        return v;
    }
    QFile::setPermissions(abs, origPerms);

    v.applied = true;
    return v;
}

// ---------------------------------------------------------------------------
// templateDebtSweepFoldInBlock
// ---------------------------------------------------------------------------

QString templateDebtSweepFoldInBlock(
    const QList<Finding> &deferred,
    const QList<int> &allocatedIds,
    const QString &dateIso,
    const QString &idPrefix) {
    if (deferred.isEmpty() || deferred.size() != allocatedIds.size()) {
        return {};
    }

    // ANTS-6622 — finding text is escaped as the audit fold-in's is
    // (RoadmapFoldIn::escapeMdInline).
    QString out;
    out.reserve(256 + deferred.size() * 200);
    out += QStringLiteral("### 🧹 Debt-sweep fold-in (");
    out += dateIso;
    out += QStringLiteral(")\n\n");

    for (int i = 0; i < deferred.size(); ++i) {
        const Finding &f = deferred.at(i);
        QString headline = QStringLiteral("**")
                           + RoadmapFoldIn::escapeMdInline(f.message)
                           + QStringLiteral("** at ")
                           + RoadmapFoldIn::escapeMdInline(f.file);
        if (f.line > 0) headline += QChar(':') + QString::number(f.line);
        out += RoadmapFoldIn::renderFoldInBullet(
            idPrefix, allocatedIds.at(i),
            {.headline = headline + QChar('.'),
             .kind = QStringLiteral("chore"),
             .source = QStringLiteral("debt-sweep-") + dateIso});
        if (i + 1 < deferred.size()) out += QChar('\n');
    }
    return out;
}

// ---------------------------------------------------------------------------
// triagePrompt
// ---------------------------------------------------------------------------

QString triagePrompt(const QList<Finding> &llmShaped) {
    QString out;
    out.reserve(2048);
    out += QStringLiteral(
        "You are triaging mechanical findings from a debt-sweep run.\n"
        "The mechanical scanners flagged ");
    out += QString::number(llmShaped.size());
    out += QStringLiteral(
        " potential issues that need\n"
        "human judgment. For each, decide one of:\n\n"
        "  KEEP   — finding is real; suggest a fix\n"
        "  DROP   — false positive; explain why\n"
        "  DEFER  — real but not worth fixing now\n\n"
        "=== Findings ===\n\n");
    for (const Finding &f : llmShaped) {
        out += QChar('[');
        out += f.category;
        out += QStringLiteral(" / ");
        out += f.detectorId;
        out += QStringLiteral("] ");
        out += f.file;
        if (f.line > 0) {
            out += QChar(':');
            out += QString::number(f.line);
        }
        out += QChar('\n');
        out += f.message;
        out += QStringLiteral("\n\n");
    }
    out += QStringLiteral(
        "=== Per-category guidance ===\n\n"
        "- stale_type_comment: is the cited identifier merely a description\n"
        "  in prose, or genuinely a stale code reference?\n"
        "- added_todo: TODOs added in this scope — are they tracked elsewhere\n"
        "  (issue tracker, ROADMAP), or floating?\n"
        "- stale_todo: is the long-lived TODO still wanted and tracked, or\n"
        "  obsolete and safe to delete?\n"
        "- dead_branch_after_return: is the statement truly unreachable, or\n"
        "  reached through a macro, label, [[fallthrough]] or multi-line\n"
        "  construct the line scan missed?\n"
        "- dead_suppression: is the directive a leftover to delete, or\n"
        "  should the linter's select list enable the rule it names?\n"
        "- missing_inv_test: was the INV intentionally untested (judgment-\n"
        "  only invariant), or is this a real coverage gap?\n"
        "- shipped_without_commit: was the commit message truncated, the\n"
        "  ID renamed, or the ROADMAP item flipped prematurely?\n"
        "- stale_changelog_bullet: was the bullet for an earlier baseline,\n"
        "  or does the diff actually not match?\n"
        "- version_drift: was a version bump missed in this packaging file,\n"
        "  or does the line name some other version on purpose?\n"
        "- dep_pin_mismatch: which pin is the version of record, and was the\n"
        "  other left behind by a bump or kept different on purpose?\n\n"
        "Format: markdown. <= 500 words.\n");
    return out;
}

// ANTS-3346 — see header. The gate fires on the TOTAL deferred count, not
// composition: a raw scan is a mix of auto-fixable, FP-prone, and real
// findings, and deferring the whole lot writes every one as a tracked ROADMAP
// item. Auto-fixability is NOT a safety signal — a fixture's deliberate
// `Q_UNUSED(w)` in good.cpp is a false positive yet auto-fixable — so bulk
// size is the honest measure of "raw scan output dumped un-reviewed" (the
// class that once folded 1106 findings into ROADMAP.md). `nonAutoFixable` is
// carried for the caller's message only. `triaged=true` is the reviewed-this-
// batch assertion and always passes.
TriageGateVerdict evaluateTriageGate(const QList<Finding> &deferred,
                                     bool triaged) {
    TriageGateVerdict v;
    v.total     = deferred.size();
    v.threshold = kBulkDeferTriageThreshold;
    for (const auto &f : deferred) {
        if (!f.autoFixable) ++v.nonAutoFixable;
    }
    if (triaged) return v;   // reviewed: allowed regardless of size
    if (v.total > v.threshold) {
        v.allowed = false;
        v.reason = QStringLiteral(
            "%1 findings exceed the un-triaged bulk-defer threshold of %2 "
            "(%3 of them judgment-required). A raw scan is a mix of real, "
            "FP-prone, and mechanical findings — review it (Triage with AI) "
            "and pass triaged:true, or defer a reviewed subset, rather than "
            "folding the whole scan into ROADMAP.")
            .arg(v.total).arg(v.threshold).arg(v.nonAutoFixable);
    }
    return v;
}

}  // namespace DebtSweepEngine
