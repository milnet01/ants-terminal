// ANTS-2021 — read_region slicing helper. Pure (Qt6::Core-only). Reads the
// file line-by-line, stopping at the earlier of end_line or the incremental
// max_bytes boundary, so peak heap stays ≤ max_bytes regardless of the
// requested range or file size. Symbol mode resolves a [start,end) range via
// the flat file_outline. See docs/specs/ANTS-2021-read-region-mcp-tool-read.md.

#include "readregion.h"
#include "digitseparator.h"

#include "boundedreadline.h"
#include "fileoutline.h"
#include "utf8cut.h"
#include "markdownscan.h"
#include "pathvalidation.h"
#include "rawstring.h"
#include "secretredact.h"

#include <QByteArray>
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QVector>

#include <algorithm>
#include <climits>
#include <functional>
#include <utility>

// ANTS-4700 — see readregion.h. The body is ANTS-1876's, moved here so the
// per-line clip and workspace_search's `max_match_bytes` cannot drift on the
// marker; rcClipMatchBytes now delegates to this.
QString ReadRegion::clipToBytes(const QString &s, int capBytes) {
    if (capBytes <= 0) return s;
    const QByteArray utf8 = s.toUtf8();
    if (utf8.size() <= capBytes) return s;
    // Reserve 3 bytes for the UTF-8 ellipsis (U+2026 -> E2 80 A6).
    constexpr int kEllipsisBytes = 3;
    int budget = capBytes - kEllipsisBytes;
    if (budget < 0) budget = 0;
    // The marker is a CHARACTER, not three bytes (ANTS-4389).
    return QString::fromUtf8(Utf8Cut::prefix(utf8, budget)) + QChar(0x2026);
}


