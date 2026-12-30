// ANTS-5734 ship 2 — see depth.h.

#include "trace/depth.h"

#include "trace/languages.h"

#include <QHash>

#include <algorithm>
#include <utility>

namespace trace {

namespace {

DefSite siteOf(const DefRow &d, const QString &rel, const QString &lang) {
    return {d.name, d.kind, rel, lang, d.line, d.node.start, d.isDeclaration};
}

QSet<QByteArray> asBytes(const QSet<QString> &names) {
    QSet<QByteArray> out;
    for (const QString &n : names) out.insert(n.toUtf8());
    return out;
}

// The walk itself. Each round takes the names whose callers are wanted (`m_up`)
// and the callees one level found (`m_level`), reads the files once for both,
// and leaves the next round's. A caller's own callers are looked for in its
// language family: another language's function of that name is another one.
class DepthWalk {
public:
    DepthWalk(DepthStart start, const FilePass &pass)
        : m_start(std::move(start)), m_pass(pass), m_callerRows(m_start.callerRows),
          m_level(std::move(m_start.callees)) {
        climbTo(m_start.callerNames);
        for (const CalleeHit &c : std::as_const(m_level)) m_entered.insert(keyOf(c.caller));
    }

    DepthStops run() {
        for (int depth = 1; depth <= m_start.depth; ++depth) {
            const bool deeper = depth < m_start.depth;
            if (!deeper) m_up.clear();
            if (!m_up.isEmpty() && m_callerRows >= kDepthRows) {
                m_stops.callers = depth;
                m_up.clear();
            }
            if (m_up.isEmpty() && m_level.isEmpty()) break;
            readFiles(depth, deeper);
            resolveLevel(depth, deeper);
        }
        return m_stops;
    }

private:
    // A definition of a called name, with what it calls in turn.
    struct FoundDef {
        DefSite site;
        QVector<CalleeHit> callees;
    };
    // The definitions a call from one language means.
    struct Meant {
        QVector<DefSite> first;
        qsizetype total = 0;
    };

    static QString keyOf(const DefSite &s) {
        return s.file + QLatin1Char(':') + QString::number(s.start);
    }

    // One pass: the calls to `m_up`'s names, and the definitions of the level's
    // names not looked for before.
    void readFiles(int depth, bool deeper) {
        QSet<QString> unresolved;
        for (const CalleeHit &c : std::as_const(m_level))
            if (!m_defs.contains(c.name)) unresolved.insert(c.name);
        for (const QString &n : std::as_const(unresolved)) m_defs.insert(n, {});
        if (m_up.isEmpty() && unresolved.isEmpty()) return;

        QSet<QString> names = unresolved;
        for (const QSet<QString> &up : std::as_const(m_up)) names |= up;
        NamesByFamily nextUp;
        m_pass(asBytes(names), [&](const WalkedFile &f) {
            addCallers(f, depth + 1, &nextUp);
            for (const DefRow &d : f.rows.defs)
                if (unresolved.contains(d.name))
                    m_defs[d.name].append({siteOf(d, f.rel, f.lang),
                                           deeper && !d.isDeclaration ? calleesOf(d, f.rows, f.rel, f.lang)
                                                                      : QVector<CalleeHit>()});
        });
        climbTo(nextUp);
    }

    // Makes `found` the next names to look for the callers of, each once.
    void climbTo(const NamesByFamily &found) {
        m_up.clear();
        for (auto it = found.cbegin(); it != found.cend(); ++it) {
            QSet<QString> &climbed = m_climbed[it.key()];
            climbed.insert(m_start.symbol);
            const QSet<QString> fresh = it.value() - climbed;
            climbed |= fresh;
            if (!fresh.isEmpty()) m_up.insert(it.key(), fresh);
        }
    }

    void addCallers(const WalkedFile &f, int depth, NamesByFamily *nextUp) {
        const QString family = langFamily(f.lang);
        const QSet<QString> wanted = m_up.value(family);
        if (wanted.isEmpty()) return;
        for (const CallRow &c : f.rows.calls) {
            if (!wanted.contains(c.name)) continue;
            CallerHit hit{std::nullopt, c.name, f.rel, f.lang, f.lineText(c.line), c.line, c.column, depth};
            if (const DefRow *d = f.rows.enclosing(c.nameRange.start)) {
                hit.caller = siteOf(*d, f.rel, f.lang);
                (*nextUp)[family].insert(d->name);
            }
            ++m_callerRows;
            m_start.onCaller(hit);
        }
    }

