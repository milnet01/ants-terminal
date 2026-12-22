// Command-mark gutter + portal-binding status hint — source-grep regression
// test. See spec.md for the full contract.

#include <cstdio>
#include <regex>
#include <string>
#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#ifndef SRC_CONFIG_H_PATH
#error "SRC_CONFIG_H_PATH compile definition required"
#endif
#ifndef SRC_CONFIG_CPP_PATH
#error "SRC_CONFIG_CPP_PATH compile definition required"
#endif
#ifndef SRC_TERMINALWIDGET_H_PATH
#error "SRC_TERMINALWIDGET_H_PATH compile definition required"
#endif
#ifndef SRC_TERMINALWIDGET_CPP_PATH
#error "SRC_TERMINALWIDGET_CPP_PATH compile definition required"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif
#ifndef SRC_SETTINGSDIALOG_H_PATH
#error "SRC_SETTINGSDIALOG_H_PATH compile definition required"
#endif
#ifndef SRC_SETTINGSDIALOG_CPP_PATH
#error "SRC_SETTINGSDIALOG_CPP_PATH compile definition required"
#endif
#ifndef SRC_DIR
#error "SRC_DIR compile definition required"
#endif


// Extract the body of a C++ function by scanning for its signature, then
// counting balanced braces forward. We use this instead of a regex with
// a non-greedy `[\s\S]*?^\}` because std::regex's backtracking executor
// blows the stack on a 4500-line source file — 100+k recursion depth
// into _M_dfs. The scanner runs in linear time and constant stack.
// ANTS-1468 — delegate to the shared string/comment-aware extractor.
static std::string extractFunctionBody(const std::string &src, const std::string &signatureNeedle) {
    return ants_test::slurpFunctionBody(src, signatureNeedle);
}

