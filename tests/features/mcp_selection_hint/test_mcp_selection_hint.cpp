// Feature-conformance test for ANTS-1453 — per-tool selection_hint
// descriptor field on every MCP tool registered through tools/list.
// See tests/features/mcp_selection_hint/spec.md.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/srcregex.h"

#include <regex>
#include <string>
#include <vector>

#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif

namespace {


// Capture every `<var>["name"] = "<tool>"` site inside the
// tools/list region, paired with the next descriptor's start.
struct Site {
    std::string tool;
    std::size_t namePos{};
    std::size_t nextNamePos{};  // start of the following descriptor (or
                              // end-of-region for the last one)
};

std::vector<Site> collectNameSites(const std::string &region) {
    std::vector<Site> out;
    for (const auto &m : ants_test::srcMatches(
             region, R"((\w+(?:Tool)?|t)\[\"name\"\]\s*=\s*\"([a-z_]+)\")")) {
        Site s;
        s.tool        = m.groups[2];
        s.namePos     = m.pos;
        s.nextNamePos = region.size();
        out.push_back(s);
    }
    for (std::size_t i = 0; i + 1 < out.size(); ++i) {
        out[i].nextNamePos = out[i + 1].namePos;
    }
    return out;
}

// Every selection_hint assignment's text: the concatenated
// QStringLiteral content between `(` and the top-level `);`.
// Assignments not made from a QStringLiteral (tool_info's
// env["selection_hint"] = match.value(...)) are skipped. std::regex
// doesn't play nicely with multi-line `[^;]+` runs, so the body is
// scanned char-by-char with a small state machine instead.
std::vector<std::string> collectHintTexts(const std::string &region) {
    std::vector<std::string> out;
    std::size_t cursor = 0;
    const std::string marker = "\"selection_hint\"]";
    while (true) {
        const std::size_t m = region.find(marker, cursor);
        if (m == std::string::npos) break;
        const std::size_t openParen = region.find('(', m);
        if (openParen == std::string::npos) break;
        const std::string between = region.substr(
            m + marker.size(), openParen - (m + marker.size()));
        if (between.find("QStringLiteral") == std::string::npos) {
            cursor = openParen + 1;
            continue;
        }
        std::string text;
        bool inStr = false;
        bool esc   = false;
        int  depth = 1;
        std::size_t j = openParen + 1;
        for (; j < region.size() && depth > 0; ++j) {
            const char c = region[j];
            if (esc) {
                text.push_back(c);
                esc = false;
                continue;
            }
            if (inStr) {
                if (c == '\\') { esc = true; continue; }
                if (c == '"')  { inStr = false; continue; }
                text.push_back(c);
                continue;
            }
            if (c == '"') { inStr = true; continue; }
            if (c == '(') ++depth;
            if (c == ')') { --depth; if (depth == 0) break; }
        }
        out.push_back(text);
        cursor = j;
    }
    return out;
}

}  // namespace

// HINT-1 — every registered MCP tool has a selection_hint set in
// the same descriptor block.
TEST(McpSelectionHint, EveryToolDeclaresSelectionHint) {
    const std::string cc = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(cc.empty());

    // ANTS-4919 — the branch plus every carved appendToolSchemas piece.
    const std::string region = ants_test::toolsListDescriptorText(cc);
    ASSERT_FALSE(region.empty())
        << "tools/list branch, or the tools/call branch after it, missing";

    const auto sites = collectNameSites(region);
    ASSERT_GE(sites.size(), 42u)
        << "ANTS-1453 HINT-1: expected at least 42 registered "
           "tools — descriptor count regression?";

    std::vector<std::string> missing;
    for (const auto &s : sites) {
        const std::string block = region.substr(
            s.namePos, s.nextNamePos - s.namePos);
        if (block.find("\"selection_hint\"") == std::string::npos) {
            missing.push_back(s.tool);
        }
    }
    EXPECT_TRUE(missing.empty())
        << "ANTS-1453 HINT-1: tools registered without "
           "selection_hint: "
        << [&]() {
               std::string joined;
               for (const auto &m : missing) {
                   if (!joined.empty()) joined += ", ";
                   joined += m;
               }
               return joined;
           }();
}

