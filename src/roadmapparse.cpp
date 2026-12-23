// ANTS-3764 — see roadmapparse.h for why this lives in ants_roadmapparse_lib.
// The bodies below began as a move from src/roadmapdialog.cpp; later ANTS
// changes have edited them since. idTokenPattern() and detectRoadmapFormat()
// sit outside the anonymous namespace because the header declares them
// (ANTS-1784 shares the first with roadmapdialog.cpp's CHANGELOG scanner), as
// do extractBoldId() and splitOnEmDash(), which the roadmap_log write path calls.

#include "roadmapparse.h"
#include "utf8cut.h"

#include <QHash>

#include "roadmapindex.h"      // ANTS-1287 — canonical heading/slug helpers
#include "markdownscan.h"     // ANTS-4504 — CommonMark inline-code-span boundaries

#include <QByteArray>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <QStringView>

#include <algorithm>
#include <utility>


// ANTS-1287: headingLevel + slugifyHeading + uniqueSlug live in RoadmapIndex.
// File-scope using-declarations preserve the unqualified call surface the
// moved bodies were written against. See docs/specs/ANTS-1287-roadmap-query-indexed-parser-cache.md § 7.
using RoadmapIndex::headingLevel;
using RoadmapIndex::uniqueSlug;
using RoadmapIndex::isSectionLevel;

