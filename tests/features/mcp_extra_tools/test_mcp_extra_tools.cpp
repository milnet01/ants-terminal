// Source-grep harness for ANTS-1244 — pins the wiring contract for
// the 3 new MCP tools (roadmap_query, tab_list, get_text) added on
// top of the 6 existing tools. See spec.md.
//
// Exit 0 = all 7 invariants hold.

#include <cstdio>
#include <regex>
#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif
#ifndef SRC_CLAUDE_INTEGRATION_H_PATH
#error "SRC_CLAUDE_INTEGRATION_H_PATH compile definition required"
#endif
#ifndef SRC_REMOTECONTROL_H_PATH
#error "SRC_REMOTECONTROL_H_PATH compile definition required"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif

namespace {


bool contains(const std::string &hay, const char *needle) {
    return hay.find(needle) != std::string::npos;
}

int fail(const char *label, const char *why) {
    std::fprintf(stderr, "[%s] FAIL: %s\n", label, why);
    return 1;
}

}  // namespace

static int runMain() {
    const std::string ciCpp = ants_test::slurpClaudeIntegration();
    const std::string ciHdr = ants_test::slurpFile(SRC_CLAUDE_INTEGRATION_H_PATH);
    const std::string rcHdr = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    const std::string mwCpp = ants_test::slurpMainWindow();

    int failures = 0;
    auto inv = [&](int n, bool ok, const char *why) {
        if (!ok) {
            char buf[16];
            std::snprintf(buf, sizeof buf, "INV-%d", n);
            failures += fail(buf, why);
        }
    };

    // INV-1 — tools/list registers the 3 new tool names.
    inv(1, contains(ciCpp, "\"roadmap_query\""),
        "tools/list missing \"roadmap_query\" name registration");
    inv(1, contains(ciCpp, "\"tab_list\""),
        "tools/list missing \"tab_list\" name registration");
    inv(1, contains(ciCpp, "\"get_text\""),
        "tools/list missing \"get_text\" name registration");

    // INV-2 — each new tool has a tools/list schema entry naming it.
    // ANTS-1253 collapsed the per-tool `toolName == "..."` dispatch
    // clauses into a single `m_toolProviders.find(toolName)` lookup,
    // so we re-anchor the tool-name check to the schema-builder line
    // (e.g. `roadmapTool["name"] = "roadmap_query"`).
    std::regex schemaRq(R"("name"\]\s*=\s*"roadmap_query")");
    std::regex schemaTl(R"("name"\]\s*=\s*"tab_list")");
    std::regex schemaGt(R"("name"\]\s*=\s*"get_text")");
    inv(2, std::regex_search(ciCpp, schemaRq),
        "tools/list schema missing roadmap_query name entry");
    inv(2, std::regex_search(ciCpp, schemaTl),
        "tools/list schema missing tab_list name entry");
    inv(2, std::regex_search(ciCpp, schemaGt),
        "tools/list schema missing get_text name entry");

    // INV-3 — claudeintegration.h declares the single registry surface
    // (ANTS-1253). The per-tool setters / members no longer exist —
    // they collapsed into registerToolProvider + m_toolProviders.
    // ANTS-1419: signature gained a CallerCwdContract second positional
    // argument so per-tool security contracts live next to the
    // registration call. The original (name, handler) shape was
    // replaced — accept either declaration order so this anchor stays
    // forgiving of future formatting tweaks.
    inv(3, contains(ciHdr,
            "registerToolProvider(const QString &name,") &&
           contains(ciHdr, "CallerCwdContract contract") &&
           contains(ciHdr, "ToolHandler handler"),
        "registerToolProvider not declared with (QString, "
        "CallerCwdContract, ToolHandler) signature "
        "(ANTS-1253 + ANTS-1419)");
    inv(3, contains(ciHdr,
            "using ToolHandler ="),
        "claudeintegration.h missing ToolHandler type alias (ANTS-1253)");

    for (const char *gone : {"setRoadmapQueryProvider", "setTabListProvider",
                             "setGetTextProvider"})
        inv(3, !contains(ciHdr, gone),
            "claudeintegration.h brought back a per-tool setter");
    for (const char *gone : {"m_roadmapQueryProvider", "m_tabListProvider",
                             "m_getTextProvider"})
        inv(4, !contains(ciHdr, gone),
            "claudeintegration.h brought back a per-tool member");

    // INV-4 — single registry member exists.
    inv(4, contains(ciHdr, "m_toolProviders"),
        "claudeintegration.h missing m_toolProviders registry member (ANTS-1253)");

    // INV-5 — remotecontrol.h promotes the 3 cmd handlers to public.
    // We need to find each handler's declaration AFTER a `public:` and
    // BEFORE the next `private:` (if any). Simplest invariant: the
    // method declarations must appear inside a public section.
    //
    // The header has at most one `private:` section before the methods'
    // current home; check that each method appears AFTER a `public:` and
    // either (a) before any `private:` or (b) the method appears in a
    // public block (we re-scan for the closest preceding access label).
    auto isInPublicSection = [&](const std::string &needle) {
        size_t pos = rcHdr.find(needle);
        if (pos == std::string::npos) return false;
        // Find the closest preceding `public:` or `private:` label.
        size_t publicPos  = rcHdr.rfind("public:", pos);
        size_t privatePos = rcHdr.rfind("private:", pos);
        size_t protectedPos = rcHdr.rfind("protected:", pos);
        size_t closest = std::string::npos;
        auto setIfCloser = [&](size_t p) {
            if (p == std::string::npos) return;
            if (closest == std::string::npos || p > closest) closest = p;
        };
        setIfCloser(publicPos);
        setIfCloser(privatePos);
        setIfCloser(protectedPos);
        if (closest == std::string::npos) return false;
        // Compare against the public label position
        return closest == publicPos;
    };
    inv(5, isInPublicSection("cmdRoadmapQuery"),
        "remotecontrol.h: cmdRoadmapQuery not in a public: section");
    inv(5, isInPublicSection("cmdTabList"),
        "remotecontrol.h: cmdTabList not in a public: section");
    inv(5, isInPublicSection("cmdGetText"),
        "remotecontrol.h: cmdGetText not in a public: section");

    // INV-6 — setupClaudeMcpProviders registers each tool and the
    // surrounding lambdas refer to m_remoteControl. Post-ANTS-1253
    // setters became `registerToolProvider("<name>", …)` calls.
    // ANTS-3688 — anchor on the DEFINITION, not the first mention. This used to
    // be find("setupClaudeMcpProviders()"), which returns whichever occurrence
    // comes first in the file: the CALL site (from setupClaudeServices) rather
    // than the definition, and — as ANTS-3688 discovered the hard way — a mere
    // code COMMENT naming the function, 3000 lines earlier, silently moved the
    // 80 KiB window off the body entirely and reddened three unrelated rows.
    size_t setupPos = mwCpp.find("void MainWindow::setupClaudeMcpProviders()");
    inv(6, setupPos != std::string::npos,
        "mainwindow.cpp: setupClaudeMcpProviders() definition not found");
    if (setupPos != std::string::npos) {
        // ANTS-3681 — brace-matched body. The old 80 KiB window had been
        // raised four times (16→32→48→64→80) as providers slotted in.
        const std::string body = ants_test::slurpFunctionBody(
            mwCpp, "void MainWindow::setupClaudeMcpProviders()");
        inv(6, !body.empty(),
            "mainwindow.cpp: setupClaudeMcpProviders() body not found");
        // ANTS-4932 § 2.3 — the project-scoped verbs, roadmap_query among
        // them, are registered by mcp::registerProjectScopedVerbs(), which
        // setupClaudeMcpProviders() calls.
        inv(6, contains(body, "mcp::registerProjectScopedVerbs(*m_claudeIntegration"),
            "setupClaudeMcpProviders does not call registerProjectScopedVerbs");
        const std::string scoped = ants_test::slurpFunctionBody(
            mwCpp, "void registerProjectScopedVerbs(");
        const std::string forwards = ants_test::slurpFunctionBody(
            mwCpp, "void registerRcForwards(ToolSink &sink, const RemoteControlGetter &rc) {");
        inv(6, contains(scoped, "registerRcForwards(sink, rc)") &&
               contains(forwards, "registerToolProvider(\"roadmap_query\""),
            "registerProjectScopedVerbs does not register roadmap_query");
        inv(6, contains(body, "registerToolProvider(\"tab_list\""),
            "setupClaudeMcpProviders does not register tab_list");
        inv(6, contains(body, "registerToolProvider(\"get_text\""),
            "setupClaudeMcpProviders does not register get_text");
        inv(6, contains(body, "m_remoteControl"),
            "setupClaudeMcpProviders lambdas do not reference m_remoteControl");
    }

    // INV-7 — the get_text registration uses isDouble() to distinguish
    // "argument absent" from "argument present and 0", mirroring the
    // IPC verb (remotecontrol.cpp:347) and satisfying spec INV-9.
    // Post-ANTS-1253 the gate lives in mainwindow.cpp's get_text
    // lambda body, not in claudeintegration.cpp's dispatcher.
    size_t gtPos = mwCpp.find("registerToolProvider(\"get_text\"");
    if (gtPos == std::string::npos) {
        ++failures;
        std::fprintf(stderr,
            "[INV-7] FAIL: get_text registration not findable for isDouble() check\n");
    } else {
        // ANTS-3681 / ANTS-7070 — the get_text provider's body, brace-matched.
        const std::string block =
            ants_test::providerMethodBody("get_text", "mcpGetText");
        inv(7, contains(block, "isDouble()"),
            "get_text provider does not use isDouble() to gate "
            "tab/lines extraction (spec INV-9)");
    }

    if (failures > 0) {
        std::fprintf(stderr,
            "\n%d invariant(s) failed — see ANTS-1244 spec for context\n",
            failures);
        return 1;
    }
    std::printf("OK: 7/7 MCP extra-tool wiring invariants present\n");
    return 0;
}

TEST(McpExtraTools, Main) {
    ASSERT_EQ(0, runMain());
}
