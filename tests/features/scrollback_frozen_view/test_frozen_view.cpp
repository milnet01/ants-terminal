// Feature-conformance test for spec.md — locks the 0.6.33 frozen-view
// invariant: while the user is scrolled up, the viewport content does
// NOT change in response to PTY output, INCLUDING cursor-positioned
// overwrites on screen rows that the viewport overlaps.
//
// This is the final piece of the scrollback-stability puzzle. The
// 0.6.25 test (tests/features/scrollback_redraw/test_viewport_stable.cpp)
// covers the deep-scroll case (viewport entirely in scrollback); this
// test covers the partial-overlap case that 0.6.25's spec had to
// document as a "partial guarantee" because the anchor logic couldn't
// reach screen-row content.
//
// Source-level assertions: updateScrollBar fires captureScreenSnapshot /
// clearScreenSnapshot at the right transitions, and recalcGridSize clears the
// snapshot on resize. test_frozen_view_widget.cpp drives the real widget.
//
// ANTS-1217 Phase 2: migrated to GoogleTest TEST() blocks under Suite
// ScrollbackFrozenView.

#include "../../_support/srcgrep.h"

#include <QFile>
#include <QRegularExpression>
#include <QString>

#include <gtest/gtest.h>

namespace {

QString readSource(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    return QString::fromUtf8(f.readAll());
}

// ANTS-1468 — delegate to the shared string/comment-aware extractor.
QString extractFunctionBody(const QString &src, const QString &signature) {
    return QString::fromStdString(ants_test::slurpFunctionBody(
        src.toStdString(), signature.toStdString()));
}

}  // namespace

// Source-level: TerminalWidget::updateScrollBar must call
// captureScreenSnapshot on the 0 → >0 transition and
// clearScreenSnapshot on the >0 → 0 transition.
TEST(ScrollbackFrozenView, UpdateScrollBarTransitionsSnapshot) {
    const QString src = readSource(QStringLiteral(SRC_TERMINALWIDGET_CPP_PATH));
    ASSERT_FALSE(src.isEmpty()) << "could not read terminalwidget.cpp";

    const QString body = extractFunctionBody(
        src, QStringLiteral("void TerminalWidget::updateScrollBar()"));
    ASSERT_FALSE(body.isEmpty()) << "updateScrollBar not found";

    EXPECT_TRUE(body.contains(QStringLiteral("captureScreenSnapshot")))
        << "updateScrollBar does not call captureScreenSnapshot — 0→>0 "
           "scroll-offset transition no longer freezes the viewport";
    EXPECT_TRUE(body.contains(QStringLiteral("clearScreenSnapshot")))
        << "updateScrollBar does not call clearScreenSnapshot — >0→0 "
           "scroll-offset transition does not discard the snapshot";
}

// Resize must clear the snapshot — dimensions no longer match the grid.
TEST(ScrollbackFrozenView, ResizeClearsSnapshot) {
    const QString src = readSource(QStringLiteral(SRC_TERMINALWIDGET_CPP_PATH));
    ASSERT_FALSE(src.isEmpty());

    const QString body = extractFunctionBody(
        src, QStringLiteral("void TerminalWidget::recalcGridSize()"));
    ASSERT_FALSE(body.isEmpty()) << "recalcGridSize not found";

    EXPECT_TRUE(body.contains(QStringLiteral("clearScreenSnapshot")))
        << "recalcGridSize does not call clearScreenSnapshot on resize — "
           "stale snapshots with wrong dimensions persist";
}

// Screen-row reads must come from the snapshot when it is populated.
// globalRow resolves every line for cellAtGlobal, combiningAt and the paint.
TEST(ScrollbackFrozenView, CellAtGlobalHonorsSnapshot) {
    const QString src = readSource(QStringLiteral(SRC_TERMINALWIDGET_CPP_PATH));
    ASSERT_FALSE(src.isEmpty());

    const QString body = extractFunctionBody(
        src, QStringLiteral("TerminalWidget::GlobalRow TerminalWidget::globalRow"));
    ASSERT_FALSE(body.isEmpty()) << "globalRow not found";

    EXPECT_TRUE(body.contains(QStringLiteral("m_frozenScreenRows")))
        << "globalRow does not read from m_frozenScreenRows — snapshot "
           "is captured but never consulted by the paint path";
}
