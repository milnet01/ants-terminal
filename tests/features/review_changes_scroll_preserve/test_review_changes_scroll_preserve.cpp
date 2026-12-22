// Review Changes scroll-preservation invariants. Source-grep harness.
// See spec.md for the contract (INV-1 through INV-6).

#include <cstdio>
#include <regex>
#include <string>
#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#ifndef SRC_DIFFVIEWER_CPP_PATH
#error "SRC_DIFFVIEWER_CPP_PATH compile definition required"
#endif


// Extract the refresh code of src/diffviewer.cpp, so each grep below is
// scoped to it: from `struct ReviewView` (the per-dialog state that holds
// lastHtml) through renderRound, startRound and diffviewer::show, to the
// end of the namespace. The CMake define `SRC_DIFFVIEWER_CPP_PATH` points
// at that file.
static std::string showDiffViewerBody(const std::string &src) {
    const std::string sig = "struct ReviewView {";
    const auto start = src.find(sig);
    if (start == std::string::npos) return {};
    // Heuristic end: closing brace of `namespace diffviewer` block.
    const auto end = src.find("}  // namespace diffviewer", start);
    return src.substr(start, end == std::string::npos ? std::string::npos
                                                       : end - start);
}

TEST(ReviewChangesScrollPreserve, Main) {
    const std::string mw = ants_test::slurpFile(SRC_DIFFVIEWER_CPP_PATH);
    const std::string body = showDiffViewerBody(mw);
    if (body.empty()) {
        std::fprintf(stderr, "FAIL: cannot locate struct ReviewView\n");
        FAIL();
    }

    int failures = 0;
    auto fail = [&](const char *msg) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++failures;
    };

    // INV-1: lastHtml is a member of the per-dialog ReviewView, which show()
    // creates once with std::make_shared.
    std::regex lastHtmlDecl(R"(QString\s+lastHtml\s*;)");
    std::regex viewDecl(
        R"(auto\s+view\s*=\s*std::make_shared\s*<\s*ReviewView\s*>\s*\(\s*\))");
    if (!std::regex_search(body, lastHtmlDecl) ||
        !std::regex_search(body, viewDecl)) {
        fail("INV-1: lastHtml must be a `QString lastHtml;` member of "
             "ReviewView, and show() must create one `auto view = "
             "std::make_shared<ReviewView>()` — a static or per-round "
             "local would not survive across runProbes invocations");
    }

    // INV-2: the ReviewView that holds lastHtml is captured by BOTH the
    // runProbes and finalize lambdas. Match the capture clauses by name.
    std::regex runProbesCap(
        R"(auto\s+runProbes\s*=\s*\[[^\]]*\bview\b[^\]]*\])");
    if (!std::regex_search(body, runProbesCap)) {
        fail("INV-2: runProbes lambda capture list must include view (which holds lastHtml) — "
             "without it, finalize sees an empty cache on every refresh and "
             "the skip-identical guard never fires");
    }
    std::regex finalizeCap(
        R"(auto\s+finalize\s*=\s*\[[^\]]*\bview\b[^\]]*\])");
    if (!std::regex_search(body, finalizeCap)) {
        fail("INV-2: finalize lambda capture list must include view (which holds lastHtml)");
    }

    // INV-3: skip-identical guard with early return.
    std::regex skipGuard(
        R"(if\s*\(\s*view\.lastHtml\s*==\s*html\s*\)\s*\{\s*return\s*;)");
    if (!std::regex_search(body, skipGuard)) {
        fail("INV-3: finalize must `if (view.lastHtml == html) return;` — "
             "without the early-return setHtml runs on every probe completion "
             "and the scroll bar snaps to the top regardless of whether "
             "anything changed");
    }

    // INV-4: scroll-bar value captured BEFORE setHtml. Accept either
    // the direct form `view.viewer->verticalScrollBar()->value()` or
    // a local-aliased form (`QScrollBar *vbar = ...; vbar->value()`).
    // Order check anchors on whichever is present.
    auto firstOf = [](const std::string &haystack,
                      std::initializer_list<const char *> needles)
        -> std::string::size_type {
        std::string::size_type best = std::string::npos;
        for (const char *n : needles) {
            const auto pos = haystack.find(n);
            if (pos != std::string::npos && (best == std::string::npos || pos < best))
                best = pos;
        }
        return best;
    };
    const auto vbarValuePos = firstOf(body,
        {"verticalScrollBar()->value()", "vbar->value()"});
    const auto setHtmlPos   = body.find("view.viewer->setHtml(");
    if (vbarValuePos == std::string::npos) {
        fail("INV-4: finalize must read the vertical scroll-bar value "
             "(`verticalScrollBar()->value()` or via a `vbar->value()` alias) "
             "to capture the pre-setHtml scroll position");
    } else if (setHtmlPos == std::string::npos) {
        fail("INV-4: cannot locate `view.viewer->setHtml(` anchor");
    } else if (vbarValuePos >= setHtmlPos) {
        fail("INV-4: vertical scroll-bar `value()` read must appear BEFORE "
             "`view.viewer->setHtml(`. Capturing the value after setHtml "
             "would read the post-reset value (always 0) and the restore "
             "would be a no-op");
    }

    // INV-5: scroll-bar restore call AFTER setHtml, with clamp to maximum().
    // The restore call is `vbar->setValue(std::min(vPos, vbar->maximum()))`
    // (or equivalent). Match on the structural shape, not exact spacing.
    std::regex restoreCall(
        R"(vbar->setValue\s*\(\s*std::min\s*\(\s*vPos\s*,\s*vbar->maximum\s*\(\s*\)\s*\)\s*\))");
    if (!std::regex_search(body, restoreCall)) {
        fail("INV-5: finalize must restore the vertical scroll bar via "
             "`vbar->setValue(std::min(vPos, vbar->maximum()))` after "
             "setHtml. Without the std::min clamp, a longer-then-shorter "
             "content sequence over-scrolls past the new document end");
    }
    // Order: restore must come AFTER setHtml.
    const auto restorePos = [&]() -> std::string::size_type {
        std::smatch m;
        if (std::regex_search(body, m, restoreCall)) {
            return static_cast<std::string::size_type>(m.position(0));
        }
        return std::string::npos;
    }();
    if (restorePos != std::string::npos && setHtmlPos != std::string::npos
            && restorePos <= setHtmlPos) {
        fail("INV-5: scroll-bar restore must come AFTER setHtml — "
             "calling setValue before setHtml is a no-op (setHtml resets "
             "the bar to 0 after)");
    }

    // INV-4 / INV-5 for the horizontal bar, and INV-6's gate on both pairs.
    const std::string code = ants_test::squashWhitespace(
        ants_test::stripComments(body));
    const auto html = code.find("view.viewer->setHtml(");
    for (const char *capture : {
             "const int vPos = (vbar && !isFirstRender) ? vbar->value() : 0;",
             "const int hPos = (hbar && !isFirstRender) ? hbar->value() : 0;"}) {
        if (code.find(capture) >= html) {
            std::fprintf(stderr, "  missing before setHtml: %s\n", capture);
            fail("INV-4/INV-6: a scroll value is not captured, gated on "
                 "!isFirstRender, before setHtml");
        }
    }
    for (const char *restore : {
             "if (vbar && !isFirstRender) vbar->setValue(std::min(vPos, vbar->maximum()));",
             "if (hbar && !isFirstRender) hbar->setValue(std::min(hPos, hbar->maximum()));"}) {
        const auto at = code.find(restore);
        if (at == std::string::npos || at <= html) {
            std::fprintf(stderr, "  missing after setHtml: %s\n", restore);
            fail("INV-5/INV-6: a scroll value is not restored, clamped and "
                 "gated on !isFirstRender, after setHtml");
        }
    }

    // INV-6: first-render carve-out gated on `!isFirstRender`.
    if (body.find("isFirstRender") == std::string::npos) {
        fail("INV-6: finalize must declare an `isFirstRender` flag "
             "(sampled from `view.lastHtml.isEmpty()` before the cache update) "
             "and gate the scroll-restore on `!isFirstRender`. Without "
             "this, the very first render restores a scroll value from "
             "whatever leftover state the QTextEdit had");
    }
    std::regex isFirstRenderInit(
        R"(isFirstRender\s*=\s*view\.lastHtml\.isEmpty\s*\(\s*\))");
    if (!std::regex_search(body, isFirstRenderInit)) {
        fail("INV-6: `isFirstRender` must be initialized from "
             "`view.lastHtml.isEmpty()` BEFORE `view.lastHtml = html` updates the "
             "cache, otherwise it's always false");
    }

    if (failures > 0) {
        std::fprintf(stderr,
            "\n%d invariant(s) failed — see spec.md for context\n", failures);
        FAIL();
    }
    std::printf("OK: review-changes scroll-preservation invariants present\n");
    return;
}
