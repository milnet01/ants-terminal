// ANTS-5602 — see sourcescrapes.h. Contract:
// tests/features/mcp_source_scrapes/spec.md.
//
// A test file is cut into statements (comments, preprocessor lines and
// string contents removed, each literal replaced by a placeholder), then
// walked once: a statement that reads a path binds the variable it assigns,
// and the literal arguments of a scrape call on a reading value are
// anchors. Deliberately looser than a C++ parser; what it cannot follow is
// counted or named in not_covered, never guessed. Python, shell, JavaScript
// and TypeScript tests get a line scan for reads and one-line anchors: see
// analyseScript.

#include "sourcescrapes.h"
#include "anchorhold.h"
#include "digitseparator.h"
#include "mcprefusal.h"

#include "buildtargets.h"
#include "codewalk.h"
#include "pathvalidation.h"
#include "projectsettings.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>

#include <algorithm>
#include <limits>
#include <optional>

namespace SourceScrapes {
namespace {

constexpr QChar kLitOpen = QChar(0x01);
constexpr QChar kLitClose = QChar(0x02);

// Regex text for one character, and for one literal's placeholder around
// `index`: built from kLitOpen and kLitClose, so changing either reaches
// every pattern below.
QString charRe(QChar c) {
    return QStringLiteral("\\x{%1}").arg(int(c.unicode()), 0, 16);
}
QString litRe(const QString &index) {
    return charRe(kLitOpen) + index + charRe(kLitClose);
}
// One placeholder, capturing the literal's index.
const QRegularExpression &litIndexRe() {
    static const QRegularExpression re(litRe(QStringLiteral("(\\d+)")));
    return re;
}

inline constexpr int kDefaultLimit = 500;
inline constexpr int kMaxLimit = 5000;

struct Literal {
    QString text;
    int line = 0;
};

struct Event {
    enum Kind { Stmt, Open, Close } kind = Stmt;
    QString code;
    int line = 0;
};

bool isIdentChar(QChar c) { return c.isLetterOrNumber() || c == QLatin1Char('_'); }

// Cuts `text` into statements and brace events. A brace inside parentheses
// (a lambda or an initialiser list in an argument) stays in its statement.
// False when a raw string that never closes stopped it: the rest of the file
// is not read (ANTS-6628).
bool lex(const QString &text, QList<Event> *events, QList<Literal> *lits) {
    bool whole = true;
    const int n = text.size();
    int line = 1;
    int paren = 0;
    QString code;
    int codeLine = 0;
    bool lineStart = true;
    const auto put = [&](const QString &s) {
        if (code.trimmed().isEmpty() && !s.trimmed().isEmpty()) codeLine = line;
        code += s;
    };
    const auto emitStmt = [&](Event::Kind kind) {
        if (kind == Event::Stmt && code.trimmed().isEmpty()) {
            code.clear();
            return;
        }
        events->append({kind, code, codeLine ? codeLine : line});
        code.clear();
        codeLine = 0;
    };
    for (int i = 0; i < n; ++i) {
        const QChar c = text.at(i);
        if (c == QLatin1Char('\n')) {
            ++line;
            lineStart = true;
            code += QLatin1Char(' ');
            continue;
        }
        if (lineStart && c.isSpace()) continue;
        if (lineStart && c == QLatin1Char('#')) {
            // A preprocessor line, with its backslash continuations.
            while (i < n && text.at(i) != QLatin1Char('\n')) {
                if (text.at(i) == QLatin1Char('\\') && i + 1 < n && text.at(i + 1) == QLatin1Char('\n')) {
                    ++line;
                    ++i;
                }
                ++i;
            }
            --i;
            continue;
        }
        lineStart = false;
        if (c == QLatin1Char('/') && i + 1 < n && text.at(i + 1) == QLatin1Char('/')) {
            while (i + 1 < n && text.at(i + 1) != QLatin1Char('\n')) ++i;
            continue;
        }
        if (c == QLatin1Char('/') && i + 1 < n && text.at(i + 1) == QLatin1Char('*')) {
            for (i += 2; i + 1 < n && !(text.at(i) == QLatin1Char('*') && text.at(i + 1) == QLatin1Char('/')); ++i)
                if (text.at(i) == QLatin1Char('\n')) ++line;
            ++i;
            code += QLatin1Char(' ');
            continue;
        }
        if (c == QLatin1Char('"')) {
            // The prefix (R, u8, u8R, L…) is taken off the statement text so a
            // placeholder reads the same whatever kind of literal it was.
            int p = code.size();
            while (p > 0 && isIdentChar(code.at(p - 1))) --p;
            const QString prefix = code.mid(p);
            static const QStringList kRaw = {QStringLiteral("R"), QStringLiteral("u8R"),
                                             QStringLiteral("uR"), QStringLiteral("UR"),
                                             QStringLiteral("LR")};
            static const QStringList kPlain = {QStringLiteral("u8"), QStringLiteral("u"),
                                               QStringLiteral("U"), QStringLiteral("L")};
            const bool raw = kRaw.contains(prefix);
            if (raw || kPlain.contains(prefix)) code.chop(prefix.size());
            Literal lit;
            lit.line = line;
            if (raw) {
                const int open = text.indexOf(QLatin1Char('('), i + 1);
                if (open < 0) { whole = false; break; }
                const QString close = QLatin1Char(')') + text.mid(i + 1, open - i - 1) + QLatin1Char('"');
                const int end = text.indexOf(close, open + 1);
                if (end < 0) { whole = false; break; }
                lit.text = text.mid(open + 1, end - open - 1);
                line += int(lit.text.count(QLatin1Char('\n')));
                i = end + close.size() - 1;
            } else {
                int j = i + 1;
                while (j < n && text.at(j) != QLatin1Char('"') && text.at(j) != QLatin1Char('\n')) {
                    if (text.at(j) == QLatin1Char('\\') && j + 1 < n) ++j;
                    ++j;
                }
                lit.text = text.mid(i + 1, j - i - 1);
                i = j;
            }
            put(QString(kLitOpen) + QString::number(lits->size()) + kLitClose);
            lits->append(lit);
            continue;
        }
        if (c == QLatin1Char('\'')) {
            if (DigitSeparator::at(text, i)) continue;
            int j = i + 1;
            while (j < n && text.at(j) != QLatin1Char('\'') && text.at(j) != QLatin1Char('\n')) {
                if (text.at(j) == QLatin1Char('\\') && j + 1 < n) ++j;
                ++j;
            }
            put(QStringLiteral("' '"));
            i = j;
            continue;
        }
        if (c == QLatin1Char('(')) ++paren;
        if (c == QLatin1Char(')') && paren > 0) --paren;
        if (paren == 0 && c == QLatin1Char('{')) {
            emitStmt(Event::Open);
            continue;
        }
        if (paren == 0 && c == QLatin1Char('}')) {
            emitStmt(Event::Stmt);
            events->append({Event::Close, QString(), line});
            continue;
        }
        if (paren == 0 && c == QLatin1Char(';')) {
            emitStmt(Event::Stmt);
            continue;
        }
        put(QString(c));
    }
    emitStmt(Event::Stmt);
    return whole;
}

// The literal indices of an argument made only of literals ("a" "b"), else
// empty.
QList<int> literalsOnly(const QString &arg) {
    static const QRegularExpression re(
        QStringLiteral("^\\s*(?:") + litRe(QStringLiteral("\\d+")) + QStringLiteral("\\s*)+$"));
    static const QRegularExpression wrapped(QStringLiteral(
        "^\\s*(?:QStringLiteral|QLatin1String|QLatin1StringView|QByteArrayLiteral|QString|"
        "QByteArray|std::string|std::string_view)\\s*\\((.*)\\)\\s*$"));
    QString a = arg;
    const auto w = wrapped.match(a);
    if (w.hasMatch()) a = w.captured(1);
    if (!re.match(a).hasMatch()) return {};
    QList<int> out;
    for (auto it = litIndexRe().globalMatch(a); it.hasNext();) out.append(it.next().captured(1).toInt());
    return out;
}

// The literals inside a regex construction in `arg`, else empty.
QList<int> regexLiterals(const QString &arg) {
    static const QRegularExpression re(
        QStringLiteral("(?:std::w?regex|QRegularExpression)\\s*[({]\\s*(.*)$"));
    const auto m = re.match(arg);
    if (!m.hasMatch()) return {};
    QList<int> out;
    for (auto it = litIndexRe().globalMatch(m.captured(1)); it.hasNext();)
        out.append(it.next().captured(1).toInt());
    return out;
}

// Top-level arguments of the call whose '(' is at `open`; `*end` gets the
// index of its ')'.
QStringList callArgs(const QString &code, int open, int *end) {
    QStringList args;
    int depth = 0;
    int start = open + 1;
    for (int i = open; i < code.size(); ++i) {
        const QChar c = code.at(i);
        if (c == QLatin1Char('(') || c == QLatin1Char('[') || c == QLatin1Char('{')) ++depth;
        else if (c == QLatin1Char(')') || c == QLatin1Char(']') || c == QLatin1Char('}')) {
            if (--depth == 0) {
                args.append(code.mid(start, i - start));
                *end = i;
                return args;
            }
        } else if (c == QLatin1Char(',') && depth == 1) {
            args.append(code.mid(start, i - start));
            start = i + 1;
        }
    }
    *end = code.size();
    return args;
}

std::optional<QString> under(const QString &base, const QString &rel);

class Pass {
public:
    Pass(const QString &text, const Readers &r, const std::function<bool(const QString &)> &existing,
         QHash<QString, QSet<QString>> *exportHelpers, const QStringList &fileDirs = {},
         const ByName &byName = {}, const ListFiles &listFiles = {})
        : m_r(r), m_existing(existing), m_export(exportHelpers), m_byName(byName),
          m_listFiles(listFiles) {
        m_out.cutShort = !lex(text, &m_events, &m_lits);
        for (const QString &d : fileDirs) m_dirs.insert(d);
        static const QRegularExpression ident(QStringLiteral("\\b[A-Za-z_]\\w*\\b"));
        for (const Event &e : std::as_const(m_events))
            for (auto it = ident.globalMatch(e.code); it.hasNext();) {
                const QString id = it.next().captured(0);
                if (m_r.dirTokens.contains(id)) m_dirs.insert(m_r.dirTokens.value(id));
            }
    }

    FileResult run() {
        for (const Event &e : std::as_const(m_events)) {
            if (e.kind == Event::Open) open(e);
            else if (e.kind == Event::Close) close();
            else statement(e.code, e.line);
        }
        return m_out;
    }

private:
    struct Item {
        QString test;
        QString function;
        QSet<QString> returnReads;
    };

    void open(const Event &e) {
        static const QRegularExpression ns(
            QStringLiteral("^\\s*(?:inline\\s+)?namespace\\b|^\\s*extern\\s*") + charRe(kLitOpen));
        const bool isNs = ns.match(e.code).hasMatch();
        if (!isNs && m_itemDepth == 0) {
            m_item = Item();
            m_locals.clear();
            m_localRegex.clear();
            m_localLits.clear();
            static const QRegularExpression test(
                QStringLiteral("^\\s*TEST(?:_F|_P)?\\s*\\(\\s*(\\w+)\\s*,\\s*(\\w+)"));
            static const QRegularExpression lambda(QStringLiteral("(\\w+)\\s*=\\s*\\["));
            static const QRegularExpression fn(QStringLiteral("(\\w+)\\s*\\("));
            const auto t = test.match(e.code);
            if (t.hasMatch()) {
                m_item.test = t.captured(1) + QLatin1Char('.') + t.captured(2);
            } else if (const auto l = lambda.match(e.code); l.hasMatch()) {
                m_item.function = l.captured(1);
            } else if (const auto f = fn.match(e.code);
                       f.hasMatch() && !e.code.left(f.capturedStart()).contains(QLatin1Char('='))) {
                // An `=` inside the parameter list is a default argument, not
                // an assignment, so only one before the name rules it out.
                m_item.function = f.captured(1);
                m_definedFns.insert(m_item.function);
                // ANTS-6292 — a default argument naming a file
                // (`source(const char *rel = "x.cpp")`) is what a bare call reads.
                m_item.returnReads = reads(e.code, e.line, false);
            }
        } else if (!isNs) {
            statement(e.code, e.line);
        }
        m_braces.append(isNs);
        if (!isNs) ++m_itemDepth;
    }

    void close() {
        if (m_braces.isEmpty()) return;
        const bool isNs = m_braces.takeLast();
        if (isNs) return;
        if (--m_itemDepth > 0) return;
        if (!m_item.function.isEmpty() && !m_item.returnReads.isEmpty()) {
            m_fileHelpers.insert(m_item.function, m_item.returnReads);
            if (m_export) m_export->insert(m_item.function, m_item.returnReads);
        }
        m_item = Item();
        m_locals.clear();
        m_localRegex.clear();
        m_localLits.clear();
    }

    QHash<QString, QSet<QString>> &bindings() { return m_itemDepth == 0 ? m_fileBindings : m_locals; }
    QHash<QString, QList<int>> &regexVars() { return m_itemDepth == 0 ? m_fileRegex : m_localRegex; }
    QHash<QString, QList<int>> &literalVars() { return m_itemDepth == 0 ? m_fileLits : m_localLits; }

    QSet<QString> boundPaths(const QString &id) const {
        if (m_locals.contains(id)) return m_locals.value(id);
        return m_fileBindings.value(id);
    }

    QList<int> regexVar(const QString &id) const {
        if (m_localRegex.contains(id)) return m_localRegex.value(id);
        return m_fileRegex.value(id);
    }

    // A variable holding only a literal (`const std::string call = "f(";`).
    QList<int> literalVar(const QString &id) const {
        if (m_localLits.contains(id)) return m_localLits.value(id);
        return m_fileLits.value(id);
    }

    QSet<QString> helperPaths(const QString &id) const {
        if (m_fileHelpers.contains(id)) return m_fileHelpers.value(id);
        return m_r.helpers.value(id);
    }

