// quotation_check (ANTS-5502). Contract:
// docs/specs/ANTS-5502-quotation-check.md.

#include "quotationcheckverb.h"

#include "gitwrap.h"
#include "mcprefusal.h"
#include "pathvalidation.h"
#include "remotecontrol.h"  // capJsonArrayToBytes, header-inline

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>

#include <algorithm>
#include <climits>
#include <cstdlib>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace QuotationCheck {

namespace {

bool isPosixSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

// Keeps text[i] and its source offset.
void keep(Normalised &out, const Normalised &in, qsizetype i)
{
    out.text.append(in.text[i]);
    out.source.push_back(in.source[i]);
}

// Where the comment marker that starts raw[from, end) ends, and which one it is:
// '#', '/', or 0 for none.
std::pair<qsizetype, char> commentMark(const QByteArray &raw, qsizetype from, qsizetype end)
{
    while (from < end && isPosixSpace(raw[from]))
        ++from;
    const char kind = from < end ? raw[from] : '\0';
    const qsizetype start = from;
    while (from < end && raw[from] == kind)
        ++from;
    const bool marker = (kind == '#' || (kind == '/' && from - start >= 2)) && (from == end || raw[from] == ' ');
    return marker ? std::pair(qMin(from + 1, end), kind) : std::pair(start, '\0');
}

// Step 1, STRIP: s/^[[:space:]]*>\{1,\} \?// on each line, and then the comment
// markers `marks` names.
Normalised strip(const QByteArray &raw, CommentMarks marks)
{
    Normalised out;
    char previous = '\0';   // the marker of the line before
    out.text.reserve(raw.size());
    out.source.reserve(raw.size());
    qsizetype i = 0;
    const qsizetype n = raw.size();
    while (i < n) {
        qsizetype end = raw.indexOf('\n', i);
        if (end < 0)
            end = n;
        qsizetype p = i;
        while (p < end && isPosixSpace(raw[p]))
            ++p;
        qsizetype from = i;
        if (p < end && raw[p] == '>') {
            while (p < end && raw[p] == '>')
                ++p;
            if (p < end && raw[p] == ' ')
                ++p;
            from = p;
        }
        const auto [text, kind] = commentMark(raw, from, end);
        if (kind && (marks == CommentMarks::DropAll
                     || (marks == CommentMarks::DropRepeated && kind == previous)))
            from = text;
        previous = kind;
        for (qsizetype k = from; k < end; ++k) {
            out.text.append(raw[k]);
            out.source.push_back(k);
        }
        if (end < n) {
            out.text.append('\n');
            out.source.push_back(end);
        }
        i = end + 1;
    }
    return out;
}

// Steps 2 and 3: CR, tab and newline become a space; runs of spaces squeeze.
Normalised flatten(const Normalised &in)
{
    Normalised out;
    out.text.reserve(in.text.size());
    out.source.reserve(in.text.size());
    for (qsizetype i = 0; i < in.text.size(); ++i) {
        char c = in.text[i];
        if (c == '\r' || c == '\t' || c == '\n')
            c = ' ';
        if (c == ' ' && !out.text.isEmpty() && out.text.back() == ' ')
            continue;
        out.text.append(c);
        out.source.push_back(in.source[i]);
    }
    return out;
}

// Whether the character ending before text[end] is a letter, digit or underscore.
bool endsInWord(const QByteArray &text, qsizetype end)
{
    qsizetype from = end - 1;
    while (from > 0 && end - from < 4 && (uchar(text[from]) & 0xC0) == 0x80)
        --from;   // the later bytes of one UTF-8 character
    const QList<uint> c = QString::fromUtf8(text.mid(from, end - from)).toUcs4();
    return !c.isEmpty() && (c.back() == '_' || QChar::isLetterOrNumber(c.back()));
}

constexpr char kRendered = '\x01';   // ends a rendered link between LINK's two passes

// One pass of step 4, LINK:
// s/(^|[^[:alnum:]_])\[([^][]*)\]\([^)]*\)/\1\2\x01/g. A bracket after a word is
// code, x["y"](z). The character before a bracket must be outside the match
// before it, so of two links with nothing between them the second waits for the
// next pass, as does a link round a link.
Normalised renderLinks(const Normalised &in)
{
    Normalised out;
    qsizetype matched = 0;   // the end of the last match
    out.text.reserve(in.text.size());
    out.source.reserve(in.text.size());
    const QByteArray &t = in.text;
    const qsizetype n = t.size();
    qsizetype i = 0;
    while (i < n) {
        if (t[i] == '[' && (i == 0 || (i > matched && !endsInWord(t, i)))) {
            qsizetype close = i + 1;
            while (close < n && t[close] != ']' && t[close] != '[')
                ++close;
            if (close + 1 < n && t[close] == ']' && t[close + 1] == '(') {
                const qsizetype paren = t.indexOf(')', close + 2);
                if (paren >= 0) {
                    for (qsizetype k = i + 1; k < close; ++k)
                        keep(out, in, k);
                    out.text.append(kRendered);
                    out.source.push_back(in.source[paren]);
                    i = matched = paren + 1;
                    continue;
                }
            }
        }
        keep(out, in, i);
        ++i;
    }
    return out;
}

// Step 5, MARK: delete every `**` (dropBold), then every backquote (drop).
Normalised dropBold(const Normalised &in)
{
    Normalised out;
    out.text.reserve(in.text.size());
    out.source.reserve(in.text.size());
    const QByteArray &t = in.text;
    for (qsizetype i = 0; i < t.size(); ++i) {
        if (t[i] == '*' && i + 1 < t.size() && t[i + 1] == '*') {
            ++i;
            continue;
        }
        keep(out, in, i);
    }
    return out;
}

Normalised drop(char unwanted, const Normalised &in)
{
    Normalised out;
    out.text.reserve(in.text.size());
    out.source.reserve(in.text.size());
    for (qsizetype i = 0; i < in.text.size(); ++i) {
        if (in.text[i] != unwanted)
            keep(out, in, i);
    }
    return out;
}

// `failed` memoises the (glob index, path index) states already proved not to
// match. Without it a caller's `allowed` glob such as `*a*a*a*a*a*a*b` against
// a long path backtracks exponentially in the number of stars; with it every
// state is tried once, so the cost is bounded by g.size() * p.size().
bool globMatchAt(const QString &g, qsizetype gi, const QString &p, qsizetype pi,  // NOLINT(misc-no-recursion): depth within the path length once globMatch collapses star runs
                 std::vector<bool> &failed)
{
    const size_t key = size_t(gi) * size_t(p.size() + 1) + size_t(pi);
    if (failed[key])
        return false;
    while (gi < g.size()) {
        const QChar c = g[gi];
        if (c == '*') {
            const bool deep = gi + 1 < g.size() && g[gi + 1] == '*';
            const qsizetype rest = gi + (deep ? 2 : 1);
            for (qsizetype k = pi; k <= p.size(); ++k) {
                if (globMatchAt(g, rest, p, k, failed))
                    return true;
                if (k < p.size() && !deep && p[k] == '/')
                    break;
            }
            failed[key] = true;
            return false;
        }
        if (pi >= p.size())
            break;
        if (c == '?') {
            if (p[pi] == '/')
                break;
        } else if (c != p[pi]) {
            break;
        }
        ++gi;
        ++pi;
    }
    if (gi >= g.size() && pi == p.size())
        return true;
    failed[key] = true;
    return false;
}

} // namespace

