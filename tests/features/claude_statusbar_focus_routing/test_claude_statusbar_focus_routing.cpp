// claude status-bar prompt routing + model-chip focus invariants.
// Source-grep harness — see spec.md (ANTS-1835 / ANTS-1840 / ANTS-1849).
// The wiring is GUI-lambda bound (live QStatusBar + PTY-backed terminals +
// a focused window), so we lock the structure rather than drive it live.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include <string>

#ifndef ANTS_CLAUDESTATUSWIDGETS_SOURCES
#error "ANTS_CLAUDESTATUSWIDGETS_SOURCES compile definition required"
#endif

namespace {


// Substring of `src` from the first `begin` marker to the first `end`
// marker after it (end exclusive). Empty if either marker is missing.
std::string between(const std::string &src, const std::string &begin,
                    const std::string &end) {
    const auto b = src.find(begin);
    if (b == std::string::npos) return {};
    const auto e = src.find(end, b + begin.size());
    if (e == std::string::npos) return {};
    return src.substr(b, e - b);
}

}  // namespace

TEST(ClaudeStatusbarFocusRouting, PermissionPromptGatedOnRouting) {
    const std::string src = ants_test::slurpClaudeStatusWidgets();

    // ANTS-1850/1851 relocated the prompt-UI build out of the slot into the
    // showPermissionPrompt() helper (shared with the tab-switch rebuild).
    // The slot now does only routing + the glyph mark; the helper holds the
    // belongsToFocused gate + message/buttons. The 1835/1840/1849 invariants
    // are unchanged in intent, just split across the two regions.
    const std::string slot = between(
        src, "ClaudeIntegration::permissionRequested",
        "void ClaudeStatusBarController::showPermissionPrompt");
    ASSERT_FALSE(slot.empty())
        << "could not isolate the permissionRequested slot";

    const std::string helper = between(
        src, "void ClaudeStatusBarController::showPermissionPrompt",
        "void ClaudeStatusBarController::maybeShowPromptForActiveTab");
    ASSERT_FALSE(helper.empty())
        << "could not isolate the showPermissionPrompt helper";

    // INV-1 — routing predicate computed in the slot and threaded down.
    EXPECT_NE(slot.find("belongsToFocused"), std::string::npos)
        << "INV-1: slot must compute a belongsToFocused predicate";

    const auto gate = helper.find("if (belongsToFocused)");
    ASSERT_NE(gate, std::string::npos)
        << "INV-1: message/buttons must be guarded by if (belongsToFocused)";

    // INV-1 — the bottom-bar message is emitted only inside the gate.
    const auto msg = helper.find("statusMessageRequested(QString(\"Claude permission");
    ASSERT_NE(msg, std::string::npos)
        << "INV-1: permission status message emit not found";
    EXPECT_GT(msg, gate)
        << "INV-1: statusMessageRequested must be inside the belongsToFocused "
           "branch (a background tab's prompt must not paint on the focused tab)";
    const std::string gated =
        ants_test::slurpFunctionBody(helper, "if (belongsToFocused)");
    EXPECT_NE(gated.find("statusMessageRequested(QString(\"Claude permission"),
              std::string::npos)
        << "INV-1: the message is emitted after the gate's block, not inside it";

    // INV-2 — the glyph marking is unconditional: it lives in the slot and
    // is NOT gated on belongsToFocused, so a background tab's dot still
    // lights even though its message/buttons are suppressed in the helper.
    EXPECT_NE(slot.find("markShellAwaitingInput(awaitingPid, true"), std::string::npos)
        << "INV-2: glyph set-true call not found in the slot";
    EXPECT_EQ(slot.find("if (belongsToFocused)"), std::string::npos)
        << "INV-2: the slot must not gate the glyph mark on belongsToFocused";
    // Before the mark, the name appears once: where it is computed.
    const std::string lead = ants_test::stripComments(
        slot.substr(0, slot.find("markShellAwaitingInput(awaitingPid, true")));
    const auto first = lead.find("belongsToFocused");
    ASSERT_NE(first, std::string::npos);
    EXPECT_EQ(lead.find("belongsToFocused", first + 1), std::string::npos)
        << "INV-2: something tests belongsToFocused before the glyph mark";
}

TEST(ClaudeStatusbarFocusRouting, ModelChipClickHidesAndRefocuses) {
    const std::string src = ants_test::slurpClaudeStatusWidgets();

    // The model-chip click handler's body, and its connection to the chip.
    EXPECT_NE(src.find("&ClaudeStatusBarController::onModelChipClicked"),
              std::string::npos)
        << "the model chip's clicked signal must reach onModelChipClicked";
    const std::string clickBody = ants_test::slurpFunctionBody(
        src, "void ClaudeStatusBarController::onModelChipClicked()");
    ASSERT_FALSE(clickBody.empty())
        << "could not isolate the model-chip click handler";

    const auto send = clickBody.find("sendModelSwitch(focused");
    ASSERT_NE(send, std::string::npos)
        << "model-chip click must dispatch via sendModelSwitch";

    // INV-3 — chip hidden after dispatch.
    const auto hide = clickBody.find("m_modelBtn->hide()");
    ASSERT_NE(hide, std::string::npos)
        << "INV-3: model-chip click must hide the chip after sending /model";
    EXPECT_GT(hide, send) << "INV-3: hide() must follow sendModelSwitch";

    // INV-4 — focus returned to the terminal after dispatch.
    // ANTS-1915 added a deferral branch (chip clicked mid-generation) that
    // ALSO calls focused->setFocus() before its early return — textually
    // before the immediate-dispatch sendModelSwitch. That branch sends no /model,
    // so `send`/`hide` still occur only in the dispatch path; the
    // dispatch-path setFocus is the LAST one, hence rfind (not find).
    const auto focus = clickBody.rfind("focused->setFocus()");
    ASSERT_NE(focus, std::string::npos)
        << "INV-4: model-chip click must return focus to the terminal";
    EXPECT_GT(focus, send) << "INV-4: dispatch-path setFocus() must follow sendModelSwitch";
}