namespace ReadRegion {

// ANTS-4556 — shared with roadmap_log's bad_section refusal, so it lives
// in the namespace proper rather than this file's anonymous one.
// ANTS-4350 — rank a document's headings against a query slug that matched
// nothing, so the refusal carries near-misses instead of a dead end. Reported
// five times independently, and the reports settled the ranking between them
// because the two failure shapes pull opposite ways: a caller who half-
// remembers a title gets the WORDS right and the number wrong, while a caller
// working from a cross-reference ("commits.md § 1.1") gets the NUMBER right
// and the words wrong. Ranking on the number alone answers only the second.
// So non-numeric word overlap is the primary key and a shared leading numeric
// token is the tiebreak.
//
// Nothing scoring is not a failure: the list falls back to document order,
// which for a standards file is short and still turns a refusal into an
// answer. Capped so a large document does not pay a big refusal body.
QStringList rankSectionCandidates(const QString &wantSlug,
                                  const QStringList &slugs) {
    constexpr int kPrefixTier = 1 << 20;   // above any slug's possible overlap
    if (slugs.isEmpty()) return {};

    const auto isNumeric = [](const QString &tok) {
        if (tok.isEmpty()) return false;
        for (const QChar c : tok)
            if (!c.isDigit()) return false;
        return true;
    };
    const auto split = [](const QString &s) {
        return s.split(QLatin1Char('-'), Qt::SkipEmptyParts);
    };

    QSet<QString> wantWords;
    QString wantNum;
    for (const QString &t : split(wantSlug)) {
        if (isNumeric(t)) { if (wantNum.isEmpty()) wantNum = t; }
        else wantWords.insert(t);
    }

    struct Scored { int score = 0; int order = 0; QString slug; };
    QVector<Scored> scored;
    scored.reserve(slugs.size());
    for (int i = 0; i < slugs.size(); ++i) {
        int overlap = 0;
        QString num;
        for (const QString &t : split(slugs[i])) {
            if (isNumeric(t)) { if (num.isEmpty()) num = t; }
            else if (wantWords.contains(t)) ++overlap;
        }
        const int numMatch = (!wantNum.isEmpty() && num == wantNum) ? 1 : 0;
        // ANTS-6211 — a slug that starts with the query outranks any overlap:
        // the caller typed the start of this very slug.
        const int prefixTier = slugs[i].startsWith(wantSlug) ? kPrefixTier : 0;
        scored.push_back({prefixTier + overlap * 2 + numMatch, i, slugs[i]});
    }
    std::stable_sort(scored.begin(), scored.end(),
                     [](const Scored &a, const Scored &b) {
                         if (a.score != b.score) return a.score > b.score;
                         return a.order < b.order;   // document order
                     });

    QStringList out;
    for (const Scored &s : scored) {
        if (out.size() >= kMaxSectionCandidates) break;
        out << s.slug;
    }
    return out;
}

namespace {

// Serialised contribution of one line to the JSON lines[] array: UTF-8 text
// + 2 quotes + 1 comma (the same soft accounting capJsonArrayToBytes uses,
// computed incrementally — see ANTS-2021 § 2.5).
int lineCost(const QByteArray &utf8) { return utf8.size() + 3; }

// ANTS-3379 — strip C/C++ comments from a line before the call_sequence
// scan so comment prose ("… acquired (the lock) …") doesn't register as a
// call. Tracks `/* … */` block state across lines via `inBlock`. Heuristic:
// NOT string-literal aware (a `//` inside a string is treated as a comment
// start) — harmless for callee extraction, where a string's tail almost
// never holds a real call and a spurious one would be a false positive
// anyway. Matches the file_outline / call_sequence Karpathy-§2 posture.
QString stripCommentsForScan(const QString &line, bool &inBlock) {
    QString out;
    out.reserve(line.size());
    int i = 0;
    const int n = line.size();
    while (i < n) {
        if (inBlock) {
            const int close = line.indexOf(QStringLiteral("*/"), i);
            if (close < 0) return out;           // rest of line is comment
            i = close + 2;
            inBlock = false;
            continue;
        }
        if (i + 1 < n && line.at(i) == QLatin1Char('/') &&
            line.at(i + 1) == QLatin1Char('/')) {
            break;                               // line comment → drop tail
        }
        if (i + 1 < n && line.at(i) == QLatin1Char('/') &&
            line.at(i + 1) == QLatin1Char('*')) {
            inBlock = true;
            i += 2;
            continue;
        }
        out.append(line.at(i));
        ++i;
    }
    return out;
}

// A symbol's 1-based inclusive [start, end] line range, from resolveSymbol.
struct SymRange {
    bool found      = false;
    int  start      = 0;
    int  end        = 0;
    int  matchCount = 0;
};

// ANTS-6502 — the brace scans take their lines from `next(QString &)`, which
// yields line `startLine`, then each line after it, and returns false at the
// end. A list and a file feed the same scan; the file holds one line at a time.

// ANTS-6783 — shell has no // or /* */ comments (`"$d"/*.repo` is a glob). A
// `#` at the start of a word comments out the rest of the line; '…' holds no
// escapes; "…" may span lines; a backslash outside '…' escapes the next
// character. A heredoc body (`<<EOF`, `<<-'EOF'`) is skipped to the line that
// holds only its delimiter.
template <class NextLine>
int shellBraceEndLine(NextLine &next, int startLine, int *maxDepth, int *openLine) {
    static const QRegularExpression heredoc(
        QStringLiteral(R"(^<<-?\s*(['"]?)([A-Za-z_][A-Za-z0-9_]*)\1)"));
    int depth = 0, deepest = 0;
    bool seenOpen = false, inSingle = false, inDouble = false;
    QString heredocEnd;  // the delimiter line that ends the heredoc being skipped
    QString line;
    for (int lineNo = qMax(1, startLine); next(line); ++lineNo) {
        if (!heredocEnd.isEmpty()) {
            if (line.trimmed() == heredocEnd) heredocEnd.clear();
            continue;
        }
        QString opened;
        for (int i = 0; i < line.size(); ++i) {
            const QChar c = line.at(i);
            if (inSingle) {
                if (c == QLatin1Char('\'')) inSingle = false;
                continue;
            }
            if (c == QLatin1Char('\\')) { ++i; continue; }
            if (inDouble) {
                if (c == QLatin1Char('"')) inDouble = false;
                continue;
            }
            if (c == QLatin1Char('#') && (i == 0 || line.at(i - 1).isSpace() ||
                                          line.at(i - 1) == QLatin1Char(';')))
                break;
            if (c == QLatin1Char('<') && !line.mid(i).startsWith(QLatin1String("<<<"))) {
                const QRegularExpressionMatch m = heredoc.match(line.mid(i));
                if (m.hasMatch()) {
                    if (opened.isEmpty()) opened = m.captured(2);
                    i += int(m.capturedLength()) - 1;
                    continue;
                }
            }
            if (c == QLatin1Char('\'')) inSingle = true;
            else if (c == QLatin1Char('"')) inDouble = true;
            else if (c == QLatin1Char('{')) {
                deepest = qMax(deepest, ++depth);
                if (!seenOpen && openLine) *openLine = lineNo;
                seenOpen = true;
            } else if (c == QLatin1Char('}') && --depth <= 0 && seenOpen) {
                if (maxDepth) *maxDepth = deepest;
                return lineNo;
            }
        }
        heredocEnd = opened;
        if (lineNo - startLine > 200000) break;  // defensive bound
    }
    return 0;
}

// ANTS-2222 / ANTS-2224 — the C-family scan behind braceBalancedEndLine:
// from a symbol's declaration line to its matching closing brace. Returns the
// 1-based closing-brace line, or 0 if no balanced close is found (the caller
// keeps the outline-derived fallback). Serves both aggregate bodies
// (struct/class/union) and function bodies. Skips braces inside // and /* */
// comments and "…"/'…' literals (heuristic, the same altitude as
// file_outline).
template <class NextLine>
int cFamilyBraceEndLine(NextLine &next, int startLine, int *maxDepth, int *openLine) {
    int depth = 0, deepest = 0;
    bool seenOpen = false, inBlockComment = false;
    // ANTS-5612 — braces in a parameter list are not the body. Until the body
    // opens, a `{` inside parentheses directly after `(`, `,`, `=` or `:` is a
    // destructured or braced default (`{ days = 28 } = {}`): it is skipped
    // with its match. After anything else (`=> {`) it opens the body.
    int parenDepth = 0, skipDepth = 0;
    QChar prev;  // last code character outside comments and whitespace
    QString line;
    QString rawClose;  // the closer of a raw string still open
    for (int lineNo = qMax(1, startLine); next(line); ++lineNo) {
        bool inString = false, inChar = false;
        int first = 0;
        if (!rawClose.isEmpty()) {
            const int end = line.indexOf(rawClose);
            first = end < 0 ? line.size() : end + rawClose.size();
            if (end >= 0) rawClose.clear();
        }
        for (int i = first; i < line.size(); ++i) {
            const QChar c = line.at(i);
            const QChar n = (i + 1 < line.size()) ? line.at(i + 1) : QChar();
            if (inBlockComment) {
                if (c == QLatin1Char('*') && n == QLatin1Char('/')) { inBlockComment = false; ++i; }
                continue;
            }
            if (inString) {
                if (c == QLatin1Char('\\')) ++i;
                else if (c == QLatin1Char('"')) inString = false;
                continue;
            }
            if (inChar) {
                if (c == QLatin1Char('\\')) ++i;
                else if (c == QLatin1Char('\'')) inChar = false;
                continue;
            }
            if (c == QLatin1Char('/') && n == QLatin1Char('/')) break;  // line comment
            if (c == QLatin1Char('/') && n == QLatin1Char('*')) { inBlockComment = true; ++i; continue; }
            if (c == QLatin1Char('"')) {
                prev = c;
                QString close;
                qsizetype open = 0;
                if (!RawString::opensAt(line, i, &close, &open)) {
                    inString = true;
                    continue;
                }
                const int end = line.indexOf(close, open + 1);
                if (end < 0) { rawClose = close; break; }  // runs on
                i = end + close.size() - 1;
                continue;
            }
            if (c == QLatin1Char('\'')) { inChar = CharLiteral::opensAt(line, i); prev = c; continue; }
            if (c.isSpace()) continue;
            const QChar before = prev;
            prev = c;
            if (skipDepth > 0) {
                if (c == QLatin1Char('{')) ++skipDepth;
                else if (c == QLatin1Char('}')) --skipDepth;
                continue;
            }
            if (!seenOpen) {
                if (c == QLatin1Char('(')) { ++parenDepth; continue; }
                if (c == QLatin1Char(')')) { parenDepth = qMax(0, parenDepth - 1); continue; }
                if (c == QLatin1Char('{') && parenDepth > 0 &&
                    (before == QLatin1Char('(') || before == QLatin1Char(',') ||
                     before == QLatin1Char('=') || before == QLatin1Char(':'))) {
                    skipDepth = 1;
                    continue;
                }
            }
            if (c == QLatin1Char('{')) {
                deepest = qMax(deepest, ++depth);
                if (!seenOpen && openLine) *openLine = lineNo;
                seenOpen = true;
            } else if (c == QLatin1Char('}')) {
                if (--depth <= 0 && seenOpen) {
                    if (maxDepth) *maxDepth = deepest;
                    return lineNo;
                }
            }
        }
        if (lineNo - startLine > 200000) break;  // defensive bound
    }
    return 0;
}

template <class NextLine>
int scanBraces(NextLine &next, int startLine, int *maxDepth, int *openLine,
               BraceLexis lexis) {
    return lexis == BraceLexis::Shell
        ? shellBraceEndLine(next, startLine, maxDepth, openLine)
        : cFamilyBraceEndLine(next, startLine, maxDepth, openLine);
}

// ANTS-6502 — what the file-reading scans hold of one line, and how much of
// the file a brace scan reads before it gives up.
constexpr qint64 kScanLineBytes  = qint64(1) * 1024 * 1024;
constexpr qint64 kBraceScanBytes = qint64(64) * 1024 * 1024;

}  // namespace

int braceBalancedEndLine(const QStringList &lines, int startLine, int *maxDepth,
                         int *openLine, BraceLexis lexis) {
    int i = qMax(1, startLine) - 1;
    auto fromList = [&](QString &out) {
        if (i >= lines.size()) return false;
        out = lines.at(i++);
        return true;
    };
    return scanBraces(fromList, startLine, maxDepth, openLine, lexis);
}

