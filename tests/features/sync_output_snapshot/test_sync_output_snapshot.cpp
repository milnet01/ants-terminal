// Feature-conformance test for ANTS-1148 (0.7.75) — DEC mode 2026
// (sync output) unified snapshot path. Source-grep only.
//
// INVs map 1:1 to docs/specs/ANTS-1148-dec-mode-2026-sync-output.md §Acceptance:
//   INV-1   batchEntersSyncOutput helper in anon namespace
//   INV-2   pre-scan ordered before the processAction loop
//   INV-3   capture disjunction (sync || batchEnters) + empty guard
//   INV-4   end-of-loop clear (no wasSync gate)
//   INV-5   safety-timer slot clears the snapshot
//   INV-6   m_frozenCursorRow / m_frozenCursorCol declared
//   INV-7   captureScreenSnapshot stores cursor row/col
//   INV-8   clearScreenSnapshot resets cursor row/col to 0
//   INV-9   effectiveCursorRow/Col accessors centralise the policy;
//           paintEvent + blinkCursor use them; other readers stay
//           live.

#include <cstdio>
#include <regex>
#include <string>
#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#ifndef SRC_TERMINALWIDGET_CPP_PATH
#error "SRC_TERMINALWIDGET_CPP_PATH compile definition required"
#endif
#ifndef SRC_TERMINALWIDGET_H_PATH
#error "SRC_TERMINALWIDGET_H_PATH compile definition required"
#endif

namespace {


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

std::size_t countOccurrences(const std::string &hay, const std::string &needle) {
    if (needle.empty()) return 0;
    std::size_t count = 0;
    for (std::size_t pos = hay.find(needle);
         pos != std::string::npos;
         pos = hay.find(needle, pos + 1)) {
        ++count;
    }
    return count;
}

// ANTS-1589 — report failures at the CALL site, not this helper's line.
// `failAt` takes file/line params; the `fail(...)` macro below injects the
// caller's __FILE__/__LINE__ so ctest output points at the real assertion.
void failAt(const char *file, int line, const char *label, const std::string &why) {
    ADD_FAILURE_AT(file, line) << "[" << label << "] " << why;
}
#define fail(label, why) failAt(__FILE__, __LINE__, (label), (why))

// Extract the body of a function from the source by searching for the
// signature, then returning everything from the opening `{` through
// the matching closing `}`. Heuristic — relies on balanced braces in
// the body. Good enough for the project's top-level free / member
// functions.
// ANTS-1468 — delegate to the shared string/comment-aware extractor.
std::string functionBody(const std::string &src, const std::string &sig) {
    return ants_test::slurpFunctionBody(src, sig);
}

}  // namespace

