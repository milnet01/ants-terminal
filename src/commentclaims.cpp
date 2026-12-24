// ANTS-5786 — see commentclaims.h. Contract:
// tests/features/mcp_comment_claims/spec.md.
//
// Each file's comments are harvested by its comment syntax, then each block
// is searched for four claim shapes. Findings are only what a lookup
// decides; a name the lookup cannot reach (a Qt or std symbol, a bare file
// name, a capped walk) is skipped or counted, never reported as dead.

#include "commentclaims.h"
#include "digitseparator.h"
#include "mcprefusal.h"

#include "codewalk.h"
#include "fileoutline.h"
#include "paginationengine.h"
#include "pathvalidation.h"
#include "projectsettings.h"
#include "quotationcheckverb.h"
#include "symbolquery.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>

namespace CommentClaims {
namespace {

inline constexpr int kDefaultLimit = 500;
inline constexpr int kMaxLimit = 5000;
inline constexpr int kMaxOffset = 1000000;
inline constexpr int kMinQuotation = 12;
int g_maxPaths = 200000;   // walkPaths' bound on a huge root (ANTS-6628 seam)

// True when the text between a file name and a quotation attributes the one
// to the other: nothing, punctuation, or one linking word ("src/a.cpp says").
// Mere nearness is not enough: a comment naming a spec beside a quoted
// phrase is not quoting the spec.
bool attributes(QString between) {
    static const QRegularExpression punct(QStringLiteral("[\\s:,()\u2014\u2013-]+"));
    between.replace(punct, QStringLiteral(" "));
    between = between.trimmed().toLower();
    static const QSet<QString> kLinks = {
        QStringLiteral("says"), QStringLiteral("said"), QStringLiteral("reads"),
        QStringLiteral("states"), QStringLiteral("holds"), QStringLiteral("has"),
        QStringLiteral("contains"), QStringLiteral("quotes"), QStringLiteral("writes"),
        QStringLiteral("prints"), QStringLiteral("emits"), QStringLiteral("in"),
        QStringLiteral("from")};
    return between.isEmpty() || kLinks.contains(between);
}

enum class Family { None, CLike, Hash, Lua, Asm, Css, Markup };

// ANTS-7443 (F437) — suffixes FileOutline already classifies come from its
// lists; the sets here hold only what FileOutline does not read. Hash is asked
// first: FileOutline's brace family includes Ruby, whose comments are `#`.
Family familyBySuffix(const QString &fileName) {
    // ANTS-6430 — a template reads as the file it makes.
    if (fileName.endsWith(QLatin1String(".in"))) return familyBySuffix(fileName.chopped(3));
    static const QSet<QString> kHashNames = {
        QStringLiteral("CMakeLists.txt"), QStringLiteral("Makefile"), QStringLiteral("PKGBUILD"),
        QStringLiteral("Dockerfile"), QStringLiteral("Containerfile")};
    if (kHashNames.contains(fileName)) return Family::Hash;
    static const QSet<QString> kOtherC = {
        QStringLiteral("qml"), QStringLiteral("m"), QStringLiteral("mm"), QStringLiteral("zig"),
        QStringLiteral("jsonc"), QStringLiteral("json5")};   // ANTS-6909 — JSON with comments
    static const QSet<QString> kOtherHash = {
        QStringLiteral("py"), QStringLiteral("toml"), QStringLiteral("rb"),
        QStringLiteral("pl"), QStringLiteral("r"), QStringLiteral("nix"),
        QStringLiteral("fish"), QStringLiteral("zsh"), QStringLiteral("ksh"),
        QStringLiteral("spec"), QStringLiteral("mk")};   // ANTS-6430 — RPM spec
    const QString s = QFileInfo(fileName).suffix().toLower();
    if (kOtherHash.contains(s) || FileOutline::isShExt(s) || FileOutline::isCmakeExt(s)
        || FileOutline::isYamlExt(s))
        return Family::Hash;
    if (kOtherC.contains(s) || FileOutline::isCFamilyExt(s) || FileOutline::isGlslExt(s)
        || FileOutline::isGenericExt(s))
        return Family::CLike;
    if (s == QLatin1String("lua")) return Family::Lua;
    if (FileOutline::isAsmExt(s)) return Family::Asm;   // ANTS-6801
    if (CodeWalk::isStyleSheet(fileName)) return Family::Css;     // ANTS-7869
    if (CodeWalk::isMarkupPage(fileName)) return Family::Markup;
    return Family::None;
}

// ANTS-5806 — a file with no telling suffix, by its first line: a zsh
// completion's `#compdef`, or a `#!` naming an interpreter with `#` comments.
Family familyFor(const QString &fileName, const QString &text) {
    const Family byName = familyBySuffix(fileName);
    if (byName != Family::None) return byName;
    static const QRegularExpression hashScript(QStringLiteral(
        R"(^(?:#compdef\b|#!.*\b(?:(?:ba|z|k|da|a|fi)?sh|python[0-9.]*|ruby|perl|make)\b))"));
    return hashScript.match(text).hasMatch() ? Family::Hash : Family::None;
}

class Harvester {
public:
    Harvester(const QString &text, Family f, int firstLine = 1)
        : m_t(text), m_f(f), m_line(firstLine) {}

