// Flatpak host-shell wiring — source-grep regression test.
// See spec.md for the full contract.
//
// Why source-grep: the branch fires inside a forkpty child that can't
// be exercised headlessly — there's no Flatpak sandbox on CI runners
// and the only side effect is execvpe() replacing the process. What the
// spec guarantees is "this branch exists with this exact shape", which
// a regex/find check on ptyhandler.cpp locks in cheaply.

#include <cstdio>
#include <cstdlib>
#include <string>


#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#ifndef SRC_PTYHANDLER_CPP_PATH
#error "SRC_PTYHANDLER_CPP_PATH compile definition required"
#endif


static int runMain() {
    const std::string src = ants_test::slurpFile(SRC_PTYHANDLER_CPP_PATH);
    int failures = 0;
    auto fail = [&](const char *msg) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++failures;
    };
    auto has = [&](const std::string &needle) {
        return src.find(needle) != std::string::npos;
    };

    // INV-1 — Flatpak detection probes both FLATPAK_ID and /.flatpak-info
    // in an OR so either signal triggers the host-shell branch.
    if (!has("\"FLATPAK_ID\"")) {
        fail("INV-1: ptyhandler.cpp must check getenv(\"FLATPAK_ID\")");
    }
    if (!has("/.flatpak-info")) {
        fail("INV-1: ptyhandler.cpp must check /.flatpak-info existence");
    }
    if (!has("getenv(\"FLATPAK_ID\")")) {
        fail("INV-1: FLATPAK_ID check must use getenv()");
    }
    if (!has("access(\"/.flatpak-info\"")) {
        fail("INV-1: /.flatpak-info check must use access()");
    }
    {
        // Anchor on the call-site literals, not the bare tokens, so
        // comment text mentioning FLATPAK_ID doesn't skew the position.
        const std::string getenvCall = "getenv(\"FLATPAK_ID\")";
        const std::string accessCall = "access(\"/.flatpak-info\"";
        auto getenvPos = src.find(getenvCall);
        auto accessPos = src.find(accessCall);
        if (getenvPos != std::string::npos &&
            accessPos != std::string::npos) {
            size_t lo = std::min(getenvPos, accessPos);
            size_t hi = std::max(getenvPos, accessPos);
            auto orPos = src.find("||", lo);
            if (orPos == std::string::npos || orPos > hi) {
                fail("INV-1: getenv(\"FLATPAK_ID\") and "
                     "access(\"/.flatpak-info\", ...) must be joined by "
                     "a logical OR (||) so either signal triggers "
                     "the branch");
            }
        }
    }

    // INV-2 — host branch invokes flatpak-spawn --host with -- separator.
    if (!has("execvpe(\"flatpak-spawn\"")) {
        fail("INV-2: host branch must execvpe(\"flatpak-spawn\", ...)");
    }
    if (!has("\"flatpak-spawn\"")) {
        fail("INV-2: argv[0] literal \"flatpak-spawn\" must appear");
    }
    // The argv build alone, comments stripped: a comment there quotes "--".
    const std::string code = ants_test::stripComments(src);
    const std::string argvBuild = ants_test::regionBetween(
        code, "argv[i++] = \"flatpak-spawn\";", "execvpe(\"flatpak-spawn\"");
    const auto hostPos = argvBuild.find("argv[i++] = \"--host\";");
    const auto dirPos = argvBuild.find("argv[i++] = flatpakDirArg;");
    const auto sepPos = argvBuild.find("argv[i++] = \"--\";");
    const auto shellPos = argvBuild.find("argv[i++] = shellCStr;");
    // The first store after argv[0] is --host.
    if (hostPos == std::string::npos ||
        argvBuild.find("argv[i++]", 1) != hostPos) {
        fail("INV-2: \"--host\" must be the first argument after argv[0]");
    }
    if (sepPos == std::string::npos || shellPos == std::string::npos ||
        sepPos > shellPos) {
        fail("INV-2: argv must include a \"--\" separator before the "
             "shell path");
    }
    if (dirPos == std::string::npos || hostPos > dirPos || dirPos > sepPos) {
        fail("INV-4: the --directory argument must come after --host and "
             "before the \"--\" separator");
    }

    // INV-3 — TERM family crosses the sandbox via --env=.
    const char *envVars[] = {
        "\"--env=TERM=xterm-256color\"",
        "\"--env=COLORTERM=truecolor\"",
        "\"--env=TERM_PROGRAM=AntsTerminal\"",
        "\"--env=COLORFGBG=15;0\"",
    };
    for (const char *needle : envVars) {
        if (!has(needle)) {
            std::fprintf(stderr,
                "FAIL: INV-3: host-branch argv must include %s\n",
                needle);
            ++failures;
        }
    }
    // TERM_PROGRAM_VERSION must pull from ANTS_VERSION (so a bump
    // propagates without editing this file). Accepts either the
    // string-concat form (`"--env=TERM_PROGRAM_VERSION=" + version`)
    // or the snprintf-format form (`"--env=TERM_PROGRAM_VERSION=%s"`,
    // ANTS-1046's heap-free variant).
    const bool hasVerPrefixConcat =
        has("\"--env=TERM_PROGRAM_VERSION=\"");
    const bool hasVerPrefixSnprintf =
        has("\"--env=TERM_PROGRAM_VERSION=%s\"");
    if ((!hasVerPrefixConcat && !hasVerPrefixSnprintf) ||
        !has("ANTS_VERSION")) {
        fail("INV-3: TERM_PROGRAM_VERSION must be either "
             "--env=TERM_PROGRAM_VERSION= concatenated with ANTS_VERSION "
             "OR --env=TERM_PROGRAM_VERSION=%s formatted with "
             "ANTS_VERSION (ANTS-1046 stack-only argv form)");
    }

    // INV-4 — working directory crosses via --directory=. Accepts
    // either the string-concat form (`"--directory=" + workDir`) or
    // the snprintf-format form (`"--directory=%s"`, ANTS-1046's
    // heap-free variant).
    if (!has("\"--directory=\"") && !has("\"--directory=%s\"")) {
        fail("INV-4: host-branch argv must include a "
             "\"--directory=\" prefix or \"--directory=%s\" format "
             "string so workDir crosses the sandbox");
    }
    // The --directory handling must be conditional — appending it
    // unconditionally with an empty workDir would make flatpak-spawn
    // try to cd into "", which errors.
    if (ants_test::slurpFunctionBody(code, "if (!workDir.isEmpty())")
            .find("\"--directory=%s\"") == std::string::npos) {
        fail("INV-4: --directory insertion must be gated on "
             "!workDir.isEmpty()");
    }

    // INV-5 — direct-exec fallback preserved. The non-Flatpak
    // branch invokes the user's shell directly with a pre-built
    // envp (signal-safe). ANTS-1135 (0.7.70) replaced the prior
    // ::execlp(...) call with ::execle(...) — execlp inherited
    // env via setenv(), but setenv is NOT on POSIX's async-
    // signal-safe list. execle takes envp explicitly and runs
    // signal-safe in the child.
    if (!has("execle(shellCStr, argv0,")) {
        fail("INV-5: non-Flatpak branch must invoke "
             "::execle(shellCStr, argv0, ...) with a pre-built envp "
             "(ANTS-1135 signal-safety fix)");
    }
    // The Flatpak branch must come BEFORE the direct-exec call so we
    // actually take it when the detection succeeds.
    {
        auto flatpakBranchPos = src.find("execvpe(\"flatpak-spawn\"");
        auto directExecPos = src.find("execle(shellCStr, argv0,");
        if (flatpakBranchPos != std::string::npos &&
            directExecPos != std::string::npos &&
            flatpakBranchPos > directExecPos) {
            fail("INV-5: Flatpak execvpe branch must precede the direct "
                 "execle call so the detection branch wins");
        }
    }

    // INV-6 — failure mode matches direct exec. The Flatpak branch's
    // post-execvpe must fall through to _exit(127) the same way the
    // direct-exec path does.
    {
        auto flatpakBranchPos = src.find("execvpe(\"flatpak-spawn\"");
        if (flatpakBranchPos != std::string::npos) {
            // ANTS-3681 — _exit(127) must appear between the Flatpak
            // execvpe and the direct-exec execle that follows it, not
            // within a fixed byte window.
            const std::string window = ants_test::regionBetween(
                src, "execvpe(\"flatpak-spawn\"", "::execle(");
            if (window.empty()) {
                fail("INV-6: no direct-exec ::execle( after the Flatpak "
                     "execvpe to bound the Flatpak branch");
            } else if (window.find("_exit(127)") == std::string::npos) {
                fail("INV-6: Flatpak branch must fall through to "
                     "_exit(127) on execvp failure");
            }
        }
    }

    // INV-8 (ANTS-1994) — the Flatpak exec passes the pre-fork sanitised
    // childEnvp as its envp (via execvpe), matching the direct
    // execle(childEnvp) path, rather than letting plain execvp inherit the
    // raw parent environ. flatpak-spawn still forwards only --env= values
    // to the host shell, so this is an in-sandbox consistency fix.
    {
        // ANTS-3681 — the execvpe call statement, bounded by its `;`.
        const std::string window =
            ants_test::regionBetween(src, "execvpe(\"flatpak-spawn\"", ";");
        if (!window.empty()) {
            if (window.find("childEnvp") == std::string::npos) {
                fail("INV-8: Flatpak execvpe must pass childEnvp as its envp "
                     "(ANTS-1994) so flatpak-spawn runs with the sanitised "
                     "environment, not the raw parent environ");
            }
        } else {
            fail("INV-8: expected an execvpe(\"flatpak-spawn\", ...) call");
        }
    }

    // INV-7 — ANTS_MCP_SOCKET crosses the sandbox via --env= (ANTS-1900).
    // The host shell does not inherit flatpak-spawn's env (same reason as
    // INV-3), so the socket path mainwindow.cpp exports for the
    // MCP-orientation hook (ANTS-1897 INV-14) must be forwarded
    // explicitly or the cheat-sheet + every socket-gated MCP affordance
    // stays silent in a flatpak install.
    if (!has("\"--env=ANTS_MCP_SOCKET=%s\"") &&
        !has("\"--env=ANTS_MCP_SOCKET=\"")) {
        fail("INV-7: host-branch argv must include a "
             "\"--env=ANTS_MCP_SOCKET=%s\" format string (or "
             "\"--env=ANTS_MCP_SOCKET=\" concat prefix) so the MCP "
             "socket path crosses the sandbox (ANTS-1900)");
    }
    // The value must come from the live env, not a hardcoded path, so it
    // tracks whichever socket the MCP server actually bound.
    if (!has("getenv(\"ANTS_MCP_SOCKET\")")) {
        fail("INV-7: ANTS_MCP_SOCKET value must be read from "
             "getenv(\"ANTS_MCP_SOCKET\")");
    }
    // The arg must be conditional (mirrors INV-4's --directory gating)
    // so an MCP-disabled install omits it rather than passing an empty
    // "--env=ANTS_MCP_SOCKET=".
    if (!has("flatpakMcpSocketArg[0] != '\\0'")) {
        fail("INV-7: --env=ANTS_MCP_SOCKET insertion must be gated on a "
             "non-empty value so an MCP-disabled install omits the arg");
    }

    // INV-8 (ANTS-8037) — the tab's prompt id crosses the sandbox too.
    if (!has("flatpakTabIdArg = \"--env=\" + tabIdVar") ||
        !has("argv[i++] = flatpakTabIdArg.constData()")) {
        fail("INV-8: Flatpak branch must forward --env=ANTS_OSC133_TAB=<id>");
    }

    if (failures) {
        std::fprintf(stderr,
            "flatpak_host_shell: %d assertion(s) failed\n", failures);
        return 1;
    }
    std::fprintf(stdout, "flatpak_host_shell: all invariants passed\n");
    return 0;
}

TEST(FlatpakHostShell, Main) {
    ASSERT_EQ(0, runMain());
}
