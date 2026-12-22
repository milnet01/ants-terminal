// Feature-conformance test for ANTS-1841 — see spec.md.
//
// Four indie-review #6 hot-path hygiene fixes on TerminalWidget. All are
// GUI / paint-path concerns that can't be driven headlessly, so each
// invariant is a source-scrape against terminalwidget.cpp (same pattern
// as scrollback_frozen_view). The assertions lock the post-fix shape so a
// future edit can't silently reintroduce the redundant work.

#include "../../_support/srcgrep.h"

#include <QFile>
#include <QString>
#include <QStringList>

#include <gtest/gtest.h>

#include "terminalwidget.h"

namespace {

QString readSource(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    return QString::fromUtf8(f.readAll());
}

// Brace-balanced body extraction starting at the first `{` after the
// signature. Mirrors the helper in scrollback_frozen_view.
QString functionBody(const QString &src, const QString &signature) {
    const int start = src.indexOf(signature);
    if (start < 0) return QString();
    const int braceStart = src.indexOf(QChar('{'), start);
    if (braceStart < 0) return QString();
    int depth = 1;
    int i = braceStart + 1;
    while (i < src.size() && depth > 0) {
        const QChar c = src.at(i);
        if (c == QChar('{')) ++depth;
        else if (c == QChar('}')) --depth;
        ++i;
    }
    return src.mid(braceStart, i - braceStart);
}

QString tw() { return readSource(QStringLiteral(SRC_TERMINALWIDGET_CPP_PATH)); }

}  // namespace

// INV-1 — mouseMoveEvent resolves URL spans through the cache, not a raw
// per-pixel regex run.
TEST(TerminalWidgetHotPathPerf, Inv1HoverUsesSpanCache) {
    const QString body = functionBody(
        tw(), QStringLiteral("void TerminalWidget::mouseMoveEvent("));
    ASSERT_FALSE(body.isEmpty()) << "mouseMoveEvent not found";
    EXPECT_TRUE(body.contains(QStringLiteral("urlSpansForLine(")))
        << "mouseMoveEvent must hit the cached urlSpansForLine() front-end";
    EXPECT_FALSE(body.contains(QStringLiteral("detectUrls(")))
        << "mouseMoveEvent still calls detectUrls() directly — the URL "
           "regex runs on every pixel of motion";
}

// INV-2 — the history parse dedups with a set, not a linear list scan. The
// parse moved to shellhistory::parse with ANTS-5685.
TEST(TerminalWidgetHotPathPerf, Inv2HistoryDedupNotQuadratic) {
    const QString body = functionBody(
        readSource(QStringLiteral(SRC_SHELLHISTORY_PATH)),
        QStringLiteral("QStringList parse(const QByteArray &content)"));
    ASSERT_FALSE(body.isEmpty()) << "shellhistory::parse not found";
    EXPECT_TRUE(body.contains(QStringLiteral("QSet<QString>")))
        << "shellhistory::parse must dedup via a QSet (O(1) membership)";
    EXPECT_FALSE(body.contains(QStringLiteral("entries.contains")))
        << "shellhistory::parse uses entries.contains() — O(n^2) "
           "dedup over the whole shell history";
}

// INV-3 — the triple-click branch clears the rectangular-selection flag
// before its early return.
TEST(TerminalWidgetHotPathPerf, Inv3TripleClickClearsRectFlag) {
    const QString body = functionBody(
        tw(), QStringLiteral("void TerminalWidget::mousePressEvent("));
    ASSERT_FALSE(body.isEmpty()) << "mousePressEvent not found";
    const int lo = body.indexOf(QStringLiteral("Triple-click: select entire line"));
    ASSERT_GE(lo, 0) << "triple-click branch anchor missing";
    // The branch ends at its own bookkeeping reset; scope tightly so we
    // don't accidentally match the fall-through reset below it.
    const int hi = body.indexOf(QStringLiteral("m_clickCount = 0;"), lo);
    ASSERT_GT(hi, lo) << "triple-click branch end anchor missing";
    const QString branch = body.mid(lo, hi - lo);
    EXPECT_TRUE(branch.contains(QStringLiteral("m_rectSelection = false")))
        << "triple-click full-line selection does not declare linear mode; "
           "a prior Alt-drag leaves m_rectSelection set";
}

