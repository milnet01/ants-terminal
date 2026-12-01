// ANTS-2126: pure helpers for the `#### Pass N.M` heading-format
// roadmap_log writer. The reader (RoadmapParse::parsePassHeadingBullets,
// ANTS-1530) classifies a doc as `pass-headings` and synthesises a
// `PASS-N-M[-SUB]` id per heading; these helpers are the inverse — they
// render and edit pass blocks so the round-trip (write → reader) is
// faithful. Qt6::Core-only; lives in ants_roadmapparse_lib so the remotecontrol
// handlers and the feature test share one implementation (mirrors
// changeloglog.{h,cpp}). See docs/specs/ANTS-2126-roadmap-log-heading-format-writer.md.

#pragma once

#include <QString>
#include <QStringList>

#include <cstdint>

namespace PassHeadingWrite {

// The canonical write keyword for a roadmap_log status value. Total over
// the five-value enum (planned / in-progress / shipped / considered /
// dropped);
// the single keyword it emits re-parses through the reader
// (RoadmapParse::parsePassHeadingBullets) to the intended emoji:
//   planned     → "todo"        (reader else-branch → 📋)
//   in-progress → "in-progress" (reader → 🚧)
//   shipped     → "done"        (reader → ✅)
//   considered  → "deferred"    (reader → 💭)
//   dropped     → "dropped"     (reader → 🚫, ANTS-4977)
// Returns an empty string for any other input (unknown status).
QString passStatusKeyword(const QString &roadmapStatus);

// The canonical emoji glyph for a write keyword (the inverse direction,
// for emoji-only / emoji+keyword Status lines): todo→📋, in-progress→🚧,
// done→✅, deferred→💭, dropped→🚫. Empty for an unknown keyword.
QString passStatusEmoji(const QString &keyword);

// True iff `pass` matches the designator shape
// ^\d+\.\d+(?:\.[A-Za-z][A-Za-z0-9]*)?$ (e.g. "43.5", "43.5.B").
bool isValidPassDesignator(const QString &pass);

// Synthesise the reader's id for a designator, exactly as the reader
// does (major/minor via toInt → leading zeros stripped):
//   "43.5"   → "PASS-43-5"
//   "43.5.B" → "PASS-43-5-B"
// Empty if the designator is invalid.
QString passIdFromDesignator(const QString &pass);

// ANTS-4803 — inverse of passIdFromDesignator, for the store render. The
// store keeps the synthesised id, not the designator, so publishing a pass
// block recovers "43.5" from "PASS-43-5". Empty for an id of another shape.
QString designatorFromPassId(const QString &id);

// Render a pass block (no surrounding blank lines, no trailing newline):
//   #### Pass <pass> <headline>
//   - **Status**: <keyword>
//   <body, verbatim>
// ANTS-5231 — when `body` already carries a Status line, that line is the
// status slot: kept byte for byte if it already means `keyword`, else its
// word is rewritten, and no second Status line is added.
QString formatPassBlock(const QString &pass, const QString &headline,
                        const QString &keyword, const QString &body);

// Result of a flip / annotate edit on a pass-headings roadmap body.
struct WriteResult {
    bool    ok = false;
    QString markdown;          // the new file body (valid iff ok)
    QString code;              // refusal code iff !ok (bullet_not_found)
    QString matchedId;         // synthesised id of the located pass (iff ok)
    QString matchedHeadline;   // located pass heading tail (iff ok)
    int     headingLine = -1;  // 0-based line of the located heading (iff ok)
    int     changedLine = -1;  // 0-based line rewritten/inserted (iff ok)
};

// Locate the pass whose synthesised id == `locatorId` (when non-empty),
// else whose heading tail matches `locatorHeadline`, and rewrite its
// FIRST `- **Status**:` line to `keyword`, preserving the line's style
// (keyword-only / emoji-only / emoji+keyword). If the located pass has
// no Status line in its block (to the next heading of level <= 4), insert
// one directly under the heading. First match wins. ANTS-5408 — a rewritten
// line also gets today's date; every other byte is unchanged.
// code: bullet_not_found.
WriteResult flipPassStatus(const QString &markdown,
                           const QString &locatorId,
                           const QString &locatorHeadline,
                           const QString &keyword);

// Locate the pass (same rule as flipPassStatus) and add `note` as a dated
// `- **Progress** (date):` bullet (ANTS-5404; a note that is already a
// bullet keeps its own first line) after the block's last content
// line, above a trailing `---` rule (ANTS-5395). Status untouched, no anchor
// injected.
// code: bullet_not_found.
WriteResult annotatePass(const QString &markdown,
                         const QString &locatorId,
                         const QString &locatorHeadline,
                         const QString &note);

// ANTS-6874 — locate the pass (same rule as flipPassStatus) and edit nothing:
// fills ok, code, matchedId, matchedHeadline and headingLine; markdown stays
// empty. For a store write, which edits the store, not the file.
// code: bullet_not_found.
WriteResult findPass(const QString &markdown,
                     const QString &locatorId,
                     const QString &locatorHeadline);

// ANTS-5395 — the store route's two body edits, for a pass block's BODY
// (everything under its heading, as the store holds it).
// Inserts `note` after the body's last content line, above a trailing
// `---` / `***` / `___` rule, so it stays inside the item.
QString insertPassNote(const QString &body, const QString &note);

// ANTS-5404 — a pass block's items are bullets, so a note is written as one:
// a bare line is folded by Markdown into the bullet above it.
enum class PassNoteKind : std::uint8_t { Progress, Resolution };
// `- **Progress** (<isoDate>): <note>` / `- **Resolution** (...)`, later
// lines indented two spaces. A note already opening with `- ` is the
// caller's own bullet: its first line is kept as written, and its
// continuation lines take the same two-space indent (ANTS-5398).
QString formatPassNote(const QString &note, PassNoteKind kind,
                       const QString &isoDate);
// ANTS-6999 — `text` with the date blanked from every `- **Progress** (date):`
// and `- **Resolution** (date):` opening formatPassNote writes, so a note
// written on one day compares equal to its retry on another.
QString undatedPassNotes(const QString &text);
// Inserts `bullet` directly above the FIRST `- **Status**:` line, where a
// shipped pass carries its Resolution. No Status line: insertPassNote's rule.
QString insertPassNoteAboveStatus(const QString &body, const QString &bullet);
// The word this roadmap writes for the status `canonicalKeyword` stands for:
// the most common status word, over the FIRST Status line of each of
// `bodies` (its items' block bodies), that the reader reads as the same
// status. The canonical keyword when none does.
QString passStatusWordFor(const QString &canonicalKeyword,
                          const QStringList &bodies);
// Rewrites the status word of the body's FIRST Status line to `word`, and a
// status glyph to `canonicalKeyword`'s, keeping its date and the rest of the
// line.
QString setPassStatusWord(const QString &body, const QString &word,
                          const QString &canonicalKeyword);
// Replaces the date written right after the status word on the FIRST
// `- **Status**:` line (`planned (2026-09-01). Lanes: a.`) with `isoDate`,
// keeping the rest of the line. No date there: the body is unchanged.
QString redatePassStatus(const QString &body, const QString &isoDate);

}  // namespace PassHeadingWrite