    QList<Block> run() {
        const int n = m_t.size();
        if (m_f == Family::Hash && m_t.startsWith(QLatin1String("#!"))) skipToEol();
        while (m_i < n) {
            const QChar c = m_t.at(m_i);
            if (c == QLatin1Char('\n')) { ++m_line; ++m_i; continue; }
            if (m_f == Family::Markup) {
                if (at("<!--")) { blockComment(QStringLiteral("-->"), 4); continue; }
                if (at("{#")) { blockComment(QStringLiteral("#}"), 2); continue; }
                if (c == QLatin1Char('<') && codeBlock()) continue;
            } else if (m_f == Family::Css) {
                // Sass and Less take `//`; a bare url(https://…) is no comment.
                if (at("//") && (m_i == 0 || m_t.at(m_i - 1).isSpace())) { lineComment(2); continue; }
                if (at("/*")) { blockComment(QStringLiteral("*/"), 2); continue; }
                if (c == QLatin1Char('"') || c == QLatin1Char('\'')) { quoted(c); continue; }
            } else if (m_f == Family::CLike) {
                if (at("//")) { lineComment(2); continue; }
                if (at("/*")) { blockComment(QStringLiteral("*/"), 2); continue; }
                if (c == QLatin1Char('"')) { cString(); continue; }
                if (c == QLatin1Char('\'')) { charLiteral(); continue; }
            } else if (m_f == Family::Hash) {
                if (c == QLatin1Char('#') && (m_i == 0 || m_t.at(m_i - 1).isSpace())) {
                    lineComment(1);
                    continue;
                }
                if (at("\"\"\"") || at("'''")) { skipPast(m_t.mid(m_i, 3), 3); continue; }
                if (c == QLatin1Char('"') || c == QLatin1Char('\'')) { quoted(c); continue; }
            } else if (m_f == Family::Lua) {
                if (at("--[[")) { blockComment(QStringLiteral("]]"), 4); continue; }
                if (at("--")) { lineComment(2); continue; }
                if (at("[[")) { skipPast(QStringLiteral("]]"), 2); continue; }
                if (c == QLatin1Char('"') || c == QLatin1Char('\'')) { quoted(c); continue; }
            } else if (m_f == Family::Asm) {
                if (c == QLatin1Char(';')) { lineComment(1); continue; }
                if (c == QLatin1Char('"') || c == QLatin1Char('\'') || c == QLatin1Char('`')) {
                    quoted(c);
                    continue;
                }
            }
            ++m_i;
        }
        return m_blocks;
    }

private:
    bool at(const char *s) const { return m_t.mid(m_i, int(qstrlen(s))) == QLatin1String(s); }

    void skipToEol() {
        while (m_i < m_t.size() && m_t.at(m_i) != QLatin1Char('\n')) ++m_i;
    }

    void addLine(const QString &text, bool lineKind) {
        const CommentLine cl{m_line, text.trimmed()};
        if (lineKind && m_lastLineComment == m_line - 1 && !m_blocks.isEmpty())
            m_blocks.last().append(cl);
        else
            m_blocks.append(Block{cl});
        m_lastLineComment = lineKind ? m_line : -1;
    }

    void lineComment(int markerLen) {
        const int start = m_i + markerLen;
        skipToEol();
        addLine(m_t.mid(start, m_i - start), true);
    }

    void blockComment(const QString &close, int markerLen) {
        const int start = m_i + markerLen;
        int end = m_t.indexOf(close, start);
        if (end < 0) end = m_t.size();
        const QStringList parts = m_t.mid(start, end - start).split(QLatin1Char('\n'));
        static const QRegularExpression lead(QStringLiteral("^\\s*\\*(?!/)"));
        Block b;
        for (int k = 0; k < parts.size(); ++k) {
            QString p = parts.at(k);
            p.remove(lead);
            b.append({m_line + k, p.trimmed()});
        }
        m_blocks.append(b);
        m_line += int(parts.size()) - 1;
        m_lastLineComment = -1;
        m_i = qMin(int(m_t.size()), end + int(close.size()));
    }

