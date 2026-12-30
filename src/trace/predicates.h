// ANTS-5792 — the predicates of a tree-sitter query, such as
// (#any-of? @kind "def" "defp"). The C runtime parses them and leaves applying
// them to its host, which is this class.
// Contract: docs/specs/ANTS-5734-trace-verb.md § 2.4.

#pragma once

#include <QByteArray>
#include <QList>
#include <QString>

#include <tree_sitter/api.h>

#include <vector>

namespace trace {

class Predicates {
public:
    explicit Predicates(const TSQuery *query);

    // The first predicate that cannot be applied, such as "#match?". Empty when
    // every one can. A directive (#set!, #strip!) only annotates, so it is none.
    const QString &unsupported() const { return m_unsupported; }

    // True when every predicate of the match's pattern holds. A capture the
    // match does not have passes its predicate.
    bool hold(const TSQueryMatch &match, const QByteArray &text) const;

private:
    struct Test {
        uint32_t capture = 0;
        QList<QByteArray> words;
        bool negated = false;
    };
    std::vector<std::vector<Test>> m_tests;   // by pattern index
    QString m_unsupported;
};

}  // namespace trace