    QSet<QString> listed(const QString &code, int line, bool record) {
        static const QRegularExpression token(
            QStringLiteral("\\b([A-Za-z_]\\w*)\\b(?:[\\s)+]*") + litRe(QStringLiteral("(\\d+)"))
            + QStringLiteral(")?"));
        static const QRegularExpression glob(QStringLiteral("^\\*\\.\\w+$"));
        QStringList globs;
        for (auto it = litIndexRe().globalMatch(code); it.hasNext();) {
            const QString &text = m_lits.at(it.next().captured(1).toInt()).text;
            if (glob.match(text).hasMatch()) globs << text;
        }
        if (globs.isEmpty()) globs << QStringLiteral("*");
        const bool recurse = code.contains(QLatin1String("Subdirectories"))
                             || code.contains(QLatin1String("recursive_"));
        QSet<QString> out;
        for (auto it = token.globalMatch(code); it.hasNext();) {
            const auto m = it.next();
            if (!m_r.dirTokens.contains(m.captured(1))) continue;
            const QString written = m.captured(2).isEmpty() ? QString()
                                                            : m_lits.at(m.captured(2).toInt()).text;
            QString sub = written;
            while (sub.startsWith(QLatin1Char('/'))) sub.remove(0, 1);
            const std::optional<QString> dir = under(m_r.dirTokens.value(m.captured(1)), sub);
            if (!dir) continue;
            QSet<QString> found;
            for (const QString &g : std::as_const(globs)) {
                const QStringList files = m_listFiles(*dir, g, recurse);
                found += QSet<QString>(files.cbegin(), files.cend());
            }
            if (record && !found.isEmpty())
                m_out.reads.append({m_item.test, line,
                                    QStringLiteral("%1 \"%2\"").arg(m.captured(1), written), found, true});
            out += found;
        }
        return out;
    }

    // What `code` reads: tokens, helper calls, bound variables and, where the
    // file names a directory token, source-shaped literals under it.
    QSet<QString> reads(const QString &code, int line, bool record) {
        QSet<QString> out;
        static const QRegularExpression ident(QStringLiteral("\\b[A-Za-z_]\\w*\\b"));
        for (auto it = ident.globalMatch(code); it.hasNext();) {
            const auto m = it.next();
            const QString id = m.captured(0);
            int before = m.capturedStart() - 1;
            while (before >= 0 && code.at(before).isSpace()) --before;
            const bool member = before >= 0
                && (code.at(before) == QLatin1Char('.')
                    || (code.at(before) == QLatin1Char('>') && before > 0
                        && code.at(before - 1) == QLatin1Char('-')));
            if (member) continue;
            int after = m.capturedEnd();
            while (after < code.size() && code.at(after).isSpace()) ++after;
            const bool called = after < code.size() && code.at(after) == QLatin1Char('(');
            QSet<QString> direct;
            if (m_r.fileTokens.contains(id)) {
                const QStringList p = m_r.fileTokens.value(id);
                direct = QSet<QString>(p.cbegin(), p.cend());
            } else if (called) {
                direct = helperPaths(id);
            }
            if (!direct.isEmpty()) {
                out += direct;
                if (record) m_out.reads.append({m_item.test, line, id, direct});
            }
            out += boundPaths(id);
        }
        // ANTS-7837 — a directory iterator over a directory token reads every
        // file it matches.
        static const QRegularExpression iterator(
            QStringLiteral("\\b(?:QDirIterator|(?:recursive_)?directory_iterator)\\b"));
        if (m_listFiles && iterator.match(code).hasMatch()) out += listed(code, line, record);
        if (m_byName) {
            // ANTS-6374 — `MACRO "/path"` or `std::string(MACRO) + "/path"`
            // (a root set outside CMake) and `localHelper("name")`. Only a
            // literal naming one file counts.
            static const QRegularExpression glued(
                QStringLiteral("\\b[A-Z][A-Z0-9_]+\\s*(?:\\)\\s*)?\\+?\\s*")
                + litRe(QStringLiteral("(\\d+)")));
            static const QRegularExpression bare(
                QStringLiteral("(?<![\\w.>])([A-Za-z_]\\w*)\\s*\\(\\s*")
                + litRe(QStringLiteral("(\\d+)")) + QStringLiteral("\\s*\\)"));
            static const QRegularExpression shape(
                QStringLiteral("^/?[\\w.+-]+(?:/[\\w.+-]+)*\\.[A-Za-z0-9]+$"));
            const auto take = [&](int litIdx) {
                const Literal &lit = m_lits.at(litIdx);
                if (!shape.match(lit.text).hasMatch()) return;
                const QStringList hits = m_byName(lit.text);
                if (record && hits.size() > 1
                    && std::none_of(hits.cbegin(), hits.cend(), [&out](const QString &h) { return out.contains(h); }))
                    m_out.unresolvedReads.append({lit.line, QLatin1Char('"') + lit.text + QLatin1Char('"'),
                                                  QSet<QString>(hits.cbegin(), hits.cend())});
                if (hits.size() != 1 || out.contains(hits.first())) return;
                out.insert(hits.first());
                if (record)
                    m_out.reads.append({m_item.test, lit.line,
                                        QLatin1Char('"') + lit.text + QLatin1Char('"'), {hits.first()}});
            };
            for (auto it = glued.globalMatch(code); it.hasNext();)
                take(it.next().captured(1).toInt());
            for (auto it = bare.globalMatch(code); it.hasNext();) {
                const auto m = it.next();
                if (m_definedFns.contains(m.captured(1))) take(m.captured(2).toInt());
            }
        }
        if (!m_dirs.isEmpty()) {
            const QRegularExpression &idx = litIndexRe();
            static const QRegularExpression shape(
                QStringLiteral("^/?[\\w.+-]+(?:/[\\w.+-]+)*\\.[A-Za-z0-9]+$"));
            // ANTS-6340 — `path(DIR) / ".." / "engine" / "a.cpp"` is one path.
            static const QRegularExpression chain(
                litRe(QStringLiteral("\\d+")) + QStringLiteral("(?:\\s*/\\s*")
                + litRe(QStringLiteral("\\d+")) + QStringLiteral(")+"));
            for (auto ci = chain.globalMatch(code); ci.hasNext();) {
                const QString links = ci.next().captured(0);
                QStringList parts;
                int firstLine = 0;
                for (auto li = idx.globalMatch(links); li.hasNext();) {
                    const Literal &lit = m_lits.at(li.next().captured(1).toInt());
                    if (parts.isEmpty()) firstLine = lit.line;
                    parts << lit.text;
                }
                const QString joined = parts.join(QLatin1Char('/'));
                for (const QString &dir : std::as_const(m_dirs)) {
                    const QString rel = QDir::cleanPath(dir.isEmpty() ? joined : dir + QLatin1Char('/') + joined);
                    if (rel.startsWith(QLatin1String("..")) || rel.startsWith(QLatin1Char('/')) || !m_existing(rel))
                        continue;
                    out.insert(rel);
                    if (record) m_out.reads.append({m_item.test, firstLine, joined, {rel}});
                }
            }
            for (auto it = idx.globalMatch(code); it.hasNext();) {
                const Literal &lit = m_lits.at(it.next().captured(1).toInt());
                if (!shape.match(lit.text).hasMatch()) continue;
                for (const QString &dir : std::as_const(m_dirs)) {
                    QString rel = QDir::cleanPath(dir.isEmpty() ? lit.text : dir + QLatin1Char('/') + lit.text);
                    while (rel.startsWith(QLatin1Char('/'))) rel.remove(0, 1);
                    if (rel.startsWith(QLatin1String("..")) || !m_existing(rel)) continue;
                    out.insert(rel);
                    if (record)
                        m_out.reads.append({m_item.test, lit.line,
                                            QLatin1Char('"') + lit.text + QLatin1Char('"'), {rel}});
                }
            }
        }
        return out;
    }

    void addAnchor(const QList<int> &lits, bool regex, const QSet<QString> &paths) {
        if (lits.isEmpty() || paths.isEmpty()) return;
        QString text;
        for (int i : lits) text += m_lits.at(i).text;
        const int line = m_lits.at(lits.first()).line;
        const QString key = QStringLiteral("%1:%2:%3").arg(line).arg(regex).arg(text);
        if (m_seen.contains(key)) return;
        m_seen.insert(key);
        m_out.anchors.append({m_item.test, line, text, regex, paths});
    }

    // One argument used as a search pattern: a literal, a regex built from
    // literals, or a regex variable. False when it is none of these.
    bool anchorArg(const QString &arg, bool regexCall, const QSet<QString> &paths) {
        if (const QList<int> l = literalsOnly(arg); !l.isEmpty()) {
            addAnchor(l, regexCall, paths);
            return true;
        }
        if (const QList<int> l = regexLiterals(arg); !l.isEmpty()) {
            addAnchor(l, true, paths);
            return true;
        }
        static const QRegularExpression bare(QStringLiteral("^\\s*(\\w+)\\s*$"));
        if (const auto m = bare.match(arg); m.hasMatch()) {
            if (const QList<int> l = regexVar(m.captured(1)); !l.isEmpty()) {
                addAnchor(l, true, paths);
                return true;
            }
            if (const QList<int> l = literalVar(m.captured(1)); !l.isEmpty()) {
                addAnchor(l, regexCall, paths);
                return true;
            }
        }
        return false;
    }

    void anchors(const QString &code, const QSet<QString> &stmtReads) {
        static const QRegularExpression call(QStringLiteral("([A-Za-z_]\\w*)\\s*\\("));
        static const QStringList kFinds = {
            QStringLiteral("find"), QStringLiteral("rfind"), QStringLiteral("contains"),
            QStringLiteral("indexOf"), QStringLiteral("lastIndexOf"), QStringLiteral("count")};
        static const QRegularExpression leadIdent(QStringLiteral("^\\s*([A-Za-z_]\\w*)\\b"));
        for (auto it = call.globalMatch(code); it.hasNext();) {
            const auto m = it.next();
            const QString name = m.captured(1);
            int end = 0;
            const QStringList args = callArgs(code, m.capturedEnd() - 1, &end);
            int before = m.capturedStart() - 1;
            while (before >= 0 && code.at(before).isSpace()) --before;
            const bool method = before >= 0
                && (code.at(before) == QLatin1Char('.')
                    || (code.at(before) == QLatin1Char('>') && before > 0
                        && code.at(before - 1) == QLatin1Char('-')));
            if (method) {
                int r = before - (code.at(before) == QLatin1Char('.') ? 1 : 2);
                while (r >= 0 && code.at(r).isSpace()) --r;
                QSet<QString> recv;
                QString recvId;
                if (r >= 0 && code.at(r) == QLatin1Char(')')) {
                    recv = stmtReads;
                } else {
                    int s = r;
                    while (s >= 0 && isIdentChar(code.at(s))) --s;
                    recvId = code.mid(s + 1, r - s);
                    recv = boundPaths(recvId);
                }
                if (kFinds.contains(name) && !recv.isEmpty() && !args.isEmpty()) {
                    if (!anchorArg(args.first(), false, recv)) m_out.unresolved.append(recv);
                } else if (name == QLatin1String("replace") && !recv.isEmpty() && !args.isEmpty()) {
                    // ANTS-7834 — the replaced text is pinned. std::string's
                    // replace takes a position, so no literal is no anchor.
                    anchorArg(args.first(), false, recv);
                } else if ((name == QLatin1String("match") || name == QLatin1String("globalMatch"))
                           && !regexVar(recvId).isEmpty() && !args.isEmpty()) {
                    const auto a = leadIdent.match(args.first());
                    if (a.hasMatch()) addAnchor(regexVar(recvId), true, boundPaths(a.captured(1)));
                }
                continue;
            }
            if (args.size() < 2) continue;
            // The call searches the first argument holding a read; past the
            // first place that argument must be the bare name (ANTS-7013:
            // `get_body("r_mesh.c", mesh, "tile_size", &b)`).
            const auto first = leadIdent.match(args.first());
            QSet<QString> paths = first.hasMatch() ? boundPaths(first.captured(1)) : QSet<QString>();
            qsizetype searched = 0;
            while (paths.isEmpty() && ++searched < args.size()) paths = boundPaths(args.at(searched).trimmed());
            if (paths.isEmpty()) continue;
            const bool regexCall = name.startsWith(QLatin1String("regex_"));
            for (qsizetype i = searched + 1; i < args.size(); ++i) anchorArg(args.at(i), regexCall, paths);
        }
    }

    // A '=' or '+=' at the statement's own level, with its position, or -1.
    static int assignment(const QString &code, bool *append) {
        int depth = 0;
        for (int i = 0; i < code.size(); ++i) {
            const QChar c = code.at(i);
            if (c == QLatin1Char('(') || c == QLatin1Char('[') || c == QLatin1Char('{') || c == QLatin1Char('<')) ++depth;
            else if (c == QLatin1Char(')') || c == QLatin1Char(']') || c == QLatin1Char('}') || c == QLatin1Char('>')) {
                if (depth > 0) --depth;
            } else if (c == QLatin1Char('=') && depth == 0) {
                const QChar prev = i > 0 ? code.at(i - 1) : QChar();
                const QChar next = i + 1 < code.size() ? code.at(i + 1) : QChar();
                if (next == QLatin1Char('=')) { ++i; continue; }
                if (prev == QLatin1Char('!') || prev == QLatin1Char('<') || prev == QLatin1Char('>')
                    || prev == QLatin1Char('=')) continue;
                *append = prev == QLatin1Char('+');
                return *append ? i - 1 : i;
            }
        }
        return -1;
    }

    // ANTS-7013 — a call given a read file's text and `&b` fills `b` from it.
    void bindOutArguments(const QString &code) {
        static const QRegularExpression call(QStringLiteral("([A-Za-z_]\\w*)\\s*\\("));
        static const QRegularExpression outArg(QStringLiteral("^\\s*&\\s*([A-Za-z_]\\w*)\\s*$"));
        for (auto it = call.globalMatch(code); it.hasNext();) {
            int end = 0;
            const QStringList args = callArgs(code, it.next().capturedEnd() - 1, &end);
            QSet<QString> from;
            QStringList filled;
            for (const QString &arg : args) {
                if (const auto o = outArg.match(arg); o.hasMatch()) filled << o.captured(1);
                else from += reads(arg, 0, false);
            }
            if (from.isEmpty()) continue;
            for (const QString &name : std::as_const(filled)) bindings()[name] = from;
        }
    }

