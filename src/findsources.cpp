// ANTS-1636 — find_sources implementation. See header for contract.

#include "findsources.h"
#include "codewalk.h"           // ANTS-4120 — the generated-file predicate
#include "fileoutline.h"        // isCFamilyExt — the one C-family list
#include "projectsettings.h"   // ANTS-3489 — source_roots / test_roots override

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

#include <algorithm>

#include <atomic>
#include <system_error>
#include <thread>
#include <vector>

namespace FindSources {

namespace {

// Body hits one token counts per file, across all its variants (ANTS-7285).
constexpr int kTokenHitCap = 50;

// ANTS-3444 — ASCII-lowercase a byte buffer in place. find_sources
// matches identifier/keyword needles that are ASCII, so folding the
// haystack bytes (A-Z -> a-z) and searching with QByteArray::indexOf
// avoids the full UTF-16 decode + lowercased-copy that dominated the
// per-file cost. UTF-8 continuation bytes are 0x80-0xBF, so an ASCII
// needle can never straddle a multibyte boundary; the byte search is
// exact for the ASCII domain.
void asciiLowerInPlace(QByteArray &b) {
    char *const d = b.data();
    const int n = b.size();
    for (int i = 0; i < n; ++i) {
        const char c = d[i];
        if (c >= 'A' && c <= 'Z') d[i] = static_cast<char>(c - 'A' + 'a');
    }
}

bool looksLikeRoadmapId(const QString &t) {
    // INV-1 — drop bare ANTS-NNNN tokens. Including them in the regex
    // matches roadmap-id text that almost never lives in source code,
    // wasting the per-file scan budget on a guaranteed miss.
    //
    // ANTS-4500 § 4.4 — `S?` so a synthesised id is recognised as a roadmap id
    // here too, and dropped for the same reason a declared one is.
    static const QRegularExpression rx(QStringLiteral("^[A-Z]{2,8}-S?\\d+$"));
    return rx.match(t).hasMatch();
}

QString toSnakeCase(const QString &t) {
    // CamelCase / camelCase / mixedCase → camel_case. Conservative —
    // only injects an underscore at a [a-z][A-Z] boundary, so an all-caps
    // run stays joined (`MCPServer` → `mcpserver`).
    QString out;
    out.reserve(t.size() + 4);
    for (int i = 0; i < t.size(); ++i) {
        const QChar c = t.at(i);
        if (i > 0 && c.isUpper()
            && t.at(i - 1).isLower()) {
            out += QLatin1Char('_');
        }
        out += c.toLower();
    }
    return out;
}

QString toCamelFromSnake(const QString &t) {
    // foo_bar_baz → fooBarBaz. Leaves an all-lowercase token unchanged.
    QString out;
    out.reserve(t.size());
    bool capNext = false;
    for (const QChar c : t) {
        if (c == QLatin1Char('_') || c == QLatin1Char('-')) {
            capNext = true;
            continue;
        }
        if (capNext) {
            out += c.toUpper();
            capNext = false;
        } else {
            out += c;
        }
    }
    return out;
}

QString dropSeparators(const QString &t) {
    QString out;
    out.reserve(t.size());
    for (const QChar c : t) {
        if (c != QLatin1Char('_') && c != QLatin1Char('-')) {
            out += c.toLower();
        }
    }
    return out;
}

// Append `path` to `out` if it's a C-family source file (the extensions
// FileOutline::isCFamilyExt names). Skips obvious generated artefacts.
void maybeAddSource(QVector<QString> *out, const QString &relPath) {
    if (!FileOutline::isCFamilyExt(QFileInfo(relPath).suffix())) return;
    // INV-6 — skip generated files: anything under a /generated/ path, and
    // every file name CodeWalk::isGeneratedSource calls generated (ANTS-4120).
    const QString base = relPath.mid(relPath.lastIndexOf(QLatin1Char('/')) + 1);
    if (relPath.contains(QLatin1String("/generated/")) ||
        CodeWalk::isGeneratedSource(base))
        return;
    out->append(relPath);
}

// Enumerate the source-file candidate set under a canonical project
// root, filtered by maybeAddSource. Shared by findSources() (the query)
// and prewarm() (the page-cache warm) so the two can never scan a
// different set (ANTS-3444a).
//
// ANTS-3489 — the walked roots honour .ants/project.json
// source_roots / test_roots (ANTS-2160), falling back to the src/ + tests/
// default. A C/C++ project laid out under a non-src/ root (declared in
// project.json) is now scanned instead of silently yielding zero candidates
// (files_scanned:0 → every token "unmatched", indistinguishable from
// "scanned but no hit"). Mirrors codebaseindex.cpp::candidates. Vendored /
// build-output / virtualenv trees are pruned via ProjectSettings::isNoiseDir
// so a flat-root source_roots=["."] can't drag a committed venv into the set.
QVector<QString> collectCandidates(const QString &rootCanonical) {
    QVector<QString> candidates;
    candidates.reserve(512);
    const ProjectSettings::Settings settings =
        ProjectSettings::load(rootCanonical);
    QStringList roots = ProjectSettings::resolveRoots(
        rootCanonical, settings.sourceRoots, QStringLiteral("src"));
    roots += ProjectSettings::resolveRoots(
        rootCanonical, settings.testRoots, QStringLiteral("tests"));
    roots.removeDuplicates();

    // ANTS-7443 — CodeWalk::walkTree is the walk codebase_index uses too.
    for (const QString &subdir : roots) {
        CodeWalk::walkTree(rootCanonical, subdir,
                           [&](const QFileInfo &fi, const QString &rel) {
                               if (fi.isReadable()) maybeAddSource(&candidates, rel);
                               return false;
                           });
    }
    // Declared roots may nest (source_roots=["."] contains the tests default);
    // dedup so a file isn't scanned twice.
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()),
                     candidates.end());
    return candidates;
}

}  // namespace