// INV-4 — the per-row painter precomputes search-match spans per row
// (ANTS-3457) and evaluates a single shared per-cell predicate (ANTS-1841).
// ANTS-6179 moved the cell loop from paintEvent into paintRow.
TEST(TerminalWidgetHotPathPerf, Inv4SearchMatchComputedOncePerCell) {
    // Comments go first: one inside paintRow names m_paintSearchSpans.
    const QString code = QString::fromStdString(
        ants_test::stripComments(tw().toStdString()));
    const QString body = functionBody(
        code, QStringLiteral("void TerminalWidget::paintRow("));
    ASSERT_FALSE(body.isEmpty()) << "paintRow not found";
    EXPECT_FALSE(body.contains(QStringLiteral("isCellSearchMatch(")))
        << "paintRow probes for a search match per cell";
    EXPECT_TRUE(body.contains(QStringLiteral("const bool searchMatch")))
        << "paintRow must hoist the per-cell search-match result into one "
           "shared local (colour + opacity decisions)";
    // ANTS-3457 — the std::lower_bound probe is precomputed per row, so no
    // per-cell search predicate exists (ANTS-7408 deleted the unused one).
    EXPECT_FALSE(tw().contains(QStringLiteral("TerminalWidget::isCellSearchMatch(")))
        << "a per-cell search predicate is back — the std::lower_bound must "
           "stay hoisted to a per-row precompute";
    EXPECT_TRUE(body.contains(QStringLiteral("m_paintSearchSpans")))
        << "paintRow must precompute this row's search-match spans once "
           "into m_paintSearchSpans instead of a per-cell probe";
}

// INV-5 — paintEvent honors the QPaintEvent damage rect: it reads
// event->rect() and bounds the per-row shape+draw loop to the damaged band,
// so a partial update (the cursor blink invalidates one cell) no longer
// re-shapes all rows (ANTS-3454).
TEST(TerminalWidgetHotPathPerf, Inv5PaintHonorsDamageRect) {
    const QString body = functionBody(
        tw(), QStringLiteral("void TerminalWidget::paintEvent("));
    ASSERT_FALSE(body.isEmpty()) << "paintEvent not found";
    EXPECT_TRUE(body.contains(QStringLiteral("event->rect()")))
        << "paintEvent must read the QPaintEvent damage rect";
    EXPECT_TRUE(body.contains(QStringLiteral("vr = firstRow")))
        << "the per-row loop must start at the first damaged row";
    EXPECT_FALSE(body.contains(QStringLiteral("for (int vr = 0; vr <")))
        << "paintEvent still walks all rows unconditionally — the damage rect "
           "is ignored, so a cursor blink re-shapes the whole grid";
}

// INV-6 — updateSuggestion iterates the history through std::as_const
// (ANTS-4780). m_historyEntries is a member, and a range-for over a non-const
// Qt container calls the mutable begin(), which detaches when the container is
// shared. It is unshared today, so this pins the guarantee rather than a
// measured cost: without it, a later copy of the list silently turns this into
// a deep copy of the whole shell history on a path that runs per VT batch.
TEST(TerminalWidgetHotPathPerf, Inv6SuggestionScanDoesNotDetachHistory) {
    const QString body = functionBody(
        tw(), QStringLiteral("void TerminalWidget::updateSuggestion()"));
    ASSERT_FALSE(body.isEmpty()) << "updateSuggestion not found";
    EXPECT_TRUE(body.contains(QStringLiteral("historyMatch(m_historyEntries,")))
        << "updateSuggestion must scan through historyMatch, which takes the "
           "history by const reference, so its range-for cannot detach";
    EXPECT_FALSE(body.contains(QStringLiteral(": m_historyEntries)")))
        << "updateSuggestion still range-fors the member directly";
    EXPECT_FALSE(functionBody(tw(), QStringLiteral(
        "QString TerminalWidget::historyMatch(const QStringList &history,")).isEmpty())
        << "historyMatch no longer takes the history by const reference";
}

