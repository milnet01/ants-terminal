// Why this exists: pollClaudeProcess resolved the session transcript
// exactly once per detected PID, after already committing that PID, so a
// resolution that failed — the ordinary case while Claude has started but
// not yet written its first event — was never retried. See spec.md.
//
// Source-grep: the poll reads /proc for a live Claude under a live shell,
// which the unit bundle has neither of.

#include <cstdio>
#include <regex>
#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#  error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif

namespace {

std::string memberBody(const std::string &src, const char *qualName) {
    const std::string pat =
        std::string("void\\s+") + qualName + R"(\s*\([^)]*\)[^;{]*\{)";
    std::regex re(pat);
    std::smatch m;
    if (!std::regex_search(src, m, re)) return {};
    const size_t start = static_cast<size_t>(m.position(0)) + m.length(0);
    size_t i = start;
    int depth = 1;
    while (i < src.size() && depth > 0) {
        if (src[i] == '{') ++depth;
        else if (src[i] == '}') --depth;
        ++i;
    }
    if (depth != 0) return {};
    return src.substr(start, i - start - 1);
}

}  // namespace

TEST(TranscriptResolutionRetry, Main) {
    const std::string src = ants_test::slurpClaudeIntegration();
    int failures = 0;
    auto fail = [&](const char *msg) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++failures;
    };

    const std::string body =
        memberBody(src, "ClaudeIntegration::pollClaudeProcess");
    if (body.empty()) {
        fail("precondition: ClaudeIntegration::pollClaudeProcess body not "
             "found in src/claudeintegration.cpp.");
        ASSERT_EQ(0, failures);
        return;
    }

    // Comments stripped and whitespace squashed: a comment naming the call or
    // the guard is neither.
    const std::string code =
        ants_test::squashWhitespace(ants_test::stripComments(body));

    // INV-1 — the resolution is retried while no transcript is held. The
    // lookup sits inside this exact guard, so a negated test fails.
    const std::string lookup = ants_test::slurpFunctionBody(
        code, "if (pidChanged || m_transcriptPath.isEmpty())");
    if (lookup.find("sessionPathForCwd(") == std::string::npos) {
        fail("INV-1: the sessionPathForCwd call is not under "
             "`if (pidChanged || m_transcriptPath.isEmpty())`. The PID is "
             "committed before the resolution runs, so a resolution that "
             "returns empty — no project dir yet, or Claude started but has "
             "not written its first event — is never retried. Only a tab "
             "switch recovers it.");
    }

    // INV-2 — the backstop still requires a resolved path.
    if (!std::regex_search(
            body, std::regex(R"(!\s*m_transcriptPath\s*\.\s*isEmpty\s*\(\s*\)\s*&&)"))) {
        fail("INV-2: the backstop re-parse no longer requires a resolved "
             "transcript path. Re-parsing an empty path is not the retry "
             "mechanism and must not become one.");
    }

    // INV-3 — Idle stays on the PID change, not on transcript emptiness: its
    // one assignment sits directly under `if (pidChanged)`.
    if (code.find("if (pidChanged) { if (m_state != ClaudeState::Idle) { "
                  "m_state = ClaudeState::Idle;") == std::string::npos
        || ants_test::countOccurrences(code, "m_state = ClaudeState::Idle;") != 1) {
        fail("INV-3: the Idle transition is no longer gated on the PID change "
             "alone. It is about a newly detected process, and re-emitting it "
             "per poll is the flapping its guard was added to prevent.");
    }

    // INV-4 (ANTS-5089) — Claude's own cwd is read before the shell's.
    {
        const size_t claudeCwd = body.find("/proc/%1/cwd\").arg(m_claudePid)");
        const size_t shellCwd = body.find("/proc/%1/cwd\").arg(m_shellPid)");
        if (claudeCwd == std::string::npos) {
            fail("INV-4: the resolution never reads Claude's own /proc/<pid>/cwd, "
                 "so a Claude started from a subshell after a cd resolves "
                 "against the shell's project and finds no transcript.");
        } else if (shellCwd != std::string::npos && shellCwd < claudeCwd) {
            fail("INV-4: the shell's cwd is read before Claude's own; it must "
                 "be the fallback.");
        }
    }

    if (failures > 0) {
        std::fprintf(stderr,
            "\n%d invariant(s) failed — see "
            "tests/features/transcript_resolution_retry/spec.md\n",
            failures);
    }
    ASSERT_EQ(0, failures);
}