namespace {

// braceBalancedEndLine over the file at `absPath`.
// ANTS-6502 — read from the file one line at a time. A line over
// kScanLineBytes, or a body over kBraceScanBytes, ends the scan with -1:
// the end is unknown, and the body is far longer than read_region returns.
int braceEndLineInFile(const QString &absPath, int startLine, BraceLexis lexis) {
    QFile f(absPath);
    if (!f.open(QIODevice::ReadOnly)) return 0;
    QByteArray scratch;
    for (int skip = 1; skip < startLine && !f.atEnd(); ++skip)
        BoundedReadLine::readKeep(f, 1, scratch);
    qint64 budget = kBraceScanBytes;
    bool gaveUp = false;
    auto fromFile = [&](QString &out) {
        if (f.atEnd()) return false;
        qint64 full = 0;
        const QByteArray raw = BoundedReadLine::readKeep(f, kScanLineBytes, scratch, &full);
        budget -= full;
        if (full > raw.size() || budget < 0) { gaveUp = true; return false; }
        out = QString::fromUtf8(raw);
        return true;
    };
    const int end = scanBraces(fromFile, startLine, nullptr, nullptr, lexis);
    return (end == 0 && gaveUp) ? -1 : end;
}

// ANTS-7443 — the endfunction()/endmacro() line closing a CMake body that
// starts on `startLine`, or 0 when none follows (or a line is past the cap).
int endCommandLineInFile(const QString &absPath, int startLine) {
    QFile f(absPath);
    if (!f.open(QIODevice::ReadOnly)) return 0;
    QByteArray scratch;
    for (int n = 1; !f.atEnd(); ++n) {
        qint64 full = 0;
        const QByteArray raw = BoundedReadLine::readKeep(f, kScanLineBytes, scratch, &full);
        if (n > startLine && full == raw.size()
            && FileOutline::isEndCommand(QString::fromUtf8(raw)))
            return n;
    }
    return 0;
}

// Resolve a symbol name to a SymRange via the flat file_outline (no nesting
// level exists). end is the line before the next outline entry, or INT_MAX
// (to EOF) when the match is last. A brace-language aggregate or function
// instead ends at its brace-matched close (ANTS-2222, ANTS-2224).
SymRange resolveSymbol(const QString &absPath, const QString &name) {
    SymRange r;
    // Ask for the cap so resolution sees every symbol compute will return.
    const QJsonObject outline =
        FileOutline::compute(absPath, FileOutline::Mode::Auto,
                             /*includeDocComment=*/false,
                             FileOutline::kMaxSymbolsCap);
    const QJsonArray syms = outline.value(QStringLiteral("symbols")).toArray();
    int firstIdx = -1;
    int defIdx   = -1;  // ANTS-3349 — first match that is a definition
    // One matching pass over the flat outline. Prefer a definition over a
    // forward declaration: a declaration signature ends with ';'
    // (`void Foo();`); a definition's does not (`void Foo() {` /
    // `void Foo()`). Mirrors find_definition's kind.
    auto runPass = [&](auto namePred) {
        firstIdx = -1; defIdx = -1; r.matchCount = 0;
        for (int i = 0; i < syms.size(); ++i) {
            const QJsonObject so = syms.at(i).toObject();
            if (!namePred(so.value(QStringLiteral("name")).toString())) continue;
            if (firstIdx < 0) firstIdx = i;
            ++r.matchCount;
            if (defIdx < 0) {
                const QString s =
                    so.value(QStringLiteral("signature")).toString().trimmed();
                if (!s.endsWith(QLatin1Char(';'))) defIdx = i;
            }
        }
    };
    runPass([&](const QString &n) { return n == name; });

    // ANTS-3399 / ANTS-3404 — qualified-suffix fallback. When no symbol
    // matches the bare name exactly, resolve a qualified outline entry the
    // caller couldn't guess: a C++ member (`createStaticBody` →
    // `PhysicsWorld::createStaticBody`) or a Python method (`next` →
    // `PlayQueue.next`). Only an UNAMBIGUOUS hit is accepted (exactly one
    // symbol ends with `::name` / `.name`); ties fall through to
    // not-found so the caller re-queries with the qualified name rather
    // than reading a wrong slice. Skipped when the caller already passed a
    // qualified name (contains `::` or `.`).
    if (firstIdx < 0 && !name.contains(QLatin1String("::"))
                     && !name.contains(QLatin1Char('.'))) {
        const QString cppSuffix = QStringLiteral("::") + name;
        const QString pySuffix  = QLatin1Char('.') + name;
        runPass([&](const QString &n) {
            return n.endsWith(cppSuffix) || n.endsWith(pySuffix);
        });
        if (r.matchCount != 1) firstIdx = -1;   // ambiguous/none → not found
    }

    // ANTS-3513 — qualified-name fallback, the complement of the ANTS-3399
    // pass above. When the caller PASTES a qualified name
    // (`AntsHelper::driftCheck`, `claudestate::display`) — the instinct from
    // find_definition / grep output — but the flat outline indexes only the
    // bare identifier (a namespace free function, an inline member), the exact
    // pass and the bare-suffix pass both miss (the latter is skipped because
    // the name already contains `::`/`.`). Retry against the last
    // `::`/`.`-separated component: match the bare tail exactly OR a
    // differently-qualified outline entry ending in it. Only an UNAMBIGUOUS
    // hit is accepted; ties fall through to not-found so the caller
    // disambiguates rather than reading a wrong slice.
    if (firstIdx < 0 && (name.contains(QLatin1String("::")) ||
                         name.contains(QLatin1Char('.')))) {
        const int cppSep = name.lastIndexOf(QLatin1String("::"));
        const QString tail = (cppSep >= 0)
            ? name.mid(cppSep + 2)
            : name.mid(name.lastIndexOf(QLatin1Char('.')) + 1);
        if (!tail.isEmpty()) {
            const QString cppSuffix = QStringLiteral("::") + tail;
            const QString pySuffix  = QLatin1Char('.') + tail;
            runPass([&](const QString &n) {
                return n == tail || n.endsWith(cppSuffix) || n.endsWith(pySuffix);
            });
            if (r.matchCount != 1) firstIdx = -1;   // ambiguous/none → not found
        }
    }

    if (firstIdx < 0) return r;  // not found
    r.found = true;
    const int chosenIdx = (defIdx >= 0) ? defIdx : firstIdx;
    const QJsonObject symObj = syms.at(chosenIdx).toObject();
    r.start = symObj.value(QStringLiteral("line")).toInt();
    // The next symbol by LINE, not list order: a typedef-struct is listed when
    // it closes but carries its start line, so it can follow symbols below it.
    int nextLine = INT_MAX;
    for (const QJsonValue v : syms) {
        const int l = v.toObject().value(QStringLiteral("line")).toInt();
        if (l > r.start && l < nextLine) nextLine = l;
    }
    const int outlineEnd = nextLine == INT_MAX ? INT_MAX : nextLine - 1;  // INT_MAX: to EOF
    // ANTS-2222 — aggregate symbols (struct/class/union) get their FULL body.
    // The flat outline's "next entry" for a struct is its first member, so the
    // outline-derived end stops at the first field. Brace-match to the closing
    // brace instead. file_outline tags struct and class alike as kind "class"
    // (a namespace has carried its own kind since ANTS-4101); the signature
    // keyword still separates struct from class, and a namespace is excluded
    // either way — its body can span the whole file, not a quotable unit.
    const QString kind = symObj.value(QStringLiteral("kind")).toString();
    const QString sig  = symObj.value(QStringLiteral("signature")).toString().trimmed();
    // The rule: brace languages end a body by brace matching; the others end
    // it at the outline's next symbol (ANTS-4735: brace matching a Python
    // body stopped at the first `}` of a dict literal and reported
    // truncated:false).
    const QString language = outline.value(QStringLiteral("language")).toString();
    const FileOutline::BodyEnd bodyEnd = FileOutline::bodyEndFor(language);
    const BraceLexis lexis = language == QLatin1String("sh") ? BraceLexis::Shell
                                                             : BraceLexis::CFamily;
    const bool braceDelimited = bodyEnd == FileOutline::BodyEnd::Brace;
    const bool isAggregate = braceDelimited && kind == QLatin1String("class") &&
        (sig.startsWith(QLatin1String("struct")) ||
         sig.startsWith(QLatin1String("class"))  ||
         sig.startsWith(QLatin1String("union")));
    if (isAggregate) {
        // The flat outline's "next entry" for a struct is its first member, so
        // the outline-derived end stops there. Brace-match to the real close.
        // An end the scan gave up on (-1) lies past what the byte cap returns.
        const int braceEnd = braceEndLineInFile(absPath, r.start, lexis);
        r.end = (braceEnd >= r.start) ? braceEnd : braceEnd < 0 ? INT_MAX : outlineEnd;
    } else if (braceDelimited && kind == QLatin1String("func")) {
        // ANTS-2224 — belt-and-braces cap on function bodies. When file_outline
        // misses the next symbol (e.g. an extern "C" fn — the ANTS-2159 gap),
        // outlineEnd extends past the real closing brace and swallows the
        // following definition (DOOM repro: a fn closing at 2387 returned
        // end 2470). Cap at the balanced closing '}'. std::min only ever
        // TIGHTENS: a normal body's brace-end equals outlineEnd; a body-less
        // declaration brace-matches past the next symbol so min keeps
        // outlineEnd; the last symbol's INT_MAX (to-EOF) collapses to the close.
        const int braceEnd = braceEndLineInFile(absPath, r.start, lexis);
        r.end = (braceEnd >= r.start) ? std::min(braceEnd, outlineEnd) : outlineEnd;
    } else if (bodyEnd == FileOutline::BodyEnd::EndCommand) {
        const int close = endCommandLineInFile(absPath, r.start);
        r.end = close > 0 ? std::min(close, outlineEnd) : outlineEnd;
    } else {
        r.end = outlineEnd;
    }
    if (r.end < r.start) r.end = r.start;
    return r;
}

// ANTS-2221 — GitHub-style heading slug: lowercase, every run of
// non-alphanumeric characters collapses to a single '-', and leading/
// trailing '-' are trimmed. Idempotent (the slug of a slug is itself), so a
// caller may pass either the heading text ("4.2 Emission model") or its slug
// ("4-2-emission-model") and both resolve to the same key.
//
// ANTS-3740 — hoisted to MarkdownScan::headingSlug. The cold-eyes brief
// publishes section slugs a reviewer then passes back HERE, so the transform
// has to be one function, not two that agree today.
using MarkdownScan::headingSlug;

// ANTS-2221 — resolve a markdown heading slug to its section-body range: the
// ATX-heading line through the line BEFORE the next heading of the same or a
// higher level (≤ '#' count), or to EOF when none follows. Tracks ``` / ~~~
// fenced code so a '#' inside a code block is never read as a heading. The
// tiers are numbered in the body. The markdown analogue of resolveSymbol for
// code.
struct SecRange {
    bool        found = false;
    int         start = 0;   // 1-based heading line
    int         end   = 0;   // 1-based last line (the file's last line at EOF)
    QString     slug;        // the RESOLVED heading slug (may differ from the query)
    bool        ambiguous = false;  // ANTS-2234 — >1 prefix candidate
    QStringList candidates;         // the qualifying slugs when ambiguous
    QStringList candidateLines;     // and the line of each
};

// ANTS-7463 (F456) — the uniqueness rule every fallback tier shares: one
// candidate resolves into *idx; several make *r ambiguous, naming each, and
// return true so the caller returns *r; none leaves both alone.
static bool takeUnique(const QVector<int> &cands, const QVector<MarkdownScan::Heading> &heads,
                int *idx, SecRange *r) {
    if (cands.size() == 1) {
        *idx = cands.front();
        return false;
    }
    if (cands.size() > 1) {
        r->ambiguous = true;
        for (int i : cands) {
            r->candidates << heads[i].slug;
            r->candidateLines << QString::number(heads[i].line);
        }
        return true;
    }
    return false;
}

// ANTS-4770 — the names in bold that open a list item or a paragraph
// (`- **INV-1**`), which is how a test contract numbers its rules. A bold
// phrase inside a paragraph is not a name. Fed every line in order, as
// HeadingScanner is.
class BoldNameScanner {
public:
    void feed(const QString &line) {
        ++m_lineNo;
        const bool wasFenced = std::exchange(m_fenced, m_fence.feed(line));
        if (m_fenced && wasFenced) {
            m_lastText = m_lineNo;
            return;
        }
        if (!m_fenced && line.trimmed().isEmpty()) {
            m_blockStart = true;
            m_titleOpen = false;
            return;
        }
        static const QRegularExpression rx(QStringLiteral(
            R"(^( *)((?:[-*+]|\d+[.)]) +)?(\*\*(?=[^\s*]))?)"));
        const QRegularExpressionMatch m = rx.match(line);
        const bool heading = !m_fenced && MarkdownScan::atxHeading(line).level > 0;
        const bool item = !m_fenced && m.capturedStart(2) >= 0;
        // A line that starts a block of its own, rather than going on with the
        // paragraph above it.
        const bool starts = std::exchange(m_blockStart, heading) || m_fenced || wasFenced
                            || heading || item;
        const bool named = starts && !m_fenced && m.capturedStart(3) >= 0;
        const qsizetype indent = m.capturedLength(1);
        // A list item ends at its sibling or at a block outside it; a
        // paragraph's text runs to the next name.
        erase_if(m_open, [&](const Open &o) {
            const bool ends = heading || (indent <= o.indent && (o.item ? starts : named));
            if (ends) m_out[o.index].endLine = m_lastText;
            return ends;
        });
        m_lastText = m_lineNo;
        if (named) {
            m_open.push_back({m_out.size(), indent, item});
            m_out.push_back({m_lineNo, 0, QString(), QString(), 0, 0});
            m_titleOpen = true;
            readTitle(line.mid(m.capturedLength()));
        } else if (starts) {
            m_titleOpen = false;
        } else if (m_titleOpen) {
            readTitle(line);
        }
    }

