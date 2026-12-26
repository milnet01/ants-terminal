// Why this exists: the auto-model nudge saved its answer through a fresh
// Config, which the config.json watcher took for an external edit — a
// reload, a closed Settings dialog and a toast, with m_config stale
// until then. See spec.md.

#include <regex>
#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#ifndef ANTS_SOURCE_DIR
#  error "ANTS_SOURCE_DIR compile definition required"
#endif

namespace {

}  // namespace

TEST(AutoModelNudgeSharedConfig, WritesThroughMConfig) {
    const std::string src =
        ants_test::slurpFile(ANTS_SOURCE_DIR "/src/mainwindow_tabs.cpp");
    const std::string body =
        ants_test::slurpFunctionBody(src, "void MainWindow::showClaudeAutoModelNudge(");
    ASSERT_FALSE(body.empty())
        << "precondition: showClaudeAutoModelNudge body not found";

    // INV-1 — a fresh Config's save is not in m_config.lastWrittenBytes(),
    // so the watcher misreads it as an external edit (config-hot-reload C1).
    EXPECT_FALSE(std::regex_search(
        ants_test::stripComments(body),
        std::regex(R"(\bConfig\s*[({;]|\bConfig\s+\w+\s*[({;=]|\bnew\s+Config\b)")))
        << "INV-1: showClaudeAutoModelNudge constructs a fresh Config";

    // INV-2 — both writes still happen, through m_config.
    EXPECT_NE(body.find("m_config.setClaudeAutoModelNudgeShown(true)"),
              std::string::npos)
        << "INV-2: the shown flag is not written through m_config";
    EXPECT_NE(body.find("m_config.setClaudeAutoModelSwitch(true)"),
              std::string::npos)
        << "INV-2: the switch is not written through m_config";
}
