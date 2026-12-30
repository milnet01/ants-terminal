// Feature-conformance test for ANTS-1951 — auto-confirm the "Switch model?"
// dialog for user-typed /model commands. See spec.md.
//
// Pure gate: ModelSwitchConfirm::shouldAutoConfirmUnarmedSwitch(dialogVisible,
// handshakeInFlight, alreadyConfirmed, claudeRunning, permissionPending,
// userTypedModel) returns true only when a dialog is visible, no
// Ants-initiated handshake is already polling it, we have not already pressed
// ENTER for this dialog instance, Claude Code runs in the tab, no permission
// prompt is pending, and the user just submitted /model there (ANTS-6437, with
// the tracker that sees it).

#include <gtest/gtest.h>
#include <QString>
#include "modelcommandtracker.h"
#include "modelswitchconfirm.h"

#include "../../_support/srcgrep.h"

using ModelSwitchConfirm::shouldAutoConfirmUnarmedSwitch;

// The happy path: dialog up, nobody else handling it, not yet confirmed →
// press ENTER.
TEST(UnarmedConfirm, FiresOnlyWhenAllConditionsHold) {
    EXPECT_TRUE(shouldAutoConfirmUnarmedSwitch(
        /*dialogVisible=*/true,
        /*handshakeInFlight=*/false, /*alreadyConfirmed=*/false,
        /*claudeRunning=*/true, /*permissionPending=*/false,
        /*userTypedModel=*/true));
}

// No dialog on screen → nothing to confirm.
TEST(UnarmedConfirm, NoDialogNoFire) {
    EXPECT_FALSE(shouldAutoConfirmUnarmedSwitch(false, false, false, true, false, true));
}

// An Ants-initiated handshake owns this dialog → stand down (no double ENTER).
TEST(UnarmedConfirm, HandshakeInFlightStandsDown) {
    EXPECT_FALSE(shouldAutoConfirmUnarmedSwitch(true, true, false, true, false, true));
}

// Already pressed ENTER for this dialog instance → don't press again.
TEST(UnarmedConfirm, LatchPreventsDoublePress) {
    EXPECT_FALSE(shouldAutoConfirmUnarmedSwitch(true, false, true, true, false, true));
}

// ANTS-6433 — the dialog's words can come from any output, such as `cat` of a
// file in a bare shell. Without Claude Code in the tab, never press ENTER.
TEST(UnarmedConfirm, NoClaudeInTabNeverFires) {
    EXPECT_FALSE(shouldAutoConfirmUnarmedSwitch(true, false, false,
                                                /*claudeRunning=*/false, false, true));
}

// ANTS-6433 — a pending permission prompt takes ENTER as "1. Yes", so the words
// shown inside it (a command quoting them) must not make Ants approve it.
TEST(UnarmedConfirm, PermissionPromptNeverFires) {
    EXPECT_FALSE(shouldAutoConfirmUnarmedSwitch(true, false, false, true,
                                                /*permissionPending=*/true, true));
}

// ANTS-6437 — at idle, with no prompt pending, output can still show the
// dialog's words. Without a /model the user just typed, never press ENTER.
TEST(UnarmedConfirm, NoRecentUserModelCommandNeverFires) {
    EXPECT_FALSE(shouldAutoConfirmUnarmedSwitch(true, false, false, true,
                                                false, /*userTypedModel=*/false));
}

// ANTS-6433 / ANTS-6437 — both callers feed the gate the focused shell's
// tracked state and the tab's /model stamp, not constants.
// ANTS-6890 — one call to the gate, in unarmedConfirmDue, which both use.
TEST(UnarmedConfirm, CallersPassTheTrackedState) {
    const std::string src = ants_test::slurpClaudeStatusWidgets();
    const std::string call = "ModelSwitchConfirm::shouldAutoConfirmUnarmedSwitch(";
    ASSERT_EQ(ants_test::countOccurrences(src, call), 1u);
    const size_t at = src.find(call);
    const std::string args = src.substr(at, src.find(';', at) - at);
    EXPECT_NE(args.find("ss.state != ClaudeState::NotRunning, ss.awaitingInput,"),
              std::string::npos) << args;
    EXPECT_NE(args.find("userTypedModelRecently(focused)"), std::string::npos) << args;
    EXPECT_LT(args.size(), 400u) << args;
    EXPECT_NE(ants_test::slurpFunctionBody(src, "::unarmedConfirmDue(").find(call),
              std::string::npos) << "the gate call is not in unarmedConfirmDue";
    for (const char *caller : {"::maybeAutoConfirmUserModelSwitch()",
                               "::pollUnarmedSwitchConfirm(int attempt)"}) {
        EXPECT_NE(ants_test::slurpFunctionBody(src, caller)
                      .find("unarmedConfirmDue(focused, visible)"),
                  std::string::npos) << caller;
    }
}