    QVector<MarkdownScan::Heading> finish() {
        for (const Open &o : m_open) m_out[o.index].endLine = m_lastText;
        return m_out;
    }

private:
    struct Open {
        qsizetype index;
        qsizetype indent;
        bool item;
    };

    // Takes a line of the newest name, up to its closing `**`. A name never
    // closed keeps an empty slug, which matches nothing.
    void readTitle(const QString &line) {
        MarkdownScan::Heading &name = m_out.last();
        const qsizetype end = line.indexOf(QLatin1String("**"));
        name.text += (name.text.isEmpty() ? QString() : QStringLiteral(" "))
                     + line.left(end).trimmed();
        if (end < 0) return;
        name.slug = headingSlug(name.text);
        m_titleOpen = false;
    }

    MarkdownScan::FenceTracker m_fence;
    QVector<MarkdownScan::Heading> m_out;
    QVector<Open> m_open;     // names whose text is still running
    int m_lineNo = 0;
    int m_lastText = 0;       // the last line that was not blank
    bool m_fenced = false;    // the last line was inside a fence
    bool m_blockStart = true; // the next line starts a block
    bool m_titleOpen = false; // the newest name's `**` is not closed yet
};

// The bolded name `wantSlug` means, an exact one first. False when none does;
// true with *r ambiguous when several do.
bool resolveBoldName(const QVector<MarkdownScan::Heading> &names, const QString &wantSlug,
                     SecRange *r) {
    if (wantSlug.isEmpty()) return false;
    for (const bool exact : {true, false}) {
        QVector<int> cands;
        for (int i = 0; i < names.size(); ++i)
            if (exact ? names[i].slug == wantSlug
                      : names[i].slug.startsWith(wantSlug + QLatin1Char('-')))
                cands.push_back(i);
        int idx = -1;
        if (takeUnique(cands, names, &idx, r)) return true;
        if (idx < 0) continue;
        r->found = true;
        r->start = names[idx].line;
        r->end = names[idx].endLine;
        r->slug = names[idx].slug;
        return true;
    }
    return false;
}

SecRange resolveSection(const QString &absPath, const QString &wantSlug) {
    SecRange r;
    QFile f(absPath);
    if (!f.open(QIODevice::ReadOnly)) return r;

    // Every (fence-aware) ATX heading with its body span — ANTS-3740 hoisted
    // this collection to MarkdownScan::headings so the cold-eyes brief's
    // section index and this resolver cannot disagree about what a heading is
    // or what slug names it. Fence handling is MarkdownScan::fenceMask
    // (ANTS-3674): a hand-rolled `startsWith("```")` + `left(3)` got two
    // CommonMark rules wrong and both bit — a 4-backtick INLINE SPAN that
    // demonstrates a fence (```` ```cpp ````) read as an opener, so every
    // heading after it went invisible and section mode refused
    // `section_not_found` on any document that teaches fenced code.
    //
    // ANTS-6502 — streamed: the scanner holds the headings, never the
    // document, and sees at most kScanLineBytes of any one line.
    MarkdownScan::HeadingScanner scan;
    BoldNameScanner nameScan;
    QByteArray scratch;
    while (!f.atEnd()) {
        QByteArray raw = BoundedReadLine::readKeep(f, kScanLineBytes, scratch);
        if (raw.endsWith('\n')) raw.chop(1);
        const QString line = QString::fromUtf8(raw);
        scan.feed(line);
        nameScan.feed(line);
    }
    const QVector<MarkdownScan::Heading> heads = scan.finish();

    // Tier 1 — exact slug; first match wins. Every later tier resolves only
    // when exactly one heading qualifies: ≥2 is refused rather than guessed.
    int idx = -1;
    for (int i = 0; i < heads.size(); ++i)
        if (heads[i].slug == wantSlug) { idx = i; break; }
    // Tier 2 (ANTS-6802) — a bare section number (`4`, `4.2`) means the heading whose
    // leading number equals it, so `4.1` and `4.2` do not make `4` ambiguous.
    static const QRegularExpression kBareNumber(QStringLiteral("^\\d+(?:-\\d+)*$"));
    if (idx < 0 && kBareNumber.match(wantSlug).hasMatch()) {
        const QString pfx = wantSlug + QLatin1Char('-');
        QVector<int> cands;
        for (int i = 0; i < heads.size(); ++i) {
            const QString &s = heads[i].slug;
            if (s.startsWith(pfx) && !s.at(pfx.size()).isDigit()) cands.push_back(i);
        }
        if (takeUnique(cands, heads, &idx, &r)) return r;
    }
    // Tier 3 (ANTS-2234) — a dash-bounded prefix (`<wantSlug>-…`): a short
    // title whose heading carries a trailing parenthetical.
    if (idx < 0 && !wantSlug.isEmpty()) {
        const QString pfx = wantSlug + QLatin1Char('-');
        QVector<int> cands;
        for (int i = 0; i < heads.size(); ++i)
            if (heads[i].slug.startsWith(pfx)) cands.push_back(i);
        if (takeUnique(cands, heads, &idx, &r)) return r;
    }
    // Tier 4 (ANTS-5345) — tiers 1 and 3 again with each heading's leading
    // section number (`4-8-`, `7-`) stripped, under the same uniqueness rule.
    if (idx < 0 && !wantSlug.isEmpty()) {
        static const QRegularExpression kNumber(QStringLiteral("^\\d+(?:-\\d+)*-"));
        const QString pfx = wantSlug + QLatin1Char('-');
        for (const bool exact : {true, false}) {
            QVector<int> cands;
            for (int i = 0; i < heads.size(); ++i) {
                const QString bare = QString(heads[i].slug).remove(kNumber);
                if (bare.size() < heads[i].slug.size()
                    && (exact ? bare == wantSlug : bare.startsWith(pfx)))
                    cands.push_back(i);
            }
            if (takeUnique(cands, heads, &idx, &r)) return r;
            if (idx >= 0) break;
        }
    }
    if (idx < 0 && resolveBoldName(nameScan.finish(), wantSlug, &r)) return r;
    if (idx < 0) {
        // ANTS-4350 — not found, but not a dead end: the headings are already
        // parsed at this point and the old code discarded them.
        QStringList headSlugs;
        headSlugs.reserve(heads.size());
        for (const auto &h : heads) headSlugs << h.slug;
        r.candidates = rankSectionCandidates(wantSlug, headSlugs);
        return r;
    }

    r.found = true;
    r.start = heads[idx].line;
    r.slug  = heads[idx].slug;  // the resolved heading's slug
    // End = line before the next heading at the same-or-higher level, else the
    // last input line — which IS EOF here (the whole file was just read), so
    // this is the INT_MAX sentinel's clamped value, computed rather than
    // deferred to the caller's clamp.
    r.end = heads[idx].endLine;
    return r;
}

// ANTS-6642 — whether a line sits in a private-key block, which spans lines
// SecretRedact::scrub sees one at a time. Fed every line from the top of the
// file, so a region that starts inside a block knows it. A line holding a
// marker counts as inside, as read_log's tracker does, and its last marker
// decides the state after it (ANTS-7146); outside a block, a line with no
// BEGIN opens none. A marker in an inline code span is prose and counts as
// neither (ANTS-7138).
class KeyBlockTracker {
public:
    bool inside(const QByteArray &raw) {
        if (!raw.contains("PRIVATE KEY")) return m_inBlock;
        const QString line = QString::fromUtf8(raw);
        using SecretRedact::lastUnquotedMarker;
        const qsizetype b = lastUnquotedMarker(SecretRedact::keyBeginMarker(), line);
        if (!m_inBlock && b < 0) return false;
        const qsizetype e = lastUnquotedMarker(SecretRedact::keyEndMarker(), line);
        if (b >= 0 || e >= 0) m_inBlock = b > e;
        return true;
    }

private:
    bool m_inBlock = false;
};


// ANTS-7017 — bytes read past max_bytes + 1 with redaction on, so scrub()
// sees a secret that starts before the clip whole and the clip never leaves
// its unmatched head. Every shape scrub() knows needs under 100 bytes past
// where its secret starts, but two, which a cut line blanks to its end
// instead: a URL password, whose closing '@' can lie past this
// (blankOpenUrlPassword), and a jwt whose first two segments are longer than
// this (blankOpenJwt).
constexpr qint64 kRedactLookAhead = 4096;

// ANTS-7125 — on a cut line, text that ends inside scrub()'s url_credentials
// shape, `scheme://user:password` with no '@' yet, has the password blanked
// to the end. Returns the number blanked (0 or 1).
int blankOpenUrlPassword(QString &text) {
    if (!text.contains(QStringLiteral("://"))) return 0;
    static const QRegularExpression kOpen(QStringLiteral(
        "\\b[A-Za-z][A-Za-z0-9+.\\-]*://[^\\s/:@]*:([^\\s/@]+)$"));
    const QRegularExpressionMatch m = kOpen.match(text);
    if (!m.hasMatch()) return 0;
    text.replace(m.capturedStart(1), m.capturedLength(1),
                 QStringLiteral("[REDACTED:url_credentials]"));
    return 1;
}

// ANTS-7135 — on a cut line, text that ends inside scrub()'s jwt shape, a
// header with its payload or signature unfinished, is blanked from the
// header on. Returns the number blanked (0 or 1). (*SKIP) as in scrub()'s
// jwt rule: a failed header moves the scan past its whole run.
int blankOpenJwt(QString &text) {
    if (!text.contains(QStringLiteral("eyJ"))) return 0;
    static const QRegularExpression kOpen(QStringLiteral(
        "\\beyJ[A-Za-z0-9_\\-]{10,}+(*SKIP)(?:\\.(?:eyJ[A-Za-z0-9_\\-]*(?:\\.[A-Za-z0-9_\\-]*)?)?)?$"));
    const QRegularExpressionMatch m = kOpen.match(text);
    if (!m.hasMatch()) return 0;
    text.replace(m.capturedStart(), m.capturedLength(), QStringLiteral("[REDACTED:jwt]"));
    return 1;
}

// ANTS-2157 — integration brief: the ordered call-expressions inside the
// returned region (the pipeline's STAGES, with line anchors = insertion
// points) + the accessors a new stage typically needs (m_ members +
// get/is/has getters referenced). Answers "to add a step here, what are
// the existing steps in order and the helpers they use?" in one call.
// A heuristic line scan (same Karpathy-§2 bet as file_outline); reuses
// the region this call already sliced. The first kept line in symbol
// mode is the signature — its own call is not a stage.
void addCallSequence(QJsonObject &env, const QJsonArray &lines, int startLine,
                     bool firstLineIsSignature) {
    static const QRegularExpression callRx(
        QStringLiteral(R"((?:^|[^\w.>])([A-Za-z_]\w*)\s*\()"));
    static const QRegularExpression memRx(QStringLiteral(R"(\bm_[A-Za-z_]\w*)"));
    static const QRegularExpression getRx(
        QStringLiteral(R"(\b((?:get|is|has)[A-Za-z_]\w*)\s*\()"));
    static const QSet<QString> kw = {
        QStringLiteral("if"), QStringLiteral("for"), QStringLiteral("while"),
        QStringLiteral("switch"), QStringLiteral("return"), QStringLiteral("sizeof"),
        QStringLiteral("catch"), QStringLiteral("do"), QStringLiteral("else"),
        QStringLiteral("new"), QStringLiteral("delete"), QStringLiteral("throw"),
        QStringLiteral("and"), QStringLiteral("or"), QStringLiteral("not"),
        QStringLiteral("co_await"), QStringLiteral("co_return"),
    };
    constexpr int kMaxSeq = 300;
    QJsonArray seq;
    QSet<QString> accessors;
    // ANTS-3379 — carry `/* … */` state across the region so a block
    // comment opened on one line masks callees on the next.
    bool inBlockComment = false;
    for (int i = 0; i < lines.size(); ++i) {
        // Scan the comment-stripped text: comment prose must not
        // register as a call or an accessor. Stripped every line
        // (even the signature / seq-full ones) to keep inBlockComment
        // correct across the region.
        const QString ln = stripCommentsForScan(
            lines.at(i).toString(), inBlockComment);
        const int lineNum = startLine + i;
        const bool isSignatureLine = (firstLineIsSignature && i == 0);
        if (!isSignatureLine && seq.size() < kMaxSeq) {
            auto it = callRx.globalMatch(ln);
            while (it.hasNext() && seq.size() < kMaxSeq) {
                const QString callee = it.next().captured(1);
                if (kw.contains(callee)) continue;
                // ANTS-3379 — a leading-uppercase callee is
                // overwhelmingly a type construction / functional cast
                // / macro (Engine(...), QString(...), Q_ASSERT(...)),
                // not a pipeline stage. Suppress it — free functions
                // and methods in this codebase are lowerCamelCase, so
                // this is a high-precision heuristic (lowercase type
                // ctors like vec3(...) remain lexically ambiguous and
                // are left in; see spec residual note).
                if (callee.at(0).isUpper()) continue;
                QJsonObject c;
                c[QStringLiteral("line")]   = lineNum;
                c[QStringLiteral("callee")] = callee;
                seq.append(c);
            }
        }
        for (auto mit = memRx.globalMatch(ln); mit.hasNext(); )
            accessors.insert(mit.next().captured(0));
        for (auto git = getRx.globalMatch(ln); git.hasNext(); )
            accessors.insert(git.next().captured(1));
    }
    QStringList accList(accessors.begin(), accessors.end());
    std::sort(accList.begin(), accList.end());
    env["call_sequence"] = seq;
    env["call_sequence_truncated"] = (seq.size() >= kMaxSeq);
    env["accessors"] = QJsonArray::fromStringList(accList);
}

}  // namespace

