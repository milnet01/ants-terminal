// ANTS-1735 §2.5 outcome fill-in tick wiring guard. The pure
// `ModelSwitchLedger::computeOutcome` helper is exercised by
// tests/features/model_switch_ledger/; this test source-greps the
// controller method and its mainwindow timer wire-site.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include <regex>
#include <string>

#ifndef ANTS_CLAUDESTATUSWIDGETS_SOURCES
#error "ANTS_CLAUDESTATUSWIDGETS_SOURCES compile definition required"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif

// fillPendingLedgerOutcomes exists and is throttled via m_lastPendingFillMs +
// kPendingFillIntervalMs (the §2.5 cadence — 30 s).
TEST(ModelAutoSwitchOutcomeFillin, ThrottleBail) {
    const std::string src = ants_test::slurpClaudeStatusWidgets();
    const std::string body = ants_test::squashWhitespace(ants_test::stripComments(
        ants_test::slurpFunctionBody(
            src, "void ClaudeStatusBarController::fillPendingLedgerOutcomes()")));
    ASSERT_FALSE(body.empty()) << "throttling overload not found";
    EXPECT_NE(body.find("nowMs - m_lastPendingFillMs < kPendingFillIntervalMs) "
                        "{ return; }"),
              std::string::npos)
        << "fill-in must bail inside kPendingFillIntervalMs of the last run";
}

// The pure helper is the entry point — no inline reimplementation.
TEST(ModelAutoSwitchOutcomeFillin, CallsComputeOutcome) {
    const std::string src = ants_test::slurpClaudeStatusWidgets();
    const std::string fill = ants_test::stripComments(ants_test::slurpFunctionBody(
        src, "void ClaudeStatusBarController::fillPendingLedgerOutcomes(\n"
             "    const QString &ledgerPath"));
    EXPECT_NE(fill.find("ModelSwitchLedger::computeOutcome("), std::string::npos)
        << "fill-in must delegate to ModelSwitchLedger::computeOutcome";
    EXPECT_NE(src.find("ModelSwitchLedger::writeRecords("), std::string::npos)
        << "fill-in must persist via writeRecords";
}

// Read-only when nothing changed — must check `fill.changed` before writing.
TEST(ModelAutoSwitchOutcomeFillin, WriteOnlyWhenChanged) {
    const std::string src = ants_test::slurpClaudeStatusWidgets();
    // The body should reference `fill.changed` and gate writeRecords on the
    // changed records — no unconditional writes per tick.
    // The path overload does the work; the no-argument one only throttles
    // and delegates to it.
    const std::string body = ants_test::slurpFunctionBody(
        src, "void ClaudeStatusBarController::fillPendingLedgerOutcomes(\n"
             "    const QString &ledgerPath");
    ASSERT_FALSE(body.empty()) << "path overload not found";
    EXPECT_TRUE(body.find(".changed") != std::string::npos)
        << "writeRecords must be gated on a changed flag — no unconditional "
           "per-tick writes";
    const auto writePos = body.find("ModelSwitchLedger::writeRecords(");
    ASSERT_NE(writePos, std::string::npos);
    const std::string preWrite = body.substr(0, writePos);
    EXPECT_NE(preWrite.find("if (!changed.isEmpty())"), std::string::npos)
        << "writeRecords must sit inside an `if (!changed.isEmpty())` guard";
}

// Contract item 2 — a ledger with nothing pending returns before the
// per-record work.
TEST(ModelAutoSwitchOutcomeFillin, NothingPendingReturnsEarly) {
    const std::string body = ants_test::squashWhitespace(ants_test::stripComments(
        ants_test::slurpFunctionBody(
            ants_test::slurpClaudeStatusWidgets(),
            "void ClaudeStatusBarController::fillPendingLedgerOutcomes(\n"
            "    const QString &ledgerPath")));
    const auto bail = body.find("if (!hasPending) return;");
    ASSERT_NE(bail, std::string::npos) << "the nothing-pending return is gone";
    EXPECT_LT(bail, body.find("ModelSwitchLedger::computeOutcome("));
}

// MainWindow wires the fill-in onto the 2 s status timer next to
// refreshAutoModelSwitch (same connect block).
TEST(ModelAutoSwitchOutcomeFillin, WiredOnStatusTimer) {
    const std::string src = ants_test::slurpMainWindow();
    const std::regex wired(
        R"(connect\(\s*m_statusTimer,\s*&QTimer::timeout,[^;]*&ClaudeStatusBarController::fillPendingLedgerOutcomes\))");
    EXPECT_TRUE(std::regex_search(ants_test::stripComments(src), wired))
        << "fill-in must be connected to m_statusTimer's timeout (the 2 s tick)";
}
