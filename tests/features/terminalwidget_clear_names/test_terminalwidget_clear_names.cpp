// ANTS-7408 — terminalwidget's cell, prompt and quick-select fields say
// what they hold. Contract: spec.md beside this file.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <string>

namespace {

std::string header() {
    return ants_test::stripComments(
        ants_test::slurpFile(std::string(ANTS_SRC_DIR) + "/terminalwidget.h"));
}

}  // namespace

// INV-1
TEST(TerminalWidgetClearNames, CellIsACellPos) {
    const std::string h = header();
    ASSERT_FALSE(h.empty());
    const std::string cellPos = ants_test::regionBetween(h, "struct CellPos {", "};");
    EXPECT_NE(cellPos.find("int line"), std::string::npos) << "CellPos has a line";
    EXPECT_NE(cellPos.find("int col"), std::string::npos) << "CellPos has a col";
    for (const char *decl : {"CellPos pixelToCell(const QPoint &pos) const;",
                             "CellPos m_selStart;", "CellPos m_selEnd;",
                             "CellPos m_lastMouseCell;", "CellPos m_lastClickCell;"})
        EXPECT_NE(h.find(decl), std::string::npos) << decl;
    for (const char *old : {"QPoint pixelToCell(", "QPoint m_selStart", "QPoint m_selEnd",
                            "QPoint m_lastMouseCell", "QPoint m_lastClickCell",
                            "QPoint   start, end;"})
        EXPECT_EQ(h.find(old), std::string::npos) << old << " still holds a cell";
}

// INV-2
TEST(TerminalWidgetClearNames, PromptMarkIsAStruct) {
    const std::string h = header();
    EXPECT_NE(h.find("struct PromptMark {"), std::string::npos);
    EXPECT_NE(h.find("PromptMark m_damagePromptMark;"), std::string::npos);
    EXPECT_EQ(h.find("std::tuple"), std::string::npos) << "an unnamed tuple is back";
}

// INV-3
TEST(TerminalWidgetClearNames, QuickSelectLabelHoldsMatchText) {
    const std::string label =
        ants_test::regionBetween(header(), "struct QuickSelectLabel {", "};");
    ASSERT_FALSE(label.empty()) << "QuickSelectLabel not found";
    EXPECT_NE(label.find("QString matchText;"), std::string::npos);
    EXPECT_EQ(label.find("QString url;"), std::string::npos)
        << "the field also holds SHAs, IPs and emails, not only URLs";
}