QJsonObject extract(const QString &absPath, const Options &opts) {
    QJsonObject env;

    // INV-3 — exactly one selector of {line range, symbol, section}.
    const bool hasSym = !opts.symbol.isEmpty();
    const bool hasSec = !opts.section.isEmpty();
    const int selectorCount =
        (opts.hasLine ? 1 : 0) + (hasSym ? 1 : 0) + (hasSec ? 1 : 0);
    if (selectorCount != 1) {
        env["ok"] = false;
        env["code"] = QStringLiteral("bad_args");
        env["error"] = QStringLiteral(
            "read_region: exactly one of {start_line (+ optional end_line), "
            "symbol, section} required");
        return env;
    }
    if (opts.hasLine && (opts.startLine < 1 || opts.endLine < opts.startLine)) {
        env["ok"] = false;
        env["code"] = QStringLiteral("bad_args");
        env["error"] = QStringLiteral(
            "read_region: start_line must be >= 1 and end_line >= start_line");
        return env;
    }
    if (opts.tailLines > 0 && !hasSec) {
        env["ok"] = false;
        env["code"] = QStringLiteral("bad_args");
        env["error"] = QStringLiteral("read_region: tail_lines applies to `section`");
        return env;
    }

    QFile f(absPath);
    if (!f.open(QIODevice::ReadOnly)) {
        env["ok"] = false;
        // ANTS-6772 — not_found only for a file that is not there.
        env["code"] = QFile::exists(absPath) ? QStringLiteral("read_failed")
                                             : QStringLiteral("not_found");
        env["error"] = QStringLiteral("read_region: cannot open %1").arg(absPath);
        return env;
    }

    int startLine = opts.startLine;
    int endLine   = opts.endLine;
    QString symbolEcho;
    QString sectionEcho, sectionSlugEcho;
    bool symAmbiguous = false;
    int  symMatchCount = 0;
    if (hasSec) {
        const QString wantSlug = headingSlug(opts.section);
        const SecRange sec = resolveSection(absPath, wantSlug);
        if (sec.ambiguous) {
            // ANTS-2234 — a short title that prefixes ≥2 headings is refused,
            // not guessed; the candidate slugs tell the agent which to pick.
            env["ok"] = false;
            env["code"] = QStringLiteral("section_ambiguous");
            env["error"] = QStringLiteral(
                "read_region: section: %1 matches %2 headings or bolded names "
                "(lines %3) — pass a fuller title or the slug, or read by line")
                    .arg(opts.section).arg(sec.candidates.size())
                    .arg(sec.candidateLines.join(QStringLiteral(", ")));
            env["candidates"] = QJsonArray::fromStringList(sec.candidates);
            return env;
        }
        if (!sec.found) {
            env["ok"] = false;
            env["code"] = QStringLiteral("section_not_found");
            env["error"] = QStringLiteral(
                "read_region: no markdown heading or bolded name matches section: %1")
                    .arg(opts.section);
            // ANTS-4350 — same field and shape the ambiguous branch emits, so
            // a caller handles both refusals with one code path.
            if (!sec.candidates.isEmpty())
                env["candidates"] = QJsonArray::fromStringList(sec.candidates);
            return env;
        }
        startLine       = sec.start;
        endLine         = sec.end;
        sectionEcho     = opts.section;
        sectionSlugEcho = sec.slug;  // resolved heading slug (may differ from input)
        // ANTS-5281 — the newest rows of an append-only log, with no line
        // arithmetic. qint64: tail_lines is caller input and may be huge.
        if (opts.tailLines > 0)
            startLine = static_cast<int>(
                qMax<qint64>(startLine, qint64(endLine) - opts.tailLines + 1));
    }
    if (hasSym) {
        const SymRange sr = resolveSymbol(absPath, opts.symbol);
        if (!sr.found) {
            env["ok"] = false;
            env["code"] = QStringLiteral("symbol_not_found");
            env["error"] =
                QStringLiteral("read_region: symbol not found: %1").arg(opts.symbol);
            return env;
        }
        startLine = sr.start;
        endLine = sr.end;
        symbolEcho = opts.symbol;
        symMatchCount = sr.matchCount;
        symAmbiguous = sr.matchCount > 1;
        // A symbol resolver that returned a start before line 1 is clamped
        // to 1 rather than reading garbage.
        if (startLine < 1) startLine = 1;
    }

    int maxBytes = opts.maxBytes > 0 ? opts.maxBytes : kDefaultBytesCap;
    bool capClamped = false;
    if (maxBytes > kMaxBytesCeiling) { maxBytes = kMaxBytesCeiling; capClamped = true; }

    // ANTS-4700 — per-line clip, clamped to the same range `max_match_bytes`
    // uses so one number means one thing across the two verbs. Off unless the
    // caller asks: read_region's job is to return the bytes that are there,
    // and a default clip would silently change what a re-read returns.
    int maxLineBytes = opts.maxLineBytes;
    bool lineCapClamped = false;
    if (maxLineBytes > 0) {
        if (maxLineBytes < kMinLineBytes) { maxLineBytes = kMinLineBytes; lineCapClamped = true; }
        if (maxLineBytes > kMaxLineBytes) { maxLineBytes = kMaxLineBytes; lineCapClamped = true; }
    }
    int linesClipped = 0;

    QJsonArray lines;
    qint64 keptBytes = 0;
    int lineNo = 0;
    int effectiveEnd = startLine - 1;  // none emitted yet
    bool truncated = false;

    // ANTS-6502 — every line read holds at most maxBytes + 1 of itself: enough
    // to see it is over the cap, which is all the loop below asks of it.
    // Redaction adds kRedactLookAhead, and scans what the cut drops for
    // key-block markers (ANTS-7017).
    QByteArray scratch;
    KeyBlockTracker keys;
    // ANTS-7017 — a cut line's key-block markers, from all of it, so
    // KeyBlockTracker sees a BEGIN past the cut.
    SecretRedact::KeyMarkerLine cutMarkers;
    bool cut = false;
    std::function<void(const QByteArray &)> onCut;
    if (opts.redactSecrets)
        onCut = [&](const QByteArray &piece) { cut = true; cutMarkers.feed(piece); };
    const qint64 keep = qint64(maxBytes) + 1 + (opts.redactSecrets ? kRedactLookAhead : 0);
    int redacted = 0;
    while (!f.atEnd()) {
        cut = false;
        cutMarkers.clear();
        QByteArray raw = BoundedReadLine::readKeep(f, keep, scratch, nullptr, onCut);
        if (raw.endsWith('\n')) raw.chop(1);
        // What the key tracker reads: a cut line's markers, from all of it.
        const QByteArray markerLine = cut ? cutMarkers.line().toLatin1() : raw;
        ++lineNo;
        if (lineNo < startLine) {
            if (opts.redactSecrets) keys.inside(markerLine);
            continue;
        }
        if (lineNo > endLine) break;

        // ANTS-7463 (F463) — from here `raw` is `text`'s bytes, for the cost,
        // and setText() is the one place that keeps the two in step.
        QString text = QString::fromUtf8(raw);
        const auto setText = [&](QString t) {
            text = std::move(t);
            raw = text.toUtf8();
        };
        // ANTS-6642 — redact before the clip, which could cut a secret short
        // of the shape scrub() matches, and before costing, as a label can be
        // longer than what it replaces.
        int lineRedacted = 0;
        if (opts.redactSecrets) {
            QString redactedText = text;
            if (keys.inside(markerLine)) {
                redactedText = QStringLiteral("[REDACTED:private_key]");
                lineRedacted = 1;
            } else {
                SecretRedact::Result r = SecretRedact::scrub(redactedText);
                redactedText = std::move(r.text);
                lineRedacted = r.redactedCount;
                if (cut) lineRedacted += blankOpenUrlPassword(redactedText) + blankOpenJwt(redactedText);
            }
            if (lineRedacted > 0) setText(std::move(redactedText));
        }

        // Clip BEFORE costing, so the clip makes room rather than competing
        // with the byte cap — the ordering the report asked for and the one
        // that changes the answer: on a region whose weight is a few long
        // lines, clipping is what lets the later rows be reached at all.
        if (maxLineBytes > 0) {
            const QString clipped = ReadRegion::clipToBytes(text, maxLineBytes);
            if (clipped.size() != text.size()) {
                ++linesClipped;
                setText(clipped);
            }
        }

        // ANTS-5103 — the first line is still always kept, so a call makes
        // progress, but it is CLIPPED to the cap: kept whole, a single-line
        // file of any size came back entire, against ANTS-2021 INV-9.
        if (lines.isEmpty() && raw.size() > maxBytes) {
            setText(ReadRegion::clipToBytes(text, maxBytes));
            ++linesClipped;
            truncated = true;
        }

        const int cost = lineCost(raw);
        // Incremental cap: keep ≥1 line, then stop before overflowing.
        if (!lines.isEmpty() && keptBytes + cost > maxBytes) {
            truncated = true;
            break;  // this line and all later ones are never read (INV-9)
        }
        lines.append(text);
        // ANTS-7124 — a line cut at read time lost its end, even when
        // redaction shrank what was kept under the cap.
        if (cut) truncated = true;
        keptBytes += cost;
        redacted += lineRedacted;
        effectiveEnd = lineNo;
    }

    const int returned = lines.size();
    env["ok"] = true;
    env["path"] = absPath;
    env["start_line"] = startLine;
    // When nothing was emitted (start past EOF, or an empty range), echo the
    // pre-start sentinel so the caller sees end_line < start_line.
    env["end_line"] = returned > 0 ? effectiveEnd : startLine - 1;
    env["lines"] = lines;
    env["returned"] = returned;
    env["truncated"] = truncated;
    if (capClamped) env["bytes_cap_clamped"] = true;
    if (redacted > 0) env["redacted"] = redacted;
    // ANTS-4700 — echo the effective cap and how many lines it actually cut.
    // Both ride the true arm: a caller who did not ask sees no new keys, and
    // one who did can tell "nothing was long enough to clip" from "the clip
    // was ignored", which are the same envelope without the counter.
    if (opts.maxLineBytes > 0) {
        env["max_line_bytes"] = maxLineBytes;
        env["lines_clipped"]  = linesClipped;
        if (lineCapClamped) env["line_cap_clamped"] = true;
    }
    if (hasSym) {
        env["symbol"] = symbolEcho;
        if (symAmbiguous) {
            env["symbol_ambiguous"] = true;
            env["symbol_match_count"] = symMatchCount;
        }
    }
    if (hasSec) {
        env["section"] = sectionEcho;
        env["section_slug"] = sectionSlugEcho;
        // ANTS-5281 — a cut-off read's end_line is where the CAP stopped, so
        // say where the section stops. A complete read's end_line already does.
        if (truncated || opts.tailLines > 0) env["section_end_line"] = endLine;
    }

    if (opts.callSequence) addCallSequence(env, lines, startLine, hasSym);
    return env;
}