    // At a <script> or <style> tag: reads the block's comments by its own
    // syntax and moves past it. False at any other tag.
    bool codeBlock() {  // NOLINT(misc-no-recursion): the block is read as another family
        static const QRegularExpression open(QStringLiteral("<(script|style)\\b[^>]*>"),
                                             QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch m =
            open.match(m_t, m_i, QRegularExpression::NormalMatch,
                       QRegularExpression::AnchorAtOffsetMatchOption);
        if (!m.hasMatch()) return false;
        const int start = int(m.capturedEnd());
        int end = int(m_t.indexOf(QStringLiteral("</") + m.captured(1), start, Qt::CaseInsensitive));
        if (end < 0) end = int(m_t.size());
        const int firstLine = m_line + int(m.captured(0).count(QLatin1Char('\n')));
        const QString body = m_t.mid(start, end - start);
        const bool style = m.captured(1).compare(QLatin1String("style"), Qt::CaseInsensitive) == 0;
        m_blocks += Harvester(body, style ? Family::Css : Family::CLike, firstLine).run();
        m_line = firstLine + int(body.count(QLatin1Char('\n')));
        m_lastLineComment = -1;
        m_i = end;
        return true;
    }

    // Moves past `close`, counting the lines it crosses.
    void skipPast(const QString &close, int openLen) {
        int end = m_t.indexOf(close, m_i + openLen);
        if (end < 0) end = m_t.size();
        m_line += int(m_t.mid(m_i, end - m_i).count(QLatin1Char('\n')));
        m_i = qMin(int(m_t.size()), end + int(close.size()));
    }

    void quoted(QChar q) {
        for (++m_i; m_i < m_t.size() && m_t.at(m_i) != q && m_t.at(m_i) != QLatin1Char('\n'); ++m_i)
            if (m_t.at(m_i) == QLatin1Char('\\')) ++m_i;
        if (m_i < m_t.size() && m_t.at(m_i) == q) ++m_i;
    }

    void cString() {
        // A raw string R"delim( … )delim" may hold `//` and newlines.
        if (m_i > 0 && m_t.at(m_i - 1) == QLatin1Char('R')) {
            const int open = m_t.indexOf(QLatin1Char('('), m_i);
            if (open > 0) {
                const QString close = QLatin1Char(')') + m_t.mid(m_i + 1, open - m_i - 1) + QLatin1Char('"');
                skipPast(close, open - m_i + 1);
                return;
            }
        }
        quoted(QLatin1Char('"'));
    }

    void charLiteral() {
        if (DigitSeparator::at(m_t, m_i)) { ++m_i; return; }
        quoted(QLatin1Char('\''));
    }

    const QString &m_t;
    Family m_f;
    int m_i = 0;
    int m_line = 1;
    int m_lastLineComment = -1;
    QList<Block> m_blocks;
};

struct Row {
    QString file;
    int line = 0;
    QString kind;
    QString quote;
    QString why;
    bool finding = true;
};

// A "see X" naming a symbol, resolved in one walk once every file is read.
struct PendingSymbol {
    Row row;
    QString name;
};

// The block's text joined with spaces, and the offset each line starts at,
// so a match anywhere maps back to its line.
struct Joined {
    QString text;
    QList<int> starts;
    QList<int> lines;
    int lineAt(int offset) const {
        int k = int(std::upper_bound(starts.cbegin(), starts.cend(), offset) - starts.cbegin()) - 1;
        return lines.at(qMax(0, k));
    }
};

Joined join(const Block &b) {
    Joined j;
    for (const CommentLine &cl : b) {
        if (!j.text.isEmpty()) j.text += QLatin1Char(' ');
        j.starts.append(int(j.text.size()));
        j.lines.append(cl.line);
        j.text += cl.text;
    }
    return j;
}

// ANTS-6453 — empty unless `abs` opens as a file inside `root`.
QString readText(const QString &root, const QString &abs) {
    QFile f;
    if (!PathValidation::openInsideProject(f, root, abs)) return QString();
    return QString::fromUtf8(f.readAll());
}

// True when the number at `at` names a place rather than counts anything:
// §2, SS 4, step 6, decisions 3 and 10.
bool isLabelNumber(const QString &text, int at) {
    static const QRegularExpression label(
        QStringLiteral("(?:\u00A7|\\bSS|\\b(?:section|step|decision)s?)\\s*"
                       "(?:\\d[\\d.]*\\s*(?:,|and|or|to)\\s*)*$"),
        QRegularExpression::CaseInsensitiveOption);
    constexpr int kLookBack = 48;
    const int from = qMax(0, at - kLookBack);
    return label.match(text.mid(from, at - from)).hasMatch();
}

// True for "404 keeps": a real HTTP status followed by a verb. "404 files"
// stays a count, because a noun follows it.
bool isHttpStatus(const QString &digits, const QString &word) {
    static const QSet<QString> kCodes = {
        QStringLiteral("200"), QStringLiteral("201"), QStringLiteral("204"), QStringLiteral("301"),
        QStringLiteral("302"), QStringLiteral("304"), QStringLiteral("400"), QStringLiteral("401"),
        QStringLiteral("403"), QStringLiteral("404"), QStringLiteral("409"), QStringLiteral("410"),
        QStringLiteral("422"), QStringLiteral("429"), QStringLiteral("500"), QStringLiteral("502"),
        QStringLiteral("503"), QStringLiteral("504")};
    static const QSet<QString> kVerbs = {
        QStringLiteral("keeps"), QStringLiteral("names"), QStringLiteral("says"),
        QStringLiteral("means"), QStringLiteral("returns"), QStringLiteral("refuses"),
        QStringLiteral("stays"), QStringLiteral("reads"), QStringLiteral("becomes"),
        QStringLiteral("goes")};
    return kCodes.contains(digits) && kVerbs.contains(word);
}

class Checker {
public:
    Checker(const QString &root, const QSet<QString> &ids, const QHash<QString, qint64> &floors)
        : m_root(root), m_ids(ids), m_floors(floors) {}