namespace RoadmapParse {

// 64-bit FNV-1a hash of the normalised headline. See
// docs/specs/ANTS-1428-adapter-mode-non-ants-roadmap.md § Synthetic-ID fallback.
quint64 fnv1a64(const QString &normalised) {
    constexpr quint64 kFnvOffsetBasis = 0xcbf29ce484222325ULL;
    constexpr quint64 kFnvPrime       = 0x100000001b3ULL;
    quint64 h = kFnvOffsetBasis;
    const QByteArray bytes = normalised.toUtf8();
    for (char c : bytes) {
        h ^= static_cast<quint64>(static_cast<unsigned char>(c));
        h *= kFnvPrime;
    }
    return h;
}

// Lowercase, collapse whitespace, drop trailing punctuation.
QString normaliseHeadline(const QString &raw) {
    // ANTS-4780 — const so the range-for below takes the const begin().
    // toLower() returns a copy SHARING with `raw` when the text is already
    // lowercase, in which case a non-const loop deep-copies it per bullet.
    const QString s = raw.toLower();
    QString out;
    out.reserve(s.size());
    bool prevSpace = false;
    for (QChar c : s) {
        if (c.isSpace()) {
            if (!out.isEmpty() && !prevSpace) out.append(QLatin1Char(' '));
            prevSpace = true;
        } else {
            out.append(c);
            prevSpace = false;
        }
    }
    while (!out.isEmpty()) {
        const QChar c = out.back();
        if (c == QLatin1Char('.') || c == QLatin1Char(',') ||
            c == QLatin1Char(';') || c == QLatin1Char(':') ||
            c == QLatin1Char('!') || c == QLatin1Char('?') ||
            c == QLatin1Char(' ')) {
            out.chop(1);
        } else {
            break;
        }
    }
    return out;
}

namespace {

// Encode the low N base36 chars of a 64-bit value. Returns 10
// chars by default (sufficient distribution per spec collision
// math).
QString base36Lower(quint64 v, int n = 10) {
    QString out;
    out.reserve(n);
    static const char kChars[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    if (v == 0) {
        out.append(QLatin1Char('0'));
    } else {
        // A 64-bit value has at most 13 base-36 digits, so at the default n
        // this bound never stops the loop; right(n) below does the cutting.
        while (v != 0 && out.size() < n + 6) {
            out.prepend(QLatin1Char(kChars[v % 36]));
            v /= 36;
        }
    }
    while (out.size() < n) out.prepend(QLatin1Char('0'));
    if (out.size() > n) out = out.right(n);
    return out;
}

}  // namespace

// ANTS-1438 — widened to match multi-token bold prefixes
// (`**FW W5 (cont.)**`, `**Audit/FW X2**`, `**Terrain System**`)
// in addition to the original single-token ants shape (`**Sh4.**`,
// `**VEST-0042.**`). Trailing period inside the bold is stripped
// so `**Sh4**` and `**Sh4.**` both yield "Sh4". Capped at 80 chars
// to avoid swallowing the whole headline on a pathological
// `**all text is bold**` bullet. Non-greedy match (`.{1,80}?`)
// stops at the FIRST closing `**`, not the last.
bool extractBoldId(const QString &lineHead, QString *id) {
    static const QRegularExpression rx(QStringLiteral(
        "^\\*\\*(.{1,80}?)\\*\\*"));
    // The pattern's own anchor, tested without a regex call: an ants-v1 head
    // starts `[id]`, so nearly every store-read bullet fails here (ANTS-6163).
    if (!lineHead.startsWith(QLatin1String("**")))
        return false;
    const auto m = rx.match(lineHead);
    if (!m.hasMatch()) return false;
    QString captured = m.captured(1);
    if (captured.endsWith(QLatin1Char('.'))) captured.chop(1);
    captured = captured.trimmed();
    if (captured.isEmpty()) return false;
    if (id) *id = std::move(captured);
    return true;
}

namespace {

// ANTS-1811 — truncate to maxChars + "…" without splitting a UTF-16 surrogate
// pair. A headline whose maxChars boundary lands on the high half of an emoji
// (common — headlines carry status/theme emoji) would otherwise emit a lone
// surrogate that the card renderer shows as U+FFFD / a broken glyph.
static void truncateEllipsis(QString &s, int maxChars) {
    if (s.size() <= maxChars) return;
    s.truncate(Utf16Cut::prefixLength(s, maxChars));
    s.append(QStringLiteral("…"));
}

// ANTS-2075 — store both the untruncated headline (for locator use:
// roadmap_log's headline locator hashes the FULL disk headline, so a
// caller handed only the display-capped headline can't re-target a long
// narrator bullet) and the display-capped headline. Single source of
// truth for the truncate-then-assign pattern repeated at every headline
// site in the parser.
// ANTS-3808 § 2.1 — `headlineEnd` is set HERE and not at the call sites, so a
// fifth headline site cannot be added without deciding what the render will
// reconstruct. It is an offset into `rec.body`, never a re-match of the stored
// headline: the reader NORMALISES what it stores (the GFM prose fallback
// removes `**` markers and strips a trailing caret anchor), so on exactly those
// bullets the headline is not a substring of the line it came from and a text
// match would silently strip nothing.
static void assignHeadline(BulletRecord &rec, QString h, int headlineEnd) {
    rec.headlineFull = h;
    truncateEllipsis(h, kHeadlineDisplayCap);  // ANTS-1811 — surrogate-safe
    rec.headline = std::move(h);
    rec.headlineEnd = headlineEnd;
}

// ANTS-3808 § 2.1 — the offset the migration strips, or -1 for "strip nothing".
// `end` is one past the text this parse consumed for the head line; it is only
// a PREFIX of the body when nothing but the leading `[id]` token and whitespace
// precedes `start`. A native bullet whose bold span sits mid-prose
// (`- ✅ fixed the **thing**.`) leaves that prose unconsumed, so stripping to
// `end` would DELETE it — INV-5 forbids losing text, and the render re-emitting
// the headline a second time is the lesser outcome.
//
// This guard is BEYOND § 2.1's table, which assumes the consumed span is always
// a prefix. Measured against this project's own ROADMAP.md on 2026-08-04 it
// fires on ZERO bullets — every apparent mid-prose bold there is a soft-wrapped
// headline whose closing `**` sits on the next line (ANTS-1561), which rxBold's
// DotMatchesEverythingOption matches as one head-anchored span. So it costs no
// duplication today and exists to keep the lossy case unreachable.
static int headlinePrefixEnd(const QString &body, int start, int end) {
    QStringView lead = QStringView(body).left(start).trimmed();
    if (lead.startsWith(QLatin1Char('['))) {
        const qsizetype close = lead.indexOf(QLatin1Char(']'));
        if (close >= 0) lead = lead.sliced(close + 1).trimmed();
    }
    return lead.isEmpty() ? end : -1;
}

// The end of `body`'s first line — the whole head line, for the branches that
// consume it entirely (the GFM em-dash split and the GFM prose fallback).
static int firstLineEnd(const QString &body) {
    const int nl = int(body.indexOf(QLatin1Char('\n')));
    return nl < 0 ? int(body.size()) : nl;
}

}  // namespace

// ANTS-1438 — split `head` on the first em-dash separator (` — `,
// preferred; ` -- ` accepted as the fallback for projects that
// haven't typographic-em-dashed). Returns the trimmed
// post-separator text on match, empty QString otherwise. Whitespace
// brackets the separator so mid-word hits (e.g. `re-render`) don't
// match.
QString splitOnEmDash(const QString &head) {
    static const QString sep1 = QString::fromUtf8(" \xE2\x80\x94 ");  // " — "
    int idx = head.indexOf(sep1);
    int sepLen = sep1.size();
    if (idx < 0) {
        const QString sep2 = QStringLiteral(" -- ");
        idx = head.indexOf(sep2);
        sepLen = sep2.size();
    }
    // ANTS-1785 — dropped the ` - ` (space-hyphen-space) fallback. It is
    // too ambiguous to be a reliable label/headline separator: a bold-ID
    // label or headline containing hyphenated prose (`**FW - W5** - …`,
    // `add X - and Y`) made indexOf split at the wrong hyphen and
    // truncate the headline. With only the em-dash and ` -- ` separators
    // (both unambiguous), an ambiguous ` - ` bullet now falls through to
    // the rxBold headline extractor at the caller instead of mis-splitting.
    if (idx < 0) return QString();
    return head.mid(idx + sepLen).trimmed();
}

namespace {

// The caret-anchor grammar (`^vest-0042` at line end, with the whitespace
// around it), stated once. Group 1 is the anchor body.
const QRegularExpression &caretAnchorAtEnd() {
    static const QRegularExpression rx(QStringLiteral(
        "\\s*\\^([a-z0-9_-]+)\\s*$"));
    return rx;
}

}  // namespace

QString extractCaretAnchor(const QString &line) {
    const auto m = caretAnchorAtEnd().match(line);
    if (!m.hasMatch()) return QString();
    return m.captured(1);
}

namespace {

// `(COMPLETE)` / `(DONE)` heading-completion marker. Whole-word,
// case-insensitive. Returns true on match.
bool headingIsComplete(const QString &heading) {
    static const QRegularExpression rx(
        QStringLiteral("\\b(complete|done)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    return rx.match(heading).hasMatch();
}

// Map a GFM checkbox char to the ants status emoji.
QString gfmStatusFromCheckbox(QChar ch) {
    if (ch == QLatin1Char('x') || ch == QLatin1Char('X'))
        return QString::fromUtf8(kEmojiDone);
    return QString::fromUtf8(kEmojiPlanned);
}

// Try to strip an inline status emoji prefix from the head; on
// match, updates `status` and returns true. The prefix wins over
// the checkbox state per spec INV-4.
bool stripInlineEmoji(QString &head, QString &status) {
    static const QStringList kGlyphs = statusGlyphs();
    for (const QString &g : kGlyphs) {
        if (!head.startsWith(g))
            continue;
        status = g;
        head.remove(0, g.size());
        while (!head.isEmpty() && head.front().isSpace()) head.remove(0, 1);
        return true;
    }
    return false;
}


// ANTS-3808 § 2.2 — the trailer matchers. They were `static const` inside
// parseBullets() and reachable from nowhere; trailerValuesIn() needs the same
// objects, so they move out behind accessors and are SHARED, not copied.
// Function-local statics rather than namespace-scope globals, following this
// project's own precedent for a shared compiled pattern (rxCommitSha() in
// remotecontrol.cpp) — construction stays lazy and ordered.
//
// Each pattern's comment moved with it; later ANTS changes added more.

// Un-anchored (ANTS-4065 § 2.2): bullets write the field inline
// (`… not in this fold. Kind: doc-fix.`). Because it is un-anchored:
//
//   - a key inside backticks declares nothing (ANTS-3722): the bullet quotes
//     the label rather than declaring it. PCRE2 lookbehinds are fixed-length,
//     so the guard is spelled once per offset the label can sit at;
//   - it is case-sensitive, or prose ("…changed the kind: of work…") would
//     declare. A hand-typed `kind:` does not parse (INV-9);
//   - the bold spelling `**Kind:**` parses like the plain one (ANTS-4077);
//   - a key followed by a second colon declares nothing (ANTS-4608), so a C++
//     scope such as `Kind::` is not read as a trailer. Every trailer pattern
//     below carries this `(?!:)`.
//
// The value runs to the first period or the end of the line.
const QRegularExpression &rxKind() {
    static const QRegularExpression rx(
        QStringLiteral("(?<!`)(?<!`\\*)(?<!`\\*\\*)"
                       "(?:\\*\\*)?Kind:(?!:)(?:\\*\\*)?\\s*([^\\.\\n]+?)\\s*[\\.\\n]"),
        QRegularExpression::MultilineOption);
    return rx;
}
// Un-anchored (ANTS-2058), with rxKind()'s backtick guard, case sensitivity,
// bold spelling and second-colon rule. A following declaration on the same
// line ends the value (see the extraction site).
//
// The capture runs to end-of-line and the extraction site ends the value at its
// SENTENCE stop, before splitTrailerList() sees it (ANTS-4597): the first
// period in a lane list is often a dot inside a filename.
const QRegularExpression &rxLanes() {
    static const QRegularExpression rx(
        QStringLiteral("(?<!`)(?<!`\\*)(?<!`\\*\\*)"
                       "(?:\\*\\*)?Lanes:(?!:)(?:\\*\\*)?\\s*([^\\n]+)"),
        QRegularExpression::MultilineOption);
    return rx;
}
// ANTS-1154-INV-4: optional Layman: line — case-insensitive label,
// takes the rest of the line.
// ANTS-1861: match both plain "Layman:" and bold "**Layman:**" forms
// (roadmap_log writes the bold version).
//
// ANTS-4596 — the capture runs to end-of-line, and the ONE trailing period
// INV-4 forbids is chopped at the extraction site. It used to be a
// non-greedy `(.+?)` closed by `[\\.\\n]`, which ends the value at the FIRST
// period inside it: `(e.g. …)` stored `(e`, and `41.5` stored `41`.
// Stripping a TRAILING stop and stopping at the FIRST one are two different
// rules that agree only on a value with no internal dot, which is why the
// corpus hid the difference.
//
// This is rxSource()'s shape (ANTS-3764) and rxEvidence()'s (ANTS-3382),
// whose comment already reasons that a `[^\\.\\n]` stop "would truncate at
// the extension". Neither had been back-applied here. It also moves this key
// onto matchLastIn()'s non-consuming continuation branch, the one rxSource()
// already uses and ANTS-4542 INV-5 already covers.
//
// CHANGELOG consumers that need the full sentence still use match->body via
// rxBoldLayman (see remotecontrol_changelog.cpp, ANTS-1933).
const QRegularExpression &rxLayman() {
    static const QRegularExpression rx(
        QStringLiteral("^\\s*(?:\\*\\*)?Layman:(?!:)(?:\\*\\*)?\\s*([^\\n]+)"),
        QRegularExpression::MultilineOption |
        QRegularExpression::CaseInsensitiveOption);
    return rx;
}
// ANTS-3382 — optional `Evidence:` line listing file paths. Unlike
// Lanes:, the capture runs to end-of-line (NOT to the first period):
// evidence paths routinely contain dots (`photos/IMG_2031.jpg`), so a
// `[^\\.\\n]` stop would truncate at the extension.
// ANTS-3407 — CaseInsensitiveOption for parity with rxLayman, so a
// hand-edited `evidence:`/`EVIDENCE:` label is still recognised. The MCP
// writer always emits capital `Evidence:`, so the round-trip is unchanged.
const QRegularExpression &rxEvidence() {
    static const QRegularExpression rx(
        QStringLiteral("^\\s*Evidence:(?!:)\\s*([^\\n]+)"),
        QRegularExpression::MultilineOption |
        QRegularExpression::CaseInsensitiveOption);
    return rx;
}
// ANTS-3764 — the `Source:` provenance line (ANTS-3757 § 2.1.1 / § 2.8).
// Three rules, each measured against ROADMAP.md on 2026-07-31 rather
// than inherited from whichever sibling key looked closest:
//  - Capture runs to END OF LINE, not to the first period. 61 of 1282
//    values carry an internal period — `in-session-2026-07-29
//    (rpmlint.log, first successful build).` — so rxKind's stop-at-period
//    rule would cut 4.8% of the corpus mid-value. rxEvidence already runs
//    to end-of-line for exactly this reason.
//  - UN-ANCHORED with rxLanes' backtick guard. 157 occurrences sit inline
//    in a prose trailer rather than at a line start, which is ANTS-2058's
//    finding for `Lanes:`; 22 are backticked mentions of the key itself,
//    which ANTS-3722's guard excludes. Deliberately NOT case-insensitive,
//    same reasoning as rxLanes: un-anchored + case-folded would match a
//    lowercase "source:" mid-prose.
//  - The label may be bold. 24 lines in the corpus write `**Source:**`,
//    and rxLayman already tolerates the same shape for its own key;
//    without the optional pair the closing `**` lands in the value.
// ANTS-4077 — the backtick guard widened to three fixed-length lookbehinds.
// The single `(?<!`)` could not see past the optional `**` this key had
// accepted since ANTS-3764, so a backticked `` `**Source:**` `` — 1 line in the
// corpus — matched at the label and was read as a declaration.
const QRegularExpression &rxSource() {
    static const QRegularExpression rx(
        QStringLiteral("(?<!`)(?<!`\\*)(?<!`\\*\\*)"
                       "(?:\\*\\*)?Source:(?!:)(?:\\*\\*)?\\s*([^\\n]+)"));
    return rx;
}

// ANTS-7417 (F166) — a trailer key as written (`kind` -> `Kind`), and the
// keys as a regex alternation built from trailerFields(), leaving out
// `except`. Every pattern below that names the keys builds from these, so a
// new trailer key reaches all of them.
QString trailerKeyLabel(const QString &field) {
    return field.left(1).toUpper() + field.mid(1);
}

QString trailerKeyAlternation(const QString &except = QString()) {
    QStringList keys;
    for (const QString &f : trailerFields())
        if (f != except)
            keys << trailerKeyLabel(f);
    return keys.join(QLatin1Char('|'));
}

// ANTS-3764 — a `Source:` value stops at a following trailer key: 10 lines
// write two keys on one line (`Source: regression. Lanes: packaging.`). Capital-led
//    (a lowercase `lanes:` mid-prose is prose, per rxLanes) and
//    optionally bold, since roadmap_log writes `**Layman:**`.
const QRegularExpression &rxTrailerKeyAfterSource() {
    static const QRegularExpression rx(
        QStringLiteral("\\s(?:\\*\\*)?(?:%1):(?!:)")
            .arg(trailerKeyAlternation(QStringLiteral("source"))));
    return rx;
}

// ANTS-4596 — the same stop, for `Layman:`. Each key's stop set names every
// key but its own: rxTrailerKeyAfterSource() leaves out Source, so a layman
// value read with it would run straight through a following `Source:`.
const QRegularExpression &rxTrailerKeyAfterLayman() {
    static const QRegularExpression rx(
        QStringLiteral("\\s(?:\\*\\*)?(?:%1):(?!:)")
            .arg(trailerKeyAlternation(QStringLiteral("layman"))));
    return rx;
}

// ANTS-4597 — and again for `Lanes:`, for the reason above.
const QRegularExpression &rxTrailerKeyAfterLanes() {
    static const QRegularExpression rx(
        QStringLiteral("\\s(?:\\*\\*)?(?:%1):(?!:)")
            .arg(trailerKeyAlternation(QStringLiteral("lanes"))));
    return rx;
}

// ANTS-4506 — the two patterns stripTrailingTrailerLines() asks. They are here,
// not in `makeItem()`, because INV-2 makes RoadmapParse the only bullet grammar
// in `src/` and its test scrapes for a trailer-key literal inside a
// QRegularExpression construction anywhere else: writing this regex at the
// strip's call site would fail ANTS-3808's own invariant on its own deliverable.
//
// CASE-SENSITIVE, all five keys. The lines this strips are the render's own
// output (§ 2.4), whose spelling is fixed, so tolerance buys nothing and costs
// the `Lanes:`-versus-`lanes:` ambiguity ANTS-4065 § 2.2 removed from rxKind() /
// rxLanes() / rxSource() for the same reason. NO MultilineOption either: the
// pattern is matched against ONE line at a time, so `^` is the line start by
// construction.
const QRegularExpression &rxTrailerLineLabel() {
    static const QRegularExpression rx(
        QStringLiteral("^(?:\\*\\*)?(%1):(?!:)(?:\\*\\*)?").arg(trailerKeyAlternation()));
    return rx;
}
// The same label ANYWHERE, which is what pins the strip's right edge to a
// SINGLE-key line: 10 corpus lines write two keys on one line
// (`Source: regression. Lanes: packaging.`), and such a line is not "nothing but
// one trailer declaration". Unlike rxTrailerKeyAfterSource() above this one
// carries `Source` and needs no leading `\s`, because it is searched from the
// end of a label already matched rather than used to truncate a value.
const QRegularExpression &rxTrailerLabelAnywhere() {
    static const QRegularExpression rx(
        QStringLiteral("(?:\\*\\*)?(?:%1):(?!:)").arg(trailerKeyAlternation()));
    return rx;
}

// ANTS-8039 — one `Priority:` line, `masked` being its own mask. Empty when
// the line is not one: the band is a digit 1 to 5 followed by the line's end,
// one full stop, or a dash and a reason. So `2.5`, `1-3` and a severity word
// declare nothing, nor does a line that also holds another trailer key.
Priority priorityOfLine(QStringView line, QStringView masked) {
    static const QRegularExpression rx(QStringLiteral(
        "^[ \\t]*(?:\\*\\*)?Priority:(?:\\*\\*)?[ \\t]*([1-5])"
        "(?:\\.?[ \\t]*$|[ \\t]*(—)|[ \\t]+(–|--?)(?=[ \\t]))"));
    if (!masked.contains(QLatin1String("Priority:")))
        return {};
    const QString text = masked.toString();
    const auto m = rx.match(text);
    if (!m.hasMatch() || rxTrailerLabelAnywhere().match(text, m.capturedEnd(0)).hasMatch())
        return {};
    Priority out;
    out.band = m.captured(1).toInt();
    if (m.capturedLength(2) > 0 || m.capturedLength(3) > 0) {
        out.reason = line.mid(m.capturedEnd(0)).trimmed().toString();
        if (out.reason.endsWith(QLatin1Char('.')))
            out.reason.chop(1);
    }
    return out;
}

using CandidatePred = bool (*)(const QString &);

// ANTS-4504 — a length-preserving view of `body` in which every inline code
// span, its delimiters included, is blanked to spaces. Newlines are left in
// place, so `anchored` still sees a real line start and every match offset
// indexes the ORIGINAL string unchanged.
//
// Span boundaries are MarkdownScan::codeSpans()' — the one place this project
// states CommonMark's pairing rules: a run pairs only with an equal-length run,
// an unpartnered run is literal text and opens nothing, and a span may cross a
// newline but never a blank line or a fence line. The bold-headline matcher
// (ANTS-4066) uses this mask too (ANTS-6962), so the two cannot disagree.
//
// ANTS-4526 — FENCED lines are blanked too, for the same reason and by the
// same means: a key inside a fenced block is a quoted example, not a
// declaration. The measurement ANTS-4526 asked for before masking these has
// been taken — across every body in the machine-global store, no bullet
// declares a trailer key only on a fenced line, so nothing in the corpus
// loses a value. Measured by LINKING MarkdownScan::fenceMask, not by
// replicating its rule: a hand-rolled fence test reported a false positive on
// the multi-backtick inline span ANTS-4403 was filed for, which is the same
// mistake in the same place twice.
//
// Tilde fences carry no backtick, so the early-out tests for both characters;
// otherwise a `~~~` block would skip masking entirely.
QString maskQuotedRegions(const QString &body) {
    if (!body.contains(QLatin1Char('`')) && !body.contains(QLatin1Char('~')))
        return body;
    const QStringList  lines = body.split(QLatin1Char('\n'));
    const QVector<bool> fence = MarkdownScan::fenceMask(lines);
    const auto spans = MarkdownScan::codeSpans(lines, fence);
    if (spans.isEmpty() && !fence.contains(true))
        return body;

    // Offset of each line's first character in `body`; +1 for the '\n' split
    // removed. The last line has no trailing newline, which costs nothing —
    // the entry past it is never read.
    QVector<int> lineStart(lines.size(), 0);
    int acc = 0;
    for (int i = 0; i < lines.size(); ++i) {
        lineStart[i] = acc;
        acc += static_cast<int>(lines.at(i).size()) + 1;
    }

    QString out = body;
    // Fenced lines first (ANTS-4526). Whole lines, delimiters included; the
    // newline itself is preserved so `anchored` still sees a real line start
    // and every match offset indexes the ORIGINAL string unchanged.
    for (int i = 0; i < lines.size(); ++i) {
        if (!fence.value(i)) continue;
        const int from = lineStart.at(i);
        const int to   = qMin(static_cast<int>(out.size()),
                              from + static_cast<int>(lines.at(i).size()));
        for (int k = from; k < to; ++k)
            out[k] = QLatin1Char(' ');
    }
    for (const MarkdownScan::CodeSpan &sp : spans) {
        if (sp.startLine < 0 || sp.startLine >= lines.size()
            || sp.endLine < 0 || sp.endLine >= lines.size())
            continue;
        const int from = qMax(0, lineStart.at(sp.startLine) + sp.startCol - sp.delimLen);
        const int to   = qMin(static_cast<int>(out.size()),
                              lineStart.at(sp.endLine) + sp.endCol + sp.delimLen);
        for (int k = from; k < to; ++k)
            if (out.at(k) != QLatin1Char('\n'))
                out[k] = QLatin1Char(' ');
    }
    return out;
}

// `masked` is maskQuotedRegions(body): the matching runs against it, every captured
// value is sliced from `body` at the same offsets. That split is the whole
// contract — the mask decides WHERE a declaration is, never what it says, so a
// value legitimately carrying backticks is stored verbatim.
// ANTS-4542 — a trailer value is hard-wrapped by its author, and every
// pattern stops the capture at `[\.\n]`. So a value that runs past the wrap
// ended AT the wrap and the remainder was dropped: `Lanes: build, ci, tests,`
// stored three lanes and lost `security.` from the line below, and the render
// then re-emitted the short list terminated with a full stop — which reads as
// a bullet that really declares three.
//
// Measured on this project 2026-08-20: of 2199 bullets, 123 state a key both
// as pre-migration inline prose and as a rendered trailer, and the wrapped
// ones are the divergent set. Four values render with an unbalanced open
// bracket (`Source: in-session-2026-05-21 (noticed integrating.`), which is
// the only reason the loss was visible at all.
//
// This is import-time damage rather than ongoing corruption: the render emits
// body text verbatim and never re-wraps it, and it always writes a trailer on
// its own line terminated by a full stop. So the rule is a no-op on generated
// content and changes only how legacy prose reads.
constexpr int kMaxWrapLines = 4;

// A continuation line stops the value when it opens a NEW declaration —
// otherwise `Lanes: a, b,` would swallow the `Kind:` line beneath it.
bool lineBeginsTrailerDecl(QStringView line) {
    while (!line.isEmpty()
           && (line.at(0) == QLatin1Char(' ') || line.at(0) == QLatin1Char('\t')))
        line = line.mid(1);
    if (line.startsWith(QLatin1String("**")))
        line = line.mid(2);
    // ANTS-4079 — the link keys too: the render writes them directly below
    // the trailers, so a wrapped value must not swallow one.
    // Each key matches in the case its own reader takes it.
    static const QVector<QPair<QString, Qt::CaseSensitivity>> keys = [] {
        QVector<QPair<QString, Qt::CaseSensitivity>> k;
        for (const QString &f : trailerFields())
            k.push_back({trailerKeyLabel(f) + QLatin1Char(':'),
                         f == QLatin1String("layman") || f == QLatin1String("evidence")
                             ? Qt::CaseInsensitive : Qt::CaseSensitive});
        for (const QString &t : authoredLinkTypes())
            k.push_back({linkKeyForType(t) + QLatin1Char(':'), Qt::CaseSensitive});
        return k;
    }();
    for (const auto &[key, cs] : keys)
        if (line.startsWith(key, cs))
            return true;
    return priorityOfLine(line, line).band > 0;
}

// The last `Priority:` line of `body`; `masked` is maskQuotedRegions(body).
Priority priorityMasked(const QString &body, const QString &masked) {
    if (!masked.contains(QLatin1String("Priority:")))
        return {};
    Priority last;
    qsizetype from = 0;
    while (from <= body.size()) {
        qsizetype end = body.indexOf(QLatin1Char('\n'), from);
        if (end < 0)
            end = body.size();
        const Priority p = priorityOfLine(QStringView(body).mid(from, end - from),
                                          QStringView(masked).mid(from, end - from));
        if (p.band > 0)
            last = p;
        from = end + 1;
    }
    return last;
}

// Index of the first SENTENCE-terminating full stop — one at end of line or
// followed by whitespace. A dot inside a token (`…_Feedback.md 2026-08-20`)
// does not end the value; INV-5 pins that.
int sentenceStop(QStringView v) {
    for (int i = 0; i < v.size(); ++i) {
        if (v.at(i) != QLatin1Char('.'))
            continue;
        if (i + 1 >= v.size() || v.at(i + 1).isSpace())
            return i;
    }
    return -1;
}

// The first `key` at or after `from`, compared with `cs`. Every trailer key
// ends in ':', so this walks colons with Qt's fast single-character search and
// compares the few characters before each; QString::indexOf with
// Qt::CaseInsensitive folds every character it passes (ANTS-6049).
qsizetype findTrailerKey(const QString &text, QStringView key, qsizetype from,
                         Qt::CaseSensitivity cs) {
    const qsizetype n = key.size();
    for (qsizetype colon = text.indexOf(QLatin1Char(':'), from + n - 1); colon >= 0;
         colon = text.indexOf(QLatin1Char(':'), colon + 1)) {
        const qsizetype start = colon - n + 1;
        if (QStringView(text).mid(start, n).compare(key, cs) == 0)
            return start;
    }
    return -1;
}

// `rx.match(text)` for a pattern that only matches across a ':' — the
// trailer-key stop scans below. A value with no colon, the common case, skips
// the regex call (ANTS-6049).
QRegularExpressionMatch matchKeyStop(const QRegularExpression &rx, const QString &text) {
    return text.contains(QLatin1Char(':')) ? rx.match(text) : QRegularExpressionMatch();
}

// ANTS-4542 — append to `cur` the rest of a value whose match `m` ended at
// the WRAP rather than at a full stop, so the value continues on the line
// below. Does nothing when the value ended. Walk forward while the
// text is still this value: stop at a blank line (a paragraph break
// is never a wrap), at a line opening another declaration, and at the
// value's own sentence-terminating full stop. Continuation is decided
// against `masked`, so a key quoted in backticks below does not end
// the value; the text is taken from `body`, so a value legitimately
// carrying backticks is stored verbatim. Both halves are the
// value/maskedValue split TrailerMatch documents.
//
// The five patterns are not one shape, and the difference decides
// where a continuation starts. Four end `\s*[\.\n]`, CONSUMING a
// terminator, so a wrap leaves a newline as the match's last
// character. `rxSource()` captures `([^\n]+)` and consumes nothing,
// so its match simply ends at the line's last character and the
// newline sits just past it. Keying on the terminator alone read
// `Source:` as never wrapping — INV-2 is that case.
//
// In the consuming shape the `\s*` is greedy across newlines, so on a
// PARAGRAPH break it has already eaten the blank line before the loop
// runs and the blank-line guard never fires. Count the newlines it
// took: one is a wrap, two is a new paragraph and the value ended at
// the first.
void appendWrapContinuation(TrailerMatch &cur, const QRegularExpressionMatch &m,
                             const QString &body, const QString &masked) {
    const int  matchEnd = m.capturedEnd(0);
    const bool consumedTerminator = (matchEnd > m.capturedEnd(1));
    int contStart = -1;
    if (consumedTerminator) {
        const QString gap = masked.mid(m.capturedEnd(1),
                                       matchEnd - m.capturedEnd(1));
        if (matchEnd > 0 && masked.at(matchEnd - 1) == QLatin1Char('\n')
            && gap.count(QLatin1Char('\n')) < 2)
            contStart = matchEnd;
    } else if (matchEnd < masked.size()
               && masked.at(matchEnd) == QLatin1Char('\n')
               && !cur.value.trimmed().endsWith(QLatin1Char('.'))) {
        // Non-consuming shape: the capture ran to end of line. A value
        // already closed by a full stop is finished, not wrapped — which
        // is what keeps a `Source:` naming a `.md` file from absorbing
        // the line beneath it (INV-5).
        contStart = matchEnd + 1;
    }
    if (contStart >= 0) {
        int pos = contStart;
        for (int n = 0; n < kMaxWrapLines && pos < masked.size(); ++n) {
            int eol = static_cast<int>(masked.indexOf(QLatin1Char('\n'), pos));
            if (eol < 0)
                eol = static_cast<int>(masked.size());
            const QStringView mline = QStringView(masked).mid(pos, eol - pos);
            if (mline.trimmed().isEmpty() || lineBeginsTrailerDecl(mline))
                break;
            const int stop = sentenceStop(mline);
            const int take = (stop >= 0 ? stop : eol - pos);
            const QString seg  = body.mid(pos, take).trimmed();
            const QString mseg = masked.mid(pos, take).trimmed();
            if (!seg.isEmpty()) {
                if (!cur.value.isEmpty()) {
                    cur.value       += QLatin1Char(' ');
                    cur.maskedValue += QLatin1Char(' ');
                }
                cur.value       += seg;
                cur.maskedValue += mseg;
            }
            if (stop >= 0)
                break;
            pos = eol + 1;
        }
    }
}

// The LAST candidate wins (ANTS-4065 § 2.2 / INV-11): bulletText() puts the
// body before the trailer lines, so a mid-prose key sits ahead of the
// canonical one, which the render authored. All five keys are read this way.
//
// An anchored candidate beats an unanchored one (ANTS-4086), because
// `roadmap_log op:annotate` appends notes below the trailer. `isCandidate`
// filters first and `anchored` orders what survives, never the reverse: a
// wrapped paragraph can leave a line-initial artefact later than the real
// declaration (ANTS-3754), and only the vocabulary separates the two. With
// nothing recognised the last match is returned raw, so makeItem() still
// records the value it could not read.
//
// `key` is the literal every match of `rx` contains, matched with `cs`. It
// must end in ':' (findTrailerKey).
TrailerMatch matchLastIn(const QRegularExpression &rx, QStringView key,
                         Qt::CaseSensitivity cs, const QString &body,
                         const QString &masked,
                         CandidatePred isCandidate = nullptr) {
    TrailerMatch best;      // last candidate, anchored preferred
    TrailerMatch lastSeen;  // last match of any kind
    bool haveAnchored = false;

    // ANTS-6049 — find the key as plain text before asking the regex. Most
    // bodies lack most keys, and a regex call costs far more than a text
    // search even when it finds nothing; this also skips the failing extra
    // call a globalMatch() iterator makes after its last match. No match can
    // start before the key's own line, so the regex starts there, never
    // before the end of the previous match.
    qsizetype from = 0;
    for (;;) {
        const qsizetype keyAt = findTrailerKey(masked, key, from, cs);
        if (keyAt < 0)
            break;
        const qsizetype lineStart = masked.lastIndexOf(QLatin1Char('\n'), keyAt) + 1;
        const QRegularExpressionMatch m = rx.match(masked, std::max(lineStart, from));
        if (!m.hasMatch())
            break;
        from = m.capturedEnd(0);
        const int at = m.capturedStart(0);
        TrailerMatch cur;
        cur.value       = body.mid(m.capturedStart(1), m.capturedLength(1));
        cur.maskedValue = masked.mid(m.capturedStart(1), m.capturedLength(1));
        cur.offset      = m.capturedStart(1);
        cur.anchored = (at == 0) || (at > 0 && masked.at(at - 1) == QLatin1Char('\n'));

        appendWrapContinuation(cur, m, body, masked);
        lastSeen = cur;

        if (isCandidate && !isCandidate(cur.value))
            continue;
        if (cur.anchored) {
            best = cur;
            haveAnchored = true;
        } else if (!haveAnchored) {
            best = cur;
        }
    }
    return best.offset >= 0 ? best : lastSeen;
}

// Split a comma-separated trailer value the way parseBullets() always has:
// SkipEmptyParts, each part trimmed, whitespace-only parts dropped.
QStringList splitTrailerList(const QString &raw) {
    QStringList out;
    // Bind split() result first — clazy `range-loop-detach`
    // (ANTS-1122 audit-fold-in r2 2026-04-30).
    const QStringList parts = raw.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString &part : parts) {
        const QString trimmed = part.trimmed();
        if (!trimmed.isEmpty()) out.append(trimmed);
    }
    return out;
}

// ANTS-1530 — parse a doc in `pass-headings` format. Each `####
// Pass N.M (SEVERITY, SIZE) …` heading becomes one bullet; the
// status emoji is derived from the first `- **Status**: <word>`
// line in its block. ID synthesised as `PASS-<major>-<minor>`
// so the bullet survives the default `[PROJ-NNNN]` filter and the
// numbering reverses cleanly back to the source heading.
QVector<BulletRecord>
parsePassHeadingBullets(const QStringList &lines) {
    QVector<BulletRecord> out;
    RoadmapIndex::SectionWalk walk(lines);
    for (int i = 0; i < lines.size(); ++i) {
        if (walk.step(i) != 4) continue;
        const QString &raw = lines[i];
        const QRegularExpressionMatch m = passHeadingPattern().match(raw);
        if (!m.hasMatch()) continue;
        const int major = m.captured(1).toInt();
        const int minor = m.captured(2).toInt();
        const QString sub  = m.captured(3).trimmed();   // "B" (sub-pass)
        const QString meta = m.captured(4).trimmed();   // "CRITICAL, S"
        const QString tail = m.captured(5).trimmed();
        // Status lookahead over the whole block: to the next heading of
        // level ≤ 4, or EOF. A heading with no Status marker in its block
        // defaults to planned (📋). ANTS-5337 — this was capped at 50 lines,
        // and RetroDB's PASS-57-1 carries its only Status line 61 lines down,
        // so a shipped item migrated as open. The heading stop already bounds
        // the scan: each block is read once, so the whole pass stays linear.
        // passBlockEnd() bounds it, as it bounds PassHeadingWrite's writers.
        const int blockEnd = passBlockEnd(lines, i);
        QString statusWord;
        // ANTS-3764 — the author's Status value, verbatim. The reader
        // classifies on a lowercased keyword and throws the rest away;
        // ANTS-3757 § 2.7 stores the whole remainder of the line so a
        // qualifier tail (`done (v3.20.0, …). Adds catalogs for …`) is not
        // lost, and re-deriving it from `body` is the second parser § 2.3
        // forbids. Matching still folds case and absorbs a leading `*`;
        // STORAGE strips nothing, so `**un-gated (2026-07-05).**` keeps its
        // asterisks.
        QString statusValue;
        // ANTS-2039 — a bare status emoji (`- **Status**: ✅`) is
        // authoritative; a content-free `- **Status**:` line is skipped.
        if (const int sl = passClassifyingStatusLine(lines, i + 1, blockEnd); sl >= 0) {
            const QString value = passStatusLinePattern().match(lines.at(sl)).captured(2);
            statusWord  = passStatusKeywordIn(value);
            statusValue = value.trimmed();   // ANTS-3764 — verbatim
        }
        // ANTS-2030 — collect the under-heading prose (the
        // `- **Status**:` / `- **Finding**:` / `- **Decision**:` /
        // `- **Items**:` bullets) as the bullet body, bounded by the
        // next heading level ≤ 4. Before this the body was set to the
        // headline, so `roadmap_query include_body:true` was a no-op on
        // pass-headings roadmaps (body == headline). The 2 KiB
        // truncation + body_truncated flag is applied downstream at
        // emit by rcSetBodyFields, so no cap is needed here.
        QStringList bodyLines;
        // ANTS-3764 — the block's last non-blank line, which is where its
        // span ends: the trailing blanks trimmed below are outside it, so
        // two records never overlap (ANTS-3757 INV-11 partitions on this).
        int lastIdx = i;
        for (int j = i + 1; j < blockEnd; ++j) {
            const QString &peek = lines[j];
            bodyLines.append(peek);
            if (!peek.trimmed().isEmpty()) lastIdx = j;
        }
        // Trim leading/trailing blank lines without disturbing interior
        // blanks (a Status/Finding block may be paragraph-separated).
        while (!bodyLines.isEmpty() && bodyLines.first().trimmed().isEmpty())
            bodyLines.removeFirst();
        while (!bodyLines.isEmpty() && bodyLines.last().trimmed().isEmpty())
            bodyLines.removeLast();
        const QString passBody = bodyLines.join(QChar('\n'));
        BulletRecord rec;
        rec.id     = passId(major, minor, sub);
        rec.format = QStringLiteral("pass-headings");
        // ANTS-3764 — the designator the heading regex just consumed. `id`
        // is synthesised from it and the heading is gone by the time a
        // record exists, so recovering it afterwards would mean re-matching
        // passHeadingPattern(). major/minor go through toInt() here exactly
        // as they do for the id, so passIdFromDesignator(passDesignator) == id — the
        // agreement ANTS-3757 INV-10 asserts.
        rec.passDesignator = sub.isEmpty()
            ? QStringLiteral("%1.%2").arg(major).arg(minor)
            : QStringLiteral("%1.%2.%3").arg(major).arg(minor).arg(sub);
        rec.sourceStatus = statusValue;
        // ANTS-5407 — a pass declares its lanes on the Status line
        // (`shipped (2026-09-26). Lanes: launch, docs.`). The dialect has no
        // trailer block, so that line is where the key lives; the bullet
        // reader's own extractor splits it.
        rec.lanes        = trailerValuesIn(statusValue).lanesList;
        rec.firstLine    = i + 1;
        rec.lastLine     = lastIdx + 1;
        // An unnamed or absent keyword falls back to planned.
        const LifecycleStatus *st = statusByWord(passKeywordStatus(statusWord));
        rec.status = QString::fromUtf8(st ? st->glyph : kEmojiPlanned);
        // Headline: re-emit the meta in parens so SEVERITY+SIZE
        // survive in headline_oneline (no dedicated bullet fields
        // for them yet; cheapest fidelity-preserving option).
        QString headline = tail;
        if (!meta.isEmpty()) {
            headline = QStringLiteral("(%1) %2").arg(meta, tail).trimmed();
        }
        // ANTS-3808 — a pass block's headline comes from the `####` HEADING,
        // which is not part of `body` at all, so the render reconstructs it
        // out of nothing the body holds and there is nothing to strip. The one
        // exception is the fallback on the next line: when the block has no
        // prose, `body` IS the headline, and the whole of it is consumed.
        assignHeadline(rec, headline,  // ANTS-2075 / ANTS-1811
                       passBody.isEmpty() ? int(headline.size()) : 0);
        // ANTS-2030 — real under-heading prose; fall back to the
        // headline only when the heading has no content beneath it
        // (keeps body non-empty, matching the prior contract).
        rec.body           = passBody.isEmpty() ? headline : passBody;
        // ANTS-5678 — what roadmap_query emits as `body` (ANTS-4557): the
        // block's lines after the heading, which is never one of them.
        rec.bodyProse      = passBody;
        rec.priority       = priorityIn(passBody);
        rec.sectionHeading = walk.heading();
        rec.sectionLevel   = walk.level();
        if (!walk.heading().isEmpty()) {
            rec.sectionSlug = walk.slug();
        }
        out.append(rec);
    }
    return out;
}

// ANTS-3793 § 2.1.1 — the two halves of the per-bullet grammar, lifted out of
// parseBullets()'s document walk so the store reader can run the SAME code
// rather than a second copy of it.
//
// The seam needs "exactly what parseBullets() would assign if it parsed the
// bullet RoadmapRender::bulletText(item) returns", and reproducing that field
// by field would have meant re-implementing eight things that live in this
// file and nowhere else — rxId, rxBold, extractBoldId, rxIdShaped,
// rxLeadToken, leadBracketIdPattern, headlinePrefixEnd and stripInlineEmoji. That
// is the second bullet grammar ANTS-3808's INV-2 forbids, so the split is here
// instead. What stays with the caller is what a bullet's own text cannot
// decide: section attribution and the line span, both properties of the
// DOCUMENT — which is exactly why a store, having neither, supplies its own.

// The body collection walk. `i` enters as the index of the bullet line and
// leaves as the first line that is NOT part of the bullet, so the caller's
// `lastLine` is `i` on every exit. ANTS-1426: a blank line inside the body is
// tolerated when the next non-blank line is still an indented continuation.
//
// ANTS-4554 / ANTS-4558 — the continuation lines are DEDENTED by their common
// leading whitespace, not trimmed one by one. Per-line trimming discards the
// only thing the indent carries: a sub-bullet at four spaces and the paragraph
// at two came back at zero, so the render re-emitted both at two and the
// sub-bullet became a continuation of its PARENT. That is a rendering change,
// not a whitespace change, and it reached the store on every migration.
//
// The common indent is the format's own (two spaces per roadmap-format.md
// § 3.5); anything deeper is the author's structure and survives. A body whose
// every line sits deeper than two loses that shared depth — the alternative,
// stripping a fixed two, leaves body text indented in the store and in every
// read, and this is the shape the corpus actually writes.
//
// Trailing whitespace still goes, per line, as it always did.
//
// `prose` (optional) receives the dedented continuation block ALONE. It is
// what roadmap_query emits as `body`: the head line is already returned as
// `headline`, and reading it as the body's first line is ANTS-4557's
// "the headline is paid for three times".
QString collectBulletBody(const QStringList &lines, int &i, const QString &head,
                          QString *prose = nullptr) {
    QStringList cont;      // continuation lines, verbatim but right-trimmed
    ++i;
    while (i < lines.size()) {
        const QString &current = lines[i];
        if (current.trimmed().isEmpty()) {
            // Peek to the next non-blank line. If it's still an
            // indented continuation (and not a new top-level
            // bullet), absorb the blank and keep collecting.
            int peek = i + 1;
            while (peek < lines.size() && lines[peek].trimmed().isEmpty()) {
                ++peek;
            }
            if (peek >= lines.size()) break;          // INV-5
            const QString &nextLine = lines[peek];
            // INV-3: a top-level bullet (col 0) is a new entry.
            if (nextLine.startsWith(QStringLiteral("- ")) ||
                nextLine.startsWith(QStringLiteral("* "))) break;
            // INV-4: a heading at col 0 ends the body.
            if (nextLine.startsWith(QStringLiteral("#"))) break;
            // INV-2: indented continuation — absorb the blank
            // line(s) (as a single '\n' in the body) and skip
            // forward to the continuation line.
            if (nextLine.startsWith(QStringLiteral("  "))) {
                cont.append(QString());   // the absorbed blank, as one '\n'
                i = peek;
                continue;
            }
            // Anything else at col 0 ends the body.
            break;
        }
        if (current.startsWith(QStringLiteral("- ")) ||
            current.startsWith(QStringLiteral("* "))) break;
        if (current.startsWith(QStringLiteral("  "))) {
            // Right-trim only. The left edge is decided once, below, over the
            // whole block — a per-line decision cannot see the common indent.
            QString line = current;
            while (line.endsWith(QLatin1Char(' ')) || line.endsWith(QLatin1Char('\t')))
                line.chop(1);
            cont.append(line);
            ++i;
            continue;
        }
        break;
    }

    // The common indent, over the non-blank lines only: a blank line has no
    // indent to contribute and counting it as zero would dedent nothing.
    int common = -1;
    for (const QString &l : std::as_const(cont)) {
        if (l.isEmpty()) continue;
        int lead = 0;
        while (lead < l.size() && (l.at(lead) == QLatin1Char(' ') ||
                                   l.at(lead) == QLatin1Char('\t')))
            ++lead;
        if (common < 0 || lead < common) common = lead;
    }
    if (common < 0) common = 0;

    QStringList dedented;
    dedented.reserve(cont.size());
    for (const QString &l : std::as_const(cont))
        dedented.append(l.isEmpty() ? QString() : l.mid(common));

    const QString block = dedented.join(QLatin1Char('\n'));
    if (prose)
        *prose = block;
    return cont.isEmpty() ? head : head + QLatin1Char('\n') + block;
}

// ANTS-3771 § 2.5 — the declaration with its pattern already compiled. The
// spec's "compiled once per parseBullets() call, never per bullet" is what this
// type is for: fillBulletRecord() runs per bullet and takes this, so a
// declaration cannot turn a document walk into a per-bullet regex compile.
//
// `hasPattern` is false for an absent pattern AND for one that does not
// compile. ProjectSettings::load() already drops an uncompilable pattern
// (§ 2.5), so reaching here with one means a caller built an IdFormat by hand;
// treating it as undeclared is the same fail-safe, and it is why this is a
// bool rather than rx.isValid() read at each use.
struct CompiledIdFormat {
    QRegularExpression rx;
    bool hasPattern = false;

    explicit CompiledIdFormat(const IdFormat &fmt) {
        if (fmt.pattern.isEmpty())
            return;
        if (fmt.pattern.toUtf8().size() > kIdFormatPatternMaxBytes)
            return;
        rx.setPattern(QLatin1String(kIdFormatMatchLimit) + fmt.pattern);
        if (!rx.isValid())
            return;
        rx.optimize();
        hasPattern = true;
    }
};

// What a bullet's head says about its id. resolveHeadline reads `boldId`
// and `declaredRest`; fillBulletRecord copies the rest onto the record.
struct IdResolution {
    QString id;             // rec.id; empty when nothing names the item
    QString idToken;        // rec.idToken: the leading slot as written
    QString adoptedBoldId;  // rec.boldId: a bold span adopted BY INFERENCE
    QString boldId;         // the bold lead-in read as an id-label
    QString declaredRest;   // ANTS-3771 — lead-in text a declared pattern left
};

IdResolution resolveId(const QString &head, const QString &body, bool gfmHere,
                       const CompiledIdFormat &decl) {
    // ANTS-1405 — widened from `\[ANTS-(\d+)\]` to accept any
    // `[PROJ-NNNN]` token shape per the shareable
    // docs/standards/roadmap-format.md § 3.5.1 spec. Captures the full
    // token (e.g. "ANTS-1234", "MAME-CURATOR-42", "mame-curator-7"),
    // which is assigned verbatim to rec.id below. Back-compat for
    // ANTS bullets is preserved because the captured string matches
    // the previous "ANTS-%1".arg(N) shape byte-for-byte.
    static const QRegularExpression rxId(
        QStringLiteral("\\[(") + idTokenPattern() + QStringLiteral(")\\]"));

    QString boldId;      // multi-prefix bold-ID token, e.g. "Sh4"
    QString bracketId;   // ANTS-1987 — head-anchored bare-bracket id, e.g. "Cl9"
    QString boldCand;
    // ANTS-3771 — the id the project's DECLARED pattern resolved out of the
    // bold lead-in, and the text of that lead-in the pattern did not consume.
    // Both empty when nothing is declared or the pattern did not match, which
    // is the whole of INV-1: every branch then reads as it does today.
    QString declaredId;
    QString declaredRest;
    if (gfmHere) {
        // Bold-ID token preservation. Multi-prefix projects
        // get their existing ID respected.
        //
        // ANTS-3773 — but only when the bold run LOOKS like an id. This
        // branch used to adopt any bold run at the head of a bullet, on
        // the stated convention that in GFM the leading bold span is an
        // ID-label. Measured over the corpus 2026-08-01, that convention
        // is half true: one project writes this shape, with 288 real ids
        // (`MT1`, `FW W5`, `Audit X1`) and 166 bold runs that are plain
        // prose (`Photo mode`, `Aerodynamics`, `Asset-pipeline tooling`).
        // Prose adopted as an id is not cosmetic — two bullets sharing a
        // lead-in fold to one identity, which fails ANTS-3756's
        // UNIQUE (project_id, id_fold) and refuses that project's whole
        // migration (ANTS-3765 § 2.5). It hit 17 bullets in that project.
        //
        // The guard is a TRAILING COLON and nothing more, and the
        // narrowness is the point. It is not a heuristic:
        // idTokenPattern() admits only letters, digits, `_` and `-`, so a
        // colon cannot occur in an id at all, and `**Phase 9E-2:**` is a label
        // introducing prose rather than a name for the item.
        //
        // Two wider rules were tried against the corpus and both are
        // wrong. The ants-v1 guard below demands a whitespace-free token,
        // which would lose the real ids `FW W5` and `Audit X1`. Requiring
        // a DIGIT would drop 133 further prose lead-ins and looked right
        // on the ten roadmaps measured — but ANTS-1438's own tests carry
        // a Vestige fixture whose ids are `Terrain System` and
        // `JustBoldNoSeparator`, digitless and deliberate, so it broke a
        // shipped contract that measurement of those ten files could not
        // see.
        //
        // So a digitless prose lead-in is still adopted, and two bullets
        // sharing one still collide (3D_Engine has two `**Photo mode**`
        // bullets). Nothing in the text can separate that from a real
        // multi-word id, which is the argument for ANTS-3771: let a
        // project DECLARE its id format instead of inferring one.
        //
        // ANTS-3771 is now buildable, and this is where it lands. A project
        // that DECLARES its id format has written the rule down, so the
        // inference above is not consulted for it: the declared pattern is
        // tried first, and only a non-match falls through to the trailing-colon
        // guard. `boldId` is still set on a match — it drives
        // resolveHeadline, which has to keep working — but rec.boldId is NOT,
        // because that field means "the reader ADOPTED this span as an id" and
        // under a declaration it adopted nothing (§ 2.2, INV-3).
        if (extractBoldId(head, &boldCand)) {
            if (decl.hasPattern) {
                // Search semantics, not anchored unless the author anchored it
                // — the same rule spec_conformance uses for a pattern
                // invariant (specs.md § 3.5.1). The input is extractBoldId()'s
                // OUTPUT: the span with its one trailing `.` chopped and
                // trimmed, which is what every project authors its pattern
                // against.
                const auto m = decl.rx.match(boldCand);
                if (m.hasMatch()) {
                    // Capture group 1 when the pattern HAS one, else the whole
                    // match. A group that did not participate would empty the
                    // id, and § 5 excludes emptying an id permanently — so an
                    // empty resolution is treated as no match at all and the
                    // bullet keeps what the heuristic gives it (INV-4).
                    QString cand = decl.rx.captureCount() >= 1 ? m.captured(1)
                                                               : m.captured(0);
                    cand = cand.trimmed();
                    if (!cand.isEmpty()) {
                        declaredId   = std::move(cand);
                        declaredRest = boldCand.mid(m.capturedEnd(0)).trimmed();
                        boldId       = boldCand;
                    }
                }
            }
            if (declaredId.isEmpty() && !boldCand.endsWith(QLatin1Char(':')))
                boldId = std::move(boldCand);
        }
    } else {
        // ANTS-1987 — extract a leading bold-ID token here too, not
        // only on the GFM branch. A native emoji bullet whose ID is
        // a bold-dotted token (`- 📋 **Cl9.**`) otherwise produced an
        // empty id (rxId below only matches a bracketed `[PROJ-NNNN]`
        // with a `-<digits>` tail), so the bullet fell out as a
        // narrator and vanished from roadmap_query. Unlike the GFM
        // branch (where the leading bold span is an ID-label by
        // convention), in ants-v1 the bold span is normally the
        // HEADLINE (`[ID] **headline**`), so adopt a bold token as
        // the id ONLY when it is ID-SHAPED — a single whitespace-free
        // token (`Cl9` / `Sh4` / `Ts20-DE1`). This keeps a bold-prose
        // narrator bullet (`- 🚧 **In-progress thing.**`) id-less.
        // extractBoldId is head-anchored, so the standard
        // `[ID] **headline**` form (head starts with `[`) never fires.
        if (extractBoldId(head, &boldCand)) {
            static const QRegularExpression rxIdShaped(
                QStringLiteral("^[A-Za-z][A-Za-z0-9_.-]*$"));
            if (rxIdShaped.match(boldCand).hasMatch()) boldId = std::move(boldCand);
        }
    }

    IdResolution out;
    // ANTS-1987 (bracket-ID completion) — index the
    // `- <emoji> [Cl9] **headline**` form Vestige actually authors
    // (Cl9 / Cl10 / CE18). After the checkbox/emoji prefix is
    // stripped, `head` begins with the bracket; the body-wide rxId
    // only matches a dashed `[PROJ-NNNN]`, so a bare project-local id
    // (`[Cl9]`) produced an empty id and the bullet fell out as a
    // narrator — invisible to roadmap_query id/ids/section. Match a
    // HEAD-ANCHORED bracket whose contents are ID-shaped (single
    // whitespace-free token) and NOT a markdown link (`](`), so a
    // mid-prose `[ref]` or a `[label](url)` link can never qualify.
    // This is a positional signal — it does NOT widen the shared
    // idTokenPattern (rxId still rejects dash-less brackets in body
    // prose). Only fills in when no bold-ID was found.
    if (boldId.isEmpty()) {
        const auto lb = leadBracketIdPattern().match(head);
        if (lb.hasMatch()) bracketId = lb.captured(1);
    }

    // ANTS-3764 — the leading-slot token AS WRITTEN, before any grammar
    // test (ANTS-3757 § 2.5 / § 2.6). Deliberately more permissive than
    // leadBracketIdPattern() above, which feeds `id` and must not change: any
    // bracketed run without whitespace qualifies, so a digit-led prefix
    // (`[3D_E-0042]`) and an off-grammar `[Cl9]` both survive to be
    // classified downstream rather than being decided here. This is the
    // field `id` cannot stand in for — `id` takes the first
    // `[<PREFIX>-NNNN]` found ANYWHERE in the body, so a bullet whose
    // slot says `[Cl9]` and whose prose cites `[ANTS-9999]` reports the
    // citation, and it conflates conforming with off-grammar ids.
    // The one thing this DOES decide is the `(?![(:])` guard: a token
    // followed by `(` or `:` is a markdown link, not an id.
    static const QRegularExpression rxLeadToken(
        QStringLiteral("^\\[([^\\]\\s]+)\\](?![(:])"));
    const auto leadTok = rxLeadToken.match(head);
    if (leadTok.hasMatch()) {
        out.idToken = leadTok.captured(1);
    } else if (!declaredId.isEmpty()) {
        // ANTS-3771 — the declared id, not the whole bold run. Leaving the run
        // here would quarantine the very bullet the declaration just resolved:
        // RoadmapMigrate classifies on this field (§ 2.4).
        out.idToken = declaredId;
    } else if (!boldId.isEmpty()) {
        // The other shape the leading slot takes: `**Sh4.**` / `**FW W5**`
        // (extractBoldId has already dropped the token's trailing `.`).
        out.idToken = boldId;
    }

    // Extract structured fields from body.
    const auto idMatch = rxId.match(body);
    if (!declaredId.isEmpty()) {
        // ANTS-3771 — a declared match wins OUTRIGHT, including over the
        // body-wide rxId below. Today `- [ ] **AX1. foo** … see [ANTS-9999]`
        // reports the citation, because rxId takes the first `[PROJ-NNNN]`
        // anywhere in the body. Under a declaration the project has said which
        // text names its items, so the lead-in is authoritative and the
        // citation is a citation. This is the ONE branch other than the bold
        // fallback that the declaration changes, and INV-2 is scoped to say so.
        out.id = declaredId;
    } else if (idMatch.hasMatch()) {
        // ANTS-1405 — capture group is the full token; assign
        // verbatim. For `[ANTS-NNNN]` the value is byte-identical
        // to the pre-1405 `"ANTS-%1".arg(\d+)` form.
        out.id = idMatch.captured(1);
    } else if (!boldId.isEmpty()) {
        // ANTS-1428 — multi-prefix bold-ID preservation.
        out.id = boldId;
    } else if (!bracketId.isEmpty()) {
        // ANTS-1987 — head-anchored bare-bracket id (`[Cl9]`).
        out.id = std::move(bracketId);
    }
    // ANTS-1438 — surface the bold-ID on the record so the
    // envelope can emit a dedicated `bold_id` field. Keeps the
    // `id` semantics back-compatible (matches boldId here, but
    // a synthetic content-hash if boldId was empty, in fillBulletRecord).
    // ANTS-3771 — deliberately NOT set on a declared match. `bold_id` reports a
    // span the reader adopted BY INFERENCE (ANTS-1438), and idWasInferred() is
    // `id == boldId`, so leaving it set would fire `id_inferred` on the very
    // ids a project declared — including the ordinary bare-token case where the
    // capture spans the whole span (`**A1**`), which is INV-5's own example.
    if (declaredId.isEmpty() && !boldId.isEmpty()) out.adoptedBoldId = boldId;
    out.boldId       = std::move(boldId);
    out.declaredRest = std::move(declaredRest);
    return out;
}

// A headline, and one past the text of the head line it consumed, as
// assignHeadline takes them.
struct HeadlineResolution {
    QString text;
    int     end = -1;
};

// The headline a bullet's text gives, or nothing when no rule finds one.
std::optional<HeadlineResolution> resolveHeadline(const QString &head,
                                                  const QString &body,
                                                  const QString &maskedBody,
                                                  bool gfmHere,
                                                  const IdResolution &ids) {
    const QString &boldId       = ids.boldId;
    const QString &declaredRest = ids.declaredRest;
    // ANTS-1547 — lazy `(.+?)` instead of `[^*]+`. Bullets whose bold
    // span wraps inline-code with a literal `*` (e.g. `**Three review
    // surfaces (`cold_eyes_*` / ...)** `) would otherwise fall through
    // boldMatch.hasMatch() with `rec.headline` left empty, and
    // roadmap_query would emit headline:"" / headline_oneline:"".
    // ANTS-1561 — DotMatchesEverythingOption lets `.` match `\n` so
    // bullets whose bold headline soft-wraps across two source lines
    // (`**foo\n  bar.**`) are captured as one span instead of being
    // skipped, which previously caused rxBold to fall through to the
    // next `**Layman:**` bold token and emit headline:"Layman:" — the
    // contract `headline_oneline` advertises (one-line summary) was
    // violated for every multi-line-headline bullet.
    // ANTS-5362 — `(?!\*)`: the close is the LAST two stars of a run. A
    // headline ending in an italic span renders `*style.***`, and the first two
    // stars of that run closed the bold, leaving `*` for the body.
    static const QRegularExpression rxBold(
        QStringLiteral("\\*\\*(.+?)\\*\\*(?!\\*)"),
        QRegularExpression::DotMatchesEverythingOption);
    // ANTS-4066 — rxBold has no notion of Markdown code spans, so a headline
    // that legitimately QUOTES a bold marker inside backticks used to end at
    // the first marker inside that span and lose every character after it,
    // silently. ANTS-1702's headline quotes the C signature
    // `runMain(int argc, char **argv)`: those asterisks are pointer syntax, and
    // the parser stopped dead on them. 12 bullets corpus-wide, and the source is
    // correct in all 12 — rewriting the markdown would mean corrupting a C
    // signature to suit a regex, so the fix is here.
    //
    // ANTS-6962 — `maskedBody` is maskQuotedRegions(body), the trailers' own, so code
    // spans pair by one rule (CommonMark's, via MarkdownScan::codeSpans()) and
    // fenced lines are masked too. It is LENGTH-PRESERVING, which is what lets
    // every match offset index the original string. Captures are sliced from
    // `body`, never taken from the mask, so the stored headline is the
    // author's bytes.
    // ANTS-6710 — rxBold's match, with its close moved past any bold span
    // nested inside it. As in Markdown, a `**` run with whitespace (or nothing)
    // before it and a non-space after it opens a span and cannot close one, so
    // `**adds the **Theme:** line.**` is one headline, not "adds the". Where
    // the nested opens never balance, rxBold's own close stands.
    struct BoldSpan {
        qsizetype start = -1, capStart = 0, capEnd = 0, end = 0;
        bool hasMatch() const { return start >= 0; }
        int capturedStart() const { return int(start); }
        int capturedEnd() const { return int(end); }
    };
    const auto matchBold = [&maskedBody, &body](qsizetype from) {
        BoldSpan s;
        const auto m = rxBold.match(maskedBody, from);
        if (!m.hasMatch()) return s;
        s = {m.capturedStart(), m.capturedStart(1), m.capturedEnd(1), m.capturedEnd()};
        // Read off `body`, not the mask: the mask blanks a code span's
        // backticks, and a `**` beside one is not beside whitespace.
        const auto isSpace = [&](qsizetype i) {
            return i < 0 || i >= body.size() || body.at(i).isSpace();
        };
        int depth = 0;
        for (qsizetype q = maskedBody.indexOf(QLatin1String("**"), s.capStart + 1); q >= 0;) {
            qsizetype r = q;
            while (r < maskedBody.size() && maskedBody.at(r) == QLatin1Char('*')) ++r;
            if (isSpace(q - 1) && !isSpace(r)) {
                ++depth;
            } else if (depth > 0) {
                --depth;
            } else {
                if (r - 2 > s.capStart) s = {s.start, s.capStart, r - 2, r};
                break;
            }
            q = maskedBody.indexOf(QLatin1String("**"), r);
        }
        return s;
    };
    // The capture, taken from the ORIGINAL at the mask's offsets.
    const auto boldText = [&body](const BoldSpan &m) {
        return body.mid(m.capStart, m.capEnd - m.capStart).trimmed();
    };

    // ANTS-1438-INV-4 — GFM bullets with a bold-ID *and* an
    // em-dash separator have a natural (id, headline) split:
    // `**FW W5 (cont.)** — add a reference-regression spec ...`
    // The em-dash convention is used by every Vestige bullet
    // and any other project that wraps an ID-as-label. When the
    // split matches, set the headline directly from the post-
    // separator prose; the rxBold-based rules below stay
    // for INV-5 (no separator) and ants-v1 (no boldId).
    if (gfmHere && !boldId.isEmpty() && declaredRest.isEmpty()) {
        // ANTS-5288 — the separator must FOLLOW the bold caption. A caption
        // carrying its own em-dash (`**FW W9 — cross-formula fit target.**`)
        // split inside the bold, so the headline began mid-caption and kept
        // the closing `**`. Searching after the close leaves such a bullet to
        // the bold-ID branch below, which takes the prose after the caption.
        const int boldClose = head.indexOf(QLatin1String("**"), 2);
        const QString afterSep =
            splitOnEmDash(boldClose >= 0 ? head.mid(boldClose + 2) : head);
        if (!afterSep.isEmpty()) {
            const QString h = stripTrailingCaretAnchor(afterSep).trimmed();
            // ANTS-3808 — the bold-ID label and the post-separator
            // headline are both re-emitted by the render (as `[id]` and
            // `**headline**`), so the whole head line is consumed.
            // An empty tail leaves the headline to the rules below.
            if (!h.isEmpty()) return HeadlineResolution{h, firstLineEnd(body)};
        }
    }
    const auto boldMatch = matchBold(0);   // ANTS-4066, ANTS-6710
    // ANTS-2046 — a bold span only stands in as the headline when it is
    // HEAD-ANCHORED (the bullet text *starts* with it). A GFM task item
    // like `Ambient soundscapes (…) — **deferred to Phase 10.**` carries
    // its real title as leading prose and a TRAILING bold deferral
    // marker; grabbing that trailing bold collapsed every such sibling
    // to the same "deferred…" headline — and, because the synthetic id
    // is a content-hash of the headline, to the same fabricated id.
    // Mirrors the head-anchored rule ANTS-1987 applied to bracket IDs.
    // Native (ants-v1) bullets are `[ID] **headline**`, where the bold
    // IS the headline, so the gate only constrains the GFM path.
    bool boldIsHeadAnchored = false;
    if (boldMatch.hasMatch()) {
        boldIsHeadAnchored =
            QStringView(body).left(boldMatch.capturedStart())
                .trimmed().isEmpty();
    }
    if (!declaredRest.isEmpty() && boldMatch.hasMatch()) {
        // ANTS-3771 INV-3 — the pattern consumed a PREFIX of the bold span
        // (`**AX1. Geometric …**` → id `AX1`); what it did not consume is the
        // headline. Without this the span would fall through to the branch
        // below, which sees `h == boldId` and hunts for a SECOND bold run —
        // there is none, so the headline would come out empty and the item
        // would lose its text.
        //
        // The whole bold span is consumed: the render re-emits it as
        // `[id] **headline**`, which is exactly the case ANTS-3808 § 2.1's
        // table sanctions.
        return HeadlineResolution{
            declaredRest, headlinePrefixEnd(body, boldMatch.capturedStart(),
                                            boldMatch.capturedEnd())};
    }
    if (boldMatch.hasMatch() &&
               (!gfmHere || boldIsHeadAnchored)) {
        QString h = boldText(boldMatch);   // ANTS-4066 — sliced from `body`
        // ANTS-3808 — one past the text this branch consumes for the head
        // line, tracked alongside `h` because each sub-case below ends
        // somewhere different.
        int consumedEnd = boldMatch.capturedEnd();
        // Strip a trailing `.` if the bold token is actually
        // a Bold-ID locator (e.g. `**Sh4.**`); the visible
        // headline of a bold-ID'd bullet is the *next* bold
        // chunk, but if there's only one, use the post-`.`
        // text after the token.
        // ANTS-4378 — accept the UNDOTTED `**PROJ-0010** headline` form as
        // well as the dotted `**Cl9.**`. Testing only the dotted spelling left
        // the undotted one with its own id as the headline, so on a roadmap
        // that migrated id format mid-life `headline_only` returned bare ids
        // for every bullet in the older shape — 7 of 11 active ones in the
        // reporting project. That is not merely ugly: it is the mode used to
        // pick the next item and to spot a duplicate, and it hid one
        // (LOTTO-0029 was filed for work LOTTO-0010 already covered).
        if (!boldId.isEmpty() &&
            (h == boldId || h == boldId + QLatin1Char('.'))) {
            // Find the next bold token after the bold-ID — on the HEAD LINE
            // only.
            //
            // ANTS-4417 — the search was body-wide, and on the
            // `**ID** plain headline` shape (id bolded, headline NOT bolded,
            // so the head line carries no second bold run) it walked into the
            // continuation lines and adopted the body's first bold span. Two
            // consequences, and the reported one is the milder:
            //
            //   1. `headline` became a body fragment. Measured on the
            //      reporting project, 18 of 31 bullets — "already received",
            //      "empty body", "202 = accepted" — each reading as a
            //      statement ABOUT the item, so headline_only (the mode used
            //      to pick the next item) returned fiction with nothing to
            //      signal it.
            //   2. `consumedEnd` becomes ANTS-3808 § 2.1's strip boundary, so
            //      the boundary pointed INTO the body and the migration would
            //      have deleted real text: 2,331 characters on one bullet of
            //      that project, which is not yet migrated. INV-5 ("no bullet
            //      text is lost across migrate-then-render") was live-but-
            //      unreachable here only because this project's own roadmap
            //      writes `[ID] **headline**` and never enters this branch.
            //
            // ANTS-3808 § 2.1's table sanctions `m2.capturedEnd()`, but its
            // Shape column reads `[id] **headline** <prose>` — the second bold
            // run was always assumed to be on the head line. This restores
            // that assumption rather than widening the table.
            //
            // The test is the match's START, not its end, so ANTS-1561's
            // soft-wrapped bold headline — opens on the head line, closes on
            // the next — still qualifies.
            const int after = boldMatch.capturedEnd();
            const auto m2 = matchBold(after);   // ANTS-4066, ANTS-6710
            if (m2.hasMatch() && m2.capturedStart() < firstLineEnd(body)) {
                h = boldText(m2);
                consumedEnd = m2.capturedEnd();
            } else {
                // Use the prose immediately following the
                // bold-ID token; trim to one line.
                h = body.mid(after).trimmed();
                const int nl = h.indexOf(QLatin1Char('\n'));
                if (nl >= 0) h = h.left(nl).trimmed();
                // The rest of the head line went into the headline.
                const qsizetype nlAt = body.indexOf(QLatin1Char('\n'), after);
                consumedEnd = nlAt < 0 ? int(body.size()) : int(nlAt);
            }
        }
        return HeadlineResolution{
            h, headlinePrefixEnd(body, boldMatch.capturedStart(), consumedEnd)};
    }
    if (gfmHere) {
        // ANTS-1428 — GFM bullets often have no `**bold**`
        // formatting at all (Vestige's roadmap is mixed). Use
        // the first line of body, stripped of any trailing
        // caret anchor, as the headline. ANTS-2046 — this also
        // catches the trailing-bold case routed here by the
        // head-anchored gate above; strip the `**` emphasis
        // markers so the headline reads as clean prose (the real
        // item text + any trailing deferral note), not literal
        // markdown, and stays unique per sibling.
        QString h = body;
        const int nl = h.indexOf(QLatin1Char('\n'));
        if (nl >= 0) h = h.left(nl);
        h = stripTrailingCaretAnchor(h);
        h.remove(QStringLiteral("**"));  // ANTS-2046 — de-markup
        h = h.trimmed();
        // ANTS-3808 — the first line IS the headline here, so all of it is
        // consumed. This is the branch a headline-text match could not
        // strip: `h` has had its `**` markers and caret anchor removed, so
        // it is not a substring of the line it came from.
        return HeadlineResolution{h, firstLineEnd(body)};
    }
    return std::nullopt;
}

TrailerValues trailerValuesMasked(const QString &body, const QString &masked);

// Everything the bullet's own text decides. `head` is the bullet line with its
// `- ` marker and status marker already removed — the caller strips those,
// because the STRIP is what tells the two document formats apart and, on the
// native path, its FAILURE is what makes a marker-less bullet produce no
// record at all. `rec.status`, the section fields, the anchor and the line
// span are the caller's; every other member is assigned here.
void fillBulletRecord(BulletRecord &rec, const QString &head, const QString &body,
                      bool gfmHere, const CompiledIdFormat &decl) {
    IdResolution ids = resolveId(head, body, gfmHere, decl);
    rec.format = gfmHere ? QStringLiteral("github-task-list")
                         : QStringLiteral("ants-v1");
    // ANTS-7339 — the headline and the trailers read one mask.
    const QString masked = maskQuotedRegions(body);
    if (const auto h = resolveHeadline(head, body, masked, gfmHere, ids))
        assignHeadline(rec, h->text, h->end);  // ANTS-2075 / ANTS-1811
    rec.id      = std::move(ids.id);
    rec.idToken = std::move(ids.idToken);
    rec.boldId  = std::move(ids.adoptedBoldId);
    // ANTS-1428 — synthetic ID when GFM bullet has no bold-ID
    // and no `[ANTS-NNNN]` legacy token. Stable across line
    // reorders (depends only on the normalised headline).
    if (gfmHere && rec.id.isEmpty()) {
        const QString norm = normaliseHeadline(rec.headline);
        if (!norm.isEmpty()) {
            rec.id = base36Lower(fnv1a64(norm), 10);
            rec.synthetic = true;
        }
    }
    // ANTS-3808 § 2.2.1 — one pass over the five trailer keys, through the
    // accessor the render also uses. Assigning the record's fields FROM it
    // is what makes INV-4's equality hold by construction rather than by
    // two implementations happening to agree; an absent key yields an
    // empty value / empty list, which is what the per-key `hasMatch()`
    // guards used to leave behind.
    const TrailerValues tv = trailerValuesMasked(body, masked);
    rec.kind     = tv.kind.value;       // ANTS-3407
    rec.lanes    = tv.lanesList;        // ANTS-2058 / ANTS-3722
    rec.layman   = tv.layman.value;     // ANTS-1154-INV-4
    rec.evidence = tv.evidenceList;     // ANTS-3382
    rec.source   = tv.source.value;     // ANTS-3764
    rec.priority = priorityMasked(body, masked);   // ANTS-8039
    rec.body = body;
}
}  // namespace

QString stripTrailingCaretAnchor(QString s) {
    return s.remove(caretAnchorAtEnd());
}

// ANTS-2035 — the optional letter-led `.<SUB>` sub-pass suffix (`41.5.B`)
// gives a parent and its sub-passes DISTINCT ids; without it `Pass 41.5` and
// `Pass 41.5.B` both became `PASS-41-5`. A purely numeric third level
// (`Pass 3.1.2`) stays in the tail.
QString passDesignatorRegex(QLatin1String sep) {
    return QStringLiteral("(\\d+)%1(\\d+)(?:%1([A-Za-z][A-Za-z0-9]*))?").arg(sep);
}

const QRegularExpression &passHeadingPattern() {
    static const QRegularExpression re(
        QStringLiteral("^####\\s+Pass\\s+") + passDesignatorRegex(QLatin1String("\\."))
        + QStringLiteral("\\s*(?:\\(([^)]*)\\))?\\s*(.*?)\\s*$"));
    return re;
}

const QRegularExpression &passStatusLinePattern() {
    static const QRegularExpression re(
        QStringLiteral("^(\\s*[-*]\\s*\\*\\*Status\\*\\*\\s*:\\s*)(.*)$"),
        QRegularExpression::CaseInsensitiveOption);
    return re;
}

// ANTS-2039 — the glyph run (any non-word, non-space run: ✅, 📋, `**`) is its
// own optional group, so `✅ Done` still yields the keyword and a bare `✅`
// still matches.
const QRegularExpression &passStatusValuePattern() {
    static const QRegularExpression re(
        QStringLiteral("^([^\\sA-Za-z0-9_-]+)?\\s*"
                       "((?i:in\\s+progress)(?![A-Za-z0-9_-])|[A-Za-z0-9_-]*)"));
    return re;
}

QString passStatusKeywordIn(const QString &statusValue) {
    const QRegularExpressionMatch m = passStatusValuePattern().match(statusValue);
    QString word = m.captured(2).simplified().toLower();
    if (!word.isEmpty()) return word;   // `✅ Done` → "done": the keyword wins
    const LifecycleStatus *st = statusByGlyph(m.captured(1));
    return st ? QString::fromLatin1(st->passKeyword) : QString();
}

QString passKeywordStatus(const QString &keyword) {
    // Every keyword the reader names. Each status's own passKeyword is here,
    // so a block the writer flips reads back as the status it was given.
    static const struct { const char *keyword; const char *status; } kWords[] = {
        {"done", "shipped"}, {"shipped", "shipped"}, {"completed", "shipped"},
        {"in-progress", "in-progress"}, {"in_progress", "in-progress"},
        {"in progress", "in-progress"},   // ANTS-5761
        {"inprogress", "in-progress"}, {"doing", "in-progress"},
        {"wip", "in-progress"},
        // ANTS-4071 — `partial` means begun. Read as planned, it would say
        // nothing had happened about a block whose own Status line reads
        // `partial (v3.6.20). Phase A landed`.
        {"partial", "in-progress"},
        {"deferred", "considered"}, {"considered", "considered"},
        {"parked", "considered"},
        {"dropped", "dropped"}, {"abandoned", "dropped"},   // ANTS-4977
        {"wontfix", "dropped"},
        {"todo", "planned"}, {"planned", "planned"},
    };
    for (const auto &w : kWords)
        if (keyword == QLatin1String(w.keyword)) return QLatin1String(w.status);
    return QString();
}

const QRegularExpression &legendLinePattern() {
    static const QRegularExpression re = [] {
        QStringList words;
        for (const LifecycleStatus &st : kStatuses)
            words.append(QRegularExpression::escape(QLatin1String(st.legendWord)));
        return QRegularExpression(
            QStringLiteral("^(%1)\\b").arg(words.join(QLatin1Char('|'))),
            QRegularExpression::CaseInsensitiveOption);
    }();
    return re;
}

const QRegularExpression &leadBracketIdPattern() {
    static const QRegularExpression re(
        QStringLiteral("^\\[([A-Za-z][A-Za-z0-9_.-]*)\\](?!\\()"));
    return re;
}

int passClassifyingStatusLine(const QStringList &lines, int from, int to) {
    const int end = to < 0 ? int(lines.size()) : std::min(to, int(lines.size()));
    for (int j = std::max(from, 0); j < end; ++j) {
        const QRegularExpressionMatch pm = passStatusLinePattern().match(lines.at(j));
        if (pm.hasMatch() && !passStatusKeywordIn(pm.captured(2)).isEmpty())
            return j;
    }
    return -1;
}

bool isPassBlockEnd(const QString &line) {
    static const QRegularExpression rxHeading(QStringLiteral("^#{1,4}(?:\\s|$)"));
    return rxHeading.match(line).hasMatch();
}

int passBlockEnd(const QStringList &lines, int head) {
    for (int j = head + 1; j < lines.size(); ++j)
        if (isPassBlockEnd(lines.at(j))) return j;
    return int(lines.size());
}

QString passId(int major, int minor, const QString &sub) {
    return sub.isEmpty()
        ? QStringLiteral("PASS-%1-%2").arg(major).arg(minor)
        : QStringLiteral("PASS-%1-%2-%3").arg(major).arg(minor).arg(sub);
}

// ANTS-5087 — ONE `#### Pass` block, for the store-built read seam.
//
// It cannot go through parseBullets(): detectRoadmapFormat() calls a document
// pass-headings only on two Pass headings AND two Status markers, the 2+2
// threshold that keeps a fenced example from being read as the format. A single
// block carries one of each, so parseBullets() would classify it ants-v1 and
// return whatever the bullet grammar made of a heading.
//
// Exactly one record, or none. A block that yields zero — or more than one —
// did not read back as it was written, which is the only answer a caller
// rendering one item can use.
std::optional<BulletRecord> parsePassHeadingBlock(const QStringList &lines) {
    const QVector<BulletRecord> recs = parsePassHeadingBullets(lines);
    if (recs.size() != 1)
        return std::nullopt;
    return recs.first();
}

QStringList literalEscapeFields(const QJsonObject &req) {
    const auto literal = [](const QJsonValue &v) {
        const QString s = v.toString();
        return s.contains(QLatin1String("\\n")) && !s.contains(QLatin1Char('\n'));
    };
    QStringList out;
    for (const char *key : {"note", "body", "new_text"})
        if (literal(req.value(QLatin1String(key)))) out << QLatin1String(key);
    const auto scan = [&](const char *array, const char *field) {
        const QJsonArray arr = req.value(QLatin1String(array)).toArray();
        for (int i = 0; i < arr.size(); ++i)
            if (literal(arr.at(i).toObject().value(QLatin1String(field))))
                out << QStringLiteral("%1[%2].%3")
                           .arg(QLatin1String(array)).arg(i).arg(QLatin1String(field));
    };
    scan("bullets", "body");
    scan("locators", "note");
    return out;
}

QStringList argumentClosingTagFields(const QJsonObject &req) {
    static const QRegularExpression codeSpan(QStringLiteral("`[^`\\n]*`"));
    static const QRegularExpression closer(QStringLiteral(
        "</(headline|body|layman|note|source|kind|lanes|evidence|section|"
        "status|to_status|new_text|old_text|id|op)\\s*>(?=\\s*\\S)"));
    QStringList out;
    const auto check = [&](const QJsonValue &v, const QString &name) {
        QString s = v.toString();
        s.remove(codeSpan);
        const auto m = closer.match(s);
        if (m.hasMatch())
            out << QStringLiteral("%1 (%2)").arg(name, m.captured(0));
    };
    for (const char *key : {"headline", "body", "layman", "note", "source", "new_text"})
        check(req.value(QLatin1String(key)), QLatin1String(key));
    const auto scan = [&](const char *array, std::initializer_list<const char *> fields) {
        const QJsonArray arr = req.value(QLatin1String(array)).toArray();
        for (int i = 0; i < arr.size(); ++i)
            for (const char *field : fields)
                check(arr.at(i).toObject().value(QLatin1String(field)),
                      QStringLiteral("%1[%2].%3")
                          .arg(QLatin1String(array)).arg(i).arg(QLatin1String(field)));
    };
    scan("bullets", {"headline", "body", "layman", "source"});
    scan("locators", {"note", "new_text"});
    return out;
}

const QStringList &canonicalReviewSources() {
    static const QStringList names{
        QStringLiteral("review-code"),        QStringLiteral("review-readability"),
        QStringLiteral("review-tests"),       QStringLiteral("review-contract"),
        QStringLiteral("review-contract-set"), QStringLiteral("review-skill"),
        QStringLiteral("review-agent-rules"), QStringLiteral("review-readme"),
        QStringLiteral("review-ledger"),      QStringLiteral("check-code"),
        QStringLiteral("check-dependencies"), QStringLiteral("check-doc-facts"),
        QStringLiteral("verify-delivery"),    QStringLiteral("verify-instructions"),
        QStringLiteral("debt-sweep"),         QStringLiteral("code-review"),
        QStringLiteral("security-review"),
    };
    return names;
}

namespace {

// The old spellings a write corrects, each to the name that replaced it.
const QHash<QString, QString> &reviewSourceAliases() {
    static const QHash<QString, QString> aliases{
        {QStringLiteral("indie-review"),        QStringLiteral("review-code")},
        {QStringLiteral("code-quality-review"), QStringLiteral("review-code")},
        {QStringLiteral("codebase-review"),     QStringLiteral("review-code")},
        {QStringLiteral("review-codebase"),     QStringLiteral("review-code")},
        {QStringLiteral("cold-eyes"),           QStringLiteral("review-contract")},
        {QStringLiteral("audit"),               QStringLiteral("check-code")},
        {QStringLiteral("test-audit"),          QStringLiteral("review-tests")},
        {QStringLiteral("review-test"),         QStringLiteral("review-tests")},
        {QStringLiteral("test-review"),         QStringLiteral("review-tests")},
        {QStringLiteral("readability-review"),  QStringLiteral("review-readability")},
    };
    return aliases;
}

// Names that are a review's but have no one canonical name, so a write keeps
// them and warns.
bool isUncorrectedReviewName(const QString &name) {
    static const QSet<QString> exact{
        QStringLiteral("full-review"),     QStringLiteral("review"),
        QStringLiteral("code-audit"),      QStringLiteral("full-audit"),
        QStringLiteral("cold-sweep"),      QStringLiteral("cold-read"),
        QStringLiteral("cold-review"),     QStringLiteral("review-full"),
        QStringLiteral("review-document"), QStringLiteral("doc-review"),
        QStringLiteral("optimise-refactor"), QStringLiteral("close-findings"),
        QStringLiteral("self-audit"),      QStringLiteral("session-audit"),
        QStringLiteral("design-review"),   QStringLiteral("peer-review"),
    };
    // `<who>-review`: vestige-review, deepseek-review.
    return exact.contains(name) || name.endsWith(QLatin1String("-review"));
}

// The canonical name behind `name` when it is a known name with a tail
// (review-code-perf, indie-review-8); empty when it is not. The longest known
// name wins, so review-contract-set-x is not read as review-contract.
QString canonicalOfTailedName(const QString &name) {
    QString known, canonical;
    const auto consider = [&](const QString &candidate, const QString &target) {
        if (candidate.size() > known.size() && name.startsWith(candidate + QLatin1Char('-'))) {
            known = candidate;
            canonical = target;
        }
    };
    for (const QString &n : canonicalReviewSources())
        consider(n, n);
    const auto &aliases = reviewSourceAliases();
    for (auto it = aliases.cbegin(); it != aliases.cend(); ++it)
        consider(it.key(), it.value());
    return canonical;
}

// The name part of a trimmed `Source:` value: everything before the first
// delimiter or date, without the hyphen that joined the date.
QString sourceName(const QString &trimmed) {
    static const QRegularExpression rxEnd(
        QStringLiteral("[\\s,:+()\\[\\]{}]|-?(?:19|20)\\d{2}(?!\\d)|-?(?:19|20)\\d{6}(?!\\d)"));
    const auto end = rxEnd.match(trimmed);
    QString name = end.hasMatch() ? trimmed.left(end.capturedStart()) : trimmed;
    while (name.endsWith(QLatin1Char('-')) || name.endsWith(QLatin1Char('.')))
        name.chop(1);
    return name.toLower();
}

}  // namespace

SourceOrigin sourceOrigin(const QString &source) {
    SourceOrigin out;
    out.name = sourceName(source.trimmed());
    if (out.name.isEmpty())
        return out;

    // An outside project's own names, whatever they end in.
    if (out.name.startsWith(QLatin1String("upstream-"))
        || out.name.startsWith(QLatin1String("external-cve")))
        return out;

    static const QLatin1String kExternal("review-external-");
    if (canonicalReviewSources().contains(out.name)
        || (out.name.startsWith(kExternal) && out.name.size() > kExternal.size())) {
        out.fromReview = true;
        out.canonical  = out.name;
        return out;
    }
    if (const QString target = reviewSourceAliases().value(out.name); !target.isEmpty()) {
        out.fromReview = true;
        out.canonical  = target;
        out.exactAlias = true;
        return out;
    }
    if (const QString target = canonicalOfTailedName(out.name); !target.isEmpty()) {
        out.fromReview   = true;
        out.canonical    = target;
        out.unrecognised = true;
        return out;
    }
    if (isUncorrectedReviewName(out.name)) {
        out.fromReview   = true;
        out.canonical    = out.name;
        out.unrecognised = true;
        return out;
    }
    const QStringList words = out.name.split(QLatin1Char('-'));
    for (const char *w : {"review", "reviews", "audit", "audits"})
        if (words.contains(QLatin1String(w)))
            out.unrecognised = true;
    return out;
}

QString correctedSource(const QString &source) {
    const SourceOrigin origin = sourceOrigin(source);
    if (!origin.exactAlias)
        return source;
    qsizetype at = 0;
    while (at < source.size() && source.at(at).isSpace())
        ++at;
    return source.left(at) + origin.canonical + source.mid(at + origin.name.size());
}

bool isRetiredReviewKind(const QString &kind) {
    const QString k = kind.trimmed().toLower();
    return k == QLatin1String("review-fix") || k == QLatin1String("audit-fix");
}

// ANTS-4575 — see the header for why this is `id == boldId` and not a test
// on `idToken`. Both conjuncts are load-bearing: boldId alone is non-empty
// on a bullet whose body cites a [PROJ-NNNN] that then WINS the id (the
// rxId branch above runs first), and that bullet's reported id is a bracket
// token, so it is declared.
bool idWasInferred(const BulletRecord &rec) {
    return !rec.boldId.isEmpty() && rec.id == rec.boldId;
}

// ANTS-1784 — the project-ID token shape (`PROJ-NNNN`, roadmap-format.md
// § 3.5.1): a prefix holding at least one letter (ANTS-3492), `-`, an
// optional `S` for a synthesised id (ANTS-4500), digits. Build an id pattern
// from this rather than copying it; a copy that differs on purpose says why
// where it is defined.
QString idTokenPattern() {
    // A bare, unanchored fragment: each caller adds its own anchors, and the
    // leading lookahead splices safely into any of them.
    //
    // ANTS-4500 § 4.4 — the optional `S` admits the SYNTHESIS namespace
    // (`DEMO-S0001`). This pattern is the addressability gate, not a
    // diagnostic: a token failing it is not parsed as a project id at all, the
    // bullet takes a content-hash id instead, and the authored token is
    // unreachable by every id locator. `S?` and not `[A-Za-z]?` — one reserved
    // letter, so a typo'd suffix still refuses rather than silently becoming a
    // namespace of its own.
    return idPrefixPattern() + QStringLiteral("-S?\\d+");
}

QString idPrefixPattern(QLatin1String tail) {
    return QStringLiteral("(?=[A-Za-z0-9_-]*[A-Za-z])[A-Za-z0-9][A-Za-z0-9_-]") + tail;
}

// Detect format by scanning the head of the document for one of
// three shapes. ants-v1 marker wins; otherwise the ANTS-1530
// `#### Pass N.M (SEVERITY, SIZE) … - **Status**: <word>` shape used
// by RetroDB's roadmap (ANTS-2048), then GFM task-list bullets.
// We scan a larger budget (kDetectorLineBudget lines) so Pass-style docs with a
// long preamble still trigger the right adapter.
QString detectRoadmapFormat(const QStringList &lines, bool *sawSignal) {
    // ANTS-3766 § 2.1.1 — start at "no evidence" and raise it at each signal's
    // own match site. Doing it that way rather than deriving the flag from the
    // accumulated booleans at the bottom is what covers the early return
    // below: that path never reaches the bottom, and it is the one whose
    // mis-classification § 2.1.1 spends a paragraph on.
    if (sawSignal) *sawSignal = false;
    const auto signalled = [sawSignal] { if (sawSignal) *sawSignal = true; };
    if (lines.isEmpty()) return QStringLiteral("ants-v1");
    int seen = 0;
    bool hasGfm           = false;
    bool hasAntsV1Emoji   = false;
    int  passHeadings     = 0;
    int  statusMarkers    = 0;
    static const QRegularExpression rxAntsV1Bullet(
        QStringLiteral("^- (%1)").arg(statusGlyphs().join(QLatin1Char('|'))));
    // Deliberately looser than passHeadingPattern(): a dotless `#### Pass 2`
    // counts as evidence of the dialect even though no record is read from it.
    static const QRegularExpression rxPassHeading(
        QStringLiteral("^####\\s+Pass\\s+\\d"));
    for (const auto &ln : lines) {
        if (ln.contains(kFormatMarker)) {
            // An explicit declaration, matched before any bullet is examined —
            // so this is evidence, and the strongest kind.
            signalled();
            return QStringLiteral("ants-v1");
        }
        if (ln.trimmed().isEmpty()) continue;
        if (ln.startsWith(QStringLiteral("- [ ]")) ||
            ln.startsWith(QStringLiteral("- [x]")) ||
            ln.startsWith(QStringLiteral("- [X]"))) {
            hasGfm = true;
            signalled();
        }
        if (rxAntsV1Bullet.match(ln).hasMatch()) {
            hasAntsV1Emoji = true;
            signalled();
        }
        if (rxPassHeading.match(ln).hasMatch()) {
            ++passHeadings;
            signalled();
        }
        if (passStatusLinePattern().match(ln).hasMatch()) {
            ++statusMarkers;
            signalled();
        }
        if (++seen >= kDetectorLineBudget) break;
    }
    // ANTS-1530 — pass-headings adapter. Triggered only when no ants-v1
    // emoji bullets are present (so we never override a native-format doc)
    // and the document carries at least two Pass-N.M headings AND two
    // `- **Status**: …` markers (the 2+2 threshold rules out an accidental
    // fenced-code example).
    //
    // ANTS-2048 — this MUST be checked before the `hasGfm` fallback. A
    // pass-headings roadmap routinely contains a stray `- [ ]` sub-task
    // checklist line, which flipped `hasGfm` true and returned
    // github-task-list before this strong, far-more-specific 2+2 signal
    // ever ran. roadmap_log flip_batch then misdetected the format as gfm
    // and returned bullet_not_found instead of the helpful pass-headings
    // format_mismatch (ANTS-2031). The 2+2 pass-headings signal is the
    // authoritative shape; a lone checkbox does not override it.
    if (!hasAntsV1Emoji && passHeadings >= 2 && statusMarkers >= 2) {
        return QStringLiteral("pass-headings");
    }
    if (hasGfm)          return QStringLiteral("github-task-list");
    return QStringLiteral("ants-v1");
}

bool isIdPrefix(const QString &prefix) {
    // ANTS-3498 — the prefix half of idTokenPattern(), capped at 16 chars:
    // digit-led is fine iff a letter is present (3D_E ✓, 2026 ✗).
    static const QRegularExpression kShape(
        QLatin1Char('^') + idPrefixPattern(QLatin1String("{0,15}")) + QLatin1Char('$'));
    return kShape.match(prefix).hasMatch();
}

QString leafIdPrefix(const QString &leaf) {
    QString pfx;
    for (const QChar c : leaf) {
        if (pfx.size() == 4)
            break;
        const bool alnum = c.isLetterOrNumber() && c.unicode() < 0x80;
        if (alnum || (!pfx.isEmpty() && (c == u'_' || c == u'-')))
            pfx += c.toUpper();
    }
    return isIdPrefix(pfx) ? pfx : QStringLiteral("ROOT");
}

namespace {
const QLatin1String kIdMarkOpen("<!-- ants-roadmap-id-high-water:");
const QLatin1String kIdMarkClose(" -->");

// A pair's key: a prefix, or a prefix's `#S` synthesis counter (ANTS-4500).
bool isIdMarkKey(const QString &key) {
    const QString base = key.endsWith(QLatin1String("#S")) ? key.chopped(2) : key;
    return isIdPrefix(base);
}
}  // namespace

QString formatIdHighWaterMark(const QMap<QString, qint64> &pairs) {
    if (pairs.isEmpty())
        return QString();
    QStringList parts;
    for (auto it = pairs.cbegin(); it != pairs.cend(); ++it)
        parts << it.key() + QLatin1Char('=') + QString::number(it.value());
    return kIdMarkOpen + QLatin1Char(' ') + parts.join(QLatin1Char(' ')) + kIdMarkClose;
}

int headLineWith(const QStringList &lines, QLatin1String needle) {
    const int n = std::min(kGeneratedNoticeWindow, int(lines.size()));
    for (int i = 0; i < n; ++i)
        if (lines.at(i).contains(needle))
            return i;
    return -1;
}

IdHighWaterMark findIdHighWaterMark(const QStringList &lines) {
    IdHighWaterMark mark;
    const int notice = headLineWith(lines, kGeneratedNoticeTag);
    if (notice < 0 || notice + 1 >= lines.size())
        return mark;
    // Trailing whitespace only: a CRLF file's `\r` is not part of the grammar.
    QString line = lines.at(notice + 1);
    while (!line.isEmpty() && line.back().isSpace())
        line.chop(1);
    if (!line.startsWith(kIdMarkOpen))
        return mark;
    mark.present = true;
    mark.line    = notice + 2;

    // § 3.5.1: one space before the pairs, one between, one before `-->`. A
    // line that breaks any of it is ignored whole, so a reader never acts on
    // half a mark.
    if (!line.endsWith(kIdMarkClose) || line.size() <= kIdMarkOpen.size() + kIdMarkClose.size())
        return mark;
    QString body = line.mid(kIdMarkOpen.size(),
                            line.size() - kIdMarkOpen.size() - kIdMarkClose.size());
    if (!body.startsWith(QLatin1Char(' ')))
        return mark;
    body.remove(0, 1);
    QMap<QString, qint64> pairs;
    for (const QString &tok : body.split(QLatin1Char(' '))) {
        const int eq = tok.indexOf(QLatin1Char('='));
        if (eq <= 0)
            return mark;
        const QString key = tok.left(eq);
        const QString num = tok.mid(eq + 1);
        bool ok = !num.isEmpty();
        for (const QChar c : num)
            ok = ok && c >= QLatin1Char('0') && c <= QLatin1Char('9');
        // At most twelve digits: the rebuild raises a row to N and the next
        // allocation adds one, which must not overflow. A real floor is far
        // below this, so a longer value is a corrupt mark.
        ok = ok && num.size() <= 12;
        const qint64 value = ok ? num.toLongLong(&ok) : 0;
        if (!ok || !isIdMarkKey(key) || pairs.contains(key))
            return mark;
        pairs.insert(key, value);
    }
    mark.valid = true;
    mark.pairs = std::move(pairs);
    return mark;
}

// roadmap-format.md § 3.5.3's 21-value enum.
const QSet<QString> &canonicalKinds() {
    static const QSet<QString> k = {
        QStringLiteral("implement"),   QStringLiteral("fix"),
        QStringLiteral("audit-fix"),   QStringLiteral("review-fix"),
        QStringLiteral("doc"),         QStringLiteral("doc-fix"),
        QStringLiteral("refactor"),    QStringLiteral("test"),
        QStringLiteral("chore"),       QStringLiteral("release"),
        QStringLiteral("perf"),        QStringLiteral("security"),
        QStringLiteral("feature"),     QStringLiteral("enhancement"),
        QStringLiteral("investigate"), QStringLiteral("research"),
        QStringLiteral("accessibility"), QStringLiteral("optimize"),
        QStringLiteral("package"),     QStringLiteral("marketing"),
        QStringLiteral("ux"),
    };
    return k;
}

// roadmap-data-model.md § 7.4's normative migration mapping, applied rather
// than restated. The two `perf / …` entries map to their FIRST term, per that
// section: picking the second would silently reclassify performance work.
// `process + tooling` maps to `chore`: `process` is not a kind, so the second
// term decides.
QString mappedKind(const QString &lower) {
    static const QHash<QString, QString> m = {
        {QStringLiteral("improve"),          QStringLiteral("enhancement")},
        {QStringLiteral("docs"),             QStringLiteral("doc")},
        {QStringLiteral("bugfix"),           QStringLiteral("fix")},
        {QStringLiteral("testing"),          QStringLiteral("test")},
        {QStringLiteral("spike"),            QStringLiteral("research")},
        {QStringLiteral("feat"),             QStringLiteral("feature")},
        {QStringLiteral("enhance"),          QStringLiteral("enhancement")},
        {QStringLiteral("perf / fix"),       QStringLiteral("perf")},
        {QStringLiteral("perf / optimize"),  QStringLiteral("perf")},
        {QStringLiteral("tooling"),          QStringLiteral("chore")},
        {QStringLiteral("behaviour-change"), QStringLiteral("enhancement")},
        // ANTS-4065 § 2.1's four additions. They were missing because the
        // survey § 7.4's table was derived from had rxKind()'s own anchor, so
        // every value written inline was invisible to it — `bug` is the single
        // largest unmapped value in the corpus (29) and all 29 write it inline.
        {QStringLiteral("bug"),              QStringLiteral("fix")},
        {QStringLiteral("performance"),      QStringLiteral("perf")},
        {QStringLiteral("process + tooling"), QStringLiteral("chore")},
        {QStringLiteral("audit"),            QStringLiteral("audit-fix")},
    };
    return m.value(lower);
}

// ANTS-4086 — the test trailerValuesIn() applies to a `Kind:` capture. Trim and
// fold first: mappedKind() keys on a lowercased value, and two of its keys carry
// a space and a slash.
bool isRecognisedKind(const QString &raw) {
    const QString k = raw.trimmed().toLower();
    if (k.isEmpty()) return false;
    return canonicalKinds().contains(k) || !mappedKind(k).isEmpty();
}

namespace {
// The `Layman:` and `Source:` normalisation (ANTS-3764, ANTS-4596): stop at a
// following trailer key, trim, drop ONE trailing period for INV-4, trim again.
// The two keys differ only in which keys stop them. The stop is scanned on the
// match's own MASKED twin: a key quoted in a code span is a mention, not a stop
// (ANTS-4504), and re-slicing `masked` at offset+size would read the wrong
// window once a wrapped value has been joined across its line break
// (ANTS-4542). An absent key is left as it is: its value is already empty.
void stopAtKeyAndChopPeriod(TrailerMatch &m, const QRegularExpression &keyStop) {
    if (m.offset < 0) return;
    QString raw = m.value;
    const auto keyAt = matchKeyStop(keyStop, m.maskedValue);
    if (keyAt.hasMatch()) raw = raw.left(keyAt.capturedStart());
    raw = raw.trimmed();
    if (raw.endsWith(QLatin1Char('.'))) raw.chop(1);
    m.value = raw.trimmed();
}
}  // namespace

// ANTS-3808 § 2.2.1 — the normalisation contract. Every step below is the one
// parseBullets() has always applied; the values are returned post-match, NOT as
// raw captures, because the render compares them against the store's columns
// and raw captures would never compare equal — the suppression would never
// fire and this verb would be documented as working while the duplication
// stayed live.
namespace {
TrailerValues trailerValuesMasked(const QString &body, const QString &masked) {
    TrailerValues out;

    // ANTS-4504 — every matcher below runs against `masked`, the
    // length-preserving view maskQuotedRegions(body) gives, in which an inline code span is blanked. A bullet that
    // QUOTES a trailer key is documenting the format, not declaring a value,
    // and the three fixed-length lookbehinds the patterns carry can only see a
    // span that opened one to three characters earlier. Captures are sliced
    // from `body`, never from the mask.
    // ANTS-4065 INV-11 — LAST match, not first. ANTS-4086 — and only among
    // captures the kind vocabulary recognises. See matchLastIn().
    out.kind   = matchLastIn(rxKind(), u"Kind:", Qt::CaseSensitive,
                             body, masked, &isRecognisedKind);
    out.kind.value = out.kind.value.trimmed();

    // ANTS-4065 INV-11 / ANTS-4497 — all five keys take the last match. No
    // predicate on the other four: the vocabulary filter is `kind`'s alone,
    // because only that column has a closed value set. matchLastIn() still
    // prefers a LINE-INITIAL match and falls back to the last mid-line one.
    out.layman = matchLastIn(rxLayman(), u"Layman:",
                             Qt::CaseInsensitive, body, masked);
    stopAtKeyAndChopPeriod(out.layman, rxTrailerKeyAfterLayman());

    // ANTS-4597 — two stops, and the normalisation lands BEFORE the split
    // rather than after it. That order is the whole difference for this key:
    // splitTrailerList() must be handed the finished text, or a following
    // declaration becomes a lane of its own and the last member keeps the
    // sentence period.
    //
    // The second stop is `sentenceStop()`, NOT the end of the line, and that is
    // this key's one departure from `Layman:` above and `Source:` below. Both of
    // those hold free prose, where absorbing a following sentence costs some
    // over-long text; a lane run is one clause, and the surplus is SPLIT into
    // bogus lanes that `subsystem` and `indie_review_partition` then key on.
    // Measured against the live store while writing this: an end-of-line stop
    // repaired 75 of 78 dotted runs and turned three declarations followed by
    // ordinary prose — `Lanes: hooks. Verify the resulting predicate table …` —
    // into a single lane carrying the whole sentence.
    //
    // sentenceStop() is the rule the old `[\\.\\n]` was reaching for and got
    // wrong: a full stop at end-of-value or before whitespace ends it, a dot
    // inside a token (`remotecontrol.cpp`, `.claude/bump.json`) does not. It is
    // already the continuation walk's terminator, so both halves of this key now
    // stop on one rule instead of two. It also subsumes the trailing-period
    // chop the sibling keys do by hand.
    //
    // Both scans run on the match's own MASKED twin (ANTS-4504 / ANTS-4542), so
    // a key or a stop inside a code span cannot end a real value.
    //
    // `lanes.value` is therefore no longer the raw capture — it is the text the
    // split is applied TO, which is exactly what `evidence.value` already means
    // (ANTS-3808 § 2.2.1, whose table row is updated with this change). The two
    // list keys are now symmetric; the asymmetry that row recorded was a
    // consequence of the old first-period stop, not a contract.
    out.lanes = matchLastIn(rxLanes(), u"Lanes:", Qt::CaseSensitive,
                            body, masked);
    if (out.lanes.offset >= 0) {
        QString lnRaw    = out.lanes.value;
        QString lnMasked = out.lanes.maskedValue;
        const auto keyAt = matchKeyStop(rxTrailerKeyAfterLanes(), lnMasked);
        if (keyAt.hasMatch()) {
            lnRaw    = lnRaw.left(keyAt.capturedStart());
            lnMasked = lnMasked.left(keyAt.capturedStart());
        }
        const int stop = sentenceStop(lnMasked);
        if (stop >= 0)
            lnRaw = lnRaw.left(stop);
        out.lanes.value = lnRaw.trimmed();
    }
    out.lanesList = splitTrailerList(out.lanes.value);

    // ANTS-3382 — `evidence.value` is the text the split is applied TO, which
    // for this key is trimmed and period-chopped first. Dots inside paths are
    // kept, so only ONE trailing period goes, and not when the value ends `..`.
    out.evidence = matchLastIn(rxEvidence(), u"Evidence:",
                               Qt::CaseInsensitive, body, masked);
    if (out.evidence.offset >= 0) {
        QString evRaw = out.evidence.value.trimmed();
        if (evRaw.endsWith(QLatin1Char('.')) && !evRaw.endsWith(QStringLiteral("..")))
            evRaw.chop(1);
        out.evidence.value = evRaw;
        out.evidenceList   = splitTrailerList(evRaw);
    }

    // ANTS-3764 — 10 corpus lines write two keys on one line.
    out.source = matchLastIn(rxSource(), u"Source:", Qt::CaseSensitive,
                             body, masked);
    stopAtKeyAndChopPeriod(out.source, rxTrailerKeyAfterSource());

    return out;
}
}  // namespace

TrailerValues trailerValuesIn(const QString &body) {
    return trailerValuesMasked(body, maskQuotedRegions(body));
}

Priority priorityIn(const QString &body) {
    if (!body.contains(QLatin1String("Priority:")))
        return {};
    return priorityMasked(body, maskQuotedRegions(body));
}

std::optional<QString> withoutPriorityLines(const QString &body) {
    if (priorityIn(body).band == 0)
        return body;
    const QStringList lines  = body.split(QLatin1Char('\n'));
    const QStringList masked = maskQuotedRegions(body).split(QLatin1Char('\n'));
    const auto isBlank = [](const QString &line) { return line.trimmed().isEmpty(); };
    QStringList kept;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        if (priorityOfLine(lines.at(i), masked.at(i)).band == 0) {
            kept << lines.at(i);
            continue;
        }
        if (i + 1 == lines.size())
            break;
        if (!isBlank(lines.at(i + 1))) {
            if (!lineBeginsTrailerDecl(masked.at(i + 1)))
                return std::nullopt;
        } else if (kept.isEmpty() || isBlank(kept.last())) {
            ++i;   // one of the two blank lines around a paragraph of its own
        }
    }
    while (!kept.isEmpty() && isBlank(kept.last()))
        kept.removeLast();   // the blank line that stood before a closing one
    return kept.join(QLatin1Char('\n'));
}

const QStringList &trailerFields() {
    static const QStringList f{QStringLiteral("layman"), QStringLiteral("kind"),
                               QStringLiteral("source"), QStringLiteral("lanes"),
                               QStringLiteral("evidence")};
    return f;
}

// ANTS-4079 § 2.5 — see roadmapparse.h.
const QStringList &authoredLinkTypes() {
    static const QStringList t{QStringLiteral("splits-from"), QStringLiteral("blocked-by"),
                               QStringLiteral("duplicate-of"), QStringLiteral("supersedes")};
    return t;
}

QString linkKeyForType(const QString &type) {
    return type.isEmpty() ? QString() : type.left(1).toUpper() + type.mid(1);
}

namespace {
// Group 1-3: the key in whichever of the three shapes matched; group 4: value.
const QRegularExpression &rxLinkLine() {
    static const QRegularExpression rx = [] {
        QStringList keys;
        for (const QString &t : authoredLinkTypes())
            keys << linkKeyForType(t);
        const QString k = QLatin1Char('(') + keys.join(QLatin1Char('|')) + QLatin1Char(')');
        return QRegularExpression(
            QStringLiteral("^[ \\t]*(?:[-*][ \\t]+\\*\\*") + k
            + QStringLiteral("\\*\\*[ \\t]*:|\\*\\*") + k
            + QStringLiteral(":\\*\\*|") + k + QStringLiteral(":)[ \\t]*(.*)$"));
    }();
    return rx;
}

// The ids of a link line, or empty when the value is not a clean id list.
// Besides idTokenPattern(), a letter-led prefix with any number of `-` parts
// is taken, for `PASS-41-5-B`.
QStringList linkIdsIn(QString value) {
    static const QRegularExpression rxId(
        QStringLiteral("^(?:[A-Za-z][A-Za-z0-9_]*(?:-[A-Za-z0-9_]+)+|") +
        idTokenPattern() + QStringLiteral(")$"));
    value = value.trimmed();
    if (value.endsWith(QLatin1Char('.')))
        value.chop(1);
    QStringList ids;
    for (const QString &part : value.split(QLatin1Char(','))) {
        const QString id = part.trimmed();
        if (!rxId.match(id).hasMatch())
            return {};
        ids << id;
    }
    return ids;
}

// The type and ids of one line, or an empty type when it is not a declaration.
QPair<QString, QStringList> linkLine(const QString &line) {
    const auto m = rxLinkLine().match(line);
    if (!m.hasMatch())
        return {};
    QString key = m.captured(1);
    if (key.isEmpty()) key = m.captured(2);
    if (key.isEmpty()) key = m.captured(3);
    const QStringList ids = linkIdsIn(m.captured(4));
    if (ids.isEmpty())
        return {};
    return {key.toLower(), ids};
}
}  // namespace

LinkLines extractLinkLines(const QString &body, bool keepFirstLine) {
    LinkLines out;
    QStringList kept;
    const QStringList lines = body.split(QLatin1Char('\n'));
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const auto decl = (keepFirstLine && i == 0) ? QPair<QString, QStringList>()
                                                    : linkLine(lines.at(i));
        if (decl.first.isEmpty()) {
            kept << lines.at(i);
            continue;
        }
        QStringList &ids = out.byType[decl.first];
        for (const QString &id : decl.second)
            if (!ids.contains(id, Qt::CaseInsensitive))
                ids << id;
    }
    out.body = out.byType.isEmpty() ? body : kept.join(QLatin1Char('\n'));
    return out;
}

ConvertedLinks convertedLinksIn(const QString &body) {
    static const QRegularExpression rxDeps(
        QStringLiteral("^[ \\t]*(?:\\*\\*)?Dependencies:(?:\\*\\*)?[ \\t]*(.*)$"));
    static const QRegularExpression rxSpec(
        QStringLiteral("^[ \\t]*(?:\\*\\*)?Spec:(?:\\*\\*)?[ \\t]*(.*)$"));
    static const QRegularExpression rxPath(
        QStringLiteral("(?:[A-Za-z0-9_.-]+/)*[A-Za-z0-9_-][A-Za-z0-9_.-]*\\.md\\b"));
    ConvertedLinks out;
    for (const QString &line : body.split(QLatin1Char('\n'))) {
        if (const auto m = rxDeps.match(line); m.hasMatch()) {
            for (QString v : m.captured(1).split(QLatin1Char(','))) {
                v = v.trimmed();
                if (v.endsWith(QLatin1Char('.')))
                    v.chop(1);
                v = v.trimmed();
                if (v.isEmpty() || v.compare(QLatin1String("none"), Qt::CaseInsensitive) == 0)
                    continue;
                if (!out.dependencies.contains(v, Qt::CaseInsensitive))
                    out.dependencies << v;
            }
        } else if (const auto s = rxSpec.match(line); s.hasMatch()) {
            for (auto it = rxPath.globalMatch(s.captured(1)); it.hasNext();) {
                const QString path = it.next().captured(0);
                if (!out.specPaths.contains(path))
                    out.specPaths << path;
            }
        }
    }
    return out;
}

bool declaresLinkLine(const QString &text) {
    for (const QString &line : text.split(QLatin1Char('\n')))
        if (!linkLine(line).first.isEmpty())
            return true;
    return false;
}

// ANTS-3808 § 2.1, amended by ANTS-4506 — a TRAILING run of trailer-only lines
// is metadata, not body. § 2.4's render appends its trailer block at the END of
// the bullet; the next parse has no way to tell that block from prose and files
// it into `body`, so the stored body is no longer the residual § 2.1 defines.
// Measured on this project 2026-08-19: one re-migration moved 599 bodies, +458
// gaining a `Kind:` line and +97 a `Source:` line. Stripping the run is what
// makes migrate-then-render an identity on the first cycle rather than a fixed
// point reached on the second.
//
// Three conditions, and each is load-bearing:
//
//  - The TRAILING RUN, not every trailer line. A trailer in the middle of a
//    body is authored prose about the item and stays; the walk stops at the
//    first line that is not a trailer-only line (INV-6's second fixture).
//  - ONE declaration per line. A line carrying a second key is not "nothing but
//    one trailer declaration", and truncating it would lose the second value.
//  - The ONLY line-initial declaration of its key in the body. Without this the
//    residual becomes an INFIX rather than a suffix and § 2.3.1's guarantee
//    fails: a bullet with a stale `Kind: bug` in a continuation and its
//    canonical `Kind: implement.` at the tail would keep only the stale one,
//    § 2.3's presence suppression would fire on it, and the NEXT migration
//    would adopt `bug` — a migrated item rewriting its own column with no
//    consumer write. The `kind` vocabulary rider is no help there, because
//    `bug` is recognised.
//
// The columns are extracted from the FULL body, before this runs: it changes
// what is STORED, never what is read.
QString stripTrailingTrailerLines(const QString &body, PriorityLines priority) {
    if (body.isEmpty())
        return body;
    const QStringList lines = body.split(QLatin1Char('\n'));
    // The priority line to strip: the only one priorityIn() reads, so never a
    // quoted one. -1 for none, for several, and where the caller keeps it.
    qsizetype priorityAt = -1;
    if (priority == PriorityLines::Strip && body.contains(QLatin1String("Priority:"))) {
        const QStringList masked = maskQuotedRegions(body).split(QLatin1Char('\n'));
        int found = 0;
        for (qsizetype i = 0; i < lines.size(); ++i) {
            if (priorityOfLine(lines.at(i), masked.at(i)).band == 0)
                continue;
            ++found;
            priorityAt = i;
        }
        if (found > 1)
            priorityAt = -1;
    }

    // Line-initial declarations per key, over the WHOLE body — the input to the
    // only-declaration condition. A mid-sentence mention is not one, and does
    // not count: it cannot outrank the column on a re-parse either.
    QHash<QString, int> declarations;
    for (const QString &line : lines) {
        const auto m = rxTrailerLineLabel().match(line);
        if (m.hasMatch())
            declarations[m.captured(1)] += 1;
    }

    qsizetype end = lines.size();
    for (; end > 0; --end) {
        const QString &line = lines.at(end - 1);
        if (end - 1 == priorityAt)
            continue;
        const auto m = rxTrailerLineLabel().match(line);
        if (!m.hasMatch())
            break;
        if (declarations.value(m.captured(1)) != 1)
            break;
        if (rxTrailerLabelAnywhere().match(line, m.capturedEnd(0)).hasMatch())
            break;
    }
    if (end == lines.size())
        return body;
    return lines.mid(0, end).join(QLatin1Char('\n'));
}

namespace {
// ANTS-2119's memo, hoisted to file scope by ANTS-5087 so releaseParseMemo()
// can drop it. Still thread_local, so the GUI thread and each dispatch worker
// keep their own; hoisting changes where it can be reached from, not who has
// one. See parseBullets below for what the key is and why.
thread_local QString              s_lastInput;
thread_local QString              s_lastPrefix;
thread_local QString              s_lastPattern;
thread_local QVector<BulletRecord> s_lastResult;
}  // namespace

// ANTS-5087 — drop this thread's memo, reporting whether it held anything.
//
// The memo retains the LAST document parsed on its thread: the text and the
// records, which on this project's own roadmap is over ten megabytes of UTF-16.
// On the GUI thread that is the point — it is re-hit on every keystroke. On a
// dispatch worker it is dead weight the moment the call returns, and nothing
// dropped it, so each worker sat on a copy of the last roadmap it touched for
// the life of the process.
//
// squeeze(), not clear() alone: clear() keeps the capacity, which is the whole
// of what is being held.
bool releaseParseMemo() {
    const bool held = !s_lastInput.isEmpty() || !s_lastResult.isEmpty();
    s_lastInput.clear();
    s_lastInput.squeeze();
    s_lastPrefix.clear();
    s_lastPrefix.squeeze();
    s_lastPattern.clear();
    s_lastPattern.squeeze();
    s_lastResult.clear();
    s_lastResult.squeeze();
    return held;
}

QVector<BulletRecord>
parseBullets(const QString &markdownText, const IdFormat &fmt) {
    // ANTS-2119 (roadmapdialog M-1) — function-local memo, keyed by a
    // (size, ==) guard on the input. parseBullets is the dominant
    // uncached per-render cost (full split('\n') + per-bullet regex +
    // detectRoadmapFormat pre-scan over up to 64 MiB of History-mode archive
    // markdown) and re-runs on every debounced keystroke / filter toggle in
    // renderCardsHtml. The input is identical across consecutive renders of the
    // same document, so the hit rate is ~100%; a content change invalidates it.
    //
    // ANTS-3771 — the DECLARATION is part of the key. It has to be: the same
    // document parsed under a declaration and without one is required to differ
    // (INV-2/INV-3), so a text-only key would hand a fixture that parses both
    // ways the first answer twice, and the test asserting they differ would
    // pass or fail on call order.
    // ANTS-5087 — the four are at file scope above, so releaseParseMemo() can
    // reach them. Nothing else about the memo changed.
    if (markdownText.size() == s_lastInput.size() && markdownText == s_lastInput
        && fmt.prefix == s_lastPrefix && fmt.pattern == s_lastPattern)
        return s_lastResult;

    QVector<BulletRecord> out = parseBulletLines(markdownText.split('\n'), fmt);
    // ANTS-2119 (roadmapdialog M-1) — populate the memo for the next render.
    s_lastInput   = markdownText;
    s_lastPrefix  = fmt.prefix;
    s_lastPattern = fmt.pattern;
    s_lastResult  = out;
    return out;
}

QVector<BulletRecord>
parseBulletLines(const QStringList &lines, const IdFormat &fmt) {
    const CompiledIdFormat decl(fmt);   // ANTS-3771 § 2.5 — once per call
    QVector<BulletRecord> out;
    // ANTS-3808 — the trailer matchers moved out to file scope so
    // trailerValuesIn() could share them. ANTS-3793 — and the rest of the
    // per-bullet grammar followed them into fillBulletRecord(), one level up
    // and for the same reason: the store reader has to produce these records
    // too, and a second copy of this logic is what ANTS-3808's INV-2 forbids.
    // What is left in this loop is what only a DOCUMENT can decide — which
    // format it is in, which section a bullet sits under, and which lines it
    // spans.
    // ANTS-1428 — format detection runs once per parse. On
    // detection of github-task-list, the bullet-line matcher
    // accepts `- [ ]` / `- [x]` shapes and synthesises IDs via
    // FNV-1a 64-bit content-hash when no `**Bold-ID.**` token is
    // present. Native parse path is byte-identical to pre-1428
    // behaviour when format == "ants-v1".
    const QString docFormat = detectRoadmapFormat(lines);
    // ANTS-1530 — `pass-headings` is a fundamentally different
    // shape (bullets come from #### headings, not `- ` lines), so
    // it routes to a dedicated parser instead of slotting into the
    // main loop. Returns immediately; the rest of parseBullets
    // never sees pass-headings input.
    if (docFormat == QStringLiteral("pass-headings")) {
        return parsePassHeadingBullets(lines);
    }
    const bool isGfm = (docFormat == QStringLiteral("github-task-list"));

    bool currentSectionComplete = false;
    // ANTS-1239 — the walk slugs headings in the same document order as the
    // dialog's, so the Nth "Performance" h3 gets the same slug in both.
    // ANTS-1154-INV-5 — it tracks the most recent ## or ### heading so each
    // bullet is attributed to its section without a second walk.
    RoadmapIndex::SectionWalk walk(lines);
    int i = 0;
    while (i < lines.size()) {
        const int level = walk.step(i);
        if (level < 0) { ++i; continue; }   // a quoted line
        const QString &raw = lines[i];
        if (isSectionLevel(level)) {
            currentSectionComplete = isGfm && headingIsComplete(walk.heading());
            ++i;
            continue;
        }
        // Top-level bullet: `^- ` or `^* ` (two-space indent is a
        // continuation, not a bullet).
        const bool isBullet = raw.startsWith(QStringLiteral("- ")) ||
                              raw.startsWith(QStringLiteral("* "));
        if (!isBullet) { ++i; continue; }
        QString head = raw.mid(2);
        QString status;
        QString anchorValue;       // ANTS-1428 — caret anchor at line end

        // ANTS-1428 / Tier 1 GFM branch. When the document is in
        // github-task-list format AND this line starts with the
        // checkbox token, parse via the adapter; otherwise fall
        // through to the native emoji-prefix path. Native mode
        // (docFormat == "ants-v1") never engages the GFM branch.
        const bool gfmHere = isGfm &&
            (head.startsWith(QStringLiteral("[ ]")) ||
             head.startsWith(QStringLiteral("[x]")) ||
             head.startsWith(QStringLiteral("[X]")));
        if (gfmHere) {
            const QChar boxCh = head.at(1);
            status = gfmStatusFromCheckbox(boxCh);
            head.remove(0, 3);
            while (!head.isEmpty() && head.front().isSpace())
                head.remove(0, 1);
            // Inline emoji prefix wins over checkbox state (INV-4).
            QString inlineStatus;
            if (stripInlineEmoji(head, inlineStatus)) {
                status = inlineStatus;
            }
            // Heading `(COMPLETE)` inheritance — bullets in a
            // marked-complete section inherit ✅ unless an inline
            // emoji override won above. Here and not in
            // fillBulletRecord(): the heading is the document's, and a
            // bullet read on its own has no section to inherit from.
            if (status == QStringLiteral("📋") &&
                currentSectionComplete) {
                status = QStringLiteral("✅");
            }
            // Extract caret anchor (if any) from the line. We
            // look at the raw line (not the post-emoji-strip
            // head) so trailing anchors after body text still
            // match.
            anchorValue = extractCaretAnchor(raw);
        } else {
            // Native path. The strip's FAILURE is the skip, and that is the
            // rule ANTS-3793 § 2.1.2 leans on from the other side: a head line
            // carrying no status marker yields no record at all. A `dropped`
            // item carries 🚫 (ANTS-4977), so it is read like any other.
            if (!stripInlineEmoji(head, status)) {
                ++i;
                continue;
            }
        }

        BulletRecord rec;
        rec.status = status;
        rec.sectionHeading = walk.heading();
        rec.sectionLevel = walk.level();
        if (!walk.heading().isEmpty()) {
            rec.sectionSlug = walk.slug();
        }
        rec.anchor = anchorValue;

        // Collect the bullet body — first line + subsequent indented
        // continuation lines — then let the shared grammar fill everything
        // the bullet's own text decides.
        const int bulletIdx = i;   // ANTS-3764 — span start, before the walk
        QString prose;
        const QString body = collectBulletBody(lines, i, head, &prose);
        fillBulletRecord(rec, head, body, gfmHere, decl);
        rec.bodyProse = prose;   // ANTS-4557 — the body without its head line

        // ANTS-3764 — the span. `i` is the index of the first line that is
        // NOT part of this bullet on every exit from the walk above, so the
        // 1-based inclusive last line is `i` itself; absorbed blank lines are
        // always interior (the walk only absorbs one when an indented
        // continuation follows), so no trailing blank is ever claimed.
        rec.firstLine = bulletIdx + 1;
        rec.lastLine  = i;

        out.append(rec);
    }
    return out;
}

std::optional<BulletRecord> parseAntsV1Bullet(const QString &bulletText,
                                              const IdFormat &fmt) {
    return parseAntsV1Bullet(bulletText.split('\n'), fmt);
}

std::optional<BulletRecord> parseAntsV1Bullet(const QStringList &lines,
                                              const IdFormat &fmt) {
    if (lines.isEmpty())
        return std::nullopt;
    const QString &raw = lines.front();
    // Same two markers the document walk accepts, and deliberately not a
    // relaxed version of them: a caller handing this function a line the walk
    // would have skipped must get the walk's answer.
    if (!raw.startsWith(QStringLiteral("- ")) &&
        !raw.startsWith(QStringLiteral("* ")))
        return std::nullopt;
    QString head = raw.mid(2);
    QString status;
    if (!stripInlineEmoji(head, status))
        return std::nullopt;   // no status marker — see the header comment

    BulletRecord rec;
    rec.status = std::move(status);
    int i = 0;
    QString prose;
    const QString body = collectBulletBody(lines, i, head, &prose);
    // ANTS-3771 — `fmt` is taken so INV-6 is testable. `gfmHere` is false here
    // by construction, so the declaration cannot reach the branch it governs;
    // that is the invariant, stated as code rather than as a promise.
    // ANTS-6648 — and so it is not compiled: the store read calls this once per
    // item, and compiling a pattern nothing reads cost a regex build each time.
    Q_UNUSED(fmt);
    static const CompiledIdFormat kUndeclared{IdFormat{}};
    fillBulletRecord(rec, head, body, /*gfmHere=*/false, kUndeclared);
    rec.bodyProse = std::move(prose);   // ANTS-4557 — same field, same rule, store side
    return rec;
}

QString escapeTableCell(const QString &text) {
    QString out;
    out.reserve(text.size() + 8);
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar c = text.at(i);
        if (c == QLatin1Char('|')) {
            out += QLatin1String("\\|");
        } else if (c == QLatin1Char('\\') && i + 1 < text.size() &&
                   (text.at(i + 1) == QLatin1Char('\\') ||
                    text.at(i + 1) == QLatin1Char('|'))) {
            out += QLatin1String("\\\\");
        } else {
            out += c;
        }
    }
    return out;
}

QStringList tableRowCells(const QString &line) {
    QString t = line.trimmed();
    if (t.startsWith(QLatin1Char('|'))) t.remove(0, 1);
    QStringList out;
    QString cur;
    bool endedOnPipe = false;
    for (qsizetype i = 0; i < t.size(); ++i) {
        const QChar c = t.at(i);
        endedOnPipe = false;
        if (c == QLatin1Char('\\') && i + 1 < t.size() &&
            (t.at(i + 1) == QLatin1Char('\\') || t.at(i + 1) == QLatin1Char('|'))) {
            cur += t.at(i + 1);
            ++i;
        } else if (c == QLatin1Char('|')) {
            out.append(cur.trimmed());
            cur.clear();
            endedOnPipe = true;
        } else {
            cur += c;
        }
    }
    if (!endedOnPipe) out.append(cur.trimmed());
    return out;
}
}  // namespace RoadmapParse