namespace {

// ANTS-2219 — hex16-of-sha256 of a result object's compact JSON. Same shape
// as the file_outline multi-path per-file etag, so callers see one etag
// format across the MCP read surface.
QString sliceEtag(const QJsonObject &obj) {
    const QByteArray buf = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(QCryptographicHash::hash(
        buf, QCryptographicHash::Sha256).toHex().left(16));
}

// ANTS-2219 — resolve ONE batch item (path + selector) under rootCanonical:
// validate the path through the central PathValidation chokepoint, run
// extract() with the supplied byte budget, and reframe the echoed path
// project-relative. Returns the slice envelope on success, or an ok:false
// {code,error} object so the batch loop records one bad item without aborting.
QJsonObject readOneRegion(const QJsonObject &item,
                          const QString &rootCanonical, int maxBytes,
                          const QString &defaultPath, bool redactSecrets) {
    // ANTS-3589 — a per-item `path` wins; otherwise fall back to the batch's
    // top-level `defaultPath` so the single-file case need not repeat it.
    QString rawPath = item.value(QStringLiteral("path")).toString();
    if (rawPath.isEmpty()) rawPath = defaultPath;
    if (rawPath.isEmpty()) {
        QJsonObject o;
        o["ok"]    = false;
        o["error"] = QStringLiteral("read_regions: item missing \"path\" "
                                    "(and no top-level `path` default)");
        o["code"]  = QStringLiteral("bad_args");
        return o;
    }
    const PathValidation::Check check = PathValidation::validatePath(
        rawPath, rootCanonical,
        QStringLiteral("read_regions"), QStringLiteral("path"));
    if (check.bad) return check.err;
    if (check.resolved.isEmpty()) {
        QJsonObject o;
        o["ok"]    = false;
        o["error"] = QStringLiteral("read_regions: \"%1\" does not exist")
                         .arg(rawPath);
        o["code"]  = QStringLiteral("not_found");
        return o;
    }
    // ANTS-5110 — opening a FIFO blocks the read worker until a writer appears.
    if (!QFileInfo(check.resolved).isFile()) {
        QJsonObject o;
        o["ok"]    = false;
        o["error"] = QStringLiteral("read_regions: \"%1\" is not a regular file")
                         .arg(rawPath);
        o["code"]  = QStringLiteral("bad_path");
        return o;
    }
    Options opts;
    opts.symbol   = item.value(QStringLiteral("symbol")).toString();
    opts.section  = item.value(QStringLiteral("section")).toString();
    opts.maxBytes = maxBytes;
    opts.redactSecrets = redactSecrets;
    const QJsonValue startV = item.value(QStringLiteral("start_line"));
    const QJsonValue endV   = item.value(QStringLiteral("end_line"));
    if (startV.isDouble()) {
        opts.hasLine   = true;
        opts.startLine = startV.toInt();
        opts.endLine   = endV.isDouble() ? endV.toInt() : opts.startLine;
    }
    QJsonObject result = extract(check.resolved, opts);
    // ANTS-7866 — with no one selector, name the keys sent that mean nothing:
    // {start, end} is the usual slip.
    if (int(opts.hasLine) + int(!opts.symbol.isEmpty())
            + int(!opts.section.isEmpty()) != 1) {
        static const QStringList kItemKeys = {
            QStringLiteral("path"), QStringLiteral("symbol"), QStringLiteral("section"),
            QStringLiteral("start_line"), QStringLiteral("end_line"),
            QStringLiteral("etag_match")};
        QStringList unknown = item.keys();
        unknown.removeIf([](const QString &k) { return kItemKeys.contains(k); });
        if (!unknown.isEmpty())
            result[QStringLiteral("error")] =
                result.value(QStringLiteral("error")).toString()
                + QStringLiteral("; unknown item key(s): ")
                + unknown.join(QStringLiteral(", "));
    }
    // Reframe the echoed absolute path to project-relative for stable,
    // launch-location-independent paths.
    if (result.value(QStringLiteral("ok")).toBool()) {
        const QString abs = result.value(QStringLiteral("path")).toString();
        if (abs.startsWith(rootCanonical + QLatin1Char('/')))
            result["path"] = abs.mid(rootCanonical.size() + 1);
    }
    return result;
}

}  // namespace

