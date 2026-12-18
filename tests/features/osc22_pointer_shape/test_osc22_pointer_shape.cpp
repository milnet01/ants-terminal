// A program sets the mouse pointer shape with OSC 22 — see spec.md.
// ANTS-7239. INV-1 to INV-5 drive VtParser into a TerminalGrid; INV-6
// source-scrapes terminalwidget.cpp, since a TerminalWidget needs a PTY.

#include "terminalgrid.h"
#include "vtparser.h"
#include "../../_support/srcgrep.h"

#include <gtest/gtest.h>

#include <string>

#ifndef SRC_TERMINALWIDGET_CPP_PATH
#define SRC_TERMINALWIDGET_CPP_PATH ""
#endif

namespace {

struct Harness {
    TerminalGrid grid;
    VtParser parser;
    Harness() : grid(24, 80),
                parser([this](const VtAction &a) { grid.processAction(a); }) {}
    void feed(const std::string &s) { parser.feed(s.data(), static_cast<int>(s.size())); }
    void osc22(const std::string &spec) { feed("\x1b]22;" + spec + "\x1b\\"); }
};

bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

}  // namespace

// INV-1
TEST(Osc22PointerShape, NamesMapToShapes) {
    EXPECT_EQ(TerminalGrid::pointerShapeFromName("pointer"), Qt::PointingHandCursor);
    EXPECT_EQ(TerminalGrid::pointerShapeFromName("hand2"), Qt::PointingHandCursor);
    EXPECT_EQ(TerminalGrid::pointerShapeFromName("text"), Qt::IBeamCursor);
    EXPECT_EQ(TerminalGrid::pointerShapeFromName("xterm"), Qt::IBeamCursor);
    EXPECT_EQ(TerminalGrid::pointerShapeFromName("default"), Qt::ArrowCursor);
    EXPECT_EQ(TerminalGrid::pointerShapeFromName("banana"), std::nullopt);
    EXPECT_EQ(TerminalGrid::pointerShapeFromName(""), std::nullopt);
}

// INV-2
TEST(Osc22PointerShape, SetsTheShape) {
    Harness h;
    EXPECT_EQ(h.grid.pointerShape(), std::nullopt);
    h.osc22("pointer");
    EXPECT_EQ(h.grid.pointerShape(), Qt::PointingHandCursor);
    h.feed("\x1b]22;text\x07");
    EXPECT_EQ(h.grid.pointerShape(), Qt::IBeamCursor) << "a BEL-ended OSC 22 is ignored";
    h.osc22("=crosshair");
    EXPECT_EQ(h.grid.pointerShape(), Qt::CrossCursor);
    h.osc22("nonsense,hand2,text");
    EXPECT_EQ(h.grid.pointerShape(), Qt::PointingHandCursor);
}

// INV-3
TEST(Osc22PointerShape, EmptyNameRestoresTheTerminalPointer) {
    Harness h;
    h.osc22("pointer");
    h.osc22("");
    EXPECT_EQ(h.grid.pointerShape(), std::nullopt);
    h.osc22("pointer");
    h.feed("\x1b]22\x1b\\");
    EXPECT_EQ(h.grid.pointerShape(), std::nullopt);
}

// INV-4
TEST(Osc22PointerShape, WhatIsNotUnderstoodChangesNothing) {
    Harness h;
    h.osc22("pointer");
    for (const std::string spec : {"banana", ">text", "<", "?text", "a,b,c"}) {
        h.osc22(spec);
        EXPECT_EQ(h.grid.pointerShape(), Qt::PointingHandCursor) << spec;
    }
    h.osc22(std::string(257, ',') + "text");
    EXPECT_EQ(h.grid.pointerShape(), Qt::PointingHandCursor) << "an oversized spec was scanned";
}

// INV-5
TEST(Osc22PointerShape, ResetAndPromptClearIt) {
    Harness h;
    h.osc22("pointer");
    h.feed("\x1b" "c");
    EXPECT_EQ(h.grid.pointerShape(), std::nullopt) << "RIS kept the shape";
    h.osc22("pointer");
    h.feed("\x1b]133;A\x07");
    EXPECT_EQ(h.grid.pointerShape(), std::nullopt) << "a new prompt kept the shape";
}

// INV-6
TEST(Osc22PointerShape, WidgetShowsTheShape) {
    const std::string src =
        ants_test::stripComments(ants_test::slurpFile(SRC_TERMINALWIDGET_CPP_PATH));
    ASSERT_FALSE(src.empty()) << "SRC_TERMINALWIDGET_CPP_PATH not readable";
    const std::string rest =
        ants_test::slurpFunctionBody(src, "Qt::CursorShape TerminalWidget::restingCursor(");
    ASSERT_FALSE(rest.empty()) << "restingCursor not found";
    EXPECT_TRUE(contains(rest, "m_grid->pointerShape().value_or(Qt::IBeamCursor)"));

    const std::string batch = ants_test::slurpFunctionBody(src, "void TerminalWidget::noteBatchOutput(");
    ASSERT_FALSE(batch.empty());
    EXPECT_TRUE(contains(batch, "restingCursor()"));
}
