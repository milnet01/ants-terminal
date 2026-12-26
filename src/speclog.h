// ANTS-1963 — spec_log MCP tool: pure markdown transforms for the three
// recurring spec mutations (flip Status, append a cold-eyes loop entry,
// append an INV bullet). Qt6::Core-only, lives in ants_core_lib so it is
// unit-testable without RemoteControl / MainWindow (mirrors readlog.h /
// feedbackfile.h). The thin cmdSpecLog wrapper (remotecontrol.cpp)
// handles id/path routing + PathValidation + the caller_cwd contract +
// the atomic write, then calls into the helpers here.
//
// Contract: docs/standards/specs.md (Status § 5.6, INV bullet form
// § 3.5, cold-eyes loop log § 5.7). Spec: docs/specs/ANTS-1963-spec-log-mcp-tool-write.md (§ 2.2).

#pragma once

#include <QString>
#include <QStringList>

namespace SpecLog {

// Result of a pure transform. `code`/`error` carry only the refusals
// computed from the content and arguments: `unrecognised_format`,
// `bad_args`, and append_loop's `format_mismatch` and `column_mismatch`
// (each op's comment below says when). The handler owns the rest: missing
// arguments, cwd, path and file. On success, `content` is the new
// full file text.
struct EditResult {
    bool    ok = false;
    QString content;
    int     line = -1;   // 1-based line the edit landed on (success only)
    QString code;
    QString error;
    // ANTS-4114 — set_status and append_status: the value before the edit, space-joined
    // across its continuations. The verb imposes no Status vocabulary (it
    // writes the caller's string verbatim), so the project's own vocabulary
    // is only knowable from the value already in the file. Empty for
    // append_loop and append_inv.
    QString previousValue;
    // ANTS-6364 — the same two ops: the value after the edit, read back by
    // the parser readers use, so a dry run shows where the text landed.
    QString newValue;
    // ANTS-5690 — set_status added a Status line the spec did not have.
    bool    inserted = false;
    // ANTS-4353/4364 — append_loop only. `rowShape` is "table", "bullet",
    // "heading" or "paragraph", so a caller can see which form the section actually holds
    // rather than assuming. `rowOrder` is the direction INFERRED from the
    // existing rows — "oldest_first", "newest_first", or "ambiguous" when fewer
    // than two rows carry a loop number (ANTS-5769: a bullet log falls back to
    // the rows' dates). It is empty when the call creates a new log, which has
    // no rows to infer from. Loop logs run in opposite directions across specs
    // in one corpus, and a row inserted at the wrong end reads as a different
    // loop's result — which a checker validating only per-row tallies passes.
    QString rowShape;
    QString rowOrder;
};

// op:"set_status" — replace the first `**Status:**` field's WHOLE extent
// (its opener plus any continuation lines) with one new line. ANTS-3785.
// ANTS-5690 — a field written as a list item (`- **Status:** …`) or a quote
// keeps that form. An absent one is added after the header's other fields, or
// under the `# ` title, and `inserted` is set; `unrecognised_format` when the
// spec has neither. `bad_args` when `newStatus` holds a line break (ANTS-6652).
// ANTS-4136 — `preserveBody` keeps the field's CONTINUATION LINES and
// rewrites only the opener's value. A spec's Status is a wrapped field and
// this corpus routinely carries a paragraph there (review-loop counts,
// whether the gate converged, which sections were most revised); replacing
// the whole extent to change one word deleted a 490-byte review history.
// Default false, so every existing caller is unchanged.
EditResult setStatus(const QString &content, const QString &newStatus,
                     bool preserveBody = false);

// op:"append_status" (ANTS-4959) — add `text` after a space at the END of the
// Status field's last line, rewrapping nothing. For recording a later event
// ("Built 2026-11-03.") without retyping the field or cutting it at a wrap.
// `line` is the 1-based line the text landed on; `unrecognised_format` when
// the spec has no Status line, `bad_args` as for setStatus.
EditResult appendStatus(const QString &content, const QString &text);

// op:"append_loop" — append a `- **<label>** — <body>` bullet at the end
// of the `## …` section whose heading contains "Cold-eyes loop log"
// (case-insensitive); two such sections refuse `unrecognised_format`.
// Without one, a single `## Loop log` heading, optionally numbered
// (`## 8. Loop log`), is the log (ANTS-6755).
// Creates the section at EOF when absent (repaired, not refused), unless
// the file holds a markdown table outside a fence: then the log is taken to
// be under a heading this verb does not recognise, and the call refuses
// `unrecognised_format` (ANTS-4886). A `label` or `body` holding a line
// break refuses `bad_args` (ANTS-6652).
// ANTS-4364 — `cells` is the TABLE form: one string per column, ordered to
// match the table's own header. Where the section holds a table and `cells`
// is empty the call REFUSES (`format_mismatch`; a wrong cell count is
// `column_mismatch`) rather than writing a bullet into it — writing
// bullet form into a table was the original defect, and it is silent.
// Where the section holds bullets, `label` + `body` render the bullet, and
// `cells` supplied anyway refuses `bad_args` rather than being dropped, as
// do an empty `label` and `body` together.
// ANTS-6361 — where the section's latest row is a `### <label>` heading, the
// new row is a heading too: `### <label>`, then `body` as prose under it
// (`rowShape` "heading"). It needs a `label`; without one it refuses
// `bad_args`.
// ANTS-7022 — otherwise, where the latest row is a `**<label>** — <body>`
// paragraph rather than a bullet, the new row is such a paragraph, one
// blank line from its neighbours (`rowShape` "paragraph"); it needs a
// `label` too. Where the section's last non-blank line closes a
// doc-examples region, every non-table row goes above that marker.
//
// The empty-section case deliberately still writes a BULLET rather than
// synthesising a table: the column set belongs to the project's format
// standard, and inventing one here would encode another repo's choice.
EditResult appendLoop(const QString &content, const QString &label,
                      const QString &body,
                      const QStringList &cells = QStringList());

// The files `text` points at, relative and with any `#anchor` dropped, each
// once in reading order: `links` are markdown links to a `.md` file; `named`
// are code spans ending `loop-log.md` (spec-format.md § 6), so a document
// named in passing is not among them. An absolute path or a URL is in neither.
struct LoopLogRefs {
    QStringList links;
    QStringList named;
};
LoopLogRefs loopLogRefs(const QString &text);

// ANTS-5346 — the loop log kept in its own file (documentation.md § 9.1).
// Where the "Cold-eyes loop log" section holds no rows (no table, no `- **`
// bullet, no `### ` heading) and its prose links exactly one relative `.md`
// file, returns that link target as written (an `#anchor` dropped);
// ANTS-5797 — with no such link, one LoopLogRefs::named path serves.
// Otherwise empty. The handler follows it one hop; the target is not
// searched for a pointer of its own.
QString loopLogPointer(const QString &content);

// op:"append_inv" — append a `- **<invId>** — <body>.` bullet (plus an
// indented `  *Test:* <test>.` line, one per line of `test`, when test is
// non-empty; ANTS-6833) at the end of the Invariants
// section SpecParse::invariantsSection finds (ANTS-6972). Never renumbers.
// `bad_args` when `invId` is already an invariant — one the parser reads in
// that section, or a table-row anchor there (ANTS-5100), or when `invId` or
// `body` holds a line break (ANTS-7031);
// `unrecognised_format` when there is no Invariants section, or more than
// one `## ` heading containing "Invariants".
EditResult appendInv(const QString &content, const QString &invId,
                     const QString &body, const QString &test);

}  // namespace SpecLog