    void file(const QString &rel, const QString &text) {
        m_dir = QFileInfo(rel).path();
        m_rel = rel;
        const QString name = QFileInfo(rel).fileName();
        if (familyFor(name, text) == Family::None) {
            unread.append(rel);
            return;
        }
        for (const Block &b : harvest(name, text)) {
            ++comments;
            const Joined j = join(b);
            quotations(j);
            seeReferences(j);
            tickets(j);
            census(j);
        }
    }

    QList<Row> rows;
    QList<PendingSymbol> pending;
    QStringList unread;   // walked or named, with no comment syntax this knows
    int comments = 0;
    int pathsUnchecked = 0;   // path references the capped index could not decide

private:
    // `p` as a root-relative path, trying the root then the comment's own
    // directory; empty when neither holds it.
    QString resolve(const QString &p) const {
        const QDir root(m_root);
        if (QFileInfo::exists(root.filePath(p))) return QDir::cleanPath(p);
        QString near = QDir::cleanPath(m_dir + QLatin1Char('/') + p);
        if (!near.startsWith(QLatin1String("..")) && QFileInfo::exists(root.filePath(near))) return near;
        return QString();
    }

    // ANTS-6350 — every file and directory under the root as "/rel", plus each
    // file's "/rel" without its extension. Noise and hidden directories are
    // left out, as a reference into one is not a claim about this project's
    // tree. Walked once, on the first reference the plain lookup cannot find.
    void walkPaths(const QString &dir) {  // NOLINT(misc-no-recursion): directory depth; symlinks are not followed
        const QDir root(m_root);
        const auto entries = QDir(dir).entryInfoList(
            QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
        for (const QFileInfo &fi : entries) {
            // ANTS-6628 — a capped index may lack the path a reference
            // names, so seeReferences counts such a reference as unchecked.
            if (m_paths.size() >= g_maxPaths) {
                m_pathsCapped = true;
                return;
            }
            const QString rel = QLatin1Char('/') + root.relativeFilePath(fi.filePath());
            if (fi.isDir()) {
                if (fi.fileName().startsWith(QLatin1Char('.'))
                    || ProjectSettings::isNoiseDir(fi.fileName()))
                    continue;
                m_paths.append(rel);
                walkPaths(fi.filePath());
                continue;
            }
            m_paths.append(rel);
            if (!fi.suffix().isEmpty())
                m_paths.append(rel.left(rel.size() - fi.suffix().size() - 1));
        }
    }

    static QString lastSegment(const QString &path) {
        return path.mid(path.lastIndexOf(QLatin1Char('/')) + 1);
    }

    // `p` ends some project path on a segment boundary. Several matches still
    // count: this check reports references that name nothing, and it does not
    // guess which of several was meant.
    bool endsAProjectPath(QString p) {
        if (!m_pathsWalked) {
            m_pathsWalked = true;
            walkPaths(m_root);
            for (qsizetype i = 0; i < m_paths.size(); ++i)
                m_byLastSegment[lastSegment(m_paths.at(i))].append(i);
        }
        while (p.endsWith(QLatin1Char('/'))) p.chop(1);
        const QString needle = QLatin1Char('/') + p;
        // ANTS-7371 — a path ending in "/<needle>" shares the needle's last
        // segment, so only that bucket is tested.
        const QList<qsizetype> bucket = m_byLastSegment.value(lastSegment(needle));
        return std::any_of(bucket.cbegin(), bucket.cend(), [&](qsizetype i) {
            return m_paths.at(i).endsWith(needle);
        });
    }

    void add(const Joined &j, int offset, const QString &kind, const QString &quote,
             const QString &why, bool finding = true) {
        rows.append({m_rel, j.lineAt(offset), kind, quote, why, finding});
    }

    void quotations(const Joined &j) {
        static const QRegularExpression pathTok(QStringLiteral(
            "(?<![\\w/.-])((?:[\\w.-]+/)*[\\w-][\\w.-]*\\.[A-Za-z][A-Za-z0-9]{0,5})(?![\\w/])"));
        static const QRegularExpression quote(QStringLiteral("\"([^\"]+)\"|“([^”]+)”"));
        struct Named { int at; int len; QString rel; };
        QList<Named> named;
        for (auto it = pathTok.globalMatch(j.text); it.hasNext();) {
            const auto m = it.next();
            const QString rel = resolve(m.captured(1));
            if (!rel.isEmpty() && QFileInfo(QDir(m_root).filePath(rel)).isFile())
                named.append({int(m.capturedStart(1)), int(m.capturedLength(1)), rel});
        }
        if (named.isEmpty()) return;
        for (auto it = quote.globalMatch(j.text); it.hasNext();) {
            const auto m = it.next();
            const int g = m.captured(1).isNull() ? 2 : 1;
            const QString q = m.captured(g);
            if (q.size() < kMinQuotation || q.contains(QLatin1String("...")) || q.contains(QChar(0x2026)))
                continue;
            QStringList files;
            for (const Named &nm : std::as_const(named)) {
                const int start = int(m.capturedStart(0)), end = int(m.capturedEnd(0));
                if (nm.at + nm.len > start && nm.at < end) continue;   // named inside the quotation
                const QString between = nm.at < start
                    ? j.text.mid(nm.at + nm.len, start - nm.at - nm.len)
                    : j.text.mid(end, nm.at - end);
                if (attributes(between) && !files.contains(nm.rel)) files.append(nm.rel);
            }
            if (files.isEmpty()) continue;
            const QByteArray needle = QuotationCheck::normaliseQuotation(q.toUtf8());
            bool found = false;
            for (const QString &f : std::as_const(files)) found = found || contains(f, needle);
            if (!found)
                add(j, int(m.capturedStart(g)), QStringLiteral("missing_quotation"), q,
                    QStringLiteral("%1 does not contain this text").arg(files.join(QStringLiteral(", "))));
        }
    }

    bool contains(const QString &rel, const QByteArray &needle) {
        if (!m_normalised.contains(rel))
            m_normalised.insert(rel, QuotationCheck::normalise(
                readText(m_root, QDir(m_root).filePath(rel)).toUtf8()).text);
        return m_normalised.value(rel).contains(needle);
    }

    void seeReferences(const Joined &j) {
        static const QRegularExpression see(QStringLiteral("\\b[Ss]ee\\s+(?:also\\s+)?(`[^`]+`|\\S+)"));
        static const QRegularExpression symbol(QStringLiteral("^[A-Za-z_]\\w*(?:::[A-Za-z_]\\w*)*$"));
        static const QRegularExpression camel(QStringLiteral("[a-z][A-Z]"));
        static const QRegularExpression lower(QStringLiteral("[a-z]"));
        static const QRegularExpression foreign(QStringLiteral("^(?:Q[A-Z]|std::|boost::|testing::)"));
        static const QRegularExpression suffix(QStringLiteral(
            "\\.(?:md|cpp|cc|c|h|hpp|py|sh|json|txt|cmake|ya?ml|lua|qml|ui|qrc|toml)$"));
        for (auto it = see.globalMatch(j.text); it.hasNext();) {
            const auto m = it.next();
            // A "see" inside a code span is an example being shown, not a
            // reference being made.
            if (j.text.left(int(m.capturedStart(0))).count(QLatin1Char('`')) % 2 == 1) continue;
            QString tok = m.captured(1);
            const bool ticked = tok.startsWith(QLatin1Char('`'));
            tok.remove(QLatin1Char('`'));
            while (!tok.isEmpty() && QStringLiteral("(\"'").contains(tok.front())) tok.remove(0, 1);
            // `()` is part of a symbol, so it is kept while other closing
            // punctuation is trimmed.
            while (!tok.isEmpty() && !tok.endsWith(QLatin1String("()"))
                   && QStringLiteral(".,;:)\"'").contains(tok.back()))
                tok.chop(1);
            const int hash = tok.indexOf(QLatin1Char('#'));
            if (hash > 0) tok.truncate(hash);
            static const QRegularExpression lineRef(QStringLiteral(":\\d+(?:-\\d+)?$"));
            tok.remove(lineRef);
            if (tok.isEmpty()) continue;
            const int at = int(m.capturedStart(1));
            if (tok.contains(QLatin1Char('/'))) {
                // A token starting with `-` is a flag (`--skip-repo/--auto-skip-repos`).
                if (tok.contains(QLatin1String("://")) || tok.startsWith(QLatin1Char('~'))
                    || tok.startsWith(QLatin1Char('-'))
                    || tok.startsWith(QLatin1Char('/')) || tok.contains(QLatin1Char('*'))
                    || tok.contains(QLatin1Char('<')) || tok.contains(QLatin1Char('{'))
                    || tok.contains(QLatin1Char('$')))
                    continue;
                if (resolve(tok).isEmpty() && !endsAProjectPath(tok)) {
                    if (m_pathsCapped)
                        ++pathsUnchecked;
                    else
                        add(j, at, QStringLiteral("dead_reference"), m.captured(0).trimmed(),
                            QStringLiteral("no file or directory %1 under the project").arg(tok));
                }
                continue;
            }
            if (suffix.match(tok).hasMatch()) continue;   // a bare file name: not looked up
            const bool parens = tok.endsWith(QLatin1String("()"));
            if (parens) tok.chop(2);
            if (!symbol.match(tok).hasMatch() || foreign.match(tok).hasMatch()) continue;
            if (!lower.match(tok).hasMatch()) continue;   // a macro or CMake variable
            // A bare word is too often a library or enum name; it needs `::`,
            // `()` or backticks to be read as the project's own symbol.
            if (!tok.contains(QLatin1String("::")) && !parens && !ticked) continue;
            if (!tok.contains(QLatin1String("::")) && !camel.match(tok).hasMatch()
                && !tok.contains(QLatin1Char('_')))
                continue;
            const QString last = tok.section(QLatin1String("::"), -1);
            pending.append({{m_rel, j.lineAt(at), QStringLiteral("dead_reference"),
                             m.captured(0).trimmed(),
                             QStringLiteral("no definition of %1 found").arg(last), true},
                            last});
        }
    }

    void tickets(const Joined &j) {
        if (m_floors.isEmpty()) return;
        // ANTS-7298 — `ANTS-0.7.52` is a version, not ANTS-0; an id below its
        // prefix's first roadmap item is an example; a repeat on one line is
        // one claim.
        static const QRegularExpression id(
            QStringLiteral("\\b([A-Z][A-Z0-9]*)-(\\d+)\\b(?!\\.\\d)"));
        QSet<QString> seen;
        for (auto it = id.globalMatch(j.text); it.hasNext();) {
            const auto m = it.next();
            const auto floor = m_floors.constFind(m.captured(1));
            if (floor == m_floors.cend() || m.captured(2).toLongLong() < *floor
                || m_ids.contains(m.captured(0)))
                continue;
            const QString key = QString::number(j.lineAt(int(m.capturedStart(0))))
                                + QLatin1Char(' ') + m.captured(0);
            if (seen.contains(key)) continue;
            seen.insert(key);
            add(j, int(m.capturedStart(0)), QStringLiteral("unknown_ticket"), m.captured(0),
                QStringLiteral("%1 is not in the roadmap").arg(m.captured(0)));
        }
    }

    void census(const Joined &j) {
        static const QRegularExpression approx(QStringLiteral("~\\s?(\\d[\\d,]*)(?:[- ][A-Za-z]+)?"));
        static const QRegularExpression nLine(QStringLiteral("(?<![\\w.-])\\d+-line\\b"));
        static const QRegularExpression plural(QStringLiteral(
            "(?<![\\w.\\-/#:~$])(\\d{1,3}(?:,\\d{3})+|\\d+)(?![\\d.:%/,-])\\s+(?:[A-Za-z][\\w-]*\\s+)?([a-z]{3,}s)\\b"));
        static const QSet<QString> kUnits = {
            QStringLiteral("seconds"), QStringLiteral("minutes"), QStringLiteral("hours"),
            QStringLiteral("days"), QStringLiteral("weeks"), QStringLiteral("months"),
            QStringLiteral("years"), QStringLiteral("milliseconds"), QStringLiteral("microseconds"),
            QStringLiteral("nanoseconds"), QStringLiteral("secs"), QStringLiteral("mins"),
            QStringLiteral("bytes"), QStringLiteral("bits"), QStringLiteral("kilobytes"),
            QStringLiteral("megabytes"), QStringLiteral("gigabytes"), QStringLiteral("degrees"),
            QStringLiteral("radians"), QStringLiteral("pixels")};
        const QString why = QStringLiteral("a count that goes stale when the code changes");
        QSet<int> taken;
        for (auto it = approx.globalMatch(j.text); it.hasNext();) {
            const auto m = it.next();
            taken.insert(int(m.capturedStart(1)));   // the digit, as the later passes key on it
            add(j, int(m.capturedStart(0)), QStringLiteral("census_number"), m.captured(0), why, false);
        }
        for (auto it = nLine.globalMatch(j.text); it.hasNext();) {
            const auto m = it.next();
            if (taken.contains(int(m.capturedStart(0)))) continue;
            taken.insert(int(m.capturedStart(0)));
            add(j, int(m.capturedStart(0)), QStringLiteral("census_number"), m.captured(0), why, false);
        }
        for (auto it = plural.globalMatch(j.text); it.hasNext();) {
            const auto m = it.next();
            if (taken.contains(int(m.capturedStart(1))) || kUnits.contains(m.captured(2))) continue;
            QString digits = m.captured(1);
            digits.remove(QLatin1Char(','));
            if (digits.toLongLong() < 2 || isLabelNumber(j.text, int(m.capturedStart(1)))
                || isHttpStatus(digits, m.captured(2)))
                continue;
            add(j, int(m.capturedStart(1)), QStringLiteral("census_number"), m.captured(0), why, false);
        }
    }

    QString m_root;
    QStringList m_paths;        // endsAProjectPath's index, built on first use
    QHash<QString, QList<qsizetype>> m_byLastSegment;   // last segment -> m_paths rows
    bool m_pathsWalked = false;
    bool m_pathsCapped = false;  // walkPaths stopped at g_maxPaths
    QSet<QString> m_ids;
    QHash<QString, qint64> m_floors;  // ticket prefix -> lowest roadmap item number
    QString m_dir;
    QString m_rel;
    QHash<QString, QByteArray> m_normalised;
};

// Every item id the roadmap files declare, read from the bullet that opens
// each item (`- 📋 [ANTS-1] …` or `- **ANTS-1** …`), plus every id of a
// declared prefix the changelog cites: a shipped item leaves the roadmap and
// stays in the changelog (ANTS-5795).
struct KnownIds {
    QSet<QString> ids;
    // ANTS-7298 — each ticket prefix and its lowest item number. Read from
    // items at the left margin: an indented bullet is an item body quoting an
    // example (`  - ✅ [DEMO-0003]`), not this project's prefix. A roadmap
    // whose items are all indented falls back to every item.
    QHash<QString, qint64> floors;
};

KnownIds roadmapIds(const QString &rootCanonical) {
    const QDir root(rootCanonical);
    const ProjectSettings::Settings settings = ProjectSettings::load(rootCanonical);
    QStringList files{settings.roadmap.value_or(QStringLiteral("ROADMAP.md"))};
    const QDir archive(root.filePath(QStringLiteral("docs/roadmap")));
    for (const QString &f : archive.entryList({QStringLiteral("*.md")}, QDir::Files))
        files.append(QStringLiteral("docs/roadmap/") + f);
    static const QRegularExpression item(
        QStringLiteral("^([ \\t]*)[-*]\\s+(?:\\S+\\s+)?(?:\\[|\\*\\*)(([A-Z][A-Z0-9]*)-(\\d+))(?:\\]|\\*\\*)"),
        QRegularExpression::MultilineOption);
    KnownIds known;
    QSet<QString> &ids = known.ids;
    QHash<QString, qint64> indentedFloors;
    for (const QString &f : std::as_const(files)) {
        for (auto it = item.globalMatch(readText(rootCanonical, root.filePath(f))); it.hasNext();) {
            const QRegularExpressionMatch m = it.next();
            // ANTS-6784 — INV-<n> names a spec invariant; a roadmap item quoting
            // one (`  - **INV-1** …`) does not make INV a ticket prefix.
            if (m.captured(3) == QLatin1String("INV")) continue;
            ids.insert(m.captured(2));
            QHash<QString, qint64> &floors =
                m.captured(1).isEmpty() ? known.floors : indentedFloors;
            const qint64 n = m.captured(4).toLongLong();
            const auto at = floors.find(m.captured(3));
            if (at == floors.end()) floors.insert(m.captured(3), n);
            else if (n < *at) *at = n;
        }
    }
    if (known.floors.isEmpty()) known.floors = indentedFloors;

    static const QRegularExpression cited(QStringLiteral("\\b([A-Z][A-Z0-9]*)-\\d+\\b"));
    const QString changelog = readText(
        rootCanonical,
        root.filePath(settings.changelog.value_or(QStringLiteral("CHANGELOG.md"))));
    for (auto it = cited.globalMatch(changelog); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        if (known.floors.contains(m.captured(1))) ids.insert(m.captured(0));
    }
    return known;
}

} // namespace

int setMaxPathsForTest(int n) {
    const int was = g_maxPaths;
    g_maxPaths = n;
    return was;
}

QList<Block> harvest(const QString &fileName, const QString &text) {
    const Family f = familyFor(fileName, text);
    if (f == Family::None) return {};
    return Harvester(text, f).run();
}

QJsonObject run(const QString &rootCanonical, const QJsonObject &args) {
    const QString verb = QStringLiteral("comment_claims");
    int limit = 0;
    const QJsonObject badLimit = mcp::boundedInt(args, verb, QStringLiteral("limit"),
                                                 kDefaultLimit, 1, kMaxLimit, &limit);
    if (!badLimit.isEmpty()) return badLimit;
    int offset = 0;
    const QJsonObject badOffset = mcp::boundedInt(args, verb, QStringLiteral("offset"),
                                                  0, 0, kMaxOffset, &offset);
    if (!badOffset.isEmpty()) return badOffset;
    const CodeWalk::Result files = CodeWalk::collectFromArgs(rootCanonical, args, verb, /*includeStyles=*/true);
    if (!files.refusal.isEmpty()) return files.refusal;

    const KnownIds known = roadmapIds(rootCanonical);

    const QDir root(rootCanonical);
    Checker checker(rootCanonical, known.ids, known.floors);
    for (const QString &abs : files.files) checker.file(root.relativeFilePath(abs), readText(rootCanonical, abs));

    QList<Row> rows = checker.rows;
    int unchecked = 0;
    if (!checker.pending.isEmpty()) {
        QStringList names;
        for (const PendingSymbol &p : std::as_const(checker.pending)) names.append(p.name);
        names.removeDuplicates();
        SymbolQuery::Options opts;
        opts.maxResults = 1;
        const QHash<QString, SymbolQuery::DefResult> defs =
            SymbolQuery::findDefinitions(rootCanonical, names, opts);
        for (const PendingSymbol &p : std::as_const(checker.pending)) {
            const SymbolQuery::DefResult r = defs.value(p.name);
            if (!r.ok || !r.definitions.isEmpty()) continue;
            if (r.walkCapped) { ++unchecked; continue; }
            rows.append(p.row);
        }
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) {
        if (a.file != b.file) return a.file < b.file;
        return a.line < b.line;
    });

