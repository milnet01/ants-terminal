// Feature-conformance source-grep for ANTS-3572 — MCP tokens-saved status-bar
// chip + persisted month / YTD / all-time aggregate. See spec.md and
// docs/specs/ANTS-3572-mcp-tokens-saved-status-bar.md. Pure math lives in token_usage_engine; this bundle
// locks the cross-file wiring (signals, single reset path, fold home, verb
// fields) that a pure test can't reach.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"
#include "config.h"

#include <QJsonObject>
#include <QTemporaryDir>

#include <string>
#include "../../_support/testfiles.h"

#ifndef SRC_CLAUDE_INTEGRATION_H_PATH
#error "SRC_CLAUDE_INTEGRATION_H_PATH required"
#endif
#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#error "ANTS_CLAUDEINTEGRATION_SOURCES required"
#endif
#ifndef ANTS_CLAUDESTATUSWIDGETS_SOURCES
#error "ANTS_CLAUDESTATUSWIDGETS_SOURCES required"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES required"
#endif
#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES required"
#endif

namespace {

size_t count(const std::string &hay, const std::string &needle) {
    size_t n = 0, pos = 0;
    while ((pos = hay.find(needle, pos)) != std::string::npos) {
        ++n;
        pos += needle.size();
    }
    return n;
}

}  // namespace

// TSC-1 (INV-6) — signals declared; the report-valued emit is in recordDispatch.
TEST(TokensSavedChip, SignalsAndSingleEmitHook) {
    const std::string h   = ants_test::slurpFile(SRC_CLAUDE_INTEGRATION_H_PATH);
    const std::string cpp = ants_test::slurpClaudeIntegration();
    EXPECT_TRUE(ants_test::contains(h, "void tokensSavedUpdated(qint64"))
        << "ClaudeIntegration must declare tokensSavedUpdated(qint64)";
    EXPECT_TRUE(ants_test::contains(h, "void tokenSessionEnding()"))
        << "ClaudeIntegration must declare tokenSessionEnding()";
    // The non-zero (report-valued) emit — distinct from the (0) refresh in
    // endTokenSession — proves the live signal fires from the dispatch hook.
    // ANTS-5104 — totalSaved() is the report's total without building the
    // report on every dispatch (TokenSavingsHelpers.TotalSavedMatchesTheReport).
    EXPECT_TRUE(ants_test::contains(cpp,
        "emit tokensSavedUpdated(m_tokenUsage.totalSaved())"))
        << "recordDispatch must emit the live session total (ANTS-3572 INV-6)";
}

