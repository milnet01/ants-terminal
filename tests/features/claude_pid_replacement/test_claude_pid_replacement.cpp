// Feature-conformance test for ANTS-1225 — claudeintegration::pollClaudeProcess
// must rebind transcript and emit stateChanged(Idle) when the focused tab's
// Claude PID changes (initial detection OR live replacement after /exit +
// claude --resume within the 2 s poll window). See spec.md.
//
// INV labels qualified ANTS-1225-INV-N. Anchored by `// ANTS-1225-INV-N`
// comments in src/claudeintegration.cpp next to each load-bearing string.
//
// Test shape (source-grep, no GUI, no QTemporaryDir, no instantiation):
//  * Slurp src/claudeintegration.cpp.
//  * For each INV, assert (a) the anchor comment is present and (b) the
//    load-bearing string sits inside pollClaudeProcess via a brace-walk
//    locality check.
//
// Why this exists: lock the rebind-on-PID-change contract so a future
// refactor that drops the `!= foundPid` gate, the watcher-swap sequence,
// the not-found clear, or the m_shellPid early-out surfaces as a red
// build (specific INV violation) rather than the user-visible "Claude
// status indicator hidden until tab-switch" symptom that triggered
// ANTS-1225.

#include "../../_support/expect.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <string>

ANTS_TEST_SCOPE();