QString classifyRole(const QString &relPath, const QStringList &testRoots) {
    if (CodeWalk::isTestPath(relPath, testRoots)) return QStringLiteral("test");
    const QString name = relPath.mid(relPath.lastIndexOf(QLatin1Char('/')) + 1);
    const int dot = name.lastIndexOf(QLatin1Char('.'));
    const QString ext = dot < 0 ? QString() : name.mid(dot + 1).toLower();
    if (ext == QLatin1String("h") || ext == QLatin1String("hpp")
        || ext == QLatin1String("hh") || ext == QLatin1String("hxx"))
        return QStringLiteral("header");
    return QStringLiteral("impl");
}

QStringList tokenise(const QString &topic) {
    // INV-1 — split on whitespace + common punctuation. Tokens shorter
    // than 3 chars are dropped (`a`, `to`, `in` are too noisy to scan).
    // A snake_case word stays one token (ANTS-7285), so variantsForToken
    // gives it its camel and Pascal forms.
    // ANTS-4776 — constant pattern: compile once, not once per query.
    static const QRegularExpression sep(
        QStringLiteral("[\\s/\\.\\(\\),:;]+"));
    QStringList raw = topic.split(sep, Qt::SkipEmptyParts);
    QStringList out;
    out.reserve(raw.size());
    for (QString &t : raw) {
        t = t.trimmed();
        if (t.size() < 3) continue;
        if (looksLikeRoadmapId(t)) continue;
        out.append(t);
    }
    return out;
}

QStringList variantsForToken(const QString &token) {
    QStringList v;
    const QString lower = token.toLower();
    v.append(lower);

    const QString snake = toSnakeCase(token);
    if (!snake.isEmpty() && !v.contains(snake)) v.append(snake);

    const QString camel = toCamelFromSnake(lower);
    if (!camel.isEmpty() && !v.contains(camel)) v.append(camel);
    // Strict-camel (snake → camelCase via TitleCase first letter only
    // when the token has separators — covers `model_auto_switch` →
    // `ModelAutoSwitch` matches in CamelCase class names).
    if (lower.contains(QLatin1Char('_')) || lower.contains(QLatin1Char('-'))) {
        QString pascal = camel;
        if (!pascal.isEmpty()) pascal[0] = pascal[0].toUpper();
        if (!v.contains(pascal)) v.append(pascal);
    }

    const QString flat = dropSeparators(lower);
    if (!flat.isEmpty() && !v.contains(flat)) v.append(flat);

    return v;
}

