// ANTS-7407 — terminalgrid's picture decoders live in
// terminalgrid_images.cpp. Contract: spec.md beside this file.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <string>

namespace {

std::string source(const char *name) {
    return ants_test::stripComments(
        ants_test::slurpFile(std::string(ANTS_SRC_DIR) + "/" + name));
}

const char *const kDecoders[] = {
    "void TerminalGrid::handleOscImage(",
    "void TerminalGrid::handleSixel(",
    "void TerminalGrid::handleApc(",
};

}  // namespace

// INV-1
TEST(TerminalGridImageDecodersFile, DecodersHaveTheirOwnFile) {
    const std::string grid = source("terminalgrid.cpp");
    const std::string images = source("terminalgrid_images.cpp");
    ASSERT_FALSE(grid.empty());
    ASSERT_FALSE(images.empty()) << "src/terminalgrid_images.cpp is missing";
    for (const char *def : kDecoders) {
        EXPECT_EQ(ants_test::countOccurrences(images, def), 1u) << def;
        EXPECT_EQ(grid.find(def), std::string::npos) << def << " is back in terminalgrid.cpp";
    }
}

// INV-2
TEST(TerminalGridImageDecodersFile, DcsHandsSixelOver) {
    const std::string body = ants_test::slurpFunctionBody(
        source("terminalgrid.cpp"), "void TerminalGrid::handleDcs(");
    ASSERT_FALSE(body.empty()) << "handleDcs left terminalgrid.cpp";
    EXPECT_NE(body.find("payload[0] == '$' && payload[1] == 'q'"), std::string::npos)
        << "handleDcs no longer answers DECRQSS itself";
    EXPECT_NE(body.find("handleSixel(payload);"), std::string::npos);
}