namespace {




// ANTS-1597 — read the ~200 KB claudeintegration.cpp once and share it
// across all TESTs instead of re-slurping it per case.
const std::string &ciSource() {
    static const std::string s =
        ants_test::slurpClaudeIntegration();
    return s;
}

// Return the substring of `src` from the first occurrence of `sigPrefix`
// up to the matching `}` that closes the function body. Falls back to a
// generous slice if the brace walk never returns to depth 0.
// ANTS-1468 — delegate to the shared string/comment-aware extractor;
// prepend the signature so the returned span matches the original
// (signature line through the matching closing brace).
std::string functionBody(const std::string &src,
                         const std::string &sigPrefix) {
    const std::string body = ants_test::slurpFunctionBody(src, sigPrefix);
    if (body.empty()) return {};
    const auto start = src.find(sigPrefix);
    return src.substr(start, src.find('{', start) - start) + body;
}

bool bodyContains(const std::string &src,
                  const std::string &sigPrefix,
                  const std::string &needle) {
    const std::string body = functionBody(src, sigPrefix);
    return body.find(needle) != std::string::npos;
}

void testInv1ReplacementGate(const std::string &claudeintegration) {
    // INV-1: the rebind branch's gate must be `m_claudePid != foundPid`,
    // not `m_claudePid == 0`. The latter only catches initial detection;
    // the former catches both initial detection AND live replacement
    // (the bug ANTS-1225 fixes). Locality matters: the anchor and gate
    // must live inside pollClaudeProcess.
    const std::string sig =
        "void ClaudeIntegration::pollClaudeProcess(";

    expect(bodyContains(claudeintegration, sig, "// ANTS-1225-INV-1"),
           "ANTS-1225-INV-1: anchor comment present in pollClaudeProcess");
    // ANTS-4457 widened the transcript-resolution condition, which meant
    // naming the comparison instead of inlining it in the `if`. INV-1 is a
    // property — the gate is the != comparison, not == 0 — so accept either
    // spelling, while still requiring the comparison to GATE a branch
    // rather than merely appear. A bare substring check on the comparison
    // would pass against code that computed it and threw it away.
    const bool inlineGate =
        bodyContains(claudeintegration, sig, "if (m_claudePid != foundPid)");
    const bool namedGate =
        bodyContains(claudeintegration, sig, "= (m_claudePid != foundPid)") &&
        bodyContains(claudeintegration, sig, "if (pidChanged)");
    expect(inlineGate || namedGate,
           "ANTS-1225-INV-1: rebind gate is `m_claudePid != foundPid` "
           "(handles both initial detection and live PID replacement), "
           "inlined in the if or named as pidChanged and branched on");
    // Defensive: the pre-fix gate `if (m_claudePid == 0)` MUST NOT be
    // present inside pollClaudeProcess — it would either replace INV-1
    // (regression) or co-exist as a redundant early-return that masks
    // the new gate.
    expect(!bodyContains(claudeintegration, sig,
                         "if (m_claudePid == 0)"),
           "ANTS-1225-INV-1: pre-fix `m_claudePid == 0` gate is absent "
           "from pollClaudeProcess");
}

void testInv2RebindSequence(const std::string &claudeintegration) {
    // INV-2: when the rebind branch fires, the load-bearing sequence is
    // (in order) m_transcriptPath = scoped → removePaths → addPath →
    // parseTranscriptForState → emit stateChanged(m_state, "idle").
    //
    // The strings `parseTranscriptForState(m_transcriptPath)` (3 sites
    // in this file) and `emit stateChanged(m_state, "idle")` (2 sites)
    // are NOT unique in claudeintegration.cpp — that's why the spec
    // mandates the `// ANTS-1225-INV-2` anchor: the source-grep test
    // must verify the strings are co-located with the anchor INSIDE
    // pollClaudeProcess, not in the constructor (line ~37) or the
    // backstop re-parse (line ~277) or another emission path
    // (line ~1018).
    const std::string sig =
        "void ClaudeIntegration::pollClaudeProcess(";

    expect(bodyContains(claudeintegration, sig, "// ANTS-1225-INV-2"),
           "ANTS-1225-INV-2: anchor comment present in pollClaudeProcess");
    expect(bodyContains(claudeintegration, sig, "followTranscript(scoped)"),
           "ANTS-1225-INV-2: the rebind follows the resolved transcript");
    // ANTS-7424 — followTranscript holds the sequence, in order: drop the
    // old watch, watch the new file, then seed state from its tail.
    const std::string follow = functionBody(
        claudeintegration, "void ClaudeIntegration::followTranscript(");
    const auto drop = follow.find("dropTranscript();");
    const auto add = follow.find("m_transcriptWatcher.addPath(m_transcriptPath)");
    const auto parse = follow.find("parseTranscriptForState(m_transcriptPath)");
    expect(drop != std::string::npos && add != std::string::npos &&
               parse != std::string::npos && drop < add && add < parse,
           "ANTS-1225-INV-2: followTranscript drops, then watches, then "
           "parses the new transcript");
    expect(bodyContains(claudeintegration, sig,
                        "emit stateChanged(m_state, \"idle\")"),
           "ANTS-1225-INV-2: stateChanged(Idle) emitted in pollClaudeProcess");
    expect(bodyContains(claudeintegration, sig,
                        "if (m_state != ClaudeState::Idle)"),
           "ANTS-1225-INV-2: emission gated by `m_state != Idle` "
           "(no flap on steady-state Idle)");
}

void testInv3NotFoundBranch(const std::string &claudeintegration) {
    // INV-3: when findClaudeChildPid returns 0 (no Claude under the
    // focused shell), the existing not-found branch clears m_claudePid,
    // m_transcriptPath, and emits stateChanged(NotRunning). INV-1 does
    // NOT subsume this — both branches coexist.
    const std::string sig =
        "void ClaudeIntegration::pollClaudeProcess(";

    expect(bodyContains(claudeintegration, sig, "// ANTS-1225-INV-3"),
           "ANTS-1225-INV-3: anchor comment present in pollClaudeProcess");
    expect(bodyContains(claudeintegration, sig, "if (!found)"),
           "ANTS-1225-INV-3: not-found branch present");
    expect(bodyContains(claudeintegration, sig, "m_claudePid = 0;"),
           "ANTS-1225-INV-3: not-found branch clears m_claudePid");
    const std::string body = functionBody(claudeintegration, sig);
    const auto notFound = body.find("if (!found)");
    const auto inv1 = body.find("// ANTS-1225-INV-1");
    expect(notFound != std::string::npos && inv1 != std::string::npos &&
               body.substr(notFound, inv1 - notFound).find("dropTranscript();") !=
                   std::string::npos,
           "ANTS-1225-INV-3: not-found branch drops the transcript");
    expect(bodyContains(claudeintegration, sig,
                        "emit stateChanged(m_state, m_currentTool)"),
           "ANTS-1225-INV-3: not-found branch emits stateChanged(NotRunning)");
}

void testInv4ShellPidEarlyReturn(const std::string &claudeintegration) {
    // INV-4: pollClaudeProcess gates everything on m_shellPid > 0.
    // Without this, findClaudeChildPid(0) would walk /proc/0 which is
    // meaningless. The early-return is the *first* statement of the
    // function body.
    const std::string sig =
        "void ClaudeIntegration::pollClaudeProcess(";

    expect(bodyContains(claudeintegration, sig, "// ANTS-1225-INV-4"),
           "ANTS-1225-INV-4: anchor comment present in pollClaudeProcess");
    expect(bodyContains(claudeintegration, sig, "if (m_shellPid <= 0) return;"),
           "ANTS-1225-INV-4: m_shellPid <= 0 early-return gates the function");
}

void testInv5PidChangeDropsOldTranscript(const std::string &claudeintegration) {
    // INV-5 (ANTS-5092): the PID-change branch clears the old transcript
    // before the new one is resolved, so an unresolved new transcript
    // leaves the path empty and the retry keeps trying.
    const std::string body = functionBody(
        claudeintegration, "void ClaudeIntegration::pollClaudeProcess(");
    const auto gate = body.find("if (pidChanged) {");
    const auto resolve = body.find("sessionPathForCwd(");
    expect(gate != std::string::npos && resolve != std::string::npos,
           "ANTS-5092-INV-5 setup: pidChanged gate and resolver call found");
    if (gate == std::string::npos || resolve == std::string::npos) return;
    const std::string span = body.substr(gate, resolve - gate);
    expect(span.find("// ANTS-5092-INV-5") != std::string::npos,
           "ANTS-5092-INV-5: anchor comment in the pidChanged branch");
    expect(span.find("dropTranscript();") != std::string::npos,
           "ANTS-5092-INV-5: old transcript dropped before resolving");
}

void testTranscriptWatchHasOneOwner(const std::string &claudeintegration) {
    // ANTS-7424 — dropTranscript clears the path and every watch, and is the
    // only place that unwatches; followTranscript and parseTranscriptForState's
    // re-arm are the only places that watch.
    const std::string drop = functionBody(
        claudeintegration, "void ClaudeIntegration::dropTranscript(");
    expect(drop.find("m_transcriptPath.clear()") != std::string::npos &&
               drop.find("m_transcriptWatcher.removePaths(") != std::string::npos,
           "ANTS-7424: dropTranscript clears the path and unwatches");
    const auto count = [&](const std::string &needle) {
        int n = 0;
        for (auto at = claudeintegration.find(needle); at != std::string::npos;
             at = claudeintegration.find(needle, at + 1))
            ++n;
        return n;
    };
    expect(count("m_transcriptWatcher.removePaths(") == 1,
           "ANTS-7424: only dropTranscript unwatches transcripts");
    expect(count("m_transcriptWatcher.addPath(") == 2,
           "ANTS-7424: only followTranscript and parseTranscriptForState "
           "watch transcripts");
}

}  // namespace

