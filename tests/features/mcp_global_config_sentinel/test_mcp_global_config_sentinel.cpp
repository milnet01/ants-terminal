// Source-grep + runtime harness for ANTS-1390 — locks the wiring
// for the `~global` / `~claude-config` caller_cwd sentinel that
// routes workspace_search + file_outline at ~/.claude/. See spec.md.
//
// Exit 0 = all 12 invariants hold.

#include "../../_support/expect.h"
#include "resolvedroot.h"

#include <regex>
#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include <QDir>
#include <QString>

#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif
#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif
#ifndef ANTS_SOURCE_DIR
#error "ANTS_SOURCE_DIR compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {


bool contains(const std::string &hay, const char *needle) {
    return hay.find(needle) != std::string::npos;
}

}  // namespace

TEST(McpGlobalConfigSentinel, WiringContract) {
    expect_reset();

    const std::string ciCpp =
        ants_test::slurpClaudeIntegration();
    const std::string rcCpp = ants_test::slurpRemoteControl();

    const std::string rrHdrPath =
        std::string(ANTS_SOURCE_DIR) + "/src/resolvedroot.h";
    const std::string rrHdr = ants_test::slurpFile(rrHdrPath.c_str());

    // INV-1 — declaration in resolvedroot.h, namespace ants.
    expect(contains(rrHdr, "expandGlobalConfigSentinel"),
           "INV-1 decl",
           "src/resolvedroot.h missing expandGlobalConfigSentinel "
           "declaration");
    expect(contains(rrHdr, "namespace ants"),
           "INV-1 namespace",
           "src/resolvedroot.h missing `namespace ants` wrap");

    // INV-2 — definition in remotecontrol.cpp, namespace ants.
    // (The closing `}  // namespace ants` immediately follows
    // expandGlobalConfigSentinel's body.)
    std::regex defRe(R"(QString\s+expandGlobalConfigSentinel\s*\()");
    expect(std::regex_search(rcCpp, defRe),
           "INV-2",
           "remotecontrol TUs missing expandGlobalConfigSentinel "
           "definition");

    // INV-3 — both sentinel values recognised.
    expect(contains(rcCpp, "\"~global\""),
           "INV-3a",
           "expandGlobalConfigSentinel does not check the literal "
           "\"~global\" value");
    expect(contains(rcCpp, "\"~claude-config\""),
           "INV-3b",
           "expandGlobalConfigSentinel does not check the literal "
           "\"~claude-config\" value");

    // INV-4 — cmdWorkspaceSearch calls the helper before normal
    // resolution. ANTS-7468 — it resolves its root through rcSearchRoot,
    // shared with cited_by, so the check reads the verb's body for that call
    // and the helper's body for the sentinel call before the caller_cwd
    // branch.
    {
        const std::string wsBody = ants_test::slurpFunctionBody(
            rcCpp, "QJsonDocument RemoteControl::cmdWorkspaceSearch(");
        expect(!wsBody.empty(),
               "INV-4 location",
               "cmdWorkspaceSearch implementation not found in "
               "the remotecontrol TUs");
        expect(contains(wsBody, "rcSearchRoot(m_roots, req,"),
               "INV-4 wired",
               "cmdWorkspaceSearch body does not resolve its root through "
               "rcSearchRoot");
        const std::string helper = ants_test::slurpFunctionBody(
            rcCpp, "std::optional<QJsonDocument> rcSearchRoot(");
        const size_t sentinelAt = helper.find("expandGlobalConfigSentinel(");
        const size_t callerAt = helper.find("callerRaw.isEmpty()");
        expect(sentinelAt != std::string::npos
                   && callerAt != std::string::npos
                   && sentinelAt < callerAt,
               "INV-4 sentinel first",
               "rcSearchRoot does not call ants::expandGlobalConfigSentinel "
               "before its caller_cwd branch");
    }

    // INV-5 — cmdFileOutline resolves its root through resolveRootOrGlobal
    // (ANTS-6253), which calls the helper before resolveRootCanonical.
    {
        const std::string foBody = ants_test::slurpFunctionBody(
            rcCpp, "RemoteControl::cmdFileOutline(");
        expect(!foBody.empty(),
               "INV-5 location",
               "cmdFileOutline implementation not found in "
               "the remotecontrol TUs");
        expect(contains(foBody, "resolveRootOrGlobal(m_roots, req)"),
               "INV-5 wired",
               "cmdFileOutline body does not resolve its root through "
               "resolveRootOrGlobal");
        const std::string helper = ants_test::slurpFunctionBody(
            rcCpp, "QString resolveRootOrGlobal(");
        const size_t sentinelAt = helper.find("expandGlobalConfigSentinel(");
        const size_t fallbackAt = helper.find("resolveRootCanonical(");
        expect(sentinelAt != std::string::npos
                   && fallbackAt != std::string::npos
                   && sentinelAt < fallbackAt,
               "INV-5 sentinel first",
               "resolveRootOrGlobal does not call "
               "ants::expandGlobalConfigSentinel before resolveRootCanonical");
    }

    // INV-13 (ANTS-4565) — cmdDocCitations calls the helper before normal
    // resolveRootCanonical. It was the one verb of the doc-checking set that
    // did not, so check-doc-facts over a skill tree could run two of its
    // three checks through the sentinel and had to hand-roll the third.
    {
        const size_t dcStart =
            rcCpp.find("RemoteControl::cmdDocCitations(");
        expect(dcStart != std::string::npos,
               "INV-13 location",
               "cmdDocCitations implementation not found in "
               "the remotecontrol TUs");
        if (dcStart != std::string::npos) {
            const size_t windowEnd =
                std::min(rcCpp.size(), dcStart + 2000);
            const std::string window =
                rcCpp.substr(dcStart, windowEnd - dcStart);
            expect(contains(window, "resolveRootOrGlobal(m_roots, req)"),
                   "INV-13 wired",
                   "cmdDocCitations body does not resolve its root through "
                   "resolveRootOrGlobal");
        }
    }

    // INV-15 (ANTS-6885) — every doc verb resolves its root through
    // resolveRootOrGlobal, so ~global reaches all of them or none.
    for (const char *fn : {"RemoteControl::cmdDocsIndex(",
                           "RemoteControl::cmdDocIntegrity(",
                           "RemoteControl::cmdDocSymbols(",
                           "RemoteControl::cmdSpecLint(",
                           "RemoteControl::cmdDocDedup(",
                           "RemoteControl::cmdDocLint("}) {
        const std::string body = ants_test::slurpFunctionBody(rcCpp, fn);
        expect(!body.empty() && contains(body, "resolveRootOrGlobal(m_roots, req)"),
               "INV-15 wired",
               (std::string(fn) + " does not resolve its root through "
                                  "resolveRootOrGlobal").c_str());
    }

    // INV-16 (ANTS-6885) — the build verbs do not take ~global: ~/.claude
    // has nothing to build.
    for (const char *fn : {"RemoteControl::cmdMutationProbe(",
                           "RemoteControl::cmdBuildTargetFor("}) {
        const std::string body = ants_test::slurpFunctionBody(rcCpp, fn);
        expect(!body.empty() && !contains(body, "resolveRootOrGlobal(")
                   && !contains(body, "expandGlobalConfigSentinel("),
               "INV-16 not wired",
               (std::string(fn) + " takes the ~global sentinel").c_str());
    }

    // ANTS-4919 — the descriptors live in their own files, after the
    // handler code, so the three windows below search only the
    // descriptor pieces.
    const std::string desc = ants_test::toolSchemaPiecesText(ciCpp);

    // INV-14 (ANTS-4565) — doc_citations' description documents the sentinel,
    // as its siblings' do. A capability nothing announces is one a caller
    // reaches for only by accident.
    {
        const size_t dcToolPos = desc.find("\"doc_citations\"");
        expect(dcToolPos != std::string::npos,
               "INV-14 location",
               "doc_citations tool descriptor not found");
        if (dcToolPos != std::string::npos) {
            const size_t windowEnd =
                std::min(desc.size(), dcToolPos + 6000);
            const std::string window =
                desc.substr(dcToolPos, windowEnd - dcToolPos);
            expect(contains(window, "~global"),
                   "INV-14 doc-~global",
                   "doc_citations description does not mention the "
                   "\"~global\" sentinel");
        }
    }

    // INV-17 (ANTS-6885) — the four doc verbs that took ~global in ANTS-6885
    // say so in their descriptions, as doc_citations' does (INV-14).
    for (const char *name : {"\"doc_symbols\";", "\"spec_lint\";",
                             "\"doc_dedup\";", "\"doc_lint\";"}) {
        const size_t at = desc.find(std::string("[\"name\"] = ") + name);
        const size_t end = at == std::string::npos
            ? std::string::npos : desc.find("[\"detail\"]", at);
        expect(end != std::string::npos
                   && contains(desc.substr(at, end - at), "~global"),
               "INV-17 doc-~global",
               std::string(name) + " description does not mention ~global");
    }

    // INV-6 — workspace_search description documents the sentinel.
    {
        const size_t wsToolPos = desc.find("\"workspace_search\"");
        expect(wsToolPos != std::string::npos,
               "INV-6 location",
               "tools/list missing workspace_search registration");
        if (wsToolPos != std::string::npos) {
            const size_t windowEnd =
                std::min(desc.size(), wsToolPos + 8000);
            const std::string window =
                desc.substr(wsToolPos, windowEnd - wsToolPos);
            expect(contains(window, "~global"),
                   "INV-6 doc-~global",
                   "workspace_search description does not mention "
                   "the ~global sentinel");
            expect(contains(window, "~/.claude/"),
                   "INV-6 doc-claude-dir",
                   "workspace_search description does not mention "
                   "~/.claude/");
        }
    }

    // INV-7 — file_outline description documents the sentinel.
    {
        const size_t foToolPos =
            desc.find("foTool[\"name\"] = \"file_outline\"");
        expect(foToolPos != std::string::npos,
               "INV-7 location",
               "tools/list missing file_outline name registration");
        if (foToolPos != std::string::npos) {
            const size_t windowEnd =
                std::min(desc.size(), foToolPos + 4000);
            const std::string window =
                desc.substr(foToolPos, windowEnd - foToolPos);
            expect(contains(window, "~global"),
                   "INV-7 doc-~global",
                   "file_outline description does not mention "
                   "the ~global sentinel");
            expect(contains(window, "~/.claude/"),
                   "INV-7 doc-claude-dir",
                   "file_outline description does not mention "
                   "~/.claude/");
        }
    }

    EXPECT_EQ(0, expect_failures())
        << expect_failures()
        << " ANTS-1390 wiring invariant(s) failed";
}

