// ci_report (ANTS-6399) — the workflow reader of spec § 4.4.

#include "ciworkflows.h"

#include "gitwrap.h"    // readOnlyEnvironment
#include "hostexec.h"   // git runs on the host inside a Flatpak

#include <QDir>
#include <QFile>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QVariant>
#include <QVector>

#include <algorithm>
#include <climits>
#include <utility>

// A `|` or `>` scalar, kept apart from a plain one: a shell guard is read
// from a single-line plain `run:` only (spec § 4.4).
namespace {
struct BlockText { QString text; };
}  // namespace
Q_DECLARE_METATYPE(BlockText)

namespace CiWorkflows {

namespace {

// The YAML subset a workflow file is written in: block maps, block lists,
// plain and quoted scalars, `|`/`>` block scalars, and flow maps and lists. A
// map value's plain scalar or flow collection may continue on deeper lines;
// a quoted scalar or a list item's scalar may not. An alias or a merge key, which would lose keys unnamed, and anything
// else marks the file unparseable.
class Parser {
public:
    explicit Parser(const QString &text) {
        for (QString raw : text.split(QLatin1Char('\n'))) {
            if (raw.endsWith(QLatin1Char('\r'))) raw.chop(1);
            Line l;
            l.raw = raw;
            while (l.indent < raw.size() && raw.at(l.indent) == QLatin1Char(' ')) ++l.indent;
            l.text = raw.mid(l.indent).trimmed();
            // A tab is bad indentation only on a line the structure reads;
            // inside a block scalar it is text.
            l.tabIndent = l.indent < raw.size() && raw.at(l.indent) == QLatin1Char('\t');
            l.skip = l.text.isEmpty() || l.text.startsWith(QLatin1Char('#'))
                  || l.text == QLatin1String("---") || l.text == QLatin1String("...");
            m_l.append(l);
        }
    }

    QVariant parse() {
        const int i = next(0);
        if (i >= m_l.size()) return QVariantMap();
        QVariant v = node(m_l[i].indent);
        if (next(m_i) < m_l.size()) m_ok = false;  // a line no rule consumed
        return v;
    }
    bool ok() const { return m_ok; }

private:
    struct Line { QString raw; QString text; int indent = 0; bool skip = false; bool tabIndent = false; };

