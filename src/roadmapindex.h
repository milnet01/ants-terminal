// ANTS-1287: heading-index engine for ROADMAP.md slice queries.
// Pure (Qt6::Core-only); lives in ants_roadmapparse_lib. See
// docs/specs/ANTS-1287-roadmap-query-indexed-parser-cache.md.

#pragma once

#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

#include <algorithm>
#include <climits>

namespace RoadmapIndex {

struct Section {
    QString slug;
    QString headingText;
    int level     = 0;   // 2 for `##`, 3 for `###`
    int lineStart = -1;  // 0-indexed line of the heading itself
    int lineEnd   = -1;  // 0-indexed, exclusive end of the section
};

// Walk every line of `markdown`; emit one Section per `##` / `###`
// heading. H1 and H4 are not indexed (INV-3 — parity with parseBullets,
// which only tracks H2/H3 in currentSectionSlug). lineEnd[i] is the
// first subsequent heading line with level <= level[i], or
// total_lines for the last section.
QVector<Section> buildIndex(const QString &markdown);

// Linear lookup by slug. Returns nullptr if no match.
const Section *findBySlug(const QVector<Section> &index, const QString &slug);

// ANTS-5315 — a roadmap grouped by release names each release in its section
// title (`0.10.0 — Theme`, or a patch stream `0.4.x`). versionOfTitle returns
// that leading `major.minor.(patch|x)` without a `v`, or empty when the title
// names none. findByVersion returns the section whose title carries exactly
// `version` (a leading `v` tolerated), or nullptr.
QString versionOfTitle(const QString &title);
const Section *findByVersion(const QVector<Section> &index, const QString &version);

// Returns the substring covering lines [section.lineStart,
// section.lineEnd), joined with '\n'. First line is the heading.
QString sliceSection(const QString &markdown, const Section &section);

// ANTS-7349 — the char offset at which each line of `markdown` starts. A
// caller slicing many sections of one document computes this once and passes
// it to the overload below, so each slice is one mid() instead of a scan from
// the top. The result equals sliceSection(markdown, section). `lastLine`
// stops the walk once that line's start is known.
QVector<int> lineStarts(const QString &markdown, int lastLine = INT_MAX);
QString sliceSection(const QString &markdown, const QVector<int> &starts,
                     const Section &section);

// ANTS-4819 — the slugs a `section=` read must cover: this section's own,
// plus every section nested inside it. Nesting is [lineStart, lineEnd]
// containment, the same relation `rollupCounts` below walks, so a caller
// that reads a section and a caller that reads the index agree by
// construction rather than by two rules that happen to coincide.
//
// The markdown backend never needed it: `sliceSection` returns the whole
// span, so a parent's slice already carries its children's bullets. The
// store backend holds records keyed on one slug each, and filtering on the
// section's own slug answered nothing for every parent heading while
// `section_index`, rolling those same children up, promised their bullets.
QStringList descendantSlugs(const QVector<Section> &index,
                            const Section &section);

// Canonical home for the slug helpers — moved out of
// roadmapdialog.cpp so the index and parseBullets share a single
// implementation (INV-4).
int     headingLevel(const QString &raw, QString *text = nullptr);
QString slugifyHeading(const QString &heading);
QString uniqueSlug(QSet<QString> &seen, const QString &heading);
// INV-3 — the heading levels that open a section: H2 and H3. Every walk that
// slugs sections in document order asks this, so they number them alike.
inline bool isSectionLevel(int level) { return level == 2 || level == 3; }

// ANTS-7417 (F164) — the one document-order section walk. It skips a line in
// a comment or fence (quotedLineMask) and slugs each H2/H3 with uniqueSlug,
// so buildIndex, both bullet parsers and the dialog name sections alike.
// Step the lines in order; a line not stepped is not seen.
class SectionWalk {
public:
    explicit SectionWalk(const QStringList &lines);
    // Line i's heading level (0 when it is no heading), or -1 when it is
    // quoted. A section-level heading becomes the current section.
    int step(int i);
    // The current section, empty with level 0 before the first.
    const QString &heading() const { return m_heading; }
    const QString &slug() const { return m_slug; }
    int level() const { return m_level; }

private:
    const QStringList &m_lines;
    QVector<bool> m_quoted;
    QSet<QString> m_seen;
    QString m_heading, m_slug;
    int m_level = 0;
};

// ANTS-7010 — the first line after the top-level bullet at `bulletLine`:
// its indented continuation lines, and a blank line only when an indented
// line follows it. RoadmapParse's body rule, without building the body.
int bulletBlockEnd(const QStringList &lines, int bulletLine);

// ANTS-7023 — MarkdownScan::fenceMask, except that a fence opened in a
// top-level bullet's body (bulletBlockEnd) closes where that bullet ends, as
// a fenced block closes with its list item in CommonMark. So one item's
// unclosed fence cannot take every later section and item out of the
// roadmap. `blockStarts`, when given, receives each fenced block's first
// line, 0-based; two blocks may touch, so the mask alone cannot say where
// one ends. MarkdownScan's mask is shared with the doc tools and keeps its
// own rule.
QVector<bool> bulletScopedFenceMask(const QStringList &lines,
                                    QVector<int> *blockStarts = nullptr);

// ANTS-7010 — one bool per line, true inside an HTML comment: a line whose
// trimmed text starts with `<!--`, through the line holding `-->`. A line in
// a bullet's body never opens one, so a comment there stays in the body,
// and one never closed masks nothing. ANTS-7023 — nor does a line in
// `fenced` (bulletScopedFenceMask of the same lines): a `<!--` in a code
// sample is sample text.
QVector<bool> commentMask(const QStringList &lines, const QVector<bool> &fenced);

// ANTS-7023 — one bool per line, true on a fenced line (bulletScopedFenceMask)
// or a commented one (commentMask). Such a line is neither a heading nor a
// bullet. Every walk that slugs sections or reads bullets asks this, and the
// migrator ORs the same two masks, so they all skip the same lines.
QVector<bool> quotedLineMask(const QStringList &lines);

// ANTS-1688 — shared canonical-ID predicate. True iff the whole of `id`
// matches RoadmapParse::idTokenPattern() (e.g. ANTS-1688, VEST-0042,
// 3D_E-0042, DEMO-S0001) — the id shapes roadmap_log allocates. Synthetic content-hash
// nonces (10-char base36 like `35ra39wbn1`), Obsidian `^anchor`
// tokens, and legacy hyphen-less bold IDs (`Sh4`) are NOT canonical.
// The duplicate-ID detector keys on this so anchors/hashes can't
// masquerade as ID collisions (ANTS-1784 single-source ID-token regex).
bool    isCanonicalId(const QString &id);

// ANTS-1442 — per-section tally used by roadmap_query's section_index
// mode. Same shape as the `{active,shipped,total}` triplet the verb
// emits.
//
// ANTS-1622 — `*WithId` parallels mirror the default bullets[] filter
// predicate: a bullet whose `id` is empty (narrator prose, rollup, or
// legacy GFM-task-list line without an [PROJ-NNNN] token) doesn't
// contribute. Section_index emits both shapes side-by-side so callers
// reading `active_count` AND `active_count_id_only` see at-a-glance
// when a section's actionable bullets would survive the default
// bullets[] predicate vs when they wouldn't (the legacy-format
// disagreement case the bug report hit).
struct SectionCounts {
    int active        = 0;
    int shipped       = 0;
    int total         = 0;
    int activeWithId  = 0;
    int shippedWithId = 0;
    int totalWithId   = 0;