Normalised normalise(const QByteArray &raw, CommentMarks marks)
{
    // ANTS-7361 — one step at a time: each assignment frees the step's input,
    // so two copies are held at most, where one expression held them all.
    Normalised n = strip(raw, marks);
    n = flatten(n);
    n = renderLinks(n);
    n = renderLinks(n);
    n = drop(kRendered, n);
    n = dropBold(n);
    return drop('`', n);
}

QByteArray normaliseQuotation(const QByteArray &raw, CommentMarks marks)
{
    QByteArray q = normalise(raw, marks).text;
    qsizetype b = 0;
    qsizetype e = q.size();
    while (b < e && q[b] == ' ')
        ++b;
    while (e > b && q[e - 1] == ' ')
        --e;
    return q.mid(b, e - b);
}

bool globMatch(const QString &raw, const QString &path)
{
    // A run of stars matches what `**` matches. Collapsing it also bounds
    // globMatchAt's recursion: every star left is followed by a character
    // that consumes one path character, so the depth stays within the path's
    // length (ANTS-5444).
    static const QRegularExpression starRun(QStringLiteral("\\*{3,}"));
    const QString glob = QString(raw).replace(starRun, QStringLiteral("**"));
    // The memo is one bit per state; a glob and path whose product passes 64M
    // states (8 MiB) is not a path glob, and matches nothing.
    const size_t states = size_t(glob.size() + 1) * size_t(path.size() + 1);
    if (states > (size_t(1) << 26))
        return false;
    std::vector<bool> failed(states, false);
    return globMatchAt(glob, 0, path, 0, failed);
}