    // ANTS-6777 — a directory token joined to a variable, in a test, on a
    // statement that read nothing. A lambda's parameter is left out: its calls
    // name the file.
    void noteUnresolved(const QString &code, int line) {
        static const QRegularExpression lambda(
            QStringLiteral("\\]\\s*\\(([^()]*)\\)"));
        static const QRegularExpression lastIdent(QStringLiteral("(\\w+)\\s*$"));
        for (auto it = lambda.globalMatch(code); it.hasNext();)
            for (const QString &p : it.next().captured(1).split(QLatin1Char(',')))
                if (const auto m = lastIdent.match(p); m.hasMatch()) m_lambdaParams.insert(m.captured(1));
        static const QRegularExpression joined(
            QStringLiteral("\\b([A-Za-z_]\\w*)\\b[\\s)]*(?:[+/]?\\s*") + litRe(QStringLiteral("\\d+"))
            + QStringLiteral("[\\s)]*)?[+/]\\s*([A-Za-z_]\\w*)\\b(?!\\s*\\()"));
        for (auto it = joined.globalMatch(code); it.hasNext();) {
            const auto m = it.next();
            if (!m_r.dirTokens.contains(m.captured(1)) || m_lambdaParams.contains(m.captured(2))) continue;
            m_out.unresolvedReads.append({line, m.captured(1) + QLatin1String(" + ") + m.captured(2),
                                          {m_r.dirTokens.value(m.captured(1))}});
            return;
        }
    }

    void statement(const QString &code, int line) {
        const QSet<QString> r = reads(code, line, true);
        bindOutArguments(code);
        anchors(code, r);
        if (r.isEmpty() && !m_item.test.isEmpty()) noteUnresolved(code, line);
        // `for (const char *f : {A, B})` — the loop name reads what the list does.
        static const QRegularExpression rangeFor(
            QStringLiteral("^\\s*for\\s*\\([^;:]*(?:::[^;:]*)*?\\b(\\w+)\\s*(?<!:):(?!:)"));
        if (const auto f = rangeFor.match(code); f.hasMatch()) {
            int end = 0;
            callArgs(code, int(code.indexOf(QLatin1Char('('))), &end);
            const qsizetype from = f.capturedEnd(0);
            const QSet<QString> list = reads(code.mid(from, end - from), line, false);
            if (list.isEmpty()) bindings().remove(f.captured(1));
            else bindings()[f.captured(1)] = list;
        }

        static const QRegularExpression regexDecl(QStringLiteral(
            "\\b(?:std::w?regex|QRegularExpression)\\s+(\\w+)\\s*[({=]"));
        if (const auto m = regexDecl.match(code); m.hasMatch()) {
            QList<int> lits;
            for (auto it = litIndexRe().globalMatch(code); it.hasNext();) lits.append(it.next().captured(1).toInt());
            if (!lits.isEmpty()) regexVars().insert(m.captured(1), lits);
        }

        static const QRegularExpression ret(QStringLiteral("^\\s*return\\b"));
        if (!m_item.function.isEmpty() && ret.match(code).hasMatch()) m_item.returnReads += r;

        bool append = false;
        const int eq = assignment(code, &append);
        static const QRegularExpression lastIdent(QStringLiteral("([A-Za-z_]\\w*)\\s*$"));
        if (eq >= 0) {
            const QString lhs = code.left(eq);
            const auto m = lastIdent.match(lhs);
            if (!m.hasMatch() || lhs.contains(QLatin1Char('(')) || lhs.contains(QLatin1Char('.'))
                || lhs.contains(QLatin1String("->")))
                return;
            if (const QList<int> l = literalsOnly(code.mid(eq + (append ? 2 : 1))); !append && !l.isEmpty())
                literalVars().insert(m.captured(1), l);
            if (append) bindings()[m.captured(1)] += r;
            else if (!r.isEmpty()) bindings()[m.captured(1)] = r;
            else bindings().remove(m.captured(1));
            return;
        }
        if (r.isEmpty()) return;
        // `std::ifstream f(SRC_X_PATH)` and `ss << f.rdbuf()` carry the read
        // to the variable a later `.str()` assignment takes it from.
        static const QRegularExpression parenDecl(QStringLiteral(
            "^\\s*(?:const\\s+)?[\\w:<>]+\\s*[*&]?\\s+(\\w+)\\s*\\("));
        static const QRegularExpression shift(QStringLiteral("^\\s*(\\w+)\\s*<<"));
        if (const auto m = parenDecl.match(code); m.hasMatch()) bindings()[m.captured(1)] += r;
        else if (const auto s = shift.match(code); s.hasMatch()) bindings()[s.captured(1)] += r;
    }

    const Readers &m_r;
    const std::function<bool(const QString &)> &m_existing;
    QHash<QString, QSet<QString>> *m_export;
    QList<Event> m_events;
    QList<Literal> m_lits;
    QSet<QString> m_dirs;
    ByName m_byName;
    ListFiles m_listFiles;
    QSet<QString> m_definedFns;   // functions this file defines (ANTS-6374)
    QSet<QString> m_lambdaParams;
    QList<bool> m_braces;   // true for a namespace brace
    int m_itemDepth = 0;
    Item m_item;
    QHash<QString, QSet<QString>> m_locals, m_fileBindings, m_fileHelpers;
    QHash<QString, QList<int>> m_localRegex, m_fileRegex, m_localLits, m_fileLits;
    QSet<QString> m_seen;
    FileResult m_out;
};

// ANTS-6285 — `c` too, as FileOutline::isCFamilyExt has it.
bool isCppSource(const QString &rel) {
    static const QStringList kSuffixes = {
        QStringLiteral("c"),
        QStringLiteral("cpp"), QStringLiteral("cc"), QStringLiteral("cxx"), QStringLiteral("h"),
        QStringLiteral("hh"), QStringLiteral("hpp"), QStringLiteral("hxx")};
    return kSuffixes.contains(QFileInfo(rel).suffix());
}

bool isHeader(const QString &rel) {
    const QString s = QFileInfo(rel).suffix();
    return s.startsWith(QLatin1Char('h'));
}

bool isPython(const QString &rel) { return QFileInfo(rel).suffix() == QLatin1String("py"); }

bool isShell(const QString &rel) {
    const QString s = QFileInfo(rel).suffix();
    return s == QLatin1String("sh") || s == QLatin1String("bash");
}

// ANTS-8010 — the JavaScript and TypeScript suffixes CodeWalk admits.
bool isJavaScript(const QString &rel) {
    static const QStringList kSuffixes = {
        QStringLiteral("js"), QStringLiteral("jsx"), QStringLiteral("mjs"),
        QStringLiteral("cjs"), QStringLiteral("ts"), QStringLiteral("tsx")};
    return kSuffixes.contains(QFileInfo(rel).suffix());
}

// `rel` under the root-relative `base`, root-relative itself; "" is the root,
// and nothing past the root is a repository path.
std::optional<QString> under(const QString &base, const QString &rel) {
    const QString p = QDir::cleanPath(base.isEmpty() ? rel : base + QLatin1Char('/') + rel);
    if (p == QLatin1String("..") || p.startsWith(QLatin1String("../")) || p.startsWith(QLatin1Char('/')))
        return std::nullopt;
    return p == QLatin1String(".") ? QString() : p;
}

// Whether group `n` took part in the match. hasCaptured needs Qt 6.3.
bool took(const QRegularExpressionMatch &m, int n) { return m.capturedStart(n) >= 0; }

// Python's lines with comments and triple-quoted strings blanked; line numbers
// hold. A fixture inside a docstring reads nothing.
QStringList pythonCodeLines(const QString &text) {
    QStringList lines = text.split(QLatin1Char('\n'));
    QString closing;
    for (QString &line : lines) {
        QString kept;
        int i = 0;
        while (i < line.size()) {
            if (!closing.isEmpty()) {
                const int end = line.indexOf(closing, i);
                if (end < 0) break;
                i = end + closing.size();
                closing.clear();
                continue;
            }
            const QChar c = line.at(i);
            if (c == QLatin1Char('#')) break;
            if (c != QLatin1Char('"') && c != QLatin1Char('\'')) {
                kept += c;
                ++i;
                continue;
            }
            if (line.mid(i, 3) == QString(3, c)) {
                closing = QString(3, c);
                i += 3;
                continue;
            }
            int j = i + 1;
            while (j < line.size() && line.at(j) != c) j += line.at(j) == QLatin1Char('\\') ? 2 : 1;
            kept += line.mid(i, j - i + 1);
            i = j + 1;
        }
        line = kept;
    }
    return lines;
}

// Each name a Python file's imports bind, to the dotted module it stands for.
QHash<QString, QString> pythonImports(const QString &code) {
    QHash<QString, QString> out;
    static const QRegularExpression plain(
        QStringLiteral("^\\s*import\\s+(\\w[\\w.]*)(?:\\s+as\\s+(\\w+))?\\s*$"),
        QRegularExpression::MultilineOption);
    for (auto it = plain.globalMatch(code); it.hasNext();) {
        const auto m = it.next();
        const QString first = m.captured(1).section(QLatin1Char('.'), 0, 0);
        if (took(m, 2)) out.insert(m.captured(2), m.captured(1));
        else out.insert(first, first);
    }
    static const QRegularExpression from(
        QStringLiteral("^\\s*from\\s+(\\w[\\w.]*)\\s+import\\s+(?:\\(([^)]*)\\)|(.*))$"),
        QRegularExpression::MultilineOption);
    static const QRegularExpression name(QStringLiteral("(\\w+)(?:\\s+as\\s+(\\w+))?"));
    for (auto it = from.globalMatch(code); it.hasNext();) {
        const auto m = it.next();
        const QString names = took(m, 2) ? m.captured(2) : m.captured(3);
        for (auto n = name.globalMatch(names); n.hasNext();) {
            const auto nm = n.next();
            out.insert(took(nm, 2) ? nm.captured(2) : nm.captured(1),
                       m.captured(1) + QLatin1Char('.') + nm.captured(1));
        }
    }
    return out;
}

// The file a dotted module lives in, under each root. A last part naming no
// module is an attribute (`from pkg.store import Klass`, `Klass.method`), so
// the nearest parent that is a module reads.
QString moduleFile(QString dotted, const QStringList &roots,
                   const std::function<bool(const QString &)> &existing) {
    while (!dotted.isEmpty()) {
        const QString rel = QString(dotted).replace(QLatin1Char('.'), QLatin1Char('/'));
        for (const QString &root : roots)
            for (const QString &tail : {rel + QStringLiteral(".py"), rel + QStringLiteral("/__init__.py")}) {
                const std::optional<QString> p = under(root, tail);
                if (p && existing(*p)) return *p;
            }
        dotted = dotted.contains(QLatin1Char('.')) ? dotted.section(QLatin1Char('.'), 0, -2) : QString();
    }
    return QString();
}

// ANTS-6782 — a call that turns a path into its text.
const QRegularExpression &pythonReadCall() {
    static const QRegularExpression re(QStringLiteral("\\.read(?:_text|_bytes)?\\(|getsource\\("));
    return re;
}

// ANTS-7872 — the text a call written at the start of `expr` is given: that of
// each argument that is a name holding a file's text. A helper that cuts a
// function out of a source returns part of that text.
QSet<QString> pythonCallText(const QString &expr, const std::function<QSet<QString>(const QString &)> &textOf) {
    static const QRegularExpression call(QStringLiteral("^\\s*[A-Za-z_][\\w.]*\\("));
    const auto m = call.match(expr);
    if (!m.hasMatch()) return {};
    int end = 0;
    QSet<QString> out;
    for (const QString &arg : callArgs(expr, int(m.capturedEnd(0)) - 1, &end)) out += textOf(arg.trimmed());
    return out;
}

// ANTS-6782 — anchors on one Python line: `"x" in S`, `"x" not in S`,
// `S.count/find/rfind/index/rindex("x")`, `S.replace("x", …)` and
// `re.search/match/fullmatch/findall/finditer(r"x", S)`, where S is a name
// holding a file's text (`textOf`) or a read written inline on this line
// (`lineText`). An f-string and an expression spanning lines are not read,
// except a `replace(` whose literal opens the `next` line.
void pythonAnchors(const QString &line, const QString &next, int lineNo, const QString &test,
                   const std::function<QSet<QString>(const QString &)> &textOf,
                   const QSet<QString> &lineText, FileResult *out) {
    const QString lit = QStringLiteral(
        "(?<![\\w])[rRbBuU]{0,2}(\"(?:[^\"\\\\]|\\\\.)*\"|'(?:[^'\\\\]|\\\\.)*')");
    static const QRegularExpression membership(lit + QStringLiteral("\\s+(?:not\\s+)?in\\s+"));
    static const QRegularExpression method(QStringLiteral(
        "(?<![\\w.])([A-Za-z_]\\w*)\\.(?:count|find|rfind|index|rindex)\\(\\s*") + lit);
    static const QRegularExpression search(QStringLiteral(
        "(?<![\\w.])re\\.(?:search|match|fullmatch|findall|finditer)\\(\\s*") + lit
        + QStringLiteral("\\s*,\\s*"));
    static const QRegularExpression name(QStringLiteral("^([A-Za-z_]\\w*)\\b(?!\\s*[(./])"));
    // The text the expression starting at `pos` holds.
    const auto subject = [&](qsizetype pos) -> QSet<QString> {
        const QString rest = line.mid(pos);
        if (const auto n = name.match(rest); n.hasMatch()) return textOf(n.captured(1));
        return pythonReadCall().match(rest).hasMatch() ? lineText : pythonCallText(rest, textOf);
    };
    const auto add = [&](const QString &quoted, bool regex, const QSet<QString> &paths) {
        if (!paths.isEmpty()) out->anchors.append({test, lineNo, quoted.mid(1, quoted.size() - 2), regex, paths});
    };
    for (auto it = membership.globalMatch(line); it.hasNext();) {
        const auto m = it.next();
        add(m.captured(1), false, subject(m.capturedEnd(0)));
    }
    for (auto it = method.globalMatch(line); it.hasNext();) {
        const auto m = it.next();
        add(m.captured(2), false, textOf(m.captured(1)));
    }
    for (auto it = search.globalMatch(line); it.hasNext();) {
        const auto m = it.next();
        add(m.captured(1), true, subject(m.capturedEnd(0)));
    }
    // ANTS-7834 — the text a test replaces is text it pins.
    static const QRegularExpression replaced(
        QStringLiteral("(?:(?<![\\w.])([A-Za-z_]\\w*)|(\\.read(?:_text|_bytes)?\\([^()]*\\)))"
                       "\\s*\\.replace\\(\\s*") + lit);
    const QString joined = line.trimmed().endsWith(QLatin1String("replace(")) ? line + next.trimmed() : line;
    for (auto it = replaced.globalMatch(joined); it.hasNext();) {
        const auto m = it.next();
        const QSet<QString> paths = took(m, 1) ? textOf(m.captured(1)) : lineText;
        const QString quoted = m.captured(3);
        if (!paths.isEmpty())
            out->anchors.append({test, lineNo + (m.capturedStart(3) >= line.size() ? 1 : 0),
                                 quoted.mid(1, quoted.size() - 2), false, paths});
    }
}

// The patterns scanPython's path forms match, built once. A base is
// `Path(__file__)` or `Path(module.__file__)`, a `Path("src")` from the
// root (ANTS-8131), or a name holding a repository path, each climbing up;
// `tmp_path / "src"` and `tmp_path / Path("src")` have none, so a fixture tree
// reads nothing. `base` is group 1 wherever it is used: the head and its
// climbs, which applyTail walks. Then: join and whole, 2 = the run of
// `/ "piece"` joins (whole allows none, for a value that is only a base);
// walkCall, 2 = the joins, 3 = glob or rglob, 4 = its pattern; osJoin,
// 1 = the dirname(__file__) chain or a name, 2 = the joined string
// arguments; source, 1 = getsource's argument, 2 = the module in
// Path(module.__file__).read_text; rootRead, 1 = the literal of a Path that is
// read or is all a name is given, 2 = the literal `open` reads.
struct PythonPathPatterns {
    QRegularExpression join, whole, assign, def, source, climb, piece;
    // ANTS-6338 — os.path's forms of the same joins.
    QRegularExpression osHereOnly, osJoin;
    QRegularExpression walkCall, osWalk, moduleBase, forIn, readTail, rootRead, with;
};

const PythonPathPatterns &pythonPathPatterns() {
    static const PythonPathPatterns p = [] {
        const QString upward = QStringLiteral(
            "(?:\\.parent\\b|\\.parents\\[\\d+\\]|\\.resolve\\(\\)|\\.absolute\\(\\))*");
        const QString quoted = QStringLiteral("(?:\"[^\"]*\"|'[^']*')");
        const QString pathCall = QStringLiteral("(?<![\\w./])(?<!/ )(?:\\w+\\.)?Path\\(\\s*");
        const QString base = QStringLiteral("((?:pathlib\\.)?Path\\(\\s*(?:[\\w.]+\\.)?__file__\\s*\\)") + upward
                             + QLatin1Char('|') + pathCall + quoted + QStringLiteral("\\s*\\)") + upward
                             + QStringLiteral("|(?<![\\w.])[A-Za-z_]\\w*") + upward + QStringLiteral(")");
        const QString part = QStringLiteral("\\s*/\\s*") + quoted;
        const QString osHere = QStringLiteral(
            "(?:os\\.path\\.dirname\\(\\s*)+(?:os\\.path\\.(?:abspath|realpath)\\(\\s*)?__file__\\s*\\)+");
        PythonPathPatterns r;
        r.join = QRegularExpression(base + QStringLiteral("((?:") + part + QStringLiteral(")+)"));
        r.whole = QRegularExpression(QStringLiteral("^\\s*") + base + QStringLiteral("((?:") + part
                                     + QStringLiteral(")*)\\s*$"));
        r.assign = QRegularExpression(
            QStringLiteral("^\\s*([A-Za-z_]\\w*)(?:\\s*:[^=]+)?\\s*=(?!=)(.+)$"));
        r.def = QRegularExpression(QStringLiteral("^(\\s*)(?:async\\s+)?def\\s+(\\w+)"));
        r.source = QRegularExpression(QStringLiteral(
            "(?<![\\w.])(?:inspect\\.)?getsource\\(\\s*([\\w.]+)\\s*\\)"
            "|Path\\(\\s*(\\w+(?:\\.\\w+)*)\\.__file__\\s*\\)\\.read_(?:text|bytes)"));
        r.climb = QRegularExpression(QStringLiteral("\\.parents\\[(\\d+)\\]|\\.parent\\b"));
        r.piece = QRegularExpression(QStringLiteral("\"([^\"]*)\"|'([^']*)'"));
        r.osHereOnly = QRegularExpression(osHere);
        r.osJoin = QRegularExpression(
            QStringLiteral("os\\.path\\.join\\(\\s*(") + osHere
            + QStringLiteral("|[A-Za-z_]\\w*)((?:\\s*,\\s*(?:\"[^\"]*\"|'[^']*'))+)\\s*\\)"));
        r.walkCall = QRegularExpression(base + QStringLiteral("((?:") + part
            + QStringLiteral(")*)\\)?\\.(r?glob)\\(\\s*[\"']([^\"']+)[\"']"));
        r.osWalk = QRegularExpression(QStringLiteral("(?<![\\w.])os\\.walk\\(\\s*([A-Za-z_]\\w*)\\s*\\)"));
        r.moduleBase = QRegularExpression(QStringLiteral("Path\\(\\s*([\\w.]+)\\.__file__"));
        r.forIn = QRegularExpression(QStringLiteral("\\bfor\\s+(\\w+)\\s+in\\s+(\\w+)\\b"));
        r.with = QRegularExpression(QStringLiteral("^\\s*(?:async\\s+)?with\\s+"));
        r.readTail = QRegularExpression(QStringLiteral("^\\s*\\)*\\s*\\.read(?:_text|_bytes)?\\("));
        // An `open` whose mode writes, appends or creates reads nothing.
        const QString writes = QStringLiteral("(?:mode\\s*=\\s*)?[\"'][^\"']*[wax][^\"']*[\"']");
        r.rootRead = QRegularExpression(
            pathCall + QStringLiteral("(") + quoted + QStringLiteral(")\\s*\\)(?:\\s*$|\\.read_(?:text|bytes)\\(|\\.open\\((?!\\s*")
            + writes + QStringLiteral("))|(?<![\\w.])open\\(\\s*(") + quoted + QStringLiteral(")(?!\\s*,\\s*")
            + writes + QStringLiteral(")"));
        return r;
    }();
    return p;
}

// One Python test file: the files each line reads, with one method per path
// form (a Path join, an os.path join, a glob or walk, getsource, an
// assignment), and the names that carry a path or a file's text from line
// to line.
class PythonScan {
public:
    PythonScan(const QString &rel, const QHash<QString, QString> &imports,
               const QStringList &moduleRoots, const std::function<bool(const QString &)> &existing,
               const ByName &byName, const ListFiles &listFiles, FileResult *out)
        : m_rel(rel), m_imports(imports), m_moduleRoots(moduleRoots), m_existing(existing),
          m_byName(byName), m_listFiles(listFiles), m_out(out) {}

