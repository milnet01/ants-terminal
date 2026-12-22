// Feature test: VT-parser Print-run coalescing preserves grid state.
// See spec.md for the contract. Fails non-zero with diagnostic output if
// the coalesced SIMD + handleAsciiPrintRun path diverges from the scalar
// handlePrint path on any cell, cursor position, or delayed-wrap state.

#include "terminalgrid.h"
#include "vtparser.h"

#include <cstdint>
#include <cstdio>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace {

void feedBytes(TerminalGrid &grid, const std::string &bytes, bool oneByteAtATime) {
    VtParser p([&grid, oneByteAtATime](const VtAction &a) {
        // A one-byte feed still emits a run of one, which takes the fast
        // path. Split every run so the reference grid runs handlePrint.
        if (oneByteAtATime && a.type == VtAction::Print) {
            forEachPrintCodepoint(a, [&grid](uint32_t cp) {
                VtAction one;
                one.codepoint = cp;
                grid.processAction(one);
            });
        } else {
            grid.processAction(a);
        }
    });
    if (oneByteAtATime) {
        for (char c : bytes) p.feed(&c, 1);
    } else {
        p.feed(bytes.data(), static_cast<int>(bytes.size()));
    }
}

struct GridDiff {
    std::vector<std::string> lines;
    bool empty() const { return lines.empty(); }
    void add(std::string s) { lines.push_back(std::move(s)); }
};

// Compare two grids cell-by-cell and cursor-wise. Probe the delayed-wrap
// flag indirectly by feeding one extra 'x' into each grid and comparing
// the post-probe cursor — if wrapNext differs between the two grids, the
// probe byte will land in different cells.
GridDiff diffGrids(const TerminalGrid &a, const TerminalGrid &b,
                   const std::string &caseName) {
    GridDiff diff;
    if (a.rows() != b.rows() || a.cols() != b.cols()) {
        char buf[128];
        std::snprintf(buf, sizeof(buf),
                      "[%s] dim mismatch: a=%dx%d b=%dx%d",
                      caseName.c_str(), a.rows(), a.cols(), b.rows(), b.cols());
        diff.add(buf);
        return diff;
    }
    if (a.cursorRow() != b.cursorRow() || a.cursorCol() != b.cursorCol()) {
        char buf[128];
        std::snprintf(buf, sizeof(buf),
                      "[%s] cursor mismatch: a=(%d,%d) b=(%d,%d)",
                      caseName.c_str(),
                      a.cursorRow(), a.cursorCol(),
                      b.cursorRow(), b.cursorCol());
        diff.add(buf);
    }
    for (int r = 0; r < a.rows(); ++r) {
        if (a.screenCombining(r) != b.screenCombining(r))
            diff.add("[" + caseName + "] row " + std::to_string(r)
                     + " combining marks differ");
        for (int c = 0; c < a.cols(); ++c) {
            const Cell &ca = a.cellAt(r, c);
            const Cell &cb = b.cellAt(r, c);
            if (ca.codepoint != cb.codepoint
                || ca.isWideChar != cb.isWideChar
                || ca.isWideCont != cb.isWideCont) {
                char buf[160];
                std::snprintf(buf, sizeof(buf),
                              "[%s] cell(%d,%d) mismatch: a={cp=0x%x w=%d wc=%d} "
                              "b={cp=0x%x w=%d wc=%d}",
                              caseName.c_str(), r, c,
                              ca.codepoint, ca.isWideChar, ca.isWideCont,
                              cb.codepoint, cb.isWideChar, cb.isWideCont);
                diff.add(buf);
            }
            const CellAttrs &x = ca.attrs, &y = cb.attrs;
            if (!(x.fg == y.fg && x.bg == y.bg) || x.bold != y.bold
                || x.italic != y.italic || x.underline != y.underline
                || !(x.underlineColor == y.underlineColor)
                || x.underlineStyle != y.underlineStyle
                || x.inverse != y.inverse || x.dim != y.dim
                || x.strikethrough != y.strikethrough)
                diff.add("[" + caseName + "] cell(" + std::to_string(r) + ","
                         + std::to_string(c) + ") attributes differ");
        }
    }
    return diff;
}

