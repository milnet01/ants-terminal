// How roadmap_query matches its search words against an item's text.

#pragma once

#include <QRegularExpression>
#include <QString>
#include <QStringList>

class QJsonObject;

// roadmap_query's text matcher: how `query` and the section and body filters
// match a haystack. Pure (Qt6::Core only). Split from mcpprojection.h, which
// holds the reply-shaping helpers (ANTS-7431).
namespace mcp {

// ANTS-4367 — how `query` is matched. Substring is the default and the
// historical behaviour; the other two exist because a short query had NO
// narrowing knob at all, and the damage from that is reordering rather than
// padding — genuine hits get pushed off page one by substring noise while
// `truncated:true` gives no clue the answer is in the tail.
enum class QueryMode { Substring, WholeWord, Regex };

// ANTS-4610 — the needle-against-haystack half, lifted out of
// bulletMatchesQuery so mode:section_index can narrow by section name using
// the SAME matcher rather than a second one that would drift from it. `hay`
// is whatever text surface the caller is filtering; the mode semantics
// (case-insensitivity, the word boundary, fail-closed on a bad pattern) are
// identical wherever it is called.
bool textMatchesQuery(const QString &hay, const QString &needle,
                      QueryMode mode = QueryMode::Substring);

// ANTS-3391 — true when the roadmap bullet object `bullet` matches `needle`
// on one of the fields QueryMatcher::bulletFields() lists (mcpquerymatch.cpp).
// Powers the roadmap_query `query` keyword filter. Pure (mirrors undeclaredArgs)
// so the cmdRoadmapQuery list path and the feature test share one matcher.
// Empty needle → true (an empty substring is contained in everything; the
// caller gates on non-empty so the filter is a no-op, not a match-all-then-drop).
bool bulletMatchesQuery(const QJsonObject &bullet, const QString &needle,
                        QueryMode mode = QueryMode::Substring);

// ANTS-5104 — a query compiled once: the lowercased needle and, for the two
// narrowing modes, the pattern. roadmap_query filters every bullet with one
// query, and the two functions above rebuilt it per call; they remain as
// one-shot wrappers over this.
class QueryMatcher {
public:
    QueryMatcher(const QString &needle, QueryMode mode);
    bool matches(const QString &hay) const;
    // ANTS-7297 — headlineOnly leaves the body out of the search.
    bool matchesBullet(const QJsonObject &bullet,
                       bool headlineOnly = false) const;
    // ANTS-5257 — the bullet keys matchesBullet() searches with the same
    // headlineOnly, echoed beside
    // `query` so a caller can see what a zero-hit search covered.
    static QStringList bulletFields(bool headlineOnly = false);

private:
    QueryMode          m_mode;
    QString            m_needleLower;
    QRegularExpression m_re;
};

}  // namespace mcp