namespace {

// One subject, read once per (ref, path) per call (INV-8).
struct Subject {
    QString reason;  // non-empty: the read failed, and this is the not_run reason
    QByteArray raw;
    Normalised norm;
    std::optional<Normalised> unmarked;  // without a wrapped comment's markers, once a miss needs it
    std::vector<qsizetype> newlines;  // ANTS-5732: offsets of '\n' in raw, for lineOf
};

// ANTS-5732 — a JSON number holding an integer of at least `min`. "3" and
// 1.5 are not one.
bool isIntAtLeast(const QJsonValue &v, int min)
{
    if (!v.isDouble())
        return false;
    const double d = v.toDouble();
    return d == double(qint64(d)) && d >= min && d <= INT_MAX;
}

QJsonObject refuse(const QString &message)
{
    return mcp::refusal(QStringLiteral("bad_args"), QStringLiteral("quotation_check: ") + message);
}

bool underRoot(const QString &abs, const QString &root)
{
    return abs == root || abs.startsWith(root + QLatin1Char('/'));
}

bool badRef(const QString &ref)
{
    if (ref.isEmpty() || ref.startsWith(QLatin1Char('-')))
        return true;
    for (const QChar c : ref) {
        if (c.isSpace() || c.category() == QChar::Other_Control)
            return true;
    }
    return false;
}

Subject readWorkingTree(const QString &abs)
{
    Subject s;
    const QFileInfo fi(abs);
    if (!fi.exists()) {
        s.reason = QStringLiteral("not_found");
        return s;
    }
    if (!fi.isFile()) {
        s.reason = QStringLiteral("not_a_file");
        return s;
    }
    QFile f(abs);
    if (!f.open(QIODevice::ReadOnly)) {
        s.reason = QStringLiteral("unreadable");
        return s;
    }
    if (fi.size() > kMaxSubjectBytes) {
        s.reason = QStringLiteral("too_large");
        return s;
    }
    s.raw = f.read(kMaxSubjectBytes + 1);
    if (f.error() != QFileDevice::NoError)
        s.reason = QStringLiteral("unreadable");
    else if (s.raw.size() > kMaxSubjectBytes)
        s.reason = QStringLiteral("too_large");
    return s;
}

Subject readBlob(const QString &root, const QString &ref, const QString &rel)
{
    Subject s;
    const GitWrap::Result r = GitWrap::run(
        root, {QStringLiteral("cat-file"), QStringLiteral("blob"),
               ref + QStringLiteral(":./") + rel},
        int(kMaxSubjectBytes + 1));
    if (r.stdoutTruncated || r.stdoutBytes.size() > kMaxSubjectBytes)
        s.reason = QStringLiteral("too_large");
    else if (!r.started || r.timedOut || r.crashed || r.exitCode != 0)
        s.reason = QStringLiteral("ref_unreadable");
    else
        s.raw = r.stdoutBytes;
    return s;
}

// Byte offsets of each UTF-8 character start in `q`, plus q.size().
std::vector<qsizetype> charBoundaries(const QByteArray &q)
{
    std::vector<qsizetype> b;
    for (qsizetype i = 0; i < q.size(); ++i) {
        if ((uchar(q[i]) & 0xC0) != 0x80)
            b.push_back(i);
    }
    b.push_back(q.size());
    return b;
}

// ANTS-5732 — the 1-based subject line holding original byte `src`.
int lineOf(const Subject &s, qsizetype src)
{
    return int(std::lower_bound(s.newlines.begin(), s.newlines.end(), src)
               - s.newlines.begin()) + 1;
}

// Fills a miss's matched_prefix_chars, line and nearest (§ 2.3). A prefix
// that occurs implies every shorter one does, so the length is searched.
void describeMiss(QJsonObject &f, const QByteArray &needle, const Subject &s)
{
    const std::vector<qsizetype> b = charBoundaries(needle);
    qsizetype lo = 0;                      // chars known to occur
    qsizetype hi = qsizetype(b.size()) - 1; // the whole needle does not
    qsizetype at = -1;                     // where the lo-char prefix first occurs
    while (lo + 1 < hi) {
        const qsizetype mid = (lo + hi) / 2;
        if (const qsizetype found = s.norm.text.indexOf(needle.left(b[mid])); found >= 0) {
            lo = mid;
            at = found;
        } else {
            hi = mid;
        }
    }
    f[QStringLiteral("matched_prefix_chars")] = int(lo);
    if (lo == 0)
        return;
    const qsizetype src = s.norm.source[size_t(at)];
    // lastIndexOf(c, -1) searches from the end, so offset 0 is its own case.
    const qsizetype lineStart = src == 0 ? 0 : s.raw.lastIndexOf('\n', src - 1) + 1;
    f[QStringLiteral("line")] = lineOf(s, src);
    qsizetype end = qMin(s.raw.size(), lineStart + kNearestBytes);
    while (end > lineStart && end < s.raw.size() && (uchar(s.raw[end]) & 0xC0) == 0x80)
        --end;
    f[QStringLiteral("nearest")] = QString::fromUtf8(s.raw.mid(lineStart, end - lineStart));
}

// ANTS-5732 (§ 2.3) — the line of the occurrence nearest `cited`, the earlier
// on a tie, and whether it starts within `tolerance` of it. A quotation can
// sit in the file more than once. Occurrences come in line order, so the
// walk stops at the first one on or past `cited`: later ones are farther.
// `first` is the needle's first offset, which the caller already found.
std::pair<int, bool> nearestOccurrence(const QByteArray &needle, qsizetype first,
                                       const Subject &s, const Normalised &in, int cited, int tolerance)
{
    int best = 0;
    int bestDistance = INT_MAX;
    for (qsizetype at = first; at >= 0;
         at = in.text.indexOf(needle, at + 1)) {
        const int line = lineOf(s, in.source[size_t(at)]);
        const int distance = std::abs(line - cited);
        if (distance <= tolerance)
            return {line, true};
        if (distance < bestDistance) {
            bestDistance = distance;
            best = line;
        }
        if (line >= cited)   // ANTS-6989
            break;
    }
    return {best, false};
}

// The subjects read so far in one call, one per (ref, path). Past
// its budget the least recently named is dropped (ANTS-6500).
struct SubjectCache {
    qsizetype budget = kMaxHeldSubjectBytes;
    std::map<std::pair<QString, QString>, Subject> subjects;
    // ANTS-6500 — the item that last named each held subject, and their bytes.
    std::map<std::pair<QString, QString>, qsizetype> lastUse;
    qsizetype heldBytes = 0;
    int filesRead = 0;

