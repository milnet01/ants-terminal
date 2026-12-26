// Feature-conformance test for spec.md (ANTS-1198) — per-style
// font setters must disable kerning. Source-grep test, no Qt
// runtime needed.

#include "../../_support/expect.h"

#include <cstdio>
#include <regex>
#include <string>
#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#ifndef SRC_TERMINALWIDGET_CPP_PATH
#  error "SRC_TERMINALWIDGET_CPP_PATH compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {




// Slice from "void TerminalWidget::<setter>(" up to the first
// top-level closing brace.
std::string extractSetterBody(const std::string &src, const std::string &setter) {
    return ants_test::slurpFunctionBody(src, "void TerminalWidget::" + setter + "(");
}

bool contains(const std::string &h, const std::string &n) {
    return h.find(n) != std::string::npos;
}

}  // namespace

TEST(StyledFontKerningOff, Main) {
    expect_reset();
    const std::string src = ants_test::slurpFile(SRC_TERMINALWIDGET_CPP_PATH);

    {
        const std::string body = extractSetterBody(src, "setBoldFontFamily");
        expect(!body.empty(), "extract/setBoldFontFamily-body-found");
        expect(contains(body, "m_fontBold.setKerning(false)"),
               "I1/setBoldFontFamily-disables-kerning");
    }
    {
        const std::string body = extractSetterBody(src, "setItalicFontFamily");
        expect(!body.empty(), "extract/setItalicFontFamily-body-found");
        expect(contains(body, "m_fontItalic.setKerning(false)"),
               "I2/setItalicFontFamily-disables-kerning");
    }
    {
        const std::string body = extractSetterBody(src, "setBoldItalicFontFamily");
        expect(!body.empty(), "extract/setBoldItalicFontFamily-body-found");
        expect(contains(body, "m_fontBoldItalic.setKerning(false)"),
               "I3/setBoldItalicFontFamily-disables-kerning");
    }

    ASSERT_EQ(0, expect_finish());
    std::fprintf(stderr, "\nall invariants hold\n");
    return;
}

