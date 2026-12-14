// Implementation: see featurecoverage.h for the contract.

#include "featurecoverage.h"

#include "auditengine.h"
#include "gitwrap.h"   // ANTS-5623 — git ls-files for .gitignore
#include "markdownscan.h"

#include <QByteArrayMatcher>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>

#include <functional>

namespace FeatureCoverage {

namespace {

// Tokens that routinely appear inside backticks in spec prose but would
// never usefully "drift" — either language keywords/types (exist in
// every C++ file), trivial literals, or generic meta-words. Keeping the
// list tight: the goal is to avoid *false positives*, not to classify.
const QSet<QString> &stopwords() {
    static const QSet<QString> kSpecStopwords = {
        "true",    "false",   "null",     "nullptr",  "NULL",
        "TRUE",    "FALSE",
        "void",    "bool",    "char",     "auto",     "size_t",
        "std",     "const",   "static",   "virtual",  "override",
        "public",  "private", "protected","signals",  "slots",
        "return",  "class",   "struct",   "enum",     "using",
        "inline",  "explicit","typename", "template", "namespace",
        "QString", "QList",   "QByteArray","QObject", "Q_OBJECT",
        "QStringList", "QSet", "QHash", "QMap",
    };
    return kSpecStopwords;
}

// English prose stopwords — short-function words that would otherwise
// inflate the bullet↔title match heuristic. Confined to ≥4 chars since
// shorter words are already filtered out by length.
const QSet<QString> &englishStopwords() {
    static const QSet<QString> kStop = {
        "with", "from", "that", "this", "when", "then",  "where",
        "what", "have", "been", "into", "some", "such",  "also",
        "only", "onto", "does", "will", "more", "than",  "each",
        "same", "most", "just", "upon", "make", "made",  "over",
        "here", "they", "them", "theirs","these","those","there",
        "feature","features","fixes","fixed","adds","added",
        "change", "changed","changes","remove","removed","removes",
        "support","properly","instead","allow","allows","allowed",
        "about", "after","before","because","under","while","which",
        "would","could","should","might","must","shall",
    };
    return kStop;
}

} // anonymous

// ---------------------------------------------------------------------------
// Lane 1
// ---------------------------------------------------------------------------

// Shape filters for extractSpecTokens. These catch token classes that
// routinely appear in specs but aren't drift candidates:
//
//   • Qt/Q-prefixed scoped API names (`QStyle::SH_Widget_Animation_Duration`,
//     `Qt::WA_ShowModal`, `Qt6::DBus`) — external API references in prose,
//     not project-internal symbols. These always exist (in the Qt headers)
//     but wouldn't be in our src/ as plain text.
//
//   • Lint/rule codes (`S101`, `F401`, `B007`) — a capital letter plus
//     digits is the shape of ruff / flake8 / bandit rule IDs. They're
//     *discussed* in specs, not defined in src/.
//
//   • Placeholder tokens (`X.Y.Z`) — all-caps single-letter dotted
//     templates that sphinx-style specs use for version placeholders.
static bool isPseudoToken(const QString &tok) {
    // Qt API: Q-prefixed followed by any CamelCase, then "::"
    static const QRegularExpression qtApi(R"(^(Qt\d*|Q[A-Z][A-Za-z_0-9]*)::)");
    if (qtApi.match(tok).hasMatch()) return true;
    // Lint code: single uppercase letter + 2-4 digits, exact.
    static const QRegularExpression lintCode(R"(^[A-Z]\d{2,4}$)");
    if (lintCode.match(tok).hasMatch()) return true;
    // Version placeholder like `X.Y.Z` or `A.B` — single capital + dot + …
    static const QRegularExpression versionPlaceholder(R"(^[A-Z](\.[A-Z])+$)");
    if (versionPlaceholder.match(tok).hasMatch()) return true;
    return false;
}

// ANTS-2122 — shapes in a feature spec that are not names. Feature-spec lane
// only: the contract-doc lane (extractDocLiteralTokens) has its own contract.
static bool isNonNameShape(const QString &tok) {
    // An id placeholder (`ANTS-NN`) and test-family shorthand
    // (`Inv4`, `Inv3b`, `Ants3815`, `Ants5118Inv1`) name no symbol; they
    // resolved only as substrings of longer names. ANTS-5687 — a real item
    // id (`ANTS-4146`) and a reference to its invariants
    // (`ANTS-1237-INV-N`, `ANTS-1224-INV-1..3`) name a roadmap item.
    static const QRegularExpression itemId(R"(^[A-Z]+-(N+|\d+)(-INV-[\dN.]+)?$)");
    if (itemId.match(tok).hasMatch()) return true;
    static const QRegularExpression testFamily(R"(^(Ants\d+)?(Inv\d+[a-z]?)?$)");
    if (testFamily.match(tok).hasMatch()) return true;
    // A `key:value` pair (one colon, not `::`) is report or JSON text.
    if (tok.contains(QLatin1Char(':')) && !tok.contains(QStringLiteral("::")))
        return true;
    return false;
}

// ANTS-2122 — `file.cpp:143` or `file.cpp:115-137` claims the file exists, so
// the line part is cut and the file is what gets checked.
static QString reduceFileLineCitation(const QString &tok) {
    static const QRegularExpression fileLine(
        R"(^(.+\.[A-Za-z0-9]+):\d+(-\d+)?$)");
    const auto m = fileLine.match(tok);
    return m.hasMatch() ? m.captured(1) : tok;
}

QList<SpecToken> extractSpecTokens(const QString &specText) {
    // Identifier-shaped token between backticks. First char alpha/underscore;
    // remainder alphanumeric/underscore/colon/hyphen/dot — covers CamelCase,
    // snake_case, scoped::names, dotted.ids, and kebab-case command names.
    // Minimum length 4 (one leading alpha + {3,} more) — short tokens are
    // noise-prone (file extensions, single-char operators).
    static const QRegularExpression tokenRe(
        R"(`([A-Za-z_][A-Za-z0-9_:\-\.]{3,})`)");

    const QStringList lines = specText.split('\n');
    QList<SpecToken> out;
    QSet<QString> seen;
    const QSet<QString> &stop = stopwords();
    for (int i = 0; i < lines.size(); ++i) {
        QRegularExpressionMatchIterator it = tokenRe.globalMatch(lines[i]);
        while (it.hasNext()) {
            const auto m = it.next();
            const QString tok = reduceFileLineCitation(m.captured(1));
            if (stop.contains(tok)) continue;
            if (isPseudoToken(tok)) continue;
            if (isNonNameShape(tok)) continue;
            if (seen.contains(tok)) continue;
            seen.insert(tok);
            out.append({tok, i + 1});
        }
    }
    return out;
}

QList<SpecToken> findDriftTokens(
    const QString &specText,
    const std::function<bool(const QString &)> &existsInSource) {
    const QList<SpecToken> candidates = extractSpecTokens(specText);
    QList<SpecToken> drift;
    for (const SpecToken &t : candidates) {
        if (!existsInSource(t.token))
            drift.append(t);
    }
    return drift;
}

QList<SpecToken> extractDocLiteralTokens(const QString &docText) {
    // Like extractSpecTokens but path-widened (`/` added to the body charset,
    // so slash-paths like `archived/unknown` are captured) and fence-aware.
    // See docs/specs/ANTS-3600-audit-lane-contract-doc-literal.md § 2.4.
    static const QRegularExpression tokenRe(
        R"(`([A-Za-z_][A-Za-z0-9_:\-\./]{3,})`)");
    // URL guard — the widened charset admits `:` and `/`, so a back-ticked URL
    // (`https://example.com/x`) would become a token that never matches source
    // and floods the lane. Skip any token with a scheme prefix, matched
    // case-insensitively (so `HTTPS://…` is also skipped).
    static const QRegularExpression urlScheme(
        R"(^[a-z][a-z0-9+.-]*://)", QRegularExpression::CaseInsensitiveOption);
    // ANTS-3849 — citation guard. A `<head>:<literal>` token names a LOCATION
    // or a FIELD'S VALUE, not a literal any source could contain:
    // `remotecontrol.cpp:2540`, `applyTheme:3118`, `sections_checked:false`.
    // Source spells the head and the literal as separate tokens, so the joined
    // form can never resolve and is false by construction. Citation staleness
    // has its own owner — `doc_citations` (ANTS-3636) resolves the anchor;
    // this lane checks literals.
    //
    // Shipped 2026-08-13 for a path-shaped head only (1,146 of 2,315
    // findings, 49.5%), deliberately keeping a bare `symbol:123` and a JSON
    // fragment (`limit:10`) in scope. Widened 2026-08-15 after measuring that
    // decision on the residual corpus: of the 129 distinct heads still
    // reaching the lane, 128 resolve in source, so the finding carried no
    // information about its head — 175 of 1,175 findings, 14.9%. The one
    // exception (`no_truncate:true`) sits in an open design question, so
    // reporting the head instead was measured and rejected as complexity for
    // a single false positive. The head holds no colon, so `Qt::CaseSensitive`
    // is not a citation; INV-5's bare slash-path carries no tail and is
    // untouched.
    static const QRegularExpression citationToken(
        R"(^[^\s:]+:(?:\d+(?:-\d+)?|true|false|null)$)");

    const QStringList lines = docText.split('\n');
    // Fenced code blocks are illustrations, not contract claims — skip them.
    // Fence state comes from the shared ANTS-3603 scanner, not a local copy.
    const QVector<bool> inFence = MarkdownScan::fenceMask(lines);

    QList<SpecToken> out;
    QSet<QString> seen;
    const QSet<QString> &stop = stopwords();
    for (int i = 0; i < lines.size(); ++i) {
        if (inFence.value(i)) continue;
        QRegularExpressionMatchIterator it = tokenRe.globalMatch(lines[i]);
        while (it.hasNext()) {
            const auto m = it.next();
            const QString tok = m.captured(1);
            if (stop.contains(tok)) continue;
            if (isPseudoToken(tok)) continue;
            if (urlScheme.match(tok).hasMatch()) continue;
            if (citationToken.match(tok).hasMatch()) continue;
            if (seen.contains(tok)) continue;
            seen.insert(tok);
            out.append({tok, i + 1});
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Lane 2
// ---------------------------------------------------------------------------

QList<ChangelogBullet> extractTopVersionBullets(const QString &text,
                                                bool skipUnreleased) {
    const QStringList lines = text.split('\n');
    int start = -1;
    int end = lines.size();
    for (int i = 0; i < lines.size(); ++i) {
        // Header shape: `## ` at column 0. Keep-a-Changelog uses
        // `## [Unreleased]` and `## [0.7.0] - 2026-04-21`; anything
        // starting with `## ` is treated as a version header.
        if (lines[i].startsWith("## ")) {
            if (start < 0) {
                // ANTS-2007 — when asked, skip `## [Unreleased]`: its items are
                // in-progress, not yet specced or released, so coverage-checking
                // them flags a missing test for every WIP entry. Anchor on the
                // first RELEASED version section instead.
                if (skipUnreleased &&
                    lines[i].contains(QStringLiteral("[Unreleased]"),
                                      Qt::CaseInsensitive))
                    continue;
                start = i;
            } else {
                end = i;
                break;
            }
        }
    }
    if (start < 0) return {};

    QString section;
    QList<ChangelogBullet> out;
    for (int i = start + 1; i < end; ++i) {
        const QString &raw = lines[i];
        const QString s = raw.trimmed();
        if (s.startsWith("### ")) {
            section = s.mid(4).trimmed();
            continue;
        }
        if (s.startsWith("- ")) {
            ChangelogBullet b;
            b.section = section;
            b.text = s.mid(2).trimmed();
            b.line = i + 1;
            out.append(b);
        }
    }
    return out;
}

QList<QString> extractBacktickTokens(const QString &s) {
    // Looser than `extractSpecTokens` — we want any backtick-fenced
    // identifier-shaped content, not just ones long enough to be
    // meaningful drift candidates. The bullet↔title matcher uses this
    // to cross-reference short command names like `ls`, `ps`, etc.
    static const QRegularExpression re(R"(`([^`\s]{2,80})`)");
    QList<QString> out;
    QRegularExpressionMatchIterator it = re.globalMatch(s);
    while (it.hasNext()) {
        const auto m = it.next();
        const QString t = m.captured(1);
        // Filter out pure-punctuation fragments (`\n`, `{}`, etc.) — the
        // matcher would never find those in a spec title anyway and
        // including them dilutes the signal.
        bool hasAlpha = false;
        for (QChar c : t) if (c.isLetter()) { hasAlpha = true; break; }
        if (!hasAlpha) continue;
        out << t;
    }
    return out;
}

QStringList significantWords(const QString &text) {
    const QSet<QString> &stop = englishStopwords();
    QStringList out;
    QString buf;
    auto flush = [&] {
        if (buf.size() >= 4 && !stop.contains(buf)) out << buf;
        buf.clear();
    };
    for (QChar c : text) {
        if (c.isLetterOrNumber() || c == '_' || c == '-') {
            buf += c.toLower();
        } else {
            flush();
        }
    }
    flush();
    return out;
}

QString extractChangelogEntryId(const QString &bulletText) {
    // Anchored at end: `changelog_log` renders `- **summary** (ID)`, so the
    // bullet's own key is always trailing. An id quoted mid-sentence is a
    // cross-reference to some other entry and must not be read as this
    // bullet's key.
    static const QRegularExpression idRe(
        R"(\(([A-Za-z][A-Za-z0-9]{1,15}-\d+)\)[\s.]*$)");
    const QRegularExpressionMatch m = idRe.match(bulletText.trimmed());
    return m.hasMatch() ? m.captured(1) : QString();
}

bool bulletMatchesAnyTitle(const QString &bulletText,
                           const QStringList &titles) {
    // Strong match — shared backtick token with any title.
    const QList<QString> bulletBt = extractBacktickTokens(bulletText);
    if (!bulletBt.isEmpty()) {
        QSet<QString> bbSet(bulletBt.begin(), bulletBt.end());
        for (const QString &title : titles) {
            const QList<QString> tb = extractBacktickTokens(title);
            for (const QString &t : tb) {
                if (bbSet.contains(t)) return true;
            }
        }
    }

    // Fallback — ≥2 significant words in common with any title. Bullet
    // scope limited to its first 120 chars so trailing prose (caveats,
    // rationale) doesn't inflate the overlap into a false match.
    const QStringList bw = significantWords(bulletText.left(120));
    if (bw.size() < 2) return false;
    const QSet<QString> bs(bw.begin(), bw.end());
    for (const QString &title : titles) {
        const QStringList tw = significantWords(title);
        int hits = 0;
        for (const QString &w : tw) if (bs.contains(w)) ++hits;
        if (hits >= 2) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// File-I/O runners
// ---------------------------------------------------------------------------

namespace {

// ANTS-5623 — the files git lists under projectPath (tracked, plus untracked
// ones .gitignore does not exclude), project-relative, and every directory
// holding one. ok is false outside a git work tree, when git fails, when
// the list was cut at its cap, or when it is empty — the caller then walks
// unfiltered. A
// nested repo is listed as one "dir/" entry and a submodule as one path, so
// those land in `open` and their trees are walked unfiltered, as before.
struct GitListing {
    bool ok = false;
    QSet<QString> files;
    QSet<QString> dirs;
    QSet<QString> open;   // directory entries git did not descend into
};

GitListing gitListedFiles(const QString &projectPath) {
    GitListing g;
    const QString canon = QFileInfo(projectPath).canonicalFilePath();
    if (canon.isEmpty()) return g;
    constexpr int kListCapBytes = 64 * 1024 * 1024;
    const GitWrap::Result r = GitWrap::run(
        canon,
        {QStringLiteral("ls-files"), QStringLiteral("-z"),
         QStringLiteral("--cached"), QStringLiteral("--others"),
         QStringLiteral("--exclude-standard")},
        kListCapBytes);
    if (!r.started || r.timedOut || r.crashed || r.exitCode != 0 ||
        r.stdoutTruncated)
        return g;
    for (const QByteArray &rel : r.stdoutBytes.split('\0')) {
        if (rel.isEmpty()) continue;
        QString path = QString::fromUtf8(rel);
        if (path.endsWith(QLatin1Char('/'))) {
            path.chop(1);
            g.open.insert(path);
        } else {
            g.files.insert(path);   // a submodule path too; see the walk
        }
        for (qsizetype i = path.lastIndexOf(QLatin1Char('/')); i > 0;
             i = path.lastIndexOf(QLatin1Char('/'), i - 1))
            g.dirs.insert(path.left(i));
    }
    // An empty list means a project git ignores whole (say, inside an
    // ignored directory of an enclosing repo); walking reads it as before.
    g.ok = !g.files.isEmpty();
    return g;
}

}  // namespace

QString buildProjectSourceBlob(const QString &projectPath,
                               const BlobOptions &opts) {
    // Build the existence index ONCE. The blob spans the WHOLE project
    // tree (minus build/VCS/cache dirs) — not just src/ — so spec
    // references to filenames (`remotecontrol.cpp`), package names
    // (`lua54-devel`), YAML keys (`x-checker-data`), and test-file
    // titles (`test_vtparser_simd.cpp`) all resolve naturally.
    //
    // Using substring-containment across a concatenated blob rather
    // than per-token grep: O(N) per lookup instead of O(files × tokens),
    // and correct for scoped names like `RemoteControl::dispatch` that
    // word-boundary grep fails on (the `::` breaks \b).
    static const QStringList kExts = {
        // Source code
        "*.cpp", "*.h", "*.c", "*.hpp", "*.cc", "*.cxx", "*.hxx",
        "*.py", "*.js", "*.ts", "*.tsx", "*.jsx",
        "*.go", "*.rs", "*.lua", "*.java", "*.kt",
        "*.qml", "*.sh", "*.bash", "*.zsh", "*.ps1",
        // Build / config / docs — carries filenames, package names,
        // CMake targets, JSON/YAML keys that specs routinely cite.
        "*.txt",        // CMakeLists.txt, requirements.txt
        "*.md",         // CHANGELOG.md, README.md, ROADMAP.md, PLUGINS.md
        "*.json",       // flathub manifests, VSCode launch
        "*.yml", "*.yaml",
        "*.toml",       // pyproject.toml, Cargo.toml
        "*.ini", "*.cfg",
        "*.xml",        // AppStream metainfo, .desktop-style
        "*.cmake",
        "*.in",         // CMake .in templates
        "*.pro", "*.pri",
    };
    // Excluded dirs — build artifacts and VCS/IDE noise that dilute the
    // index without adding signal. The core set is the shared audit
    // exclusion set (AuditEngine::excludedDirNames — ANTS-1709, the single
    // source of truth) plus a few VCS/IDE caches that only matter to this
    // spec-drift walk. `build` and the `build-*` glob are handled by the
    // literal + startsWith() check below. A name here is skipped at EVERY
    // depth of the walk, not only at the top.
    static const QSet<QString> kSkipDirNames = [] {
        QSet<QString> s(AuditEngine::excludedDirNames().cbegin(),
                        AuditEngine::excludedDirNames().cend());
        s += {QStringLiteral("build"), QStringLiteral(".svn"),
              QStringLiteral(".hg"), QStringLiteral(".ccls-cache"),
              // ANTS-2007 — review-artifact cache: a stale symbol lingering in
              // a cached report would mask real spec-drift in the source.
              QStringLiteral(".indie-review")};
        return s;
    }();
    QString sourceBlob;
    // ANTS-5100 — bounded: a file that would take the content half past
    // opts.maxBlobBytes (UTF-8 bytes read) is skipped, and later smaller files
    // still go in. A file over opts.maxFileBytes is not read at all.
    qint64 blobBytes = 0;
    if (opts.truncatedOut) *opts.truncatedOut = false;
    // ANTS-3600 — when opts.appendPathManifest, record every walked file's
    // project-relative path here and append it to the blob after the walk, so
    // a doc-cited *filename* resolves even when the file's content is
    // name-excluded / off-kExts / a markdown body. rootDir anchors the
    // relativeFilePath() computation.
    QString pathManifest;
    const QDir rootDir(projectPath);
    // ANTS-5623 — in a git project, read only what git lists, so an ignored
    // generated tree outside kSkipDirNames is neither read nor named in the
    // manifest. Outside git the walk is unfiltered, as before.
    const GitListing git = gitListedFiles(projectPath);
    // Walk the project tree manually so we can skip heavy dirs
    // without relying on QDirIterator's limited filtering.
    // `filtered` is false inside a tree git listed as one entry.
    std::function<void(const QString &, bool)> walk = [&](const QString &dir,
                                                          bool filtered) {
        QDir d(dir);
        const QFileInfoList entries = d.entryInfoList(
            QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden);
        for (const QFileInfo &fi : entries) {
            if (fi.isDir()) {
                if (kSkipDirNames.contains(fi.fileName())) continue;
                // Also skip build-* variants (build-debug, build-ci, …).
                if (fi.fileName().startsWith("build-")) continue;
                // ANTS-2007 — don't follow directory symlinks: a cyclic link
                // would recurse unboundedly and crash the walk.
                if (fi.isSymLink()) continue;
                // ANTS-5623 — enter only directories git lists files under;
                // a nested repo or submodule git names whole is walked
                // unfiltered.
                bool sub = filtered;
                if (filtered) {
                    const QString rel = rootDir.relativeFilePath(fi.filePath());
                    if (git.open.contains(rel) || git.files.contains(rel))
                        sub = false;
                    else if (!git.dirs.contains(rel))
                        continue;
                }
                walk(fi.filePath(), sub);
                continue;
            }
            // File.
            const QString name = fi.fileName();
            const QString rel = rootDir.relativeFilePath(fi.filePath());
            if (filtered && !git.files.contains(rel)) continue;   // ANTS-5623
            // ANTS-3600 phase 1 — record the rel-path UNCONDITIONALLY, before
            // any content gate below, so a doc-cited filename resolves via the
            // manifest even when the file is name-excluded / off-kExts / a
            // markdown body (docs/specs/ANTS-3600-audit-lane-contract-doc-literal.md § 2.3).
            if (opts.appendPathManifest) {
                pathManifest += rel;
                pathManifest += '\n';
            }
            // Phase 2 — content-concatenation gates.
            // Exclude spec.md files themselves — they're the *source*
            // of the tokens we're looking up, so including them in
            // the blob would make every spec token match itself and
            // silently neuter the whole lane.
            if (name == "spec.md") continue;
            // ANTS-2007 — the changelog/roadmap carry historical symbol names;
            // a token deleted from src/ but still cited there would mask the
            // drift it's meant to catch (the finding even says "no match in
            // src/"). Exclude them from the source blob.
            if (name == "ROADMAP.md" || name == "CHANGELOG.md") continue;
            // ANTS-3600 — the drift lane's own allowlist is a hidden *.txt at
            // root; keep its BODY out of the blob (else existsInSource would
            // self-resolve any token it lists, incl. in `#` comments, masking
            // real drift). Its path may still enter the manifest above
            // (harmless) — § 2.6.
            if (name == QStringLiteral(".ants_doc_drift_allow.txt")) continue;
            bool match = false;
            for (const QString &pat : kExts) {
                // pat is "*.ext"; compare suffix.
                if (pat.size() > 1 && name.endsWith(pat.mid(1),
                                                    Qt::CaseInsensitive)) {
                    match = true;
                    break;
                }
            }
            if (!match) continue;
            // ANTS-3600 — exclude *.md bodies when the caller asks (the
            // contract-doc drift lane): doc prose must not self-satisfy a
            // quoted literal. Non-`.md` code/config extensions are unaffected.
            if (!opts.includeMarkdownContents &&
                name.endsWith(QStringLiteral(".md"), Qt::CaseInsensitive))
                continue;
            // ANTS-5100 — over either bound, skipped; ANTS-6652 — and said so.
            if (fi.size() > opts.maxFileBytes ||
                blobBytes + fi.size() > opts.maxBlobBytes) {
                if (opts.truncatedOut) *opts.truncatedOut = true;
                continue;
            }
            QFile f(fi.filePath());
            if (f.open(QIODevice::ReadOnly)) {
                const QByteArray bytes = f.read(opts.maxFileBytes);
                blobBytes += bytes.size();
                sourceBlob += QString::fromUtf8(bytes);
                sourceBlob += '\n';
            }
        }
    };
    walk(projectPath, git.ok);
    // ANTS-3600 — the manifest (every walked rel-path) is appended AFTER the
    // content half so a quoted filename literal resolves via existsInSource's
    // substring containment without pulling any doc's prose into the blob.
    if (opts.appendPathManifest) sourceBlob += pathManifest;
    return sourceBlob;
}

// The three tests every existsInSource form runs, in this order; `contains`
// is the form's own containment test. The drift lanes' findings are the
// difference between the forms, so they differ in `contains` alone.
template <typename Contains>
static bool containsWithTailFallback(const QString &token, Contains contains) {
    if (contains(token)) return true;
    // Scoped fallback — `ClassName::method` and `file.cpp::member`
    // are documentation shorthand. The compound string rarely
    // appears literally (the declaration puts the class at the
    // file/class header and the member further down), so fall
    // back to looking for the last path component alone. Same
    // treatment for `.`-separated compounds (`module.func`).
    const int scopeIdx = token.lastIndexOf(QStringLiteral("::"));
    if (scopeIdx > 0) {
        const QString tail = token.mid(scopeIdx + 2);
        if (tail.size() >= 3 && contains(tail)) return true;
    }
    const int dotIdx = token.lastIndexOf('.');
    if (dotIdx > 0 && dotIdx < token.size() - 1) {
        const QString tail = token.mid(dotIdx + 1);
        // Only use this fallback when the tail is ≥4 chars and starts
        // with a letter — otherwise we'd
        // match file extensions (`*.cpp` → `cpp`) and get false
        // non-drift passes on literal filename tokens.
        // ANTS-6389 — and never for a path or a four-plus-letter file
        // extension: `config.json` must not pass because `parse_json` exists.
        static const QSet<QString> kFileExtensions = {
            QStringLiteral("json"), QStringLiteral("jsonl"), QStringLiteral("yaml"),
            QStringLiteral("toml"), QStringLiteral("html"), QStringLiteral("conf"),
            QStringLiteral("cmake"), QStringLiteral("lock"), QStringLiteral("proto"),
            QStringLiteral("java"), QStringLiteral("bash"), QStringLiteral("desktop"),
            QStringLiteral("service"), QStringLiteral("patch"), QStringLiteral("diff"),
            QStringLiteral("sqlite"), QStringLiteral("spec"),
        };
        const bool fileShaped = token.contains(QLatin1Char('/')) ||
                                kFileExtensions.contains(tail.toLower());
        if (!fileShaped && tail.size() >= 4 && tail[0].isLetter() && contains(tail))
            return true;
    }
    return false;
}

bool existsInSource(const QString &blob, const QString &token) {
    return containsWithTailFallback(token, [&blob](const QString &s) {
        return blob.contains(s, Qt::CaseSensitive);
    });
}

// ANTS-5067 — index construction. The two character classes below are the
// whole of the exactness argument: a token drawn only from a class can occur
// in the blob only inside a maximal run of that class, so the runs are a
// complete haystack for it. `pathChar` is the wider class and subsumes
// `idChar`, which is why a token is tested against the identifier runs first
// (smaller haystack) and the path runs second.
namespace {

// ANTS-6523 — the drift and coverage checks read each file only up to
// BlobOptions' per-file bound; a longer file is checked on its head.
QString readHead(QFile &f) {
    return QString::fromUtf8(f.read(BlobOptions{}.maxFileBytes));
}

inline bool idChar(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
        || (c >= '0' && c <= '9') || c == '_';
}
inline bool pathChar(unsigned char c) {
    return idChar(c) || c == '.' || c == ':' || c == '/' || c == '-';
}

template <typename Pred>
void collectRuns(const QByteArray &blob, Pred ok,
                 QSet<QByteArray> &set, QByteArray &runs) {
    const qsizetype n = blob.size();
    qsizetype i = 0;
    while (i < n) {
        while (i < n && !ok(static_cast<unsigned char>(blob[i]))) ++i;
        const qsizetype start = i;
        while (i < n && ok(static_cast<unsigned char>(blob[i]))) ++i;
        if (i <= start) continue;
        // ANTS-7319 — probe with a view of the blob; copy only a new run.
        const QByteArray probe =
            QByteArray::fromRawData(blob.constData() + start, i - start);
        // Distinct only: the concatenation is a haystack, so a repeated run
        // adds scan cost and no reachable position.
        if (!set.contains(probe)) {
            set.insert(QByteArray(probe.constData(), probe.size()));
            runs += probe;
            runs += '\n';   // never in either class, so it cannot join two runs
        }
    }
}

template <typename Pred>
bool allChars(const QByteArray &s, Pred ok) {
    if (s.isEmpty()) return false;
    for (char c : s)
        if (!ok(static_cast<unsigned char>(c))) return false;
    return true;
}

// The primary containment test, indexed. Mirrors the `blob.contains(token)`
// first line of the two-argument existsInSource.
bool indexContains(const SourceIndex &ix, const QByteArray &needle) {
    // Qt's containment says an empty needle is present in any haystack, and
    // the unindexed existsInSource inherits that from QString::contains. Match
    // it: the two must not differ on ANY input, and the equivalence test in
    // tests/features/feature_coverage caught this one.
    if (needle.isEmpty()) return true;
    if (ix.idSet.contains(needle) || ix.pathSet.contains(needle)) return true;
    if (allChars(needle, idChar))
        return QByteArrayMatcher(needle).indexIn(ix.idRuns) >= 0;
    if (allChars(needle, pathChar))
        return QByteArrayMatcher(needle).indexIn(ix.pathRuns) >= 0;
    // Outside both classes (a space, a quote, a bracket): no run structure to
    // exploit, so scan the blob exactly as the unindexed form does.
    return QByteArrayMatcher(needle).indexIn(ix.blob) >= 0;
}

// ANTS-2122 — indexContains, but only where the needle stands as a whole
// word: an identifier character at either end must not touch another one.
bool indexContainsWord(const SourceIndex &ix, const QByteArray &needle) {
    if (needle.isEmpty()) return true;
    // Every occurrence of an identifier-only needle lies inside one maximal
    // identifier run, and it is a whole word exactly when it IS that run.
    if (allChars(needle, idChar)) return ix.idSet.contains(needle);
    const QByteArray &hay = allChars(needle, pathChar) ? ix.pathRuns : ix.blob;
    const bool checkLeft = idChar(static_cast<unsigned char>(needle.front()));
    const bool checkRight = idChar(static_cast<unsigned char>(needle.back()));
    const QByteArrayMatcher matcher(needle);
    for (qsizetype p = matcher.indexIn(hay); p >= 0; p = matcher.indexIn(hay, p + 1)) {
        if (checkLeft && p > 0 && idChar(static_cast<unsigned char>(hay[p - 1])))
            continue;
        const qsizetype end = p + needle.size();
        if (checkRight && end < hay.size()
            && idChar(static_cast<unsigned char>(hay[end])))
            continue;
        return true;
    }
    return false;
}

}  // namespace

SourceIndex buildSourceIndex(QString blob) {
    SourceIndex ix;
    ix.blob = blob.toUtf8();
    blob = QString();
    collectRuns(ix.blob, idChar,   ix.idSet,   ix.idRuns);
    collectRuns(ix.blob, pathChar, ix.pathSet, ix.pathRuns);
    return ix;
}

bool existsInSource(const SourceIndex &ix, const QString &token) {
    return containsWithTailFallback(token, [&ix](const QString &s) {
        return indexContains(ix, s.toUtf8());
    });
}

// The same three tests, each as a whole word.
static bool existsInSourceAsWord(const SourceIndex &ix, const QString &token) {
    return containsWithTailFallback(token, [&ix](const QString &s) {
        return indexContainsWord(ix, s.toUtf8());
    });
}

// ANTS-6652 — a drift lane's findings, plus one project-level line when the
// blob left a file out: a name held only there reads as drift, so the lane
// says its findings may overcount.
static QString withTruncationNote(const QString &findings, bool truncated) {
    if (!truncated || findings.isEmpty()) return findings;
    const BlobOptions bounds;
    return QStringLiteral(".:1: the source index is incomplete (a file over %1 MiB "
                          "or past the %2 MiB total was not read), so a name held "
                          "only there reads as drift\n")
               .arg(bounds.maxFileBytes >> 20).arg(bounds.maxBlobBytes >> 20) +
           findings;
}

QString runSpecDriftCheck(const QString &projectPath) {
    // Bail cleanly when the project doesn't use the convention. The audit
    // framework treats empty output as "no findings" — the whole lane
    // becomes a silent no-op, which is what we want for projects without
    // a tests/features/ corpus or without a src/ tree.
    QDir projectDir(projectPath);
    if (!projectDir.exists("src")) return {};
    if (!projectDir.exists("tests/features")) return {};

    // ANTS-4098 — append the path manifest. A feature spec cites FILES as
    // often as symbols (its own sibling test, a fixture, a config it drives),
    // and a filename is not present in its own contents. With contents alone
    // such a citation resolved only when some *other* file's text happened to
    // name it — true here, where CMakeLists.txt lists every test source, and
    // false on a project whose tests are collected by convention (pytest and
    // friends), where every cited test file read as drift. The manifest makes
    // the file's existence the evidence, which is what the citation claims.
    // A symbol that exists nowhere is unaffected: it is in no path either.
    bool truncated = false;
    QString sourceBlob = buildProjectSourceBlob(
        projectPath,
        BlobOptions{.appendPathManifest = true, .truncatedOut = &truncated});
    if (sourceBlob.isEmpty()) return {};

    // ANTS-5067 — index once, then answer every token against it. Measured on
    // this project the scan-per-token form cost 12.0 s here, on the GUI thread.
    const SourceIndex index = buildSourceIndex(std::move(sourceBlob));
    // ANTS-2122 — whole words only, so a renamed `parse` is not hidden by a
    // surviving `parseRequest`.
    auto resolves = [&index](const QString &tok) {
        return existsInSourceAsWord(index, tok);
    };

    QString out;
    const QDir featuresDir(projectPath + "/tests/features");
    const QFileInfoList featureDirs =
        featuresDir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo &fi : featureDirs) {
        const QString specPath = fi.filePath() + "/spec.md";
        QFile specFile(specPath);
        if (!specFile.open(QIODevice::ReadOnly)) continue;
        const QString specText = readHead(specFile);
        specFile.close();

        const QList<SpecToken> drift = findDriftTokens(specText, resolves);
        const QString relPath = projectDir.relativeFilePath(specPath);
        for (const SpecToken &d : drift) {
            // ANTS-2113 H1 — the search is whole-tree (buildProjectSourceBlob
            // walks the project, not just src/) so the test corpus can resolve
            // a spec's own gtest case names; the old "no match in src/" message
            // lied about that scope. Empirically, excluding tests/ to make the
            // "src/" claim true floods the lane with false drift on every
            // spec-cited test-case name, so whole-tree is the correct design —
            // the message is what gets fixed. Matching is by whole word
            // (ANTS-2122, `resolves` above).
            out += QString("%1:%2: spec references `%3` but no match in "
                           "project sources\n")
                       .arg(relPath, QString::number(d.line)).arg(d.token);
        }
    }
    return withTruncationNote(out, truncated).trimmed();
}

QSet<QString> loadAllowlist(const QString &projectPath) {
    QSet<QString> allow;
    QFile f(projectPath + "/.ants_doc_drift_allow.txt");
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return allow;  // absent
    const QString text = readHead(f);
    const QStringList lines = text.split('\n');
    for (const QString &raw : lines) {
        // trimmed() strips surrounding whitespace AND a trailing \r (CRLF).
        const QString line = raw.trimmed();
        if (line.isEmpty()) continue;
        if (line.startsWith('#')) continue;   // whole-line comment only
        allow.insert(line);
    }
    return allow;
}

// ANTS-3849 — one contract-doc directory's scan. Split out of the former
// combined runner so the two lanes below report as separate audit categories.
// Measured on this corpus the specs half carries ~1,100 findings against the
// standards half's ~64, and a single shared category made the readable half
// unreadable: anything genuine in it was invisible under by-construction
// noise. The extraction contract is shared; the scope differs, and the specs
// lane also skips design discussion (skipSpecDesign, ANTS-4994).

// ANTS-4994 — a spec heading whose section is design discussion by name:
// what was wrong, what is not built, what was turned down. A name there need
// not exist in source. Leading numbering ("1.", "4.a", "§ 5") is ignored.
// Measured 2026-11-21: these headings and superseded specs held 255 of the
// specs lane's 1,248 findings; claims of fact sit under Invariants and Tests.
static bool isSpecDesignHeading(const QString &text) {
    static const QRegularExpression numbering(
        QStringLiteral("^(?:§\\s*)?(?:\\d+(?:\\.\\d+)*(?:\\.?[a-z])?[.)]?\\s+)?"));
    const QString t = text.mid(numbering.match(text).capturedLength()).toLower();
    for (const char *p : {"problem", "out of scope", "non-goal", "open question",
                          "rejected", "alternative", "why not"})
        if (t.startsWith(QLatin1String(p))) return true;
    return false;
}

// ANTS-4994 — a spec whose Status line opens with "superseded": its names
// describe a design another spec replaced.
static bool isSupersededSpec(const QStringList &lines) {
    static const QRegularExpression status(
        QStringLiteral("^\\s*[*_]*status[*_]*\\s*:[*_\\s]*superseded"),
        QRegularExpression::CaseInsensitiveOption);
    for (int i = 0; i < lines.size() && i < 40; ++i)
        if (status.match(lines.at(i)).hasMatch()) return true;
    return false;
}

static QString contractDocDriftIn(const QString &projectPath,
                                  const QString &sub,
                                  bool skipSpecDesign = false) {
    // Silent no-op ("" == "no findings") when THIS lane's dir is absent
    // (INV-9); each lane answers only for its own directory.
    const QDir projectDir(projectPath);
    const QString dirPath = projectPath + '/' + sub;
    if (!QDir(dirPath).exists()) return {};

    // *.md bodies excluded so doc prose can't self-satisfy a literal; a path
    // manifest so quoted filenames still resolve (§ 2.3). Designated
    // initializers guard against a silent field-swap (CLAUDE.md § 5 idiom).
    bool truncated = false;
    QString blob = buildProjectSourceBlob(
        projectPath,
        BlobOptions{.includeMarkdownContents = false, .appendPathManifest = true,
                    .truncatedOut = &truncated});
    if (blob.isEmpty()) return {};

    // ANTS-5067 — index once per lane, then answer every token against it.
    // Measured: the scan-per-token form cost 2.3 s (standards) and 17.3 s
    // (specs) on the GUI thread; indexed, both are under half a second.
    //
    // The two registered lanes ask for byte-identical blobs, so building this
    // once for both would save one walk and one index build per audit. That is NOT done
    // here, deliberately: a cache keyed on the project path answers a later
    // audit from a tree that has since been edited, which turns a lane whose
    // whole job is noticing drift into one that cannot see it. Tried with a
    // 2 s TTL and ContractDocDrift.RealFilenamesResolveViaManifest caught it
    // immediately. Sharing needs a caller that owns both lanes and builds once
    // per audit — tracked separately.
    const SourceIndex index = buildSourceIndex(std::move(blob));

    const QSet<QString> allow = loadAllowlist(projectPath);

    QString out;
    // Every *.md under the dir (recursive), sorted for stable output order.
    QStringList docPaths;
    QDirIterator it(dirPath, {QStringLiteral("*.md")}, QDir::Files,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) docPaths << it.next();
    docPaths.sort();
    for (const QString &docPath : docPaths) {
        QFile docFile(docPath);
        if (!docFile.open(QIODevice::ReadOnly)) continue;
        const QString docText = readHead(docFile);
        docFile.close();
        const QString relPath = projectDir.relativeFilePath(docPath);
        QVector<MarkdownScan::Heading> designSections;
        if (skipSpecDesign) {
            const QStringList lines = docText.split('\n');
            if (isSupersededSpec(lines)) continue;
            for (const MarkdownScan::Heading &h : MarkdownScan::headings(lines))
                if (isSpecDesignHeading(h.text)) designSections << h;
        }
        const auto inDesign = [&designSections](int line) {
            for (const MarkdownScan::Heading &h : designSections)
                if (line >= h.line && line <= h.endLine) return true;
            return false;
        };
        for (const SpecToken &t : extractDocLiteralTokens(docText)) {
            if (allow.contains(t.token)) continue;
            if (inDesign(t.line)) continue;
            if (existsInSource(index, t.token)) continue;
            out += QString("%1:%2: doc references `%3` but no match in "
                           "project sources\n")
                       .arg(relPath, QString::number(t.line)).arg(t.token);
        }
    }
    return withTruncationNote(out, truncated).trimmed();
}

// ANTS-3849 — the two registered lanes. Standards is the readable half and is
// where ANTS-4138's signal lives (docs citing unmirrored global standards);
// specs is the large half, kept reporting because a 40-finding hand-read found
// genuinely absent identifiers asserted as fact inside it.
QString runContractDocDriftStandardsCheck(const QString &projectPath) {
    return contractDocDriftIn(projectPath, QStringLiteral("docs/standards"));
}

QString runContractDocDriftSpecsCheck(const QString &projectPath) {
    return contractDocDriftIn(projectPath, QStringLiteral("docs/specs"),
                              /*skipSpecDesign=*/true);
}

QString runChangelogCoverageCheck(const QString &projectPath) {
    QFile clog(projectPath + "/CHANGELOG.md");
    if (!clog.open(QIODevice::ReadOnly)) return {};
    const QString clogText = readHead(clog);
    clog.close();

    // Collect all feature spec titles. Title is the spec.md's H1, its first
    // line past any blank lines and HTML comment lines. A spec whose first
    // such line is not an H1 contributes nothing — it would never match.
    QStringList titles;
    const QDir featuresDir(projectPath + "/tests/features");
    if (featuresDir.exists()) {
        const QFileInfoList featureDirs = featuresDir.entryInfoList(
            QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        for (const QFileInfo &fi : featureDirs) {
            QFile specFile(fi.filePath() + "/spec.md");
            if (!specFile.open(QIODevice::ReadOnly)) continue;
            QString firstLine;
            bool inComment = false;
            for (int n = 0; n < 64 && !specFile.atEnd(); ++n) {
                const QString l = QString::fromUtf8(specFile.readLine(4096)).trimmed();
                if (inComment || l.startsWith(QLatin1String("<!--"))) {
                    inComment = !l.contains(QLatin1String("-->"));
                    continue;
                }
                if (l.isEmpty()) continue;
                firstLine = l;
                break;
            }
            specFile.close();
            if (firstLine.startsWith("# "))
                titles << firstLine.mid(2).trimmed();
        }
    }
    // No specs at all → this project doesn't use the feature-conformance
    // convention. Don't flood it with coverage warnings; silently skip.
    if (titles.isEmpty()) return {};

    // ANTS-4099 — id-keyed coverage, checked before the prose match below.
    // An entry written by `changelog_log` carries its ticket id in a trailing
    // `(PROJ-NNNN)`, and the feature locking it cites the same id in its spec
    // or test. That id is an exact join key; prose is not, because a
    // changelog headline is written for users and a spec title for
    // developers, so the better the headline reads the worse it matches.
    // Scanned lazily and once — a project with no ids pays nothing.
    QSet<QString> corpusIds;
    bool corpusIdsLoaded = false;
    auto idIsCovered = [&](const QString &id) {
        if (!corpusIdsLoaded) {
            corpusIdsLoaded = true;
            static const QRegularExpression anyIdRe(
                R"(\b[A-Za-z][A-Za-z0-9]{1,15}-\d+\b)");
            const QFileInfoList dirs = featuresDir.entryInfoList(
                QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
            for (const QFileInfo &fd : dirs) {
                const QFileInfoList files =
                    QDir(fd.filePath()).entryInfoList(QDir::Files);
                for (const QFileInfo &ff : files) {
                    QFile f(ff.filePath());
                    if (!f.open(QIODevice::ReadOnly)) continue;
                    const QString text = readHead(f);
                    f.close();
                    QRegularExpressionMatchIterator it =
                        anyIdRe.globalMatch(text);
                    while (it.hasNext())
                        corpusIds.insert(it.next().captured(0));
                }
            }
        }
        return corpusIds.contains(id);
    };

    const QList<ChangelogBullet> bullets =
        extractTopVersionBullets(clogText, /*skipUnreleased=*/true);

    QString out;
    for (const ChangelogBullet &b : bullets) {
        // Only Added and Fixed claim a feature-level behavior that should
        // have a locking test. Changed/Removed/Deprecated/Security are
        // often internal or intentionally untested at the feature level.
        if (b.section != "Added" && b.section != "Fixed") continue;
        const QString entryId = extractChangelogEntryId(b.text);
        if (!entryId.isEmpty() && idIsCovered(entryId)) continue;
        if (bulletMatchesAnyTitle(b.text, titles)) continue;
        QString preview = b.text;
        if (preview.size() > 90) preview = preview.left(87) + "…";
        out += QString("CHANGELOG.md:%1: [%2] %3 — no matching tests/features/*/spec.md\n")
                   .arg(b.line).arg(b.section, preview);
    }
    return out.trimmed();
}

} // namespace FeatureCoverage