// Feed a probe 'x' through each grid and compare cursor afterwards.
// This indirectly checks that both grids have the same m_wrapNext state.
bool wrapNextProbeMatches(const std::string &input,
                          const std::string &caseName,
                          std::string &errOut) {
    TerminalGrid gBulk(24, 80);
    TerminalGrid gScalar(24, 80);
    feedBytes(gBulk, input, false);
    feedBytes(gScalar, input, true);
    feedBytes(gBulk, "x", false);
    feedBytes(gScalar, "x", true);
    if (gBulk.cursorRow() != gScalar.cursorRow()
        || gBulk.cursorCol() != gScalar.cursorCol()) {
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "[%s] wrapNext probe divergence: bulk=(%d,%d) scalar=(%d,%d)",
                      caseName.c_str(),
                      gBulk.cursorRow(), gBulk.cursorCol(),
                      gScalar.cursorRow(), gScalar.cursorCol());
        errOut = buf;
        return false;
    }
    return true;
}

int runCase(const std::string &caseName, const std::string &input,
            int rows = 24, int cols = 80,
            const std::function<void(TerminalGrid &)> &seed = {}) {
    TerminalGrid gBulk(rows, cols);
    TerminalGrid gScalar(rows, cols);
    if (seed) {
        seed(gBulk);
        seed(gScalar);
    }
    feedBytes(gBulk, input, false);
    feedBytes(gScalar, input, true);

    GridDiff d = diffGrids(gBulk, gScalar, caseName);
    int fails = 0;
    if (!d.empty()) {
        for (const auto &l : d.lines) std::fprintf(stderr, "%s\n", l.c_str());
        ++fails;
    }
    std::string probeErr;
    if (!wrapNextProbeMatches(input, caseName, probeErr)) {
        std::fprintf(stderr, "%s\n", probeErr.c_str());
        ++fails;
    }
    return fails;
}

} // namespace

TEST(VtparserPrintRunCoalesce, Main) {

    int failures = 0;

    // INV-1: 4 KiB ASCII run.
    {
        std::string buf;
        for (int i = 0; i < 4096; ++i) {
            buf.push_back(static_cast<char>(0x20 + (i % 95)));
        }
        failures += runCase("inv1_4k_ascii", buf);
    }

    // INV-2: CSI at every lane-boundary offset 0..31.
    for (int off = 0; off < 32; ++off) {
        std::string buf(off, 'A');
        buf += "\x1b[31mXYZ\x1b[0m";
        buf.append(60, 'q');
        failures += runCase("inv2_csi_at_offset_" + std::to_string(off), buf);
    }

    // INV-3: run that forces wrap at right edge.
    // 80 cols. Feed 120 bytes of safe ASCII — wraps once.
    {
        std::string buf(120, 'W');
        failures += runCase("inv3_wrap_right_edge", buf);
    }

    // INV-3b: run that lands exactly at the right edge (delayed-wrap sentinel).
    // Feed exactly 80 bytes — cursor should end at col 79 with wrapNext=true.
    // Any further byte (via the probe) should then wrap to row 1 col 0+1.
    {
        std::string buf(80, 'E');
        failures += runCase("inv3b_wrap_exact_80", buf);
    }

    // INV-4: cursor starts mid-row via CUP.
    {
        std::string seedCsi = "\x1b[5;37H";  // row 5, col 37
        std::string runBytes(100, 'M');
        failures += runCase("inv4_cursor_mid_row", seedCsi + runBytes);
    }

    // INV-5: mixed UTF-8 + runs + controls.
    {
        std::string buf = "ASCII ";
        buf += "\xe5\xa5\xbd";  // U+597D (好, CJK, width 2)
        buf += "more\n";
        buf += "tail";
        failures += runCase("inv5_mixed_utf8_controls", buf);
    }

    // INV-6: empty input. Feeding "" is a no-op.
    {
        failures += runCase("inv6_empty", "");
        // An empty run action, which feed() never emits, changes nothing.
        TerminalGrid got(24, 80), untouched(24, 80);
        VtAction emptyRun;
        emptyRun.printRun = "";
        got.processAction(emptyRun);
        for (const auto &l : diffGrids(got, untouched, "inv6_empty_run").lines)
            ADD_FAILURE() << l;
    }

    // INV-7: combining mark is cleared by overwrite.
    // Seed: write 'a' at col 0, then attach combining U+0301 (◌́),
    // then overwrite with an ASCII run. The combining mark on the
    // overwritten cell must be gone in both grids.
    {
        // Emit ASCII 'a' then combining U+0301 (0xCC 0x81 in UTF-8), then
        // position cursor back to col 0 with CUP, then feed the run.
        // U+0301 combining acute accent.
        std::string input;
        input += 'a';
        input += "\xcc\x81";     // U+0301 combining
        input += "\x1b[1;1H";    // CUP back to 1,1
        input.append(20, 'R');   // ASCII run overwriting 'a' and past it
        failures += runCase("inv7_combining_cleared", input);
        for (const bool oneByte : {false, true}) {
            TerminalGrid g(24, 80);
            feedBytes(g, input, oneByte);
            EXPECT_EQ(g.screenCombining(0).count(0), 0u)
                << "the mark survived the overwrite, oneByte=" << oneByte;
        }
    }

    if (failures == 0) {
        std::printf("vtparser_print_run_coalesce: all invariants hold "
                    "(bulk feed ≡ byte-by-byte feed)\n");
        return;
    }
    std::fprintf(stderr, "vtparser_print_run_coalesce: %d failure(s)\n", failures);
    FAIL();

}