// INV-7 (ANTS-5077) — painting touches the highlight span cache only when
// highlight rules exist. ANTS-6179 moved the lookup into highlightSpansForLine.
TEST(TerminalWidgetHotPathPerf, Inv7NoHighlightCacheWithoutRules) {
    const QString body = functionBody(
        tw(), QStringLiteral("TerminalWidget::highlightSpansForLine(int globalLine) const"));
    ASSERT_FALSE(body.isEmpty()) << "highlightSpansForLine not found";
    const int guard = body.indexOf(QStringLiteral("if (!m_highlightRules.empty())"));
    const int find = body.indexOf(QStringLiteral("m_hlSpanCache.find("));
    ASSERT_GE(guard, 0) << "highlight-rules guard missing";
    ASSERT_GE(find, 0) << "highlight span cache lookup missing";
    EXPECT_LT(guard, find)
        << "highlightSpansForLine looks up (and fills) the highlight cache before checking "
           "for rules, adding an entry per painted line with no rules";
}

// INV-8 (ANTS-5077) — the pre-scaled background is drawn through a source
// rect, not stretched onto the widget. ANTS-6179 moved the draw into
// paintBackgroundImage.
TEST(TerminalWidgetHotPathPerf, Inv8BackgroundNotStretched) {
    const QString body = functionBody(
        tw(), QStringLiteral("void TerminalWidget::paintBackgroundImage("));
    ASSERT_FALSE(body.isEmpty()) << "paintBackgroundImage not found";
    EXPECT_FALSE(body.contains(QStringLiteral("p.drawImage(rect(), m_backgroundImage);")))
        << "the background image is stretched onto rect() every paint";
    EXPECT_TRUE(body.contains(QStringLiteral("p.drawImage(rect(), m_backgroundImage,")));
}

// INV-9 (ANTS-5077) — the key-press debug log records no typed text.
TEST(TerminalWidgetHotPathPerf, Inv9KeyLogRecordsNoText) {
    const QString body = functionBody(
        tw(), QStringLiteral("void TerminalWidget::keyPressEvent("));
    ASSERT_FALSE(body.isEmpty()) << "keyPressEvent not found";
    EXPECT_FALSE(body.contains(QStringLiteral("text=%s")))
        << "the key-press log still records the typed text";
    EXPECT_TRUE(body.contains(QStringLiteral("text_len=")));
}

// INV-10 (ANTS-5077) — displayed command durations are clamped at zero.
TEST(TerminalWidgetHotPathPerf, Inv10DurationNeverNegative) {
    const QString src = tw();
    ASSERT_FALSE(src.isEmpty());
    EXPECT_FALSE(src.contains(QStringLiteral("commandEndMs -")))
        << "a command duration is computed outside formatCommandDuration";
    // Both display sites format through the one function that clamps.
    EXPECT_EQ(src.count(QStringLiteral(
                  "formatCommandDuration(pr.commandStartMs, pr.commandEndMs)")), 2);
    const QString format = functionBody(
        src, QStringLiteral("QString formatCommandDuration(qint64 startMs, qint64 endMs)"));
    EXPECT_TRUE(format.contains(QStringLiteral("qMax<qint64>(0, endMs - startMs)")))
        << "formatCommandDuration no longer clamps at zero";
}

// INV-11 (ANTS-5078, ANTS-6178) — search, bookmark and prompt navigation
// move the view only through scrollToGlobalLine, which updates the bar.
TEST(TerminalWidgetHotPathPerf, Inv11NavigationUpdatesScrollBar) {
    const QString src = tw();
    const QString helper =
        functionBody(src, QStringLiteral("void TerminalWidget::scrollToGlobalLine(int line)"));
    ASSERT_FALSE(helper.isEmpty()) << "scrollToGlobalLine not found";
    EXPECT_TRUE(helper.contains(QStringLiteral("updateScrollBar()")))
        << "scrollToGlobalLine moves the view without updating the scroll bar";
    for (const char *sig : {"void TerminalWidget::scrollToMatch()",
                            "void TerminalWidget::nextBookmark()",
                            "void TerminalWidget::prevBookmark()",
                            "void TerminalWidget::navigatePrompt(int direction)"}) {
        const QString body = functionBody(src, QString::fromLatin1(sig));
        ASSERT_FALSE(body.isEmpty()) << sig << " not found";
        EXPECT_TRUE(body.contains(QStringLiteral("scrollToGlobalLine(")))
            << sig << " does not move the view through scrollToGlobalLine";
        EXPECT_FALSE(body.contains(QStringLiteral("m_scrollOffset =")))
            << sig << " sets the view offset itself, skipping the scroll bar update";
    }
}