// TSC-2 (INV-2/INV-3) — endTokenSession is the sole reset path (emit-before-
// reset), both reset sites delegate, MainWindow folds + connects (Direct).
TEST(TokensSavedChip, UnifiedResetPathAndFoldWiring) {
    const std::string h   = ants_test::slurpFile(SRC_CLAUDE_INTEGRATION_H_PATH);
    const std::string cpp = ants_test::slurpClaudeIntegration();
    const std::string mw  = ants_test::slurpMainWindow();

    // Exactly one m_tokenUsage.reset() in production code — inside
    // endTokenSession() — so every reset is fold-preceded (INV-2).
    EXPECT_EQ(count(cpp, "m_tokenUsage.reset()"), 1u)
        << "m_tokenUsage.reset() must appear exactly once (in endTokenSession)";
    EXPECT_TRUE(ants_test::contains(cpp, "void ClaudeIntegration::endTokenSession()"))
        << "endTokenSession() must be defined";
    // emit-before-reset ordering within endTokenSession's body.
    const auto ets = cpp.find("void ClaudeIntegration::endTokenSession()");
    EXPECT_NE(ets, std::string::npos);
    const std::string etsBody = ants_test::stripComments(ants_test::slurpFunctionBody(
        cpp, "void ClaudeIntegration::endTokenSession()"));
    const auto emitPos  = etsBody.find("emit tokenSessionEnding()");
    const auto resetPos = etsBody.find("m_tokenUsage.reset()");
    // Non-fatal: the delegation and MainWindow checks below still report.
    EXPECT_NE(emitPos,  std::string::npos)
        << "endTokenSession must emit tokenSessionEnding";
    EXPECT_NE(resetPos, std::string::npos);
    if (emitPos != std::string::npos && resetPos != std::string::npos) {
        EXPECT_LT(emitPos, resetPos)
            << "tokenSessionEnding must be emitted BEFORE reset (INV-3)";
    }

    // Both production reset sites delegate to endTokenSession.
    EXPECT_TRUE(ants_test::contains(h, "resetTokenUsage() { endTokenSession(); }"))
        << "resetTokenUsage() must delegate to endTokenSession()";
    EXPECT_TRUE(ants_test::contains(ants_test::stripComments(ants_test::slurpFunctionBody(
                        cpp, "QJsonObject ClaudeIntegration::mcpInitialize(")),
                    "endTokenSession();"))
        << "the initialize handler must call endTokenSession()";

    // MainWindow owns the fold + connects it (default AutoConnection → Direct;
    // the trailing ')' after the slot means no Qt::QueuedConnection arg).
    EXPECT_TRUE(ants_test::contains(mw, "void MainWindow::foldTokenSavingsIntoConfig()"))
        << "MainWindow must define foldTokenSavingsIntoConfig()";
    EXPECT_TRUE(ants_test::contains(mw, "m_claudeIntegration->endTokenSession()"))
        << "closeEvent must call endTokenSession() at quit";
    EXPECT_TRUE(ants_test::contains(mw, "&ClaudeIntegration::tokenSessionEnding,"))
        << "MainWindow must connect tokenSessionEnding";
    EXPECT_TRUE(ants_test::contains(mw, "&MainWindow::foldTokenSavingsIntoConfig)"))
        << "the connect must target the fold slot with no QueuedConnection arg";
}

// TSC-3 (INV-5/INV-11) — chip visibility gates + placement after the context bar.
TEST(TokensSavedChip, VisibilityGuardsAndPlacement) {
    const std::string cpp =
        ants_test::slurpClaudeStatusWidgets();
    EXPECT_TRUE(ants_test::contains(cpp, "claudeTokensSavedChipEnabled()"))
        << "render must gate on the enabled flag (INV-11)";
    // ANTS-3579 — the visibility guard is now per-project stored+session
    // (refreshTokensSavedChip), superseding the old global `sessionSaved <= 0`.
    EXPECT_TRUE(ants_test::contains(cpp, "storedLife + sessionTokens <= 0"))
        << "render must hide when the focused project's stored+session is 0";
    EXPECT_TRUE(ants_test::contains(cpp, "m_tokensSavedChip->hide()"))
        << "render must have a hide() path";
    const auto ctx  = cpp.find("addPermanentWidget(m_contextBar)");
    const auto chip = cpp.find("addPermanentWidget(m_tokensSavedChip)");
    ASSERT_NE(ctx,  std::string::npos);
    ASSERT_NE(chip, std::string::npos);
    EXPECT_LT(ctx, chip)
        << "the chip must be added AFTER the context bar (ANTS-3572 § 2.1)";
}

// TSC-4 (INV-7) — no persistence in the dispatch layer.
TEST(TokensSavedChip, NoPersistenceInDispatchLayer) {
    const std::string cpp = ants_test::slurpClaudeIntegration();
    EXPECT_FALSE(ants_test::contains(cpp, "setClaudeTokensSaved"))
        << "the dispatch layer must not write the aggregate (INV-7)";
}

