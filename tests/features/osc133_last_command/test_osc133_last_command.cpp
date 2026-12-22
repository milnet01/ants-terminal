// OSC 133 "last completed command" actions — source-grep regression test.
// See spec.md for the full contract. Follows the same pattern as
// wayland_quake_mode / global_shortcuts_portal / shift_enter_bracketed_paste.

#include <cstdio>
#include <regex>
#include <string>
#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"

#include "terminalgrid.h"
#include "terminalwidget.h"
#include "vtparser.h"

#ifndef SRC_TERMINALWIDGET_H_PATH
#error "SRC_TERMINALWIDGET_H_PATH compile definition required"
#endif
#ifndef SRC_TERMINALWIDGET_CPP_PATH
#error "SRC_TERMINALWIDGET_CPP_PATH compile definition required"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif
#ifndef SRC_CONFIG_CPP_PATH
#error "SRC_CONFIG_CPP_PATH compile definition required"
#endif


TEST(Osc133LastCommand, Main) {
    const std::string hdr   = ants_test::slurpFile(SRC_TERMINALWIDGET_H_PATH);
    const std::string impl  = ants_test::slurpFile(SRC_TERMINALWIDGET_CPP_PATH);
    const std::string mw    = ants_test::slurpMainWindow();
    const std::string cfg   = ants_test::slurpFile(SRC_CONFIG_CPP_PATH);
    int failures = 0;

    auto fail = [&](const char *msg) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++failures;
    };

    // (1) Header declares both slots in the public API.
    if (!std::regex_search(hdr, std::regex(R"(int\s+copyLastCommandOutput\s*\(\s*\)\s*;)")))
        fail("terminalwidget.h missing int copyLastCommandOutput() declaration");
    if (!std::regex_search(hdr, std::regex(R"(int\s+rerunLastCommand\s*\(\s*\)\s*;)")))
        fail("terminalwidget.h missing int rerunLastCommand() declaration");

    // (2) Both methods walk promptRegions backwards and gate on
    //     commandEndMs > 0. The loop shape we expect: `for (int i = ...
    //     size() - 1; i >= 0; --i)` followed within ~400 chars by a
    //     `commandEndMs > 0` comparison. This catches the "skip the
    //     in-progress tail" invariant without pinning us to an exact
    //     variable name.
    std::regex tailSkipRegex(
        R"(for\s*\(\s*int\s+\w+\s*=\s*static_cast<int>\s*\(\s*regions\.size\s*\(\s*\)\s*\)\s*-\s*1[\s\S]{0,400}?commandEndMs\s*>\s*0)");
    auto countBackwardLoops = [&](const std::string &s) {
        auto begin = std::sregex_iterator(s.begin(), s.end(), tailSkipRegex);
        auto end = std::sregex_iterator();
        return std::distance(begin, end);
    };
    // Scope the search to just our two new methods so we don't accidentally
    // match navigatePrompt's similar backwards loop.
    std::smatch copyBlock;
    std::regex copyMethodRegex(
        R"(int\s+TerminalWidget::copyLastCommandOutput\s*\([\s\S]*?^\}
)",
        std::regex::multiline);
    std::regex rerunMethodRegex(
        R"(int\s+TerminalWidget::rerunLastCommand\s*\([\s\S]*?^\})",
        std::regex::multiline);
    if (!std::regex_search(impl, copyBlock, copyMethodRegex)) {
        fail("terminalwidget.cpp missing copyLastCommandOutput definition");
    } else if (countBackwardLoops(copyBlock.str()) < 1) {
        fail("copyLastCommandOutput must walk regions backwards gated on commandEndMs > 0");
    }
    std::smatch rerunBlock;
    if (!std::regex_search(impl, rerunBlock, rerunMethodRegex)) {
        fail("terminalwidget.cpp missing rerunLastCommand definition");
    } else if (countBackwardLoops(rerunBlock.str()) < 1) {
        fail("rerunLastCommand must walk regions backwards gated on commandEndMs > 0");
    }

    // (3) copyLastCommandOutput delegates to outputTextAt, NOT
    //     lastCommandOutput (which caps at 100 lines for trigger noise).
    if (copyBlock.size()) {
        const std::string body = copyBlock.str();
        if (!std::regex_search(body, std::regex(R"(outputTextAt\s*\()")))
            fail("copyLastCommandOutput must use outputTextAt for unbounded output");
        if (std::regex_search(body, std::regex(R"(lastCommandOutput\s*\()")))
            fail("copyLastCommandOutput must NOT call lastCommandOutput (100-line cap)");
    }

    // (4) MainWindow wires both actions through config.keybinding; the
    //     defaults sit in Config::defaultKeybindings() (ANTS-6146). Pinning
    //     them to Ctrl+Alt+O/R is deliberate: both are unused elsewhere.
    if (!std::regex_search(mw, std::regex(
            R"(m_config\.keybinding\s*\(\s*"copy_last_output"\s*\))")))
        fail("mainwindow.cpp: copy_last_output must be bound via config.keybinding");
    if (!std::regex_search(mw, std::regex(
            R"(m_config\.keybinding\s*\(\s*"rerun_last_command"\s*\))")))
        fail("mainwindow.cpp: rerun_last_command must be bound via config.keybinding");
    if (cfg.find(R"({"copy_last_output", "Ctrl+Alt+O"})") == std::string::npos)
        fail("config.cpp: copy_last_output must default to Ctrl+Alt+O");
    if (cfg.find(R"({"rerun_last_command", "Ctrl+Alt+R"})") == std::string::npos)
        fail("config.cpp: rerun_last_command must default to Ctrl+Alt+R");

    // (5) Defaults don't collide with other bindings — a second Ctrl+Alt+O
    //     or Ctrl+Alt+R would mean we're shadowing an existing feature.
    auto countOccurrences = [&](const std::string &s, const std::string &pat) {
        std::regex r(pat);
        return std::distance(
            std::sregex_iterator(s.begin(), s.end(), r),
            std::sregex_iterator());
    };
    if (countOccurrences(cfg, R"("Ctrl\+Alt\+O")") != 1)
        fail("Ctrl+Alt+O must appear exactly once in config.cpp (ours); another binding shadows it");
    if (countOccurrences(cfg, R"("Ctrl\+Alt\+R")") != 1)
        fail("Ctrl+Alt+R must appear exactly once in config.cpp (ours); another binding shadows it");

    // (6) MainWindow surfaces status-bar feedback on both success and
    //     failure for each action.
    if (!std::regex_search(mw, std::regex(
            R"(copyLastCommandOutput\s*\(\s*\)[\s\S]{0,600}?showStatusMessage[\s\S]{0,400}?showStatusMessage)")))
        fail("mainwindow.cpp: copy_last_output handler missing both success + failure toasts");
    if (!std::regex_search(mw, std::regex(
            R"(rerunLastCommand\s*\(\s*\)[\s\S]{0,400}?showStatusMessage)")))
        fail("mainwindow.cpp: rerun_last_command handler missing failure toast");

    if (failures == 0) {
        std::fprintf(stdout, "OK: osc133_last_command invariants hold\n");
        return;
    }
    std::fprintf(stderr, "osc133_last_command: %d failure(s)\n", failures);
    FAIL();
}

// (1) Return contract — -1 while no command has completed, the copied length
// once one has.
TEST(Osc133LastCommand, ReturnsMinusOneUntilACommandCompletes) {
    ants_test::XdgGuard env;
    env.unsetEnv("ANTS_OSC133_KEY");   // unsigned markers are accepted
    TerminalWidget w;
    VtParser parser{[&](const VtAction &a) { w.grid()->processAction(a); }};
    w.grid()->resize(6, 60);
    const auto feed = [&](const std::string &s) {
        parser.feed(s.data(), static_cast<int>(s.size()));
    };

    feed("\x1B]133;A\x07$ \x1B]133;B\x07ls\r\n\x1B]133;C\x07out\r\n");
    ASSERT_FALSE(w.grid()->promptRegions().empty()) << "no prompt region was recorded";
    EXPECT_EQ(w.copyLastCommandOutput(), -1);
    EXPECT_EQ(w.rerunLastCommand(), -1);

    feed("\x1B]133;D;0\x07");
    EXPECT_GT(w.copyLastCommandOutput(), 0) << "the finished command was not copied";
}
