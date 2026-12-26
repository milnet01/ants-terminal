// ANTS-3662 — see speclint.h.

#include "speclint.h"

#include <algorithm>

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QPair>
#include <QRegularExpression>
#include <QSet>
#include <QVector>

#include "markdownscan.h"
#include "roadmapparse.h"
#include "specparse.h"

namespace SpecLint {
namespace {

// The two tombstone forms, given as literal anchored regexes because "begins
// with an italic marker" is not parser-decidable — it leaves open whether any
// leading italic run counts, whether the id is constrained, and whether the
// separator is an em dash or a hyphen (spec INV-3). `—` is U+2014.
//
// `*moved to <ID>*` is observed a dozen times in ANTS-3636. `*withdrawn — …*`
// had ZERO corpus occurrences when this shipped: it is introduced by the spec,
// because /write-spec sanctions withdrawal ("Withdraw or annotate; never
// renumber") while defining no syntax for it. Its fixture row exists so the
// invented form cannot ship unexercised.
bool isTombstone(const QString &body) {
    static const QRegularExpression movedRe(
        QStringLiteral(R"(^\*moved to ([A-Z]+-\d+)\*)"));
    static const QRegularExpression withdrawnRe(
        QStringLiteral(R"(^\*withdrawn — (.+?)\*)"));
    // ANTS-4351 — join the body onto one logical line before matching, which
    // is what a reader does. `.` does not cross a newline, so a hard-wrapped
    // tombstone was not exempt and came back as `invariant_no_test` — byte
    // for byte the finding a genuinely untested invariant gets. The natural
    // reading of that is "my vocabulary is wrong" rather than "my line
    // wrapping is wrong", and one reporting project spent three attempts on
    // it before this project reproduced it independently the same day.
    //
    // The anchors stay anchored at the START of the joined body, so this
    // widens the LAYOUT the forms accept and not the forms themselves: prose
    // that merely discusses a withdrawal is still a live invariant that owes
    // a test.
    static const QRegularExpression wsRun(QStringLiteral(R"(\s+)"));
    const QString b = body.trimmed().replace(wsRun, QStringLiteral(" "));
    return movedRe.match(b).hasMatch() || withdrawnRe.match(b).hasMatch();
}

// A fixed vocabulary, not a shape test: `QProcess` and `docs/standards/specs.md`
// are code spans too, and a rule like "contains a slash or a dash" fires on
// both (spec § 2.1).
const QSet<QString> &commandWords() {
    static const QSet<QString> v = {
        QStringLiteral("grep"),   QStringLiteral("rg"),      QStringLiteral("git"),
        QStringLiteral("ls"),     QStringLiteral("find"),    QStringLiteral("ctest"),
        QStringLiteral("cmake"),  QStringLiteral("ninja"),   QStringLiteral("make"),
        QStringLiteral("pytest"), QStringLiteral("python"),  QStringLiteral("python3"),
        QStringLiteral("node"),   QStringLiteral("npm"),     QStringLiteral("bash"),
        QStringLiteral("sh"),     QStringLiteral("sed"),     QStringLiteral("awk"),
        QStringLiteral("wc"),     QStringLiteral("cat"),     QStringLiteral("head"),
        QStringLiteral("tail"),   QStringLiteral("diff"),    QStringLiteral("jq"),
        QStringLiteral("curl"),   QStringLiteral("test"),
    };
    return v;
}

bool isCommandSpan(const QString &content) {
    QString s = content.trimmed();
    if (s.startsWith(QLatin1String("$ "))) s = s.mid(2).trimmed();
    static const QRegularExpression kSpace(QStringLiteral(R"(\s)"));
    const int sp = s.indexOf(kSpace);
    // ANTS-6765 — a command takes an argument. A lone word is an identifier
    // as often as not: ANTS-2094's clause ends on the field `head`.
    return sp > 0 && commandWords().contains(s.left(sp));
}

// True when the clause contains a command-shaped code span and no alphanumeric
// character follows the LAST such span — § 1e's "states nothing it should
// return", read literally. Trailing punctuation is not an expectation; a digit
// or letter is.
//
// Deliberately NOT keyed on the `→` arrow: that is the corpus's habit, not a
// documented convention (docs/standards/specs.md does not mention it), so a
// check keyed on it would report every clause written before the habit formed.
bool isCommandWithoutExpectation(const QString &clause) {
    if (clause.isEmpty()) return false;
    const QStringList lines = clause.split(QLatin1Char('\n'));
    const QVector<bool> noFence(lines.size(), false);

    // Flat offset of each line's first character, so a span's (line, col) can be
    // compared against the rest of the clause as one string.
    QVector<int> lineStart(lines.size(), 0);
    for (int i = 1; i < lines.size(); ++i)
        lineStart[i] = lineStart[i - 1] + lines[i - 1].size() + 1;

    int lastEnd = -1;
    const auto spans = MarkdownScan::codeSpans(lines, noFence);
    for (const auto &s : spans) {
        if (s.startLine < 0 || s.startLine >= lines.size()) continue;
        if (s.endLine < 0 || s.endLine >= lines.size()) continue;
        QString content;
        if (s.startLine == s.endLine) {
            content = lines[s.startLine].mid(s.startCol, s.endCol - s.startCol);
        } else {
            content = lines[s.startLine].mid(s.startCol);
            for (int l = s.startLine + 1; l < s.endLine; ++l)
                content += QLatin1Char(' ') + lines[l];
            content += QLatin1Char(' ') + lines[s.endLine].left(s.endCol);
        }
        if (isCommandSpan(content))
            lastEnd = lineStart[s.endLine] + s.endCol + s.delimLen;
    }
    if (lastEnd < 0) return false;

    const QString tail = clause.mid(lastEnd);
    for (const QChar &c : tail)
        if (c.isLetterOrNumber()) return false;
    return true;
}

bool isTableRow(const QString &line) {
    const QString s = line.trimmed();
    return s.startsWith(QLatin1Char('|')) && s.size() > 1;
}

// ANTS-4127 — the spec's own `**Status:**` reduced to the single word § 2.5's
// table keys on. THREE steps, not one, because the corpus needs all three:
// a value may open bold (`**considered / shelved (2026-07-19, user decision)`)
// and routinely carries trailing punctuation (`accepted (2026-05-27),`). The
// literal first word is `**considered` and `accepted,`, which match no row and
// fall to the catch-all — filing a CANDIDATE where a FINDING was required,
// silently, because the catch-all absorbs them.
//
// Truncating at the first character outside `[a-z0-9]` is also what makes "first
// word" implicit: no split is needed, and `v1 shipped 2026-05-13` yields `v1`.
QString statusWord(const QString &status) {
    QString s = status.trimmed();
    int lead = 0;
    while (lead < s.size() && s.at(lead) == QLatin1Char('*')) ++lead;
    s = s.mid(lead).toLower();
    int n = 0;
    while (n < s.size()) {
        const QChar c = s.at(n);
        if ((c >= QLatin1Char('a') && c <= QLatin1Char('z')) ||
            (c >= QLatin1Char('0') && c <= QLatin1Char('9')))
            ++n;
        else
            break;
    }
    return s.left(n);
}

// The only two vocabularies § 2.5's table names. Everything else — including an
// absent Status, which many specs of this corpus carry — falls to the catch-all
// and is a CANDIDATE. That row is the one doing the real work: an unrecognised word
// is the common case, not the exotic one, and it must never reach FINDING.
const QSet<QString> &shippedStatusWords() {
    static const QSet<QString> v = {
        QStringLiteral("shipped"), QStringLiteral("implemented"),
        QStringLiteral("v1"),
    };
    return v;
}

// Abandoned on purpose: the spec is skipped BEFORE either check, so it yields
// nothing at all and contributes nothing to `surfacesResolved`. Per-spec rather
// than per-check, or the Status-proof wiring check fires on work nobody intends
// to finish and reports it as drift forever.
const QSet<QString> &abandonedStatusWords() {
    static const QSet<QString> v = {
        QStringLiteral("superseded"), QStringLiteral("considered"),
    };
    return v;
}

QString collapseWs(const QString &s) {
    static const QRegularExpression ws(QStringLiteral(R"(\s+)"));
    return s.trimmed().replace(ws, QStringLiteral(" "));
}

// ANTS-4345 — the number prefix of a normalised heading, if it has one.
// `## 6. Tests` yes, `## Cold-eyes loop log` no. A required-section entry is
// matched EXACTLY when it carries a number and by NAME when it does not, which
// lets one matcher serve two standards: the global config repo fixes its
// numbering 1..12 and treats the number as part of a section's identity, while
// this project's standard never fixes numbers at all — its optional sections
// are inserted wherever they read best, shifting every heading after them.
bool headingIsNumbered(const QString &normalisedHeading) {
    static const QRegularExpression re(
        QStringLiteral(R"(^#{2,6}\s+\d+(?:\.\d+)*\.?\s+\S)"));
    return re.match(normalisedHeading).hasMatch();
}

// The name half of a normalised heading: `## 6. Tests` -> `Tests`.
// Returns the trimmed input unchanged when it does not look like a heading, so
// a malformed entry degrades to an exact comparison rather than to a wildcard.
QString sectionNameOf(const QString &normalisedHeading) {
    static const QRegularExpression re(
        QStringLiteral(R"(^#{2,6}\s+(?:\d+(?:\.\d+)*\.?\s+)?(\S.*)$)"));
    const auto m = re.match(normalisedHeading);
    return m.hasMatch() ? m.captured(1).trimmed() : normalisedHeading.trimmed();
}

// Does a normalised heading satisfy one required entry? A numbered entry is
// matched exactly, or under ANTS-4738's prefix matching by a heading that
// continues it after a non-alphanumeric boundary (`## 6. Test` does not match
// `## 6. Tests`); an unnumbered entry is matched by name (ANTS-4345).
bool headingSatisfies(const QString &heading, const QString &want,
                      bool prefixMatch) {
    if (!headingIsNumbered(want))
        return sectionNameOf(heading) == sectionNameOf(want);
    if (heading == want) return true;
    return prefixMatch && heading.size() > want.size() &&
           heading.startsWith(want) &&
           !heading.at(want.size()).isLetterOrNumber();
}

// A heading line as the section check compares it: `## 6. Tests`, or empty.
QString normalisedHeading(const QString &line) {
    const MarkdownScan::AtxHeading h = MarkdownScan::atxHeading(line);
    return h.level > 0 ? collapseWs(QString(h.level, QLatin1Char('#')) +
                                    QLatin1Char(' ') + h.text)
                       : QString();
}

// The id an invariant anchor line declares, in either form, or empty.
QString anchorId(const QString &line) {
    static const QRegularExpression bulletAnchorRe(
        QStringLiteral("^ {0,3}") + SpecParse::invBulletAnchorPattern());
    static const QRegularExpression rowAnchorRe(
        QStringLiteral("^ {0,3}") + SpecParse::invRowAnchorPattern());
    auto m = bulletAnchorRe.match(line);
    if (!m.hasMatch()) m = rowAnchorRe.match(line);
    return m.hasMatch() ? m.captured(1) : QString();
}

int invNumber(const QString &id) {
    static const QRegularExpression re(QStringLiteral(R"(^INV-(\d+))"));
    const auto m = re.match(id);
    return m.hasMatch() ? m.captured(1).toInt() : -1;
}

// The Tests section as [header, end) 0-based, or {-1, -1}. Strict before loose,
// the same order the Invariants header uses and for the same reason: a document
// carrying both a real Tests section and a heading that merely mentions tests
// must take the real one.
QPair<int, int> testsSectionRange(const QStringList &lines,
                                  const QVector<bool> &fence) {
    static const QRegularExpression testsHdrRe(
        QStringLiteral(R"(^ {0,3}##\s+(?:\d+\.\s+)?[Tt]ests\b)"));
    static const QRegularExpression testsHdrLooseRe(
        QStringLiteral(R"(^ {0,3}##\s+(?:\d+\.\s+)?[^\n]*\b[Tt]ests\b)"));
    int hdr = -1;
    for (int i = 0; i < lines.size() && hdr < 0; ++i) {
        if (i < fence.size() && fence[i]) continue;
        if (testsHdrRe.match(lines[i]).hasMatch()) hdr = i;
    }
    for (int i = 0; i < lines.size() && hdr < 0; ++i) {
        if (i < fence.size() && fence[i]) continue;
        if (testsHdrLooseRe.match(lines[i]).hasMatch()) hdr = i;
    }
    if (hdr < 0) return {-1, -1};
    int end = lines.size();
    for (int i = hdr + 1; i < lines.size(); ++i) {
        if (i < fence.size() && fence[i]) continue;
        if (MarkdownScan::atxHeading(lines[i]).level == 2) { end = i; break; }
    }
    return {hdr, end};
}

// ANTS-7836 — the "What checks this" coverage table's section, as
// [header, end) 0-based, or {-1, -1}.
QPair<int, int> checksSectionRange(const QStringList &lines,
                                   const QVector<bool> &fence) {
    static const QRegularExpression hdrRe(
        QStringLiteral(R"(^ {0,3}##\s+(?:\d+\.\s+)?what checks this\b)"),
        QRegularExpression::CaseInsensitiveOption);
    int hdr = -1;
    for (int i = 0; i < lines.size() && hdr < 0; ++i) {
        if (i < fence.size() && fence[i]) continue;
        if (hdrRe.match(lines[i]).hasMatch()) hdr = i;
    }
    if (hdr < 0) return {-1, -1};
    int end = lines.size();
    for (int i = hdr + 1; i < lines.size(); ++i) {
        if (i < fence.size() && fence[i]) continue;
        if (MarkdownScan::atxHeading(lines[i]).level == 2) { end = i; break; }
    }
    return {hdr, end};
}

// ANTS-5537 — what the scope rules need to know about one document, computed
// once per check() rather than once per finding.
struct Layout {
    QStringList   lines;
    QVector<bool> fence;
    bool          stamped = false;
    QPair<int, int> tests{-1, -1};
    QPair<int, int> checks{-1, -1};