// ANTS-4944 — the tick arms the poll burst only after a typed /model, and
// never while a dialog is up, confirmed, or owned by an Ants handshake.
TEST(UnarmedConfirm, BurstArmsOnlyAfterATypedModelCommand) {
    using ModelSwitchConfirm::shouldArmUnarmedPoll;
    EXPECT_TRUE(shouldArmUnarmedPoll(false, false, false, /*userTypedModel=*/true));
    EXPECT_FALSE(shouldArmUnarmedPoll(false, false, false, /*userTypedModel=*/false));
    EXPECT_FALSE(shouldArmUnarmedPoll(/*dialogVisible=*/true, false, false, true));
    EXPECT_FALSE(shouldArmUnarmedPoll(false, /*alreadyConfirmed=*/true, false, true));
    EXPECT_FALSE(shouldArmUnarmedPoll(false, false, /*handshakeInFlight=*/true, true));
}

// ANTS-4944 — the one place that starts a burst is guarded by that gate, fed
// the focused tab's /model stamp.
TEST(UnarmedConfirm, BurstStartIsGatedOnTheStamp) {
    const std::string src = ants_test::slurpClaudeStatusWidgets();
    const std::string start = "pollUnarmedSwitchConfirm(0)";
    const size_t at = src.find(start);
    ASSERT_NE(at, std::string::npos);
    EXPECT_EQ(src.find(start, at + 1), std::string::npos) << "a second burst start";
    const size_t gate = src.rfind("ModelSwitchConfirm::shouldArmUnarmedPoll(", at);
    ASSERT_NE(gate, std::string::npos) << "the burst start has no arm gate before it";
    const std::string between = src.substr(gate, at - gate);
    EXPECT_NE(between.find("userTypedModelRecently(focused)"), std::string::npos) << between;
    // The guarded block is a few lines; a gate further back guards something else.
    EXPECT_LT(between.size(), 600u) << between;
}

// ANTS-6437 — the per-tab tracker of a typed `/model` line.
namespace {
using ModelSwitchConfirm::ModelCommandTracker;
using ModelSwitchConfirm::feedModelCommandKey;
using K = ModelSwitchConfirm::TypedKey;

// Types `text` then Enter; returns whether the tracker saw a /model line.
bool typeAndSubmit(ModelCommandTracker &t, const QString &text) {
    for (const QChar c : text) feedModelCommandKey(t, K::Text, QString(c));
    return feedModelCommandKey(t, K::Enter, QString());
}
}  // namespace

TEST(UnarmedConfirm, TrackerSeesTypedModelCommands) {
    ModelCommandTracker t;
    EXPECT_TRUE(typeAndSubmit(t, QStringLiteral("/model")));
    EXPECT_TRUE(typeAndSubmit(t, QStringLiteral("/model sonnet")));
    // `/mo` picked from Claude Code's slash menu with Enter.
    EXPECT_TRUE(typeAndSubmit(t, QStringLiteral("/mo")));
}

TEST(UnarmedConfirm, TrackerIgnoresOtherLines) {
    ModelCommandTracker t;
    EXPECT_FALSE(typeAndSubmit(t, QStringLiteral("")));
    EXPECT_FALSE(typeAndSubmit(t, QStringLiteral("/m")));
    EXPECT_FALSE(typeAndSubmit(t, QStringLiteral("/mcp")));
    EXPECT_FALSE(typeAndSubmit(t, QStringLiteral("please /model")));
    EXPECT_FALSE(typeAndSubmit(t, QStringLiteral("ls /mo")));
    // Enter resets the line: the next empty Enter is not a /model.
    EXPECT_TRUE(typeAndSubmit(t, QStringLiteral("/model")));
    EXPECT_FALSE(feedModelCommandKey(t, K::Enter, QString()));
}

