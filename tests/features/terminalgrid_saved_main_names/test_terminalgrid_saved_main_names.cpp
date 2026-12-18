// ANTS-7406 — terminalgrid's saved-main-screen fields and its row writer
// are named for what they do. Contract: spec.md beside this file.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <regex>
#include <string>

namespace {

std::string gridSource(const char *name) {
    return ants_test::stripComments(
        ants_test::slurpFile(std::string(ANTS_SRC_DIR) + "/" + name));
}

}  // namespace

// INV-1
TEST(TerminalGridSavedMainNames, SavedMainScreenFieldsAreNamedSo) {
    const std::regex oldName(
        R"(\bm_alt(Screen|CursorRow|CursorCol|ScrollTop|ScrollBottom|)"
        R"(InlineImages|PromptRegions|SavedAttrs|SavedOriginMode|SavedAutoWrap)\b)");
    for (const char *name : {"terminalgrid.h", "terminalgrid.cpp"}) {
        const std::string src = gridSource(name);
        ASSERT_FALSE(src.empty()) << name;
        std::smatch m;
        EXPECT_FALSE(std::regex_search(src, m, oldName))
            << name << " still names the saved main screen " << m.str();
    }
    EXPECT_NE(gridSource("terminalgrid.h").find("std::vector<TermLine> m_savedMainScreen;"),
              std::string::npos);
}

// INV-2
TEST(TerminalGridSavedMainNames, RowWriterIsNamedAndReaderIsConst) {
    const std::string h = gridSource("terminalgrid.h");
    EXPECT_NE(h.find("TermLine &editScreenLine(int row) { ++m_contentRevision;"),
              std::string::npos)
        << "the writable row accessor bumps the revision under a name that says so";
    EXPECT_NE(h.find("const TermLine &screenLine(int row) const {"), std::string::npos)
        << "a read-only row accessor exists";
    EXPECT_EQ(h.find("TermLine &screenLine(int row) {"), std::string::npos)
        << "a non-const screenLine still bumps the revision behind a getter's name";
}