// TSC-5 (INV-10) — verb fields live in the response, not the input schema.
TEST(TokensSavedChip, VerbFieldsInResponseNotSchema) {
    const std::string rc = ants_test::slurpRemoteControl();
    const std::string ci = ants_test::slurpClaudeIntegration();
    EXPECT_TRUE(ants_test::contains(rc, "env[\"month_saved\"]"));
    EXPECT_TRUE(ants_test::contains(rc, "env[\"ytd_saved\"]"));
    EXPECT_TRUE(ants_test::contains(rc, "env[\"lifetime_saved\"]"));
    EXPECT_TRUE(ants_test::contains(rc, "env[\"monthly\"]"));
    // The response field names must NOT appear in the token_usage inputSchema
    // (they are outputs, not call args) — the schema is built in
    // claudeintegration.cpp and never mentions them.
    for (const char *field : {"month_saved", "ytd_saved", "lifetime_saved",
                              "\"monthly\""}) {
        EXPECT_FALSE(ants_test::contains(ci, field))
            << field << ": aggregate fields must not be declared as input args (INV-10)";
    }
}

// TSC-6 (INV-4 / § 2.4) — month bucket key format.
TEST(TokensSavedChip, MonthKeyFormat) {
    const std::string fold = ants_test::stripComments(ants_test::slurpFunctionBody(
        ants_test::slurpMainWindow(), "void MainWindow::foldTokenSavingsIntoConfig()"));
    EXPECT_TRUE(ants_test::contains(fold, "const QString month = QDate::currentDate().toString(\"yyyy-MM\")"))
        << "the fold must derive the bucket key via toString(\"yyyy-MM\")";
}

// TSC-7 (INV-12) — the fold never touches failed-byte waste.
TEST(TokensSavedChip, FoldExcludesFailedBytes) {
    const std::string mw = ants_test::slurpMainWindow();
    EXPECT_FALSE(ants_test::contains(mw, "totalFailedBytes"))
        << "gross-saved only: the fold must not reference totalFailedBytes";
}

// TSC-8 (INV-1) — the summary combines stored + live session.
TEST(TokensSavedChip, SummaryAddsSessionToStored) {
    const std::string summary = ants_test::squashWhitespace(ants_test::stripComments(
        ants_test::slurpFunctionBody(ants_test::slurpMainWindow(),
                                     "TokenSavingsSummary MainWindow::tokenSavingsSummary(")));
    EXPECT_TRUE(ants_test::contains(summary,
                    "out.lifetime = m_config.claudeTokensSavedLifetime() + session;"))
        << "summary must add the stored lifetime to the session";
    EXPECT_TRUE(ants_test::contains(summary, "tokenUsageReport(false).totalSaved"))
        << "summary must add the live session total (INV-1 +session term)";
}

// TSC-9 (ANTS-5092) — the per-dispatch nudge is coalesced onto a timer.
TEST(TokensSavedChip, DispatchNudgeIsCoalesced) {
    const std::string cpp =
        ants_test::slurpClaudeStatusWidgets();
    const auto at = cpp.find("&ClaudeIntegration::tokensSavedUpdated,");
    ASSERT_NE(at, std::string::npos);
    const auto end = cpp.find(");", cpp.find('}', at));
    ASSERT_NE(end, std::string::npos);
    const std::string conn = cpp.substr(at, end - at);
    EXPECT_FALSE(ants_test::contains(conn, "refreshTokensSavedChip()"))
        << "TSC-9: the nudge must not refresh the chip per MCP call";
    EXPECT_TRUE(ants_test::contains(conn, "m_tokensSavedRefresh->start()"))
        << "TSC-9: the nudge starts the coalescing timer";
}