    QJsonArray findings, candidates;
    QHash<QString, int> seq;
    int findingsTotal = 0, candidatesTotal = 0;
    for (const Row &r : std::as_const(rows)) {
        const QString key = QStringLiteral("%1:%2:%3").arg(r.file).arg(r.line).arg(r.kind);
        QJsonObject o;
        o[QStringLiteral("id")] = key + QLatin1Char(':') + QString::number(seq[key]++);
        o[QStringLiteral("file")] = r.file;
        o[QStringLiteral("line")] = r.line;
        o[QStringLiteral("kind")] = r.kind;
        o[QStringLiteral("quote")] = r.quote;
        o[QStringLiteral("why")] = r.why;
        if (r.finding) {
            if (findingsTotal++ < limit) findings.append(o);
        } else if (candidatesTotal++ >= offset && candidates.size() < limit) {
            candidates.append(o);
        }
    }

    QJsonObject scanned = CodeWalk::scannedSummary(files);
    scanned[QStringLiteral("comments")] = checker.comments;
    scanned[QStringLiteral("findings_total")] = findingsTotal;
    scanned[QStringLiteral("candidates_total")] = candidatesTotal;
    scanned[QStringLiteral("symbols_unchecked")] = unchecked;
    scanned[QStringLiteral("paths_unchecked")] = checker.pathsUnchecked;
    scanned[QStringLiteral("unread_files")] = static_cast<int>(checker.unread.size());
    // Set below, once the size cap has had its cut; `truncated` in `scanned`
    // is the file walk's own cap.
    scanned[QStringLiteral("rows_truncated")] = false;
    QJsonObject env;
    env[QStringLiteral("ok")] = true;
    env[QStringLiteral("findings")] = findings;
    env[QStringLiteral("candidates")] = candidates;
    env[QStringLiteral("limit")] = limit;
    env[QStringLiteral("scanned")] = scanned;
    QJsonArray notCovered{
        QStringLiteral("a bare file name after \"see\" (no directory), which could live anywhere"),
        QStringLiteral("Qt, std and other library names, which the project does not define"),
        QStringLiteral("a quotation not directly beside the file it is attributed to"),
        QStringLiteral("a bare name after \"see\" with no ::, () or backticks"),
        QStringLiteral("under a directory, a file codebase_index does not index, such as Lua, "
                       "fish, zsh or an extensionless script that is not an executable shell or "
                       "Python one: name it in paths")};
    if (!checker.unread.isEmpty()) {
        constexpr int kNamed = 20;
        const qsizetype more = checker.unread.size() - kNamed;
        notCovered.append(QStringLiteral("files with no known comment syntax, so not read: %1%2")
                              .arg(checker.unread.mid(0, kNamed).join(QStringLiteral(", ")),
                                   more > 0 ? QStringLiteral(" and %1 more").arg(more) : QString()));
    }
    env[QStringLiteral("not_covered")] = notCovered;

