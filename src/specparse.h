// ANTS-3665 — spec-body parsing, hoisted out of remotecontrol.cpp's anonymous
// namespace so engines in ants_core_lib can link it. ANTS-3662 (`spec_lint`)
// needs this same parse and lives in that library; without the hoist it would
// have to grow a second spec parser beside this one, which is exactly the
// divergence MarkdownScan was hoisted (ANTS-3603) to prevent.
//
// Qt6::Core-only and pure: spec text in, JSON out, no filesystem.

#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace SpecParse {

// ANTS-6136 — the invariant id and its two anchor shapes, the one copy.
// Regex fragments with no `^`, so each caller adds its own indent rule.
// An id may carry a sub-letter (INV-3b, ANTS-4107). In both anchors,
// capture group 1 is the id: a bullet `- **INV-N**` (a `.` allowed before
// the closing `**`) and a table row `| INV-N |`.
// ANTS-6046 — a bullet may also hold its title inside the bold, as
// `- **INV-N — title.**`, with `—`, `–`, `:`, ` - `, ` / ` or ` (` after the
// id. The match then ends at the id, so the title stays with the body.
// `INV-2's test` is prose and `INV-21-3` is another numbering; neither matches.
inline QString invIdPattern() { return QStringLiteral(R"(INV-\d+[a-z]?)"); }
inline QString invBulletAnchorPattern() {
    return QStringLiteral(R"(-\s+\*\*()") + invIdPattern() +
           QStringLiteral(R"()(?:\.?\*\*|(?=[ \t]*[—–:]|[ \t]+[-/(])))");
}
inline QString invRowAnchorPattern() {
    return QStringLiteral(R"(\|\s*()") + invIdPattern() +
           QStringLiteral(R"()\s*\|)");
}

// ANTS-3785 — the lines one `**Field:**` header entry occupies.
//
// A header field's value MAY wrap: docs/standards/specs.md § 3.2 tells authors
// to append progress to Status inline, and the corpus hard-wraps at ~80
// columns, so a WRAPPED Status is the common case rather than the exception.
// ANTS-3789 — the share is cited as a tool, never transcribed: run
// `python3 tools/spec-header-survey.py`. The figure here read "49 of 172" and
// was already wrong when written, because it drifts on every new spec; it
// measured 65 of 190 on 2026-08-15. A number nobody can re-derive is a claim
// with an expiry date nobody can see. Modelling
// the field as a single line is what made the reader truncate it (ANTS-3672)
// and the writer orphan its continuations (ANTS-3785).
struct FieldExtent {
    int     line      = -1;  // 0-based index of the `**Field:**` line; -1 = absent
    int     lineCount = 0;   // 1 + continuation lines
    QString value;           // trailing text + continuations, space-joined
    bool    found() const { return line >= 0; }
};

// First header field named `name` ("Status", "Kind"), searched from the top and
// BOUNDED to the header block: the first `^## ` heading, else end of input.
//
// The bound is load-bearing, not tidiness. Unbounded, a search for an ABSENT
// field runs to the end of the file and matches a `**Status:**` line quoted
// inside a fenced example — after which setStatus rewrites inside a code fence
// and reports success. docs/standards/specs.md § 3.2 contains exactly that
// shape, and spec_log's `path` routing admits any in-repo file.
//
// Extent terminators (spec § 2.1): a blank line, a further `^\*\*Field:\*\*`
// marker, an ATX heading, or the block end. A fenced line (MarkdownScan::
// FenceTracker) is neither a field nor the block end (ANTS-7114). A LIST
// BULLET is deliberately not one — docs/specs/ANTS-1436-roadmap-query-pagination-auto-truncate.md's continuation begins `+ ` and is prose, so
// treating bullets as terminators truncates it. Only a marker at the START of
// a line counts; an inline bold colon-run is value text.
FieldExtent headerField(const QStringList &lines, const QString &name);

// ANTS-6972 — true when `line` ends a header field's wrapped value: a blank
// line, a `**Field:**` marker at its start, or an ATX heading (the terminators
// above, less the block end). headerField stops on it, and spec_lint's header
// check reads a wrapped value by it, so the two agree on whether a field is
// empty: a value line starting `**bold**` or `#tag` continues the field.
bool endsFieldValue(const QString &line);

// ANTS-3786 — true when `line` closes the header block: an `^## ` heading.
//
// Exported so the bound has ONE expression. headerField applies it internally;
// docsindex.cpp needs the same predicate to know when to stop buffering (it
// streams, and cannot hand headerField a whole file). A private `^##\s` regex
// on that side would be a third copy of the rule this pair exists to share.
//
// H2 only, deliberately: `### ` does NOT close the block, so a `**Status:**`
// beneath a level-3 heading is still a header field. That is headerField's
// pre-existing behaviour, preserved by the extraction rather than chosen here.
bool isHeaderBlockEnd(const QString &line);

// Parse a spec file's body into {title, status, kind, invariants[],
// invariants_count, possible_untabled_invariants}. `body` is the full file
// text. Empty fields are emitted as empty strings; an absent Invariants
// section yields an empty array.
//
// Each invariant is {id, body, test_surface?}. `test_surface` carries the
// invariant's test clause and is **omitted entirely when there is none** —
// absence is the signal a caller needs, since "this invariant has no test
// surface" is the defect ANTS-3662's `invariant_no_test` check reports.
// Both spec forms produce it (docs/standards/specs.md § 6): the third cell of
// a GFM table row, or the `*Test:*` sentence of a bullet.
QJsonObject parseSpecBody(const QString &body);

// ANTS-5100 — where the Invariants section is, as character offsets into
// `body`: the heading line starts at `headingStart`, the section runs
// [start, end). All -1 when there is none. This is THE definition (user
// decision 2026-09-14): parseSpecBody reads it, spec_lint confines its anchor
// scan to it, and spec_log's append_inv inserts into it, so none of them
// disagree about which invariants exist. ANTS-6972 — a line inside a fenced
// block (MarkdownScan::fenceMask) is neither the heading nor the end, and the
// section ends at the next `## ` line outside one. ANTS-7114 — headingCount
// is how many headings of the form that picked the section (strict, else
// loose) lie outside it, plus its own; spec_log refuses append_inv above one.
struct InvariantsSection {
    int headingStart = -1;
    int start        = -1;
    int end          = -1;
    int headingCount = 0;
};
[[nodiscard]] InvariantsSection invariantsSection(const QString &body);

}  // namespace SpecParse
