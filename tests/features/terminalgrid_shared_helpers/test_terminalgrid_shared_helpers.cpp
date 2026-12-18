// ANTS-7405 — terminalgrid builds blanks, resets the pen and spends quotas
// in one place each. Contract: spec.md beside this file.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <string>

namespace {

std::string gridSource() {
    return ants_test::stripComments(ants_test::slurpFile(SRC_TERMINALGRID_CPP_PATH));
}

}  // namespace

// INV-1
TEST(TerminalGridSharedHelpers, OneBlankCellBuilder) {
    const std::string src = gridSource();
    ASSERT_FALSE(src.empty());
    EXPECT_EQ(ants_test::countOccurrences(src, "Cell blankCell(const QColor &fg, const QColor &bg)"), 1u);
    EXPECT_EQ(ants_test::countOccurrences(src, "Cell TerminalGrid::erasedCell() const"), 1u);
    EXPECT_EQ(src.find("CellAttrs{}"), std::string::npos)
        << "a blank or pen is built by hand again";
}

// INV-2
TEST(TerminalGridSharedHelpers, OnePenReset) {
    const std::string src = gridSource();
    EXPECT_EQ(ants_test::countOccurrences(src, "CellAttrs TerminalGrid::defaultPen() const"), 1u);
    EXPECT_GE(ants_test::countOccurrences(src, "m_currentAttrs = defaultPen();"), 4u)
        << "the constructor, DECSTR and both SGR 0 forms reset the pen";
}

// INV-3
TEST(TerminalGridSharedHelpers, OneMinuteQuota) {
    const std::string src = gridSource();
    EXPECT_EQ(src.find("60'000"), std::string::npos)
        << "a quota rolls its own one-minute window";
    EXPECT_EQ(ants_test::countOccurrences(src, ".takeMinute("), 3u)
        << "OSC 52, SetUserVar and notifications each spend through takeMinute";
}