    // The subject for `rel` at `ref` (the working tree without one), read
    // on first use. `item` marks it most recently used.
    Subject &fetch(const QString &root, bool hasRef, const QString &ref,
                         const QString &rel, const QString &abs, qsizetype item)
    {
        const auto key = std::make_pair(hasRef ? ref : QString(), rel);
        auto it = subjects.find(key);
        if (it == subjects.end()) {
            Subject s = hasRef ? readBlob(root, ref, rel) : readWorkingTree(abs);
            if (s.reason.isEmpty()) {
                s.norm = normalise(s.raw);
                for (qsizetype n = s.raw.indexOf('\n'); n >= 0; n = s.raw.indexOf('\n', n + 1))
                    s.newlines.push_back(n);
                ++filesRead;
            } else {
                s.raw = QByteArray();  // a refused read keeps only its reason
            }
            while (!subjects.empty() &&
                   heldBytes + s.raw.size() > budget) {
                const auto oldest = std::min_element(
                    lastUse.begin(), lastUse.end(),
                    [](const auto &a, const auto &b) { return a.second < b.second; });
                heldBytes -= subjects.at(oldest->first).raw.size();
                subjects.erase(oldest->first);
                lastUse.erase(oldest);
            }
            heldBytes += s.raw.size();
            it = subjects.emplace(key, std::move(s)).first;
        }
        lastUse[key] = item;
        return it->second;
    }
};

// What every item in one call shares: the canonical root, the caller's
// `allowed` globs and the call-level tolerance.
struct CallScope {
    QString root;
    QDir rootDir;
    bool hasAllowed = false;
    QStringList allowed;
    int tolerance = 3;
};

// One item's result kind, the reason when it is not_run, and the finding keys
// only this item's check knows (a line, a miss's nearest text).
struct ItemOutcome {
    QString result;
    QString reason;
    QJsonObject finding;
};

ItemOutcome notRun(const QString &reason)
{
    return {QStringLiteral("not_run"), reason, {}};
}

// § 2.2 — check one item: its path, its text, then the quotation itself.
ItemOutcome evaluateItem(const QJsonObject &o, qsizetype i, const CallScope &scope,
                         SubjectCache &cache)
{
    const QString path = o.value(QStringLiteral("path")).toString();
    const bool hasRef = o.contains(QStringLiteral("ref"));
    const QString ref = o.value(QStringLiteral("ref")).toString();

    // bad_path: validatePath's reasons other than escaping the root.
    const PathValidation::Check chk = PathValidation::validatePath(
        path, scope.root, QStringLiteral("quotation_check"), QStringLiteral("path"), true);
    if (chk.bad)
        return notRun(QStringLiteral("bad_path"));

    const QString lexical = QDir::cleanPath(scope.rootDir.absoluteFilePath(path));
    QString abs = lexical;
    if (!hasRef) {
        const QString canon = QFileInfo(lexical).canonicalFilePath();
        if (!canon.isEmpty())
            abs = canon;
    }
    const QString rel = scope.rootDir.relativeFilePath(abs);
    bool ok = underRoot(abs, scope.root);
    if (ok && scope.hasAllowed) {
        ok = false;
        for (const QString &g : scope.allowed) {
            if (globMatch(g, rel)) {
                ok = true;
                break;
            }
        }
    }
    if (!ok)
        return {QStringLiteral("outside_allowed"), {}, {}};

    const QByteArray utf8 = o.value(QStringLiteral("text")).toString().toUtf8();
    if (utf8.size() > kMaxTextBytes)
        return notRun(QStringLiteral("text_too_long"));
    QByteArray needle = normaliseQuotation(utf8);
    if (needle.isEmpty())
        return notRun(QStringLiteral("empty_text"));
    if (hasRef && badRef(ref))
        return notRun(QStringLiteral("bad_ref"));

    Subject &s = cache.fetch(scope.root, hasRef, ref, rel, abs, i);
    if (!s.reason.isEmpty())
        return notRun(s.reason);
    ItemOutcome out;
    const Normalised *in = &s.norm;
    qsizetype first = in->text.indexOf(needle);
    if (first < 0) {
        const QByteArray unmarked = normaliseQuotation(utf8, CommentMarks::DropAll);
        if (!unmarked.isEmpty()) {
            if (!s.unmarked) s.unmarked = normalise(s.raw, CommentMarks::DropRepeated);
            first = s.unmarked->text.indexOf(unmarked);
        }
        if (first < 0) {
            out.result = QStringLiteral("miss");
            describeMiss(out.finding, needle, s);
            return out;
        }
        needle = unmarked;
        in = &*s.unmarked;
    }
    out.result = QStringLiteral("hit");
    if (o.contains(QStringLiteral("line"))) {
        const int tolerance = o.contains(QStringLiteral("tolerance"))
                                  ? o.value(QStringLiteral("tolerance")).toInt()
                                  : scope.tolerance;
        const auto [line, near] = nearestOccurrence(
            needle, first, s, *in, o.value(QStringLiteral("line")).toInt(), tolerance);
        if (!near) {
            out.result = QStringLiteral("hit_displaced");
            out.finding[QStringLiteral("line")] = line;
        }
    }
    return out;
}

} // namespace

