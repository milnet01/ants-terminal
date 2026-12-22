// ANTS-1915 — deferred manual chip-switch wiring guard. Source-grep against
// the controller (mirrors the ANTS-1735 INV-14 actuator-wiring guard): the
// live click → defer → state-change → fire path needs a TerminalWidget +
// tracker harness that doesn't exist, so we assert the wiring is present and
// correctly ordered. See tests/features/model_switch_deferred_chip/spec.md.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include <string>

#ifndef ANTS_CLAUDESTATUSWIDGETS_SOURCES
#error "ANTS_CLAUDESTATUSWIDGETS_SOURCES compile definition required"
#endif

namespace {


// Brace-balanced body of a function starting at `marker`.
// ANTS-1468 — delegate to the shared string/comment-aware extractor.
std::string functionBody(const std::string &src, const std::string &marker) {
    return ants_test::slurpFunctionBody(src, marker);
}

}  // namespace

// INV-1 — the chip-click handler defers when the focused shell is generating,
// recording the tier + shell pid and returning before the immediate sendModelSwitch.
TEST(DeferredChipSwitch, Inv1ClickDefersWhileGenerating) {
    const std::string src =
        ants_test::stripComments(ants_test::slurpClaudeStatusWidgets());
    // The generating predicate covers the three active states.
    const std::string busy = functionBody(src, "bool busyForModelSwitch(");
    ASSERT_FALSE(busy.empty()) << "busyForModelSwitch not found";
    EXPECT_NE(busy.find("ClaudeState::Thinking"), std::string::npos);
    EXPECT_NE(busy.find("ClaudeState::ToolUse"), std::string::npos);
    EXPECT_NE(busy.find("ClaudeState::Compacting"), std::string::npos);
    // The click defers on it and returns before the immediate /model send.
    const std::string click = functionBody(
        src, "void ClaudeStatusBarController::onModelChipClicked()");
    const std::string guard = ants_test::regionBetween(
        click, "if (busyForModelSwitch(focusedState)) {",
        "sendModelSwitch(focused, tier);");
    ASSERT_FALSE(guard.empty())
        << "the defer branch must precede (guard) the immediate /model send";
    EXPECT_NE(guard.find("m_deferredChipTier     = tier;"), std::string::npos)
        << "chip-click handler must set m_deferredChipTier when generating";
    EXPECT_NE(guard.find("return;"), std::string::npos)
        << "the defer branch must return before the send";
}

// INV-2 — maybeFireDeferredChipSwitch is wired to shellStateChanged.
TEST(DeferredChipSwitch, Inv2FireWiredToStateChange) {
    const std::string src =
        ants_test::stripComments(ants_test::slurpClaudeStatusWidgets());
    // The connect whose lambda calls the fire helper is the nearest one above
    // the call, and it must name shellStateChanged.
    const auto call = src.find("maybeFireDeferredChipSwitch(shellPid);");
    ASSERT_NE(call, std::string::npos);
    const auto connect = src.rfind("connect(", call);
    ASSERT_NE(connect, std::string::npos);
    EXPECT_NE(src.substr(connect, call - connect)
                  .find("&ClaudeTabTracker::shellStateChanged"),
              std::string::npos)
        << "shellStateChanged must drive maybeFireDeferredChipSwitch";
}

// INV-3/INV-4/INV-5 — the fire helper gates on Idle, resolves the terminal by
// pid, clears the deferral, and seeds the override cool-down.
TEST(DeferredChipSwitch, Inv345FireHelperContract) {
    const std::string src = ants_test::slurpClaudeStatusWidgets();
    const std::string body = functionBody(
        src, "void ClaudeStatusBarController::maybeFireDeferredChipSwitch");
    ASSERT_FALSE(body.empty()) << "maybeFireDeferredChipSwitch body not found";
    // INV-3: only fires when the shell is Idle.
    EXPECT_NE(body.find("ClaudeState::Idle"), std::string::npos)
        << "INV-3: must gate on Idle";
    // INV-3: pid must match the pending deferral.
    EXPECT_NE(body.find("shellPid != m_deferredChipShellPid"), std::string::npos)
        << "INV-3: must match the pending deferral pid";
    // INV-4: terminal resolved by shellPid via the tab provider.
    EXPECT_NE(body.find("m_terminalAtTabProvider"), std::string::npos)
        << "INV-4: terminal resolved by pid (not focus)";
    // INV-4: deferral state cleared.
    EXPECT_NE(body.find("m_deferredChipTier.clear();"), std::string::npos)
        << "INV-4: deferral cleared on fire";
    // INV-4: override cool-down seeded so the auto-switcher doesn't undo it.
    EXPECT_NE(body.find("m_lastOverrideMsByProject["), std::string::npos)
        << "INV-4: must seed the ANTS-1890 override cool-down";
    // INV-4: the switch goes through the shared send + handshake.
    EXPECT_NE(body.find("sendModelSwitch(term, tier)"), std::string::npos)
        << "INV-4: must use the shared /model send and handshake";
    // INV-5: a missing terminal drops the deferral without sending.
    const auto noTermPos = body.find("if (!term)");
    ASSERT_NE(noTermPos, std::string::npos) << "INV-5: must handle tab-closed";
    const auto sendPos = body.find("sendModelSwitch(term,");
    ASSERT_NE(sendPos, std::string::npos);
    EXPECT_LT(noTermPos, sendPos)
        << "INV-5: the tab-closed drop must precede the send";
}

