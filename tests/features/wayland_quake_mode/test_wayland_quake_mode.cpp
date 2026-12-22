// Wayland-native Quake mode — see spec.md.
//
// Source-grep regression test pinning the 0.6.38 invariants:
//   (1) LayerShellQt include is guarded by ANTS_WAYLAND_LAYER_SHELL.
//   (2) setupQuakeMode dispatches Wayland vs X11 at runtime.
//   (3) toggleQuakeVisibility skips the pos() animation on Wayland.
//   (4) quake_hotkey config key is wired to a QShortcut invoking
//       toggleQuakeVisibility.
//   (5) CMakeLists.txt uses find_package(LayerShellQt CONFIG QUIET).

#include <cstdio>
#include <regex>
#include <string>
#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif
#ifndef SRC_CMAKELISTS_TXT_PATH
#error "SRC_CMAKELISTS_TXT_PATH compile definition required"
#endif


TEST(WaylandQuakeMode, Main) {
    const std::string mw = ants_test::stripComments(ants_test::slurpMainWindow());
    const std::string cmake = ants_test::slurpFile(SRC_CMAKELISTS_TXT_PATH);
    int failures = 0;

    auto fail = [&](const char *msg) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++failures;
    };

    // (1) The LayerShellQt include must sit inside an
    //     `#ifdef ANTS_WAYLAND_LAYER_SHELL` block. An un-guarded include
    //     would break the build on hosts without the devel package.
    std::regex guardedInclude(
        R"(#ifdef\s+ANTS_WAYLAND_LAYER_SHELL\s*\n\s*#include\s*<LayerShellQt/Window>)");
    if (!std::regex_search(mw, guardedInclude)) {
        fail("<LayerShellQt/Window> include is not guarded by "
             "#ifdef ANTS_WAYLAND_LAYER_SHELL in src/mainwindow.cpp");
    }

    // (2) setupQuakeMode must do a runtime platformName() check AND the
    //     layer-shell setup block must be guarded. The X11 branch
    //     (WindowStaysOnTopHint + Qt::Tool) must still exist outside
    //     the Wayland conditional.
    std::regex setupFn(R"(void\s+MainWindow::setupQuakeMode\s*\(\)\s*\{)");
    auto it = std::sregex_iterator(mw.begin(), mw.end(), setupFn);
    if (it == std::sregex_iterator()) {
        fail("setupQuakeMode() definition not found in mainwindow.cpp");
    } else {
        // Extract the function body — scan forward to the matching close-brace
        // at depth 0. Good-enough brace counter for a single well-formed
        // function (no raw-string literals in this body).
        size_t start = it->position() + it->length();
        int depth = 1;
        size_t i = start;
        for (; i < mw.size() && depth > 0; ++i) {
            if (mw[i] == '{') ++depth;
            else if (mw[i] == '}') --depth;
        }
        const std::string body = mw.substr(start, i - start);

        // Must do a runtime platformName() Wayland check.
        if (body.find("QGuiApplication::platformName()") == std::string::npos) {
            fail("setupQuakeMode() missing runtime platformName() check");
        }
        if (body.find("wayland") == std::string::npos &&
            body.find("Wayland") == std::string::npos) {
            fail("setupQuakeMode() missing wayland-string comparison");
        }

        // The X11-path WindowStaysOnTopHint + Qt::Tool flags sit in the
        // `if (!isWayland)` block and not in the layer-shell region: moving
        // them there strands X11 users.
        const std::string guarded = ants_test::regionBetween(
            body, "#ifdef ANTS_WAYLAND_LAYER_SHELL", "#endif");
        const std::string x11 =
            ants_test::slurpFunctionBody(body, "if (!isWayland)");
        for (const char *flag : {"WindowStaysOnTopHint", "Qt::Tool"}) {
            if (x11.find(flag) == std::string::npos ||
                guarded.find(flag) != std::string::npos) {
                fail("setupQuakeMode() lost an X11-path window flag from its "
                     "if (!isWayland) block");
            }
        }
        // LayerShellQt is reached only inside the guarded region.
        const auto lsGet = ants_test::countOccurrences(body, "LayerShellQt::Window::get");
        if (lsGet == 0 || lsGet != ants_test::countOccurrences(
                                       guarded, "LayerShellQt::Window::get")) {
            fail("LayerShellQt::Window::get sits outside the "
                 "ANTS_WAYLAND_LAYER_SHELL region");
        }
        // Spec item 2: move() is skipped on Wayland.
        const std::size_t lastX11 = body.rfind("if (!isWayland)");
        const std::string mover = lastX11 == std::string::npos
            ? std::string()
            : ants_test::slurpFunctionBody(body.substr(lastX11), "if (!isWayland)");
        if (mover.find("move(") == std::string::npos ||
            ants_test::countOccurrences(body, "move(") !=
                ants_test::countOccurrences(mover, "move(")) {
            fail("setupQuakeMode() calls move() outside if (!isWayland)");
        }

        // The layer-shell block must be guarded.
        if (body.find("ANTS_WAYLAND_LAYER_SHELL") == std::string::npos) {
            fail("setupQuakeMode() has no ANTS_WAYLAND_LAYER_SHELL guard");
        }
        // If layer-shell is set up, the LayerTop layer + an AnchorTop
        // flag are the minimum for a Quake dropdown. Missing either
        // means the window wouldn't stack above other surfaces or
        // would float wherever the compositor decides.
        if (body.find("LayerTop") == std::string::npos) {
            fail("layer-shell block missing LayerTop — dropdown would sink below other surfaces");
        }
        if (body.find("AnchorTop") == std::string::npos) {
            fail("layer-shell block missing AnchorTop — dropdown wouldn't anchor to screen top");
        }
    }

    // (3) toggleQuakeVisibility must skip the pos() animation on Wayland.
    //     Regex: look for an isWayland short-circuit ahead of the
    //     QPropertyAnimation setup.
    std::regex toggleFn(R"(void\s+MainWindow::toggleQuakeVisibility\s*\(\)\s*\{)");
    it = std::sregex_iterator(mw.begin(), mw.end(), toggleFn);
    if (it == std::sregex_iterator()) {
        fail("toggleQuakeVisibility() definition not found");
    } else {
        size_t start = it->position() + it->length();
        int depth = 1;
        size_t i = start;
        for (; i < mw.size() && depth > 0; ++i) {
            if (mw[i] == '{') ++depth;
            else if (mw[i] == '}') --depth;
        }
        const std::string body = mw.substr(start, i - start);

        if (body.find("platformName()") == std::string::npos) {
            fail("toggleQuakeVisibility() missing platformName() check — "
                 "Wayland users get a broken animation");
        }
        // The Wayland branch must return before the QPropertyAnimation
        // setup. The opening guard also returns, so look inside the branch.
        const std::size_t animPos = body.find("QPropertyAnimation");
        const std::size_t branchPos = body.find("if (isWayland)");
        const std::string branch =
            ants_test::slurpFunctionBody(body, "if (isWayland)");
        if (animPos != std::string::npos &&
            (branchPos == std::string::npos || branchPos > animPos ||
             branch.find("return;") == std::string::npos)) {
            fail("toggleQuakeVisibility() animation not skipped on Wayland — "
                 "expected an early `return;` before the QPropertyAnimation block");
        }
    }

    // (4) quake_hotkey wiring: the constructor must build a QShortcut from
    //     Config::quakeHotkey() and connect it to toggleQuakeVisibility.
    //     Pre-0.6.38 the config key was saved by Settings but never read.
    std::regex wiring(
        R"(quakeHotkey\s*\(\s*\)[\s\S]{0,400}?QShortcut[\s\S]{0,400}?toggleQuakeVisibility)");
    if (!std::regex_search(mw, wiring)) {
        fail("quake_hotkey → QShortcut → toggleQuakeVisibility wire missing "
             "(the config key is dead without this)");
    }

    // Spec item 4: the shortcut is wired only when Quake mode is active.
    const std::regex gated(
        R"(if\s*\([^\n]*quakeMode\(\)[^\n]*\)\s*\{\s*setupQuakeMode\(\);\s*wireQuakeHotkey\(\);)");
    const auto gatedCalls = static_cast<std::size_t>(std::distance(
        std::sregex_iterator(mw.begin(), mw.end(), gated), std::sregex_iterator()));
    if (gatedCalls == 0 ||
        gatedCalls != ants_test::countOccurrences(mw, "wireQuakeHotkey();")) {
        fail("wireQuakeHotkey() is called outside a quake-mode condition");
    }

    // (5) CMakeLists.txt uses find_package(LayerShellQt CONFIG QUIET).
    //     Without QUIET the build prints a scary warning on every host
    //     lacking the devel package.
    std::regex findPkg(
        R"(find_package\s*\(\s*LayerShellQt\s+CONFIG\s+QUIET\s*\))");
    if (!std::regex_search(cmake, findPkg)) {
        fail("CMakeLists.txt: find_package(LayerShellQt CONFIG QUIET) not found "
             "(missing QUIET means noisy warnings on distros without devel)");
    }
    // And when found, the LayerShellQt::Interface target must be linked
    // somewhere in the chain that reaches mainwindow.cpp. Pre-ANTS-1217
    // the link site was `ants-terminal`; since the STATIC-library
    // refactor it is `ants_chrome_lib` (which owns mainwindow.cpp).
    // Accept either to keep the contract robust to internal rearrangement.
    std::regex linkTarget(
        R"(target_link_libraries\s*\(\s*(?:ants-terminal|ants_chrome_lib)\s+PRIVATE\s+LayerShellQt::Interface\s*\))");
    if (!std::regex_search(cmake, linkTarget)) {
        fail("CMakeLists.txt does not link LayerShellQt::Interface to "
             "ants-terminal or ants_chrome_lib under if(LayerShellQt_FOUND)");
    }

    if (failures) {
        std::fprintf(stderr, "\n%d assertion(s) failed\n", failures);
        FAIL();
    }
    std::printf("wayland_quake_mode: OK\n");
    return;
}
