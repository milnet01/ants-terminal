// ANTS-3653 — see doccitations.h for the contract, docs/specs/ANTS-3653-citation-scan-path-line-grammar.md for
// the grammar.

#include "doccitations.h"
#include "mcprefusal.h"

#include "fileoutline.h"
#include "markdownscan.h"
#include "pathvalidation.h"
#include "secretredact.h"

#include <QChar>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPair>
#include <QRegularExpression>
#include <QStringDecoder>
#include <QLatin1Char>
#include <QString>
#include <QStringList>
#include <QVector>

#include <algorithm>

namespace DocCitations {

namespace {

// Document order — ascending line, then ascending column. Spans never
// overlap, so this totally orders them and a monotone cursor over
// document-ordered citations is exact.
bool posBefore(int l1, int c1, int l2, int c2) {
    return l1 != l2 ? l1 < l2 : c1 < c2;
}

// Every row list this file pages over is sorted by posBefore: paging is only
// meaningful against one defined order, and two citations on one line must
// not swap between runs.
struct ByDocPosition {
    template <typename T>
    bool operator()(const T &a, const T &b) const {
        return posBefore(a.docLine, a.docCol, b.docLine, b.docCol);
    }
};

constexpr char16_t kEnDash = 0x2013;

// seg := [A-Za-z0-9_.@+-]. ASCII by construction — QChar::isLetterOrNumber()
// would admit Unicode letters and widen the left edge past what the grammar
// says.
bool isSegChar(QChar c) {
    const char16_t u = c.unicode();
    return (u >= u'a' && u <= u'z') || (u >= u'A' && u <= u'Z')
           || (u >= u'0' && u <= u'9')
           || u == u'_' || u == u'.' || u == u'@' || u == u'+' || u == u'-';
}

// ANTS-4748 — ident := [A-Za-z_][A-Za-z0-9_]*. ASCII by construction, like
// isSegChar above and for the same reason.
bool isIdentifier(const QString &s) {
    if (s.isEmpty()) return false;
    for (int i = 0; i < s.size(); ++i) {
        const char16_t u = s.at(i).unicode();
        const bool alpha = (u >= u'a' && u <= u'z') || (u >= u'A' && u <= u'Z')
                           || u == u'_';
        if (alpha) continue;
        if (i > 0 && u >= u'0' && u <= u'9') continue;
        return false;
    }
    return true;
}

bool isDigit(QChar c) {
    const char16_t u = c.unicode();
    return u >= u'0' && u <= u'9';
}

// path := "/"? seg ( "/" seg )*, and the LAST seg must contain a ".". The dot
// stands in for "names a file", and a directory component's dot says nothing
// about the leaf: `src.old/README:12` does not parse. Every character is
// already a seg char or "/" (the left-edge walk admits nothing else), so only
// the shape is checked here.
bool validPath(const QString &p) {
    if (p.isEmpty()) return false;
    const QString body = p.startsWith(QLatin1Char('/')) ? p.mid(1) : p;
    if (body.isEmpty()) return false;
    const QStringList segs = body.split(QLatin1Char('/'));
    for (const QString &s : segs)
        if (s.isEmpty()) return false;               // no "//", no trailing "/"
    return segs.last().contains(QLatin1Char('.'));
}

// One `"~"? D` locus. D is GREEDY — the whole digit run — so stage 2 can see
// how long it was and report it; a `[0-9]{1,cap}(?![0-9])` production would
// match nothing and the token would vanish, reported by no field at all.
struct Locus {
    bool tilde  = false;
    int  start  = 0;   // index of the first digit
    int  len    = 0;   // digit-run length
};

// Parse a locus at `k`; on success advance `k` past it.
bool parseLocus(const QString &s, int &k, Locus &out) {
    int i = k;
    Locus l;
    if (i < s.size() && s.at(i) == QLatin1Char('~')) { l.tilde = true; ++i; }
    l.start = i;
    while (i < s.size() && isDigit(s.at(i))) ++i;
    l.len = i - l.start;
    if (l.len == 0) return false;
    out = l;
    k   = i;
    return true;
}

// A token recognised by stage 1: the boundaries plus the kept loci.
struct Token {
    int   end   = 0;         // one past the token's last character
    Locus first;
    bool  hasSecond = false;
    Locus second;
    bool  partial   = false;
};

// stage 1 — `":" rawlocus trailing?` at `colon`. False when what follows the
// colon is not a locus at all (`foo.cpp:bar`), in which case there is no token
// and nothing to report.
bool recogniseAfterColon(const QString &s, int colon, Token &tok) {
    int k = colon + 1;
    Token t;
    if (!parseLocus(s, k, t.first)) return false;

    // rawlocus := "~"? D [ ("-" | "–") "~"? D ] — the corpus writes both
    // separators, and a hyphen-only rule loses a large minority of the ranges.
    // A separator with no locus after it is not part of the token.
    if (k < s.size()
        && (s.at(k) == QLatin1Char('-') || s.at(k).unicode() == kEnDash)) {
        int probe = k + 1;
        Locus second;
        if (parseLocus(s, probe, second)) {
            t.hasSecond = true;
            t.second    = second;
            k           = probe;
        }
    }

    // trailing := ( "/" "~"? D )+ | "+" — EXHAUSTIVE, and the two forms do not
    // combine. Everything else ends the token, so the "." closing a sentence in
    // `see src/a.cpp:12.` is ordinary punctuation and sets no flag.
    if (k < s.size() && s.at(k) == QLatin1Char('+')) {
        t.partial = true;
        ++k;
    } else {
        while (k < s.size() && s.at(k) == QLatin1Char('/')) {
            int probe = k + 1;
            Locus dropped;
            if (!parseLocus(s, probe, dropped)) break;
            t.partial = true;
            k         = probe;
        }
    }
    t.end = k;
    tok   = t;
    return true;
}

// stage 2 — a recognised token is a citation iff every locus it KEPT satisfies
// len(D) <= maxLocusDigits and then value(D) >= 1, and, for a range,
// start <= end. The LENGTH test runs first, so no over-large digit run is ever
// converted to an int. A `~` on a dropped trailing locus is dropped with it,
// which is why only the kept loci are read here.
bool validate(const QString &s, const Token &t, const Options &opts,
              Citation &out) {
    if (t.first.len > opts.maxLocusDigits) return false;
    if (t.hasSecond && t.second.len > opts.maxLocusDigits) return false;

    const int start = s.mid(t.first.start, t.first.len).toInt();
    const int end   = t.hasSecond ? s.mid(t.second.start, t.second.len).toInt()
                                  : start;
    if (start < 1 || end < 1 || start > end) return false;

    out.startLine   = start;
    out.endLine     = end;
    out.approximate = t.first.tilde || (t.hasSecond && t.second.tilde);
    out.partial     = t.partial;
    return true;
}

// CommonMark § 6.1's one-space strip. The consumer's job, not the primitive's:
// a caller matching an identifier is unaffected by it, while "fills the span"
// applies it — `` ` :45 ` `` is what a renderer shows the author as `:45`.
// Returns the number of characters removed from the FRONT so the caller can
// keep reporting real columns.
int oneSpaceStrip(const QString &content, QString &stripped) {
    stripped = content;
    if (content.size() >= 2 && content.startsWith(QLatin1Char(' '))
        && content.endsWith(QLatin1Char(' '))
        && !content.trimmed().isEmpty()) {
        stripped = content.mid(1, content.size() - 2);
        return 1;
    }
    return 0;
}

// ANTS-5469 — true when the text at `col` comes straight after the word "not",
// allowing for markup and a line wrap. "`a.py::key()`, not `a.py:39`" shows what
// not to write, so the path is a specimen rather than a claim.
bool followsNot(const QStringList &lines, int li, int col) {
    static const QRegularExpression sameLine(
        QStringLiteral("(?:^|\\W)not\\s*[`*_\"'(]*$"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression lineOpening(QStringLiteral("^\\s*(?:>\\s*)*[`*_\"'(]*$"));
    static const QRegularExpression lineEnd(QStringLiteral("(?:^|\\W)not\\s*$"),
                                            QRegularExpression::CaseInsensitiveOption);
    const QString before = lines.at(li).left(col);
    if (sameLine.match(before).hasMatch()) return true;
    return li > 0 && lineOpening.match(before).hasMatch()
           && lineEnd.match(lines.at(li - 1)).hasMatch();
}

void record(ScanResult &r, const Options &opts, const QVector<bool> &examples,
          const QString &line, int docLine, int docCol, const Token &tok,
          const QString &raw, const QString &path, bool continuation) {
    // ANTS-3659 — one guard for BOTH arrays. This is the single funnel every
    // token passes through, so a masked line cannot reach citations[] or
    // unparsed[] by any route, and the counter cannot disagree with either.
    // docLine is 1-based; the mask is 0-based like fenceMask.
    if (examples.value(docLine - 1)) {
        ++r.examplesSuppressed;
        return;
    }
    Citation c;
    c.docLine      = docLine;
    c.docCol       = docCol;
    c.raw          = raw;
    c.path         = path;
    c.continuation = continuation;
    if (validate(line, tok, opts, c)) {
        r.citations.append(c);
        return;
    }
    Unparsed u;
    u.docLine    = docLine;
    u.docCol     = docCol;
    u.raw        = raw.left(opts.maxRawChars);
    u.rawClipped = raw.size() > opts.maxRawChars;
    u.reason     = QStringLiteral("bad_locus");
    r.unparsed.append(u);
}

}  // namespace

ScanResult scan(const QStringList &lines, const Options &opts) {
    ScanResult r;
    const QVector<bool> fence = MarkdownScan::fenceMask(lines,
                                                        &r.unterminatedFence);
    // ANTS-3659 — passages the author marked as illustrations. Fence-aware, so
    // a marker shown inside a ```` ```markdown ```` sample is sample text.
    const QVector<bool> examples =
        MarkdownScan::exampleMask(lines, fence, &r.unterminatedExamples);

    // Pass 1 — path-bearing tokens, on the RAW line. A citation with a path is
    // harvested wherever it appears: bare prose, inside emphasis, inside link
    // text, or inside an inline code span (where doc_integrity masks spans out,
    // this verb reads them — the policy inverts, the scanner is shared).
    for (int li = 0; li < lines.size(); ++li) {
        if (fence.value(li)) continue;               // fenced ⇒ illustrative
        const QString &line = lines.at(li);
        for (int i = 0; i < line.size(); ++i) {
            if (line.at(i) != QLatin1Char(':')) continue;

            // Maximal munch LEFTWARD from the colon: walk back over seg
            // characters and "/", stopping at the first character that is
            // neither. In "word-src/a.cpp:12" the token is the whole
            // word-src/a.cpp:12 — which resolves nowhere — never the
            // src/a.cpp:12 inside it. Without this rule both `raw` and the
            // document-order column key are undefined for such a token.
            int start = i;
            while (start > 0
                   && (isSegChar(line.at(start - 1))
                       || line.at(start - 1) == QLatin1Char('/')))
                --start;
            const QString path = line.mid(start, i - start);
            if (!validPath(path)) continue;

            Token tok;
            if (!recogniseAfterColon(line, i, tok)) continue;
            if (followsNot(lines, li, start)) {
                ++r.examplesSuppressed;
                i = tok.end - 1;
                continue;
            }
            record(r, opts, examples, line, li + 1, start, tok,
                 line.mid(start, tok.end - start), path, false);
            i = tok.end - 1;                          // resume past the token
        }
    }

    // Pass 2 — continuations. A bare `:N` counts ONLY when it fills a whole
    // inline code span: `:45` inside `09:45`, or `:1` inside the ratio `3:1`,
    // is coincidence, and harvesting it would inherit an unrelated path and
    // emit that file's line 45 under status "ok". The delimiters are what make
    // a continuation authored rather than coincidental. A span containing a
    // newline never qualifies.
    for (const MarkdownScan::CodeSpan &s : MarkdownScan::codeSpans(lines, fence)) {
        if (s.startLine != s.endLine) continue;
        const QString &line = lines.at(s.startLine);
        QString stripped;
        const int off = s.startCol
                        + oneSpaceStrip(line.mid(s.startCol,
                                                 s.endCol - s.startCol),
                                        stripped);
        // ANTS-4748 — `path::symbol` FILLING the span. Recognised here and
        // resolved in check(): this layer has no file to look the symbol up in.
        // Span-filling for the reason a continuation is — the delimiters are
        // what make the reference authored rather than coincidental.
        {
            const int dc = stripped.indexOf(QLatin1String("::"));
            QString sym  = dc > 0 ? stripped.mid(dc + 2) : QString();
            if (sym.endsWith(QLatin1String("()"))) sym.chop(2);
            const QString sp = dc > 0 ? stripped.left(dc) : QString();
            if (dc > 0 && validPath(sp) && isIdentifier(sym)) {
                // The same funnel guard record() applies: an illustration is
                // not a claim, whichever array it would have landed in.
                if (examples.value(s.startLine) || followsNot(lines, s.startLine, off)) {
                    ++r.examplesSuppressed;
                    continue;
                }
                SymbolRef ref;
                ref.docLine = s.startLine + 1;
                ref.docCol  = off;
                ref.raw     = stripped;
                ref.path    = sp;
                ref.symbol  = sym;
                r.symbolRefs.append(ref);
                continue;
            }
        }
        // ANTS-4743 — count the citation-SHAPED spans this grammar cannot see,
        // before the `:` test drops them. Conservative on purpose: this field
        // decides what a ZERO means, so a loose test would make every
        // backticked word evidence of a missed citation and the field useless.
        {
            static const QRegularExpression srcRe(
                QRegularExpression::anchoredPattern(QStringLiteral(
                    R"([\w./-]+\.(?:py|cpp|cc|h|hpp|js|ts|lua|sh|rs|go|md|json|ya?ml)(?:\(\))?)")));
            // `serve.py:45` does NOT match — the pattern is anchored, so a
            // trailing locus excludes it, which is right: that form IS seen.
            if (stripped.contains(QLatin1String("::")) ||
                srcRe.match(stripped).hasMatch())
                ++r.unrecognisedCandidates;
        }
        if (!stripped.startsWith(QLatin1Char(':'))) continue;

        Token tok;
        if (!recogniseAfterColon(stripped, 0, tok)) continue;
        if (tok.end != stripped.size()) continue;     // did not FILL the span
        record(r, opts, examples, stripped, s.startLine + 1, off, tok, stripped,
             QString(), true);
    }

    std::stable_sort(r.citations.begin(), r.citations.end(), ByDocPosition{});
    std::stable_sort(r.unparsed.begin(), r.unparsed.end(), ByDocPosition{});
    std::stable_sort(r.symbolRefs.begin(), r.symbolRefs.end(), ByDocPosition{});
    return r;
}

}  // namespace DocCitations

// ---------------------------------------------------------------------------
// ANTS-3636 — the read path: resolve every scanned citation against the tree
// and return the cited text. See docs/specs/ANTS-3636-doc-citations-resolve-doc-s.md § 2.4 (the ladder),
// § 2.6 (statuses) and § 2.7 (the Options block that owns every bound).
// ---------------------------------------------------------------------------

namespace DocCitations {

namespace {

constexpr int kChunkBytes = 64 * 1024;

// UTF-8 decode with the two conditions § 2.6 calls read_error. A QTextStream
// would silently substitute U+FFFD, which is exactly the mojibake text the spec
// forbids, so the decoder's error flag is tested rather than trusted — and the
// raw bytes are scanned for a NUL, which decodes cleanly but is not text.
bool decodeChecked(const QByteArray &bytes, QString *out) {
    if (bytes.contains('\0')) return false;
    QStringDecoder dec(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    QString s = dec(bytes);
    if (dec.hasError()) return false;
    if (out) *out = std::move(s);
    return true;
}

// Split into lines without inventing a trailing empty one, and drop the CR of a
// CRLF file (INV-23). An empty file is zero lines, which is what makes a
// citation to its line 1 out_of_range with no special case.
QStringList splitLines(const QString &text) {
    QStringList lines = text.split(QLatin1Char('\n'));
    if (!lines.isEmpty() && lines.constLast().isEmpty()) lines.removeLast();
    for (QString &l : lines)
        if (l.endsWith(QLatin1Char('\r'))) l.chop(1);
    return lines;
}

// Clip to `maxBytes` UTF-8 bytes, cutting between characters. The unit is bytes
// because every budget this feeds is in bytes; a character cap would let one
// CJK or emoji line cost 3-4x its budgeted size. The length is computed
// arithmetically per code point rather than by re-encoding prefixes, so a
// multi-megabyte line costs one pass and no allocations.
QString clipToBytes(const QString &line, int maxBytes, bool *clipped) {
    if (line.size() <= maxBytes / 4) return line;      // cannot possibly exceed
    int used = 0;
    int k    = 0;
    const int n = line.size();
    while (k < n) {
        const QChar c = line.at(k);
        char32_t cp   = c.unicode();
        int step      = 1;
        if (c.isHighSurrogate() && k + 1 < n && line.at(k + 1).isLowSurrogate()) {
            cp   = QChar::surrogateToUcs4(c, line.at(k + 1));
            step = 2;
        }
        const int add = cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
        if (used + add > maxBytes) {
            if (clipped) *clipped = true;
            return line.left(k);
        }
        used += add;
        k    += step;
    }
    return line;
}

// The tokens wrapMcpData (src/claudeintegration.cpp) rewrites on the way out.
// The rewrite is correct and must not be bypassed — it is what stops a hostile
// file line from closing the wrap — so the citation discloses instead.
bool needsEscaping(const QString &line) {
    static const QRegularExpression closeRe(QStringLiteral(R"(</\s*ants_mcp_data\b(?:[^>\n]{0,256}>)?)"),
                                            QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression openRe(QStringLiteral(R"(<\s*ants_mcp_data\b(?:[^>\n]{0,256}>)?)"),
                                           QRegularExpression::CaseInsensitiveOption);
    return line.contains(QLatin1String("<!--")) || line.contains(QLatin1String("-->"))
           || line.contains(closeRe) || line.contains(openRe);
}

// ANTS-3654 — the doc-side half of the anchor check. Purely positional: which
// identifier, if any, does this citation sit beside? No filesystem, so it is
// decided BEFORE the target read and can tell that read how wide to go.
struct Anchor {
    QString symbol;   // the span's content, VERBATIM — what anchor_symbol carries
    QString needle;   // the text after its last "::" — what the search looks for
};

// The immediately preceding code span, when it is an identifier within reach.
// `cursor` walks forward across calls; citations arrive in document order and
// spans are in document order, so it never rewinds.
bool anchorFor(const Citation &cite, const QStringList &lines,
               const QVector<MarkdownScan::CodeSpan> &spans, const Options &opts,
               int &cursor, Anchor &out) {
    const int line = cite.docLine - 1;
    const int col  = cite.docCol;
    while (cursor < spans.size()
           && !posBefore(line, col, spans.at(cursor).endLine, spans.at(cursor).endCol))
        ++cursor;
    // A citation outside every code span has no anchor, whatever precedes it:
    // the delimiters are what make the pairing authored rather than accidental.
    if (cursor >= spans.size()) return false;
    const MarkdownScan::CodeSpan &self = spans.at(cursor);
    if (posBefore(line, col, self.startLine, self.startCol)) return false;
    if (cursor == 0) return false;

    // "Immediately preceding" is the nearest span, full stop — a non-identifier
    // one is not skipped over in search of a better candidate. Both endpoints
    // must sit on the citation SPAN's opening line, or the column arithmetic
    // below is measuring across a newline.
    const MarkdownScan::CodeSpan &prev = spans.at(cursor - 1);
    if (prev.startLine != prev.endLine || prev.endLine != self.startLine) return false;
    if (self.startCol - self.delimLen - (prev.endCol + prev.delimLen) > opts.maxAnchorGap)
        return false;

    // Content VERBATIM: CommonMark's one-space strip is the caller's job and
    // this caller does not apply it, so ` foo ` is not an identifier.
    static const QRegularExpression idRe(
        QRegularExpression::anchoredPattern(QStringLiteral("[A-Za-z_][A-Za-z0-9_:]*")));
    const QString content =
        lines.at(prev.startLine).mid(prev.startCol, prev.endCol - prev.startCol);
    if (!idRe.match(content).hasMatch()) return false;

    // Only "::" separates: the pattern admits a lone colon, so `a:b` is its own
    // needle. A trailing "::" leaves an empty component and yields no anchor.
    const int sep = content.lastIndexOf(QLatin1String("::"));
    out.needle    = sep < 0 ? content : content.mid(sep + 2);
    if (out.needle.isEmpty()) return false;
    out.symbol = content;
    return true;
}

// Whole-identifier, case-sensitive: the occurrence must not be flanked by a
// word character, so `id` does not match `invalid`.
bool containsIdentifier(const QString &hay, const QString &needle) {
    const auto isWord = [](QChar c) {
        return (c >= QLatin1Char('a') && c <= QLatin1Char('z'))
               || (c >= QLatin1Char('A') && c <= QLatin1Char('Z'))
               || (c >= QLatin1Char('0') && c <= QLatin1Char('9'))
               || c == QLatin1Char('_');
    };
    for (int i = hay.indexOf(needle); i >= 0; i = hay.indexOf(needle, i + 1)) {
        if (i > 0 && isWord(hay.at(i - 1))) continue;
        const int end = i + needle.size();
        if (end < hay.size() && isWord(hay.at(end))) continue;
        return true;
    }
    return false;
}

// Reads each target at most once while it is cached; past the cache's bounds a
// target is re-read per citation (no eviction, no LRU churn). ReadRegion::extract
// is deliberately not reused: it re-opens per call, never reports the file's
// line count, and its truncation is byte-based where range_truncated is
// line-based.
class TargetReader {
public:
    struct Result {
        bool        ok        = false;   // false → read_error
        int         fileLines = 0;
        QStringList lines;               // the read slice, already clipped
        bool        expected  = false;
        bool        clipped   = false;   // over the EMITTED prefix only, see take()
    };

    explicit TargetReader(const Options &o) : m_opts(o) {}

    Result read(const QString &absPath, int startLine, int wantLines, int emitLines,
                int endLine, QStringList pendingChecks) {
        Result r;
        if (pendingChecks.isEmpty()) endLine = startLine + wantLines - 1;
        // Search before clipping. Keep just enough overlap for a multi-line substring.
        QString tail;
        const auto takeLineInRange = [&](const QString &line) {
            if (!pendingChecks.isEmpty()) {
                const QString window = tail + line;
                for (int i = pendingChecks.size() - 1; i >= 0; --i)
                    if (window.contains(pendingChecks.at(i))) pendingChecks.removeAt(i);
                if (!pendingChecks.isEmpty())
                    tail = window.right(Options::maxSubstring - 1) + '\n';
            }
            if (r.lines.size() < wantLines) take(r, line, emitLines);
        };
        const auto cached = m_cache.constFind(absPath);
        if (cached != m_cache.constEnd()) {
            r.ok        = true;
            r.fileLines = cached->size();
            for (int i = startLine - 1; i >= 0 && i < cached->size() && i < endLine;
                 ++i)
                takeLineInRange(cached->at(i));
            r.expected = pendingChecks.isEmpty();
            return r;
        }
        if (m_reads >= m_opts.maxTargetReads) {   // the absolute budget, INV-46
            m_budgetHit = true;
            return r;
        }
        if (QFileInfo(absPath).size() > m_opts.maxTargetBytes) return r;
        QFile f(absPath);
        ++m_reads;
        if (!f.open(QIODevice::ReadOnly)) return r;
        if (m_opts.probe) ++m_opts.probe->opens;

        // Stream: a readAll() + split() would hold the bytes, the decoded string
        // and the list at once. A target that will be cached accumulates inside
        // the cache's own budget; one that will not retains only the lines the
        // response will emit, so a :1-9999999 citation costs the same as a :1-3.
        QStringList accum;
        bool   accumulating = m_cache.size() < m_opts.maxCacheFiles;
        qint64 entryCharge  = 0;
        int    lineNo       = 0;
        bool   bad          = false;
        QString pending;
        QStringDecoder dec(QStringDecoder::Utf8);

        const auto takeLine = [&](QString line) {
            if (line.endsWith(QLatin1Char('\r'))) line.chop(1);
            ++lineNo;
            if (lineNo >= startLine && lineNo <= endLine) takeLineInRange(line);
            if (!accumulating) return;
            // In memory, not on disk: QString is UTF-16, plus a header and its
            // own allocation per line. Budgeting by file size would promise
            // 8 MiB and deliver ~24.
            entryCharge += 2 * line.size() + 40;
            if (m_charge + entryCharge > m_opts.maxCacheBytes) {
                accumulating = false;      // abandoned — r.lines already has what it needs
                accum.clear();
                accum.squeeze();
                return;
            }
            accum << line;
        };

        while (!f.atEnd()) {
            const QByteArray chunk = f.read(kChunkBytes);
            if (chunk.contains('\0')) { bad = true; break; }
            pending += dec(chunk);
            if (dec.hasError()) { bad = true; break; }
            int nl;
            while ((nl = pending.indexOf(QLatin1Char('\n'))) >= 0) {
                takeLine(pending.left(nl));
                pending.remove(0, nl + 1);
            }
        }
        if (bad) return r;
        if (!pending.isEmpty()) takeLine(pending);

        r.ok        = true;
        r.expected  = pendingChecks.isEmpty();
        r.fileLines = lineNo;
        if (accumulating) {
            m_cache.insert(absPath, accum);
            m_charge += entryCharge;
        }
        return r;
    }

    bool budgetHit() const { return m_budgetHit; }

    // ANTS-5054 — admit one whole-document read made outside read() (the
    // quotation pass folds a document whole). It counts against the same
    // read budget and size cap, and the probe sees it.
    bool admitWholeRead(const QString &absPath) {
        if (m_reads >= m_opts.maxTargetReads) {
            m_budgetHit = true;
            return false;
        }
        if (QFileInfo(absPath).size() > m_opts.maxTargetBytes) return false;
        ++m_reads;
        if (m_opts.probe) ++m_opts.probe->opens;
        return true;
    }

    // ANTS-6634 — charge text held outside m_cache (the quotation pass's
    // folded bodies) to the same maxCacheBytes. False when it does not fit,
    // and nothing is charged: the caller must not keep the text.
    bool chargeCache(qint64 bytes) {
        if (m_charge + bytes > m_opts.maxCacheBytes) return false;
        m_charge += bytes;
        return true;
    }

private:
    // One line onto the slice. A clip past the emitted prefix is real but
    // invisible to the caller, so it must not raise `text_clipped`.
    void take(Result &r, const QString &line, int emitLines) const {
        bool          clipped = false;
        const QString s       = clipToBytes(line, m_opts.maxTextBytes, &clipped);
        if (clipped && r.lines.size() < emitLines) r.clipped = true;
        r.lines << s;
    }

    const Options              &m_opts;
    QHash<QString, QStringList> m_cache;
    qint64                      m_charge    = 0;
    int                         m_reads     = 0;
    bool                        m_budgetHit = false;
};

// One citation's target, after the § 2.4 ladder.
struct Target {
    // ANTS-4085 — ForeignPath: a path-shaped citation whose LEADING
    // segment names no directory in this project. Almost always a
    // quotation of another repository's path, which `missing_file`
    // (a definite claim that OUR file is gone) reports as a defect
    // that can never be fixed without damaging the quote.
    // ReportedUnresolved: a continuation with no antecedent; it becomes an
    // entry with status "unresolved". UnparsedUnresolvable: no step of the
    // ladder found the path; it goes to the unparsed rows.
    enum Kind { Resolved, MissingFile, Ambiguous, ReportedUnresolved, OutOfRoot,
                UnparsedUnresolvable, ForeignPath };
    Kind        kind = UnparsedUnresolvable;
    QString     relPath;
    QString     absPath;
    QStringList candidates;
};

// Step 0's second branch: does the path climb above its own base? Purely
// lexical — no filesystem call, which is what INV-6 asserts.
bool lexicallyEscapes(const QString &p) {
    int depth = 0;
    for (const QString &seg : p.split(QLatin1Char('/'))) {
        if (seg == QLatin1String("..")) {
            if (--depth < 0) return true;
        } else if (!seg.isEmpty() && seg != QLatin1String(".")) {
            ++depth;
        }
    }
    return false;
}

// The regular-file test, then gate G. Both belong to the READ step, not to
// resolution, which is why a continuation inheriting a path still runs them.
// The stat is a regular-file test rather than an existence test: the grammar
// only requires a dot in the final segment, which a directory can satisfy.
Target statAndGate(const QString &root, const QString &relPath, const Options &opts) {
    Target t;
    t.relPath = relPath;
    const QString abs = root + QLatin1Char('/') + relPath;
    if (opts.probe) ++opts.probe->stats;
    const QFileInfo fi(abs);
    if (!fi.exists() || !fi.isFile()) {
        t.kind = Target::MissingFile;
        return t;
    }
    // Gate G — canonicalise BOTH sides. A QFileInfo::isSymLink check would
    // inspect only the final component, so src/link/foo.cpp where src/link
    // points outside the root would pass it.
    if (opts.probe) ++opts.probe->stats;
    if (!PathValidation::isInsideProject(root, abs)) {
        t.kind = Target::OutOfRoot;
        return t;
    }
    t.kind    = Target::Resolved;
    t.absPath = abs;
    return t;
}

Target resolvePath(const QString &root, const QString &pathText, const Options &opts) {
    Target t;
    if (pathText.startsWith(QLatin1Char('/')) || lexicallyEscapes(pathText)) {
        t.kind = Target::OutOfRoot;                      // step 0, zero stats
        return t;
    }
    if (pathText.contains(QLatin1Char('/'))) {           // step 1
        Target step1 = statAndGate(root, pathText, opts);
        if (step1.kind != Target::MissingFile) return step1;

        // ANTS-4381 — step 1b, the SUFFIX rung. A citation written
        // `ui/import_wizard.py` against `src/finbreak/ui/import_wizard.py`
        // came back missing_file: it has a directory component, so the
        // basename map never fired, and step 1 was terminal both ways.
        //
        // The MIS-CLASSIFICATION is the defect, not the miss. `missing_file`
        // asserts the file does not exist, so a reviewer triaging the stale
        // list must open the tree to tell "deleted or moved" (a real finding)
        // from "prefix short" (a smaller doc fix, and sometimes a deliberate
        // historical citation). It matters most inside review-contract Phase
        // 1d, where a FINDING is passed to cold lanes as settled fact — so a
        // missing_file promoted on its label alone tells reviewers a live file
        // is gone.
        //
        // Reuses the basename index rather than walking: look the final
        // component up, then keep the paths that actually END with the cited
        // token. Ambiguity keeps the existing `ambiguous` status rather than
        // guessing, which is the same answer step 2b already gives.
        const QString base = pathText.section(QLatin1Char('/'), -1);
        const auto bhit = opts.basenameIndex.constFind(base);
        if (bhit != opts.basenameIndex.constEnd()) {
            const QString needle = QLatin1Char('/') + pathText;
            QStringList suffixHits;
            for (const QString &cand : *bhit) {
                if (cand == pathText || cand.endsWith(needle))
                    suffixHits.append(cand);
            }
            if (suffixHits.size() == 1)
                return statAndGate(root, suffixHits.first(), opts);
            if (suffixHits.size() >= 2) {
                t.kind       = Target::Ambiguous;
                t.candidates = suffixHits;
                std::sort(t.candidates.begin(), t.candidates.end());
                return t;
            }
        }
        // ANTS-4085 — every rung missed. Before calling it a missing FILE,
        // ask whether the path is even addressed at this project: a citation
        // whose leading segment names no directory here is a quotation of
        // some other repository, not a file of ours that went away.
        //
        // `roadmap-data-model.md` § 5 quotes two sub-bullets from OTHER
        // projects' roadmaps as the evidence its section rests on, and one
        // carries `tests/api/test_fp09_fixes.py:362` — MAME Curator's path.
        // Ants has no `tests/api/` and never will, so that row was a
        // permanent finding on a frequently-linted file, unfixable without
        // rewording the quote into no longer being a quote. A checker whose
        // output is never empty stops being read, which is the real cost.
        //
        // Kept deliberately narrow: only the FIRST segment is tested, so a
        // real citation into a real directory whose file moved or was deleted
        // still reports `missing_file` and stays a defect.
        //
        // TWO conditions, and the second is what keeps this honest. The
        // leading segment must name no directory here AND the basename must
        // appear nowhere in the project at all. If the basename IS known, the
        // file is ours and the citation is a real `missing_file` — that is
        // exactly ANTS-4381's `other/nowhere.py` control, whose basename the
        // index maps to a real project path. MAME Curator's
        // `test_fp09_fixes.py` exists nowhere in Ants under any directory, so
        // the pair separates the two cleanly.
        const int slash = pathText.indexOf(QLatin1Char('/'));
        const bool basenameUnknown = (bhit == opts.basenameIndex.constEnd());
        if (slash > 0 && basenameUnknown) {
            const QString lead = pathText.left(slash);
            if (!QFileInfo(root + QLatin1Char('/') + lead).isDir()) {
                Target foreign;
                foreign.kind    = Target::ForeignPath;
                foreign.relPath = pathText;
                return foreign;
            }
        }
        return step1;
    }

    const auto hit = opts.basenameIndex.constFind(pathText);
    if (hit != opts.basenameIndex.constEnd() && !hit->isEmpty()) {
        if (hit->size() >= 2) {                          // step 2b
            t.kind       = Target::Ambiguous;
            t.candidates = *hit;
            // UTF-16 code unit, never locale collation: CI runs under C.UTF-8
            // and a developer's desktop does not, and a locale-sensitive sort
            // would make the cap select a different set on the two machines.
            std::sort(t.candidates.begin(), t.candidates.end());
            return t;
        }
        // Step 2's else is missing_file, not unresolvable: the index asserted a
        // specific path, so its absence is a definite claim about a file.
        return statAndGate(root, hit->first(), opts);
    }
    Target step3 = statAndGate(root, pathText, opts);    // step 3, repo-root file
    if (step3.kind != Target::MissingFile) return step3;
    t.kind = Target::UnparsedUnresolvable;                       // step 4
    return t;
}

// The most recent citation that can lend its target to a bare continuation.
struct Antecedent {
    bool        valid     = false;
    bool        ambiguous = false;
    // ANTS-4918 INV-50 — a foreign_path antecedent names another repository's
    // file, so its continuation inherits the status instead of statting here.
    bool        foreign   = false;
    QString     relPath;
    QStringList candidates;
    // ANTS-3801 — a citation failed to resolve since this antecedent was set,
    // so any path a continuation inherits from it may not be the file the
    // document meant at that point. Cleared whenever the antecedent is.
    bool        unresolvedSince = false;
};


QString relativeTo(const QString &root, const QString &abs) {
    if (abs.startsWith(root + QLatin1Char('/'))) return abs.mid(root.size() + 1);
    return abs;
}


}  // namespace


// ---------------------------------------------------------------------------
// ANTS-4386 — quotation checking.
//
// Nothing in the toolchain verified a fragment a document attributes to
// another document, and it is the highest-yield mechanical class in a
// cross-referencing corpus: a quote rots exactly when the quoted document is
// edited, which is when nobody re-reads the quoting one.
//
// TWO design points carry all the value, and both come from the hand-rolled
// substitute being WORSE than nothing:
//
//  (1) Whitespace-insensitive matching, normalising runs of whitespace
//      INCLUDING NEWLINES on both sides. A quotation in a hard-wrapped
//      document does not survive a line-oriented search, so the grep version
//      reported "not found" for a phrase that was present and a reviewer
//      nearly "fixed" a passage that was already correct. Hard-wrapped is the
//      normal case, so without this the verb reproduces that false negative.
//
//  (2) Target inference from the ATTRIBUTION. A quotation is nearly always
//      introduced by a backticked document name in the same sentence, and
//      resolving that through the basename map this verb already carries
//      gives the search scope for free. An attribution naming a basename with
//      several matches reports `ambiguous` WITH the hit list rather than
//      guessing — guessing is how a check like this starts producing
//      confident wrong answers.
//
// ANTS-4706 — both sides of the comparison, and the text reported, fold
// through MarkdownScan::foldQuotedText, which drops blockquote markers.

// The document a quotation is attributed to. Four rules, and each was a defect
// the same day (ANTS-4637..4640, from two projects' review sessions):
//
//  * A token becomes a target only if it names a DOCUMENT (ANTS-4639 (2)).
//    The old test asked for a dot or a slash, which is also every git config
//    key: a backticked `core.hooksPath` became a target and then reported
//    `no_target`, which reads as "nothing was attributed".
//  * In PROSE the attribution may sit one line up (ANTS-4638). This corpus
//    hard-wraps at ~70 columns, so the path and the quotation it introduces
//    routinely land on adjacent lines of one sentence — and the mode's own
//    strength, folding whitespace including newlines so a hard-wrapped
//    quotation still matches, was defeated by the same wrapping on the
//    attribution side. Measured over this machine's config corpus: 26 of 249
//    checkable quotations are attributed on their own line, 85 more earlier in
//    their paragraph. Same-line stays the tie-break, so the old rule is a
//    strict subset of this one.
//  * In a TABLE the row is one line and several scopes (ANTS-4640). A
//    cross-document impact table names the SOURCE first and the affected
//    module second — the natural sentence — so last-path-wins picks the wrong
//    one by construction, and a false `not_found` invites a session to
//    "correct" a passage that was already right.
//  * Resolution tries the scanned document's OWN directory first
//    (ANTS-4639 (1)). A sibling cite is the commonest form a cross-reference
//    takes inside a standards directory.
static const QStringList &dcDocExtensions() {
    static const QStringList kDocExt{
        QStringLiteral("md"), QStringLiteral("markdown"), QStringLiteral("txt"),
        QStringLiteral("rst"), QStringLiteral("adoc"), QStringLiteral("org")};
    return kDocExt;
}

static bool dcIsDocumentToken(const QString &tok) {
    const QString base = tok.section(QLatin1Char('/'), -1);
    const int dot = base.lastIndexOf(QLatin1Char('.'));
    if (dot <= 0) return false;
    return dcDocExtensions().contains(base.mid(dot + 1).toLower());
}

// ANTS-4696 — a backticked token that is SHAPED like a document path but was
// rejected by dcIsDocumentToken, i.e. it carries a '/' and no known document
// extension: `docs/decisions/ADR-0003`, which is how an ADR is cited by
// convention. The slash is what keeps this off ANTS-4639's motivating case —
// a config key like `core.hooksPath` has a dot and no slash, so it is still
// not path-shaped and still attributes nothing.
//
// It exists so attribution can STOP at such a token instead of walking past
// it to an older one in the same paragraph. Falling through reports the
// quotation `not_found` in a document that was never claimed as its source,
// and not_found is the actionable status: its natural repair is to edit a
// passage that was already correct.
static QStringList dcRejectedPathTokensIn(const QString &span) {
    static const QRegularExpression tick(QStringLiteral("`([^`]+)`"));
    QStringList out;
    auto it = tick.globalMatch(span);
    while (it.hasNext()) {
        const QString tok = it.next().captured(1).trimmed();
        if (tok.contains(QLatin1Char(' '))) continue;
        if (!tok.contains(QLatin1Char('/'))) continue;
        if (dcIsDocumentToken(tok)) continue;
        if (!out.contains(tok)) out.append(tok);
    }
    return out;
}

// ANTS-5296 — one word of a code span, normalised to a project-relative path,
// or empty when the word is not a path this pass may judge. Rejected: a flag
// (leading `-`), a URL or citation (any `:`, so `path:line` and `path::symbol`
// stay the citation grammar's), a home or absolute path, a word with no `/`
// (a bare extension or basename names no directory to contain it), and any
// character outside isSegChar — which drops placeholders, globs, braces and
// variables at once. A `.` or `..` segment is rejected rather than resolved:
// `..` would make the containment test prove the wrong directory. The last
// segment must contain a `.`, as validPath asks of a citation, unless a
// trailing `/` says the word names a directory: without that, the MCP method
// names `tools/list` and `tools/call` were a third of this repo's misses.
static QString dcPathTokenOf(QString w) {
    static const QString kLead  = QStringLiteral("(\"'[*");
    static const QString kTrail = QStringLiteral(".,;!?)\"']*");
    while (!w.isEmpty() && kLead.contains(w.front())) w.remove(0, 1);
    while (!w.isEmpty() && kTrail.contains(w.back())) w.chop(1);
    const int hash = w.indexOf(QLatin1Char('#'));
    if (hash >= 0) w.truncate(hash);
    if (w.startsWith(QLatin1String("./"))) w.remove(0, 2);
    if (w.isEmpty() || w.contains(QLatin1Char(':'))) return {};
    const QChar first = w.front();
    if (first == QLatin1Char('/') || first == QLatin1Char('~')
        || first == QLatin1Char('-'))
        return {};
    for (const QChar c : w)
        if (c != QLatin1Char('/') && !isSegChar(c)) return {};
    QStringList segs = w.split(QLatin1Char('/'));
    if (segs.size() < 2) return {};
    if (segs.last().isEmpty()) segs.removeLast();   // `tools/` names a directory
    else if (!segs.last().contains(QLatin1Char('.'))) return {};
    for (const QString &s : segs)
        if (s.isEmpty() || s == QLatin1String(".") || s == QLatin1String(".."))
            return {};
    return w;
}

// Every distinct document token in one span of a line, in reading order.
// De-duplicated, so a span naming one document twice is one candidate rather
// than an ambiguity.
static QStringList dcDocTokensIn(const QString &span) {
    static const QRegularExpression tick(QStringLiteral("`([^`]+)`"));
    QStringList out;
    auto it = tick.globalMatch(span);
    while (it.hasNext()) {
        const QString tok = it.next().captured(1).trimmed();
        if (tok.contains(QLatin1Char(' '))) continue;
        if (dcIsDocumentToken(tok) && !out.contains(tok)) out.append(tok);
    }
    return out;
}

// ANTS-4637 — a loop-log row: first cell a loop NUMBER, second an ISO date.
// Such a row quotes the wording a fix REPLACED, so `not_found` is correct and
// permanent for every one of them; 271 of 520 unfenced quotations in this
// machine's config corpus are of that class, which is what made the mode's
// output majority-false-stale. `CLAUDE.md` forbids back-filling a loop log, so
// acting on one of those findings destroys the audit trail the row is kept for.
static bool dcIsLoopLogRow(const QString &line,
                           const QVector<QPair<int, int>> &cells) {
    if (cells.size() < 2) return false;
    static const QRegularExpression num(QStringLiteral("^\\d{1,4}$"));
    static const QRegularExpression iso(QStringLiteral("^\\d{4}-\\d{2}-\\d{2}$"));
    auto cell = [&](int n) {
        return line.mid(cells.at(n).first,
                        cells.at(n).second - cells.at(n).first).trimmed();
    };
    return num.match(cell(0)).hasMatch() && iso.match(cell(1)).hasMatch();
}

// ANTS-4939 — ONE emitter for every ambiguous candidate list.
//
// The citation path has capped its list since ANTS-3636 INV-4; the quote path
// (ANTS-4640's one-cell-names-several arm, and the ambiguous-basename arm
// below it) emitted the whole thing. Measured on a config corpus: one bare
// `SKILL.md` attribution returned every same-named file in the tree, and that
// single row outweighed every real finding in the same response.
//
// It caps and reports; it does NOT sort. The two callers order their lists for
// different reasons and both are deliberate — the resolver sorts by UTF-16
// code unit (§ 2.4, never locale collation, so the cap selects the same set on
// CI and on a desktop), while the one-cell arm is in document order because
// that order IS the attribution's locality ("most local scope first").
// Sorting here would silently discard the more likely candidate on the second.
static void dcEmitCandidates(QJsonObject &o, const QStringList &cands,
                             int maxCandidates)
{
    QJsonArray arr;
    for (int i = 0; i < cands.size() && i < maxCandidates; ++i)
        arr.append(cands.at(i));
    o.insert(QStringLiteral("candidates"), arr);
    o.insert(QStringLiteral("candidates_total"), cands.size());
    if (cands.size() > maxCandidates)
        o.insert(QStringLiteral("truncated_candidates"), true);
}

// ANTS-4639 (1) — the scanned document's own directory, ahead of the repo root
// and the basename index. Never a widening of what resolves wrongly: a sibling
// that is not there falls straight through to the ladder.
static Target dcResolveAttribution(const QString &root, const QString &docDirRel,
                                   const QString &attr, const Options &opts) {
    if (!docDirRel.isEmpty() && !attr.startsWith(QLatin1Char('/')) &&
        !lexicallyEscapes(attr)) {
        const Target sib =
            statAndGate(root, docDirRel + QLatin1Char('/') + attr, opts);
        if (sib.kind == Target::Resolved) return sib;
    }
    return resolvePath(root, attr, opts);
}

// Where a block ends: a blank line, a fenced line, or a table row. One
// rule for the quotation window and for the attribution walk, so a quotation
// in prose is never credited to a table row above it, which is another
// subject (ANTS-6598).
static bool dcEndsBlock(const QStringList &prefix, const QVector<bool> &fence, int j) {
    return MarkdownScan::endsQuoteBlock(prefix.at(j), j < fence.size() && fence.at(j));
}

// ANTS-4638 — the paragraph above this line, nearest first. Without
// that bound the rule reaches back across the document and produces a
// confident wrong attribution, which is worse than the silence it
// replaces.
// ANTS-4696 — `rejected` reports the nearest path-shaped token that
// was NOT accepted as a document, so the caller can say why nothing
// was attributed instead of attributing something else.
static QStringList dcParagraphAttribution(const QStringList &prefix, const QVector<bool> &fence,
                                          int i, QString *rejected) {
    for (int j = i - 1; j >= 0 && !dcEndsBlock(prefix, fence, j); --j) {
        QStringList c = dcDocTokensIn(prefix.at(j));
        if (!c.isEmpty()) return c;
        const QStringList bad = dcRejectedPathTokensIn(prefix.at(j));
        if (!bad.isEmpty()) {
            // Nearest wins. This line names a path and meant it as the
            // source; an older line in the same paragraph did not.
            if (rejected) *rejected = bad.last();
            return {};
        }
    }
    return {};
}

// Attribution candidates for a quotation opening at `open` in `line` (when it
// is a table row) or on prefix line `qLineIdx`, most local scope first.
// ANTS-4696 — `rejectedTarget` is set when a path-shaped token was found and
// rejected, so `no_target` can say which one.
static QStringList dcQuoteCandidates(const QStringList &prefix, const QVector<bool> &fence,
                                     const QString &line, bool tableRow,
                                     const QVector<QPair<int, int>> &cells, int open,
                                     int qLineIdx, QString *rejectedTarget) {
    QStringList cand;
    if (tableRow) {
        // ANTS-4640 — the quotation's OWN cell, then the row's
        // first cell, which is the row's subject by convention.
        // The scope stops at the row: a preceding row is a
        // different subject, not a preceding paragraph.
        const int at = open;
        for (const QPair<int, int> &c : cells) {
            if (at < c.first || at >= c.second) continue;
            cand = dcDocTokensIn(line.mid(c.first, c.second - c.first));
            break;
        }
        if (cand.isEmpty() && !cells.isEmpty()) {
            const QPair<int, int> &c0 = cells.first();
            cand = dcDocTokensIn(line.mid(c0.first, c0.second - c0.first));
        }
        if (cand.isEmpty()) {
            // …and only then the rest of the row. Measured over
            // this machine's config corpus: the subject is not
            // always cell 0. A definitions table runs
            // `| genre | …the quotation… | the file defining it |`,
            // so stopping at the first cell drops an attribution
            // the old line-scoped rule found. Several distinct
            // documents here is an ambiguity, not a guess.
            cand = dcDocTokensIn(line);
        }
    } else {
        // Same line first — today's rule, kept as the tie-break —
        // then the paragraph. Last on a line wins either way: the
        // attribution sits closest to the quote it introduces.
        // Scoped to the quotation's OWN line (ANTS-4664), not the
        // window's first, so a wrapped quotation is attributed
        // exactly as the line-scoped rule attributed it.
        const QString &qLine = prefix.at(qLineIdx);
        cand = dcDocTokensIn(qLine);
        if (cand.isEmpty()) {
            // The quotation's own line first: a rejected token
            // there outranks anything earlier in the paragraph.
            const QStringList badHere =
                dcRejectedPathTokensIn(qLine);
            if (!badHere.isEmpty()) *rejectedTarget = badHere.last();
            else cand = dcParagraphAttribution(prefix, fence, qLineIdx,
                                               rejectedTarget);
        }
        if (cand.size() > 1) cand = QStringList{cand.last()};
    }
    return cand;
}

// ANTS-5054 — each attributed document is read and folded once per
// call, while the cache budget holds it: resolved path → {read ok,
// folded body}.
using FoldedBodies = QHash<QString, QPair<bool, QString>>;

// ANTS-4670 — a source file's text as a document quotes it: a comment without
// its line markers, and a string literal split over lines as one.
static QString dcProseOfSource(const QString &body) {
    static const QRegularExpression marker(QStringLiteral("(?m)^[ \\t]*(?://+|#+|\\*+|--+)[ \\t]?"));
    static const QRegularExpression split(QStringLiteral("\"\\s*\\n\\s*\""));
    return MarkdownScan::foldQuotedText(QString(body).remove(marker)) + QLatin1Char('\n')
         + MarkdownScan::foldQuotedText(QString(body).remove(split));
}

// The attributed document's whole text, folded; {false, ""} when it could
// not be read. A source file's holds dcProseOfSource after it.
static QPair<bool, QString> dcFoldedBody(const QString &absPath, TargetReader &reader,
                                         FoldedBodies &foldedByPath) {
    QPair<bool, QString> folded{false, QString()};
    const auto cached = foldedByPath.constFind(absPath);
    if (cached != foldedByPath.constEnd()) {
        folded = *cached;
    } else {
        // ANTS-5054 — one read per document per call, inside
        // the reader's read budget and size cap.
        if (reader.admitWholeRead(absPath)) {
            QFile tf(absPath);
            QString body;
            if (tf.open(QIODevice::ReadOnly) &&
                decodeChecked(tf.readAll(), &body))
                folded = {true, MarkdownScan::foldQuotedText(body)
                                    + (dcIsDocumentToken(absPath)
                                           ? QString()
                                           : QLatin1Char('\n') + dcProseOfSource(body))};
        }
        // ANTS-6634 — a folded body is held only inside the
        // reader's maxCacheBytes; past it, the next quotation
        // against this target reads it again.
        if (!folded.first || reader.chargeCache(2 * folded.second.size() + 40))
            foldedByPath.insert(absPath, folded);
    }
    return folded;
}

// ANTS-4670 — a quotation beside `token`, a path with no document extension.
// Where the path is a file here and holds the quotation: `ok`. Where it does
// not hold it: `not_found` only when the path introduces the quotation
// (`before` is the text up to it), else empty. A document names a source file
// near many quotations of something else, so a miss there proves nothing.
static QString dcSourceVerdict(QJsonObject &q, const QString &text, const QString &token,
                               const QString &before, const QString &rootCanonical,
                               const QString &docDirRel, TargetReader &reader,
                               FoldedBodies &foldedByPath, const Options &opts) {
    const Target t = dcResolveAttribution(rootCanonical, docDirRel, token, opts);
    if (t.kind != Target::Resolved) return {};
    const QPair<bool, QString> folded = dcFoldedBody(t.absPath, reader, foldedByPath);
    if (!folded.first) return {};
    const bool found = folded.second.contains(MarkdownScan::foldQuotedText(text));
    const QString ticked = QLatin1Char('`') + token + QLatin1Char('`');
    const qsizetype at = before.lastIndexOf(ticked);
    if (!found
        && (at < 0 || !MarkdownScan::attributesQuotation(before.mid(at + ticked.size())))) {
        q[QStringLiteral("hint")] = QStringLiteral(
            "`%1` is a source file here that does not hold this text, and "
            "nothing beside the quotation says it is from there.").arg(token);
        return {};
    }
    q[QStringLiteral("target")] = token;
    return found ? QStringLiteral("ok") : QStringLiteral("not_found");
}

// The status of one harvested quotation, filling `q`: `no_target` or
// `ambiguous` from its candidates, else the attributed document's verdict.
static QString dcQuoteVerdict(QJsonObject &q, const QString &text, const QStringList &cand,
                              const QString &rejectedTarget, const QString &before,
                              const QString &rootCanonical,
                              const QString &docDirRel, TargetReader &reader,
                              FoldedBodies &foldedByPath, const Options &opts) {
    if (cand.isEmpty()) {
        // No document named. NOT a finding: the verb cannot know
        // what a bare quotation is from, and guessing is how a
        // check like this starts producing confident wrong answers.
        // ANTS-4696 — when a path-shaped token WAS there and was
        // rejected, name it. The repair is usually one character
        // (add the extension), and without the name the caller
        // cannot tell this from a quotation nobody attributed.
        if (!rejectedTarget.isEmpty()) {
            const QString source = dcSourceVerdict(q, text, rejectedTarget, before, rootCanonical,
                                                   docDirRel, reader, foldedByPath, opts);
            if (!source.isEmpty()) return source;
            q[QStringLiteral("rejected_target")] = rejectedTarget;
            if (!q.contains(QStringLiteral("hint")))
                q[QStringLiteral("hint")] = QStringLiteral(
                "`%1` is path-shaped but names no document "
                "extension (.%2), so it was not used as the target "
                "and no older token in the paragraph was used either.")
                    .arg(rejectedTarget,
                         dcDocExtensions().join(QStringLiteral(", .")));
        }
        return QStringLiteral("no_target");
    }
    if (cand.size() >= 2) {
        // ANTS-4640 — one cell naming several documents. The
        // envelope already carries this status for an ambiguous
        // basename; reporting the candidates beats guessing.
        dcEmitCandidates(q, cand, opts.maxCandidates);
        return QStringLiteral("ambiguous");
    }

    const QString attr = cand.first();
    q[QStringLiteral("target")] = attr;

    const Target t =
        dcResolveAttribution(rootCanonical, docDirRel, attr, opts);
    if (t.kind == Target::Ambiguous) {
        dcEmitCandidates(q, t.candidates, opts.maxCandidates);
        return QStringLiteral("ambiguous");
    }
    if (t.kind != Target::Resolved) {
        // ANTS-4639 (3) — the attribution PARSED and did not
        // resolve. `no_target` is the other answer entirely — the
        // check did not run, versus the check ran and the
        // quotation is stale — and conflating the two is what hid
        // the sibling-directory and config-key defects above.
        return QStringLiteral("target_unresolved");
    }
    const QPair<bool, QString> folded = dcFoldedBody(t.absPath, reader, foldedByPath);
    if (!folded.first) {
        // Resolved but unreadable — the check did not run.
        return QStringLiteral("target_unresolved");
    }
    // Fold whitespace on BOTH sides. Without this a
    // hard-wrapped target reports not_found for a phrase
    // that is present, which is the false negative that
    // makes the hand-rolled version unsafe.
    const bool found =
        folded.second.contains(MarkdownScan::foldQuotedText(text));
    return found ? QStringLiteral("ok") : QStringLiteral("not_found");
}

// ANTS-4386 — opt-in quotation pass. Runs over the same `prefix` lines and
// the same fence mask, so a quotation inside a fenced block (a specimen)
// is invisible here exactly as a citation is.
static void dcQuotationPass(QJsonObject &out, const QString &rootCanonical,
                            const QString &docDirRel, const QStringList &prefix,
                            const QVector<bool> &fence, TargetReader &reader,
                            const Options &opts) {
    QJsonArray quotesOut;
    QHash<QString, int> qTally;
    FoldedBodies foldedByPath;
    int harvested = 0;
    int skipped   = 0;

    for (int i = 0; i < prefix.size() && harvested < opts.maxQuotes; ++i) {
        if (i < fence.size() && fence.at(i)) continue;   // specimen
        const QString &line = prefix.at(i);
        // ANTS-4697 — a blank line DELIMITS a block; it can never begin
        // one. `fenceMask` marks the fence DELIMITERS, so the blank line
        // after a closing fence satisfied the fence exemption below and
        // opened a window of its own, which then absorbed the paragraph
        // underneath — and that paragraph's first line opened a second
        // window over the same text. Every quotation in the first
        // paragraph after a fenced block was harvested twice.
        if (line.trimmed().isEmpty()) continue;
        const bool tableRow = MarkdownScan::isTableRow(line);
        const QVector<QPair<int, int>> cells =
            tableRow ? MarkdownScan::tableCellSpans(line) : QVector<QPair<int, int>>{};
        const bool loopLog = tableRow && dcIsLoopLogRow(line, cells);

        // ANTS-4664 — detect the span over the newline-folded block, the
        // same normalisation the MATCHER has applied since ANTS-4386.
        // Detection stayed line-scoped, so a hard-wrapped quotation was
        // never handed to the matcher at all: it entered NO bucket, and a
        // document whose quotations all wrap returned quotes_checked:0 —
        // byte-identical to a document that quotes nothing. This corpus
        // wraps at ~70 columns, so that is most quotations longer than a
        // few words.
        //
        // The window stops at the block — a blank line, a fence, or a
        // table row ends it. That is ANTS-4638's paragraph bound, here for
        // the same reason: an unpaired `"` must not reach across the
        // document and manufacture an enormous quotation. A table row
        // cannot wrap, so it keeps the line-scoped window and the cell
        // arithmetic below (which indexes into `line`) stays valid.
        // Only a block's FIRST line opens a window, and that one window
        // yields every quotation in the block. A window opened on a
        // CONTINUATION line would begin inside the quotation still in
        // progress, pair that quotation's CLOSING delimiter with the next
        // one's OPENING delimiter, and manufacture a span out of the prose
        // between two real quotations. Measured over this repo's 317
        // documents while building this: scanning every line produced 2078
        // quotations against 745 before, and the surplus was full of such
        // fragments; opening one window per block gives the real number.
        if (!tableRow && i > 0 && !dcEndsBlock(prefix, fence, i - 1)) continue;

        // `lineStarts[k]` is the window offset at which line `i + k`
        // begins, so a match resolves back to the line it really starts
        // on — which is what the caller is told and what the attribution
        // rules below are scoped to.
        QVector<int> lineStarts;
        lineStarts.append(0);
        QString window = line;
        if (!tableRow) {
            for (int j = i + 1; j < prefix.size() && !dcEndsBlock(prefix, fence, j); ++j) {
                window += QLatin1Char('\n');
                lineStarts.append(window.size());
                window += prefix.at(j);
            }
        }

        for (const MarkdownScan::QuoteSpan &qs : MarkdownScan::quoteSpans(window)) {
            if (harvested >= opts.maxQuotes) break;
            const QString text = MarkdownScan::foldQuotedText(
                QStringView(window).sliced(qs.open + 1, qs.close - qs.open - 1));
            if (text.size() < opts.quoteMinChars) continue;  // ordinary prose

            // Resolve the match back to its own line before attributing:
            // a quotation three lines into the block is introduced by the
            // text beside IT, not by the block's first line.
            int k = 0;
            while (k + 1 < lineStarts.size()
                   && lineStarts.at(k + 1) <= qs.open)
                ++k;
            const int qLineIdx  = i + k;

            // ANTS-4637 — historical by design. Counted rather than
            // silently dropped: a suppressed quotation that is merely
            // absent cannot be told from one nobody found.
            if (loopLog) { ++skipped; continue; }

            QJsonObject q;
            q[QStringLiteral("line")] = qLineIdx + 1;
            q[QStringLiteral("text")] = text;

            // ANTS-4696 — set when a path-shaped token was found and
            // rejected, so `no_target` can say which one.
            QString rejectedTarget;
            const QStringList cand = dcQuoteCandidates(prefix, fence, line, tableRow, cells,
                                                       int(qs.open), qLineIdx, &rejectedTarget);
            const QString status = dcQuoteVerdict(q, text, cand, rejectedTarget,
                                                  window.left(qs.open), rootCanonical,
                                                  docDirRel, reader, foldedByPath, opts);
            q[QStringLiteral("status")] = status;
            ++qTally[status];
            quotesOut.append(q);
            ++harvested;
        }
    }
    out.insert(QStringLiteral("quotes"), quotesOut);
    QJsonObject qCounts;
    for (const char *k : {"ok", "not_found", "ambiguous", "no_target",
                          "target_unresolved"})
        qCounts[QLatin1String(k)] = qTally.value(QLatin1String(k), 0);
    // ANTS-4637 — `skipped` counts quotations the loop-log rule suppressed.
    // They were never checked, so they are outside the status partition and
    // outside `quotes_checked`; the overlay list says so, exactly as
    // `counts_overlay_keys` does for the citation tally (ANTS-4087).
    qCounts[QStringLiteral("skipped")] = skipped;
    out.insert(QStringLiteral("quote_counts"), qCounts);
    out.insert(QStringLiteral("quote_counts_overlay_keys"),
               QJsonArray{QStringLiteral("skipped")});
    // ANTS-4374 — say what was looked at, so `quotes:[]` cannot read as
    // "every quotation checks out".
    out.insert(QStringLiteral("quotes_checked"), harvested);
    if (harvested >= opts.maxQuotes)
        out.insert(QStringLiteral("quotes_truncated"), true);
}

// ANTS-5296 — opt-in path-token pass. Only words inside single-line code
// spans: unbackticked prose is full of slashes ("and/or", "A/B") and a
// path a document means as one is backticked by this corpus's convention.
// Fenced and doc-examples lines are specimens and carry no spans to judge.
// Existence is a stat, never an open, so the read budget is untouched.
static void dcPathTokenPass(QJsonObject &out, const QString &rootCanonical,
                            const QString &docDirRel, const QStringList &prefix,
                            const QVector<bool> &examples,
                            const QVector<MarkdownScan::CodeSpan> &spans,
                            const Options &opts) {
    QStringList bases{QString()};
    if (!docDirRel.isEmpty()) bases.append(docDirRel);
    auto absOf = [&](const QString &base, const QString &rel) {
        return base.isEmpty() ? rootCanonical + QLatin1Char('/') + rel
                              : rootCanonical + QLatin1Char('/') + base
                                    + QLatin1Char('/') + rel;
    };

    static const QRegularExpression space(QStringLiteral("\\s+"));
    QJsonArray tokensOut;
    int ok = 0, missing = 0, foreign = 0, skipped = 0;
    bool dropped = false;
    int lastLine = -1;
    QStringList seenOnLine;
    for (const MarkdownScan::CodeSpan &sp : spans) {
        if (sp.startLine != sp.endLine) continue;
        const int i = sp.startLine;
        if (i < examples.size() && examples.at(i)) continue;
        const QString &line = prefix.at(i);
        if (i != lastLine) { lastLine = i; seenOnLine.clear(); }
        const bool loopLog = MarkdownScan::isTableRow(line)
                             && dcIsLoopLogRow(line, MarkdownScan::tableCellSpans(line));
        const QStringList words =
            line.mid(sp.startCol, sp.endCol - sp.startCol)
                .split(space, Qt::SkipEmptyParts);
        for (const QString &word : words) {
            const QString tok = dcPathTokenOf(word);
            if (tok.isEmpty() || seenOnLine.contains(tok)) continue;
            seenOnLine.append(tok);
            // A loop-log row names a path as it was then (ANTS-4637).
            if (loopLog) { ++skipped; continue; }

            // The containment qualifier: judged against each base whose
            // copy of the leading segment is a real directory.
            const QString lead = tok.section(QLatin1Char('/'), 0, 0);
            QString found;
            bool judged = false;
            for (const QString &base : bases) {
                if (!QFileInfo(absOf(base, lead)).isDir()) continue;
                judged = true;
                if (QFileInfo::exists(absOf(base, tok))) {
                    found = base.isEmpty() ? tok : base + QLatin1Char('/') + tok;
                    break;
                }
            }
            if (!judged) { ++foreign; continue; }
            if (found.isEmpty()) ++missing; else ++ok;
            if (opts.only == Only::Stale && !found.isEmpty()) continue;
            if (tokensOut.size() >= opts.maxPathTokens) { dropped = true; continue; }
            QJsonObject t{{QStringLiteral("line"), i + 1},
                          {QStringLiteral("token"), tok},
                          {QStringLiteral("status"),
                           found.isEmpty() ? QStringLiteral("missing")
                                           : QStringLiteral("ok")}};
            if (!found.isEmpty()) t[QStringLiteral("path")] = found;
            tokensOut.append(t);
        }
    }
    out.insert(QStringLiteral("path_tokens"), tokensOut);
    // `foreign` and `skipped` were never judged, so they sit outside the
    // status partition and outside `path_tokens_checked`, as `skipped`
    // does in `quote_counts`.
    out.insert(QStringLiteral("path_token_counts"),
               QJsonObject{{QStringLiteral("ok"), ok},
                           {QStringLiteral("missing"), missing},
                           {QStringLiteral("foreign"), foreign},
                           {QStringLiteral("skipped"), skipped}});
    out.insert(QStringLiteral("path_token_counts_overlay_keys"),
               QJsonArray{QStringLiteral("foreign"), QStringLiteral("skipped")});
    out.insert(QStringLiteral("path_tokens_checked"), ok + missing);
    if (dropped) out.insert(QStringLiteral("path_tokens_truncated"), true);
}

// ANTS-4748 — resolve each `path::symbol` to a line, and ONLY where the
// path resolves and the symbol is unique in that file. Everything else is
// added back to the unrecognised count: a false `ok` against an overload or
// a name that has since moved is worse than the silence ANTS-4743 admitted,
// so an unresolvable reference reports as unchecked rather than as a guess.
static void dcResolveSymbolRefs(const QString &rootCanonical, const QVector<SymbolRef> &refs,
                                const Options &opts, QVector<Citation> &citations,
                                int &unrecognised) {
    QHash<QString, QHash<QString, int>> outlineCache;  // absPath → name → line
    for (const SymbolRef &ref : refs) {
        const Target st = resolvePath(rootCanonical, ref.path, opts);
        if (st.kind != Target::Resolved) { ++unrecognised; continue; }
        if (!outlineCache.contains(st.absPath)) {
            QHash<QString, int> byName;
            const QJsonObject ol =
                FileOutline::compute(st.absPath, FileOutline::Mode::Auto, false,
                                     FileOutline::kMaxSymbolsCap);
            for (const auto symbols = ol.value(QStringLiteral("symbols")).toArray();
                 const QJsonValue &v : symbols) {
                const QJsonObject so = v.toObject();
                const QString name   = so.value(QStringLiteral("name")).toString();
                if (name.isEmpty()) continue;
                const int line = so.value(QStringLiteral("line")).toInt();
                // -1 marks a name this file declares more than once. Kept as a
                // value rather than removed, so a second sighting cannot make an
                // ambiguous name look absent — the two are reported the same way
                // here, but conflating them would hide the reason from a later
                // reader of this code.
                const auto put = [&byName](const QString &key, int at) {
                    byName.insert(key, byName.contains(key) ? -1 : at);
                };
                put(name, line);
                // The outline names an out-of-class definition by its QUALIFIED
                // name (`RoadmapDialog::renderCardsHtml`), and the corpus writes
                // the unqualified one. Measured across this project's docs: the
                // qualified form is the majority of the `path::symbol` spans, so
                // without this rung the widening reaches almost none of them.
                // Uniqueness is unchanged — two qualified names sharing a
                // suffix collide onto -1 and are refused, not guessed.
                const QString tail = name.section(QLatin1String("::"), -1);
                if (tail != name && !tail.isEmpty()) put(tail, line);
            }
            outlineCache.insert(st.absPath, byName);
        }
        const int line = outlineCache.value(st.absPath).value(ref.symbol, 0);
        if (line < 1) { ++unrecognised; continue; }
        Citation c;
        c.docLine   = ref.docLine;
        c.docCol    = ref.docCol;
        c.raw       = ref.raw;
        c.path      = ref.path;
        c.startLine = line;
        c.endLine   = line;
        c.symbol    = ref.symbol;
        citations.append(c);
    }
}

// The status of a citation whose file resolved, filling its entry: the cited
// text, and the anchor verdict counted into anchorMissing or uncheckedOk.
// inheritedPastUnresolved: the path came from an antecedent with an unparsed
// token after it.
static QString dcResolvedVerdict(const Citation &cite, const Target &t,
                                 bool inheritedPastUnresolved, bool anchored,
                                 const Anchor &anchor, TargetReader &reader,
                                 const Options &opts, QJsonObject &e,
                                 int &anchorMissing, int &uncheckedOk) {
    e.insert(QStringLiteral("path"), t.relPath);
    const int cited = cite.endLine - cite.startLine + 1;
    // Not `emit` — that is a Qt keyword macro, and it expands to nothing.
    const int shown = qMin(opts.maxRangeLines, cited);
    const QStringList checks = opts.expectations.value(cite.docLine);
    const TargetReader::Result rr = reader.read(t.absPath, cite.startLine,
        anchored ? cited : shown, shown, cite.endLine, checks);
    if (!rr.ok) {
        return QStringLiteral("read_error");
    }
    e.insert(QStringLiteral("file_lines"), rr.fileLines);
    if (cite.startLine > rr.fileLines) {
        // ANTS-3801 — an INHERITED path is only trustworthy if nothing
        // failed to resolve between the antecedent and here. When
        // something did, this range check is being run against a file
        // the document never named at this point, and out_of_range
        // would be fabricated: DOOM Ants saw `pathtrace.comp:1080` then
        // `:1209` both reported against an unrelated 179-line header,
        // seven such entries in one run.
        //
        // Reported `unresolved` rather than suppressed silently — the
        // citation genuinely cannot be checked, and saying so is the
        // honest answer where a bare omission would read as a pass.
        // Narrow on purpose: only out_of_range is affected, and only on
        // an inherited path, so INV-7's "an unparsed token does not
        // break the chain" is untouched — a continuation that still
        // reads inside its inherited file keeps its `ok`.
        if (inheritedPastUnresolved) {
            e.insert(QStringLiteral("unresolved_antecedent"), true);
            e.remove(QStringLiteral("path"));
            e.remove(QStringLiteral("file_lines"));
            return QStringLiteral("unresolved");
        }
        // Only start_line decides this, and an empty target needs no
        // special case: file_lines is 0, so line 1 is already past it.
        return QStringLiteral("out_of_range");
    }
    // The response carries the emitted PREFIX, never the wider slice the
    // anchor search read — `text`, `text_clipped` and `text_escaped` all
    // keep ANTS-3636's semantics, and `range_truncated` below is derived
    // from the citation's own line numbers, so it would not catch a leak.
    if (!checks.isEmpty()) e["expect_found"] = rr.expected;
    QJsonArray text;
    bool escaped = false;
    for (int i = 0; i < rr.lines.size() && i < shown; ++i) {
        text.append(rr.lines.at(i));
        escaped = escaped || needsEscaping(rr.lines.at(i));
    }
    e.insert(QStringLiteral("text"), text);
    if (anchored) {
        bool found = false;
        for (const QString &l : rr.lines)
            if ((found = containsIdentifier(l, anchor.needle))) break;
        e.insert(QStringLiteral("anchor_symbol"), anchor.symbol);
        e.insert(QStringLiteral("anchor_found"), found);
        if (!found) ++anchorMissing;
    } else {
        ++uncheckedOk;
    }
    if (cite.endLine > rr.fileLines) e.insert(QStringLiteral("end_clamped"), true);
    if (qMin(cite.endLine, rr.fileLines) - cite.startLine + 1 > opts.maxRangeLines)
        e.insert(QStringLiteral("range_truncated"), true);
    if (rr.clipped) e.insert(QStringLiteral("text_clipped"), true);
    if (escaped) e.insert(QStringLiteral("text_escaped"), true);
    return QStringLiteral("ok");
}

static bool isStale(const QJsonObject &entry) {
    return !neverClearable(entry)
           && (entry["status"] != "ok" || !entry["anchor_found"].toBool(true)
               || !entry["expect_found"].toBool(true));
}

// Filter, then page, then fill until a cap binds — that order is what makes
// next_offset == offset + returned correct and every entry reachable.
// scanTruncated: a scan-level cap bound before this page was cut.
static void dcPageCitations(QJsonObject &out, const QVector<QJsonObject> &entries,
                            const Options &opts, bool scanTruncated) {
    QVector<QJsonObject> filtered;
    for (const QJsonObject &e : entries)
        if (opts.only == Only::All || isStale(e)) filtered.append(e);

    // The budget is what is left after everything that is never trimmed —
    // unparsed[] above all, which max_bytes must not touch, and the blocks
    // the quotation and path-token passes have already written into `out`.
    const qint64 baseBytes = QJsonDocument(out).toJson(QJsonDocument::Compact).size();
    const qint64 budget    = qMax<qint64>(0, opts.maxBytes - baseBytes);
    QJsonArray page;
    qint64     used         = 0;
    bool       capTruncated = false;
    for (int i = opts.offset; i < filtered.size(); ++i) {
        if (page.size() >= opts.maxCitations) { capTruncated = true; break; }
        const qint64 sz = QJsonDocument(filtered.at(i)).toJson(QJsonDocument::Compact).size();
        // INV-35: one entry always ships. A paging caller that receives zero
        // entries with next_offset == offset loops forever, so max_bytes is a
        // soft ceiling with one bounded overshoot.
        if (!page.isEmpty() && used + sz > budget) { capTruncated = true; break; }
        used += sz;
        page.append(filtered.at(i));
    }

    out.insert(QStringLiteral("citations"), page);
    out.insert(QStringLiteral("returned"), page.size());
    // Emitted exactly when a RESUMABLE cap dropped trailing entries. A
    // scan-level cap that also bound does not suppress it: those entries were
    // found, and stranding them is the silent shortening this verb forbids.
    if (capTruncated) out.insert(QStringLiteral("next_offset"), opts.offset + page.size());
    out.insert(QStringLiteral("truncated"), capTruncated || scanTruncated);
}

bool neverClearable(const QJsonObject &citation) {
    return citation.value(QStringLiteral("status")).toString() == QLatin1String("foreign_path")
        || citation.value(QStringLiteral("loop_log_row")).toBool();
}

static constexpr const char *kStatuses[] = {
    "ok", "missing_file", "foreign_path", "out_of_range", "read_error", "ambiguous", "unresolved"};

static QString digestPath(QString path) {
    for (QChar &c : path)
        if (c.category() == QChar::Other_Control) c = '?';
    return SecretRedact::scrub(path).text;
}

struct Digest {
    QJsonArray stale;
    qint64 total = 0;
    qint64 count = 0;
    QHash<QString, qint64> counts;
    bool truncated = false;
};

static QJsonObject checkFile(const QString &rootCanonical, const QString &docAbsPath,
                             const Options &opts, Digest *summary) {
    QStringList lines;
    const QFileInfo docInfo(docAbsPath);
    // Callers pass a file: docCitationsValidate refuses a missing one, and
    // doc_lint passes only documents it enumerated. One deleted since then
    // refuses, so doc_lint reports check_failed rather than a clean check
    // (ANTS-3636 INV-47). Another path that is not a file reads as empty.
    if (opts.docText) {
        lines = splitLines(*opts.docText);   // ANTS-5294 — never opened
    } else if (!docInfo.exists()) {
        return mcp::refusal(QStringLiteral("read_failed"),
            QStringLiteral("doc_citations: %1 does not exist").arg(docAbsPath));
    } else if (docInfo.isFile()) {
        QFile f(docAbsPath);
        if (!f.open(QIODevice::ReadOnly)) return mcp::refusal(QStringLiteral("read_failed"),
            QStringLiteral("doc_citations: cannot open %1").arg(docAbsPath));
        QString text;
        if (!decodeChecked(f.readAll(), &text)) {
            if (summary) return {{"ok", false}, {"code", "invalid_utf8"}};
            return mcp::refusal(QStringLiteral("read_failed"),
                QStringLiteral("doc_citations: %1 is not valid UTF-8").arg(docAbsPath));
        }
        lines = splitLines(text);
    }

    const int docLines = lines.size();
    const int scanned  = qBound(0, opts.maxDocLines, docLines);
    const QStringList prefix = lines.mid(0, scanned);

    const ScanResult    sc    = scan(prefix, opts);
    const QVector<bool> fence = MarkdownScan::fenceMask(prefix);
    const QVector<MarkdownScan::CodeSpan> spans = MarkdownScan::codeSpans(prefix, fence);
    // ANTS-3659 § 2.4 — the example regions again, for the antecedent reset.
    // A second computation, like the fence mask above: scan() owns the
    // unterminated sentinel, so the out-param is nullptr here.
    const QVector<bool> examples = MarkdownScan::exampleMask(prefix, fence);

    QVector<Citation> citations   = sc.citations;
    int               unrecognised = sc.unrecognisedCandidates;
    dcResolveSymbolRefs(rootCanonical, sc.symbolRefs, opts, citations, unrecognised);
    std::stable_sort(citations.begin(), citations.end(), ByDocPosition{});

    TargetReader           reader(opts);
    QVector<QJsonObject>   entries;
    QVector<Unparsed> unparsedRows;
    QHash<QString, int>    tally;
    Antecedent             ante;
    int                    lineCursor = 0;
    int                    spanCursor  = 0;
    // The two overlays on the ok subset (ANTS-3654 § 2): a needle that was
    // looked for and not found, and an ok citation with no anchor to judge it by.
    int anchorMissing = 0;
    int uncheckedOk   = 0;
    // ANTS-4918 INV-49 — citations on a loop-log row, of any status. An overlay,
    // not a status: each is also counted under its own status.
    int loopLogRows   = 0;

    const QString doc = summary ? digestPath(relativeTo(rootCanonical, docAbsPath)) : QString();
    auto unmatched = opts.expectations;
    for (const Citation &cite : std::as_const(citations)) {
        // A fence is a context break, not merely skipped text: a `:45` after a
        // code sample far more likely discusses that sample, and a visible
        // `unresolved` beats a silent mis-attribution. ANTS-3659 — an example
        // region is the same kind of break, so ANY masked line resets: without
        // it a continuation after the region inherits a real path across an
        // illustration and reports `ok` against a file the author never named.
        // ANTS-4923 INV-51 — a paragraph break resets it too: a line empty after
        // trimming, or an ATX heading line. Across one, the nearest earlier path
        // was measured to be the wrong file far more often than the right one
        // (213 of 656 continuations in docs/ crossed a break; every one sampled
        // was misattributed), and a visible `unresolved` beats a confident
        // status about a file the continuation never named.
        for (; lineCursor < cite.docLine && lineCursor < fence.size(); ++lineCursor) {
            if (fence.at(lineCursor) || examples.value(lineCursor)) {
                ante = Antecedent{};
                continue;
            }
            const QString &line = prefix.at(lineCursor);
            if (line.trimmed().isEmpty() || MarkdownScan::atxHeading(line).level > 0)
                ante = Antecedent{};
        }

        Target t;
        bool   inherited = false;
        if (cite.continuation) {
            if (!ante.valid) {
                t.kind = Target::ReportedUnresolved;
            } else if (ante.ambiguous) {
                t.kind       = Target::Ambiguous;
                t.candidates = ante.candidates;
                inherited    = true;
            } else if (ante.foreign) {
                // ANTS-4918 INV-50 — statting another repository's path here
                // would re-derive missing_file, the never-clearable finding
                // ANTS-4085 removed. Inherit the status and read nothing.
                t.kind    = Target::ForeignPath;
                t.relPath = ante.relPath;
                inherited = true;
            } else {
                // Only the resolved PATH is inherited — the continuation runs the
                // read step itself and takes its own status, so the two entries
                // can never disagree about which file is meant.
                t         = statAndGate(rootCanonical, ante.relPath, opts);
                inherited = true;
            }
        } else {
            t = resolvePath(rootCanonical, cite.path, opts);
        }

        if (t.kind == Target::OutOfRoot || t.kind == Target::UnparsedUnresolvable) {
            Unparsed u;
            u.docLine    = cite.docLine;
            u.docCol     = cite.docCol;
            u.raw        = cite.raw.left(opts.maxRawChars);
            u.rawClipped = cite.raw.size() > opts.maxRawChars;
            u.reason     = t.kind == Target::OutOfRoot ? QStringLiteral("out_of_root")
                                                       : QStringLiteral("unresolvable");
            unparsedRows.append(u);
            // ANTS-3801 — the antecedent is NOT cleared here, and that is
            // deliberate: INV-7 requires an unparsed token between an
            // antecedent and a continuation to leave the chain intact, because
            // the common case is prose noise (a version like `6.2:9`) rather
            // than a real citation. Clearing it here breaks that invariant —
            // measured, this exact edit reddened
            // DocCitations.Inv7ContinuationInheritsPathOnly.
            //
            // What IS recorded is that something failed to resolve since the
            // antecedent was set, which is what makes a later inherited
            // out_of_range untrustworthy (see the suppression below).
            ante.unresolvedSince = true;
            continue;
        }

        // Decided doc-side, before the read, because it is what tells the read
        // how wide to go. Evaluated only where it can be reported: a status that
        // emits no text emits no verdict either.
        Anchor     anchor;
        const bool anchored = anchorFor(cite, prefix, spans, opts, spanCursor, anchor);

        QJsonObject e{{QStringLiteral("doc_line"), cite.docLine},
                      {QStringLiteral("raw"), cite.raw},
                      {QStringLiteral("start_line"), cite.startLine},
                      {QStringLiteral("end_line"), cite.endLine}};
        if (opts.expectations.contains(cite.docLine)) {
            unmatched.remove(cite.docLine);
            e["expect_found"] = false;
        }
        if (cite.approximate) e.insert(QStringLiteral("approximate"), true);
        // ANTS-4918 INV-49 — a citation on a Cold-eyes loop-log row records what a
        // review pass found, and a landed row is never edited, so it is reported
        // and counted but cannot be fixed. Same row test as the quotation pass
        // (ANTS-4637).
        if (cite.docLine >= 1 && cite.docLine <= prefix.size()) {
            const QString &srcLine = prefix.at(cite.docLine - 1);
            if (MarkdownScan::isTableRow(srcLine) && dcIsLoopLogRow(srcLine, MarkdownScan::tableCellSpans(srcLine))) {
                e.insert(QStringLiteral("loop_log_row"), true);
                ++loopLogRows;
            }
        }
        if (cite.partial) e.insert(QStringLiteral("partial"), true);
        if (inherited) e.insert(QStringLiteral("inherited_path"), true);

        QString status;
        switch (t.kind) {
        case Target::ReportedUnresolved:
            status = QStringLiteral("unresolved");
            break;
        case Target::Ambiguous: {
            status = QStringLiteral("ambiguous");
            dcEmitCandidates(e, t.candidates, opts.maxCandidates);
            break;
        }
        case Target::MissingFile:
            status = QStringLiteral("missing_file");
            e.insert(QStringLiteral("path"), t.relPath);
            break;
        case Target::ForeignPath:
            // ANTS-4085 — distinct from missing_file so `only:"stale"` can
            // exclude it. Not silent: the row is still reported, because a
            // caller may genuinely want to know a document cites elsewhere.
            status = QStringLiteral("foreign_path");
            e.insert(QStringLiteral("path"), t.relPath);
            break;
        case Target::OutOfRoot:
        case Target::UnparsedUnresolvable:
            break;  // never reached: both went to unparsedRows above
        case Target::Resolved:
            status = dcResolvedVerdict(cite, t, inherited && ante.unresolvedSince, anchored,
                                       anchor, reader, opts, e, anchorMissing, uncheckedOk);
            break;
        }

        // ANTS-4748 — a looked-up line is not an authored one, and a reader
        // judging the citation needs to know which it has.
        if (!cite.symbol.isEmpty()) {
            e.insert(QStringLiteral("resolved_via"), QStringLiteral("symbol"));
            e.insert(QStringLiteral("symbol"), cite.symbol);
        }
        e.insert(QStringLiteral("status"), status);
        if (summary) {
            ++summary->count;
            ++summary->counts[status];
            const bool stale = isStale(e);
            if (stale) ++summary->total;
            if (stale && summary->stale.size() < opts.maxCitations) {
                summary->stale.append(QJsonObject{
                    {"doc", doc}, {"doc_line", cite.docLine},
                    {"raw", SecretRedact::scrub(cite.raw).text.left(opts.maxRawChars)},
                    {"reason", status == "ok" ? QStringLiteral("anchor_missing") : status}});
            }
        } else {
            ++tally[status];
            entries.append(e);
        }

        if (t.kind != Target::ReportedUnresolved) {
            ante.valid     = true;
            ante.ambiguous = (t.kind == Target::Ambiguous);
            ante.foreign   = (t.kind == Target::ForeignPath);
            ante.relPath   = t.relPath;
            ante.candidates = t.candidates;
            // ANTS-3801 — a fresh antecedent starts clean. Only a NON-inherited
            // citation may clear the flag: a continuation re-setting it here
            // carries the same inherited path, so the doubt travels with it.
            if (!cite.continuation)
                ante.unresolvedSince = false;
        }
    }

    if (summary) {
        summary->truncated |= scanned < docLines || reader.budgetHit();
        return {{"ok", true}};
    }

    unparsedRows += sc.unparsed;
    std::stable_sort(unparsedRows.begin(), unparsedRows.end(), ByDocPosition{});

    QJsonObject counts;
    // ANTS-4085 — `foreign_path` is a status like the others and is counted
    // like the others, so the map still partitions the rows. It is only the
    // STALE predicate that treats it as not-a-defect.
    for (const char *k : kStatuses)
        counts.insert(QLatin1String(k), tally.value(QString::fromLatin1(k)));
    // Overlays on the ok subset, not statuses (ANTS-3654 § 2). `anchor_missing`
    // counts a needle that was searched for and not found — a citation with no
    // anchor at all is `unchecked`, not missing. The two plus the
    // anchored-and-found remainder partition counts.ok, and both stay whole-doc
    // so only:"stale" never moves them.
    counts.insert(QStringLiteral("anchor_missing"), anchorMissing);
    counts.insert(QStringLiteral("unchecked"), uncheckedOk);
    counts.insert(QStringLiteral("unparsed"), unparsedRows.size());
    counts.insert(QStringLiteral("loop_log_row"), loopLogRows);   // ANTS-4918 INV-49
    // ANTS-4087 — name the non-status keys IN THE REPLY. The model above is
    // right and specified (ANTS-3636 § 4), but nothing in the response said
    // which keys are statuses, so `counts` read as one map that ought to sum to
    // `count` and did not: 2 citations answering {ok:2, unchecked:2} looked like
    // a half-verified pass of a document that had in fact verified cleanly.
    // Reported by AI Prompts. A list rather than a reshuffle because the overlay
    // relationship (counts.ok == anchored-and-found + anchor_missing +
    // unchecked) is itself a specified, tested contract — what was missing was
    // the means to assert the partition without reading the spec first.
    static const QStringList kOverlayKeys{QStringLiteral("anchor_missing"),
                                          QStringLiteral("unchecked"),
                                          QStringLiteral("unparsed"),
                                          QStringLiteral("loop_log_row")};

    QJsonArray unparsedOut;
    for (int i = 0; i < unparsedRows.size() && i < opts.maxUnparsed; ++i) {
        const Unparsed &u = unparsedRows.at(i);
        QJsonObject o{{QStringLiteral("doc_line"), u.docLine},
                      {QStringLiteral("raw"), u.raw},
                      {QStringLiteral("reason"), u.reason}};
        if (u.rawClipped) o.insert(QStringLiteral("raw_clipped"), true);
        unparsedOut.append(o);
    }

    QJsonObject out{
        {QStringLiteral("ok"), true},
        {QStringLiteral("path"), relativeTo(rootCanonical, docAbsPath)},
        {QStringLiteral("doc_lines"), docLines},
        {QStringLiteral("scanned_lines"), scanned},
        {QStringLiteral("only"), opts.only == Only::Stale ? QStringLiteral("stale")
                                                          : QStringLiteral("all")},
        {QStringLiteral("offset"), opts.offset},
        {QStringLiteral("count"), entries.size()},
        {QStringLiteral("counts"), counts},
        {QStringLiteral("counts_overlay_keys"),
         QJsonArray::fromStringList(kOverlayKeys)},
        {QStringLiteral("unparsed"), unparsedOut},
        {QStringLiteral("unparsed_total"), unparsedRows.size()},
        {QStringLiteral("basename_index_size"), opts.basenameIndex.size()},
        // ANTS-4743 — say what this verb can SEE, on every reply. An absent
        // list is indistinguishable from a build that recognises everything.
        {QStringLiteral("forms_recognised"),
         QJsonArray{QStringLiteral("path:line"),
                    QStringLiteral("path:startLine-endLine"),
                    QStringLiteral(":line (continuation)"),
                    QStringLiteral("`path::symbol` (unique in that file)")}}};
    // The zero that needs explaining. Emitted only when the document produced
    // no citations AND something in it read like one: on a document that
    // genuinely cites nothing, the pair would be noise.
    if (entries.isEmpty() && unrecognised > 0) {
        out.insert(QStringLiteral("unrecognised_candidates"), unrecognised);
        out.insert(QStringLiteral("citations_hint"), QStringLiteral(
            "count:0 here is SILENT about this document, not clean about it. "
            "%1 code span(s) read as a source citation this run could not "
            "check — `Class::method()`, a bare backticked path, or a "
            "`path::symbol` whose file did not resolve or whose symbol is not "
            "unique in it (an overload, or a name that has moved). "
            "`unparsed` is empty because nothing was rejected: these were "
            "never recognised as citations. Do not record this run as a "
            "citation check that passed.").arg(unrecognised));
    }
    if (opts.basenameIndexTruncated)
        out.insert(QStringLiteral("basename_index_truncated"), true);

    // ANTS-4639 (1) — the scanned document's own directory, project-relative.
    // `relativeTo` hands the absolute path back untouched when it is not
    // under the root, which is the one case the sibling rung must not fire on.
    // Shared by the quotation and path-token passes.
    QString docDirRel = relativeTo(rootCanonical, docInfo.path());
    if (docDirRel == docInfo.path()) docDirRel.clear();

    if (!opts.expectations.isEmpty()) {
        QJsonArray absent;
        for (auto it = unmatched.cbegin(); it != unmatched.cend(); ++it)
            for (int i = 0; i < it.value().size(); ++i) absent.append(it.key());
        out["expect_unmatched"] = absent;
    }
    if (opts.quotes)
        dcQuotationPass(out, rootCanonical, docDirRel, prefix, fence, reader, opts);

    if (opts.paths)
        dcPathTokenPass(out, rootCanonical, docDirRel, prefix, examples, spans, opts);
    if (reader.budgetHit()) out.insert(QStringLiteral("read_budget_exhausted"), true);
    if (sc.unterminatedFence >= 0)
        out.insert(QStringLiteral("unterminated_fence"), sc.unterminatedFence);
    if (sc.unterminatedExamples >= 0)
        out.insert(QStringLiteral("unterminated_examples"), sc.unterminatedExamples);
    if (sc.examplesSuppressed > 0)
        out.insert(QStringLiteral("examples_suppressed"), sc.examplesSuppressed);

    dcPageCitations(out, entries, opts,
                    scanned < docLines || unparsedRows.size() > opts.maxUnparsed);
    return out;
}

QJsonObject check(const QString &rootCanonical, const QString &docAbsPath, const Options &opts) {
    return checkFile(rootCanonical, docAbsPath, opts, nullptr);
}

QJsonObject digest(const QString &rootCanonical, const QStringList &docs, Options opts) {
    opts.maxRangeLines = 0;
    Digest summary;
    QJsonArray skipped;
    int checked = 0;
    for (const QString &doc : docs) {
        const QString abs = QDir(rootCanonical).filePath(doc);
        const QFileInfo file(abs);
        QString reason;
        if (!PathValidation::isInsideProject(rootCanonical, abs) || !file.isFile())
            reason = QStringLiteral("read_failed");
        else if (file.size() > opts.maxDocBytes)
            reason = QStringLiteral("too_large");
        else {
            const auto result = checkFile(rootCanonical, abs, opts, &summary);
            if (result["ok"].toBool()) {
                ++checked;
                continue;
            }
            reason = result["code"].toString();
        }
        if (skipped.size() < opts.maxCitations)
            skipped.append(QJsonObject{{"path", digestPath(doc)}, {"reason", reason}});
    }
    QJsonObject counts;
    for (const char *key : kStatuses)
        counts[QLatin1String(key)] = summary.counts.value(QString::fromLatin1(key));
    return {{"ok", true}, {"checked_docs", checked}, {"skipped_docs", docs.size() - checked},
            {"skipped", skipped}, {"count", summary.count}, {"counts", counts}, {"stale", summary.stale},
            {"total", summary.total}, {"truncated", summary.truncated || checked < docs.size()
                                                    || summary.total > summary.stale.size()}};
}

}  // namespace DocCitations