// INV-8 (ANTS-7935) — a run of other scripts fed whole leaves the grid as a
// byte-by-byte feed does, combining marks included: Cyrillic, CJK and emoji
// (wide), combining marks, a wide character at the right edge, and every
// byte a run must stop at — invalid and overlong forms, a surrogate, a C1
// control in UTF-8 form, and a character cut by a feed boundary.
TEST(VtparserPrintRunCoalesce, Inv8Utf8RunMatchesByteFeed) {
    const std::string text =
        "\xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82 "  // Привет
        "\xe4\xb8\x96\xe7\x95\x8c"                            // 世界
        "\xf0\x9f\x98\x80"                                    // 😀
        "e\xcc\x81 a\xcc\x81\xcc\xa3 "                        // é, ạ́ (combining)
        "\xc2\xa0\xc2\xa9 ";                                  // NBSP, ©
    const std::vector<std::pair<std::string, std::string>> cases = {
        {"text", text + text + text},
        {"wide_at_edge", std::string(16, 'x') + "\xe4\xb8\x96" + text},
        {"overlong", text + "\xc0\x80" + text},
        {"surrogate", text + "\xed\xa0\x80" + text},
        {"c1_nel_utf8", text + "\xc2\x85" + text},
        {"stray_continuation", text + "\x80\xbf" + text},
        {"truncated_lead", text + "\xe4\xb8" + "x" + text},
        {"sgr_between", text + "\x1b[31m" + text + "\x1b[0m\r\n" + text},
    };
    for (const auto &[name, input] : cases) {
        for (int cols : {17, 80}) {
            TerminalGrid bulk(6, cols);
            TerminalGrid scalar(6, cols);
            feedBytes(bulk, input, false);
            feedBytes(scalar, input, true);
            const std::string tag = name + "/" + std::to_string(cols);
            GridDiff d = diffGrids(bulk, scalar, tag);
            for (const auto &l : d.lines) ADD_FAILURE() << l;
            for (int r = 0; r < bulk.rows(); ++r)
                EXPECT_EQ(bulk.screenLine(r).combining.view(),
                          scalar.screenLine(r).combining.view())
                    << tag << " row " << r << " combining marks differ";
        }
    }

    // A character split across two feeds still prints once, whole.
    TerminalGrid split(6, 80), whole(6, 80);
    VtParser p([&split](const VtAction &a) { split.processAction(a); });
    const std::string halfA = "\xd0\x9f\xd1", halfB = "\x80\xd0\xb8";  // При
    p.feed(halfA.data(), static_cast<int>(halfA.size()));
    p.feed(halfB.data(), static_cast<int>(halfB.size()));
    feedBytes(whole, halfA + halfB, true);
    for (const auto &l : diffGrids(split, whole, "split_feed").lines) ADD_FAILURE() << l;
}

// INV-9 (ANTS-7935) — a line of other scripts is carried as one Print
// action, not one per character.
TEST(VtparserPrintRunCoalesce, Inv9Utf8LineIsOneAction) {
    std::string line;
    for (int i = 0; i < 64; ++i)
        line += "\xd0\x9f\xe4\xb8\x96\xf0\x9f\x98\x80 ";  // П世😀 + space
    int prints = 0, chars = 0;
    VtParser p([&](const VtAction &a) {
        if (a.type != VtAction::Print) return;
        ++prints;
        forEachPrintCodepoint(a, [&chars](uint32_t) { ++chars; });
    });
    p.feed(line.data(), static_cast<int>(line.size()));
    EXPECT_EQ(chars, 64 * 4);
    EXPECT_EQ(prints, 1) << "a line of " << chars << " characters took "
                         << prints << " Print actions";
}