// INV-12 (ANTS-5078) — the right-click menu bounds the selection before
// building its text.
TEST(TerminalWidgetHotPathPerf, Inv12RightClickBoundsSelectionFirst) {
    const QString body = functionBody(
        tw(), QStringLiteral("void TerminalWidget::contextMenuEvent("));
    ASSERT_FALSE(body.isEmpty()) << "contextMenuEvent not found";
    // ANTS-6654 — the bound counts lines; a cell bound hid Search Web for a
    // short selection on a wide pane.
    const int bound = body.indexOf(QStringLiteral("selLines <= 200"));
    const int text = body.indexOf(QStringLiteral("selectedText()"));
    ASSERT_GE(bound, 0) << "no line bound before the Search Web text";
    ASSERT_GE(text, 0);
    EXPECT_LT(bound, text);
    EXPECT_FALSE(body.contains(QStringLiteral("selCellBound")))
        << "the Search Web bound still counts cells";
}

// INV-13 (ANTS-5078) — recording decodes UTF-8 with a stateful decoder.
TEST(TerminalWidgetHotPathPerf, Inv13RecordingDecodesAcrossBatches) {
    const QString body = functionBody(
        tw(), QStringLiteral("void TerminalWidget::recordBatchOutput("));
    ASSERT_FALSE(body.isEmpty()) << "recordBatchOutput not found";
    EXPECT_TRUE(body.contains(QStringLiteral("m_recordDecoder.decode(")));
    EXPECT_FALSE(body.contains(QStringLiteral("QString::fromUtf8(batch->rawBytes)")))
        << "recording decodes each batch alone, so a split sequence becomes U+FFFD";
}

// INV-14 (ANTS-5078) — rich copy merges same-style runs and has a size cap.
TEST(TerminalWidgetHotPathPerf, Inv14RichCopyMergesRunsAndCaps) {
    const QString body = functionBody(
        tw(), QStringLiteral("void TerminalWidget::copySelectionRich("));
    ASSERT_FALSE(body.isEmpty()) << "copySelectionRich not found";
    EXPECT_TRUE(body.contains(QStringLiteral("kRichCopyCellCap")))
        << "rich copy has no cell cap, so Select All builds unbounded HTML";
    EXPECT_TRUE(body.contains(QStringLiteral("flushRun()")))
        << "rich copy writes one span per character instead of per run";
    EXPECT_FALSE(body.contains(QStringLiteral(".arg(style, ch.toHtmlEscaped())")))
        << "the per-character span is still there";
}

// INV-15 (ANTS-5078) — a trigger rule on a completed line marks the span caches
// for the next paint instead of invalidating them in the middle of a batch.
TEST(TerminalWidgetHotPathPerf, Inv15LineTriggerDefersCacheInvalidation) {
    const QString body = functionBody(
        tw(), QStringLiteral("void TerminalWidget::onGridLineCompleted("));
    ASSERT_FALSE(body.isEmpty()) << "onGridLineCompleted not found";
    EXPECT_FALSE(body.contains(QStringLiteral("invalidateSpanCaches(")))
        << "a line trigger clears the dirty flags mid-batch, so rows written "
           "later in the batch keep stale URL and highlight spans";
    EXPECT_TRUE(body.contains(QStringLiteral("m_spanCacheDirty = true")))
        << "a line trigger does not mark the span caches for the next paint";
}

// INV-16 (ANTS-5078) — autocomplete matches the typed command, not the prompt.
TEST(TerminalWidgetHotPathPerf, Inv16SuggestionSkipsThePrompt) {
    const QString body = functionBody(
        tw(), QStringLiteral("void TerminalWidget::updateSuggestion()"));
    ASSERT_FALSE(body.isEmpty()) << "updateSuggestion not found";
    EXPECT_TRUE(body.contains(QStringLiteral("promptRegions()")))
        << "updateSuggestion does not find the open prompt region";
    EXPECT_TRUE(body.contains(QStringLiteral(
        "pr.commandStartMs > 0 && !pr.hasOutput && cursorLine == pr.endLine")))
        << "a suggestion is offered outside the open command line";
    EXPECT_TRUE(body.contains(QStringLiteral(".mid(pr.commandStartCol)")))
        << "updateSuggestion does not cut the prompt off the line";
    EXPECT_FALSE(body.contains(QStringLiteral("lineText(cursorLine).trimmed()")))
        << "updateSuggestion still matches the whole line, prompt included";
}

