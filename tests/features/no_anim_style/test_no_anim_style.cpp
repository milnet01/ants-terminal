// NoAnimStyle — source-grep regression test pinning the 60 Hz
// QPropertyAnimation(geometry) fix. See spec.md.

#include <cstdio>
#include <regex>
#include <string>
#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#ifndef SRC_MAIN_CPP_PATH
#error "SRC_MAIN_CPP_PATH compile definition required"
#endif


TEST(NoAnimStyle, Main) {
    const std::string m = ants_test::slurpFile(SRC_MAIN_CPP_PATH);
    int failures = 0;
    auto fail = [&](const char *msg) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++failures;
    };

    // INV-1: a NoAnimStyle class derived from QProxyStyle exists.
    std::regex classDecl(R"(class\s+NoAnimStyle\s*:\s*public\s+QProxyStyle)");
    if (!std::regex_search(m, classDecl)) {
        fail("INV-1: class NoAnimStyle : public QProxyStyle not declared in main.cpp");
    }

    // INV-2 / INV-3: inside styleHint, each case label reaches `return 0`
    // with no other return on the way.
    const std::string hint = ants_test::slurpFunctionBody(
        ants_test::stripComments(m), "int styleHint(");
    std::regex hint1(
        R"(case\s+SH_Widget_Animation_Duration\s*:(?:(?!return)[\s\S])*?return\s+0\s*;)");
    if (!std::regex_search(hint, hint1)) {
        fail("INV-2: SH_Widget_Animation_Duration -> 0 not found — without it, "
             "Fusion's QWidgetAnimator creates a 60 Hz QPropertyAnimation(geometry) "
             "cycle on the idle window (2026-04-20 dropdown-flicker root cause).");
    }
    std::regex hint2(
        R"(case\s+SH_Widget_Animate\s*:(?:(?!return)[\s\S])*?return\s+0\s*;)");
    if (!std::regex_search(hint, hint2)) {
        fail("INV-3: SH_Widget_Animate -> 0 not found — Fusion consults this "
             "hint alongside SH_Widget_Animation_Duration; missing either "
             "re-enables the animation cycle.");
    }

    // INV-4: QApplication::setStyle wraps Fusion in NoAnimStyle (not plain
    // setStyle("Fusion"), which would be a regression).
    std::regex wrappedSetStyle(
        R"(setStyle\s*\(\s*new\s+NoAnimStyle\s*\(\s*QStyleFactory::create\s*\(\s*"Fusion"\s*\)\s*\)\s*\))");
    if (!std::regex_search(m, wrappedSetStyle)) {
        fail("INV-4: app.setStyle(new NoAnimStyle(QStyleFactory::create(\"Fusion\"))) "
             "not found — a plain setStyle(\"Fusion\") bypasses the proxy and "
             "re-enables the animation cycle.");
    }

    // INV-5 (negative): a plain `app.setStyle("Fusion");` line is a regression
    // if it appears without the NoAnimStyle wrapper.
    std::regex plainSetStyle(
        R"(\bapp\.setStyle\s*\(\s*"Fusion"\s*\)\s*;)");
    if (std::regex_search(m, plainSetStyle)) {
        fail("INV-5 (neg): plain app.setStyle(\"Fusion\") detected — must wrap "
             "in NoAnimStyle to suppress Fusion's style-driven animations.");
    }

    if (failures > 0) {
        std::fprintf(stderr, "\n%d invariant(s) failed — see spec.md for context\n", failures);
        FAIL();
    }
    std::printf("OK: NoAnimStyle invariants present\n");
    return;
}

