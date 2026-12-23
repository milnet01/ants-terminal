// Feature-conformance test for spec.md (ANTS-1998) — the VtParser Escape
// state catch-all. A byte ≥ 0x7F after ESC must abort the sequence to
// Ground, not leave the parser stuck so the next byte is mis-consumed as
// an ESC final.
//
// In-process: drives the scalar VtParser and records every VtAction.

#include "vtparser.h"

#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace {

std::vector<VtAction> collectActions(const std::string &bytes) {
    std::vector<VtAction> out;
    VtParser p([&out](const VtAction &a) { out.push_back(a); });
    p.feed(bytes.data(), static_cast<int>(bytes.size()));
    return out;
}

int countByType(const std::vector<VtAction> &v, VtAction::Type t) {
    int n = 0;
    for (const auto &a : v) if (a.type == t) ++n;
    return n;
}

bool sawChar(const std::vector<VtAction> &v, char c) {
    for (const auto &a : v) {
        if (a.type != VtAction::Print) continue;
        if (a.printRun && a.printRunLen > 0) {
            for (int i = 0; i < a.printRunLen; ++i)
                if (a.printRun[i] == c) return true;
        }
        if (a.codepoint == static_cast<uint32_t>(static_cast<unsigned char>(c)))
            return true;
    }
    return false;
}

const char ESC = '\x1B';
const char DEL = '\x7F';

// INV-1 — ESC + DEL aborts the escape; the following 'M' is printed as text
// (NOT consumed as an ESC final / RI). Pre-fix the parser stayed in Escape
// after DEL and dispatched EscDispatch('M').
TEST(VtEscapeRecovery, Inv1DelAfterEscAbortsToGround) {
    std::string s;
    s += ESC; s += DEL; s += 'M';
    const auto a = collectActions(s);

    EXPECT_EQ(countByType(a, VtAction::EscDispatch), 0)
        << "DEL must abort the escape; 'M' must not become an ESC final";
    EXPECT_TRUE(sawChar(a, 'M'))
        << "'M' must Print as Ground text after the aborted escape";
}

// INV-2 — a well-formed escape still dispatches: ESC M (RI) → one
// EscDispatch with final 'M', and 'M' is NOT printed. Guards against the
// catch-all swallowing the normal 0x30-0x7E final path.
TEST(VtEscapeRecovery, Inv2WellFormedEscStillDispatches) {
    std::string s;
    s += ESC; s += 'M';
    const auto a = collectActions(s);

    ASSERT_EQ(countByType(a, VtAction::EscDispatch), 1)
        << "ESC M (RI) must still dispatch as an escape final";
    EXPECT_FALSE(sawChar(a, 'M')) << "the final byte must not also Print";
}

// INV-3 — SGR's empty parameter after a ';' is 0, as xterm reads it, so
// `CSI 1;m` is bold then reset. A ':' left open, and other CSI finals, get
// no extra parameter.
TEST(VtEscapeRecovery, Inv3SgrTrailingEmptyParameterIsZero) {
    const auto params = [](const std::string &tail) {
        const auto a = collectActions(std::string(1, ESC) + "[" + tail);
        for (const auto &act : a)
            if (act.type == VtAction::CsiDispatch) return act.params;
        ADD_FAILURE() << "no CSI dispatched for " << tail;
        return decltype(VtAction::params){};
    };
    using Params = decltype(VtAction::params);
    EXPECT_EQ(params("1;m"), (Params{1, 0}));
    EXPECT_EQ(params("1m"), (Params{1}));
    EXPECT_EQ(params("m"), (Params{}));
    EXPECT_EQ(params("4:m"), (Params{4}));
    EXPECT_EQ(params("2;J"), (Params{2}));

    // A colour's missing operand stays missing; a complete colour does not
    // swallow the reset after it.
    EXPECT_EQ(params("38;5;m"), (Params{38, 5}));
    EXPECT_EQ(params("1;48;2;10;20;m"), (Params{1, 48, 2, 10, 20}));
    EXPECT_EQ(params("58;m"), (Params{58}));
    EXPECT_EQ(params("38;5;7;m"), (Params{38, 5, 7, 0}));
    EXPECT_EQ(params("38:2::1:2:38;m"), (Params{38, 2, 0, 1, 2, 38, 0}));

    // At the 32-parameter cap the list is kept as it is.
    std::string full = "1";
    for (int i = 1; i < 32; ++i) full += ";1";
    for (const auto &act : collectActions(std::string(1, ESC) + "[" + full + ";m"))
        EXPECT_FALSE(act.type == VtAction::CsiDispatch && act.paramsTruncated);
}

}  // namespace
