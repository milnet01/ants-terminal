// ANTS-1300 — `test_results` MCP cache.
//
// Provides the `<project>/.audit_cache/tests.json` cache that powers
// the `test_results` MCP tool: parses ctest --output-on-failure into
// pass/fail/skip counts + per-failure excerpts, writes atomically,
// reads on demand. No GUI deps.
//
// Layout / invariants documented in `docs/specs/ANTS-1300-test-results-mcp-last-test.md`.

#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <optional>

namespace TestResCache {

inline constexpr int kMaxFailures = 50;

struct ParsedFailure {
    QString name;
    // The caps are named in testrescache.cpp.
    QString excerpt;      // last kExcerptTailLines lines, each at most kLineCap, kExcerptCap in all
    QString fullExcerpt;  // whole block, at most kFullExcerptCap; on-disk only, NOT echoed
};

struct ParsedTests {
    int    exitCode = 0;
    int    passed   = 0;
    int    failed   = 0;
    int    skipped  = 0;
    int    total    = 0;
    QList<ParsedFailure> failingTests;
    bool   failingTestsTruncated = false;
    qint64 startedAtMs  = 0;   // 0 = not supplied
    qint64 finishedAtMs = 0;   // 0 = not supplied
    qint64 durationMs   = -1;  // -1 = not supplied / not extracted
    qint64 outputByteSize = 0;
    qint64 recordedAtMs   = 0;
    bool   recognised    = false;  // false = neither summary nor per-test line matched
    // ANTS-5503 — which runner printed the output; a record with none is ctest.
    QString runner = QStringLiteral("ctest");
    int     collected = -1;   // -1 = the runner printed no collected count
    // ANTS-7402 — the part of `failed` that is runner errors (pytest's
    // "N errors"): a test that could not run, not a check that failed.
    // mutation_probe leaves them out (ANTS-6655). Not stored in the record.
    int     errored = 0;
    QString fingerprint;   // private key for looking up a cached failure
    QStringList passedNames;   // history only
    static constexpr int kMaxPassedNames = 20'000;
    // Keep names past the excerpt cap so history can count actual transitions.
    QStringList extraFailures;
    bool recordOverflowFailure(const QString &name) {
        if (failingTests.size() < kMaxFailures) return false;
        failingTestsTruncated = true;
        if (extraFailures.size() < kMaxPassedNames) extraFailures.append(name);
        return true;
    }
    void notePass(const QString &name) {
        if (passedNames.size() < kMaxPassedNames) passedNames.append(name);
    }
};

// ANTS-5503 — append one failing test under the § 3.2 caps: the block keeps
// its last kFullExcerptCap chars and the excerpt its last kExcerptTailLines
// lines. Past kMaxFailures entries it sets failingTestsTruncated and returns
// false.
bool appendFailure(ParsedTests &tests, const QString &name, QString block);

// `<root>/.audit_cache/tests.json`. Empty when canonProject empty.
QString cachePath(const QString &canonProject);

// Parse a ctest --output-on-failure log into ParsedTests. Pure
// function. Each failure is capped as appendFailure says. Sets
// `recognised:false` if neither summary footer
// nor any per-test status line matched (caller refuses with
// bad_args).
[[nodiscard]] ParsedTests parseCtestOutput(const QString &output);

// ANTS-4996 — ctest's run summary, in either shape it prints:
//   "93% tests passed, 3 tests failed out of 42"   (something failed)
//   "100% tests passed out of 7"                    (nothing failed)
// Returns false when `text` holds no summary line; otherwise sets `failed`
// (0 on a green run) and `total`. The one matcher every ctest reader uses.
[[nodiscard]] bool parseCtestSummary(const QString &text, int *failed, int *total);

// Write `<root>/.audit_cache/tests.json` atomically, owner-only
// (PrivateJsonCache::write). Sets recordedAtMs on the in-memory ParsedTests.
// Returns false on mkdir / write failure.
bool recordTests(const QString &canonProject, ParsedTests &tests);

// ANTS-6880 — the read cap. The writer's ceiling is kMaxFailures failures of
// at most kFullExcerptCap + kExcerptCap characters each, at most 6 bytes a
// character once JSON-escaped (testrescache.cpp).
inline constexpr qint64 kMaxCacheFileBytes = qint64{8} * 1024 * 1024;

// Read + parse the cache file. Returns empty optional on missing
// file, a file over kMaxCacheFileBytes, malformed JSON, or
// schema_version != 1.
std::optional<ParsedTests> loadTests(const QString &canonProject);

// On-disk shape (carries full_excerpt). Caller uses toJsonOnDisk for
// recordTests and toJsonWire(...) to build the MCP envelope on
// `op=read` (strips full_excerpt from each failing test).
QJsonObject toJsonOnDisk(const ParsedTests &tests);
QJsonObject toJsonWire(const ParsedTests &tests);
ParsedTests fromJson(const QJsonObject &obj, bool *okOut = nullptr);

}  // namespace TestResCache
