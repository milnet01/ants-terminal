// Feature-conformance test for spec.md — ANTS-1326.
//
// Source-grep test: enforces that TerminalWidget's scroll-to-bottom
// chip carries its own ID-scoped stylesheet with explicit padding /
// min-width / max-width overrides, so the app-wide QPushButton
// cascade can't inflate the chip's painted size and clip it past
// the widget's right edge.

#include "../../_support/expect.h"

#include <string>
#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#ifndef SRC_TERMINALWIDGET_CPP_PATH
#  error "SRC_TERMINALWIDGET_CPP_PATH compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {




bool contains(const std::string &h, const std::string &n) {
    return h.find(n) != std::string::npos;
}

}  // namespace

TEST(ScrollToBottomChipSize, Main) {
    expect_reset();
    const std::string src = ants_test::slurpFile(SRC_TERMINALWIDGET_CPP_PATH);

    // I-1: setObjectName binds the chip with the ID the stylesheet
    // selectors will rely on.
    expect(contains(src, "m_scrollToBottomBtn->setObjectName(\"scrollToBottomBtn\")"),
           "I-1/objectName-set");

    // I-2: ID-scoped selector. A bare `QPushButton {` inside the
    // chip's stylesheet would inherit from the app-wide cascade.
    expect(contains(src, "QPushButton#scrollToBottomBtn {"),
           "I-2/id-scoped-selector-present");
    expect(contains(src, "QPushButton#scrollToBottomBtn:hover {"),
           "I-2/id-scoped-hover-selector-present");

    // I-3 to I-5: the overrides sit in the chip's own rule. The other chips
    // carry the same literals, so a whole-file search would not see them go.
    const std::string rule = ants_test::regionBetween(
        src, "QPushButton#scrollToBottomBtn {", "}");

    // I-3: explicit padding: 0 override defeats the app rule's
    // `padding: 6px 14px;`.
    expect(contains(rule, " padding: 0;"),
           "I-3/padding-zero-override-present");

    // I-3: explicit min-width: 32px override defeats the app rule's
    // `min-width: 60px;`.
    expect(contains(rule, " min-width: 32px;"),
           "I-3/min-width-32-override-present");

    // I-4: max-width / min-height / max-height for full size pinning.
    expect(contains(rule, " max-width: 32px;"),
           "I-4/max-width-32-override-present");
    expect(contains(rule, " min-height: 32px;"),
           "I-4/min-height-32-override-present");
    expect(contains(rule, " max-height: 32px;"),
           "I-4/max-height-32-override-present");

    // I-2: no bare selector, which would leave the cascade in play.
    const std::string sheet = ants_test::regionBetween(
        src, "void TerminalWidget::styleScrollToBottomButton(",
        "if (m_promptPrevBtn)");
    expect(!sheet.empty() && !contains(sheet, "\"QPushButton {"),
           "I-2/no-bare-QPushButton-selector");

    EXPECT_EQ(0, expect_failures());
}