    void run(const QStringList &lines) {
        for (int i = 0; i < lines.size(); ++i) {
            const QString &line = lines.at(i);
            if (line.trimmed().isEmpty()) continue;
            enterLine(line);
            QSet<QString> lineText;   // files whose text this line reads inline
            shadowNames(line);
            collectLoopRoots(line);
            scanJoins(line, i + 1, lineText);
            scanOsJoins(line, i + 1, lineText);
            scanRootReads(line, i + 1, lineText);
            scanWalks(line, i + 1);
            scanOsWalks(line, i + 1);
            scanSources(line, i + 1, lineText);
            const QString body = scanWith(line);
            scanHeldReads(line, lineText);
            pythonAnchors(line, lines.value(i + 1), i + 1, m_test,
                          [this](const QString &name) { return textOf(name); }, lineText, m_out);
            scanAssignment(body, lineText);
            scanDirLiterals(line, i + 1);
        }
    }

private:
    // A top-level line ends the function before it; a test's def starts one.
    void enterLine(const QString &line) {
        const bool topLevel = !line.at(0).isSpace();
        if (const auto d = m_re.def.match(line); d.hasMatch() && d.captured(2).startsWith(QLatin1String("test")))
            m_test = d.captured(2);
        else if (topLevel)
            m_test.clear();
        m_moduleScope = topLevel || m_moduleWith;
        if (topLevel) {
            m_moduleWith = m_re.with.match(line).hasMatch();
            m_locals.clear();
            m_loopRoots.clear();
            m_textLocals.clear();
        }
    }

    // ANTS-8133 — a parameter or a loop's name is not the outer file or path of
    // the same name.
    void shadowNames(const QString &line) {
        static const QRegularExpression loop(QStringLiteral("^\\s*(?:async\\s+)?for\\s+(.+?)\\s+in\\b"));
        static const QRegularExpression name(QStringLiteral("^[\\s(*]*([A-Za-z_]\\w*)"));
        if (const auto d = m_re.def.match(line); d.hasMatch()) {
            int end = 0;
            const qsizetype open = line.indexOf(QLatin1Char('('), d.capturedEnd(0));
            if (open < 0) return;
            for (const QString &arg : callArgs(line, int(open), &end)) {
                const QString param = name.match(arg).captured(1);
                m_locals.insert(param, std::nullopt);
                m_textLocals.insert(param, {});
            }
        } else if (const auto l = loop.match(line); l.hasMatch()) {
            for (const QString &each : l.captured(1).split(QLatin1Char(','))) {
                bindPath(name.match(each).captured(1), std::nullopt);
                bindText(name.match(each).captured(1), {});
            }
        }
    }

    // ANTS-6343 — a loop name over a module-level tuple of roots.
    void collectLoopRoots(const QString &line) {
        for (auto it = m_re.forIn.globalMatch(line); it.hasNext();) {
            const auto m = it.next();
            if (m_rootTuples.contains(m.captured(2))) m_loopRoots.insert(m.captured(1), m_rootTuples.value(m.captured(2)));
        }
    }

    // A join that names a file this repository has; read inline when the line
    // goes on to `.read()` it.
    void recordJoin(const QString &line, int lineNo, const QRegularExpressionMatch &m,
                    const std::optional<QString> &p, QSet<QString> &lineText) {
        if (!p || !m_existing(*p)) return;
        m_out->reads.append({m_test, lineNo, m.captured(0).trimmed(), {*p}});
        if (m_re.readTail.match(line.mid(m.capturedEnd(0))).hasMatch()) lineText.insert(*p);
    }

    void scanJoins(const QString &line, int lineNo, QSet<QString> &lineText) {
        for (auto it = m_re.join.globalMatch(line); it.hasNext();) {
            const auto m = it.next();
            recordJoin(line, lineNo, m, evaluate(m), lineText);
        }
    }

    void scanOsJoins(const QString &line, int lineNo, QSet<QString> &lineText) {
        for (auto it = m_re.osJoin.globalMatch(line); it.hasNext();) {
            const auto m = it.next();
            recordJoin(line, lineNo, m, evaluateOs(m), lineText);
        }
    }

    // ANTS-8131 — `Path("src/a.py").read_text()`, `open("src/a.py")`, or a name
    // given such a Path: the file from the root, where the test runner starts.
    // One the root does not have may be read from another folder, so a file
    // elsewhere it could name is counted as unresolved.
    void scanRootReads(const QString &line, int lineNo, QSet<QString> &lineText) {
        static const QRegularExpression readsOpened(QStringLiteral("^[^()]*\\)\\s*\\.read\\("));
        for (auto it = m_re.rootRead.globalMatch(line); it.hasNext();) {
            const auto m = it.next();
            const bool isPath = took(m, 1);
            // A bare Path is a read only where a name is given it.
            if (!m.captured(0).endsWith(QLatin1Char('(')) && isPath && !m_re.assign.match(line).hasMatch()) continue;
            const QString quoted = m.captured(isPath ? 1 : 2);
            const QString literal = QDir::cleanPath(quoted.mid(1, quoted.size() - 2));
            const QString via = (isPath ? QStringLiteral("Path(") : QStringLiteral("open(")) + quoted + QLatin1Char(')');
            const std::optional<QString> p = under(QString(), literal);
            if (p && m_existing(*p)) {
                m_out->reads.append({m_test, lineNo, via, {*p}});
                if (isPath ? m.captured(0).contains(QLatin1String(").read_"))
                           : readsOpened.match(line.mid(m.capturedEnd(0))).hasMatch())
                    lineText.insert(*p);
                continue;
            }
            QString tail = literal;
            while (tail.startsWith(QLatin1String("../"))) tail.remove(0, 3);
            if (tail.startsWith(QLatin1Char('/'))) continue;
            const QStringList hits = m_byName(tail);
            if (!hits.isEmpty())
                m_out->unresolvedReads.append({lineNo, via, QSet<QString>(hits.cbegin(), hits.cend())});
        }
    }

    void scanWalks(const QString &line, int lineNo) {
        for (auto it = m_re.walkCall.globalMatch(line); it.hasNext();) {
            const auto m = it.next();
            QVector<std::optional<QString>> dirs;
            const QString name = m.captured(1).section(QLatin1Char('.'), 0, 0);
            if (m_loopRoots.contains(name)) {
                for (const auto elems = m_loopRoots.value(name);
                     const QString &root : elems) dirs.append(applyTail(root, m));
            } else {
                dirs.append(evaluate(m));
            }
            // A pattern may name a sub-directory: `glob("pkg/*.py")`.
            const QString pattern = m.captured(4);
            const qsizetype slash = pattern.lastIndexOf(QLatin1Char('/'));
            QSet<QString> found;
            for (std::optional<QString> dir : std::as_const(dirs)) {
                if (dir && slash >= 0) dir = under(*dir, pattern.left(slash));
                if (!dir) continue;
                const QStringList files = m_listFiles(*dir, pattern.mid(slash + 1),
                                                      m.captured(3) == QLatin1String("rglob"));
                found.unite(QSet<QString>(files.cbegin(), files.cend()));
            }
            if (!found.isEmpty()) m_out->reads.append({m_test, lineNo, m.captured(0).trimmed(), found, true});
        }
    }

    void scanOsWalks(const QString &line, int lineNo) {
        for (auto it = m_re.osWalk.globalMatch(line); it.hasNext();) {
            const auto m = it.next();
            const std::optional<QString> dir = osBase(m.captured(1));
            if (!dir) continue;
            const QStringList found = m_listFiles(*dir, QStringLiteral("*"), true);
            if (!found.isEmpty())
                m_out->reads.append({m_test, lineNo, m.captured(0).trimmed(),
                                     QSet<QString>(found.cbegin(), found.cend()), true});
        }
    }

    void scanSources(const QString &line, int lineNo, QSet<QString> &lineText) {
        for (auto it = m_re.source.globalMatch(line); it.hasNext();) {
            const auto m = it.next();
            const QString p = importedFile(took(m, 1) ? m.captured(1) : m.captured(2));
            if (p.isEmpty()) continue;
            m_out->reads.append({m_test, lineNo, m.captured(0), {p}});
            lineText.insert(p);
        }
    }