namespace {

Options clampOptions(Options opts) {
    if (opts.maxResults <= 0) opts.maxResults = Options{}.maxResults;
    if (opts.maxResults > opts.maxResultsHard) opts.maxResults = opts.maxResultsHard;
    if (opts.contentByteCap <= 0) opts.contentByteCap = Options{}.contentByteCap;
    return opts;
}

// Each token's spellings, and the same spellings as ASCII-lowercased needle
// bytes, index-aligned so a needle's hit can be reported by its spelling.
// Variants are lowercase except the optional PascalCase one; matching is
// case-insensitive throughout, so the case is informational.
struct Needles {
    QStringList tokens;
    QVector<QStringList> variants;
    // ANTS-3444 — lowered once, not per file. variantsForToken never yields
    // an empty variant, so the two arrays stay 1:1.
    QVector<QVector<QByteArray>> bytes;
};

Needles buildNeedles(const QStringList &tokens) {
    Needles n;
    n.tokens = tokens;
    for (const QString &t : tokens) {
        const QStringList variants = variantsForToken(t);
        QVector<QByteArray> lowered;
        lowered.reserve(variants.size());
        for (const QString &v : variants) {
            QByteArray nb = v.toUtf8();
            asciiLowerInPlace(nb);
            lowered.append(nb);
        }
        n.variants.append(variants);
        n.bytes.append(lowered);
    }
    return n;
}

// How many distinct tokens a file NAME matches, by any variant. One token is
// one match, however many of its variants appear.
int scoreName(const QString &rel, const Needles &n, QVector<int> *tokenHits,
              QStringList *evidence) {
    const QString lowerName = QFileInfo(rel).fileName().toLower();
    int matches = 0;
    for (int i = 0; i < n.tokens.size(); ++i) {
        for (const QString &v : n.variants.at(i)) {
            if (!lowerName.contains(v.toLower())) continue;
            ++matches;
            ++(*tokenHits)[i];
            evidence->append(QStringLiteral("filename matches \"%1\"").arg(v));
            break;
        }
    }
    return matches;
}

// Variant occurrences in the first contentByteCap bytes of the file, each
// token capped at kTokenHitCap. A file the name missed can still rank here.
int scoreBody(const QString &path, const Needles &n, int contentByteCap,
              QVector<int> *tokenHits, QStringList *evidence) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return 0;
    // ANTS-3444 — fold the raw bytes to lowercase ASCII in place and search
    // with QByteArray::indexOf, skipping a UTF-16 decode and lowered copy.
    QByteArray data = f.read(contentByteCap);
    asciiLowerInPlace(data);
    int hits = 0;
    for (int i = 0; i < n.tokens.size(); ++i) {
        int tokenLocalHits = 0;
        QString matchedVariant;
        const QVector<QByteArray> &needles = n.bytes.at(i);
        for (int vi = 0; vi < needles.size(); ++vi) {
            const QByteArray &needle = needles.at(vi);
            if (needle.isEmpty()) continue;
            int from = 0;
            while (tokenLocalHits < kTokenHitCap) {
                const int at = data.indexOf(needle, from);
                if (at < 0) break;
                ++tokenLocalHits;
                from = at + needle.size();
            }
            if (tokenLocalHits > 0 && matchedVariant.isEmpty())
                matchedVariant = n.variants.at(i).at(vi);
        }
        if (tokenLocalHits == 0) continue;
        hits += tokenLocalHits;
        ++(*tokenHits)[i];
        if (evidence->size() < 2)
            evidence->append(QStringLiteral("\"%1\" × %2 in body")
                                 .arg(matchedVariant).arg(tokenLocalHits));
    }
    return hits;
}

// Score desc, then path asc for a stable order; cut to maxResults.
void rankAndCap(Result *r, int maxResults) {
    std::sort(r->files.begin(), r->files.end(), [](const FileHit &a, const FileHit &b) {
        if (a.score != b.score) return a.score > b.score;
        return a.path < b.path;
    });
    if (r->files.size() > maxResults) {
        r->files.resize(maxResults);
        r->truncated = true;
    }
}

}  // namespace