// INV-6 (ANTS-6627) — the deferral is dropped, not kept, once the Claude it
// was queued for ends: NotRunning, or a different Claude start time. The
// click records that start time.
TEST(DeferredChipSwitch, Inv6DeferralEndsWithItsSession) {
    const std::string src = ants_test::slurpClaudeStatusWidgets();
    EXPECT_NE(src.find("m_deferredChipClaudeStartMs = focusedState.claudeStartMs;"),
              std::string::npos)
        << "INV-6: the click must record the owning Claude's start time";
    const std::string body = functionBody(
        src, "void ClaudeStatusBarController::maybeFireDeferredChipSwitch");
    ASSERT_FALSE(body.empty()) << "maybeFireDeferredChipSwitch body not found";
    const auto endedPos = body.find("ss.state == ClaudeState::NotRunning");
    ASSERT_NE(endedPos, std::string::npos) << "INV-6: must drop on NotRunning";
    EXPECT_NE(body.find("ss.claudeStartMs != m_deferredChipClaudeStartMs"),
              std::string::npos)
        << "INV-6: must drop when another Claude replaced the one it was queued for";
    const auto dropPos = body.find("m_deferredChipTier.clear();", endedPos);
    const auto waitPos = body.find("ss.state != ClaudeState::Idle");
    ASSERT_NE(dropPos, std::string::npos);
    ASSERT_NE(waitPos, std::string::npos);
    EXPECT_LT(dropPos, waitPos)
        << "INV-6: the drop must come before the keep-waiting return";
}

// INV-7 (ANTS-6986, ANTS-7046) — a dropped deferral replaces the chip's
// "queued" tooltip with its recommendation again: both drop branches do so
// before they return, from the tip refreshModelChip stored.
TEST(DeferredChipSwitch, Inv7DroppedDeferralClearsQueuedTooltip) {
    const std::string src = ants_test::slurpClaudeStatusWidgets();
    const std::string body = functionBody(
        src, "void ClaudeStatusBarController::maybeFireDeferredChipSwitch");
    ASSERT_FALSE(body.empty()) << "maybeFireDeferredChipSwitch body not found";
    const std::string clearTip = "showRecommendTip(m_modelBtn);";
    const auto endedPos = body.find("ss.state == ClaudeState::NotRunning");
    const auto waitPos = body.find("ss.state != ClaudeState::Idle");
    // Non-fatal: a moved session-ended anchor must not hide the checks below.
    EXPECT_NE(endedPos, std::string::npos);
    EXPECT_NE(waitPos, std::string::npos);
    if (endedPos != std::string::npos && waitPos != std::string::npos) {
        const auto endedTip = body.find(clearTip, endedPos);
        EXPECT_TRUE(endedTip != std::string::npos && endedTip < waitPos)
            << "INV-7: the session-ended drop must clear the queued tooltip";
    }
    const auto noTermPos = body.find("if (!term)");
    const auto sendPos = body.find("sendModelSwitch(term,");
    ASSERT_NE(noTermPos, std::string::npos);
    ASSERT_NE(sendPos, std::string::npos);
    const auto noTermTip = body.find(clearTip, noTermPos);
    EXPECT_TRUE(noTermTip != std::string::npos && noTermTip < sendPos)
        << "INV-7: the tab-closed drop must clear the queued tooltip";
    // A fired switch hides the chip and empties the queued tooltip.
    EXPECT_NE(body.find("m_modelBtn->hide();", sendPos), std::string::npos)
        << "INV-7: a fired switch must hide the chip";
    EXPECT_NE(body.find("m_modelBtn->setToolTip(QString());", sendPos),
              std::string::npos)
        << "INV-7: a fired switch must empty the chip's tooltip";
    // The recommendation it puts back is the one the chip was shown with.
    const std::string refresh = functionBody(
        src, "void ClaudeStatusBarController::refreshModelChip");
    const auto stored = refresh.find("setProperty(kRecommendTipProp,");
    EXPECT_NE(stored, std::string::npos) << "the recommendation tip is not stored";
    EXPECT_NE(refresh.find(clearTip, stored), std::string::npos)
        << "the stored tip is not shown";
}