    // ANTS-8133 — `with open(P) as f:` gives f the file P names, so `f.read()`
    // is a read of it; any other context manager makes f unknown. Returns the
    // statement after the colon, or the line itself where it is no `with`.
    QString scanWith(const QString &line) {
        static const QRegularExpression as(QStringLiteral("\\s+as\\s+([A-Za-z_]\\w*)\\s*[,:]"));
        const auto w = m_re.with.match(line);
        if (!w.hasMatch()) return line;
        qsizetype from = w.capturedEnd(0);
        if (!as.match(line, from).hasMatch()) return line.section(QStringLiteral(": "), 1);
        for (auto it = as.globalMatch(line, from); it.hasNext();) {
            const auto m = it.next();
            bindPath(m.captured(1), openedFile(line.mid(from, m.capturedStart(0) - from)));
            bindText(m.captured(1), {});
            from = m.capturedEnd(0);
        }
        return line.mid(from);
    }

    // The existing file `expr` opens to read, where it is `open(P)` or
    // `P.open()` and nothing more.
    std::optional<QString> openedFile(const QString &expr) const {
        static const QRegularExpression call(QStringLiteral("^\\s*(?:(?:io\\.)?open|(.+)\\.open)\\("));
        static const QRegularExpression writes(
            QStringLiteral("^\\s*(?:mode\\s*=\\s*)?[\"'][rbt+]*[wax][rbt+]*[\"']\\s*$"));
        const auto m = call.match(expr);
        if (!m.hasMatch()) return std::nullopt;
        int end = 0;
        QStringList args = callArgs(expr, int(m.capturedEnd(0)) - 1, &end);
        if (!expr.mid(end + 1).trimmed().isEmpty()) return std::nullopt;
        if (args.isEmpty()) return std::nullopt;   // a bracket inside a string: never closed
        QString path = (took(m, 1) ? m.captured(1) : args.takeFirst()).trimmed();
        if (std::any_of(args.cbegin(), args.cend(),
                        [](const QString &a) { return writes.match(a).hasMatch(); }))
            return std::nullopt;
        if (path.startsWith(QLatin1Char('(')) && path.endsWith(QLatin1Char(')'))) path = path.mid(1, path.size() - 2);
        const auto lit = m_re.piece.match(path);
        const std::optional<QString> p = lit.hasMatch() && lit.capturedLength(0) == path.size()
                                             ? under(QString(), took(lit, 1) ? lit.captured(1) : lit.captured(2))
                                             : pathValue(path);
        return p && m_existing(*p) ? p : std::nullopt;
    }

    // ANTS-7834 — `P.read_text()`, where P holds a file, reads its text.
    void scanHeldReads(const QString &line, QSet<QString> &lineText) const {
        static const QRegularExpression re(
            QStringLiteral("(?<![\\w.])([A-Za-z_]\\w*)\\.read(?:_text|_bytes)?\\("));
        for (auto it = re.globalMatch(line); it.hasNext();) {
            const std::optional<QString> p = pathHeldBy(it.next().captured(1));
            if (p && m_existing(*p)) lineText.insert(*p);
        }
    }

    // ANTS-7837 — beside a name holding a directory, a literal naming a file
    // under it reads that file (`read(SRC / name)` with the name a constant).
    // A literal after `/` or `,` is a join's own piece, often into a tmp_path
    // fixture, so it is left to the join.
    void scanDirLiterals(const QString &line, int lineNo) {
        static const QRegularExpression shape(
            QStringLiteral("^[\\w.+-]+(?:/[\\w.+-]+)*\\.[A-Za-z0-9]+$"));
        QSet<QString> dirs;
        for (const auto *names : {&m_globals, &m_locals})
            for (const std::optional<QString> &held : *names)
                if (held && !held->isEmpty() && !m_existing(*held)) dirs.insert(*held);
        if (dirs.isEmpty()) return;
        for (auto it = m_re.piece.globalMatch(line); it.hasNext();) {
            const auto m = it.next();
            const QString literal = took(m, 1) ? m.captured(1) : m.captured(2);
            if (!shape.match(literal).hasMatch()
                || line.left(m.capturedStart(0)).trimmed().endsWith(QLatin1Char('/'))
                || line.left(m.capturedStart(0)).trimmed().endsWith(QLatin1Char(',')))
                continue;
            for (const QString &dir : std::as_const(dirs)) {
                const std::optional<QString> p = under(dir, literal);
                if (!p || !m_existing(*p)) continue;
                const bool seen = std::any_of(m_out->reads.cbegin(), m_out->reads.cend(), [&](const Read &r) {
                    return r.line == lineNo && r.paths.contains(*p);
                });
                if (!seen) m_out->reads.append({m_test, lineNo, m.captured(0), {*p}});
            }
        }
    }

    // The repository path an expression is, in any of the forms above.
    std::optional<QString> pathValue(const QString &value) const {
        if (const auto w = m_re.whole.match(value); w.hasMatch()) return evaluate(w);
        if (const auto j = m_re.osJoin.match(value); j.hasMatch()) return evaluateOs(j);
        if (const auto h = m_re.osHereOnly.match(value); h.hasMatch()) return osBase(h.captured(0));
        return std::nullopt;
    }

    void bindPath(const QString &name, const std::optional<QString> &path) {
        (m_moduleScope ? m_globals : m_locals).insert(name, path);
    }

    void bindText(const QString &name, const QSet<QString> &files) {
        (m_moduleScope ? m_textGlobals : m_textLocals).insert(name, files);
    }

    // What an assignment binds: a path, a file's text, or a tuple of roots.
    void scanAssignment(const QString &line, const QSet<QString> &lineText) {
        const auto a = m_re.assign.match(line);
        if (!a.hasMatch()) return;
        const QString value = a.captured(2);
        bindPath(a.captured(1), pathValue(value));
        // A read binds the name to its file's text; `b = a` copies a's, and
        // so does `b = part_of(a, …)` (ANTS-7872).
        const QSet<QString> holds = !lineText.isEmpty() && pythonReadCall().match(value).hasMatch()
                                        ? lineText
                                        : textOf(value.trimmed()) + pythonCallText(value, [this](const QString &n) {
                                              return textOf(n);
                                          });
        bindText(a.captured(1), holds);
        const QString tuple = value.trimmed();
        if (m_moduleScope && tuple.size() > 2 && tuple.contains(QLatin1Char(','))
            && (tuple.startsWith(QLatin1Char('(')) || tuple.startsWith(QLatin1Char('[')))) {
            QStringList roots;
            for (const QString &member : tuple.mid(1, tuple.size() - 2).split(QLatin1Char(','))) {
                const auto mw = m_re.whole.match(member);
                const std::optional<QString> root = mw.hasMatch() ? evaluate(mw) : std::nullopt;
                if (root) roots << *root;
            }
            if (!roots.isEmpty()) m_rootTuples.insert(a.captured(1), roots);
        }
    }

    QSet<QString> textOf(const QString &name) const {
        return m_textLocals.contains(name) ? m_textLocals.value(name) : m_textGlobals.value(name);
    }

    std::optional<QString> pathHeldBy(const QString &name) const {
        return m_locals.contains(name) ? m_locals.value(name) : m_globals.value(name);
    }

    // The file a name imported in this test is: "" when it is not one of ours.
    QString importedFile(const QString &arg) const {
        const QString first = arg.section(QLatin1Char('.'), 0, 0);
        if (!m_imports.contains(first)) return QString();
        const QString rest = arg.section(QLatin1Char('.'), 1);
        const QString dotted = m_imports.value(first) + (rest.isEmpty() ? QString() : QLatin1Char('.') + rest);
        return moduleFile(dotted, m_moduleRoots, m_existing);
    }

    std::optional<QString> startOf(const QString &head) const {
        if (const auto lit = m_re.piece.match(head); lit.hasMatch())
            return under(QString(), took(lit, 1) ? lit.captured(1) : lit.captured(2));
        if (!head.contains(QLatin1String("__file__"))) return pathHeldBy(head.section(QLatin1Char('.'), 0, 0));
        const auto module = m_re.moduleBase.match(head);
        if (!module.hasMatch()) return m_rel;
        const QString file = importedFile(module.captured(1));
        return file.isEmpty() ? std::nullopt : std::optional<QString>(file);
    }

    // `head`'s climbs and the match's joined pieces, applied to a starting path.
    std::optional<QString> applyTail(std::optional<QString> at, const QRegularExpressionMatch &m) const {
        for (auto it = m_re.climb.globalMatch(m.captured(1)); at && it.hasNext();) {
            const auto c = it.next();
            const int up = took(c, 1) ? c.captured(1).toInt() + 1 : 1;
            for (int i = 0; at && i < up; ++i) at = under(*at, QStringLiteral(".."));
        }
        return joinPieces(at, m.captured(2));
    }

    std::optional<QString> joinPieces(std::optional<QString> at, const QString &pieces) const {
        for (auto it = m_re.piece.globalMatch(pieces); at && it.hasNext();) {
            const auto p = it.next();
            at = under(*at, took(p, 1) ? p.captured(1) : p.captured(2));
        }
        return at;
    }

    std::optional<QString> evaluate(const QRegularExpressionMatch &m) const {
        return applyTail(startOf(m.captured(1)), m);
    }

    std::optional<QString> osBase(const QString &head) const {
        if (!head.contains(QLatin1String("__file__"))) return pathHeldBy(head);
        std::optional<QString> at = m_rel;
        for (int n = int(head.count(QLatin1String("dirname"))); at && n > 0; --n)
            at = under(*at, QStringLiteral(".."));
        return at;
    }

    std::optional<QString> evaluateOs(const QRegularExpressionMatch &m) const {
        return joinPieces(osBase(m.captured(1)), m.captured(2));
    }

