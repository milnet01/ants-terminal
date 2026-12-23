#include "mcpquerymatch.h"
#include "regexharden.h"   // ANTS-6641 — QueryMatcher's Regex mode
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>

#include <algorithm>

namespace mcp {

bool bulletMatchesQuery(const QJsonObject &bullet, const QString &needle,
                        QueryMode mode) {
    return QueryMatcher(needle, mode).matchesBullet(bullet);
}

bool textMatchesQuery(const QString &hayRaw, const QString &needle,
                      QueryMode mode) {
    return QueryMatcher(needle, mode).matches(hayRaw);
}

QStringList QueryMatcher::bulletFields(bool headlineOnly) {
    QStringList f{QStringLiteral("id (when it contains a space)"),
                  QStringLiteral("headline"), QStringLiteral("headline_full")};
    if (!headlineOnly) f << QStringLiteral("body");
    return f;
}

bool QueryMatcher::matchesBullet(const QJsonObject &bullet,
                                 bool headlineOnly) const {
    // headline + headline_full + body — the text surfaces the list emits;
    // headlineOnly (ANTS-7297) leaves the body out.
    // headline_full is present only when a long headline was capped; absent
    // keys stringify to "" and drop out harmlessly. body is present at the
    // pre-pagination filter point (rcStripBodyFields runs post-slice), so
    // the match works even when include_body is false.
    //
    // ANTS-5257 — `id` too, but only when it contains whitespace. On a
    // github-task-list roadmap the bold title is parsed into `id`, so a bullet
    // could not be found by its own title. A real id never contains a space,
    // and searching one would make `query:"ants"` match every ANTS-NNNN item.
    const QString id = bullet.value(QStringLiteral("id")).toString();
    const bool idIsTitle =
        std::any_of(id.cbegin(), id.cend(), [](QChar c) { return c.isSpace(); });
    return matches(
        (idIsTitle ? id + QChar('\n') : QString()) +
        bullet.value(QStringLiteral("headline")).toString() + QChar('\n') +
        bullet.value(QStringLiteral("headline_full")).toString() +
        (headlineOnly ? QString()
                      : QChar('\n') +
                            bullet.value(QStringLiteral("body")).toString()));
}

bool QueryMatcher::matches(const QString &hayRaw) const {
    const QString hay = hayRaw.toLower();
    if (m_mode == QueryMode::Substring) return hay.contains(m_needleLower);
    // An invalid pattern matches NOTHING rather than everything: a typo that
    // returned every bullet would read as "the roadmap is entirely about X",
    // which is the more expensive wrong answer. The caller-facing refusal for
    // a malformed pattern is the verb's job, not this predicate's.
    if (!m_re.isValid()) return false;
    return m_re.match(hay).hasMatch();
}

// ANTS-5104 — the needle is lowercased and the pattern compiled HERE, once,
// rather than once per bullet: roadmap_query filters every bullet with the
// same query, and a caller's regex was recompiled for each of them.
QueryMatcher::QueryMatcher(const QString &needle, QueryMode mode)
    : m_mode(mode), m_needleLower(needle.toLower()) {
    if (mode == QueryMode::Substring) return;

    // ANTS-4367 — the two narrowing modes. Both are case-insensitive, like
    // the default: what they narrow is the BOUNDARY (or the pattern), never
    // the casing, and a caller reaching for whole_word to find "CI" still
    // wants the bullet that writes it "ci".
    //
    // A hyphenated occurrence (`CI-parity`) matches under WholeWord, because
    // `-` is a word boundary. That is correct and is the one case where the
    // rule looks wrong at a glance — the noise this exists to remove is
    // "decision" / "efficiency" / "precision" / "facing", where the term sits
    // INSIDE a word.
    // ANTS-6641 — a caller's own pattern takes PCRE2's match-step limit, so a
    // backtracking pattern aborts as a miss instead of hanging the verb.
    const QString pattern =
        (mode == QueryMode::WholeWord)
            // Not \b, which asks for a word character at each end of the
            // term: "C++" and "--flag" have none there.
            ? QStringLiteral("(?<!\\w)") + QRegularExpression::escape(needle) +
                  QStringLiteral("(?!\\w)")
            : ants::regex::hardenUserRegex(needle);
    m_re = QRegularExpression(pattern,
                              QRegularExpression::CaseInsensitiveOption);
    m_re.optimize();
}

}  // namespace mcp