    explicit Layout(const QString &text)
        : lines(text.split(QLatin1Char('\n'))),
          fence(MarkdownScan::fenceMask(lines)),
          tests(testsSectionRange(lines, fence)),
          checks(checksSectionRange(lines, fence)) {
        // Any N counts (spec § 2.4): the stamp says the spec was written under
        // a format standard, and nothing compares it with the current version.
        static const QRegularExpression stampRe(
            QStringLiteral(R"(^<!-- ants-spec-format: [0-9]+ -->\s*$)"));
        for (int i = 0; i < lines.size() && !stamped; ++i)
            stamped = !(i < fence.size() && fence[i]) &&
                      stampRe.match(lines[i]).hasMatch();
    }

    bool fenced(int i) const { return i < fence.size() && fence[i]; }

    // An invariant's block, as 1-based [first, last]: its anchor line to the
    // line before the next anchor or heading, or to the end. A fenced line ends
    // nothing; a table-form invariant's block is its row.
    QPair<int, int> block(int anchorLine) const {
        const int i = anchorLine - 1;
        if (i < 0 || i >= lines.size()) return {0, -1};
        if (lines[i].trimmed().startsWith(QLatin1Char('|')))
            return {anchorLine, anchorLine};
        int j = i + 1;
        for (; j < lines.size(); ++j) {
            if (fenced(j)) continue;
            if (!normalisedHeading(lines[j]).isEmpty() ||
                !anchorId(lines[j]).isEmpty())
                break;
        }
        return {anchorLine, j};
    }
};

bool anyTouched(const DiffScope &d, int first, int last) {
    for (int l = first; l <= last; ++l)
        if (d.touched.contains(l)) return true;
    return false;
}

// Spec § 2.4's per-kind table. The caller has already answered for an inactive
// scope, a new file and a stamped document.
bool inDiff(const DocFinding::Finding &f, const Layout &L,
            const Options &opts) {
    const DiffScope &d = opts.diff;
    const QString &k = f.kind;
    if (k == QLatin1String("invariant_no_test") ||
        k == QLatin1String("command_test_no_expectation") ||
        k == QLatin1String("test_surface_absent") ||
        k == QLatin1String("test_surface_unresolved") ||
        k == QLatin1String("test_surface_unwired")) {
        const auto b = L.block(f.line);
        return anyTouched(d, b.first, b.second);
    }
    if (k == QLatin1String("invariant_id_gap")) {
        // Per gap, reading `added`, never `touched`: a deletion's neighbours
        // are touched but were not added, and a reworded anchor is removed and
        // added under one number.
        const int missing =
            invNumber(f.extra.value(QStringLiteral("invariant")).toString());
        QSet<int> removedNums, addedNums;
        for (const QString &line : d.removed) {
            const int n = invNumber(anchorId(line));
            if (n >= 0) removedNums.insert(n);
        }
        for (const int l : d.added) {
            if (l < 1 || l > L.lines.size() || L.fenced(l - 1)) continue;
            const int n = invNumber(anchorId(L.lines[l - 1]));
            if (n >= 0) addedNums.insert(n);
        }
        if (missing >= 0 && removedNums.contains(missing) &&
            !addedNums.contains(missing))
            return true;
        return f.line > 0 && d.added.contains(f.line);
    }
    if (k == QLatin1String("missing_section")) {
        const QString want = f.extra.value(QStringLiteral("section")).toString();
        for (const QString &line : d.removed) {
            const QString h = normalisedHeading(line);
            if (!h.isEmpty() && headingSatisfies(h, want, opts.sectionsPrefixMatch))
                return true;
        }
        return false;
    }
    const bool testsTouched =
        L.tests.first >= 0 && anyTouched(d, L.tests.first + 1, L.tests.second);
    if (k == QLatin1String("test_coverage_gap")) {
        const auto b = L.block(f.line);
        const bool tableTouched =
            L.checks.first >= 0 && anyTouched(d, L.checks.first + 1, L.checks.second);
        return testsTouched || tableTouched || anyTouched(d, b.first, b.second);
    }
    if (k == QLatin1String("test_coverage_unverifiable")) return testsTouched;
    if (k == QLatin1String("loop_row_no_outcome") ||
        k == QLatin1String("header_status_unknown") ||
        k == QLatin1String("header_kind_unknown") ||
        k == QLatin1String("header_field_empty") ||
        k == QLatin1String("header_layman_absorbed") ||
        k == QLatin1String("filename_id_mismatch") ||
        k == QLatin1String("duplicate_invariant"))
        return d.touched.contains(f.line);
    // No line caused it, so only a new or stamped document reports it.
    if (k == QLatin1String("header_layman_missing")) return false;
    // A kind the table does not name reports in full until someone writes its
    // rule, rather than vanishing from a scoped run.
    return true;
}

bool inDiffFull(const DocFinding::Finding &f, const Layout &L,
                const Options &opts) {
    if (!opts.diff.active) return false;
    if (opts.diff.fileNew || L.stamped) return true;
    return inDiff(f, L, opts);
}

}  // namespace

QSet<QString> wiredTestDirs(const QString &cmakeText, const QSet<QString> &existing) {
    static const QRegularExpression re(
        QStringLiteral(R"(tests/features/([a-z0-9_]+)/test_[a-z0-9_]+\.(?:cpp|sh|py)\b)"));
    // ANTS-6652 — a comment does not wire a test: commenting a source out is
    // how a test is unwired. A `#` inside a quoted argument is text.
    // ANTS-7032 — read as CMake does, across lines: a quoted argument may span
    // lines, and `#[[ ]]` (with any run of `=` between the brackets) is a
    // comment that may too. Comments are blanked, keeping their line breaks.
    QString code;
    code.reserve(cmakeText.size());
    const qsizetype n = cmakeText.size();
    bool quoted = false;
    for (qsizetype i = 0; i < n;) {
        const QChar c = cmakeText.at(i);
        if (c == QLatin1Char('\\')) {
            code += cmakeText.mid(i, 2);
            i += 2;
            continue;
        }
        if (c == QLatin1Char('"')) quoted = !quoted;
        if (quoted || c != QLatin1Char('#')) {
            code += c;
            ++i;
            continue;
        }
        qsizetype end = cmakeText.indexOf(QLatin1Char('\n'), i);
        qsizetype k = i + 1;
        if (k < n && cmakeText.at(k) == QLatin1Char('[')) {
            const qsizetype open = ++k;
            while (k < n && cmakeText.at(k) == QLatin1Char('=')) ++k;
            const qsizetype eq = k - open;
            if (k < n && cmakeText.at(k) == QLatin1Char('[')) {
                const QString closer = QLatin1Char(']') +
                    QString(eq, QLatin1Char('=')) + QLatin1Char(']');
                end = cmakeText.indexOf(closer, k + 1);
                if (end >= 0) end += closer.size();
            }
        }
        if (end < 0) end = n;
        for (; i < end; ++i)
            code += cmakeText.at(i) == QLatin1Char('\n') ? QChar(QLatin1Char('\n'))
                                                         : QChar(QLatin1Char(' '));
    }
    QSet<QString> wired;
    auto it = re.globalMatch(code);
    while (it.hasNext()) {
        const QString name = it.next().captured(1);
        if (existing.contains(name)) wired.insert(name);
    }
    return wired;
}

QSet<int> invariantNumbers(const QString &text) {
    static const QRegularExpression anchorRe(
        QStringLiteral(R"(^ {0,3}(?:-\s+\*\*|\|\s*)()") +
            SpecParse::invIdPattern() + QLatin1Char(')'),
        QRegularExpression::MultilineOption);
    QSet<int> out;
    auto it = anchorRe.globalMatch(text);
    while (it.hasNext()) out.insert(invNumber(it.next().captured(1)));
    return out;
}

QStringList parseRequiredSections(const QString &standardText,
                                  bool *prefixMatch) {
    if (prefixMatch) *prefixMatch = false;
    const QStringList lines = standardText.split(QLatin1Char('\n'));
    // ANTS-4738 — the marker may carry `: prefix`, which asks for the numbered
    // entries to match on their `## N. Name` prefix so a trailing qualifier
    // passes. Verbatim stays the default: loosening it silently would weaken
    // every corpus already relying on the exact match.
    static const QRegularExpression markerRe(
        QStringLiteral(R"(<!--\s*required-sections(\s*:\s*prefix)?\s*-->)"));
    int marker = -1;
    for (int i = 0; i < lines.size(); ++i) {
        const auto m = markerRe.match(lines[i]);
        if (m.hasMatch()) {
            marker = i;
            if (prefixMatch) *prefixMatch = m.capturedLength(1) > 0;
            break;
        }
    }
    if (marker < 0) return {};

    QStringList out;
    QChar closer;
    int   closerRun = 0;   // ANTS-4820 — the opener's run length
    for (int i = marker + 1; i < lines.size(); ++i) {
        if (closer.isNull()) {
            closer = MarkdownScan::fenceOpenerChar(lines[i], 3, &closerRun);
            // A non-blank line before the fence means the marker was not
            // introducing one: no block, so no list (the skip signal).
            if (closer.isNull() && !lines[i].trimmed().isEmpty()) return {};
            continue;
        }
        // ANTS-4820 — CommonMark § 4.5: a shorter run does not close.
        if (MarkdownScan::fenceCloses(lines[i], closer, closerRun)) break;
        const QString h = lines[i].trimmed();
        if (!h.isEmpty()) out.append(h);
    }
    return out;
}

// The per-kind check blocks of check(), each writing through `add`.
namespace {

// ANTS-4127 — `extra` carries the per-kind detail (`invariant`, `surface`,
// `spec_status`); it is empty for every kind that predates it, and
// DocFinding::toJson emits nothing for an empty one.
struct Sink {
    Result        &r;
    const QString &relPath;
    int            maxFindings;
    int            emitted = 0;

