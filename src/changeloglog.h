// ANTS-1548: pure helpers for the changelog_log MCP tool — render a
// Keep-a-Changelog entry and splice it under `## [Unreleased]` in a
// CHANGELOG.md body. Qt6::Core-only; lives in ants_core_lib so the
// remotecontrol handler and the feature test share one implementation.
// Contract: tests/features/changelog_log_writer/spec.md (no docs/specs
// file was written for ANTS-1548).

#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

namespace ChangelogLog {

// Maps a roadmap `Kind:` value onto one of the canonical categories
// (canonicalCategories below), so a caller can cite a bullet by id
// without restating the category.
QString kindToCategory(const QString &kind);

// ANTS-5673 — false when an entry citing a roadmap item must NOT inherit its
// Layman line as the body: under Fixed, for a fix-kind item, that line
// describes the defect, so the entry would say the bug is live.
bool inheritsLaymanBody(const QString &category, const QString &kind);

// True iff `category` is one of the six canonical categories, spelled exactly.
// A caller's `category` argument is checked with this.
bool isValidCategory(const QString &category);

// The canonical spelling of a `### ` heading's category name, matched in any
// case (`fixed` → `Fixed`), or "" for none. The writer orders and merges
// headings by it and changelog_query files bullets by it, so both read
// `### fixed` as `### Fixed` (ANTS-6145, ANTS-6588).
QString canonicalCategory(const QString &name);

// The six canonical Keep-a-Changelog categories, in spec order
// (Added/Changed/Deprecated/Removed/Fixed/Security). Exposed publicly
// (ANTS-3533) so changelog_query can emit the `accepted[]` list in a
// `bad_category` refusal; previously a file-private helper.
const QStringList &canonicalCategories();

// ANTS-7292 — the separator a `## [version] <sep> date` heading may put
// before its date: an em dash, an en dash, a hyphen or a colon. changelog_query
// strips it from the date; closeUnreleased copies the file's dash.
bool isReleaseDateSeparator(QChar c);

// ANTS-7292 — true when a `### ` heading's text is a dated topic: a date,
// alone or followed by whitespace. QDate parses it, so `2026-13-45 Fixed` is
// not one. The writer and changelog_query both decide "dated topic" with this.
bool isDatedTopic(const QString &name);

// The category a dated topic names with the word after its date
// (`<YYYY-MM-DD> <Category> — <headline>`, the form op:"add_subsection"
// writes), in its canonical spelling; "" when it names none or is no topic.
QString datedTopicCategory(const QString &name);

// Render a single Keep-a-Changelog bullet block:
//   - **<summary>** (<id>)
//     <body line 1>
//     <body line 2>
// `summary` is bold; the trailing `(<id>)` is appended only when `id`
// is non-empty. `body` (optional, may be multi-line) is indented two
// spaces per line; blank source lines stay blank. No trailing newline.
QString formatBullet(const QString &summary, const QString &body,
                     const QString &id);

// ANTS-6800 — how the bullets already in a block are written. The default is
// formatBullet()'s own: bold, one line, a blank line after each.
struct BulletStyle {
    bool bold           = true;   // `- **summary** (id)`
    bool idBeforePeriod = false;  // plain: `- summary (id).`
    int  wrap           = 0;      // plain: wrap at this column; 0 = one line
    bool blankAfter     = true;   // a blank line after each bullet
};

// The style of the bullets under `## [Unreleased]` > `### <category>`, or of
// any bullet in `[Unreleased]` when that block has none; the default when
// there are none at all.
BulletStyle unreleasedBulletStyle(const QString &markdown, const QString &category);

// formatBullet() in `style`. The default style gives formatBullet()'s output.
QString formatBullet(const QString &summary, const QString &body,
                     const QString &id, const BulletStyle &style);

// ANTS-4629 — why a caller-supplied `summary` must be refused, or empty when it
// is fine. formatBullet() wraps in `**` and appends the id unconditionally, so
// a summary already carrying either renders as an empty-strong followed by
// literal asterisks: a bullet that does not read as a heading, written with
// ok:true. Only for text the CALLER supplied — a summary this verb derives
// from a roadmap headline is its own and is never checked.
QString preRenderedSummaryReason(const QString &summary, const QString &id);

struct InsertResult {
    bool    ok = false;
    QString markdown;   // the new file body (valid iff ok)
    QString code;       // refusal code iff !ok
    QString error;      // human-readable message iff !ok
    int     line = -1;  // 1-based line the bullet was inserted at (iff ok)
    bool    created_category = false;  // a new ### heading was added
    // ANTS-2125 — non-blocking advisory: the Unreleased section already
    // interleaves non-heading prose (a stray footer/separator/paragraph)
    // between its `### <category>` blocks, so the insert — though placed
    // in canonical order — lands in a malformed section. `malformed_line`
    // is the 1-based line of the first offending prose line (iff
    // malformed_section). Detected on the pre-insert body; insertion
    // behaviour is unaffected.
    bool    malformed_section = false;
    int     malformed_line = -1;
};

// ANTS-4563 — ONE shape test for `## [Unreleased]`, shared by the flat insert
// and the dated-subsection insert. Two classifiers used to answer this one
// question in opposite directions, and a MIXED section fell between them:
// `firstFeatureGroupedTopicLine` is a PRESENCE test that returns -1 the moment
// any `### ` heading is a canonical category word, so it DECLASSIFIED a
// dated-led section with a legacy flat tail; the subsection guard is an ORDER
// test (ANTS-4562) that TOLERATES the same section. The flat insert therefore
// ran, found a category heading down in the tail, and appended there — measured
// on Vestige at ~10,900 lines below the newest entry, with ok:true. Order is
// the answer both need, so both now read it here.
struct UnreleasedShape {
    bool unreleasedFound  = false;
    int  flatCategoryLine = -1;  // 1-based first `### <Category>`, else -1
    int  datedTopicLine   = -1;  // 1-based first `### <YYYY-MM-DD> …`, else -1
    int  flatCount        = 0;
    int  datedCount       = 0;
    // A dated topic sits ABOVE the first flat heading: a dated section with a
    // legacy tail. An insert at the TOP lands among its own kind and provably
    // never touches the tail, which is why ANTS-4562 allows it there.
    bool datedLeads       = false;
    // Both kinds present, in either order.
    bool mixed            = false;
};

// A dated topic is one isDatedTopic() accepts.
UnreleasedShape classifyUnreleased(const QString &markdown);
UnreleasedShape classifyUnreleased(const QStringList &lines, int sectionStart,
                                   int sectionEnd);

// Insert `bulletBlock` (from formatBullet) at the TOP of `category`'s
// list within the `## [Unreleased]` section of `markdown`. Creates the
// `### <category>` heading in canonical order if it is absent. Refusals:
//   not_unreleased  — no `## [Unreleased]` heading
//   bad_category    — category not one of the six canonical values
//   feature_grouped_section — dated `### ` topics, with `**Bold**` runs or
//                     every heading dated (ANTS-4946)
//   mixed_section   — ANTS-4563: dated topics LEAD and a flat category tail
//                     sits below them. A flat insert here lands in that tail,
//                     which is the burial this refusal exists to stop. The
//                     verb layer routes op:\"add\" and each op:\"add_batch\"
//                     entry to insertUnreleasedSubsection instead (ANTS-5098),
//                     so a caller still gets a write — at the top. Refused
//                     HERE as well so no direct caller can bury an entry.
// `blankAfter` (ANTS-6800) puts a blank line after the new bullet.
InsertResult insertUnreleasedEntry(const QString &markdown,
                                   const QString &category,
                                   const QString &bulletBlock,
                                   bool blankAfter = true);

struct SubsectionResult {
    bool    ok = false;
    QString markdown;   // new body (valid iff ok)
    QString code;       // refusal code iff !ok
    QString error;      // human message iff !ok
    int     line = -1;  // 1-based line of the inserted `### ` heading (iff ok)
};

// ANTS-3584 — insert a DATED feature-grouped subsection at the TOP of the
// `## [Unreleased]` section (newest-first), for CHANGELOGs that group by dated
// topic (`### <date> <Category> — <headline>` + prose + bullets) rather than
// flat Keep-a-Changelog categories (the Vestige/3D_Engine house style). Opt-in:
// the flat-category `insertUnreleasedEntry` path is unchanged. Emits:
//   ### <date> <Category> — <headline>
//   <blank>
//   <body prose, flush-left, verbatim lines>   (omitted when body is blank)
//   <blank>
//   <bulletBlocks, one blank line between>      (omitted when none)
//   <blank>
// `bulletBlocks` are pre-rendered via formatBullet(). A missing blank spacer
// after `## [Unreleased]` is repaired so the heading never abuts the block.
// Refusals:
//   not_unreleased  — no `## [Unreleased]` heading
//   bad_category    — category not one of the six canonical values
//   flat_section    — a flat `### <category>` heading with no dated topic
//                     above it
// (date/headline emptiness is a verb-layer `missing_field` guard.)
SubsectionResult insertUnreleasedSubsection(const QString &markdown,
                                            const QString &date,
                                            const QString &category,
                                            const QString &headline,
                                            const QString &body,
                                            const QStringList &bulletBlocks);

// ANTS-4363 — CLOSE `## [Unreleased]` into a version block: rename it to
// `## [X.Y.Z] <dash> <date>`, with the dash the newest release heading uses
// (" - " when none has one), and open a fresh empty `## [Unreleased]` above. This
// is the one changelog edit every release makes, and the only one the verb
// did not own — so a file the verb otherwise writes had its version headings
// typed by hand, at the highest-stakes moment. A project whose release
// workflow greps `^## \[<version>\]` to extract release notes publishes an
// EMPTY body when that heading is a character out.
//
// `released_body` is the closed section's content, because a caller wants it
// as release notes immediately after.
struct ReleaseResult {
    bool    ok = false;
    QString markdown;        // new body (valid iff ok)
    QString code;            // refusal code iff !ok
    QString error;           // human message iff !ok
    QString heading;         // the heading written (iff ok)
    QString released_body;   // the closed section's content (iff ok)
    // ANTS-4833 — the date actually stamped, resolved. The caller cannot
    // compute it: omitted, `date` defaults to the server's today, and the
    // heading date is what a release-notes grep keys on. Previewing every
    // field except that one is the wrong half.
    QString date;            // the resolved heading date (iff ok)
    int     line = -1;       // 1-based line of the new version heading
    // ANTS-5484 — a dated close found that day's section already present and
    // merged into it rather than writing a second heading.
    bool    merged = false;
};

// Refuses `nothing_to_release` on an empty `[Unreleased]` (a version block
// with no entries is worse than no release) and `version_exists` when the
// version already has a heading — re-cutting one silently would produce two
// blocks the notes-extraction grep cannot choose between. `date` empty ⟹
// today, matching the sibling ops.
//
// ANTS-5522 — a non-blank `theme` is written as the section's `**Theme:**`
// line, under the heading, and leads `released_body`. Two lines, or a section
// that already has a Theme line, refuses bad_args.
ReleaseResult closeUnreleased(const QString &markdown,
                              const QString &version,
                              const QString &date = QString(),
                              const QString &theme = QString());

// ANTS-5484 — the versionless form (changelog-format.md § 4.1): close
// [Unreleased] under `## <date>`. When that day's section already exists, a
// second close merges into it `###` block by block, new bullets first and
// categories in § 4.2's order, instead of refusing. `date` empty ⟹ today;
// anything but YYYY-MM-DD refuses bad_args, since the date IS the heading.
// A merge refuses `merge_unsupported` when [Unreleased] holds anything but
// canonical category blocks, which it could not place.
ReleaseResult closeUnreleasedDated(const QString &markdown,
                                   const QString &date = QString());

// ANTS-3495 — op:normalize. Reorder the `### <category>` blocks inside
// `## [Unreleased]` into canonical Keep-a-Changelog order (Added/Changed/
// Deprecated/Removed/Fixed/Security). Non-destructive: each block's body
// (its bullets and any interleaved prose) moves with its heading. A
// duplicate or non-canonical `### ` heading keeps its relative position
// (stable sort; unknown categories sort last). Content before the first
// `### ` heading (a preamble paragraph) is preserved untouched.
//
// ANTS-3381 — normalize also RELOCATES stray interleaved prose, the half
// ANTS-3495 deferred pending a decided policy. Policy (accepted by the
// user 2026-08-14): a flagged prose line is folded into the nearest
// preceding bullet as a two-space continuation. Because such a line
// always sits after that bullet with only blanks, continuations and HTML
// comments between them, the fold is an in-place re-indent — the line
// count never changes, so no bullet's content moves and no ordering is
// disturbed. Each fold is reported in `prose_moves` so `dry_run` can
// preview it; the accepted failure mode is a paragraph that was meant to
// stand alone being absorbed by the entry above it, and the preview is
// the only thing that catches that. Prose separated from its bullet by a
// heading of any depth is NOT folded (the heading is a barrier, so the
// fold would not put the line under the bullet at all) and keeps
// tripping the `malformed_section` advisory.
struct ProseMove {
    int     from_line = -1;   // 1-based line of the prose, before the fold
    int     under_line = -1;  // 1-based line of the bullet it folds into
    QString text;             // the folded line, trimmed
};

struct NormalizeResult {
    bool        ok = false;
    QString     markdown;             // new body (valid iff ok)
    QString     code;                 // refusal code iff !ok
    QString     error;                // human message iff !ok
    bool        changed = false;      // a block moved, or prose was folded
    QStringList order_before;         // category headings, original order
    QStringList order_after;          // category headings, canonical order
    // ANTS-3381 — one entry per folded prose line, in file order. Empty
    // when the section carried no relocatable prose. Line numbers are
    // against the INPUT body (the fold preserves the line count, so they
    // are also valid against the result).
    QVector<ProseMove> prose_moves;
    // Non-blocking advisory (parity with insertUnreleasedEntry): after
    // the reorder the section still interleaves non-heading prose
    // between `### ` blocks. `malformed_line` is the 1-based line of the
    // first offending line in the RESULT body (iff malformed_section).
    // Since ANTS-3381 this can only be prose behind a heading barrier —
    // everything foldable has already been folded.
    bool        malformed_section = false;
    int         malformed_line = -1;
};

// Canonicalise the ordering of the `### <category>` blocks under
// `## [Unreleased]` in `markdown`, and fold stray interleaved prose into
// the bullet above it (ANTS-3381). Refusals:
//   not_unreleased          — no `## [Unreleased]` heading
//   feature_grouped_section — section uses dated `### ` topic
//                             subsections, not flat categories (parity
//                             with insertUnreleasedEntry; reordering
//                             dated topics by category is meaningless)
//   mixed_section           — dated topics and flat categories together
//                             (ANTS-6624; the sort would move the topics)
NormalizeResult normalizeUnreleased(const QString &markdown);

struct AmendResult {
    bool    ok = false;
    QString markdown;              // new body (valid iff ok)
    QString code;                  // refusal code iff !ok
    QString error;                 // human message iff !ok
    int     line = -1;             // 1-based line the match started on
    QString lineText;              // that line now; empty when it was removed
    QStringList lineTexts;         // ANTS-6796 — every line the amend wrote
    bool    changed = false;
    bool    wrapped = false;       // the match spanned a hard wrap
    bool    lineRemoved = false;   // the deletion emptied the line, so it went
};

// ANTS-5246 — replace the one occurrence of `oldText` under `## [Unreleased]`,
// matched by WrapMatch's rule; an empty `newText` deletes it. A non-empty `id`
// limits the search to the entries citing it. Released sections are never
// searched. Refusals:
//   not_unreleased       — no `## [Unreleased]` heading
//   id_not_in_unreleased — no entry there cites `id`
//   text_not_found       — no occurrence
//   text_ambiguous       — more than one occurrence
//   wrapped_block        — the match spans lines whose layout a re-flow breaks
//   empty_bullet         — the deletion would leave a bare `- `
AmendResult amendUnreleased(const QString &markdown, const QString &oldText,
                            const QString &newText, const QString &id);

}  // namespace ChangelogLog