    // ANTS-7813 — findings are decided defects and are never cut; candidates
    // are leads. A reply over the soft cap spills, and the spill previews one
    // array and dropped the findings beside it, so candidates are cut to fit.
    // Findings alone over the cap still spill, as the previewed array.
    const int cap = PaginationEngine::softCapBytes();
    const auto bytes = [](const QJsonValue &v) {
        return v.isArray() ? QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact).size()
                           : QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact).size();
    };
    if (bytes(env) > cap) {
        constexpr qint64 kHintRoom = 384;
        QJsonObject bare = env;
        bare[QStringLiteral("candidates")] = QJsonArray();
        qint64 used = bytes(bare) + kHintRoom;
        QJsonArray kept;
        for (const QJsonValue &v : std::as_const(candidates)) {
            const qint64 sz = bytes(QJsonArray{v}) - 1;   // its bytes plus a comma
            if (used + sz > cap) break;
            kept.append(v);
            used += sz;
        }
        if (kept.size() < candidates.size()) {
            candidates = kept;
            env[QStringLiteral("candidates")] = kept;
        }
    }

    // ANTS-7967 — say what was left out and how to get it, under `warning`,
    // which a fields projection and a spilled reply both keep.
    QStringList cut;
    const int end = offset + static_cast<int>(candidates.size());
    if (end < candidatesTotal) {
        if (candidates.isEmpty()) {
            cut << QStringLiteral("no room for any of the %1 candidates; narrow paths to see them")
                       .arg(candidatesTotal);
        } else {
            env[QStringLiteral("next_offset")] = end;
            cut << QStringLiteral("candidates %1 to %2 of %3 returned; pass offset:%2 for the rest")
                       .arg(offset + 1).arg(end).arg(candidatesTotal);
        }
    }
    if (findingsTotal > limit)
        cut << QStringLiteral("findings cut to %1 of %2; pass a higher limit (at most %3)")
                   .arg(limit).arg(findingsTotal).arg(kMaxLimit);
    if (!cut.isEmpty()) {
        scanned[QStringLiteral("rows_truncated")] = true;
        env[QStringLiteral("scanned")] = scanned;
        env[QStringLiteral("truncated")] = true;
        env[QStringLiteral("warning")] = cut.join(QStringLiteral(". ")) + QLatin1Char('.');
    }
    return env;
}

} // namespace CommentClaims