    // Sends the level's callees out with their definitions, and makes the next
    // level of what those definitions call.
    void resolveLevel(int depth, bool deeper) {
        const bool full = m_calleeRows + m_level.size() >= kDepthRows;
        QVector<CalleeHit> next;
        for (CalleeHit &c : m_level) {
            const std::pair<QString, QString> meantKey{c.name, langFamily(c.caller.lang)};
            auto meant = m_meant.find(meantKey);
            if (meant == m_meant.end()) {
                meant = m_meant.insert(meantKey, {});
                for (FoundDef *d : meantBy(m_defs[c.name], meantKey.second)) {
                    if (++meant->total <= kMaxCalleeDefinitions) meant->first.append(d->site);
                    if (!deeper || d->callees.isEmpty() || m_entered.contains(keyOf(d->site))) continue;
                    if (full) {
                        m_stops.callees = depth;
                        continue;
                    }
                    m_entered.insert(keyOf(d->site));
                    next += std::exchange(d->callees, {});
                }
            }
            c.depth = depth;
            c.definitions = meant->first;
            c.definitionsTotal = meant->total;
            m_start.onCallee(c);
        }
        m_calleeRows += m_level.size();
        m_level = std::move(next);
    }

    // Those in the caller's language family before any other, and those with a
    // body before bare declarations.
    static QVector<FoundDef *> meantBy(QVector<FoundDef> &defs, const QString &family) {
        QVector<FoundDef *> out;
        for (FoundDef &d : defs) out.append(&d);
        const auto prefer = [&out](const auto &wanted) {
            if (std::any_of(out.cbegin(), out.cend(), wanted))
                out.removeIf([&wanted](const FoundDef *d) { return !wanted(d); });
        };
        prefer([&family](const FoundDef *d) { return langFamily(d->site.lang) == family; });
        prefer([](const FoundDef *d) { return !d->site.isDeclaration; });
        return out;
    }

    DepthStart m_start;
    const FilePass &m_pass;
    NamesByFamily m_climbed;   // names whose callers were, or are being, looked for
    NamesByFamily m_up;        // names whose callers come next
    qint64 m_callerRows;
    QVector<CalleeHit> m_level;
    qint64 m_calleeRows = 0;
    QSet<QString> m_entered;   // definitions whose calls are listed
    QHash<QString, QVector<FoundDef>> m_defs;            // by name, once looked for
    QHash<std::pair<QString, QString>, Meant> m_meant;   // by name and caller's family
    DepthStops m_stops;
};

}  // namespace

QVector<CalleeHit> calleesOf(const DefRow &def, const FileRows &rows, const QString &rel,
                             const QString &lang) {
    QVector<CalleeHit> out;
    QHash<QString, qsizetype> at;
    for (const CallRow &c : rows.calls) {
        if (!def.node.contains(c.nameRange.start)) continue;
        const auto known = at.constFind(c.name);
        if (known != at.constEnd()) {
            ++out[*known].calls;
            continue;
        }
        at.insert(c.name, out.size());
        CalleeHit hit;
        hit.caller = siteOf(def, rel, lang);
        hit.name = c.name;
        hit.line = c.line;
        hit.column = c.column;
        hit.calls = 1;
        out.append(hit);
    }
    return out;
}

bool holdsAnyWord(const QByteArray &text, const QSet<QByteArray> &names) {
    const auto isWord = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    };
    QSet<QByteArray> words;
    for (const QByteArray &n : names) {
        if (std::all_of(n.cbegin(), n.cend(), isWord)) words.insert(n);
        else if (text.contains(n)) return true;
    }
    const char *const data = text.constData();
    const qsizetype size = text.size();
    for (qsizetype i = 0; i < size;) {
        if (!isWord(data[i])) {
            ++i;
            continue;
        }
        const qsizetype begin = i;
        while (i < size && isWord(data[i])) ++i;
        if (words.contains(QByteArray::fromRawData(data + begin, i - begin))) return true;
    }
    return false;
}

DepthStops walkDepth(DepthStart start, const FilePass &pass) {
    return DepthWalk(std::move(start), pass).run();
}

}  // namespace trace
