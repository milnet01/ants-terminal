// ANTS-1312 — feature-conformance test for last_selection MCP. Pure
// source-grep wiring contract: the live behaviour is delegated to
// TerminalWidget::selectedText() which has its own coverage. See spec.md.

#include "../../_support/expect.h"

#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#ifndef SRC_REMOTECONTROL_H_PATH
#error "SRC_REMOTECONTROL_H_PATH compile definition required"
#endif
#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif
#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {

bool contains(const std::string &hay, const char *needle) {
    return hay.find(needle) != std::string::npos;
}

}  // namespace

TEST(McpLastSelection, WiringContract) {
    expect_reset();

    const std::string rcHdr = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    const std::string rcCpp = ants_test::slurpRemoteControl();
    const std::string mwCpp = ants_test::slurpMainWindow();
    const std::string ciCpp = ants_test::slurpClaudeIntegration();

    // INV-1 — declaration + definition.
    expect(contains(rcHdr, "cmdLastSelection"),
           "INV-1: declared in remotecontrol.h");
    expect(contains(rcCpp, "RemoteControl::cmdLastSelection"),
           "INV-1: defined in remotecontrol.cpp");

    // INV-2 — mainwindow registration with TabSpecific contract.
    const std::string entry = ants_test::regionBetween(
        mwCpp, "registerToolProvider(\"last_selection\"", "registerToolProvider(");
    expect(contains(entry, "CallerCwdContract::TabSpecific") &&
           contains(entry, "&RemoteControl::cmdLastSelection"),
           "INV-2: last_selection registered TabSpecific in mainwindow.cpp");

    // INV-3 — claudeintegration descriptor.
    expect(contains(ciCpp, "t[\"name\"] = \"last_selection\""),
           "INV-3: tool descriptor present");

    // INV-4 — explicit `tab` override allowlist.
    expect(contains(ciCpp,
               "toolName == QLatin1String(\"last_selection\")"),
           "INV-4: tabSpecificAcceptsTabIndex membership");

    // INV-5 — token-cost entry.
    expect(ants_test::squashWhitespace(ciCpp).find(
               "{QStringLiteral(\"last_selection\"), {200, 2000}}") != std::string::npos,
           "INV-5: last_selection's own token-cost row");

    // INV-6 — kindForName terminal bucket.
    expect(contains(ciCpp,
               "name == QLatin1String(\"last_selection\")"),
           "INV-6: kindForName terminal-bucket membership");

    // INV-7 — callerCwdContractFor TabSpecific.
    expect(contains(ciCpp,
               "if (toolName == QStringLiteral(\"last_selection\"))    return C::TabSpecific;"),
           "INV-7: callerCwdContractFor TabSpecific branch");

    // INV-8 — delegates to TerminalWidget::selectedText (single source
    //         of truth, no reimplementation in cmdLastSelection).
    // ANTS-5623 — through the tail-capped overload, so no empty brackets.
    const std::string handler = ants_test::stripComments(ants_test::slurpFunctionBody(
        rcCpp, "RemoteControl::cmdLastSelection("));
    expect(contains(handler, "->selectedText("),
           "INV-8: cmdLastSelection calls selectedText()");

    // INV-9 — has_selection / text fields in the envelope.
    expect(contains(handler, "\"has_selection\""),
           "INV-9: response envelope carries has_selection field");
    // The text key is always set, so it is "" when nothing is selected.
    expect(contains(ants_test::squashWhitespace(ants_test::slurpFunctionBody(
                        rcCpp, "RemoteControl::cmdLastSelection(")),
                    "out[QStringLiteral(\"text\")] = text;"),
           "INV-9: text is set whether or not anything is selected");
    // ANTS-6886 — through terminalForRequest, whose refusal is no_window.
    expect(contains(ants_test::slurpFunctionBody(rcCpp, "RemoteControl::cmdLastSelection("),
                    "terminalForRequest(req, tabVal, \"last_selection\""),
           "INV-10: refuses with no_window message when no terminal");

    EXPECT_EQ(0, expect_failures());
}
