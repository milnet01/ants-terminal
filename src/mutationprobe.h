// ANTS-4398 — `mutation_probe` engine.
//
// Pure (Qt6::Core only) half of the mutate-and-watch-it-go-red loop: apply a
// textual mutation, decide whether it actually CHANGED anything, and read a
// pass/fail count out of a test runner's output. No process spawning and no
// writes — `RemoteControl::cmdMutationProbe` owns those, so this file stays
// unit-testable without a project harness.
//
// Why the verb exists. Several projects' CLAUDE.md files mandate mutating an
// invariant before believing it is held, and nothing served that loop:
// `focused_test` is ctest-only and does not mutate, `invariant_check` reads
// specs and runs nothing. So every session hand-rolls the same ~40 lines of
// bash — one reporting project wrote it from scratch three times in a single
// session, and this project six times in one evening.
//
// **`inert` is the field that matters.** A mutation whose `old` text is
// absent, or whose replacement leaves the file byte-identical, must be
// reported as inert rather than as a surviving mutant: from the outside those
// two are indistinguishable, and the wrong reading is "my test is weak" when
// the truth is "my patch never applied". That misreading is not hypothetical
// — one session hit three inert mutations (a comment-only edit, a
// `[... for x in []]` no-op, and a half-applied two-part sed), each of which
// initially read as "the suite holds this" and each of which was false.
//
// What the loop buys when it works: that same session found 7 tests that were
// green and measured nothing across 58 mutants — a launcher that ignored
// SIGTERM, two fixtures already in sorted order for a sort-order test, a
// session-global object count, a one-row fixture against a per-row closure
// bug, and no fixture reaching two whole enum states. Reading found none of
// them.

#pragma once

#include <QString>
#include <QStringList>

#include <cstdint>