TEST(CommandMarkGutter, Main) {
    const std::string cfgHdr = ants_test::slurpFile(SRC_CONFIG_H_PATH);
    const std::string cfgImp = ants_test::slurpFile(SRC_CONFIG_CPP_PATH);
    const std::string twHdr  = ants_test::slurpFile(SRC_TERMINALWIDGET_H_PATH);
    const std::string twImp  = ants_test::slurpFile(SRC_TERMINALWIDGET_CPP_PATH);
    const std::string mw     = ants_test::slurpMainWindow();
    const std::string sdHdr  = ants_test::slurpFile(SRC_SETTINGSDIALOG_H_PATH);
    const std::string sdImp  = ants_test::slurpFile(SRC_SETTINGSDIALOG_CPP_PATH);
    const std::string gridHdr = ants_test::slurpFile(SRC_DIR "/terminalgrid.h");
    const std::string gridImp = ants_test::slurpFile(SRC_DIR "/terminalgrid.cpp");
    int failures = 0;

    auto fail = [&](const char *msg) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++failures;
    };

    // (1) Config exposes showCommandMarks with default true. The .toBool(true)
    //     argument is the load-bearing bit — default-off would hide the feature.
    if (!std::regex_search(cfgHdr, std::regex(R"(bool\s+showCommandMarks\s*\(\s*\)\s*const\s*;)")))
        fail("config.h missing bool showCommandMarks() const declaration");
    if (!std::regex_search(cfgHdr, std::regex(R"(void\s+setShowCommandMarks\s*\(\s*bool)")))
        fail("config.h missing setShowCommandMarks declaration");
    if (!std::regex_search(cfgImp, std::regex(
            R"(show_command_marks[\s\S]{0,120}?toBool\s*\(\s*true\s*\))")))
        fail("config.cpp: showCommandMarks must default to true");

    // (2) TerminalWidget exposes the setter + has the member with default true.
    if (!std::regex_search(twHdr, std::regex(R"(void\s+setShowCommandMarks\s*\(\s*bool)")))
        fail("terminalwidget.h missing setShowCommandMarks declaration");
    if (!std::regex_search(twHdr, std::regex(R"(bool\s+showCommandMarks\s*\(\s*\)\s*const)")))
        fail("terminalwidget.h missing bool showCommandMarks() const getter");
    if (!std::regex_search(twHdr, std::regex(R"(bool\s+m_showCommandMarks\s*=\s*true\s*;)")))
        fail("terminalwidget.h missing m_showCommandMarks default-true member");

    // (3) The gutter painter gates on m_showCommandMarks AND non-empty
    //     regions, and paintEvent calls it. ANTS-6179 moved the gutter out
    //     of paintEvent into paintCommandMarkGutter. Scope the search to
    //     each body via the balanced-brace scanner.
    const std::string eventBody = extractFunctionBody(twImp, "TerminalWidget::paintEvent");
    if (eventBody.find("paintCommandMarkGutter(") == std::string::npos)
        fail("paintEvent must call paintCommandMarkGutter");
    const std::string paintBody =
        extractFunctionBody(twImp, "TerminalWidget::paintCommandMarkGutter");
    if (paintBody.empty()) {
        fail("terminalwidget.cpp paintCommandMarkGutter body not found");
    } else {
        if (paintBody.find("m_showCommandMarks") == std::string::npos)
            fail("paintCommandMarkGutter must gate on m_showCommandMarks");
        if (paintBody.find("regions.empty()") == std::string::npos &&
            paintBody.find("promptRegions().empty()") == std::string::npos)
            fail("paintCommandMarkGutter must early-out when promptRegions().empty()");
        // (4) A 4 px gutter positioned just left of the scrollbar.
        if (!std::regex_search(paintBody, std::regex(R"(gutterW\s*=\s*4\s*;)")) ||
            paintBody.find("fillRect(gutterX, y, gutterW,") == std::string::npos)
            fail("the gutter must be painted 4 px wide");
        if (paintBody.find("m_scrollBar->width()") == std::string::npos)
            fail("gutter painting must subtract m_scrollBar->width() for positioning");
        // (5) Three-state color: exit 0, non-zero exit, and gray for a
        //     command still running or with an unknown status. ANTS-7397 —
        //     exitStatusShown / exitStatusColor hold the rule once, for the
        //     gutter, the prompt-line stripe and the block menu's header.
        const std::string shown = extractFunctionBody(twImp, "bool exitStatusShown(");
        const std::string color = extractFunctionBody(twImp, "QColor exitStatusColor(");
        if (shown.find("commandEndMs > 0") == std::string::npos ||
            shown.find("exitCodeKnown") == std::string::npos)
            fail("exitStatusShown must require commandEndMs > 0 and exitCodeKnown");
        if (color.find("exitCode == 0") == std::string::npos)
            fail("exitStatusColor must branch on exitCode == 0");
        if (paintBody.find("exitStatusShown(pr)") == std::string::npos ||
            paintBody.find("exitStatusColor(pr)") == std::string::npos ||
            paintBody.find("QColor(0x80, 0x80, 0x80)") == std::string::npos)
            fail("gutter color logic must use exitStatusShown / exitStatusColor, gray otherwise");
        if (extractFunctionBody(twImp, "void TerminalWidget::paintPromptChrome(")
                .find("exitStatusColor(pr)") == std::string::npos)
            fail("the status stripe must colour with exitStatusColor");
        if (extractFunctionBody(twImp, "void TerminalWidget::contextMenuEvent(")
                .find("exitStatusShown(pr)") == std::string::npos)
            fail("the block menu's header must ask exitStatusShown");
        size_t known = 0;
        for (size_t at = 0; (at = twImp.find("exitCodeKnown", at)) != std::string::npos; ++at)
            ++known;
        if (known != 1)
            fail("exitCodeKnown must be read only in exitStatusShown (ANTS-7397)");
        // (5b) ANTS-6971 — the gutter and the prompt-line status stripe show
        //      one success/failure pair, the stripe's 9ECE6A / F7768E. ANTS-6984
        //      — terminalgrid.h holds the pair, and the grid's inline error
        //      line reads the failure colour instead of a hand copy.
        if (!std::regex_search(gridHdr, std::regex(
                R"(constexpr\s+QRgb\s+kCommandSuccessRgb\s*=\s*0x9ECE6A\s*;)")) ||
            !std::regex_search(gridHdr, std::regex(
                R"(constexpr\s+QRgb\s+kCommandFailureRgb\s*=\s*0xF7768E\s*;)")))
            fail("terminalgrid.h must define kCommandSuccessRgb = 0x9ECE6A and kCommandFailureRgb = 0xF7768E");
        if (extractFunctionBody(gridImp, "void TerminalGrid::writeInlineError(")
                .find("QColor(kCommandFailureRgb)") == std::string::npos)
            fail("writeInlineError must colour its line with kCommandFailureRgb");
        if (color.find("QColor(kCommandSuccessRgb)") == std::string::npos ||
            color.find("QColor(kCommandFailureRgb)") == std::string::npos)
            fail("exitStatusColor must colour with kCommandSuccessRgb / kCommandFailureRgb");
    }

    // (6) MainWindow propagates config to terminals via applyConfigToTerminal.
    if (!std::regex_search(mw, std::regex(
            R"(setShowCommandMarks\s*\(\s*m_config\.showCommandMarks\s*\(\s*\)\s*\))")))
        fail("mainwindow.cpp: applyConfigToTerminal must call setShowCommandMarks(m_config.showCommandMarks())");

    // (7a) SettingsDialog exposes the checkbox + load/save path.
    if (!std::regex_search(sdHdr, std::regex(R"(QCheckBox\s*\*\s*m_showCommandMarks\s*;)")))
        fail("settingsdialog.h missing QCheckBox *m_showCommandMarks");
    if (!std::regex_search(sdImp, std::regex(
            R"(m_showCommandMarks\s*->\s*setChecked\s*\(\s*m_config->showCommandMarks\s*\(\s*\)\s*\))")))
        fail("settingsdialog.cpp: load path must setChecked(m_config->showCommandMarks())");
    if (!std::regex_search(sdImp, std::regex(
            R"(m_config->setShowCommandMarks\s*\(\s*m_showCommandMarks->isChecked\s*\(\s*\)\s*\))")))
        fail("settingsdialog.cpp: save path must call setShowCommandMarks(isChecked())");

    // (7b) Portal status label uses GlobalShortcutsPortal::isAvailable().
    if (!std::regex_search(sdImp, std::regex(
            R"(GlobalShortcutsPortal::isAvailable\s*\(\s*\))")))
        fail("settingsdialog.cpp must branch on GlobalShortcutsPortal::isAvailable()");
    // Both branches must set user-visible text — match the "Portal binding"
    // / "Portal unavailable" strings that users read.
    if (!std::regex_search(sdImp, std::regex(R"(Portal\s+binding\s+active)")))
        fail("settingsdialog.cpp: missing 'Portal binding active' success label");
    if (!std::regex_search(sdImp, std::regex(R"(Portal\s+unavailable)")))
        fail("settingsdialog.cpp: missing 'Portal unavailable' fallback label");

    if (failures == 0) {
        std::fprintf(stdout, "OK: command_mark_gutter invariants hold\n");
        return;
    }
    std::fprintf(stderr, "command_mark_gutter: %d failure(s)\n", failures);
    FAIL();
}

