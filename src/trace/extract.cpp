// ANTS-5734 — see extract.h.

#include "trace/extract.h"

#include "trace/asmrows.h"
#include "trace/languages.h"
#include "utf8cut.h"

#include <tree_sitter/api.h>

#include <QElapsedTimer>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <list>
#include <tuple>
#include <utility>

namespace trace {

namespace {

constexpr qint64 kCacheCapBytes = 64LL * 1024 * 1024;   // § 5

struct Deadline {
    QElapsedTimer timer;
    qint64 ms = 0;
};

bool cancelPastDeadline(TSParseState *state) {
    const auto *d = static_cast<const Deadline *>(state->payload);
    return d->timer.elapsed() > d->ms;   // true abandons the parse
}

// ANTS-6628 — the query runs on the parse's deadline too, so a query that
// matches without end cannot hold the worker.
struct QueryDeadline {
    const Deadline *deadline = nullptr;
    bool hit = false;
};

bool haltPastDeadline(TSQueryCursorState *state) {
    auto *q = static_cast<QueryDeadline *>(state->payload);
    q->hit = q->hit || q->deadline->timer.elapsed() > q->deadline->ms;
    return q->hit;   // true halts the query
}

// ANTS-7846 — Qt's keyword macros are not C++ to the grammar. Each is blanked,
// byte for byte, in the copy the parser reads, so every offset still indexes
// the file's own text.
QByteArray withoutQtKeywords(const QByteArray &text) {
    static const QRegularExpression re(
        QStringLiteral(R"re(^[ \t]*\K(?:Q_OBJECT|Q_GADGET|Q_NAMESPACE)\b)re"
                       R"re(|^[ \t]*\K(?:signals|Q_SIGNALS)[ \t]*:(?!:))re"
                       R"re(|\b(?:public|protected|private)[ \t]+\K(?:slots|Q_SLOTS)\b)re"
                       R"re(|\b(?:emit|Q_EMIT)\b(?=[ \t]+[A-Za-z_]))re"
                       R"re(|^[ \t]*\KQ_(?:PROPERTY|ENUM|ENUM_NS|FLAG|FLAG_NS|CLASSINFO|INTERFACES)re"
                       R"re(|DISABLE_COPY|DISABLE_COPY_MOVE|DECLARE_METATYPE)\s*(\((?:[^()]|(?1))*\)))re"),
        QRegularExpression::MultilineOption);
    QByteArray out = text;
    // Latin-1 maps each byte to one character, so match offsets are byte offsets.
    for (auto it = re.globalMatch(QString::fromLatin1(text)); it.hasNext();) {
        const auto m = it.next();
        for (qsizetype i = m.capturedStart(0); i < m.capturedEnd(0); ++i)
            if (out.at(i) != '\n') out[i] = ' ';
    }
    return out;
}

QString nodeText(const QByteArray &text, TSNode n) {
    const uint32_t s = ts_node_start_byte(n), e = ts_node_end_byte(n);
    return QString::fromUtf8(text.constData() + s, int(e - s));
}

ByteRange rangeOf(TSNode n) { return {ts_node_start_byte(n), ts_node_end_byte(n)}; }

// The node's text up to its body (the first child that is a block, a field
// list or a class body), folded to one line and cut at kSignatureMax bytes.
QString signatureOf(const QByteArray &text, TSNode node) {
    uint32_t end = ts_node_end_byte(node);
    const uint32_t n = ts_node_child_count(node);
    for (uint32_t i = 0; i < n; ++i) {
        const TSNode c = ts_node_child(node, i);
        const char *t = ts_node_type(c);
        const QByteArray type(t);
        if (type.contains("body") || type == "block" || type == "compound_statement" ||
            type == "field_declaration_list" || type == "declaration_list" ||
            type == "statement_block" || type == "class_body" ||
            type == "enumerator_list" || type == "do_group") {
            end = ts_node_start_byte(c);
            break;
        }
    }
    const uint32_t start = ts_node_start_byte(node);
    QByteArray raw = text.mid(int(start), int(end - start)).simplified();
    if (raw.size() > kSignatureMax) raw = Utf8Cut::prefix(raw, kSignatureMax);
    return QString::fromUtf8(raw);
}

bool isCommentType(const QByteArray &t) { return t.contains("comment"); }

bool isStringType(const QByteArray &t) {
    return t.endsWith("string") || t.endsWith("string_literal") ||
           t == "template_string" || t == "char_literal" || t == "heredoc_body" ||
           t == "system_lib_string" || t == "raw_string" ||
           t == "string_value";   // CSS
}

// Comment and string ranges, outermost only (a string inside a comment is
// part of the comment).
void collectCommentsAndStrings(TSNode root, FileRows &rows) {
    TSTreeCursor cur = ts_tree_cursor_new(root);
    for (;;) {
        const TSNode n = ts_tree_cursor_current_node(&cur);
        bool descend = true;
        if (ts_node_is_named(n)) {
            const QByteArray t(ts_node_type(n));
            if (isCommentType(t)) {
                rows.comments.append(rangeOf(n));
                descend = false;
            } else if (isStringType(t)) {
                rows.strings.append(rangeOf(n));
                descend = false;
            }
        }
        if (descend && ts_tree_cursor_goto_first_child(&cur)) continue;
        bool moved = false;
        while (!moved) {
            if (ts_tree_cursor_goto_next_sibling(&cur)) {
                moved = true;
            } else if (!ts_tree_cursor_goto_parent(&cur)) {
                ts_tree_cursor_delete(&cur);
                return;
            }
        }
    }
}

struct ScopeNode {
    ByteRange range;
    QString name;
};

// Strict containment: a node is not its own scope.
bool strictlyInside(const ByteRange &inner, const ByteRange &outer) {
    return outer.start <= inner.start && inner.end <= outer.end &&
           !(outer.start == inner.start && outer.end == inner.end);
}

}  // namespace

const DefRow *FileRows::enclosing(uint32_t b) const {
    const DefRow *found = nullptr;
    for (const DefRow &d : defs) {
        if (d.isDeclaration || !d.node.contains(b)) continue;
        if (!found || d.node.end - d.node.start < found->node.end - found->node.start) found = &d;
    }
    return found;
}

qint64 FileRows::bytes() const {
    qint64 b = sizeof(FileRows);
    for (const DefRow &d : defs)
        b += qint64(sizeof(DefRow)) + 2 * (d.name.size() + d.kind.size() + d.signature.size()) +
             64 * d.scope.size();
    for (const CallRow &c : calls) b += qint64(sizeof(CallRow)) + 2 * c.name.size();
    b += qint64(sizeof(ByteRange)) * (imports.size() + comments.size() + strings.size());
    return b;
}

std::shared_ptr<const FileRows> extractRows(const QString &langId, const TSQuery *query,
                                            const QByteArray &text, int timeoutMs) {
    auto rows = std::make_shared<FileRows>();
    const TSLanguage *lang = languageFor(langId);
    if (!lang || !query) return rows;

    TSParser *parser = ts_parser_new();
    ts_parser_set_language(parser, lang);
    Deadline deadline;
    deadline.ms = timeoutMs;
    deadline.timer.start();
    TSParseOptions opts{&deadline, &cancelPastDeadline};
    const QByteArray parsed = langId == QLatin1String("cpp") ? withoutQtKeywords(text) : text;
    struct Payload { const QByteArray *text; } payload{&parsed};
    TSInput input{&payload,
                  [](void *p, uint32_t byte, TSPoint, uint32_t *read) -> const char * {
                      const QByteArray *t = static_cast<Payload *>(p)->text;
                      if (byte >= uint32_t(t->size())) {
                          *read = 0;
                          return "";
                      }
                      *read = uint32_t(t->size()) - byte;
                      return t->constData() + byte;
                  },
                  TSInputEncodingUTF8, nullptr};
    TSTree *tree = ts_parser_parse_with_options(parser, nullptr, input, opts);
    ts_parser_delete(parser);
    if (!tree) {
        rows->timedOut = true;
        return rows;
    }
    const TSNode root = ts_tree_root_node(tree);
    rows->hasErrors = ts_node_has_error(root);

    // Capture ids by role, resolved once per query.
    const uint32_t captureCount = ts_query_capture_count(query);
    QVector<QByteArray> capName(static_cast<int>(captureCount));
    for (uint32_t i = 0; i < captureCount; ++i) {
        uint32_t len = 0;
        const char *s = ts_query_capture_name_for_id(query, i, &len);
        capName[int(i)] = QByteArray(s, int(len));
    }

    QVector<ScopeNode> scopes;
    TSQueryCursor *qc = ts_query_cursor_new();
    QueryDeadline qd{&deadline};
    const TSQueryCursorOptions qopts{&qd, &haltPastDeadline};
    ts_query_cursor_exec_with_options(qc, query, root, &qopts);
    TSQueryMatch m;
    while (!qd.hit && ts_query_cursor_next_match(qc, &m)) {
        TSNode outer{}, name{};
        bool haveOuter = false, haveName = false;
        QByteArray role;
        QString qualifier;
        for (uint16_t i = 0; i < m.capture_count; ++i) {
            const QByteArray &cn = capName[int(m.captures[i].index)];
            if (cn == "name" || cn == "path") {
                name = m.captures[i].node;
                haveName = true;
            } else if (cn == "qualifier") {
                qualifier = nodeText(text, m.captures[i].node);
            } else {
                outer = m.captures[i].node;
                role = cn;
                haveOuter = true;
            }
        }
        if (!haveOuter) continue;
        if (role == "scope") {
            if (haveName) scopes.append({rangeOf(outer), nodeText(text, name)});
        } else if (role.startsWith("definition.") || role.startsWith("declaration.")) {
            if (!haveName) continue;
            DefRow d;
            d.name = nodeText(text, name);
            d.isDeclaration = role.startsWith("declaration.");
            d.kind = QString::fromLatin1(role.mid(role.indexOf('.') + 1));
            const TSPoint sp = ts_node_start_point(outer), ep = ts_node_end_point(outer);
            d.line = int(sp.row) + 1;
            // A node ending at column 0 ends on the line before (its newline).
            d.endLine = int(ep.row) + (ep.column == 0 && ep.row > sp.row ? 0 : 1);
            d.column = int(sp.column);
            d.node = rangeOf(outer);
            d.nameRange = rangeOf(name);
            d.signature = signatureOf(text, outer);
            d.qualifier = qualifier;
            rows->defs.append(d);
        } else if (role == "reference.call") {
            // ANTS-7463 (F469) — the query's qualifier capture: a definition
            // stores it as DefRow::qualifier, a call as CallRow::receiver.
            if (!haveName) continue;
            const TSPoint sp = ts_node_start_point(name);
            rows->calls.append({nodeText(text, name), int(sp.row) + 1, int(sp.column),
                                rangeOf(name), qualifier});
        } else if (role == "reference.import") {
            rows->imports.append(rangeOf(outer));
        }
    }
    ts_query_cursor_delete(qc);
    if (qd.hit) {
        // A halted query left rows missing: the file reads as timed out.
        ts_tree_delete(tree);
        auto timedOut = std::make_shared<FileRows>();
        timedOut->timedOut = true;
        return timedOut;
    }
    collectCommentsAndStrings(root, *rows);
    ts_tree_delete(tree);

    // A match can repeat (two patterns on one node): keep one row per node
    // and name.
    auto dedupe = [](auto &v, auto key) {
        std::stable_sort(v.begin(), v.end(), [&](const auto &a, const auto &b) {
            return key(a) < key(b);
        });
        v.erase(std::unique(v.begin(), v.end(),
                            [&](const auto &a, const auto &b) { return key(a) == key(b); }),
                v.end());
    };
    dedupe(rows->defs, [](const DefRow &d) {
        return std::make_tuple(d.node.start, d.node.end, d.nameRange.start, d.isDeclaration);
    });
    dedupe(rows->calls, [](const CallRow &c) { return c.nameRange.start; });
    dedupe(scopes, [](const ScopeNode &s) { return std::make_pair(s.range.start, s.range.end); });

    // A definition's own name is never a call of it. Julia writes a
    // function's signature as a call_expression, so its call pattern also
    // matches every definition.
    {
        QSet<uint32_t> defNames;
        for (const DefRow &d : std::as_const(rows->defs)) defNames.insert(d.nameRange.start);
        rows->calls.erase(std::remove_if(rows->calls.begin(), rows->calls.end(),
                                         [&](const CallRow &c) {
                                             return defNames.contains(c.nameRange.start);
                                         }),
                          rows->calls.end());
    }

    // ANTS-6339: `TRY(fn(x))` with no semicolon parses as a prototype of fn.
    // A prototype inside a function body is rare, and this reading of it hid
    // the call, so it falls through to the references as a possible call.
    {
        const QVector<DefRow> all = rows->defs;
        rows->defs.erase(std::remove_if(rows->defs.begin(), rows->defs.end(),
                                        [&](const DefRow &d) {
                                            if (!d.isDeclaration || d.kind != QLatin1String("function"))
                                                return false;
                                            return std::any_of(all.cbegin(), all.cend(), [&](const DefRow &o) {
                                                return !o.isDeclaration && o.kind == QLatin1String("function")
                                                    && strictlyInside(d.node, o.node);
                                            });
                                        }),
                         rows->defs.end());
    }

    // Scopes, outermost first; a qualifier (`Foo::` in `void Foo::bar()`)
    // adds its parts innermost.
    for (DefRow &d : rows->defs) {
        for (const ScopeNode &s : std::as_const(scopes))
            if (strictlyInside(d.node, s.range)) d.scope << s.name;
        if (d.qualifier.isEmpty()) continue;
        // "ns::Foo<T>" -> "ns", "Foo": template arguments are not names.
        for (QString part : d.qualifier.split(QStringLiteral("::"), Qt::SkipEmptyParts)) {
            const qsizetype lt = part.indexOf(QLatin1Char('<'));
            if (lt >= 0) part.truncate(lt);
            part = part.trimmed();
            if (!part.isEmpty()) d.scope << part;
        }
    }
    // A function definition is a method when its nearest enclosing class or
    // function definition is a class (ANTS-7050): a helper defined inside a
    // method stays a function. The candidate enclosers are collected once.
    struct Encloser { ByteRange node; bool isClass; };
    QVector<Encloser> enclosers;
    for (const DefRow &e : std::as_const(rows->defs)) {
        const bool isClass = e.kind == QLatin1String("class");
        if (isClass || (e.kind == QLatin1String("function") && !e.isDeclaration))
            enclosers.append({e.node, isClass});
    }
    for (DefRow &d : rows->defs) {
        if (d.kind != QLatin1String("function")) continue;
        const Encloser *nearest = nullptr;
        for (const Encloser &e : std::as_const(enclosers))
            if (strictlyInside(d.node, e.node) &&
                (!nearest || strictlyInside(e.node, nearest->node)))
                nearest = &e;
        if (nearest && nearest->isClass) d.kind = QStringLiteral("method");
    }
    return rows;
}

namespace {

struct CacheEntry {
    qint64 mtimeMs;
    qint64 size;
    QByteArray queryHash;
    std::shared_ptr<const FileRows> rows;
    qint64 bytes;
    std::list<QString>::iterator lru;
};

QMutex g_cacheMutex;
QHash<QString, CacheEntry> g_cache;
std::list<QString> g_lru;   // front = most recently used
qint64 g_cacheBytes = 0;

}  // namespace

std::shared_ptr<const FileRows> rowsFor(const QString &absPath, qint64 mtimeMs, qint64 size,
                                        const QString &langId, const TSQuery *query,
                                        const QByteArray &queryHash,
                                        const QByteArray &text) {
    {
        QMutexLocker lock(&g_cacheMutex);
        auto it = g_cache.find(absPath);
        if (it != g_cache.end()) {
            if (it->mtimeMs == mtimeMs && it->size == size && it->queryHash == queryHash) {
                g_lru.splice(g_lru.begin(), g_lru, it->lru);
                return it->rows;
            }
            g_cacheBytes -= it->bytes;
            g_lru.erase(it->lru);
            g_cache.erase(it);
        }
    }
    auto rows = hasLineReader(langId) ? readAsmRows(text)
                                      : extractRows(langId, query, text, kParseTimeoutMs);
    if (rows->timedOut) return rows;   // not cached: a retry may finish
    QMutexLocker lock(&g_cacheMutex);
    if (g_cache.contains(absPath)) return rows;   // another thread got there
    const qint64 bytes = rows->bytes() + 2 * absPath.size();
    g_lru.push_front(absPath);
    g_cache.insert(absPath, {mtimeMs, size, queryHash, rows, bytes, g_lru.begin()});
    g_cacheBytes += bytes;
    while (g_cacheBytes > kCacheCapBytes && g_lru.size() > 1) {
        const QString victim = g_lru.back();
        g_lru.pop_back();
        auto v = g_cache.find(victim);
        g_cacheBytes -= v->bytes;
        g_cache.erase(v);
    }
    return rows;
}

qint64 rowCacheBytes() {
    QMutexLocker lock(&g_cacheMutex);
    return g_cacheBytes;
}

void clearRowCache() {
    QMutexLocker lock(&g_cacheMutex);
    g_cache.clear();
    g_lru.clear();
    g_cacheBytes = 0;
}

}  // namespace trace