// TSC-10 (ANTS-7346) — the pill reads the peer snapshots only once they moved.
TEST(TokensSavedChip, PeerSnapshotsReadOnlyWhenStale) {
    const std::string cpp =
        ants_test::slurpClaudeStatusWidgets();
    const std::string body = ants_test::slurpFunctionBody(
        cpp, "ClaudeStatusBarController::refreshTokensSavedChip");
    ASSERT_FALSE(body.empty());
    const auto stale = body.find("if (m_peerUsageStale");
    const auto read = body.find("readPeerSnapshots(");
    ASSERT_NE(read, std::string::npos);
    ASSERT_NE(stale, std::string::npos)
        << "TSC-10: every refresh lists and parses every peer snapshot";
    EXPECT_LT(stale, read) << "TSC-10: the read is not behind the stale check";
    EXPECT_TRUE(ants_test::contains(body.substr(stale, read - stale), "hasExpired(kPeerUsageMaxAgeMs)"))
        << "TSC-10: without the watcher the peer totals never move again";

    const std::string mw = ants_test::slurpMainWindow();
    const std::string watch = ants_test::regionBetween(
        mw, "connect(&m_peerFoldThrottle, &QTimer::timeout", "});");
    EXPECT_TRUE(ants_test::contains(watch, "markPeerUsageStale()"))
        << "TSC-10: a change in the snapshot directory never reaches the pill";
    const std::string settle = ants_test::regionBetween(
        mw, "void MainWindow::settleClaimedPeers(", "\n}\n");
    EXPECT_TRUE(ants_test::contains(settle, "markPeerUsageStale()"))
        << "TSC-10: the pill keeps counting snapshots a fold released";
}

// ANTS-3572 — tokens-saved chip flag defaults TRUE (a token-saving surface
// ships enabled); the three data keys default empty/zero on a fresh config.
TEST(TokensSavedChip, TokensSavedDefaults) {
    ants_test::XdgGuard env;
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    env.setEnv("XDG_CONFIG_HOME", dir.path().toUtf8());
    Config cfg;
    EXPECT_TRUE(cfg.claudeTokensSavedChipEnabled());
    EXPECT_TRUE(cfg.claudeTokensSavedMonthly().isEmpty());
    EXPECT_EQ(cfg.claudeTokensSavedLifetime(), 0);
    EXPECT_TRUE(cfg.claudeTokensSavedSince().isEmpty());
}

// ANTS-3572 — the chip flag saves on set (normal idiom); the three DATA
// setters are store-only, so they persist only after an explicit save()
// (ANTS-3572 INV-7 — the fold batches all three behind one write).
TEST(TokensSavedChip, TokensSavedRoundTrip) {
    ants_test::XdgGuard env;
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    env.setEnv("XDG_CONFIG_HOME", dir.path().toUtf8());
    {
        Config cfg;
        cfg.setClaudeTokensSavedChipEnabled(false);  // saves immediately
        QJsonObject monthly;
        monthly["2026-07"] = 5000.0;
        cfg.setClaudeTokensSavedMonthly(monthly);    // store-only
        cfg.setClaudeTokensSavedLifetime(123456);    // store-only
        cfg.setClaudeTokensSavedSince("2026-07-18"); // store-only
        cfg.save();                        // single write (ANTS-3572 INV-7)
    }
    Config cfg2;
    EXPECT_FALSE(cfg2.claudeTokensSavedChipEnabled());
    EXPECT_EQ(cfg2.claudeTokensSavedLifetime(), 123456);
    EXPECT_EQ(static_cast<qint64>(
                  cfg2.claudeTokensSavedMonthly().value("2026-07").toDouble()),
              5000);
    EXPECT_EQ(cfg2.claudeTokensSavedSince(), QString("2026-07-18"));
}

// ANTS-3572 — the store-only data setters do NOT persist without a save()
// (proves ANTS-3572 INV-7's "no per-call write" — a bare setter leaves disk untouched).
TEST(TokensSavedChip, TokensSavedDataSettersAreStoreOnly) {
    ants_test::XdgGuard env;
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    env.setEnv("XDG_CONFIG_HOME", dir.path().toUtf8());
    {
        Config cfg;
        cfg.setClaudeTokensSavedLifetime(999);  // store-only, no save()
    }
    Config cfg2;
    EXPECT_EQ(cfg2.claudeTokensSavedLifetime(), 0)
        << "a store-only setter must not persist without an explicit save()";
}