TEST(claude_pid_replacement, Inv1ReplacementGate) {
    const std::string &ci = ciSource();
    const int before = expect_failures();
    testInv1ReplacementGate(ci);
    if (expect_failures() > before) FAIL();
}

TEST(claude_pid_replacement, Inv2RebindSequence) {
    const std::string &ci = ciSource();
    const int before = expect_failures();
    testInv2RebindSequence(ci);
    if (expect_failures() > before) FAIL();
}

TEST(claude_pid_replacement, Inv3NotFoundBranch) {
    const std::string &ci = ciSource();
    const int before = expect_failures();
    testInv3NotFoundBranch(ci);
    if (expect_failures() > before) FAIL();
}

TEST(claude_pid_replacement, Inv4ShellPidEarlyReturn) {
    const std::string &ci = ciSource();
    const int before = expect_failures();
    testInv4ShellPidEarlyReturn(ci);
    if (expect_failures() > before) FAIL();
}

TEST(claude_pid_replacement, Inv5PidChangeDropsOldTranscript) {
    const std::string &ci = ciSource();
    const int before = expect_failures();
    testInv5PidChangeDropsOldTranscript(ci);
    if (expect_failures() > before) FAIL();
}

TEST(claude_pid_replacement, TranscriptWatchHasOneOwner) {
    const std::string &ci = ciSource();
    const int before = expect_failures();
    testTranscriptWatchHasOneOwner(ci);
    if (expect_failures() > before) FAIL();
}