    // ANTS-1693 — field-wise accumulate so the generic `rollupCounts`
    // tree-walk (below) can bubble a child section's tally into its
    // ancestors without a bespoke `addInto`.
    SectionCounts &operator+=(const SectionCounts &o) {
        active        += o.active;
        shipped       += o.shipped;
        total         += o.total;
        activeWithId  += o.activeWithId;
        shippedWithId += o.shippedWithId;
        totalWithId   += o.totalWithId;
        return *this;
    }
};

// ANTS-1442 — given direct per-slug tallies (bullets keyed by their
// immediate containing heading slug) and the section index, return a
// tally per slug where each entry sums self + descendant sections.
// `direct` carries only sections whose immediate bullets contributed
// at least one count; the returned hash includes every section in
// `index` (level-2 parents pick up their level-3 children even when
// the level-2 heading has no direct bullets). Pure / Qt-Core-only.
// ANTS-1813 — implemented as a single linear stack pass over the
// section list (ANTS-1783), NOT the original O(n²) all-pairs
// containment scan; the header previously mis-described the cost.
//
// ANTS-1693 — generic over the count shape. The tree-walk (the
// load-bearing part) is identical whatever the tally struct; only the
// per-field sum differs, so `Counts` need only supply
// `Counts &operator+=(const Counts &)`. roadmap_query passes
// RoadmapIndex::SectionCounts; RoadmapDialog passes its own
// per-lifecycle chip tally — one algorithm, so the dialog's parent
// chips can no longer drift from the MCP's rollup.
template <class Counts>
QHash<QString, Counts> rollupCounts(
    const QVector<Section> &index,
    const QHash<QString, Counts> &direct) {
    QHash<QString, Counts> out;
    out.reserve(index.size());

    // Sections form a tree by [lineStart, lineEnd] containment; walking
    // them in lineStart order with a stack of open ancestors lets each
    // section's direct counts bubble up to every ancestor in amortised
    // O(1). A copy is sorted first so we don't depend on buildIndex's
    // emission order.
    QVector<const Section *> ordered;
    ordered.reserve(index.size());
    for (const auto &s : index) ordered.append(&s);
    std::sort(ordered.begin(), ordered.end(),
              [](const Section *a, const Section *b) {
                  if (a->lineStart != b->lineStart)
                      return a->lineStart < b->lineStart;
                  // Wider span first on a tie so a parent is pushed
                  // before a same-start child.
                  return a->lineEnd > b->lineEnd;
              });

    struct Frame { const Section *sec{}; Counts agg{}; };
    QVector<Frame> stack;
    auto closeFrame = [&](const Frame &f) {
        out.insert(f.sec->slug, f.agg);
        if (!stack.isEmpty()) stack.last().agg += f.agg;
    };

    for (const Section *s : ordered) {
        // Pop ancestors that end at or before this section begins —
        // their subtree is complete. lineEnd is EXCLUSIVE, so a sibling
        // whose lineStart equals the previous section's lineEnd (e.g.
        // [10,50) then [50,100)) is NOT nested: pop on `<=`, not `<`.
        while (!stack.isEmpty() &&
               stack.last().sec->lineEnd <= s->lineStart) {
            closeFrame(stack.takeLast());
        }
        // Seed with the section's own direct counts (covers "self").
        Counts seed{};
        const auto it = direct.constFind(s->slug);
        if (it != direct.cend()) seed = it.value();
        stack.append(Frame{s, seed});
    }
    while (!stack.isEmpty()) closeFrame(stack.takeLast());
    return out;
}

}  // namespace RoadmapIndex