// HINT-2 — tool_info success envelope passes selection_hint through.
TEST(McpSelectionHint, ToolInfoPassesSelectionHint) {
    const std::string cc = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(cc.empty());
    // Locate the tool_info inline handler region.
    const auto pos = cc.find("else if (toolName == \"tool_info\")");
    ASSERT_NE(pos, std::string::npos)
        << "tool_info inline handler missing";
    // Window the handler up to the next provider dispatch. ANTS-1985
    // inserted the catalog branch ahead of the single-tool slice, so a
    // fixed-size window no longer reaches the env["selection_hint"]
    // assignment in the slice branch — bound by the handler's end.
    auto end = cc.find("m_toolProviders.find(toolName)", pos);
    if (end == std::string::npos) end = pos + 8000;
    const std::string region = cc.substr(pos, end - pos);

    // Success envelope sets env["name"] / env["description"] /
    // env["inputSchema"]; ANTS-1453 adds env["selection_hint"]
    // sourced from match.value("selection_hint").
    EXPECT_NE(region.find("env[\"selection_hint\"]"),
              std::string::npos)
        << "ANTS-1453 HINT-2: tool_info envelope must set "
           "env[\"selection_hint\"]";
    EXPECT_NE(region.find("match.value(QStringLiteral(\"selection_hint\"))"),
              std::string::npos)
        << "ANTS-1453 HINT-2: tool_info must pull selection_hint "
           "from the cached descriptor without defaulting";
}

// HINT-3 — selection_hint strings stay under ~240 chars each.
TEST(McpSelectionHint, HintsRespectSizeBudget) {
    const std::string cc = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(cc.empty());

    // ANTS-4919 — the branch plus every carved appendToolSchemas piece.
    const std::string region = ants_test::toolsListDescriptorText(cc);
    ASSERT_FALSE(region.empty())
        << "tools/list branch, or the tools/call branch after it, missing";

    const auto hints = collectHintTexts(region);
    const std::size_t hintCount = hints.size();
    std::vector<std::string> oversized;
    for (const auto &text : hints) {
        if (text.size() > 240) {
            oversized.push_back(
                std::to_string(text.size()) + " chars: " +
                text.substr(0, 60) + "…");
        }
    }
    EXPECT_GE(hintCount, 42u)
        << "ANTS-1453 HINT-3: expected at least 42 hint "
           "assignments; got "
        << hintCount;
    EXPECT_TRUE(oversized.empty())
        << "ANTS-1453 HINT-3: selection_hint > 240 chars: "
        << [&]() {
               std::string joined;
               for (const auto &s : oversized) {
                   joined += "\n  - " + s;
               }
               return joined;
           }();
}

// HINT-4 (ANTS-1898) — a cost claim carries a measurable cue. A
// sentence or clause that calls the tool cheap or fast also carries a
// number or a named comparison ("than ..."); a bare "Cheap;" tells the
// caller nothing it can weigh.
TEST(McpSelectionHint, CostClaimsCarryAMeasurableCue) {
    const std::string cc = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(cc.empty());
    const auto hints =
        collectHintTexts(ants_test::toolsListDescriptorText(cc));
    ASSERT_GE(hints.size(), 42u);

    const std::regex costWord(
        R"(\b(cheap|cheaper|cheapest|fast|faster|fastest|quick|quicker)\b)",
        std::regex::icase);
    const std::regex cue(R"(\bthan\b|[0-9])", std::regex::icase);
    std::string vague;
    for (const auto &hint : hints) {
        std::size_t from = 0;
        while (from < hint.size()) {
            std::size_t to = hint.find_first_of(".;", from);
            if (to == std::string::npos) to = hint.size();
            const std::string clause = hint.substr(from, to - from);
            if (std::regex_search(clause, costWord) &&
                !std::regex_search(clause, cue)) {
                vague += "\n  - " + hint.substr(0, 80);
                break;
            }
            from = to + 1;
        }
    }
    EXPECT_TRUE(vague.empty())
        << "ANTS-1898 HINT-4: a cost claim with no number and no "
           "\"than\" comparison:" << vague;
}