    int next(int from) const {
        while (from < m_l.size() && m_l[from].skip) ++from;
        return from;
    }
    void fail() { m_ok = false; m_i = int(m_l.size()); }
    // ANTS-6866 — every recursion passes through node() or value(), and the
    // file is the checked-out repository's, so its nesting is capped: a real
    // workflow nests a few levels; one long `[[[[` line would overflow the
    // stack.
    static constexpr int kMaxDepth = 64;
    struct Descend {
        int &depth;
        explicit Descend(int &d) : depth(++d) {}
        ~Descend() { --depth; }
        Descend(const Descend &) = delete;
        Descend &operator=(const Descend &) = delete;
    };
    static bool isDash(const QString &t) {
        return t == QLatin1String("-") || t.startsWith(QLatin1String("- "));
    }
    static bool splitKey(const QString &t, QString *key, QString *rest) {
        static const QRegularExpression re(QStringLiteral(
            R"re(^("([^"]*)"|'([^']*)'|[^\s:#"'{\[][^:#]*?)\s*:(?:\s+(.*))?$)re"));
        const auto m = re.match(t);
        if (!m.hasMatch()) return false;
        *key = !m.captured(2).isEmpty() ? m.captured(2)
             : !m.captured(3).isEmpty() ? m.captured(3) : m.captured(1);
        *rest = m.captured(4).trimmed();
        return true;
    }
    static QString quoted(const QString &rest) {
        const QChar q = rest.at(0);
        QString out;
        for (int i = 1; i < rest.size(); ++i) {
            const QChar c = rest.at(i);
            if (q == QLatin1Char('"') && c == QLatin1Char('\\') && i + 1 < rest.size()) {
                out += rest.at(++i);
            } else if (c == q) {
                if (q == QLatin1Char('\'') && i + 1 < rest.size() && rest.at(i + 1) == q) {
                    out += q;  // '' is one quote
                    ++i;
                } else {
                    break;
                }
            } else {
                out += c;
            }
        }
        return out;
    }
    // Walks flow-collection text: quoted spans (with \" escapes inside double
    // quotes) are passed over, and brackets move the depth. Calls
    // visit(i, c, depth) for each character outside quotes, with the depth
    // after that character; visit returns false to stop.
    template <typename Visit>
    static void scanFlow(const QString &s, Visit visit) {
        int depth = 0;
        QChar inQuote;
        bool escaped = false;
        for (int i = 0; i < s.size(); ++i) {
            const QChar c = s.at(i);
            if (!inQuote.isNull()) {
                if (escaped) escaped = false;
                else if (c == QLatin1Char('\\') && inQuote == QLatin1Char('"')) escaped = true;
                else if (c == inQuote) inQuote = QChar();
                continue;
            }
            if (c == QLatin1Char('"') || c == QLatin1Char('\'')) { inQuote = c; continue; }
            if (c == QLatin1Char('{') || c == QLatin1Char('[')) ++depth;
            else if (c == QLatin1Char('}') || c == QLatin1Char(']')) --depth;
            if (!visit(i, c, depth)) return;
        }
    }
    // A flow collection's top-level items: commas inside ${{ }}, nested
    // brackets or quotes do not split.
    static QStringList flowItems(const QString &inner) {
        QStringList items;
        int start = 0;
        scanFlow(inner, [&](int i, QChar c, int depth) {
            if (c == QLatin1Char(',') && depth == 0) {
                items.append(inner.mid(start, i - start).trimmed());
                start = i + 1;
            }
            return true;
        });
        const QString last = inner.mid(start).trimmed();
        if (!last.isEmpty()) items.append(last);
        return items;
    }
    // A flow collection followed by ` # comment`: the collection alone.
    // Anything else comes back unchanged.
    static QString flowText(const QString &rest) {
        if (!rest.startsWith(QLatin1Char('{')) && !rest.startsWith(QLatin1Char('['))) return rest;
        int close = -1;
        scanFlow(rest, [&](int i, QChar c, int depth) {
            if ((c == QLatin1Char('}') || c == QLatin1Char(']')) && depth == 0) close = i;
            return close < 0;
        });
        if (close < 0) return rest;
        const QString after = rest.mid(close + 1).trimmed();
        return after.isEmpty() || after.startsWith(QLatin1Char('#')) ? rest.left(close + 1) : rest;
    }
    QVariant value(const QString &rest) {  // NOLINT(misc-no-recursion): depth capped at kMaxDepth (ANTS-6866)
        const Descend in(m_depth);
        if (m_depth > kMaxDepth) { fail(); return {}; }
        if (rest.startsWith(QLatin1Char('*'))) { fail(); return {}; }  // an alias
        if (rest.startsWith(QLatin1Char('"')) || rest.startsWith(QLatin1Char('\'')))
            return quoted(rest);
        const QString flow = flowText(rest);
        if (flow != rest) return value(flow);  // a flow collection with a comment after it
        if (rest.startsWith(QLatin1Char('{')) && rest.endsWith(QLatin1Char('}'))) {
            QVariantMap m;
            for (const QString &item : flowItems(rest.mid(1, rest.size() - 2))) {
                QString k, r;
                if (!splitKey(item, &k, &r)) { fail(); return {}; }
                m.insert(k, value(r));
            }
            return m;
        }
        if (rest.startsWith(QLatin1Char('[')) && rest.endsWith(QLatin1Char(']'))) {
            QVariantList l;
            for (const QString &item : flowItems(rest.mid(1, rest.size() - 2))) l.append(value(item));
            return l;
        }
        const int hash = rest.indexOf(QLatin1String(" #"));
        return (hash >= 0 ? rest.left(hash) : rest).trimmed();
    }
    // A value may run on below its key, on lines indented deeper than the
    // key. Returns its whole text and moves past the lines it took: a plain
    // scalar's lines folded with a space (an empty line between them is a
    // newline, as YAML folds them), a flow collection's lines joined until its
    // brackets close. A comment line, or a line reading as a key, ends a plain
    // scalar; YAML rejects what follows, so map() fails the file there.
    QString continued(int indent, const QString &rest) {
        if (rest.startsWith(QLatin1Char('"')) || rest.startsWith(QLatin1Char('\''))) return rest;
        const bool flow = rest.startsWith(QLatin1Char('{')) || rest.startsWith(QLatin1Char('['));
        const auto open = [](const QString &s) {
            int d = 0;
            scanFlow(s, [&](int, QChar, int depth) { d = depth; return true; });
            return d > 0;
        };
        const auto ends = [&](const QString &s) {
            return flow ? !open(s) : s.contains(QLatin1String(" #"));
        };
        QString out = rest;
        if (ends(out)) return out;
        QString gap = QStringLiteral(" ");
        for (int j = m_i; j < m_l.size(); ++j) {
            const Line &l = m_l[j];
            if (l.text.isEmpty()) {
                if (!flow) gap = gap == QLatin1String(" ") ? QStringLiteral("\n") : gap + QLatin1Char('\n');
                continue;
            }
            QString k, r;
            if (l.skip || l.tabIndent || l.indent <= indent || (!flow && splitKey(l.text, &k, &r))) break;
            out += gap + l.text;
            gap = QStringLiteral(" ");
            m_i = j + 1;
            if (ends(out)) break;
        }
        return out;
    }
    // An anchor (`&name`) names a value and changes nothing this reader reads.
    static QString dropAnchor(const QString &rest) {
        if (!rest.startsWith(QLatin1Char('&'))) return rest;
        const int sp = rest.indexOf(QLatin1Char(' '));
        return sp < 0 ? QString() : rest.mid(sp + 1).trimmed();
    }

    QVariant node(int indent) {  // NOLINT(misc-no-recursion): depth capped at kMaxDepth (ANTS-6866)
        const Descend in(m_depth);
        if (m_depth > kMaxDepth) { fail(); return {}; }
        const int i = next(m_i);
        if (i >= m_l.size()) return QString();
        if (m_l[i].tabIndent) { fail(); return {}; }
        QString k, r;
        if (isDash(m_l[i].text)) return list(indent);
        if (splitKey(m_l[i].text, &k, &r)) return map(indent);
        m_i = i + 1;
        return value(m_l[i].text);
    }

    QVariant map(int indent) {  // NOLINT(misc-no-recursion): depth capped at kMaxDepth (ANTS-6866)
        QVariantMap m;
        for (;;) {
            const int i = next(m_i);
            if (i >= m_l.size() || m_l[i].indent < indent) break;
            if (m_l[i].indent > indent || m_l[i].tabIndent) { fail(); break; }
            if (isDash(m_l[i].text)) break;
            QString key, rest;
            if (!splitKey(m_l[i].text, &key, &rest)) { fail(); break; }
            if (key == QLatin1String("<<")) { fail(); break; }  // a merge key
            rest = dropAnchor(rest);
            m_i = i + 1;
            if (rest.isEmpty() || rest.startsWith(QLatin1Char('#'))) {
                const int j = next(m_i);
                if (j < m_l.size() && m_l[j].indent > indent)
                    m.insert(key, node(m_l[j].indent));
                else if (j < m_l.size() && m_l[j].indent == indent && isDash(m_l[j].text))
                    m.insert(key, list(indent));
                else
                    m.insert(key, QString());
            } else if (rest.startsWith(QLatin1Char('|')) || rest.startsWith(QLatin1Char('>'))) {
                m.insert(key, QVariant::fromValue(BlockText{block(indent)}));
            } else {
                m.insert(key, value(continued(indent, rest)));
            }
        }
        return m;
    }

    QVariant list(int indent) {  // NOLINT(misc-no-recursion): depth capped at kMaxDepth (ANTS-6866)
        QVariantList out;
        for (;;) {
            const int i = next(m_i);
            if (i >= m_l.size() || m_l[i].indent != indent || !isDash(m_l[i].text)) break;
            if (m_l[i].tabIndent) { fail(); break; }
            const QString after = m_l[i].text.mid(1);
            const QString item = after.trimmed();
            if (item.isEmpty()) {
                m_i = i + 1;
                const int j = next(m_i);
                out.append(j < m_l.size() && m_l[j].indent > indent ? node(m_l[j].indent)
                                                                    : QVariant(QString()));
                continue;
            }
            int spaces = 0;
            while (spaces < after.size() && after.at(spaces) == QLatin1Char(' ')) ++spaces;
            // The item's own keys sit at the column its first key starts in.
            // This rewrites the line in place, so node() reads the item as a
            // map starting there.
            m_l[i].indent = indent + 1 + spaces;
            m_l[i].text = item;
            m_i = i;
            out.append(node(m_l[i].indent));
        }
        return out;
    }

    QString block(int parentIndent) {
        QStringList lines;
        int minIndent = INT_MAX;
        while (m_i < m_l.size()) {
            const Line &l = m_l[m_i];
            const bool blank = l.raw.trimmed().isEmpty();
            if (!blank && !l.tabIndent && l.indent <= parentIndent) break;
            if (!blank && !l.tabIndent) minIndent = std::min(minIndent, l.indent);
            lines.append(l.raw);
            ++m_i;
        }
        while (!lines.isEmpty() && lines.last().trimmed().isEmpty()) lines.removeLast();
        for (QString &s : lines) s = s.mid(std::min<int>(minIndent, s.size()));
        return lines.join(QLatin1Char('\n'));
    }

    QVector<Line> m_l;
    int m_i = 0;
    bool m_ok = true;
    int m_depth = 0;  // node() and value() frames now open
};

bool isBlock(const QVariant &v) { return v.userType() == qMetaTypeId<BlockText>(); }

QString text(const QVariant &v) {
    if (isBlock(v)) return v.value<BlockText>().text;
    if (v.typeId() == QMetaType::QVariantList) {
        QStringList parts;
        for (const auto elems = v.toList(); const QVariant &e : elems) parts.append(e.toString());
        return parts.join(QStringLiteral(", "));
    }
    return v.typeId() == QMetaType::QString ? v.toString() : QString();
}

QStringList keysOf(const QVariant &v) {
    return v.typeId() == QMetaType::QVariantMap ? v.toMap().keys() : QStringList();
}

void addUnread(QJsonArray &unread, const QString &file, const QString &job, const QString &field) {
    unread.append(QJsonObject{{QStringLiteral("file"), file},
                              {QStringLiteral("job"), orNull(job)},
                              {QStringLiteral("field"), field}});
}

// timeout-minutes: a positive number, else unknown (and named in `unread`
// when the key is present but holds something else, an expression say).
double budgetOf(const QVariantMap &m, Result &out, const QString &file,
                const QString &job, const QString &field) {
    if (!m.contains(QStringLiteral("timeout-minutes"))) return -1;
    bool ok = false;
    const double d = text(m.value(QStringLiteral("timeout-minutes"))).trimmed().toDouble(&ok);
    if (ok && d > 0) return d;
    addUnread(out.unread, file, job, field);
    return -1;
}

// The values `${{ matrix.<key> }}` takes: <key>'s axis list and each `include`
// entry's <key>. A matrix held in an expression gives none.
QStringList keyValues(const QString &key, const QVariant &strategy) {
    const QVariantMap matrix = strategy.toMap().value(QStringLiteral("matrix")).toMap();
    QStringList out;
    auto add = [&](const QVariant &v) {
        const QString t = text(v).trimmed();
        if (!t.isEmpty() && !out.contains(t)) out.append(t);
    };
    for (const auto elems = matrix.value(key).toList(); const QVariant &v : elems) add(v);
    for (const auto elems = matrix.value(QStringLiteral("include")).toList();
         const QVariant &e : elems)
        if (e.toMap().contains(key)) add(e.toMap().value(key));
    return out;
}

// The labels `runs-on: ${{ matrix.<key> }}` expands to.
QStringList matrixValues(const QString &runsOn, const QVariant &strategy) {
    static const QRegularExpression ref(QStringLiteral(R"(^\$\{\{\s*matrix\.([\w-]+)\s*\}\}$)"));
    const auto m = ref.match(runsOn.trimmed());
    return m.hasMatch() ? keyValues(m.captured(1), strategy) : QStringList();
}

// The API names a `name:` holding `${{ matrix.<key> }}` expands to, as an
// anchored pattern in which each reference stands for one of its key's values.
// Empty when the name holds no expression, any other expression, or a key
// with no values (ANTS-6700).
QString matrixNamePattern(const QString &name, const QVariant &strategy) {
    static const QRegularExpression expr(QStringLiteral(R"(\$\{\{\s*(.*?)\s*\}\})"));
    static const QRegularExpression ref(QStringLiteral(R"(^matrix\.([\w-]+)$)"));
    QString pattern;
    qsizetype at = 0;
    for (auto it = expr.globalMatch(name); it.hasNext();) {
        const auto m = it.next();
        const auto r = ref.match(m.captured(1));
        if (!r.hasMatch()) return {};
        QStringList values = keyValues(r.captured(1), strategy);
        if (values.isEmpty()) return {};
        for (QString &v : values) v = QRegularExpression::escape(v);
        pattern += QRegularExpression::escape(name.mid(at, m.capturedStart() - at))
                 + QStringLiteral("(?:") + values.join(QLatin1Char('|')) + QLatin1Char(')');
        at = m.capturedEnd();
    }
    if (pattern.isEmpty()) return {};
    return QRegularExpression::anchoredPattern(pattern + QRegularExpression::escape(name.mid(at)));
}

// A step's own fields, as written: name, uses, run, if and with's key and path.
Step stepFields(const QVariantMap &sm) {
    Step s;
    s.name = text(sm.value(QStringLiteral("name")));
    s.uses = text(sm.value(QStringLiteral("uses")));
    s.run = text(sm.value(QStringLiteral("run")));
    s.ifExpr = text(sm.value(QStringLiteral("if")));
    const QVariantMap with = sm.value(QStringLiteral("with")).toMap();
    s.cacheKey = text(with.value(QStringLiteral("key")));
    s.cachePath = text(with.value(QStringLiteral("path")));
    return s;
}

// ANTS-8000 — fills `${{ inputs.<name> }}` in a value, or a bare
// `inputs.<name>` in an `if:` as a quoted literal. An input with no value
// stays as written, and so does one set by an expression in an `if:`, where
// its value is unknown.
QString fillInputs(const QString &s, const QHash<QString, QString> &inputs, bool inIf) {
    static const QRegularExpression wrapped(
        QStringLiteral(R"(\$\{\{\s*inputs\.([A-Za-z0-9_-]+)\s*\}\})"));
    static const QRegularExpression bare(QStringLiteral(R"((?<![\w.])inputs\.([A-Za-z0-9_-]+))"));
    QString out;
    qsizetype at = 0;
    for (auto it = (inIf ? bare : wrapped).globalMatch(s); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        out += s.mid(at, m.capturedStart() - at);
        const auto v = inputs.constFind(m.captured(1));
        if (v == inputs.cend() || (inIf && v->contains(QLatin1String("${{")))) out += m.captured(0);
        else if (inIf) out += QLatin1Char('\'') + QString(*v).replace(QLatin1String("'"), QLatin1String("''")) + QLatin1Char('\'');
        else out += *v;
        at = m.capturedEnd();
    }
    return out + s.mid(at);
}

// An `if:` that compares two different literals with `==`, or equal ones
// with `!=`, never runs. GitHub compares strings ignoring case. One holding
// `||` or a `!` negation is not judged.
bool neverRuns(const QString &ifExpr) {
    static const QRegularExpression negation(QStringLiteral("!(?!=)"));
    if (ifExpr.contains(QLatin1String("||")) || negation.match(ifExpr).hasMatch()) return false;
    static const QRegularExpression cmp(
        QStringLiteral(R"('((?:[^']|'')*)'\s*(==|!=)\s*'((?:[^']|'')*)')"));
    for (auto it = cmp.globalMatch(ifExpr); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        const bool same = m.captured(1).compare(m.captured(3), Qt::CaseInsensitive) == 0;
        if (same != (m.captured(2) == QLatin1String("=="))) return true;
    }
    return false;
}

// ANTS-8000 — the steps of the local composite action `caller` names
// (`uses: ./dir` reads dir/action.yml or action.yaml), appended to
// j.actionSteps. An action file that cannot be read or parsed is unread; an
// action that is not composite has no steps to read.
void appendActionSteps(Job &j, const Step &caller, const QVariantMap &with,
                       const FileReader &readFile, Result &out) {
    const QString dir = QDir::cleanPath(caller.uses.mid(2));
    const QString base = dir.isEmpty() || dir == QLatin1String(".") ? QString() : dir + QLatin1Char('/');
    const QString yml = base + QStringLiteral("action.yml");
    std::optional<QString> body;
    if (!dir.startsWith(QLatin1String("..")) && !QDir::isAbsolutePath(dir)) {
        body = readFile(yml);
        if (!body) body = readFile(base + QStringLiteral("action.yaml"));
    }
    std::optional<Parser> p;
    if (body && body->size() <= kMaxFileBytes) p.emplace(*body);
    const QVariant root = p ? p->parse() : QVariant();
    if (!p || !p->ok() || root.typeId() != QMetaType::QVariantMap) {
        addUnread(out.unread, yml, j.id, QStringLiteral("file"));
        return;
    }
    const QVariantMap top = root.toMap();
    const QVariantMap runs = top.value(QStringLiteral("runs")).toMap();
    if (text(runs.value(QStringLiteral("using"))) != QLatin1String("composite")) return;
    QHash<QString, QString> inputs;
    const QVariantMap declared = top.value(QStringLiteral("inputs")).toMap();
    for (auto it = declared.cbegin(); it != declared.cend(); ++it)
        if (const QVariantMap d = it.value().toMap(); d.contains(QStringLiteral("default")))
            inputs.insert(it.key(), text(d.value(QStringLiteral("default"))));
    for (auto it = with.cbegin(); it != with.cend(); ++it) inputs.insert(it.key(), text(it.value()));
    for (const auto elems = runs.value(QStringLiteral("steps")).toList(); const QVariant &sv : elems) {
        Step a = stepFields(sv.toMap());
        a.ifExpr = fillInputs(a.ifExpr, inputs, true);
        if (neverRuns(a.ifExpr)) continue;
        a.cacheKey = fillInputs(a.cacheKey, inputs, false);
        a.cachePath = fillInputs(a.cachePath, inputs, false);
        a.calledBy = caller.displayName();
        a.callerIf = caller.ifExpr;
        j.actionSteps.append(a);
    }
}

}  // namespace

QString Step::displayName() const {
    if (!name.isEmpty()) return name;
    if (!uses.isEmpty()) return QStringLiteral("Run ") + uses;
    return QStringLiteral("Run ") + run.section(QLatin1Char('\n'), 0, 0).trimmed();
}

bool Step::isNamed(QStringView apiName) const {
    if (!name.isEmpty()) return apiName == name;
    static const QLatin1String kRun("Run ");
    if (!apiName.startsWith(kRun)) return false;
    const QStringView rest = apiName.mid(kRun.size());
    if (!uses.isEmpty()) return rest == uses;
    const qsizetype nl = run.indexOf(QLatin1Char('\n'));
    return rest == QStringView(run).left(nl < 0 ? run.size() : nl).trimmed();
}

double shellGuardMinutes(const QString &run) {
    if (run.contains(QLatin1Char('\n'))) return -1;
    static const QRegularExpression re(QStringLiteral(R"(^timeout (\d+(?:\.\d+)?)([smh]) )"));
    const auto m = re.match(run.trimmed() + QLatin1Char(' '));
    if (!m.hasMatch()) return -1;
    const double n = m.captured(1).toDouble();
    const QChar unit = m.captured(2).at(0);
    return unit == QLatin1Char('s') ? n / 60.0 : unit == QLatin1Char('h') ? n * 60.0 : n;
}

namespace {

// Whether `line` holds `label` as a whole runner label.
bool namesLabel(const QString &line, const QString &label) {
    const QRegularExpression word(QStringLiteral("(?<![\\w.-])")
                                  + QRegularExpression::escape(label)
                                  + QStringLiteral("(?![\\w.-])"));
    return word.match(line).hasMatch();
}

// ANTS-6426, ANTS-6704 — what the parsed values do not keep: the line each
// job names its runner on, and a comment declining a versioned runner label.
void locateRunners(Workflow &w, const QString &body) {
    static const QRegularExpression keyLine(
        QStringLiteral(R"(^( *)(?:- +)?["']?([^\s"':]+)["']?\s*:(?:\s|$))"));
    static const QRegularExpression declined(
        QStringLiteral(R"(-latest\b.*(?:declined|by measurement|not worth)|(?:declined|by measurement|not worth).*-latest\b)"),
        QRegularExpression::CaseInsensitiveOption);
    bool inJobs = false;
    int jobIndent = -1;     // of the job ids, from the first one
    Job *job = nullptr;
    int number = 0;
    for (const QString &line : body.split(QLatin1Char('\n'))) {
        ++number;
        const QString text = line.trimmed();
        if (text.isEmpty()) continue;
        if (text.startsWith(QLatin1Char('#'))) {
            w.latestDeclined = w.latestDeclined || declined.match(text).hasMatch();
            continue;
        }
        const auto key = keyLine.match(line);
        const int indent = key.hasMatch() ? int(key.capturedLength(1)) : -1;
        if (indent == 0) {
            inJobs = key.captured(2) == QLatin1String("jobs");
            job = nullptr;
            continue;
        }
        if (!inJobs) continue;
        if (indent > 0 && (jobIndent < 0 || indent == jobIndent)) {
            jobIndent = indent;
            const auto it = std::find_if(w.jobs.begin(), w.jobs.end(), [&key](const Job &j) {
                return j.id == key.captured(2);
            });
            job = it == w.jobs.end() ? nullptr : &*it;
            continue;
        }
        if (!job) continue;
        if (job->runsOnLine == 0 && key.captured(2) == QLatin1String("runs-on")) {
            job->runsOnLine = number;
            continue;
        }
        for (const QString &label : job->matrixRunsOn)
            if (!job->matrixLabelLines.contains(label) && namesLabel(line, label))
                job->matrixLabelLines.insert(label, number);
    }
}

}  // namespace

void parseInto(Result &out, const QString &rel, const QString &body, const FileReader &readFile) {
    // ANTS-6637 — the parse rescans text per nesting level; a file past the
    // cap is no workflow anyone wrote, and is unread rather than parsed.
    if (body.size() > kMaxFileBytes) {
        addUnread(out.unread, rel, QString(), QStringLiteral("file"));
        return;
    }
    Parser p(body);
    const QVariant root = p.parse();
    if (!p.ok() || root.typeId() != QMetaType::QVariantMap) {
        addUnread(out.unread, rel, QString(), QStringLiteral("file"));
        return;
    }
    const QVariantMap top = root.toMap();
    Workflow w;
    w.file = rel;
    w.name = text(top.value(QStringLiteral("name")));
    if (w.name.isEmpty()) w.name = rel;
    w.envKeys = keysOf(top.value(QStringLiteral("env")));
    const QVariantMap jobs = top.value(QStringLiteral("jobs")).toMap();
    for (auto it = jobs.cbegin(); it != jobs.cend(); ++it) {
        const QVariantMap jm = it.value().toMap();
        Job j;
        j.id = it.key();
        j.name = text(jm.value(QStringLiteral("name")));
        if (j.name.isEmpty()) j.name = j.id;
        // A block-map runs-on (group, labels) names its runner in `labels`.
        const QVariant runsOn = jm.value(QStringLiteral("runs-on"));
        j.runsOn = text(runsOn.typeId() == QMetaType::QVariantMap
                            ? runsOn.toMap().value(QStringLiteral("labels")) : runsOn);
        j.matrixRunsOn = matrixValues(j.runsOn, jm.value(QStringLiteral("strategy")));
        if (const QString names = matrixNamePattern(j.name, jm.value(QStringLiteral("strategy")));
            !names.isEmpty())
            j.matrixNames.setPattern(names);
        j.budgetMin = budgetOf(jm, out, rel, j.id, QStringLiteral("timeout-minutes"));
        j.envKeys = keysOf(jm.value(QStringLiteral("env")));
        for (const auto elems = jm.value(QStringLiteral("steps")).toList();
             const QVariant &sv : elems) {
            const QVariantMap sm = sv.toMap();
            Step s = stepFields(sm);
            s.envKeys = keysOf(sm.value(QStringLiteral("env")));
            const double own = budgetOf(sm, out, rel, j.id,
                QStringLiteral("steps[%1].timeout-minutes").arg(j.steps.size()));
            const double guard = isBlock(sm.value(QStringLiteral("run"))) ? -1 : shellGuardMinutes(s.run);
            s.budgetMin = own < 0 ? guard : guard < 0 ? own : std::min(own, guard);
            j.steps.append(s);
            if (readFile && s.uses.startsWith(QLatin1String("./")))
                appendActionSteps(j, s, sm.value(QStringLiteral("with")).toMap(), readFile, out);
        }
        w.jobs.append(j);
    }
    locateRunners(w, body);
    out.workflows.append(w);
}

QStringList files(const QString &root) {
    QStringList out;
    for (const QString &name : QDir(root + QLatin1Char('/') + kDirRel).entryList(QDir::Files, QDir::Name))
        if (isWorkflowFile(kDirRel + QLatin1Char('/') + name)) out.append(name);
    return out;
}

Result read(const QString &root) {
    Result out;
    const QDir dir(root + QLatin1Char('/') + kDirRel);
    // ANTS-8000 — each local action file once, however many steps call it.
    QHash<QString, std::optional<QString>> actions;
    const FileReader readAction = [&](const QString &rel) {
        if (const auto it = actions.constFind(rel); it != actions.cend()) return *it;
        std::optional<QString> body;
        QFile f(root + QLatin1Char('/') + rel);
        if (f.open(QIODevice::ReadOnly) && f.size() <= kMaxFileBytes)
            body = QString::fromUtf8(f.readAll());
        actions.insert(rel, body);
        return body;
    };
    for (const QString &f : files(root)) {
        const QString rel = kDirRel + QLatin1Char('/') + f;
        QFile file(dir.filePath(f));
        if (!file.open(QIODevice::ReadOnly) || file.size() > kMaxFileBytes) {
            addUnread(out.unread, rel, QString(), QStringLiteral("file"));
            continue;
        }
        parseInto(out, rel, QString::fromUtf8(file.readAll()), readAction);
    }
    return out;
}

BySha readAtCommits(const QString &root, const QStringList &shas) {
    static const QRegularExpression hex(QStringLiteral("^[0-9a-f]{7,64}$"));
    const QStringList names = files(root);
    QList<std::pair<QString, QString>> asked;   // {sha, file} per request line, in order
    QByteArray input;
    QSet<QString> seen;
    for (const QString &sha : shas) {
        if (!hex.match(sha).hasMatch() || seen.contains(sha)) continue;
        seen.insert(sha);
        for (const QString &f : names) {
            asked.append({sha, f});
            // `./` resolves against the working directory, so a project
            // below its clone's top reads its own .github.
            input += (sha + QStringLiteral(":./") + kDirRel + QLatin1Char('/') + f
                      + QLatin1Char('\n')).toUtf8();
        }
    }
    BySha out;
    if (asked.isEmpty()) return out;
    QProcess p;
    p.setWorkingDirectory(root);
    p.setProcessEnvironment(GitWrap::readOnlyEnvironment());
    HostExec::start(p, QStringLiteral("git"), {QStringLiteral("cat-file"), QStringLiteral("--batch")});
    if (!p.waitForStarted(5000)) return out;
    p.write(input);
    p.closeWriteChannel();
    if (!p.waitForFinished(20000)) { p.kill(); p.waitForFinished(500); return out; }
    // Each answer is "<oid> <type> <size>\n<bytes>\n", or "<name> missing\n"
    // (or "ambiguous") with no bytes.
    const QByteArray reply = p.readAllStandardOutput();
    // ANTS-7357 — commits share most workflow blobs, so each blob is parsed
    // once and its result copied to every commit holding it.
    QHash<QByteArray, Result> parsed;   // "<blob id> <file>" → that file alone
    qsizetype at = 0;
    for (const auto &[sha, file] : asked) {
        const qsizetype nl = reply.indexOf('\n', at);
        if (nl < 0) break;
        const QList<QByteArray> head = reply.mid(at, nl - at).split(' ');
        at = nl + 1;
        if (head.size() != 3) continue;
        const qsizetype size = head[2].toLongLong();
        if (head[1] == "blob") {
            const QByteArray key = head[0] + ' ' + file.toUtf8();
            auto one = parsed.constFind(key);
            if (one == parsed.cend()) {
                Result r;
                parseInto(r, kDirRel + QLatin1Char('/') + file, QString::fromUtf8(reply.mid(at, size)));
                one = parsed.insert(key, r);
            }
            Result &into = out[sha];
            into.workflows += one->workflows;
            for (const QJsonValue &u : one->unread) into.unread.append(u);
        }
        at += size + 1;
    }
    return out;
}

const Workflow *matchWorkflow(const Result &r, const QString &workflowName) {
    for (const Workflow &w : r.workflows)
        if (w.name == workflowName) return &w;
    for (const Workflow &w : r.workflows)
        if (w.file == workflowName) return &w;
    return nullptr;
}

const Job *matchJob(const Workflow &w, const QString &apiJobName) {
    for (const Job &j : w.jobs)
        if (j.name == apiJobName) return &j;
    // A name holding matrix references matches the names it expands to, where
    // exactly one job's does.
    const Job *expanded = nullptr;
    for (const Job &j : w.jobs) {
        if (j.matrixNames.pattern().isEmpty() || !j.matrixNames.match(apiJobName).hasMatch())
            continue;
        if (expanded) return nullptr;
        expanded = &j;
    }
    if (expanded) return expanded;
    // A matrix leg's API name is "<name> (<values>)". Fall back to that only
    // when no job's name holds an expression, which GitHub would expand into
    // the same shape, and exactly one job fits.
    const Job *only = nullptr;
    for (const Job &j : w.jobs) {
        if (j.name.contains(QLatin1String("${{"))) return nullptr;
        if (!apiJobName.startsWith(j.name + QStringLiteral(" ("))) continue;
        if (only) return nullptr;
        only = &j;
    }
    return only;
}

const Step *matchStep(const Job &j, const QString &apiStepName) {
    for (const Step &s : j.steps)
        if (s.isNamed(apiStepName)) return &s;
    return nullptr;
}

}  // namespace CiWorkflows