QJsonObject run(const QString &rootIn, const QJsonObject &args, qsizetype heldBudget)
{
    // Shape (§ 2.1): a wrong shape refuses the whole call.
    const QJsonValue itemsV = args.value(QStringLiteral("items"));
    if (!itemsV.isArray())
        return refuse(QStringLiteral("\"items\" must be an array of 1 to %1 objects").arg(kMaxItems));
    const QJsonArray items = itemsV.toArray();
    if (items.isEmpty() || items.size() > kMaxItems)
        return refuse(QStringLiteral("\"items\" holds %1 entries; 1 to %2 are accepted")
                          .arg(items.size()).arg(kMaxItems));
    for (qsizetype i = 0; i < items.size(); ++i) {
        const QJsonValue v = items.at(i);
        const QJsonObject o = v.toObject();
        QString why;
        if (!v.isObject())
            why = QStringLiteral("is not an object");
        else if (!o.value(QStringLiteral("path")).isString()
                 || o.value(QStringLiteral("path")).toString().isEmpty())
            why = QStringLiteral("\"path\" is not a non-empty string");
        else if (!o.value(QStringLiteral("text")).isString())
            why = QStringLiteral("\"text\" is not a string");
        else if (o.contains(QStringLiteral("ref")) && !o.value(QStringLiteral("ref")).isString())
            why = QStringLiteral("\"ref\" is not a string");
        else if (o.contains(QStringLiteral("line")) && !isIntAtLeast(o.value(QStringLiteral("line")), 1))
            why = QStringLiteral("\"line\" is not an integer of 1 or more");
        else if (o.contains(QStringLiteral("tolerance"))
                 && !isIntAtLeast(o.value(QStringLiteral("tolerance")), 0))
            why = QStringLiteral("\"tolerance\" is not an integer of 0 or more");
        if (!why.isEmpty())
            return refuse(QStringLiteral("items[%1] %2").arg(i).arg(why));
    }
    // ANTS-5732 — default 3, measured (§ 2.3).
    int callTolerance = 3;
    if (args.contains(QStringLiteral("tolerance"))) {
        if (!isIntAtLeast(args.value(QStringLiteral("tolerance")), 0))
            return refuse(QStringLiteral("\"tolerance\" is not an integer of 0 or more"));
        callTolerance = args.value(QStringLiteral("tolerance")).toInt();
    }
    QStringList allowed;
    const bool hasAllowed = args.contains(QStringLiteral("allowed"));
    if (hasAllowed) {
        const QJsonValue a = args.value(QStringLiteral("allowed"));
        if (!a.isArray())
            return refuse(QStringLiteral("\"allowed\" must be an array of non-empty strings"));
        const QJsonArray arr = a.toArray();
        for (qsizetype i = 0; i < arr.size(); ++i) {
            if (!arr.at(i).isString() || arr.at(i).toString().isEmpty())
                return refuse(QStringLiteral("allowed[%1] is not a non-empty string").arg(i));
            allowed.append(arr.at(i).toString());
        }
    }

    const QString root = QFileInfo(rootIn).canonicalFilePath();
    const CallScope scope{root, QDir(root), hasAllowed, allowed, callTolerance};
    SubjectCache cache;
    cache.budget = heldBudget;
    int nHit = 0, nDisplaced = 0, nMiss = 0, nNotRun = 0, nOutside = 0;
    QJsonArray results, findings, checkErrors;

    for (qsizetype i = 0; i < items.size(); ++i) {
        const QJsonObject o = items.at(i).toObject();
        const QString path = o.value(QStringLiteral("path")).toString();
        const bool hasRef = o.contains(QStringLiteral("ref"));
        const QString ref = o.value(QStringLiteral("ref")).toString();
        ItemOutcome outcome = evaluateItem(o, i, scope, cache);
        const QString &result = outcome.result;
        const QString &reason = outcome.reason;
        QJsonObject &finding = outcome.finding;

        results.append(QJsonObject{{QStringLiteral("index"), int(i)},
                                   {QStringLiteral("result"), result}});
        if (result == QLatin1String("hit")) {
            ++nHit;
            continue;
        }
        if (result == QLatin1String("hit_displaced"))
            ++nDisplaced;
        else if (result == QLatin1String("miss"))
            ++nMiss;
        else if (result == QLatin1String("outside_allowed"))
            ++nOutside;
        else if (result == QLatin1String("not_run"))
            ++nNotRun;
        else  // a new result kind needs its own count here and in `counts`
            Q_ASSERT_X(false, "quotation_check", "result kind with no count");
        finding[QStringLiteral("index")] = int(i);
        finding[QStringLiteral("path")] = path;
        if (hasRef)
            finding[QStringLiteral("ref")] = ref;
        finding[QStringLiteral("kind")] = result;
        if (!reason.isEmpty()) {
            finding[QStringLiteral("reason")] = reason;
            checkErrors.append(QJsonObject{{QStringLiteral("index"), int(i)},
                                           {QStringLiteral("reason"), reason}});
        }
        findings.append(finding);
    }

    QJsonObject env{
        {QStringLiteral("ok"), true},
        {QStringLiteral("items_checked"), int(items.size())},
        {QStringLiteral("counts"), QJsonObject{{QStringLiteral("hit"), nHit},
                                               {QStringLiteral("hit_displaced"), nDisplaced},
                                               {QStringLiteral("miss"), nMiss},
                                               {QStringLiteral("not_run"), nNotRun},
                                               {QStringLiteral("outside_allowed"), nOutside}}},
        {QStringLiteral("files_read"), cache.filesRead},
        {QStringLiteral("normaliser"), QString::fromLatin1(kNormaliser)},
        {QStringLiteral("results"), results},
        {QStringLiteral("findings"), findings},
        {QStringLiteral("check_errors"), checkErrors},
    };
    // § 2.4: max_bytes trims `results` only; findings is never trimmed.
    const auto cap = RemoteControl::capJsonArrayToBytes(
        env, QStringLiteral("results"), QStringLiteral("results_dropped"),
        args.value(QStringLiteral("max_bytes")).toInt(0));
    if (cap.capClamped)
        env[QStringLiteral("bytes_cap_clamped")] = true;
    return env;
}

} // namespace QuotationCheck