Result findSources(const QString &topic,
                   const QString &projectRoot,
                   const Options &optsIn) {
    Result r;

    QFileInfo rootInfo(projectRoot);
    if (!rootInfo.isDir()) return r;
    const QString rootCanonical = rootInfo.canonicalFilePath();
    if (rootCanonical.isEmpty()) return r;

    const Options opts = clampOptions(optsIn);
    const QStringList tokens = tokenise(topic);
    if (tokens.isEmpty()) return r;
    const QStringList testRoots =
        ProjectSettings::load(rootCanonical).testRoots.value_or(QStringList());
    const Needles needles = buildNeedles(tokens);

    // Walk the declared roots — find_sources is for source code.
    QVector<QString> candidates = collectCandidates(rootCanonical);
    // ANTS-5103 — a bounded scan: the first maxFiles candidates (sorted),
    // with walkCapped saying the rest were left out.
    if (opts.maxFiles > 0 && candidates.size() > opts.maxFiles) {
        candidates.resize(opts.maxFiles);
        r.walkCapped = true;
    }
    r.filesScanned = candidates.size();

    // ANTS-7370 — score the candidates on up to kScoreThreads threads, each
    // taking the next one; every candidate keeps its own counts, merged below
    // in candidate order.
    struct Scored {
        int nameMatches = 0;
        int bodyHits = 0;
        QStringList nameEvidence, bodyEvidence;
        QVector<int> tokenHits;
    };
    std::vector<Scored> scored(static_cast<size_t>(candidates.size()));
    std::atomic<qsizetype> next{0};
    const auto scoreRest = [&] {
        for (qsizetype i; (i = next++) < candidates.size();) {
            Scored &s = scored[static_cast<size_t>(i)];
            const QString &rel = candidates.at(i);
            s.tokenHits.fill(0, tokens.size());
            s.nameMatches = scoreName(rel, needles, &s.tokenHits, &s.nameEvidence);
            s.bodyHits = scoreBody(rootCanonical + QLatin1Char('/') + rel, needles,
                                   opts.contentByteCap, &s.tokenHits, &s.bodyEvidence);
        }
    };
    constexpr unsigned kScoreThreads = 4;
    std::vector<std::thread> workers;
    for (unsigned t = 1; t < kScoreThreads && qsizetype(t) < candidates.size(); ++t) {
        try {
            workers.emplace_back(scoreRest);
        } catch (const std::system_error &) {
            break;   // no thread to be had: this thread scores the rest
        }
    }
    scoreRest();
    for (std::thread &w : workers) w.join();

    // Hits per token, by file name or body. Only zero is read: it makes the
    // token an unmatched term.
    QVector<int> tokenHitCount(tokens.size(), 0);
    for (qsizetype c = 0; c < candidates.size(); ++c) {
        const Scored &s = scored[static_cast<size_t>(c)];
        for (int t = 0; t < tokens.size(); ++t) tokenHitCount[t] += s.tokenHits.at(t);
        const QString &rel = candidates.at(c);
        const int nameMatches = s.nameMatches;
        const int bodyHits = s.bodyHits;
        const QStringList &nameEvidence = s.nameEvidence;
        const QStringList &bodyEvidence = s.bodyEvidence;
        if (nameMatches == 0 && bodyHits == 0) continue;

        FileHit hit;
        hit.path  = rel;
        hit.role  = classifyRole(rel, testRoots);
        // 50 per name-matched token (a heavy bias toward name hits) plus the
        // body count clamped to [0, 60].
        hit.score = nameMatches * 50 + std::min(bodyHits, 60);
        hit.evidence = nameEvidence;
        for (const QString &e : bodyEvidence) {
            if (hit.evidence.size() >= 3) break;
            hit.evidence.append(e);
        }
        r.files.append(hit);
    }
    rankAndCap(&r, opts.maxResults);

    // unmatchedTerms — the original input tokens with zero hits.
    for (int i = 0; i < tokens.size(); ++i)
        if (tokenHitCount[i] == 0) r.unmatchedTerms.append(tokens.at(i));
    return r;
}

int prewarm(const QString &projectRoot) {
    QFileInfo rootInfo(projectRoot);
    if (!rootInfo.isDir()) return 0;
    const QString rootCanonical = rootInfo.canonicalFilePath();
    if (rootCanonical.isEmpty()) return 0;

    const QVector<QString> candidates = collectCandidates(rootCanonical);

    // findSources reads at most Options::contentByteCap bytes per file, so
    // warming exactly that prefix (no more) is enough to make its first read
    // hit the page cache without wasting I/O.
    const qint64 contentByteCap = Options{}.contentByteCap;
    QByteArray scratch;  // reused; holds one file's prefix at a time
    for (const QString &rel : candidates) {
        QFile f(rootCanonical + QLatin1Char('/') + rel);
        if (f.open(QIODevice::ReadOnly)) {
            // The read pulls the file's leading pages into the OS cache;
            // the returned bytes are discarded on the next iteration.
            scratch = f.read(contentByteCap);
        }
    }
    return candidates.size();
}

}  // namespace FindSources
