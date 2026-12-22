// Feature-conformance test for spec.md — asserts every SGR set/reset
// pair produces a clean cell on write-after-reset. Links against
// src/terminalgrid.cpp + src/vtparser.cpp directly.
//
// ANTS-1217 Phase 2: migrated from int main()/exit-code to GoogleTest
// TEST() blocks under Suite SgrAttributeReset.

#include "terminalgrid.h"
#include "vtparser.h"

#include <gtest/gtest.h>
#include <string>

namespace {

constexpr int kRows = 24;
constexpr int kCols = 80;

// Thin harness: fresh grid, feed escape sequences, read back the most
// recently written cell's attrs. Returns the cell at row 0, col 0 after
// all feeds — we reset cursor before each sub-test so the cell write
// lands at a predictable location.
struct Probe {
    TerminalGrid grid;
    VtParser parser;

    Probe()
        : grid(kRows, kCols),
          parser([this](const VtAction &a) { grid.processAction(a); }) {}

    void feed(const std::string &s) {
        parser.feed(s.data(), static_cast<int>(s.size()));
    }

    void reset() {
        // ESC [ H = cursor home; ESC [ 2J = clear; ESC [ 0 m = attrs reset.
        feed("\x1b[H\x1b[2J\x1b[0m");
    }

    CellAttrs cellAt(int row, int col) {
        return grid.cellAt(row, col).attrs;
    }
};

// One test pair: setCode, resetCode, human-readable attr name, and a
// pointer to the CellAttrs field being checked.
struct Pair {
    const char *name;
    int setCode;
    int resetCode;
    bool CellAttrs::*field;    // member pointer into CellAttrs
};

void runPair(const Pair &p) {
    Probe probe;
    probe.reset();

    // Set attr, write char, check it's on.
    std::string setSeq = "\x1b[" + std::to_string(p.setCode) + "m";
    probe.feed(setSeq + "X");
    EXPECT_TRUE(probe.cellAt(0, 0).*(p.field))
        << p.name << ": SGR " << p.setCode << " set did not turn attribute on";

    // Reset attr, write char, check it's off.
    std::string resetSeq = "\x1b[" + std::to_string(p.resetCode) + "m";
    probe.feed(resetSeq + "Y");
    EXPECT_FALSE(probe.cellAt(0, 1).*(p.field))
        << p.name << ": SGR " << p.resetCode << " reset left attribute on";
}

}  // namespace

TEST(SgrAttributeReset, Bold) {
    runPair({"bold", 1, 22, &CellAttrs::bold});
}

TEST(SgrAttributeReset, Italic) {
    runPair({"italic", 3, 23, &CellAttrs::italic});
}

TEST(SgrAttributeReset, Underline) {
    runPair({"underline", 4, 24, &CellAttrs::underline});
}

TEST(SgrAttributeReset, Inverse) {
    runPair({"inverse", 7, 27, &CellAttrs::inverse});
}

TEST(SgrAttributeReset, Strikethrough) {
    runPair({"strikethrough", 9, 29, &CellAttrs::strikethrough});
}

TEST(SgrAttributeReset, Dim) {
    runPair({"dim", 2, 22, &CellAttrs::dim});
}

// SGR 24 clears the underline alone.
TEST(SgrAttributeReset, UnderlineResetKeepsBold) {
    Probe probe;
    probe.reset();
    probe.feed("\x1b[1;4mX\x1b[24mY");
    EXPECT_TRUE(probe.cellAt(0, 1).bold);
    EXPECT_FALSE(probe.cellAt(0, 1).underline);
}

TEST(SgrAttributeReset, FullReset) {
    Probe probe;
    probe.reset();

    // Set bold + italic + underline + inverse + strikethrough in one go.
    probe.feed("\x1b[1;3;4;7;9mX");
    const CellAttrs a = probe.cellAt(0, 0);
    EXPECT_TRUE(a.bold && a.italic && a.underline && a.inverse && a.strikethrough)
        << "combined 1;3;4;7;9 did not set all attrs";

    // SGR 0 full reset, then write another char.
    probe.feed("\x1b[0mY");
    const CellAttrs b = probe.cellAt(0, 1);
    EXPECT_FALSE(b.bold || b.italic || b.underline || b.inverse || b.strikethrough)
        << "SGR 0 did not reset all attrs";
}