    const PythonPathPatterns &m_re = pythonPathPatterns();
    const QString &m_rel;
    const QHash<QString, QString> m_imports;
    const QStringList &m_moduleRoots;
    const std::function<bool(const QString &)> &m_existing;
    const ByName &m_byName;
    const ListFiles &m_listFiles;
    FileResult *m_out;
    QString m_test;
    // Whether this line binds module names: a top-level line, or one inside a
    // top-level `with`, whose names outlive it.
    bool m_moduleScope = true, m_moduleWith = false;
    QHash<QString, std::optional<QString>> m_globals, m_locals;
    QHash<QString, QStringList> m_rootTuples, m_loopRoots;
    // ANTS-6782 — names holding a file's text; an empty set shadows a global.
    QHash<QString, QSet<QString>> m_textGlobals, m_textLocals;
};

void scanPython(const QString &rel, const QString &text, const QStringList &moduleRoots,
                const std::function<bool(const QString &)> &existing,
                const ByName &byName, const ListFiles &listFiles, FileResult *out) {
    const QStringList lines = pythonCodeLines(text);
    PythonScan(rel, pythonImports(lines.join(QLatin1Char('\n'))), moduleRoots, existing, byName, listFiles, out)
        .run(lines);
}

// What a shell assignment's value holds, where that is a repository path: this
// script's own directory, the git top level, the script's first argument at
// the top level (a function's $1 is any argument), or a known variable joined
// to a path. Anything else, a mktemp directory above all, is not known.
std::optional<QString> shellValue(const QString &value, bool topLevel, const QString &scriptDir,
                                  const QHash<QString, QString> &known) {
    static const QRegularExpression here(QStringLiteral(
        "dirname\\s+\"?\\$\\{?(?:BASH_SOURCE(?:\\[0\\])?|0)\\}?\"?\\s*\\)\"?((?:/[\\w.+-]+)*)"));
    if (const auto m = here.match(value); m.hasMatch()) return under(scriptDir, m.captured(1).mid(1));
    if (value.contains(QLatin1String("rev-parse --show-toplevel")) && !value.contains(QLatin1String(" -C ")))
        return QString();
    static const QRegularExpression first(QStringLiteral("^\"?\\$\\{?1(?::[-?][^}]*)?\\}?\"?$"));
    if (topLevel && first.match(value).hasMatch()) return QString();
    static const QRegularExpression joined(QStringLiteral(
        "^(?:\"?\\$\\(\\s*cd\\s+)?\"?\\$\\{?([A-Za-z_]\\w*)\\}?((?:/[\\w.+-]+)*)\"?(?:\\s*&&\\s*pwd\\s*\\)\"?)?$"));
    if (const auto m = joined.match(value); m.hasMatch() && known.contains(m.captured(1)))
        return under(known.value(m.captured(1)), m.captured(2).mid(1));
    return std::nullopt;
}

void scanShell(const QString &rel, const QString &text,
               const std::function<bool(const QString &)> &existing, FileResult *out) {
    static const QRegularExpression use(QStringLiteral("\\$\\{?([A-Za-z_]\\w*)\\}?((?:/[\\w.+-]+)+)"));
    static const QRegularExpression assign(QStringLiteral(
        "^(\\s*)(?:(?:export|readonly|local|declare)\\s+)?([A-Za-z_]\\w*)=(.*)$"));
    static const QRegularExpression comment(QStringLiteral("\\s#.*$"));
    static const QRegularExpression grep(QStringLiteral(
        "(?<![\\w-])grep\\s+((?:-[A-Za-z-]+\\s+)*)(?:--\\s+)?(?:'([^']*)'|\"((?:[^\"\\\\$]|\\\\.)*)\")"));
    static const QRegularExpression fixedFlag(QStringLiteral("(?:^|\\s)(?:-[A-Za-z]*F|--fixed-strings)\\b"));
    // ANTS-7859 — after a top-level `cd` to a known folder, a bare name on a
    // grep, sed or awk command, or in `Path("…").read` or `open("…")` of
    // Python written in the script, is a file under it.
    static const QRegularExpression chdir(QStringLiteral("^cd\\s+(.+?)\\s*(?:(?:\\|\\||&&|;).*)?$"));
    static const QRegularExpression quoted(QStringLiteral("'[^']*'|\"(?:[^\"\\\\]|\\\\.)*\""));
    static const QRegularExpression textTool(
        QStringLiteral("(?<![\\w./-])(?:grep|sed|awk)\\s([^|;&<>()]*)"));
    static const QRegularExpression word(
        QStringLiteral("(?<!\\S)[\\w.+-]+(?:/[\\w.+-]+)*(?!\\S)"));
    static const QRegularExpression pythonOpen(QStringLiteral(
        "(?:\\bPath\\(\\s*[\"']([\\w./+-]+)[\"']\\s*\\)\\.read_|(?<![\\w.])open\\(\\s*[\"']([\\w./+-]+)[\"'])"));
    const QString scriptDir = under(rel, QStringLiteral("..")).value_or(QString());
    std::optional<QString> cwd;
    QHash<QString, QString> known;
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (int i = 0; i < lines.size(); ++i) {
        const QString code = QString(lines.at(i)).remove(comment);
        if (code.trimmed().isEmpty() || code.trimmed().startsWith(QLatin1Char('#'))) continue;
        QSet<QString> lineReads;
        for (auto it = use.globalMatch(code); it.hasNext();) {
            const auto m = it.next();
            if (!known.contains(m.captured(1))) continue;
            const std::optional<QString> p = under(known.value(m.captured(1)), m.captured(2).mid(1));
            if (!p || !existing(*p)) continue;
            out->reads.append({QString(), i + 1, m.captured(0), {*p}});
            lineReads.insert(*p);
        }
        if (cwd) {
            QStringList names;
            const QString bare = QString(code).replace(quoted, QStringLiteral("''"));
            for (auto it = textTool.globalMatch(bare); it.hasNext();)
                for (auto w = word.globalMatch(it.next().captured(1)); w.hasNext();) names << w.next().captured(0);
            for (auto it = pythonOpen.globalMatch(code); it.hasNext();) {
                const auto m = it.next();
                names << (took(m, 1) ? m.captured(1) : m.captured(2));
            }
            for (const QString &name : std::as_const(names)) {
                const std::optional<QString> p = under(*cwd, name);
                if (!p || lineReads.contains(*p) || !existing(*p)) continue;
                out->reads.append({QString(), i + 1, name, {*p}});
                lineReads.insert(*p);
            }
        }
        if (const auto c = chdir.match(code); c.hasMatch())
            cwd = shellValue(c.captured(1), true, scriptDir, known);
        // ANTS-6782 — a quoted grep pattern on a line reading a file is an
        // anchor: a literal under -F, a regex otherwise. A pattern holding `$`
        // is a variable and is not read.
        for (auto it = grep.globalMatch(code); !lineReads.isEmpty() && it.hasNext();) {
            const auto m = it.next();
            const bool fixed = fixedFlag.match(m.captured(1)).hasMatch();
            const QString pattern = took(m, 2) ? m.captured(2) : m.captured(3);
            out->anchors.append({QString(), i + 1, pattern, !fixed, lineReads});
        }
        if (const auto a = assign.match(code); a.hasMatch()) {
            const std::optional<QString> v =
                shellValue(a.captured(3).trimmed(), a.captured(1).isEmpty(), scriptDir, known);
            if (v) known.insert(a.captured(2), *v);
            else known.remove(a.captured(2));
        }
    }
}

// ANTS-8010 — one JavaScript line: `code` with comments removed and strings
// kept, `masked` the same with each string's and regex's contents turned
// to kJsMask (so brackets inside them are not counted, and positions hold),
// and the change in brace depth outside them.
constexpr QChar kJsMask = QChar(0x1A);   // never in source text, unlike '_'
struct JsLine {
    QString code, masked;
    int depthChange = 0;
};

// The index of the unescaped `quote` at or after `from`, else -1.
int closingQuote(const QString &line, int from, QChar quote) {
    for (int j = from; j < line.size(); j += line.at(j) == QLatin1Char('\\') ? 2 : 1)
        if (line.at(j) == quote) return j;
    return -1;
}

// The index of the slash closing the regex literal opening at `open`, else -1.
int regexEnd(const QString &line, int open) {
    bool inClass = false;
    for (int j = open + 1; j < line.size(); ++j) {
        const QChar c = line.at(j);
        if (c == QLatin1Char('\\')) ++j;
        else if (c == QLatin1Char('[')) inClass = true;
        else if (c == QLatin1Char(']')) inClass = false;
        else if (c == QLatin1Char('/') && !inClass) return j > open + 1 ? j : -1;
    }
    return -1;
}

// A JavaScript or TypeScript file's lines; line numbers hold. A block comment
// running past its line is blanked to its end. A template literal's text is
// masked, on every line it runs over, and the code in its ${…} is code
// (ANTS-8136). A slash starts a regex at the line's start, after an operator,
// an opening bracket, a separator or `return`/`typeof`; after a name, a number
// or a closing bracket it divides.
QList<JsLine> jsLines(const QString &text) {
    QList<JsLine> out;
    bool inComment = false;   // a block comment runs on
    QList<int> templates;     // each open template literal: the braces open in its ${…}, or -1 in its text
    for (const QString &line : text.split(QLatin1Char('\n'))) {
        JsLine l;
        QChar last;    // the last code character before this one
        const auto keep = [&](int from, int to) {
            l.code += line.mid(from, to - from + 1);
            l.masked += line.at(from) + QString(to - from - 1, kJsMask) + line.at(to);
        };
        for (int i = 0; i < line.size();) {
            if (inComment) {
                const int end = int(line.indexOf(QLatin1String("*/"), i));
                if (end < 0) break;
                i = end + 2;
                inComment = false;
                continue;
            }
            const QChar c = line.at(i);
            const QString two = line.mid(i, 2);
            if (!templates.isEmpty() && templates.last() < 0) {
                if (c == QLatin1Char('`')) {
                    templates.removeLast();
                    l.code += c;
                    l.masked += c;
                    last = c;
                    ++i;
                } else if (two == QLatin1String("${")) {
                    templates.last() = 1;
                    l.code += two;
                    l.masked += kJsMask;
                    l.masked += QLatin1Char('{');
                    ++l.depthChange;
                    last = QLatin1Char('{');
                    i += 2;
                } else {
                    const QString chars = c == QLatin1Char('\\') ? two : QString(c);
                    l.code += chars;
                    l.masked += QString(chars.size(), kJsMask);
                    i += int(chars.size());
                }
                continue;
            }
            if (two == QLatin1String("//")) break;
            if (two == QLatin1String("/*")) {
                inComment = true;
                i += 2;
                continue;
            }
            if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
                const int end = closingQuote(line, i + 1, c);
                if (end < 0) break;
                keep(i, end);
                i = end + 1;
                last = c;
                continue;
            }
            static const QRegularExpression keyword(QStringLiteral("(?:^|[^\\w$])(?:return|typeof)\\s*$"));
            if (c == QLatin1Char('/')
                && (last.isNull() || QStringLiteral("(,=:[!&|?;{}<>+-*%~^").contains(last)
                    || keyword.match(l.code).hasMatch())) {
                if (const int end = regexEnd(line, i); end > 0) {
                    keep(i, end);
                    i = end + 1;
                    last = c;
                    continue;
                }
            }
            const int braces = c == QLatin1Char('{') ? 1 : c == QLatin1Char('}') ? -1 : 0;
            l.depthChange += braces;
            if (c == QLatin1Char('`')) templates.append(-1);
            else if (!templates.isEmpty() && (templates.last() += braces) == 0) templates.last() = -1;
            l.code += c;
            l.masked += c;
            if (!c.isSpace()) last = c;
            ++i;
        }
        out.append(l);
    }
    return out;
}

// The top-level arguments, trimmed, of the call whose '(' is at `open`;
// callArgs on the masked line, so a comma or bracket in a string is not one.
QStringList jsArgs(const JsLine &l, int open, int *end) {
    QStringList out;
    int at = open + 1;
    for (const QString &masked : callArgs(l.masked, open, end)) {
        out << l.code.mid(at, masked.size()).trimmed();
        at += int(masked.size()) + 1;
    }
    return out;
}

// The brace depth at `pos`, counted from the line's start.
int depthAt(const JsLine &l, qsizetype pos) {
    return int(l.masked.left(pos).count(QLatin1Char('{')) - l.masked.left(pos).count(QLatin1Char('}')));
}

// Whether `pos` is code rather than inside a string or regex.
bool inCode(const JsLine &l, qsizetype pos) { return l.masked.at(pos) == l.code.at(pos); }

// ANTS-8010 — one JavaScript or TypeScript test: what each line reads with
// readFileSync or readFile, the names holding a path or a file's text until
// their block closes, and the anchors searched in that text. A row's test is
// the titles of the enclosing describe, it and test calls, joined by " > ".
class JsScan {
public:
    JsScan(const QString &rel, const std::function<bool(const QString &)> &existing, FileResult *out)
        : m_dir(under(rel, QStringLiteral("..")).value_or(QString())), m_existing(existing), m_out(out) {}

    void run(const QList<JsLine> &lines) {
        int depth = 0;
        for (int i = 0; i < lines.size(); ++i) {
            const JsLine &l = lines.at(i);
            const QString title = titleOn(l);
            QStringList titles;
            for (const auto &open : std::as_const(m_titles)) titles << open.first;
            if (!title.isNull()) titles << title;
            m_test = titles.join(QStringLiteral(" > "));
            const QSet<QString> lineText = scanReads(l, i + 1);
            scanAssignment(l, depth, lineText);   // first: a statement left of an anchor binds its name
            scanAnchors(l, i + 1, lineText);
            depth += l.depthChange;
            if (!title.isNull() && l.depthChange > 0) m_titles.append({title, depth});
            while (!m_titles.isEmpty() && m_titles.last().second > depth) m_titles.removeLast();
            for (auto it = m_names.begin(); it != m_names.end();) {
                while (!it->isEmpty() && it->last().depth > depth) it->removeLast();
                it = it->isEmpty() ? m_names.erase(it) : std::next(it);
            }
        }
    }

private:
    struct Binding {
        int depth = 0;
        std::optional<QString> path;
        QSet<QString> text;
    };

    static QString lit() {
        return QStringLiteral("(\"(?:[^\"\\\\]|\\\\.)*\"|'(?:[^'\\\\]|\\\\.)*'|`(?:[^`\\\\$]|\\\\.)*`)");
    }
    static QString regexLit() { return QStringLiteral("/((?:[^/\\\\\\[]|\\\\.|\\[(?:[^\\]\\\\]|\\\\.)*\\])+)/[a-z]*"); }
    static QString unquote(const QString &quoted) { return quoted.mid(1, quoted.size() - 2); }
    static const QRegularExpression &readCall() {
        static const QRegularExpression re(QStringLiteral("(?<![\\w$])(?:[A-Za-z_$][\\w$]*\\.)*readFile(?:Sync)?\\s*\\("));
        return re;
    }

    // The title of a describe, it or test call opening on this line, else null.
    QString titleOn(const JsLine &l) const {
        static const QRegularExpression re(QStringLiteral("(?<![\\w$.])(?:describe|it|test)(?:\\.[A-Za-z]+)*\\s*\\(\\s*") + lit());
        const auto m = re.match(l.code);
        return m.hasMatch() && inCode(l, m.capturedStart(0)) ? unquote(m.captured(1)) : QString();
    }

    QSet<QString> scanReads(const JsLine &l, int lineNo) {
        QSet<QString> read;
        for (auto it = readCall().globalMatch(l.masked); it.hasNext();) {
            const auto m = it.next();
            int end = 0;
            const QStringList args = jsArgs(l, int(m.capturedEnd(0)) - 1, &end);
            const std::optional<QString> p = pathOf(args.value(0));
            if (!p || !m_existing(*p)) continue;
            m_out->reads.append({m_test, lineNo, l.code.mid(m.capturedStart(0), end - m.capturedStart(0) + 1), {*p}});
            read.insert(*p);
        }
        return read;
    }

    // The repository path an expression names: a string from the root, where
    // the runner starts; __dirname or import.meta.dirname; process.cwd(); a
    // name holding a path; new URL(string, import.meta.url); path.join or
    // path.resolve over any of these and strings; fileURLToPath of one.
    std::optional<QString> pathOf(const QString &expr) const {
        static const QRegularExpression plain(QStringLiteral("^([\"'`])([^\"'`$\\\\]*)\\1$"));
        static const QRegularExpression name(QStringLiteral("^[A-Za-z_$][\\w$]*$"));
        static const QRegularExpression wrap(QStringLiteral("^fileURLToPath\\s*\\("));
        static const QRegularExpression url(QStringLiteral("^new\\s+URL\\s*\\("));
        static const QRegularExpression join(QStringLiteral("^(?:path\\.)?(?:join|resolve)\\s*\\("));
        const QString e = expr.trimmed();
        if (const auto m = plain.match(e); m.hasMatch()) return under(QString(), m.captured(2));
        if (e == QLatin1String("__dirname") || e == QLatin1String("import.meta.dirname")) return m_dir;
        if (e == QLatin1String("process.cwd()")) return QString();
        if (name.match(e).hasMatch()) return binding(e).path;
        const JsLine sub = jsLines(e).value(0);
        QStringList a;
        const auto whole = [&](const QRegularExpression &re) {
            const auto m = re.match(sub.masked);
            int end = 0;
            if (m.hasMatch()) a = jsArgs(sub, int(m.capturedEnd(0)) - 1, &end);
            return m.hasMatch() && end == sub.masked.size() - 1;
        };
        if (whole(wrap)) return pathOf(a.value(0));
        if (whole(url)) {
            const auto m = plain.match(a.value(0));
            if (!m.hasMatch() || a.value(1) != QLatin1String("import.meta.url")) return std::nullopt;
            return under(m_dir, m.captured(2));
        }
        if (!whole(join)) return std::nullopt;
        std::optional<QString> at = pathOf(a.value(0));
        for (int k = 1; at && k < a.size(); ++k) {
            const auto m = plain.match(a.at(k));
            at = m.hasMatch() ? under(*at, m.captured(2)) : std::nullopt;
        }
        return at;
    }

    // The innermost binding of a name in scope; none gives an empty one.
    Binding binding(const QString &name) const {
        const auto it = m_names.constFind(name);
        return it == m_names.cend() ? Binding{} : it->last();
    }

    // `const|let|var name = value` binds the name in the block it stands in,
    // and `let name;` binds it empty; `name = value` rebinds the one in
    // scope. A read on the line binds its text, a name copies another's, and
    // anything else clears both.
    void scanAssignment(const JsLine &l, int depth, const QSet<QString> &lineText) {
        static const QRegularExpression decl(QStringLiteral(
            "(?:^|[;{(])\\s*(?:const|let|var)\\s+([A-Za-z_$][\\w$]*)\\s*(?::[^=;]+)?(?:=(?![=>])|;|$)"));
        static const QRegularExpression assign(QStringLiteral("(?:^|[;{])\\s*([A-Za-z_$][\\w$]*)\\s*=(?![=>])"));
        auto m = decl.match(l.masked);
        const bool declared = m.hasMatch();
        if (!declared) m = assign.match(l.masked);
        if (!m.hasMatch()) return;
        depth += depthAt(l, m.capturedStart(1));
        if (declared && !m.captured(0).endsWith(QLatin1Char('='))) {
            m_names[m.captured(1)].append(Binding{depth, std::nullopt, {}});
            return;
        }
        const qsizetype semicolon = l.masked.indexOf(QLatin1Char(';'), m.capturedEnd(0));   // the statement's end
        const QString value = l.code.mid(m.capturedEnd(0), semicolon < 0 ? -1 : semicolon - m.capturedEnd(0)).trimmed();
        Binding b{depth, pathOf(value), {}};
        b.text = !lineText.isEmpty() && readCall().match(value).hasMatch() ? lineText : textOf(value.trimmed());
        QList<Binding> &held = m_names[m.captured(1)];
        if (declared) held.append(b);
        else if (!held.isEmpty()) held.last() = Binding{held.last().depth, b.path, b.text};
        else m_names.remove(m.captured(1));
    }