namespace MutationProbe {

struct Mutation {
    QString label;     // caller's name for this mutant, echoed back
    QString oldText;   // exact substring to replace
    QString newText;   // replacement (may be empty — a deletion is a mutation)
};

// Why a mutation did not change the file. Empty when it did.
//
// These are NOT failures of the caller to be scolded for — they are the whole
// point of the field. A run that reports `inert` has told the caller
// something true and cheap; the alternative is a green test run that means
// nothing.
enum class Inert : std::uint8_t {
    No,             // the file changed
    OldTextAbsent,  // `old` does not occur — the commonest, and the one that
                    //   most looks like a surviving mutant
    Unchanged,      // `old` occurs but new == old, so the bytes are identical
    OldTextEmpty,   // an empty `old` would match everywhere; refused up front
};

struct ApplyResult {
    bool    ok = false;      // the mutation was applied (implies !inert)
    Inert   inert = Inert::No;
    QString patched;         // valid iff ok
    int     occurrences = 0; // how many times `old` appeared
};

// Apply ONE mutation to `content`. Every occurrence of `oldText` is replaced,
// which is deliberate: a caller mutating "the constant 3" means all of them,
// and a unique-match rule would refuse the common case. `occurrences` is
// reported so a caller can see it hit more than it expected.
ApplyResult applyOne(const QString &content, const Mutation &m);

// Pass/fail counts read out of a test runner's output. -1 means "not found",
// which is distinct from 0 and must stay so: a run whose output could not be
// parsed has not told you that nothing passed.
struct Counts {
    int passed = -1;
    int failed = -1;
    // ANTS-4768 — tests the runner reported skipped. 0 when it named none:
    // skips never make a run green, so "not found" and "none" judge alike.
    int skipped = 0;
};

// Recognises the pytest summary line ("3 failed, 5 passed in 1.2s"), cargo's
// "test result:" lines, summed, and jest's and vitest's "Tests" line through
// TestRunners, where a pytest error
// is not a failed test; ctest's ("100% tests passed, 0 tests failed out of
// 42"), gtest's ("[  PASSED  ] 5 tests." / "[  FAILED  ] 2
// tests") and Catch2's ("All tests passed (...)" / "test cases: ...").
// ctest's "No tests were found" and Catch2's "No tests ran" read as 0/0.
// Anything else leaves both at -1 rather than guessing.
[[nodiscard]] Counts parseCounts(const QString &output);

// ANTS-4401 — what `require_green_baseline` decides, as a pure function of
// what the baseline run reported.
//
// It exists because the gate used to test for RED (timed out, or a non-zero
// exit) and treat everything else as green. Two states are neither: an
// unparsable summary, which ANTS-4398 deliberately reports as -1 rather than 0
// because "a run whose output could not be read has NOT said that nothing
// passed"; and a run that executed nothing, which a gtest binary under a
// filter matching no test reports as 0/0 with exit 0. Both satisfied a gate
// whose entire job is to refuse an unproven baseline.
enum class BaselineVerdict : std::uint8_t {
    Green,       // ran, passed something, failed nothing
    NotGreen,    // timed out or exited non-zero
    Unreadable,  // exit 0, counts unparsable (-1)
    Empty,       // exit 0, parsed, nothing ran (0/0)
    DidNotRun,   // ANTS-4852 — pytest exit 4/5 with no counts: nothing collected
};
BaselineVerdict judgeBaseline(bool timedOut, int exitCode, const Counts &c);

// ANTS-5360 — the verdict on one applied mutant whose run finished in time.
//
// A non-zero exit used to read as `killed` on its own. A mutant that breaks
// the file's syntax makes pytest fail at collection (exit 2) and print no
// pass/fail counts, so it was scored as a caught bug when no test ran at all.
// With no readable counts there is no evidence a test noticed anything, which
// is the same evidence `judgeBaseline` asks of a baseline. Such a run is
// `Broken`, never `Killed`. So is one whose counts read but name no failed
// test (ANTS-6655): pytest's "5 passed, 1 error" exits 1 with failed=0.
enum class MutantVerdict : std::uint8_t {
    Survived,  // exit 0 and not an empty run — the suite did not notice
    Killed,    // non-zero exit, at least one test counted failed
    Broken,    // nothing was measured: a non-zero exit with no failed test
               //   counted, or exit 0 with 0 passed and 0 failed
};
MutantVerdict judgeMutant(int exitCode, const Counts &c);

// ANTS-4974 — what killed a `Killed` mutant.
//
// A mutant killed by an assertion says the suite measures the behaviour. A
// mutant killed by a crash (a NameError, an uncaught exception, a segfault)
// says only that the edit was not valid code, and proves nothing about
// coverage. Both used to read as `killed`.
enum class FailureKind : std::uint8_t {
    Unknown,    // the output names no cause, e.g. a bare ctest "(Failed)"
    Assertion,  // a test's own check failed
    Error,      // the test crashed or raised; an error signal outranks an
                //   assertion in the same block
};

// Classify one failing test's output block, as TestRunners::parse or the
// gtest reader cuts it. Reads pytest's summary message or first `E ` line,
// gtest's "file:N: Failure" and "C++ exception" lines, and ctest's crash
// status ("***Exception:", "Subprocess aborted", "***Timeout").
[[nodiscard]] FailureKind classifyFailure(const QString &block);

struct KillReport {
    QStringList failedTests;  // in output order, capped as TestResCache caps
    bool        truncated = false;
    int         assertion = 0;
    int         error     = 0;
    int         unknown   = 0;
};

// Failing test names and their classification, read from a run's output.
// Names come from TestRunners (ctest, pytest, jest, vitest, cargo, go), or
// from a bare gtest binary's "[ RUN ]" / "[  FAILED  ]" blocks.
[[nodiscard]] KillReport readKill(const QString &output);

// "assertion" or "error" when every failure is that kind, "unknown" when
// every failure is unknown or none was named, otherwise "mixed".
[[nodiscard]] QString killedBy(const KillReport &k);

// ANTS-5804 — default for transport_budget_sec. mutation_probe runs inside
// ants-mcpd, so no forwarder deadline bounds it; a 75 s call returned
// normally (measured 2026-10-21). The bound left is Claude Code's 30-minute
// stdio idle timeout (CLAUDE_CODE_MCP_TOOL_IDLE_TIMEOUT, per its docs read
// 2026-10-21); this stays five minutes under it.
inline constexpr int kDefaultTransportBudgetSec = 1500;

// ANTS-4736 — whether the NEXT run would outlive the transport budget.
//
// The client stops waiting after its tool timeout while the loop keeps
// running, so a long batch went on mutating the file between the caller's
// later commands — the leaked mutant, reached by the one route
// `restored_clean` cannot report, because nobody is there to read it.
//
// MEASURED, NOT PREDICTED. The obvious guard — refuse up front when
// (mutations + 1) * timeout_sec exceeds the budget — keys on a worst-case CAP
// that is almost never reached: the default 300 s cap over a 17 s suite would
// refuse a batch finishing in a fifth of the budget. So the estimate is the
// slowest run OBSERVED so far, which means the first run is always taken and a
// batch of one behaves exactly as it did before.
//
// Stopping before the crossing rather than after it is the point: the partial
// reply still arrives, so the caller reads the arithmetic off its own run.
// `msPerSec` is below 1000 only in a test, to scale the budget down.
bool budgetExhausted(qint64 elapsedMs, qint64 slowestRunMs, int budgetSec,
                     int msPerSec = 1000);

}  // namespace MutationProbe
