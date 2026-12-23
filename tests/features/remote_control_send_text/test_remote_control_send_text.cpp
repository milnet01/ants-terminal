// Remote-control `send-text` — source-grep regression test.
// See spec.md.

#include <cstdio>
#include <regex>
#include <string>


#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif
#ifndef SRC_MAINWINDOW_H_PATH
#error "SRC_MAINWINDOW_H_PATH compile definition required"
#endif
#ifndef SRC_MAIN_CPP_PATH
#error "SRC_MAIN_CPP_PATH compile definition required"
#endif


static int runMain() {
    const std::string rc  = ants_test::slurpRemoteControl();
    const std::string mwh = ants_test::slurpFile(SRC_MAINWINDOW_H_PATH);
    const std::string mc  = ants_test::slurpFile(SRC_MAIN_CPP_PATH);

    int failures = 0;
    auto fail = [&](const char *msg) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++failures;
    };

    // INV-1: dispatch routes "send-text" to cmdSendText.
    std::regex routeSendText(
        R"(cmd\s*==\s*QLatin1String\s*\(\s*"send-text"\s*\)[\s\S]{0,200}?cmdSendText)");
    if (!std::regex_search(rc, routeSendText)) {
        fail("INV-1: RemoteControl::dispatch must route \"send-text\" to cmdSendText — "
             "drift would fall through to unknown-command and break automation");
    }

    // INV-2: cmdSendText validates text via isString.
    size_t cstPos = rc.find("RemoteControl::cmdSendText");
    if (cstPos == std::string::npos) {
        fail("INV-2a: RemoteControl::cmdSendText definition missing");
    } else {
        // The whole brace-matched body, so growth (the 0.7.12 raw-bypass +
        // filterControlChars delegation) cannot slide a target out of view.
        std::string body = ants_test::slurpFunctionBody(
            rc, "RemoteControl::cmdSendText");
        if (body.find("isString()") == std::string::npos) {
            fail("INV-2b: cmdSendText must validate the `text` field via isString() — "
                 "matches Kitty's \"text is required and must be a string\" contract");
        }
        // INV-3: an absent tab is told from tab 0 (not `toInt() == 0`).
        if (body.find("tabVal.isUndefined()") == std::string::npos) {
            fail("INV-3: cmdSendText must use isUndefined() to distinguish \"tab omitted\" "
                 "from \"tab 0\" — toInt()-based check silently targets tab 0");
        }
        // INV-4: calls sendToPty on the target.
        if (body.find("sendToPty(") == std::string::npos) {
            fail("INV-4: cmdSendText must call sendToPty on the target terminal");
        }
        // INV-7 (negative): must not auto-append a newline to `text`.
        // Auto-newline would surprise binary-stream callers. Detection
        // heuristic: scan for "text +" or "text += \"\\n\"" which would
        // be the typical spelling of such a bug.
        if (std::regex_search(body, std::regex(R"(text\s*(?:\+|\+=))"))) {
            fail("INV-7 (neg): cmdSendText must NOT auto-append a newline to `text` — "
                 "diverges from Kitty semantics and breaks binary-stream callers");
        }
    }

    // INV-5: MainWindow::terminalAtTab public + signature.
    std::regex atTabDecl(
        R"(TerminalWidget\s*\*\s*terminalAtTab\s*\(\s*int\s+\w+\s*\)\s*const\s*;)");
    if (!std::regex_search(mwh, atTabDecl)) {
        fail("INV-5: MainWindow::terminalAtTab(int) const declaration missing "
             "from mainwindow.h (must be public)");
    }

    // INV-5: both tab lookups refuse an index out of range.
    const std::string mwSrc = ants_test::stripComments(ants_test::slurpMainWindow());
    if (ants_test::slurpFunctionBody(mwSrc, "MainWindow::terminalAtTab(")
            .find("if (index < 0 || index >= m_tabWidget->count()) return nullptr;")
            == std::string::npos) {
        fail("INV-5b: terminalAtTab must return nullptr for an index out of range");
    }
    if (ants_test::slurpFunctionBody(mwSrc, "MainWindow::wakeTerminalAtTab(")
            .find("return terminalAtTab(index);") == std::string::npos) {
        fail("INV-5c: wakeTerminalAtTab must look up through terminalAtTab");
    }

    // INV-6: main.cpp reads stdin when --remote-text is absent for send-text.
    size_t mainSendPos = mc.find("\"send-text\"");
    if (mainSendPos == std::string::npos) {
        fail("INV-6a: main.cpp must branch on the \"send-text\" command to handle "
             "the stdin-read ergonomic");
    } else {
        // The send-text arm of the --remote dispatch chain, up to the next arm.
        std::string sendBlock =
            ants_test::regionBetween(mc, "\"send-text\"", "} else if (");
        // The read itself is RemoteCli::readStdin, which opens stdin.
        if (sendBlock.find("readStdin(") == std::string::npos ||
            ants_test::regionBetween(mc, "bool readStdin(", "\n    }\n")
                    .find("open(stdin") == std::string::npos) {
            fail("INV-6b: the send-text client branch must read stdin when "
                 "--remote-text is absent — shell-pipe ergonomics");
        }
    }

    if (failures > 0) {
        std::fprintf(stderr, "\n%d invariant(s) failed — see spec.md for context\n", failures);
        return 1;
    }
    std::printf("OK: remote-control `send-text` invariants present\n");
    return 0;
}

TEST(RemoteControlSendText, Main) {
    ASSERT_EQ(0, runMain());
}