    QSet<QString> textOf(const QString &name) const { return binding(name).text; }

    // `S.includes/indexOf/lastIndexOf/startsWith/endsWith/replace("x")` and
    // `expect(S).toContain("x")` or `.toMatch("x")` are literal anchors;
    // `S.match/matchAll/search/replace(/x/)`, `/x/.test(S)`, `/x/.exec(S)` and
    // `expect(S).toMatch(/x/)` are regex anchors. S is a name holding a file's
    // text, or, inside expect(), test() or exec(), a read written on this line.
    void scanAnchors(const JsLine &l, int lineNo, const QSet<QString> &lineText) {
        static const QString subject = QStringLiteral("(?<![\\w$.])([A-Za-z_$][\\w$]*)");
        static const QRegularExpression method(
            subject + QStringLiteral("\\.(?:includes|indexOf|lastIndexOf|startsWith|endsWith|replace|replaceAll)\\(\\s*") + lit());
        static const QRegularExpression search(
            subject + QStringLiteral("\\.(?:match|matchAll|search|replace|replaceAll)\\(\\s*") + regexLit());
        static const QRegularExpression test(regexLit() + QStringLiteral("\\.(?:test|exec)\\("));
        static const QRegularExpression expect(QStringLiteral("(?<![\\w$.])expect\\s*\\("));
        static const QRegularExpression matcher(QStringLiteral("^\\s*(?:\\.\\s*not)?\\s*\\.\\s*(toContain|toMatch)\\(\\s*(?:")
                                                + lit() + QStringLiteral("|") + regexLit() + QStringLiteral(")\\s*[,)]"));
        const auto add = [&](const QString &anchor, bool regex, const QSet<QString> &paths) {
            if (!paths.isEmpty()) m_out->anchors.append({m_test, lineNo, anchor, regex, paths});
        };
        const auto argText = [&](int open, int *end) {
            const QString arg = jsArgs(l, open, end).value(0);
            return readCall().match(arg).hasMatch() ? lineText : textOf(arg);
        };
        for (auto it = method.globalMatch(l.code); it.hasNext();) {
            const auto m = it.next();
            if (inCode(l, m.capturedStart(0))) add(unquote(m.captured(2)), false, textOf(m.captured(1)));
        }
        for (auto it = search.globalMatch(l.code); it.hasNext();) {
            const auto m = it.next();
            if (inCode(l, m.capturedStart(0))) add(m.captured(2), true, textOf(m.captured(1)));
        }
        for (auto it = test.globalMatch(l.code); it.hasNext();) {
            const auto m = it.next();
            // The opening slash is code and the next character masked: a regex
            // literal jsLines lexed, not a division.
            int end = 0;
            if (inCode(l, m.capturedStart(0)) && !inCode(l, m.capturedStart(0) + 1))
                add(m.captured(1), true, argText(int(m.capturedEnd(0)) - 1, &end));
        }
        for (auto it = expect.globalMatch(l.masked); it.hasNext();) {
            const auto m = it.next();
            int end = 0;
            const QSet<QString> text = argText(int(m.capturedEnd(0)) - 1, &end);
            const auto t = matcher.match(l.code.mid(end + 1));
            if (!t.hasMatch()) continue;
            if (took(t, 2)) add(unquote(t.captured(2)), false, text);
            else add(t.captured(3), true, text);
        }
    }

    const QString m_dir;   // the test file's folder, from the root
    const std::function<bool(const QString &)> &m_existing;
    FileResult *m_out;
    QString m_test;
    QList<std::pair<QString, int>> m_titles;   // each open block's title and depth
    QHash<QString, QList<Binding>> m_names;    // innermost binding last
};

// Reads in one Python, shell, JavaScript or TypeScript test, and the anchors written on one line
// (ANTS-6782). These tests look for text in more ways than a line shows, so
// `readers` still names each one and not_covered says what is not seen.
FileResult analyseScript(const QString &rel, const QString &text, const QStringList &moduleRoots,
                         const std::function<bool(const QString &)> &existing,
                         const ByName &byName, const ListFiles &listFiles) {
    FileResult out;
    if (isPython(rel)) scanPython(rel, text, moduleRoots, existing, byName, listFiles, &out);
    else if (isJavaScript(rel)) JsScan(rel, existing, &out).run(jsLines(text));
    else scanShell(rel, text, existing, &out);
    return out;
}

// ANTS-6292 — a test that reads sources through its own helper, joining
// QFileInfo(__FILE__)'s folder with a relative literal such as
// "/../../../src/". Each such literal that lands on a directory inside the
// project is one the file's source-shaped literals resolve under. `rel` is the
// test file's path from the project root; the root itself is "".
QStringList fileRelativeDirs(const QString &rel, const QString &text, const QDir &root) {
    if (!text.contains(QLatin1String("__FILE__"))) return {};
    static const QRegularExpression lit(QStringLiteral(R"re("(/?(?:\.\./)+[\w./-]*)")re"));
    const QString here = QFileInfo(rel).path();
    QStringList out;
    for (auto it = lit.globalMatch(text); it.hasNext();) {
        QString d = QDir::cleanPath(here + QLatin1Char('/') + it.next().captured(1));
        if (d.startsWith(QLatin1String(".."))) continue;
        if (d == QLatin1String(".")) d.clear();
        // ANTS-6938 — a literal naming the file itself resolves from here.
        if (QFileInfo(root.filePath(d)).isFile()) d = here;
        if (QFileInfo(root.filePath(d)).isDir() && !out.contains(d)) out.append(d);
    }
    return out;
}

QString readText(const QString &abs) {
    QFile f(abs);
    if (!f.open(QIODevice::ReadOnly)) return QString();
    // ANTS-6501 — the walk left out larger files; one that grew since reads
    // as empty rather than whole.
    const QByteArray bytes = f.read(CodeWalk::kMaxFileBytes + 1);
    return bytes.size() > CodeWalk::kMaxFileBytes ? QString() : QString::fromUtf8(bytes);
}

} // namespace

void collectHelpers(const QString &text, Readers *r) {
    const std::function<bool(const QString &)> none = [](const QString &) { return false; };
    Pass(text, *r, none, &r->helpers).run();
}

FileResult analyse(const QString &text, const Readers &r,
                   const std::function<bool(const QString &)> &existing,
                   const QStringList &fileDirs, const ByName &byName, const ListFiles &listFiles) {
    return Pass(text, r, existing, nullptr, fileDirs, byName, listFiles).run();
}

