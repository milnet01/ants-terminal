// ANTS-5792 — see predicates.h.

#include "trace/predicates.h"

#include <utility>

namespace trace {

Predicates::Predicates(const TSQuery *query) : m_tests(ts_query_pattern_count(query)) {
    const auto string = [query](uint32_t id) {
        uint32_t len = 0;
        const char *s = ts_query_string_value_for_id(query, id, &len);
        return QByteArray(s, qsizetype(len));
    };
    for (uint32_t pattern = 0; pattern < m_tests.size(); ++pattern) {
        uint32_t count = 0;
        const TSQueryPredicateStep *steps = ts_query_predicates_for_pattern(query, pattern, &count);
        // Each predicate is its name, its arguments and a Done step.
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t first = i;
            while (steps[i].type != TSQueryPredicateStepTypeDone) ++i;
            const QByteArray name = string(steps[first].value_id);
            if (name.endsWith('!')) continue;
            const bool one = name == "eq?" || name == "not-eq?";
            const bool several = name == "any-of?" || name == "not-any-of?";
            Test test;
            test.negated = name.startsWith("not-");
            bool usable = (one ? i - first == 3 : several && i - first >= 3)
                          && steps[first + 1].type == TSQueryPredicateStepTypeCapture;
            for (uint32_t a = first + 2; usable && a < i; ++a) {
                usable = steps[a].type == TSQueryPredicateStepTypeString;
                if (usable) test.words << string(steps[a].value_id);
            }
            if (usable) {
                test.capture = steps[first + 1].value_id;
                m_tests[pattern].push_back(std::move(test));
            } else if (m_unsupported.isEmpty()) {
                m_unsupported = QLatin1Char('#') + QString::fromUtf8(name);
            }
        }
    }
}

bool Predicates::hold(const TSQueryMatch &match, const QByteArray &text) const {
    for (const Test &test : m_tests[match.pattern_index]) {
        for (uint16_t i = 0; i < match.capture_count; ++i) {
            if (match.captures[i].index != test.capture) continue;
            const uint32_t start = ts_node_start_byte(match.captures[i].node);
            const QByteArray word = text.mid(start, ts_node_end_byte(match.captures[i].node) - start);
            if (test.words.contains(word) == test.negated) return false;
        }
    }
    return true;
}

}  // namespace trace