// INV-17 (ANTS-6492) — every paint caps the URL and highlight span caches.
TEST(TerminalWidgetHotPathPerf, Inv17SpanCachesAreCapped) {
    const QString body = functionBody(
        tw(), QStringLiteral("void TerminalWidget::paintEvent("));
    ASSERT_FALSE(body.isEmpty()) << "paintEvent not found";
    EXPECT_TRUE(body.contains(QStringLiteral("m_urlSpanCache.size() > kMaxSpanCacheLines")))
        << "paintEvent does not cap the URL span cache";
    EXPECT_TRUE(body.contains(QStringLiteral("m_hlSpanCache.size() > kMaxSpanCacheLines")))
        << "paintEvent does not cap the highlight span cache";
    const int dirtyCheck = body.indexOf(QStringLiteral("if (m_spanCacheDirty)"));
    const int cap = body.indexOf(QStringLiteral("kMaxSpanCacheLines"));
    ASSERT_GE(dirtyCheck, 0) << "paintEvent's dirty check not found";
    EXPECT_GT(cap, dirtyCheck)
        << "the cap must run after the invalidation, outside the dirty check: "
           "scrolling alone does not mark the caches dirty";
    const int invalidate =
        body.indexOf(QStringLiteral("invalidateSpanCaches();"), dirtyCheck);
    ASSERT_GE(invalidate, 0);
    EXPECT_LT(invalidate, cap);
    EXPECT_FALSE(body.mid(dirtyCheck, invalidate - dirtyCheck).contains(QChar('{')))
        << "the dirty check opened braces, which can take the cap inside";
}

// INV-18 (ANTS-7330) — checkTriggers decodes a batch only when an instant
// dispatch rule exists. Every other rule runs per completed line, so with none
// the decode was work no rule read.
TEST(TerminalWidgetHotPathPerf, Inv18TriggerDecodeOnlyForInstantRules) {
    const QString body = functionBody(
        tw(), QStringLiteral("void TerminalWidget::checkTriggers("));
    ASSERT_FALSE(body.isEmpty()) << "checkTriggers not found";
    const int guard = body.indexOf(QStringLiteral("if (!m_hasInstantDispatchRule) return;"));
    const int decode = body.indexOf(QStringLiteral("QString::fromUtf8("));
    ASSERT_GE(decode, 0) << "checkTriggers no longer decodes the batch";
    ASSERT_GE(guard, 0) << "checkTriggers decodes even when no rule is instant";
    EXPECT_LT(guard, decode) << "the instant-rule guard must come before the decode";
}

// INV-19 (ANTS-7330) — typing along a suggestion keeps it without rescanning
// the history, and every answer equals a full scan's.
TEST(TerminalWidgetHotPathPerf, Inv19SuggestionFollowsTypingWithoutRescan) {
    const QStringList history = {QStringLiteral("git status"), QStringLiteral("git stash pop"),
                                 QStringLiteral("gcc -O2 main.c"), QStringLiteral("git"),
                                 QStringLiteral("ls -la")};
    const auto fullScan = [&history](const QString &input) {
        for (const QString &e : history)
            if (e.startsWith(input) && e != input) return e;
        return QString();
    };
    // Typed one key at a time, then a jump to unrelated input. The scans:
    // "gi" (first), "git stas" (leaves "git status"), "git stash pop" (now
    // equal to its match) and "gx" (does not extend "git stash popx").
    const QStringList typed = {
        QStringLiteral("gi"), QStringLiteral("git"), QStringLiteral("git "),
        QStringLiteral("git s"), QStringLiteral("git st"), QStringLiteral("git sta"),
        QStringLiteral("git stas"), QStringLiteral("git stash"),
        QStringLiteral("git stash pop"), QStringLiteral("git stash popx"),
        QStringLiteral("gx"), QStringLiteral("gxy")};
    QString previousInput;
    QString previousMatch;
    int scans = 0;
    for (const QString &input : typed) {
        bool scanned = false;
        const QString match = TerminalWidget::historyMatch(history, input, previousInput,
                                                           previousMatch, &scanned);
        EXPECT_EQ(match, fullScan(input)) << "input: " << input.toStdString();
        if (scanned) ++scans;
        previousInput = input;
        previousMatch = match;
    }
    EXPECT_EQ(scans, 4) << "the history was rescanned on keys that extend the input";
}