TEST(UnarmedConfirm, TrackerFollowsBackspace) {
    ModelCommandTracker t;
    // "/x", erase the x, then "mo" → the line reads "/mo".
    feedModelCommandKey(t, K::Text, QStringLiteral("/"));
    feedModelCommandKey(t, K::Text, QStringLiteral("x"));
    feedModelCommandKey(t, K::Backspace, QString());
    EXPECT_TRUE(typeAndSubmit(t, QStringLiteral("mo")));
    // "/mo", erase back to "/m", then "cp" → "/mcp".
    for (const QChar c : QStringLiteral("/mo")) feedModelCommandKey(t, K::Text, QString(c));
    feedModelCommandKey(t, K::Backspace, QString());
    EXPECT_FALSE(typeAndSubmit(t, QStringLiteral("cp")));
}

TEST(UnarmedConfirm, TrackerTabKeepsTheLine) {
    ModelCommandTracker t;
    for (const QChar c : QStringLiteral("/mo")) feedModelCommandKey(t, K::Text, QString(c));
    feedModelCommandKey(t, K::Tab, QString());
    EXPECT_TRUE(feedModelCommandKey(t, K::Enter, QString()));
}

// A cursor move or control key makes the line unknown, so it never counts.
TEST(UnarmedConfirm, TrackerOtherKeyMakesTheLineUnknown) {
    ModelCommandTracker t;
    for (const QChar c : QStringLiteral("/mo")) feedModelCommandKey(t, K::Text, QString(c));
    feedModelCommandKey(t, K::Other, QString());
    EXPECT_FALSE(feedModelCommandKey(t, K::Enter, QString()));
}

// ANTS-7288 (LD716) — backspacing to the start of an unknown line does not
// make it known: the cursor may have moved, so "/mo" typed now proves nothing.
TEST(UnarmedConfirm, Ants7288BackspaceKeepsAnUnknownLineUnknown) {
    ModelCommandTracker t;
    feedModelCommandKey(t, K::Text, QStringLiteral("ab"));
    feedModelCommandKey(t, K::Other, QString());
    for (int i = 0; i < 3; ++i) feedModelCommandKey(t, K::Backspace, QString());
    EXPECT_FALSE(typeAndSubmit(t, QStringLiteral("/mo")));
}

// The window opens at a stamp and closes kUserModelCommandWindowMs later.
TEST(UnarmedConfirm, ModelCommandWindow) {
    using ModelSwitchConfirm::modelCommandRecent;
    using ModelSwitchConfirm::kUserModelCommandWindowMs;
    EXPECT_FALSE(modelCommandRecent(/*stampMs=*/-1, /*nowMs=*/1000));
    EXPECT_TRUE(modelCommandRecent(1000, 1000));
    EXPECT_TRUE(modelCommandRecent(1000, 1000 + kUserModelCommandWindowMs));
    EXPECT_FALSE(modelCommandRecent(1000, 1001 + kUserModelCommandWindowMs));
    EXPECT_FALSE(modelCommandRecent(5000, 1000));  // a stamp in the future
}

// INV-8 — ENTER is all either confirm path types: a prompt after it would
// start work the user did not ask for (ANTS-1958, ANTS-1959).
TEST(UnarmedConfirm, NothingIsTypedAfterTheConfirm) {
    const std::string src =
        ants_test::stripComments(ants_test::slurpClaudeStatusWidgets());
    for (const char *fn : {"::maybeAutoConfirmUserModelSwitch()",
                           "::pollUnarmedSwitchConfirm(int attempt)"}) {
        const std::string body = ants_test::slurpFunctionBody(src, fn);
        EXPECT_EQ(ants_test::countOccurrences(body, "sendToPty("), 1u) << fn;
        EXPECT_NE(body.find("sendToPty(\"\\r\")"), std::string::npos) << fn;
    }
}