QJsonObject run(const QString &rootCanonical, const QJsonObject &args) {
    const QString verb = QStringLiteral("source_scrapes");
    QJsonArray asked = args.value(QStringLiteral("paths")).toArray();
    if (args.contains(QStringLiteral("path"))) asked.prepend(args.value(QStringLiteral("path")));
    if (asked.isEmpty()) asked.append(QStringLiteral("."));   // ANTS-7850
    int offset = 0;   // ANTS-6428
    const QJsonObject badOffset = mcp::boundedInt(args, QStringLiteral("source_scrapes"), QStringLiteral("offset"),
                                                  0, 0, std::numeric_limits<int>::max(), &offset);
    if (!badOffset.isEmpty()) return badOffset;
    int limit = 0;
    const QJsonObject badLimit = mcp::boundedInt(args, QStringLiteral("source_scrapes"), QStringLiteral("limit"),
                                                 kDefaultLimit, 1, kMaxLimit, &limit);
    if (!badLimit.isEmpty()) return badLimit;
    const QJsonValue skipArg = args.value(QStringLiteral("skip_walks"));
    if (!skipArg.isUndefined() && !skipArg.isBool())
        return mcp::refusal(QStringLiteral("bad_args"),
                            QStringLiteral("source_scrapes: \"skip_walks\" must be a boolean"));
    const bool skipWalks = skipArg.toBool(false);   // ANTS-6782
    // ANTS-6280 — only the anchors an edit since this revision removed.
    const bool lostOnly = args.contains(QStringLiteral("lost_since"));
    AnchorHold::Since since;
    if (lostOnly) {
        since = AnchorHold::since(rootCanonical, args.value(QStringLiteral("lost_since")).toString(), verb);
        if (!since.refusal.isEmpty()) return since.refusal;
    }
    const QDir root(rootCanonical);
    QStringList wanted;
    for (const QJsonValue v : std::as_const(asked)) {
        if (!v.isString())
            return mcp::refusal(QStringLiteral("bad_args"),
                           QStringLiteral("source_scrapes: \"paths\" entries must be strings"));
        const PathValidation::Check check =
            PathValidation::validatePath(v.toString(), rootCanonical, verb, QStringLiteral("paths"));
        if (check.bad) return check.err;
        const QFileInfo fi(check.resolved);
        if (check.resolved.isEmpty() || !fi.exists()) {
            // ANTS-6280 — a file deleted since the revision can be asked about.
            const QString gone = QDir::cleanPath(v.toString());
            if (since.changed.contains(gone)) {
                wanted.append(gone);
                continue;
            }
            return mcp::refusal(QStringLiteral("bad_path"),
                           QStringLiteral("source_scrapes: \"%1\" does not exist").arg(v.toString()));
        }
        wanted.append(root.relativeFilePath(fi.canonicalFilePath()));
    }
    const auto matching = [&](const QSet<QString> &paths) {
        QStringList out;
        for (const QString &p : paths)
            for (const QString &w : std::as_const(wanted))
                if (p == w || w == QLatin1String(".") || p.startsWith(w + QLatin1Char('/'))) {
                    out.append(p);
                    break;
                }
        std::sort(out.begin(), out.end());
        return out;
    };

    Readers readers;
    const ProjectSettings::Settings settings = ProjectSettings::load(rootCanonical);
    // ANTS-7443 (F455) — the shared rule: declared roots that exist, else
    // "tests", as every other walk resolves them (ANTS-6005).
    const QStringList declaredRoots =
        ProjectSettings::resolveRoots(rootCanonical, settings.testRoots, QStringLiteral("tests"));
    // ANTS-6340 — a test root's own CMakeLists.txt defines paths too.
    QHash<QString, QStringList> defs;
    for (const QString &t : declaredRoots)
        defs.insert(BuildTargets::pathDefinitions(readText(root.filePath(t + QStringLiteral("/CMakeLists.txt")))));
    defs.insert(BuildTargets::pathDefinitions(readText(root.filePath(QStringLiteral("CMakeLists.txt")))));
    for (auto it = defs.cbegin(); it != defs.cend(); ++it) {
        const QString first = it.value().first();
        if (first.isEmpty() || QFileInfo(root.filePath(first)).isDir())
            readers.dirTokens.insert(it.key(), first);
        else
            readers.fileTokens.insert(it.key(), it.value());
    }

    QJsonArray testRoots;
    for (const QString &t : declaredRoots)
        if (QFileInfo(root.filePath(t)).isDir()) testRoots.append(t);
    CodeWalk::Result walk;
    if (!testRoots.isEmpty()) {
        CodeWalk::Options opts;
        opts.includeTests = true;
        walk = CodeWalk::collect(rootCanonical, testRoots, opts, verb);
        if (!walk.refusal.isEmpty()) return walk.refusal;
    }
    QStringList files;
    int testFiles = 0;
    QHash<QString, int> unread;   // ANTS-8010 — test-root files no scanner reads, by suffix
    int unreadTotal = 0;
    for (const QString &abs : std::as_const(walk.files)) {
        const QFileInfo fi(abs);
        if (isCppSource(abs) || isPython(abs) || isShell(abs) || isJavaScript(abs)) files.append(abs);
        else if (fi.fileName() != QLatin1String("CMakeLists.txt") && fi.suffix() != QLatin1String("cmake")) {
            ++unread[fi.suffix().isEmpty() ? QStringLiteral("(no suffix)") : QLatin1Char('.') + fi.suffix()];
            ++unreadTotal;
        }
    }
    testFiles = int(files.size());
    // ANTS-7837 — checker scripts beside the tests read sources too.
    QJsonArray scriptRoots;
    for (const char *d : {"scripts", "tools"}) {
        const QString dir = QString::fromLatin1(d);
        if (QFileInfo(root.filePath(dir)).isDir() && !declaredRoots.contains(dir)) scriptRoots.append(dir);
    }
    if (!scriptRoots.isEmpty()) {
        CodeWalk::Options opts;
        opts.includeTests = true;
        const CodeWalk::Result scripts = CodeWalk::collect(rootCanonical, scriptRoots, opts, verb);
        if (!scripts.refusal.isEmpty()) return scripts.refusal;
        const QSet<QString> seen(files.cbegin(), files.cend());
        for (const QString &abs : scripts.files)
            if ((isPython(abs) || isShell(abs)) && !seen.contains(abs)) files.append(abs);
    }
    // ANTS-7859 — so do the gate scripts at the root (`ci.sh`).
    for (const auto entries = root.entryInfoList({QStringLiteral("*.sh")}, QDir::Files, QDir::Name);
         const QFileInfo &fi : entries)
        if (fi.size() <= CodeWalk::kMaxFileBytes && !files.contains(fi.filePath())) files.append(fi.filePath());
    QStringList moduleRoots = settings.sourceRoots.value_or(QStringList{QStringLiteral("src")});
    moduleRoots.append(QString());

    // ANTS-6374 — the source roots' files by file name, for a literal whose
    // directory the scanner cannot know (a root set by a Makefile).
    QHash<QString, QStringList> byFileName;
    {
        QJsonArray srcRoots;
        for (const QString &s : settings.sourceRoots.value_or(QStringList{QStringLiteral("src")}))
            if (QFileInfo(root.filePath(s)).isDir()) srcRoots.append(s);
        if (!srcRoots.isEmpty()) {
            const CodeWalk::Result src = CodeWalk::collect(rootCanonical, srcRoots, {}, verb);
            for (const QString &abs : src.files)
                byFileName[QFileInfo(abs).fileName()].append(root.relativeFilePath(abs));
        }
    }
    const ByName byName = [&byFileName](const QString &literal) {
        QString want = literal;
        while (want.startsWith(QLatin1Char('/'))) want.remove(0, 1);
        QStringList out;
        for (const auto elems = byFileName.value(QFileInfo(want).fileName());
             const QString &rel : elems)
            if (rel == want || rel.endsWith(QLatin1Char('/') + want)) out.append(rel);
        return out;
    };

    // ANTS-8131 — a requested file outside the source roots can be meant too.
    const ByName byNameOrAsked = [&byName, &wanted](const QString &literal) {
        QStringList out = byName(literal);
        for (const QString &w : std::as_const(wanted))
            if ((w == literal || w.endsWith(QLatin1Char('/') + literal)) && !out.contains(w)) out.append(w);
        return out;
    };

    // ANTS-6501 — the headers' helpers first; below, each file is read,
    // analysed and dropped, so no call holds every file's text at once.
    for (const QString &abs : std::as_const(files))
        if (isHeader(abs)) collectHelpers(readText(abs), &readers);
    // A file deleted since the revision was there to be read (ANTS-6280).
    const std::function<bool(const QString &)> existing = [&](const QString &rel) {
        return since.changed.contains(rel) || QFileInfo(root.filePath(rel)).isFile();
    };

    QJsonArray scrapes, readersShown;   // ANTS-7463 (F461) — capped at `limit`
    int total = 0, unresolved = 0;
    int unresolvedReads = 0;             // ANTS-6777
    QString unresolvedExample;
    QHash<QString, int> pins;            // scrape rows of one path in one test
    const auto pinKey = [](const QString &path, const QString &file, const QString &test) {
        return path + QLatin1Char('\n') + file + QLatin1Char('\n') + test;
    };
    // Could `dirOrFile` hold, or be, a requested path?
    const auto mayRead = [&wanted](const QString &dirOrFile) {
        const auto holds = [](const QString &dir, const QString &p) {
            return dir.isEmpty() || dir == QLatin1String(".") || p == dir || p.startsWith(dir + QLatin1Char('/'));
        };
        return std::any_of(wanted.cbegin(), wanted.cend(), [&](const QString &w) {
            return holds(w, dirOrFile) || holds(dirOrFile, w);
        });
    };
    // ANTS-6280 — which of the requested files an anchor's rows name.
    AnchorHold::Texts now(rootCanonical), then(rootCanonical, since.sha);
    int heldElsewhere = 0, undecided = 0;
    using AnchorHold::Held;
    const auto heldNow = [&now](const QSet<QString> &paths, const AnchorHold::Needle &needle) {
        Held any = Held::No;
        for (const QString &p : paths) {
            const Held h = now.holds(p, needle);
            if (h == Held::Yes) return h;
            if (h == Held::Unknown) any = h;
        }
        return any;
    };
    // A test over several files finds its anchor in any of them, so it is
    // charged to those that hold it; one none holds stays on each.
    const auto holders = [&](const Anchor &a, const QStringList &among) {
        if (a.paths.size() < 2) return among;
        const AnchorHold::Needle needle(a.anchor, a.regex);
        QStringList out;
        for (const QString &p : among)
            if (now.holds(p, needle) == Held::Yes) out.append(p);
        if (out.isEmpty() && heldNow(a.paths, needle) != Held::Yes) return among;
        heldElsewhere += int(among.size() - out.size());
        return out;
    };
    // The changed files that held it at the revision and do not now, where no
    // file its test reads has gained it. Where another file held it then and
    // still does, *stillIn names that file: a test that looks in both together
    // still passes, and one that looks in each does not. Which it is cannot be
    // told from here.
    const auto losers = [&](const Anchor &a, const QStringList &among, QString *stillIn) {
        QStringList out;
        bool unknown = false;
        const AnchorHold::Needle needle(a.anchor, a.regex);
        for (const QString &p : among) {
            if (!since.changed.contains(p)) continue;
            const Held h = then.holds(p, needle);
            const Held kept = h == Held::Yes ? now.holds(p, needle) : Held::No;
            if (h == Held::Yes && kept == Held::No) out.append(p);
            if (h == Held::Unknown || kept == Held::Unknown) unknown = true;
        }
        if (!out.isEmpty()) {
            const Held held = heldNow(a.paths, needle);
            if (held == Held::No) return out;
            if (held == Held::Unknown) unknown = true;
            for (const QString &p : a.paths)
                if (now.holds(p, needle) == Held::Yes
                    && (!since.changed.contains(p) || then.holds(p, needle) == Held::Yes)) {
                    *stillIn = p;
                    return out;
                }
        }
        if (unknown) ++undecided;
        return QStringList();
    };
    struct Row {
        QString path, file;
        int line;
        QJsonObject obj;
    };
    QList<Row> rows, readersAll;        // every reader row, before the cap
    QSet<QString> readerSeen;
    int listingsCapped = 0, filesCutShort = 0;   // ANTS-6628 — reported in `scanned`
    const ListFiles listFiles = [&root, &listingsCapped, &since](const QString &dir, const QString &glob,
                                                         bool recurse) {
        constexpr int kMaxListed = 2000;
        QStringList found;
        QDirIterator it(root.filePath(dir), {glob}, QDir::Files,
                        recurse ? QDirIterator::Subdirectories : QDirIterator::NoIteratorFlags);
        while (it.hasNext() && found.size() < kMaxListed) {
            const QString rel = root.relativeFilePath(it.next());
            const QStringList parts = rel.split(QLatin1Char('/'));
            if (std::none_of(parts.cbegin(), parts.cend() - 1, ProjectSettings::isNoiseDir)) found << rel;
        }
        if (it.hasNext()) ++listingsCapped;
        // A file deleted since the revision was in the listing (ANTS-6280).
        const QString prefix = dir.isEmpty() || dir == QLatin1String(".") ? QString() : dir + QLatin1Char('/');
        for (const QString &rel : since.changed)
            if (rel.startsWith(prefix) && QDir::match(glob, rel.section(QLatin1Char('/'), -1))
                && (recurse || !rel.mid(prefix.size()).contains(QLatin1Char('/')))
                && !QFileInfo::exists(root.filePath(rel)))
                found << rel;
        return found;
    };
    for (const QString &abs : std::as_const(files)) {
        const QString rel = root.relativeFilePath(abs);
        const QString text = readText(abs);
        const FileResult fr = isCppSource(abs)
                                  ? analyse(text, readers, existing,
                                            fileRelativeDirs(rel, text, root), byName, listFiles)
                                  : analyseScript(rel, text, moduleRoots, existing, byNameOrAsked, listFiles);
        if (fr.cutShort) ++filesCutShort;
        for (const Anchor &a : fr.anchors) {
            const QStringList searched = matching(a.paths);
            for (const QString &p : searched) ++pins[pinKey(p, rel, a.test)];
            QString stillIn;
            for (const QString &p : lostOnly ? losers(a, searched, &stillIn) : holders(a, searched)) {
                QJsonObject o;
                o[QStringLiteral("path")] = p;
                o[QStringLiteral("test")] = a.test.isEmpty() ? QJsonValue() : QJsonValue(a.test);
                o[QStringLiteral("file")] = rel;
                o[QStringLiteral("line")] = a.line;
                o[QStringLiteral("anchor")] = a.anchor;
                o[QStringLiteral("kind")] = a.regex ? QStringLiteral("regex") : QStringLiteral("literal");
                if (!stillIn.isEmpty()) o[QStringLiteral("still_in")] = stillIn;
                rows.append({p, rel, a.line, o});
            }
        }
        for (const Read &r : fr.reads)
            for (const QString &p : matching(lostOnly || (skipWalks && r.walk) ? QSet<QString>() : r.paths)) {
                const QString key = p + QLatin1Char('\n') + rel + QLatin1Char('\n') + r.test
                                    + QLatin1Char('\n') + r.via;
                if (readerSeen.contains(key)) continue;
                readerSeen.insert(key);
                QJsonObject o;
                o[QStringLiteral("path")] = p;
                o[QStringLiteral("test")] = r.test.isEmpty() ? QJsonValue() : QJsonValue(r.test);
                o[QStringLiteral("file")] = rel;
                o[QStringLiteral("line")] = r.line;
                o[QStringLiteral("via")] = r.via;
                if (r.walk) o[QStringLiteral("walk")] = true;   // ANTS-7818
                o[QStringLiteral("scrapes")] = pins.value(pinKey(p, rel, r.test));   // ANTS-7872
                readersAll.append({p, rel, r.line, o});
            }
        for (const QSet<QString> &u : fr.unresolved)
            if (!matching(u).isEmpty()) ++unresolved;
        for (const UnresolvedRead &u : fr.unresolvedReads) {
            if (std::none_of(u.paths.cbegin(), u.paths.cend(), mayRead)) continue;
            if (++unresolvedReads == 1)
                unresolvedExample = QStringLiteral("%1:%2 %3").arg(rel).arg(u.line).arg(u.via);
        }
    }
    const auto order = [](const Row &a, const Row &b) {
        if (a.path != b.path) return a.path < b.path;
        if (a.file != b.file) return a.file < b.file;
        return a.line < b.line;
    };
    std::sort(rows.begin(), rows.end(), order);
    std::sort(readersAll.begin(), readersAll.end(), order);
    total = int(rows.size());
    for (const Row &row : rows.mid(offset, limit)) scrapes.append(row.obj);
    for (const Row &row : readersAll.mid(offset, limit)) readersShown.append(row.obj);
    const qsizetype pageEnd = qsizetype(offset) + limit;
    const bool more = rows.size() > pageEnd || readersAll.size() > pageEnd;

    QJsonObject scanned;
    scanned[QStringLiteral("test_files")] = testFiles;
    scanned[QStringLiteral("script_files")] = int(files.size()) - testFiles;
    scanned[QStringLiteral("unread_test_files")] = unreadTotal;
    scanned[QStringLiteral("definitions")] = int(defs.size());
    scanned[QStringLiteral("helpers")] = int(readers.helpers.size());
    scanned[QStringLiteral("scrapes_total")] = total;
    scanned[QStringLiteral("readers_total")] = int(readersAll.size());
    scanned[QStringLiteral("unresolved_anchors")] = unresolved;
    if (lostOnly) {
        scanned[QStringLiteral("changed_files")] = int(since.changed.size());
        scanned[QStringLiteral("undecided_anchors")] = undecided;
    } else {
        scanned[QStringLiteral("held_elsewhere")] = heldElsewhere;
    }
    scanned[QStringLiteral("unresolved_reads")] = unresolvedReads;
    if (unresolvedReads) scanned[QStringLiteral("unresolved_read_example")] = unresolvedExample;
    scanned[QStringLiteral("truncated")] = walk.truncated;
    scanned[QStringLiteral("skipped_too_large")] = walk.skippedTooLarge;  // ANTS-6501
    // ANTS-6628 — a test file read only up to an unclosed raw string, and a
    // glob or walk listing cut at 2,000 files.
    scanned[QStringLiteral("files_cut_short")] = filesCutShort;
    scanned[QStringLiteral("listings_capped")] = listingsCapped;
    // True when rows remain past this page; `truncated` is the file walk's cap.
    scanned[QStringLiteral("rows_truncated")] = more;
    QJsonObject env;
    env[QStringLiteral("ok")] = true;
    env[QStringLiteral("paths")] = QJsonArray::fromStringList(wanted);
    env[QStringLiteral("scrapes")] = scrapes;
    if (lostOnly) env[QStringLiteral("lost_since")] = since.sha;
    else env[QStringLiteral("readers")] = readersShown;
    env[QStringLiteral("limit")] = limit;
    env[QStringLiteral("offset")] = offset;
    env[QStringLiteral("scanned")] = scanned;
    // ANTS-8004 — said at the top, where a fields projection and a spilled
    // reply both keep it.
    if (more) {
        env[QStringLiteral("truncated")] = true;
        env[QStringLiteral("next_offset")] = double(pageEnd);
        env[QStringLiteral("warning")] = QStringLiteral(
            "limit %1 cut the answer: %2 of %3 scrapes and %4 of %5 readers are returned. "
            "Pass offset:%6 for the next page, a higher limit (at most 5000) or fewer paths.")
            .arg(limit).arg(scrapes.size()).arg(total).arg(readersShown.size()).arg(readersAll.size()).arg(pageEnd);
    }
    env[QStringLiteral("not_covered")] = QJsonArray{
        QStringLiteral("a path built at run time, such as a directory token joined to a variable"),
        QStringLiteral("definitions in a CMakeLists.txt other than the root one and the test roots' own"),
        QStringLiteral("a file reached through an environment variable"),
        QStringLiteral("a Python module passed through a variable, such as getsource(module)"),
        QStringLiteral("in a Python, shell, JavaScript or TypeScript test, an anchor whose expression spans lines, or that "
                       "searches a value other than a read file's text"),
        QStringLiteral("Python code inside a string literal, such as a child script run with python -c"),
        QStringLiteral("in a JavaScript or TypeScript test, a read other than readFileSync or readFile, "
                       "such as an import, and a read or test title whose call spans lines"),
        QStringLiteral("test files other than C++, Python, shell, JavaScript and TypeScript")};
    if (lostOnly) {
        QJsonArray gaps = env.value(QStringLiteral("not_covered")).toArray();
        gaps.prepend(QStringLiteral("an anchor its file still holds elsewhere, where the test searches one "
                                    "function or in order: it counts as held"));
        gaps.prepend(QStringLiteral("a regex's own flags and dialect: it is matched as a Perl-style regex, "
                                    "so a dot-matches-newline or basic grep pattern can be misread"));
        env[QStringLiteral("not_covered")] = gaps;
    }
    if (testFiles == 0) {
        env[QStringLiteral("notices")] = QJsonArray{
            QStringLiteral("no C++, Python, shell, JavaScript or TypeScript test file found under test_roots "
                           "(%1): empty rows do not mean nothing reads these paths")
                .arg(declaredRoots.join(QStringLiteral(", ")))};
    } else if (unreadTotal > testFiles) {
        // ANTS-8010 — most of the tests went unread, so empty rows say little.
        QStringList bySuffix = unread.keys();
        std::sort(bySuffix.begin(), bySuffix.end(), [&unread](const QString &a, const QString &b) {
            return unread.value(a) != unread.value(b) ? unread.value(a) > unread.value(b) : a < b;
        });
        for (QString &s : bySuffix) s += QLatin1Char(' ') + QString::number(unread.value(s));
        env[QStringLiteral("notices")] = QJsonArray{
            QStringLiteral("%1 of the %2 files under test_roots are in languages this verb does not read "
                           "(%3): empty rows do not mean nothing reads these paths")
                .arg(unreadTotal).arg(unreadTotal + testFiles).arg(bySuffix.join(QStringLiteral(", ")))};
    }
    return env;
}

} // namespace SourceScrapes
