// ANTS-7411 — the tab bar's hand-kept values are named and tied to their
// sources. Contract: spec.md beside this file.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "coloredtabbar.h"

#include <QSet>
#include <regex>
#include <string>

#ifndef SRC_THEMEDSTYLESHEET_CPP_PATH
#error "SRC_THEMEDSTYLESHEET_CPP_PATH compile definition required"
#endif
#ifndef SRC_COLOREDTABBAR_H_PATH
#error "SRC_COLOREDTABBAR_H_PATH compile definition required"
#endif

// INV-1
TEST(TabBarNamedValues, FamilyCountCoversThePalette) {
    const auto &pal = ColoredTabBar::palette();
    QSet<int> families;
    for (const auto &e : pal) {
        EXPECT_GE(e.family, 0) << e.name.toStdString();
        EXPECT_LT(e.family, ColoredTabBar::kFamilyCount) << e.name.toStdString();
        families.insert(e.family);
    }
    EXPECT_EQ(families.size(), ColoredTabBar::kFamilyCount) << "a family has no colour";
    const QList<QColor> cycle = ColoredTabBar::distinctColors(int(pal.size()));
    QSet<QRgb> seen;
    for (const QColor &c : cycle) seen.insert(c.rgba());
    EXPECT_EQ(seen.size(), pal.size()) << "the family cycle skips or repeats a colour";
}

// INV-2
TEST(TabBarNamedValues, DotPaddingIsTheStylesheets) {
    const std::string css = ants_test::slurpFile(SRC_THEMEDSTYLESHEET_CPP_PATH);
    std::smatch m;
    ASSERT_TRUE(std::regex_search(css, m, std::regex(
        R"(QTabBar::tab \{[^}]*padding: \d+px \d+px \d+px (\d+)px)")))
        << "QTabBar::tab padding not found";
    EXPECT_EQ(std::stoi(m[1].str()), ColoredTabBar::kTabLeftPadding);
}

// INV-3
TEST(TabBarNamedValues, TextColourSetterSaysWhatItSets) {
    const std::string hdr = ants_test::stripComments(ants_test::slurpFile(SRC_COLOREDTABBAR_H_PATH));
    EXPECT_NE(hdr.find("void setTabTextColors("), std::string::npos);
    EXPECT_EQ(hdr.find("setCloseGlyphColors"), std::string::npos);
}