    void operator()(const QString &kind, int line, const QString &msg,
                    bool autoFixable = false, const QJsonObject &extra = {}) {
        if (r.findings.size() >= maxFindings) {
            r.truncated = true;
            return;
        }
        DocFinding::Finding f;
        f.verb          = QStringLiteral("spec_lint");
        f.kind          = kind;
        f.file          = relPath;
        f.line          = line;
        f.message       = msg;
        f.autoFixable   = autoFixable;
        f.extra         = extra;
        f.emissionIndex = emitted++;
        r.findings.append(f);
    }
};

// ANTS-6160 — the widest "INV-a to INV-b" the coverage check expands.
constexpr int kMaxExpandedRange = 500;

struct InvId {
    int n = 0;
    QString letter;
    QString id;
};

// --- missing_section (gated on an injected list) ----------------------
// `line:0` is document scope per ANTS-3664 § 2.1, which is exactly what
// "this document lacks a section" means — the heading scan has no entry for
// a heading that is absent.
void checkMissingSections(const QStringList &lines, const QVector<bool> &fence,
                          const Options &opts, Result &r, Sink &add) {
    if (opts.requiredSections.isEmpty()) return;

    // The headings outside fenced code, normalised to `## N. Name`.
    QStringList headingLines;
    for (int i = 0; i < lines.size(); ++i) {
        if (i < fence.size() && fence[i]) continue;
        const QString h = normalisedHeading(lines[i]);
        if (!h.isEmpty()) headingLines.append(h);
    }

    r.sectionsChecked = true;
    // ANTS-4739 — a document may exempt itself, mirroring the
    // `invariant-id-base` opt-out in checkIdGaps and doc_integrity's
    // suppressed-heading case. A mixed corpus otherwise reports the same
    // permanent rows forever: specs written before the project adopted its
    // section run, plus build plans and ledgers that are not specs at all
    // but live in the specs dir. A reader re-triages that residue on every
    // run to find the few rows that are new, which is the failure the check
    // exists to prevent — noise is where a real finding hides.
    //
    // Outside fenced code, so an example quoted in prose cannot exempt the
    // document quoting it.
    static const QRegularExpression exemptRe(
        QStringLiteral(R"(^ {0,3}<!--\s*spec-lint:\s*no-required-sections\s*-->\s*$)"));
    for (int i = 0; i < lines.size(); ++i) {
        if (i < fence.size() && fence[i]) continue;
        if (exemptRe.match(lines[i]).hasMatch()) { r.sectionsExempt = true; break; }
    }
    // ANTS-4345 / ANTS-4738 — headingSatisfies() is the one matcher, so
    // the scope rule for a removed heading (ANTS-5537) cannot disagree
    // with this check about what satisfies an entry.
    for (const QString &req : opts.requiredSections) {
        const QString want = collapseWs(req);
        const bool found = std::any_of(
            headingLines.cbegin(), headingLines.cend(),
            [&](const QString &h) {
                return headingSatisfies(h, want, opts.sectionsPrefixMatch);
            });
        if (!found && !r.sectionsExempt)
            add(QStringLiteral("missing_section"), 0,
                QStringLiteral("required section is absent: %1").arg(want),
                false,
                opts.diff.active
                    ? QJsonObject{{QStringLiteral("section"), want}}
                    : QJsonObject{});
    }
}

// --- ANTS-5511: the header block ---------------------------------------
// The union of both lifecycles and the plan vocabulary: this verb serves projects
// under either standard, and a directory it walks may hold plans. The words the
// surface checks already sort on count too, or the two would disagree.
bool knownStatus(const QString &value) {
    const QString word = statusWord(value);
    if (word == QLatin1String("accepted") || word == QLatin1String("done") ||
        shippedStatusWords().contains(word) ||
        abandonedStatusWords().contains(word))
        return true;
    // Two-word entries, which statusWord cuts at the space.
    static const QStringList twoWords = {
        QStringLiteral("spec draft"), QStringLiteral("not started"),
        QStringLiteral("in progress"),
    };
    QString s = value.trimmed().toLower();
    while (s.startsWith(QLatin1Char('*'))) s.remove(0, 1);
    return std::any_of(twoWords.cbegin(), twoWords.cend(), [&s](const QString &p) {
        return s.startsWith(p) &&
               (s.size() == p.size() || !s.at(p.size()).isLetterOrNumber());
    });
}

// Everything above the first `## ` heading, as spec-format.md § 3.2 scopes it.
//
// ANTS-6613 — not built on SpecParse::headerField / isHeaderBlockEnd, and
// cannot be without changing its findings. headerField returns the FIRST
// field of one known name; this check visits EVERY field line, any name, so
// it sees a duplicate or an unknown field. Its block end and field scan skip
// fenced lines, as headerField's do (ANTS-7114), so a `## ` or `**Status:**`
// in a fenced example in the header neither ends the block nor counts as a field.
// Its wrapped value is the next line alone, enough for the first word that
// the Status and Kind checks read. ANTS-6972 — whether that line continues
// the field is SpecParse::endsFieldValue, headerField's own stop rule, so the
// two agree on whether a field is empty.
void checkHeaderBlock(const QStringList &lines, const QVector<bool> &fence,
                      const Options &opts, Sink &add) {
    static const QRegularExpression fieldRe(
        QStringLiteral(R"(^\*\*([A-Z][A-Za-z ]*):\*\*\s*(.*)$)"));
    auto isFenced = [&fence](int i) { return i < fence.size() && fence[i]; };
    int end = 0;
    while (end < lines.size() &&
           (isFenced(end) || !SpecParse::isHeaderBlockEnd(lines[end])))
        ++end;

    bool layman = false;
    // ANTS-6316 — true while SpecParse would still add a line to the field
    // above: from a field line until SpecParse::endsFieldValue ends it.
    bool inField = false;
    for (int i = 0; i < end; ++i) {
        if (isFenced(i)) continue;
        // Any mention counts, by design: specs carry the line both as prose
        // after the header (spec-format.md § 5.6) and as a `**Layman:**`
        // field, so a match on one form would fail the other.
        // spec-format.md's conformance table records this check as Partial.
        if (lines[i].contains(QLatin1String("layman"), Qt::CaseInsensitive))
            layman = true;
        const auto m = fieldRe.match(lines[i]);
        if (!m.hasMatch()) {
            const QString text = lines[i].trimmed();
            if (SpecParse::endsFieldValue(lines[i]))   // ANTS-7114
                inField = false;
            else if (inField && opts.laymanRequired &&
                     text.startsWith(QLatin1String("layman"), Qt::CaseInsensitive))
                add(QStringLiteral("header_layman_absorbed"), i + 1,
                    QStringLiteral("the Layman line has no blank line above it, "
                                   "so it is read as part of the header field "
                                   "it follows"));
            continue;
        }
        inField = true;
        const QString name = m.captured(1);
        QString value = m.captured(2).trimmed();
        if (value.isEmpty() && i + 1 < end &&
            !SpecParse::endsFieldValue(lines[i + 1]))
            value = lines[i + 1].trimmed();   // a wrapped value (see the note above)
        if (value.isEmpty()) {
            add(QStringLiteral("header_field_empty"), i + 1,
                QStringLiteral("header field has no value: %1").arg(name));
        } else if (name == QLatin1String("Status") && !knownStatus(value)) {
            add(QStringLiteral("header_status_unknown"), i + 1,
                QStringLiteral("Status is not in the lifecycle: %1").arg(value));
        } else if (name == QLatin1String("Kind")) {
            QString kind = value.section(QLatin1Char(' '), 0, 0).toLower();
            // ANTS-6652 — trailing punctuation is not part of the kind, as
            // statusWord drops it from Status: `feature,` is `feature`.
            while (!kind.isEmpty() && kind.back().isPunct()) kind.chop(1);
            if (!RoadmapParse::canonicalKinds().contains(kind))
                add(QStringLiteral("header_kind_unknown"), i + 1,
                    QStringLiteral("Kind is not in the roadmap taxonomy: %1")
                        .arg(value));
        }
    }
    if (!layman && opts.laymanRequired)
        add(QStringLiteral("header_layman_missing"), 0,
            QStringLiteral("the header block has no Layman line"));
}

// Only a file named for an id can disagree with the H1's, and `ANTS-1` must not
// match `ANTS-12`.
void checkFilenameId(const QStringList &lines, const QVector<bool> &fence,
                     const QString &relPath, Sink &add) {
    static const QRegularExpression h1Re(
        QStringLiteral(R"(^#\s+([A-Za-z][A-Za-z0-9_]*-[0-9]+[a-z]?)\b)"));
    static const QRegularExpression fileRe(
        QStringLiteral(R"(^([A-Za-z][A-Za-z0-9_]*-[0-9]+[a-z]?)(?:[-._]|$))"));
    const auto fileId =
        fileRe.match(relPath.section(QLatin1Char('/'), -1));
    if (!fileId.hasMatch()) return;
    for (int i = 0; i < lines.size(); ++i) {
        if (i < fence.size() && fence[i]) continue;
        if (!lines[i].startsWith(QLatin1String("# "))) continue;
        const auto h1 = h1Re.match(lines[i]);
        if (h1.hasMatch() && h1.captured(1) != fileId.captured(1))
            add(QStringLiteral("filename_id_mismatch"), i + 1,
                QStringLiteral("the title names %1 but the file names %2")
                    .arg(h1.captured(1), fileId.captured(1)));
        return;
    }
}

// --- ANTS-4127: test-surface resolution --------------------------------
// The same absent directory is a defect or a forward reference depending on
// whether the spec claims to have shipped, so the bucket is chosen by the
// document's OWN Status — a claim it makes about itself, which is why only a
// confidently-shipped word yields a FINDING (spec § 2.5).
void checkTestSurfaces(const QVector<InvId> &ids,
                       const QHash<QString, QJsonObject> &parsedById,
                       const QHash<QString, int> &anchorLine,
                       const QJsonObject &parsed, const Options &opts,
                       Result &r, Sink &add) {
    const QString rawStatus = parsed.value(QStringLiteral("status")).toString();
    const QString docStatus = statusWord(rawStatus);
    // ANTS-4413 — whether the document carries a `**Status:**` line AT ALL,
    // which is the raw value and deliberately NOT `docStatus`. statusWord()
    // reduces to a leading `[a-z0-9]` run, so a line whose value is punctuation
    // or an em dash reduces to empty and would read here as "no status line" --
    // a different claim, and the wrong one. The question this answers is the
    // one a reader asks of the file: is the claim made or missing.
    r.statusPresent = !rawStatus.trimmed().isEmpty();
    const QJsonValue statusJson =
        docStatus.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(docStatus);

    // Reported as the injected state, not as a per-document outcome: false
    // EXACTLY when the verb layer supplied nothing, which is the one state where
    // neither check ran. A `superseded` spec still sets it true — nothing was
    // checked in that document, but resolution was on (INV-10 keys on the set,
    // INV-5 on the counter and the findings).
    r.surfacesChecked = !opts.existingTestDirs.isEmpty();
    const bool resolveSurfaces =
        r.surfacesChecked && !abandonedStatusWords().contains(docStatus);

    // Harvest only the one form the corpus uses at scale. The trailing
    // `(?!\w|\*)` is the whole of the wildcard rule: without it
    // `tests/features/audit_*` reads as a directory named `audit_` and is
    // reported absent, manufacturing a finding against a spec that correctly
    // named a FAMILY of tests. The measurement in this spec's own § 1 made that
    // mistake, which is why the extractor must not.
    static const QRegularExpression surfaceRe(
        QStringLiteral(R"(tests/features/([a-z0-9]+(?:_[a-z0-9]+)*)(?!\w|\*))"));

    // Per DOCUMENT, not per clause (§ 2.3): two invariants naming one directory
    // are one surface, so they count once and report once.
    QSet<QString> seenSurfaces;

    for (const InvId &e : ids) {
        const QString     id = e.id;
        const QJsonObject o  = parsedById.value(id);
        const int         line = anchorLine.value(id, 0);

        // A withdrawn or moved invariant has nothing left to test. Without the
        // exemption this check fires against every tombstone in the corpus —
        // docs/specs/ANTS-3663-doc-lint-every-deterministic-doc.md carries two today.
        if (isTombstone(o.value(QStringLiteral("body")).toString())) continue;

        // Blank counts as absent, and that is not defensive: the bullet branch
        // OMITS the key when there is no clause, while the table branch's
        // three-cell regex captures a whitespace-only cell as a present-but-
        // blank surface. Keying on the key's presence alone would therefore
        // report the bullet form and silently pass the table form.
        const QString clause =
            o.value(QStringLiteral("test_surface")).toString().trimmed();
        if (clause.isEmpty()) {
            if (opts.siblingTest) {
                r.siblingTestUsed = true;
                continue;
            }
            add(QStringLiteral("invariant_no_test"), line,
                QStringLiteral("%1 carries no test-surface clause").arg(id));
            continue;
        }

        // A CANDIDATE, never a verdict: "is this clause a command?" is a
        // heuristic, and a manual recipe or a bare test-file path is a
        // legitimate surface with nothing to state. Never autoFixable, and this
        // engine runs no subprocess — /write-spec Step 3 owns executing a
        // clause, at write time, where a failure is free (INV-4).
        //
        // Execution splits by artefact, and only one half moved (ANTS-4108):
        // a PATTERN stated as a ```regex pcre2 fence with an | input |
        // expected | table beside it is run by the spec_conformance verb,
        // which needs no subprocess because applying a pattern to a string
        // cannot reach the filesystem. A COMMAND clause — this branch — still
        // has no runtime owner but /write-spec Step 3, and fenced FIXTURES have
        // none at all — permanently. ANTS-4127 was where that was to be settled
        // and settled it the other way (user decision, 2026-08-12): `docs/`
        // carries one `python` fence against 442 illustrative `cpp` ones, so an
        // interpreter and a sandbox would be built for a defect class this
        // corpus cannot exhibit. There is no follow-up id.
        if (isCommandWithoutExpectation(clause))
            add(QStringLiteral("command_test_no_expectation"), line,
                QStringLiteral("%1's test clause is a command but states "
                               "nothing it should return (candidate)").arg(id));

        // ANTS-4127 — resolve what the clause NAMES. The clause is the parser's
        // joined `test_surface`, so a bullet that hard-wraps its path onto a
        // continuation line is harvested whole; scanning line-wise here would
        // miss most of what the corpus actually writes.
        if (!resolveSurfaces) continue;
        auto sit = surfaceRe.globalMatch(clause);
        while (sit.hasNext()) {
            const auto sm = sit.next();
            const QString name = sm.captured(1);
            // ANTS-6765 — a path written as what a fixture cites or names is
            // that fixture's data, not this invariant's surface (ANTS-4127
            // INV-9: "one spec citing `tests/features/absent_one`").
            static const QRegularExpression citedRe(QStringLiteral(
                R"(\b(?:citing|cites|naming|names)\s+`?$)"));
            if (citedRe.match(clause.left(sm.capturedStart())).hasMatch()) continue;
            if (seenSurfaces.contains(name)) continue;
            seenSurfaces.insert(name);

            QJsonObject extra;
            extra[QStringLiteral("invariant")]   = id;
            extra[QStringLiteral("surface")]     =
                QStringLiteral("tests/features/") + name;
            extra[QStringLiteral("spec_status")] = statusJson;

            if (!opts.existingTestDirs.contains(name)) {
                const bool shipped = shippedStatusWords().contains(docStatus);
                add(shipped ? QStringLiteral("test_surface_absent")
                            : QStringLiteral("test_surface_unresolved"),
                    line,
                    shipped
                        ? QStringLiteral("%1 names tests/features/%2, which does "
                                         "not exist").arg(id, name)
                        : QStringLiteral("%1 names tests/features/%2, which does "
                                         "not exist (candidate)").arg(id, name),
                    false, extra);
                continue;
            }
            ++r.surfacesResolved;

            // A directory that exists can still hold a test that never runs —
            // the trap CLAUDE.md documents as recurring. Its own kind, not
            // `test_surface_absent`: the directory is right there, and a
            // consumer told "absent" goes hunting for a missing one.
            //
            // Skipped wholesale on an empty `wiredTestDirs`, which is what an
            // unreadable or moved CMakeLists.txt produces. Without that, one
            // failed file read files a FINDING against every resolved surface
            // in the corpus.
            if (!opts.wiredTestDirs.isEmpty() &&
                !opts.wiredTestDirs.contains(name))
                add(QStringLiteral("test_surface_unwired"), line,
                    QStringLiteral("%1 names tests/features/%2, which exists but "
                                   "CMakeLists.txt names no test in it").arg(id, name),
                    false, extra);
        }
    }
}

// --- invariant_id_gap --------------------------------------------------
// The id set includes tombstones. Excluding them first is the mistake this
// check guards against: it would report every moved or withdrawn invariant
// as a gap (INV-3).
void checkIdGaps(const QStringList &lines, const QVector<bool> &fence,
                 int invStart, int invEnd, const QVector<InvId> &ids,
                 const QHash<QString, int> &anchorLine,
                 const Options &opts, Result &r, Sink &add) {
    if (!ids.isEmpty()) {
        QSet<int> have;
        for (const InvId &e : ids) have.insert(e.n);
        // ANTS-6765 — a `- **INV-a to INV-b**` bullet accounts for its range
        // (ANTS-1289: "numbered in the engine test's own contract"), as a
        // tombstone does for one id. Read inside the Invariants section only,
        // as the anchor scan reads ids (ANTS-7281), so a range quoted in
        // another section accounts for nothing. Outside fenced code; a range
        // wider than kMaxExpandedRange is taken for a typo and accounts for nothing.
        {
            static const QRegularExpression rangeRe(QStringLiteral(
                R"(^\s*[-*]\s+\*\*INV-([0-9]+)\s+(?:to|–|—)\s+INV-([0-9]+)\*\*)"));
            for (int i = qMax(invStart, 0); invStart >= 0 && i < invEnd; ++i) {
                if (i < fence.size() && fence.at(i)) continue;
                const auto m = rangeRe.match(lines.at(i));
                if (!m.hasMatch()) continue;
                const int a = m.captured(1).toInt(), b = m.captured(2).toInt();
                if (a < b && b - a <= kMaxExpandedRange)
                    for (int n = a; n <= b; ++n) have.insert(n);
            }
        }
        // From the document's OWN MINIMUM, not from 1. A spec whose sequence
        // legitimately starts above 1 — docs/specs/ANTS-1358-debt-sweep-detector-expansion.md opens at INV-14
        // because it continues an earlier spec's numbering — has an offset
        // origin, not thirteen gaps. Anchoring at 1 reported exactly that
        // against the corpus (measured: it was most of the 109 id-gap findings
        // in the first calibration run), and § 1e asks for gaps in "a doc's own
        // numbered ids".
        // ANTS-3784 — a floor the DOCUMENT declares, for a gap it skipped on
        // purpose. ANTS-4110's sibling set answers the same question but is
        // corpus-wide and all-or-nothing: one number shared by two specs
        // anywhere turns it off for every document. A corpus that numbers
        // per-document EXCEPT for one family therefore has no route to it, and
        // that is this project — measured 2026-08-15, ANTS-3782 still reported
        // eleven gaps (INV-15..25, owned by ANTS-3756) out of the corpus's 39,
        // in the bucket review-contract feeds straight into its verified list.
        //
        // Per-document because the fact is: only this file knows its numbering
        // continues someone else's. A number BELOW the floor is not a gap; a
        // number the document does own below its own floor is still a real
        // anchor and is untouched. Read outside fenced code, so a document
        // DOCUMENTING the syntax does not accidentally declare one.
        int idBase = 0;
        {
            static const QRegularExpression baseRe(QStringLiteral(
                R"(^ {0,3}<!--\s*invariant-id-base:\s*([0-9]+)\s*-->\s*$)"));
            for (int i = 0; i < lines.size(); ++i) {
                if (i < fence.size() && fence.at(i)) continue;
                const auto m = baseRe.match(lines.at(i));
                if (m.hasMatch()) { idBase = m.captured(1).toInt(); break; }
            }
        }
        // ANTS-5100 — walk the gaps BETWEEN the ids present, not every number
        // from lo to hi: one mistyped id (INV-100000 beside INV-1) made the
        // scan visit the whole span. A run longer than kLongRun is one finding
        // naming the range, since that many withdrawn invariants is far less
        // likely than a typo; a short gap still reports each number.
        constexpr int kLongRun = 50;
        const auto reportGap = [&](int n) {
            if (n < idBase) {
                ++r.idGapsSuppressed;
                return;
            }
            // ANTS-4110 — a number a SIBLING spec owns is not a gap. On a
            // project that numbers invariants once across the corpus, every id
            // living in a neighbouring document reads as one here, and the two
            // repairs the finding invites are both forbidden by the standard it
            // is meant to enforce: renumber (ids are permanent) or tombstone ids
            // that were never in this file. Suppressed rather than filtered
            // afterwards, so the count below is the whole story.
            if (opts.siblingInvNumbers.contains(n)) {
                ++r.idGapsSuppressed;
                return;
            }
            // A missing invariant has no line of its own, so the finding
            // anchors on the bullet FOLLOWING the gap.
            int line = 0;
            for (const InvId &e : ids) {
                if (e.n <= n) continue;
                const int cand = anchorLine.value(e.id, 0);
                if (cand > 0) { line = cand; break; }
            }
            // ANTS-3684 — a CANDIDATE, not a verdict. A gap is evidence, and
            // the residual population after the origin fix (ANTS-3662's
            // document-minimum anchor) and the sibling-corpus set (ANTS-4110)
            // is one legitimate class: a spec carrying a SUBSET of a parent
            // spec's invariants, keeping the parent's ids. Renumbering those
            // would break the citation, which the spec-format standard
            // forbids — so the document is correct and the gap is real.
            //
            // Neither existing opt-out reaches it. `invariant-id-base` sets a
            // FLOOR, and this class has holes in the interior. The message
            // names the cause so a reader triages in one read rather than
            // opening the parent spec to work out why.
            add(QStringLiteral("invariant_id_gap"), line,
                QStringLiteral("INV-%1 is missing from the id sequence with no "
                               "tombstone (candidate — a spec carrying a subset "
                               "of a parent's invariants keeps the parent's ids, "
                               "and renumbering would break the citation)")
                    .arg(n),
                false,
                opts.diff.active   // ANTS-5537 — the gap rule reads it
                    ? QJsonObject{{QStringLiteral("invariant"),
                                   QStringLiteral("INV-%1").arg(n)}}
                    : QJsonObject{});
        };
        // One run too long to list, from `from` to `to`, before anchor `b`.
        const auto reportRun = [&](int from, int to, int b) {
            // INV-<b> may be held only as a lettered id (INV-7b) or by a
            // range bullet: then the first anchored id from b on (ANTS-7281).
            int line = anchorLine.value(QStringLiteral("INV-%1").arg(b), 0);
            for (const InvId &e : ids) {
                if (line > 0) break;
                if (e.n >= b) line = anchorLine.value(e.id, 0);
            }
            add(QStringLiteral("invariant_id_gap"), line,
                QStringLiteral("INV-%1 to INV-%2 (%3 numbers) are missing from "
                               "the id sequence — a run this long is more likely "
                               "a mistyped id than withdrawn invariants")
                    .arg(from).arg(to).arg(qint64(to) - from + 1),
                false,
                opts.diff.active
                    ? QJsonObject{{QStringLiteral("invariant"),
                                   QStringLiteral("INV-%1").arg(from)}}
                    : QJsonObject{});
        };
        QList<int> nums(have.cbegin(), have.cend());
        std::sort(nums.begin(), nums.end());
        for (qsizetype k = 0; k + 1 < nums.size(); ++k) {
            const int a = nums.at(k), b = nums.at(k + 1);
            const qint64 run = qint64(b) - a - 1;
            if (run <= 0) continue;
            if (run <= kLongRun) {
                for (int n = a + 1; n < b; ++n) reportGap(n);
                continue;
            }
            // A long run is reported as a probable typo in `b`. The floor and
            // the sibling specs' numbers come out of it first, and each part
            // left is reported by its own length.
            int from = a + 1;
            if (b - 1 < idBase) { r.idGapsSuppressed += int(run); continue; }
            if (from < idBase) { r.idGapsSuppressed += idBase - from; from = idBase; }
            QList<int> stops;
            for (const int n : opts.siblingInvNumbers)
                if (n >= from && n < b) stops << n;
            std::sort(stops.begin(), stops.end());
            r.idGapsSuppressed += int(stops.size());
            stops << b;
            for (const int stop : stops) {
                if (stop - from > kLongRun) reportRun(from, stop - 1, b);
                else for (int n = from; n < stop; ++n) reportGap(n);
                from = stop + 1;
            }
        }
    }
}

// --- loop_row_no_outcome ----------------------------------------------
// A loop log is a GFM table whose FIRST HEADER CELL is exactly `Loop`; the
// outcome is the row's LAST cell. `specs.md` § 5.7 fixes the columns for
// new logs, but many earlier shapes are in use across this corpus and stay
// (a landed row is never edited). The prose column is last in all of them,
// so position matches every shape where a column NAME would match one.
void checkLoopRowOutcomes(const QStringList &lines, const QVector<bool> &fence,
                          Sink &add) {
    for (int i = 0; i + 1 < lines.size(); ++i) {
        if (i < fence.size() && fence[i]) continue;
        if (!isTableRow(lines[i]) || MarkdownScan::isTableDelimiterRow(lines[i]))
            continue;
        if (!MarkdownScan::isTableDelimiterRow(lines[i + 1])) continue;
        const QStringList hdr = MarkdownScan::tableCells(lines[i]);
        if (hdr.isEmpty() || hdr.first() != QLatin1String("Loop")) continue;

        for (int j = i + 2; j < lines.size(); ++j) {
            if (j < fence.size() && fence[j]) break;
            if (!isTableRow(lines[j])) break;
            // tableCells honours the `\|` escape: a spec that tabulates table
            // shapes writes one, and splitting naively breaks its cell up.
            const QStringList cells = MarkdownScan::tableCells(lines[j]);
            if (cells.size() < 2 || !cells.last().isEmpty()) continue;
            add(QStringLiteral("loop_row_no_outcome"), j + 1,
                QStringLiteral("cold-eyes loop row %1 records no outcome")
                    .arg(cells.first()));
        }
    }
}

// --- ANTS-4623: § Invariants <-> § Tests parity -----------------------
// The two invariant checks above ask whether an invariant declares a test.
// Neither asks the other direction: whether the ids the Tests section
// claims to cover are the ids § Invariants declares. The two sections
// restate one set in different words and share no token to grep for, so
// they can disagree indefinitely — which is why a citation search cannot
// find this class and a check has to.
void checkTestCoverage(const QStringList &lines, const QVector<bool> &fence,
                       const QVector<InvId> &ids,
                       const QHash<QString, QJsonObject> &parsedById,
                       const QHash<QString, int> &anchorLine,
                       const Options &opts, Result &r, Sink &add) {
    {
        // testsSectionRange() is shared with the ANTS-5537 scope rule, so the
        // section a coverage finding is scoped by is the one it was read from.
        const auto [hdr, end] = testsSectionRange(lines, fence);

        // No Tests section: the comparison has one half. SKIP rather than
        // report every invariant as uncovered — the contract `sectionsChecked`
        // already sets, and the difference between the two states is what
        // `testCoverageChecked` exists to carry.
        if (hdr >= 0 && !ids.isEmpty()) {
            r.testCoverageChecked = true;
            QString section;
            for (int i = hdr + 1; i < end; ++i)
                section += lines[i] + QLatin1Char('\n');

            // The second operand's `INV-` prefix is OPTIONAL, and that is not
            // tidiness: `INV-1..7` is how this corpus most often writes a
            // range, and requiring the prefix on both ends made every id
            // inside such a range read as uncovered. It was the single
            // largest false-positive class in the pre-ship measurement.
            //
            // ANTS-6160 — a range between two plain numbers is expanded
            // against the declared ids: every declared id whose number lies
            // in it counts as named, a lettered one (INV-2a) included. A
            // number in the range that no declared id carries leaves the
            // range unverifiable, as before: the author named something this
            // spec does not hold.
            static const QRegularExpression numericRangeRe(QStringLiteral(
                R"(INV-([0-9]+)\s*(?:\.\.\.?|\x{2013}|\x{2014}|-{1,2}|\bto\b)\s*(?:INV-)?([0-9]+)(?![A-Za-z0-9]))"));
            QSet<int> declaredNumbers;
            for (const InvId &e : ids) declaredNumbers.insert(e.n);
            QSet<int> rangeNamed;
            QString unexpandable;
            for (auto it = numericRangeRe.globalMatch(section); it.hasNext() && unexpandable.isEmpty();) {
                const auto m = it.next();
                const int from = m.captured(1).toInt(), to = m.captured(2).toInt();
                if (to < from || to - from > kMaxExpandedRange) continue;   // left to rangeRe below
                for (int n = from; n <= to && unexpandable.isEmpty(); ++n)
                    if (!declaredNumbers.contains(n))
                        unexpandable = QStringLiteral("%1 reaches INV-%2, which this spec does not declare")
                                           .arg(m.captured(0)).arg(n);
                if (!unexpandable.isEmpty()) break;
                for (int n = from; n <= to; ++n) rangeNamed.insert(n);
                // Blanked so the notation check below reads only what is left.
                section.replace(m.capturedStart(0), m.capturedLength(0),
                                QString(m.capturedLength(0), QLatin1Char(' ')));
            }

            // What is left may still hold notation this comparison cannot
            // expand. Say so, and report no gaps at all for this document:
            // reporting gaps ALONGSIDE it would be worse than silence, since
            // every id inside the notation would read as uncovered.
            // Ranges numericRangeRe expanded are blanked. Still caught here,
            // besides a range it could not expand (`unexpandable`):
            //
            //   INV-1/2        a slash-joined pair
            //   INV-3, 4 and 5 a comma/and list continuing with bare numbers
            //   INV-1..INV-2a  a range ending on a lettered id
            //   a reversed range, or one wider than kMaxExpandedRange
            //
            // A list triggers only on a BARE continuation: `INV-1, INV-2`
            // names two ids and is comparable, so it must not be caught.
            static const QRegularExpression rangeRe(QStringLiteral(
                R"(INV-[0-9]+[a-z]?\s*(?:\.\.\.?|\x{2013}|\x{2014}|-{1,2}|to)\s*INV-[0-9]+[a-z]?)"
                R"(|INV-[0-9]+[a-z]?\s*(?:\.\.\.?|\x{2013}|\x{2014}|-{1,2}|/|,|\band\b|\bto\b)\s*[0-9]+[a-z]?\b)"));
            const auto rangeM = rangeRe.match(section);
            if (!unexpandable.isEmpty() || rangeM.hasMatch()) {
                add(QStringLiteral("test_coverage_unverifiable"), hdr + 1,
                    QStringLiteral("the Tests section states coverage as a "
                                   "range (%1), which cannot be compared "
                                   "against the declared ids (candidate)")
                        .arg(unexpandable.isEmpty() ? rangeM.captured(0) : unexpandable));
            } else {
                static const QRegularExpression namedRe(
                    QStringLiteral(R"(INV-[0-9]+[a-z]?(?![A-Za-z0-9]))"));
                QSet<QString> named;
                auto nit = namedRe.globalMatch(section);
                while (nit.hasNext()) named.insert(nit.next().captured(0));

                // A Tests section naming NO id is not partial coverage — it is
                // a document that does not use per-id notation at all, and
                // comparing against it condemns every invariant it declares.
                // That is the rule `Options` above already states for its own
                // injected sets: empty means SKIP, because a check against an
                // empty set condemns everything it reads.
                //
                // Measured before the gate: 382 findings over this corpus,
                // 16.9% of all invariant anchors, and the sampled ones were
                // TRUE — ANTS-1120's Tests section says the bullet ships no
                // code and names nothing. True and useless is still noise, and
                // noise is where a real finding hides.
                //
                // What survives is the defect the item described: a spec that
                // names SOME ids and misses others.
                if (named.isEmpty() && rangeNamed.isEmpty()) {
                    r.testCoverageChecked = false;
                    return;
                }
                // ANTS-7836 — a row of the "What checks this" table covers
                // the ids in its first cell, unless its second says nothing
                // does. Read after the gate above, so a table alone does not
                // switch the comparison on.
                const auto [tableHdr, tableEnd] = checksSectionRange(lines, fence);
                for (int i = tableHdr + 1; tableHdr >= 0 && i < tableEnd; ++i) {
                    if ((i < fence.size() && fence[i]) || !isTableRow(lines[i])) continue;
                    const QStringList cells = MarkdownScan::tableCells(lines[i]);
                    if (cells.size() < 2) continue;
                    QString by = cells.at(1).trimmed().toLower();
                    by.remove(QLatin1Char('*'));
                    if (by.isEmpty() || by.startsWith(QLatin1String("nothing"))) continue;
                    for (auto it = numericRangeRe.globalMatch(cells.first()); it.hasNext();) {
                        const auto m = it.next();
                        const int from = m.captured(1).toInt(), to = m.captured(2).toInt();
                        if (to < from || to - from > kMaxExpandedRange) continue;
                        for (int n = from; n <= to; ++n) rangeNamed.insert(n);
                    }
                    for (auto it = namedRe.globalMatch(cells.first()); it.hasNext();)
                        named.insert(it.next().captured(0));
                }
                for (const InvId &e : ids) {
                    if (named.contains(e.id) || rangeNamed.contains(e.n)) continue;
                    // A withdrawn or moved invariant has nothing left to
                    // test, so the Tests section is right not to name it —
                    // the exemption both invariant checks above already make.
                    const QJsonObject o = parsedById.value(e.id);
                    if (isTombstone(o.value(QStringLiteral("body")).toString()))
                        continue;
                    // ANTS-4890 — a project that opted in states coverage in
                    // the invariant's own *Test:* clause. Blank counts as
                    // absent, as invariant_no_test reads the same field.
                    if (opts.testClauseCoverage &&
                        !o.value(QStringLiteral("test_surface"))
                             .toString().trimmed().isEmpty())
                        continue;
                    // A CANDIDATE, never a verdict: a spec may legitimately
                    // leave an invariant to a surface the Tests section does
                    // not enumerate. Never autoFixable — nothing here knows
                    // what the missing test would assert.
                    add(QStringLiteral("test_coverage_gap"),
                        anchorLine.value(e.id, hdr + 1),
                        QStringLiteral("%1 is declared but neither the Tests "
                                       "section nor a What checks this row "
                                       "names coverage for it (candidate). The "
                                       "invariant's own *Test:* clause is not "
                                       "consulted here, so a document that "
                                       "states coverage only there is reported "
                                       "and is not uncovered. A project that "
                                       "states "
                                       "coverage in the *Test:* clause sets "
                                       "spec_test_clause_coverage:true in "
                                       ".ants/project.json (ANTS-4890)")
                            .arg(e.id));
                }
            }
        }
    }
}

}  // namespace

Result check(const QString &text, const QString &relPath,
             const Options &opts) {
    Result r;
    const QStringList lines = text.split(QLatin1Char('\n'));
    r.lineCount = lines.size();
    if (r.lineCount > 0 && lines.last().isEmpty()) --r.lineCount;

    const QVector<bool> fence = MarkdownScan::fenceMask(lines);

    Sink add{r, relPath, opts.maxFindings};

    // The Invariants section's line range. The anchor scan below is confined
    // to it: an `- **INV-4**` written in § 7 as an EXAMPLE is prose, and
    // counting it would invent both an invariant and an id gap.
    //
    // ANTS-5100 — taken from SpecParse::invariantsSection, the one definition
    // (user decision 2026-09-14), rather than a mirror of it. The mirror had
    // drifted: it skipped fenced lines and allowed indentation, so the lint
    // filed invariant_no_test against invariants the parser never read.
    const SpecParse::InvariantsSection invSec = SpecParse::invariantsSection(text);
    int invStart = -1;
    int invEnd   = static_cast<int>(lines.size());
    if (invSec.start >= 0) {
        invStart = static_cast<int>(text.left(invSec.start).count(QLatin1Char('\n'))) + 1;
        if (invSec.end < text.size())
            invEnd = static_cast<int>(text.left(invSec.end).count(QLatin1Char('\n')));
    }

    checkMissingSections(lines, fence, opts, r, add);
    checkHeaderBlock(lines, fence, opts, add);
    checkFilenameId(lines, fence, relPath, add);

    // --- INV-N anchor lines ----------------------------------------------
    // parseSpecBody supplies neither line numbers nor sections nor loop-log
    // rows, so every `line` on this verb's findings comes from this scan.
    // ANTS-5100 — the parser's anchor shapes: no indentation, and fenced lines
    // are not skipped, since the parser reads neither way. The row anchor stays
    // looser than the parser's three-cell row on purpose (see the next block).
    static const QRegularExpression sectionBulletRe(
        QLatin1Char('^') + SpecParse::invBulletAnchorPattern());
    static const QRegularExpression sectionRowRe(
        QLatin1Char('^') + SpecParse::invRowAnchorPattern());
    QHash<QString, int> anchorLine;   // id -> 1-based line, first occurrence
    for (int i = qMax(invStart, 0); invStart >= 0 && i < invEnd; ++i) {
        auto am = sectionBulletRe.match(lines[i]);
        if (!am.hasMatch()) am = sectionRowRe.match(lines[i]);
        const QString id = am.hasMatch() ? am.captured(1) : QString();
        if (id.isEmpty()) continue;
        if (anchorLine.contains(id))
            add(QStringLiteral("duplicate_invariant"), i + 1,
                QStringLiteral("%1 is already defined on line %2")
                    .arg(id).arg(anchorLine.value(id)));
        else
            anchorLine.insert(id, i + 1);
    }

    // --- invariant_no_test / command_test_no_expectation -------------------
    // The ANCHOR SCAN is the authority on which invariants EXIST; the parser is
    // the authority on what each one says. They are separate because the
    // parser's table branch requires three non-empty cells, so a row whose
    // test-surface cell is empty — the exact defect `invariant_no_test` names —
    // does not match and is returned by nothing. Trusting the parser's list
    // alone would therefore make the check blind in the table form AND invent an
    // id gap where the dropped row was (INV-2, INV-3).
    const QJsonObject parsed = SpecParse::parseSpecBody(text);
    QHash<QString, QJsonObject> parsedById;
    for (const auto invariants = parsed.value(QStringLiteral("invariants")).toArray();
         const auto &v : invariants) {
        const QJsonObject o = v.toObject();
        parsedById.insert(o.value(QStringLiteral("id")).toString(), o);
    }

    QSet<QString> allIds;
    for (auto it = anchorLine.constBegin(); it != anchorLine.constEnd(); ++it)
        allIds.insert(it.key());
    for (auto it = parsedById.constBegin(); it != parsedById.constEnd(); ++it)
        allIds.insert(it.key());

    // ANTS-4894 — the denominator every per-invariant check below runs over.
    // Reported by the verb layer so a zero is visible: a document whose
    // invariants are in a form § 3.7 does not define parses to none, and the
    // envelope is otherwise identical to one that checked all of them.
    r.invariantsFound = allIds.size();

    // ANTS-4998 — the section holds a line opening with an id, yet nothing was
    // parsed, so the author wrote invariants in a form § 3.7 does not define.
    // Opening a line is the test: a mere citation of another spec's INV-3 is a
    // legitimate section that adds none.
    if (allIds.isEmpty() && invStart >= 0) {
        static const QRegularExpression unparsedRe(
            QStringLiteral(R"(^[\s*_#>|-]*INV-[0-9])"));
        for (int i = invStart; i < invEnd; ++i) {
            if (fence[i] || !unparsedRe.match(lines[i]).hasMatch()) continue;
            add(QStringLiteral("invariants_unparsed"), i + 1,
                QStringLiteral("the Invariants section names invariants in a form "
                               "the parser does not read, so no per-invariant "
                               "check ran on this document. Use the bullet or "
                               "table form in the spec format standard"));
            break;
        }
    }

    // ANTS-4107 — the checks below walk the ID STRINGS; only the gap scan
    // reduces them to numbers. Rebuilding `INV-%1` from an int silently dropped
    // every sub-lettered invariant from every check, so one could ship with no
    // test surface at all and pass the lint — and a /cold-eyes split into 3 and
    // 3b is exactly how a sub-lettered id comes to exist, which put the blind
    // spot precisely where a contract had just been divided in two.
    static const QRegularExpression invIdRe(
        QStringLiteral(R"(^INV-([0-9]+)([a-z]?)$)"));
    QVector<InvId> ids;
    for (const QString &id : allIds) {
        const auto m = invIdRe.match(id);
        if (!m.hasMatch()) continue;
        ids.append({m.captured(1).toInt(), m.captured(2), id});
    }
    std::sort(ids.begin(), ids.end(), [](const InvId &a, const InvId &b) {
        return a.n != b.n ? a.n < b.n : a.letter < b.letter;
    });

    checkTestSurfaces(ids, parsedById, anchorLine, parsed, opts, r, add);
    checkIdGaps(lines, fence, invStart, invEnd, ids, anchorLine, opts, r, add);
    checkLoopRowOutcomes(lines, fence, add);
    checkTestCoverage(lines, fence, ids, parsedById, anchorLine, opts, r, add);

    // ANTS-5537 — the stamp is read on every run; `in_diff` only on a scoped
    // one, where every finding carries it, true or false.
    const Layout layout(text);
    r.stamped = layout.stamped;
    if (opts.diff.active)
        for (DocFinding::Finding &f : r.findings)
            f.extra.insert(QStringLiteral("in_diff"),
                           inDiffFull(f, layout, opts));
    return r;
}

bool findingInDiff(const DocFinding::Finding &f, const QString &text,
                   const Options &opts) {
    return inDiffFull(f, Layout(text), opts);
}

}  // namespace SpecLint