TEST(SyncOutputSnapshot, Main) {
    const std::string tw  = ants_test::slurpFile(SRC_TERMINALWIDGET_CPP_PATH);
    const std::string twH = ants_test::slurpFile(SRC_TERMINALWIDGET_H_PATH);

    if (tw.empty())  fail("setup", "terminalwidget.cpp not readable");
    if (twH.empty()) fail("setup", "terminalwidget.h not readable");

    // INV-1 — batchEntersSyncOutput helper present. Parameter
    // is named `b` (not `batch`) per the helper's own comment —
    // avoids tripping vtbatch_zero_copy's "stale batch.actions"
    // sentinel against the new helper's reference dot-access.
    if (!contains(tw, "bool batchEntersSyncOutput(const VtBatch &b)"))
        fail("INV-1",
            "anonymous-namespace helper "
            "`bool batchEntersSyncOutput(const VtBatch &b)` missing");
    if (!contains(tw, "intermediate == \"?\""))
        fail("INV-1",
            "batchEntersSyncOutput must check `intermediate == \"?\"`");
    if (!contains(tw, "finalChar == 'h'"))
        fail("INV-1",
            "batchEntersSyncOutput must check `finalChar == 'h'` (BSU "
            "is `set` not `reset`; ESU at finalChar=='l' is the inverse)");
    if (!contains(tw, "p == 2026"))
        fail("INV-1",
            "batchEntersSyncOutput must compare `p == 2026` against "
            "params (literal in-loop comparison; bare `2026` token would "
            "false-match doc comments and the spec ID)");

    // INV-2 — pre-scan is ordered BEFORE the action loop: onVtBatch runs
    // beginBatch, which holds it, before applyBatchActions (ANTS-7408).
    {
        const std::string vt = functionBody(tw,
            "void TerminalWidget::onVtBatch(VtBatchPtr batch)");
        const std::string begin = functionBody(tw,
            "TerminalWidget::BatchStart TerminalWidget::beginBatch(");
        if (vt.empty() || begin.empty())
            fail("INV-2", "could not locate onVtBatch or beginBatch");
        if (!contains(begin, "batchEntersSyncOutput(*batch)"))
            fail("INV-2",
                "beginBatch does not call `batchEntersSyncOutput(*batch)`");
        const auto beginPos = vt.find("beginBatch(batch)");
        const auto applyPos = vt.find("applyBatchActions(batch)");
        if (beginPos == std::string::npos || applyPos == std::string::npos
            || beginPos >= applyPos)
            fail("INV-2",
                "onVtBatch must run beginBatch (the pre-scan) ABOVE "
                "applyBatchActions (so the snapshot is captured before any "
                "BSU action mutates the live grid)");
    }

    // INV-3 — capture disjunction.
    {
        const std::string body = functionBody(tw,
            "TerminalWidget::BatchStart TerminalWidget::beginBatch(");
        // Tolerant regex: `m_syncOutputActive || batchEntersSyncOutput(...)`
        // followed within ~150 chars by `captureScreenSnapshot()`.
        std::regex captureGuard(
            R"((m_syncOutputActive\s*\|\|\s*batchEntersSyncOutput|batchEntersSyncOutput.*?\|\|\s*m_syncOutputActive)[\s\S]{0,40}?&&\s*m_frozenScreenRows\.empty\(\)\)\s*\{\s*captureScreenSnapshot\s*\()");
        if (!std::regex_search(body, captureGuard))
            fail("INV-3",
                "onVtBatch must capture the snapshot under the "
                "disjunction `(m_syncOutputActive || batchEntersSyncOutput(*batch))` — "
                "without it, sync straddling a resize / RIS leaves the "
                "snapshot stranded and the rest of the sync block paints "
                "the live mid-state. The same guard must include "
                "`&& m_frozenScreenRows.empty()`, or it clobbers the "
                "scroll-up snapshot");
    }

    // INV-4 — end-of-loop clear without the prior wasSync gate.
    // Substring check — regex with bounded lookahead missed when
    // explanatory comments grew past the window. The substring
    // ordering is enforced by INV-2's pre-scan-before-loop check
    // and by the spec's procedural narrative; this just locks in
    // that the cleanup predicate dropped the wasSync gate (cold-
    // eyes C2 — same-batch BSU+ESU would otherwise strand the
    // pre-scan-captured snapshot).
    {
        const std::string body = functionBody(tw,
            "void TerminalWidget::releaseSyncOutput(");
        if (!contains(body, "!m_syncOutputActive"))
            fail("INV-4",
                "post-loop block must check `!m_syncOutputActive`");
        if (!contains(body, "m_scrollOffset == 0 && !m_frozenScreenRows.empty()"))
            fail("INV-4",
                "cleanup guard must be exactly "
                "`m_scrollOffset == 0 && !m_frozenScreenRows.empty()` — "
                "covers same-batch BSU+ESU (cold-eyes C2) where "
                "wasSync would falsely guard against the clear");
        if (!contains(body, "clearScreenSnapshot()"))
            fail("INV-4",
                "post-loop block must call clearScreenSnapshot()");
    }

    // INV-4b (cold-eyes 2026-05-02 indie-review HIGH) —
    // updateScrollBar's wantFrozen disjunction must include sync,
    // not just scrollOffset>0. Closes spec transition row 7
    // (scrolled+sync → user scrolls back to bottom while sync
    // still active → snapshot must NOT be cleared). Pre-1148
    // this site read `(m_scrollOffset > 0)` only; without the
    // sync clause, scrolling back during sync evicts the
    // snapshot and the next paint leaks the live half-state.
    {
        const std::string body = functionBody(tw,
            "void TerminalWidget::updateScrollBar()");
        if (body.empty())
            fail("INV-4b", "updateScrollBar body missing");
        if (!contains(body, "(m_scrollOffset > 0) || m_syncOutputActive"))
            fail("INV-4b",
                "updateScrollBar's wantFrozen predicate must include "
                "`(m_scrollOffset > 0) || m_syncOutputActive` — without "
                "the sync clause, scrolling back to bottom during BSU "
                "evicts the snapshot and the next paint reads live "
                "half-state (spec transition row 7)");
    }

    // INV-5 — safety-timer slot.
    {
        // The lambda body lives between `m_syncTimer` connect and the
        // closing of the connect call. Heuristic: search for
        // `m_syncOutputActive = false` followed within a small window
        // by `clearScreenSnapshot()`.
        std::regex timerSlot(
            R"(m_syncOutputActive\s*=\s*false[\s\S]{0,500}?m_scrollOffset\s*==\s*0\s*&&[\s\S]{0,80}?clearScreenSnapshot\s*\()");
        if (!std::regex_search(tw, timerSlot))
            fail("INV-5",
                "safety-timer slot must call clearScreenSnapshot() "
                "when force-ending sync; otherwise the snapshot lingers "
                "after a truncated escape sequence");
    }

    // INV-6 — frozen cursor members in the header.
    if (!contains(twH, "int m_frozenCursorRow"))
        fail("INV-6",
            "terminalwidget.h missing `int m_frozenCursorRow` member");
    if (!contains(twH, "int m_frozenCursorCol"))
        fail("INV-6",
            "terminalwidget.h missing `int m_frozenCursorCol` member");

    // INV-7 — captureScreenSnapshot stores the cursor.
    {
        const std::string body = functionBody(tw,
            "void TerminalWidget::captureScreenSnapshot()");
        if (body.empty())
            fail("INV-7", "captureScreenSnapshot body missing");
        if (!contains(body, "m_frozenCursorRow = m_grid->cursorRow()"))
            fail("INV-7",
                "captureScreenSnapshot must store "
                "`m_frozenCursorRow = m_grid->cursorRow()`");
        if (!contains(body, "m_frozenCursorCol = m_grid->cursorCol()"))
            fail("INV-7",
                "captureScreenSnapshot must store "
                "`m_frozenCursorCol = m_grid->cursorCol()`");
    }

    // INV-8 — clearScreenSnapshot resets the cursor.
    {
        const std::string body = functionBody(tw,
            "void TerminalWidget::clearScreenSnapshot()");
        if (body.empty())
            fail("INV-8", "clearScreenSnapshot body missing");
        if (!contains(body, "m_frozenCursorRow = 0"))
            fail("INV-8",
                "clearScreenSnapshot must reset "
                "`m_frozenCursorRow = 0`");
        if (!contains(body, "m_frozenCursorCol = 0"))
            fail("INV-8",
                "clearScreenSnapshot must reset "
                "`m_frozenCursorCol = 0`");
    }

    // INV-9 — effectiveCursor accessors + paintEvent / blinkCursor
    // adoption + non-render functions stay live.
    {
        const std::string rowAcc =
            "int effectiveCursorRow() const { return m_frozenScreenRows.empty() ? m_grid->cursorRow() : m_frozenCursorRow; }";
        const std::string colAcc =
            "int effectiveCursorCol() const { return m_frozenScreenRows.empty() ? m_grid->cursorCol() : m_frozenCursorCol; }";
        if (!contains(twH, rowAcc))
            fail("INV-9",
                "terminalwidget.h missing exact accessor body for "
                "effectiveCursorRow()");
        if (!contains(twH, colAcc))
            fail("INV-9",
                "terminalwidget.h missing exact accessor body for "
                "effectiveCursorCol()");
    }
    {
        // The paint path: ≥ 3 calls to each accessor; zero direct
        // m_grid->cursorRow()/Col() reads. ANTS-6179 split paintEvent, so
        // the path is paintEvent plus the helpers that paint a row or at
        // the cursor. Match the param-name-agnostic prefix (ANTS-3454 named
        // the QPaintEvent param `event`).
        std::string body;
        for (const char *sig : {"void TerminalWidget::paintEvent(",
                                "void TerminalWidget::paintRow(",
                                "void TerminalWidget::paintCursor(",
                                "void TerminalWidget::paintSuggestionGhost(",
                                "void TerminalWidget::paintPreedit("}) {
            const std::string part = functionBody(tw, sig);
            if (part.empty())
                fail("INV-9", std::string(sig) + " body missing");
            body += part;
        }
        const auto rowCalls = countOccurrences(body, "effectiveCursorRow()");
        const auto colCalls = countOccurrences(body, "effectiveCursorCol()");
        if (rowCalls < 3 || colCalls < 3) {
            std::fprintf(stderr,
                "[INV-9] FAIL: the paint path expected ≥ 3 effectiveCursorRow/Col() "
                "calls each, got row=%zu col=%zu\n", rowCalls, colCalls);
            FAIL();
        }
        if (contains(body, "m_grid->cursorRow()") ||
            contains(body, "m_grid->cursorCol()"))
            fail("INV-9",
                "the paint path still contains `m_grid->cursorRow()` "
                "or `m_grid->cursorCol()` — every render-path read must "
                "go through the accessor; otherwise the cursor leaks "
                "the live position during sync");
    }
    {
        // blinkCursor: uses both accessors; no direct cursorRow()/Col().
        const std::string body = functionBody(tw,
            "void TerminalWidget::blinkCursor()");
        if (body.empty())
            fail("INV-9", "blinkCursor body missing");
        const std::string code = ants_test::stripComments(body);
        if (countOccurrences(code, "effectiveCursorRow()") != 1)
            fail("INV-9",
                "blinkCursor must call `effectiveCursorRow()` exactly once "
                "for the partial-update rect; otherwise the rect won't cover "
                "the cell paintEvent will draw during sync");
        if (countOccurrences(code, "effectiveCursorCol()") != 1)
            fail("INV-9",
                "blinkCursor must call `effectiveCursorCol()` exactly once "
                "for the partial-update rect");
        if (contains(body, "m_grid->cursorRow()") ||
            contains(body, "m_grid->cursorCol()"))
            fail("INV-9",
                "blinkCursor body still contains direct cursor reads");
    }

    std::fprintf(stderr,
        "OK — DEC mode 2026 sync output snapshot INVs hold.\n");
    return;
}

