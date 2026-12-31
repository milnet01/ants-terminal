// Ranks the symbols nearest to the files being changed, for a short code map.

#pragma once

#include <QHash>
#include <QSet>
#include <QString>
#include <QVector>

namespace SymbolRank {

inline constexpr int kMinLength = 4;

// Match a method's spelling at a call site, keeping the qualified name for display.
inline QString identifier(const QString &name) {
    return name.section("::", -1).section('.', -1);
}

struct Symbol {
    QString name;
    QString kind{};
    int line = 0;
    QString signature{};
    bool local = false; // Count in the outline but never as a cross-file target.
};

struct File {
    QString path;
    QVector<Symbol> symbols;
    QHash<QString, int> uses{};
    QSet<QString> imports{}; // Module or header stems, including unresolved imports.
};

struct Scored {
    QString path;
    Symbol symbol;
    double score;
};

struct Result {
    QVector<Scored> symbols;
    int omitted = 0;
    int seeds = 0;   // changed files found among `files`; none ranks the whole project
};

// Rank cross-file definitions, omitting symbols in the restart set.
Result rank(QVector<File> files, const QSet<QString> &changed);

} // namespace SymbolRank