// ANTS-5130 — a truncated extended-colour operand list must not have its
// operands executed as attribute codes. `38;2` introduces a truecolor
// triple; when the triple is short the colour is abandoned, and the `2`
// that selected it must not fall through to `case 2` (dim). Any emitter
// that sends a short triple reaches this; the leak persists until the
// next SGR 0 or 22, so a whole run of later text renders dim.
TEST(SgrAttributeReset, TruncatedTruecolorDoesNotSetDim) {
    Probe probe;
    probe.reset();

    // Missing green and blue: the triple cannot be read.
    probe.feed("\x1b[38;2;100mX");
    EXPECT_FALSE(probe.cellAt(0, 0).dim)
        << "truncated 38;2 truecolor leaked its selector into SGR 2 (dim)";
}

TEST(SgrAttributeReset, TruncatedTruecolorBackgroundDoesNotSetDim) {
    Probe probe;
    probe.reset();

    probe.feed("\x1b[48;2;100mX");
    EXPECT_FALSE(probe.cellAt(0, 0).dim)
        << "truncated 48;2 truecolor leaked its selector into SGR 2 (dim)";
}

// ANTS-5136 — an extended-colour introducer whose selector is neither 2 nor
// 5 cannot be read either. The selector must not run as an attribute code:
// before the fix `38;1` applied bold, `48;3` italic and `58;7` inverse.
TEST(SgrAttributeReset, UnknownForegroundSelectorIsNotAnAttribute) {
    Probe probe;
    probe.reset();
    probe.feed("\x1b[38;1mX");
    EXPECT_FALSE(probe.cellAt(0, 0).bold)
        << "38 with selector 1 ran the selector as SGR 1 (bold)";
}

TEST(SgrAttributeReset, UnknownBackgroundSelectorIsNotAnAttribute) {
    Probe probe;
    probe.reset();
    probe.feed("\x1b[48;3mX");
    EXPECT_FALSE(probe.cellAt(0, 0).italic)
        << "48 with selector 3 ran the selector as SGR 3 (italic)";
}

TEST(SgrAttributeReset, UnknownUnderlineColourSelectorIsNotAnAttribute) {
    Probe probe;
    probe.reset();
    probe.feed("\x1b[58;7mX");
    EXPECT_FALSE(probe.cellAt(0, 0).inverse)
        << "58 with selector 7 ran the selector as SGR 7 (inverse)";
}

// ANTS-5215 — a CSI ending in `m` with a private marker is not SGR.
// `CSI > 4 ; 2 m` is XTMODKEYS (set modifyOtherKeys to level 2), which
// Claude Code sends at startup; read as SGR it applied underline (4) and
// dim (2). Claude Code then writes typed characters with no SGR of their
// own, so they took the leaked dim until a full-line redraw.
TEST(SgrAttributeReset, ModifyOtherKeysSetIsNotSgr) {
    Probe probe;
    probe.reset();
    probe.feed("\x1b[>4;2mX");
    EXPECT_FALSE(probe.cellAt(0, 0).dim)
        << "CSI > 4;2 m (XTMODKEYS) ran its 2 as SGR 2 (dim)";
    EXPECT_FALSE(probe.cellAt(0, 0).underline)
        << "CSI > 4;2 m (XTMODKEYS) ran its 4 as SGR 4 (underline)";
}

TEST(SgrAttributeReset, ModifyOtherKeysResetIsNotSgr) {
    Probe probe;
    probe.reset();
    probe.feed("\x1b[>4mX");
    EXPECT_FALSE(probe.cellAt(0, 0).underline)
        << "CSI > 4 m (XTMODKEYS reset) ran its 4 as SGR 4 (underline)";
}

TEST(SgrAttributeReset, ModifyKeysQueryIsNotSgr) {
    Probe probe;
    probe.reset();
    probe.feed("\x1b[?4mX");
    EXPECT_FALSE(probe.cellAt(0, 0).underline)
        << "CSI ? 4 m (XTQMODKEYS) ran its 4 as SGR 4 (underline)";
}

// The guard must not reach real SGR: a marker-free sequence still applies.
TEST(SgrAttributeReset, PlainSgrStillAppliesAfterMarkedSequence) {
    Probe probe;
    probe.reset();
    probe.feed("\x1b[>4;2m\x1b[2mX");
    EXPECT_TRUE(probe.cellAt(0, 0).dim)
        << "a plain SGR 2 after an XTMODKEYS sequence no longer set dim";
}
