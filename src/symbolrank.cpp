#include "symbolrank.h"

#include <QFileInfo>
#include <algorithm>
#include <cmath>
#include <numeric>
#include <utility>

namespace SymbolRank {
namespace {

// Prefer distinctive public names over short, private or widely reused ones.
constexpr int kDistinctLength = 8, kMaxOwners = 5;
constexpr double kDistinct = 10, kPrivate = 0.5;
constexpr double kUnlinked = 0.1; // A spelling alone is weak evidence when imports are available.
constexpr double kDirectType = 2; // Prefer a named public type or namespace over incidental members.
constexpr double kMember = 0.5; // Inline methods often lack a qualifier in the outline.
// Bound work on cyclic graphs even when the rank is slow to settle.
constexpr double kDamping = 0.85, kTolerance = 1e-9;
constexpr int kIterations = 50;

double weight(const QString &name) {
    static const QSet<QString> keywords = [] {
        const auto words = QStringLiteral(
            "abstract alignas alignof and_eq bitand bitor assert async auto await bool break case catch "
            "char char8_t char16_t char32_t class co_await co_return co_yield concept const "
            "consteval constexpr constinit continue crate default delete "
            "double dynamic_cast elif else enum except explicit export extends extern false final "
            "finally float friend from function global goto impl implements import inline instanceof "
            "interface lambda long match module mutable namespace native not_eq noexcept nonlocal None "
            "null nullptr operator or_eq override package pass private protected public raise readonly "
            "register reinterpret_cast requires return self short signed sizeof static static_assert "
            "static_cast struct super switch template this thread_local throw throws trait true "
            "type typedef typename union unsigned using virtual void volatile where while with wchar_t xor_eq "
            "yield True False").split(' ');
        return QSet<QString>(words.begin(), words.end());
    }();
    if (name.size() < kMinLength || keywords.contains(name)) return 0;
    if (name.startsWith('_')) return kPrivate;
    if (name.size() >= kDistinctLength) {
        for (int i = 1; i < name.size(); ++i)
            if (name[i] == '_' || (name[i].isUpper() && name[i - 1].isLower()))
                return kDistinct;
    }
    return 1;
}

// Which languages can name each other's code. A guess across two of them is noise.
// Empty for a file with no ending, which may be any language.
QString family(const QString &path) {
    const QString suffix = QFileInfo(path).suffix().toLower();
    static const QSet<QString> c{"c", "cc", "cpp", "cxx", "h", "hh", "hpp", "hxx", "inl", "m", "mm"};
    static const QSet<QString> js{"js", "jsx", "mjs", "cjs", "ts", "tsx", "vue", "svelte"};
    static const QSet<QString> jvm{"java", "kt", "kts", "scala", "groovy"};
    return c.contains(suffix) ? "c" : js.contains(suffix) ? "js" : jvm.contains(suffix) ? "jvm" : suffix;
}

struct Owner {
    int file;
    QVector<int> definitions;
};

struct Edge {
    int file, definition;
    double weight;
};

} // namespace

Result rank(QVector<File> files, const QSet<QString> &changed) {
    Result result;
    const int n = files.size();
    if (!n) return result;
    std::sort(files.begin(), files.end(), [](const File &a, const File &b) {
        return a.path < b.path;
    });

    QHash<QString, QVector<Owner>> owners;
    QHash<QString, QVector<int>> modules;
    QStringList stems, families;
    QVector<double> restart(n);
    int seeds = 0;
    for (int i = 0; i < n; ++i) {
        const File &file = files.at(i);
        const QString leaf = file.path.section('/', -1);
        stems.append(leaf.left(leaf.lastIndexOf('.')));
        modules[stems.last()].append(i);
        families.append(family(file.path));
        const bool implementation = file.path.endsWith(".cpp") || file.path.endsWith(".cc")
                                    || file.path.endsWith(".cxx") || file.path.endsWith(".c");
        if (changed.contains(file.path)) {
            restart[i] = 1;
            ++seeds;
            result.omitted += file.symbols.size();
        }
        for (int j = 0; j < file.symbols.size(); ++j) {
            const auto &symbol = file.symbols[j];
            if (symbol.local || (implementation && symbol.signature.startsWith("static "))) continue;
            const QString name = identifier(symbol.name);
            auto &list = owners[name];
            if (list.isEmpty() || list.last().file != i) list.append(Owner{i, {}});
            list.last().definitions.append(j);
        }
    }
    result.seeds = seeds;
    for (double &r : restart) r = seeds ? r / seeds : 1.0 / n;

    QHash<QString, int> users;
    for (const File &file : std::as_const(files))
        for (auto it = file.uses.begin(); it != file.uses.end(); ++it)
            if (owners.contains(it.key())) ++users[it.key()];
    const double logFiles = std::log(n + 1.0);
    QVector<QVector<Edge>> edges(n);
    for (int i = 0; i < n; ++i) {
        const auto &uses = files.at(i).uses;
        const auto &imports = files.at(i).imports;
        auto linked = imports;
        for (const QString &stem : imports)
            for (int target : modules.value(stem)) linked.unite(files.at(target).imports);
        QStringList names;
        for (auto it = uses.begin(); it != uses.end(); ++it)
            if (owners.contains(it.key())) names.append(it.key());
        names.sort(); // Stable floating-point sums across hash seeds.
        double total = 0;
        for (const QString &name : names) {
            const auto list = owners.value(name);
            if (list.size() > kMaxOwners) continue;
            const double rarity = std::log((n + 1.0) / users.value(name)) / logFiles;
            const double w = weight(name) * std::sqrt(uses.value(name)) / list.size();
            if (w <= 0) continue;
            for (const Owner &owner : list) {
                if (owner.file == i) continue;
                const bool imported = linked.contains(stems.at(owner.file));
                const bool foreign = !families.at(owner.file).isEmpty() && !families.at(i).isEmpty()
                                     && families.at(owner.file) != families.at(i);
                if (!imported && foreign) continue;
                QVector<int> eligible;
                bool type = false;
                for (int j : owner.definitions) {
                    const auto &symbol = files.at(owner.file).symbols[j];
                    const auto &qualified = symbol.name;
                    if (!imported && qualified.contains("::")
                        && !uses.contains(qualified.section("::", -2, -2))) continue;
                    eligible.append(j);
                    type |= symbol.kind == "class" || symbol.kind == "namespace";
                }
                if (eligible.isEmpty()) continue;
                const double base = w * (type && imported && seeds && restart[i] > 0 ? kDirectType : 1);
                const double vote = base * rarity * (imported || imports.isEmpty() ? 1 : kUnlinked);
                for (int j : eligible) {
                    const auto &signature = files.at(owner.file).symbols[j].signature;
                    const bool member = !imported && (signature.contains(") const")
                                                       || signature.contains(") override"));
                    edges[i].append(Edge{owner.file, j, vote * (member ? kMember : 1) / eligible.size()});
                }
                total += base;
            }
        }
        for (Edge &edge : edges[i]) edge.weight /= total;
    }

    QVector<double> ranks = restart;
    for (int step = 0; step < kIterations; ++step) {
        QVector<double> next(n);
        // Restart with unused weight so a file with only guesses cannot pass on a full vote.
        double reset = 1;
        for (int i = 0; i < n; ++i) {
            const double share = ranks.at(i) * kDamping;
            for (const Edge &edge : edges[i]) {
                const double sent = share * edge.weight;
                next[edge.file] += sent;
                reset -= sent;
            }
        }
        double delta = 0;
        for (int i = 0; i < n; ++i) {
            next[i] += reset * restart[i];
            delta += std::abs(next[i] - ranks.at(i));
        }
        ranks.swap(next);
        if (delta < kTolerance) break;
    }

    QVector<QVector<double>> votes(n);
    for (int i = 0; i < n; ++i) votes[i].resize(files.at(i).symbols.size());
    for (int i = 0; i < n; ++i) {
        for (const Edge &edge : edges[i]) {
            votes[edge.file][edge.definition] += ranks[i] * edge.weight;
        }
    }
    for (int i = 0; i < n; ++i) {
        const File &file = files.at(i);
        if (changed.contains(file.path)) continue;
        const double total = std::accumulate(votes[i].begin(), votes[i].end(), 0.0);
        for (int j = 0; j < votes[i].size(); ++j)
            if (votes[i][j] > 0)
                result.symbols.append(Scored{file.path, file.symbols[j], ranks[i] * votes[i][j] / total});
    }
    std::stable_sort(result.symbols.begin(), result.symbols.end(), [](const Scored &a, const Scored &b) {
        if (a.score != b.score) return a.score > b.score;
        if (a.path != b.path) return a.path < b.path;
        return a.symbol.line < b.symbol.line;
    });
    return result;
}

} // namespace SymbolRank