QJsonObject extractBatch(const QString &rootCanonical,
                         const QJsonValue &itemsValue, int maxBytes,
                         const QString &defaultPath, bool redactSecrets) {
    if (!itemsValue.isArray()) {
        QJsonObject o;
        o["ok"]    = false;
        o["error"] = QStringLiteral("read_regions: \"items\" array is required");
        o["code"]  = QStringLiteral("bad_args");
        return o;
    }
    const QJsonArray items = itemsValue.toArray();
    if (items.isEmpty()) {
        QJsonObject o;
        o["ok"]    = false;
        o["error"] = QStringLiteral("read_regions: \"items\" must not be empty");
        o["code"]  = QStringLiteral("bad_args");
        return o;
    }
    if (items.size() > kMaxBatchItems) {
        QJsonObject o;
        o["ok"]    = false;
        o["error"] = QStringLiteral(
            "read_regions: too many items (%1 > %2) — split the batch")
                .arg(items.size()).arg(kMaxBatchItems);
        o["code"]  = QStringLiteral("too_many_items");
        return o;
    }

    // Shared byte budget across the set: default 512 KiB, clamped to the
    // 4 MiB read-family ceiling. Consumed in item order; once exhausted, a
    // later item gets a 1-byte floor (extract keeps >= 1 line and flags
    // truncated) rather than silently re-expanding to the per-call default.
    int budget = maxBytes > 0 ? maxBytes : kDefaultBytesCap;
    if (budget > kMaxBytesCeiling) budget = kMaxBytesCeiling;

    QJsonArray results;
    bool anyTruncated = false, budgetExhausted = false;
    int itemIndex = -1;
    for (const QJsonValue &iv : items) {
        ++itemIndex;
        // ANTS-4721 — a non-object item is a SHAPE error, and saying so is
        // the whole of this branch. Left to fall through, toObject() yields
        // an EMPTY object and readOneRegion refuses with the selector rule
        // ("exactly one of {line range, symbol, section} required") — which
        // tells a caller who passed [start, end] to choose a selector, when
        // what they must do is pass an object that can hold one. `regions`
        // is an accepted alias for this key and a region spelled as a pair
        // is the natural reading of that name, so this is the likely wrong
        // guess rather than an exotic one. Per-item, matching every other
        // refusal here: one bad item must not cost the batch its good ones.
        if (!iv.isObject()) {
            const char *got = iv.isArray()    ? "an array"
                              : iv.isString() ? "a string"
                              : iv.isDouble() ? "a number"
                              : iv.isBool()   ? "a boolean"
                                              : "null";
            QJsonObject bad;
            bad["ok"]    = false;
            bad["code"]  = QStringLiteral("bad_args");
            bad["index"] = itemIndex;
            bad["error"] = QStringLiteral(
                "read_regions: item %1 must be an OBJECT carrying a `path` "
                "and exactly one of {start_line (+ optional end_line), "
                "symbol, section} — got %2. A two-element [start, end] pair "
                "is not an item; write {\"start_line\": N, \"end_line\": M}.")
                    .arg(itemIndex)
                    .arg(QLatin1String(got));
            results.append(bad);
            continue;
        }
        const QJsonObject item = iv.toObject();
        const int itemCap = budget > 0 ? budget : 1;
        QJsonObject slice =
            readOneRegion(item, rootCanonical, itemCap, defaultPath,
                          redactSecrets);
        const QString etag = sliceEtag(slice);
        const QString prior =
            item.value(QStringLiteral("etag_match")).toString();
        QJsonObject entry;
        const bool read = slice.value(QStringLiteral("ok")).toBool();
        if (read && !prior.isEmpty() && prior == etag) {
            entry["path"]      = slice.value(QStringLiteral("path"));
            entry["ok"]        = true;
            entry["unchanged"] = true;
            entry["etag"]      = etag;
        } else {
            if (read) slice["etag"] = etag;   // a refusal has nothing to match later
            if (slice.value(QStringLiteral("truncated")).toBool())
                anyTruncated = true;
            entry = slice;
        }
        budget -= QJsonDocument(entry).toJson(QJsonDocument::Compact).size();
        if (budget <= 0) budgetExhausted = true;
        results.append(entry);
    }

    QJsonObject out;
    out["ok"]      = true;
    out["results"] = results;
    out["count"]   = results.size();
    if (anyTruncated || budgetExhausted) out["truncated"] = true;
    return out;
}

}  // namespace ReadRegion