TEST(McpGlobalConfigSentinel, RuntimeSentinelExpand) {
    expect_reset();

    // INV-8 — exact "~global" sentinel resolves under home.
    const QString globalRoot =
        ants::expandGlobalConfigSentinel(QStringLiteral("~global"));
    const QString homeClaude =
        QDir::homePath() + QStringLiteral("/.claude");
    if (QDir(homeClaude).exists()) {
        // The user running tests has ~/.claude/ — assert the
        // canonical match.
        expect(!globalRoot.isEmpty(),
               "INV-8",
               "expandGlobalConfigSentinel(\"~global\") returned "
               "empty despite ~/.claude existing");
        expect(globalRoot.endsWith(QStringLiteral("/.claude")),
               "INV-8 suffix",
               "expandGlobalConfigSentinel(\"~global\") result "
               "does not end in /.claude");

        // INV-9 — "~claude-config" returns the same canonical path.
        const QString aliasRoot =
            ants::expandGlobalConfigSentinel(
                QStringLiteral("~claude-config"));
        expect(aliasRoot == globalRoot,
               "INV-9",
               "expandGlobalConfigSentinel(\"~claude-config\") "
               "does not match \"~global\"");
    } else {
        // No ~/.claude on this machine — helper returns empty by
        // design. Skip the positive cases; assert empty so we
        // don't silently green-pass a regression that always
        // returns empty.
        expect(globalRoot.isEmpty(),
               "INV-8 no-home-claude",
               "~/.claude does not exist but sentinel returned a "
               "non-empty path — helper should refuse");
    }

    // INV-10 — empty string is not a sentinel.
    expect(ants::expandGlobalConfigSentinel(QString()).isEmpty(),
           "INV-10",
           "empty callerCwd should not match the sentinel");

    // INV-11 — arbitrary path is not a sentinel.
    expect(ants::expandGlobalConfigSentinel(
               QStringLiteral("/some/project/root")).isEmpty(),
           "INV-11",
           "arbitrary path should not match the sentinel");

    // INV-12 — only the exact sentinel matches; no prefix interp.
    expect(ants::expandGlobalConfigSentinel(
               QStringLiteral("~global/etc")).isEmpty(),
           "INV-12",
           "\"~global/etc\" should NOT match — only the bare "
           "sentinel is accepted (path-prefix interp must be "
           "explicit and is out of scope for v1)");

    EXPECT_EQ(0, expect_failures())
        << expect_failures()
        << " ANTS-1390 runtime invariant(s) failed";
}
