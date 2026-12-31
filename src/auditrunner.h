// ANTS-1351 — server-side audit runner. Wraps the existing
// AuditEngine pure-function pipeline (ANTS-1119) + QProcess
// invocation of N external tools (cppcheck, clazy, clang-tidy, ruff,
// bandit, semgrep, gitleaks, trivy, shellcheck, eslint, mypy, zizmor, actionlint,
// vulture, deptry, typos, pip-audit — kKnownTools())
// behind a single MCP verb. Returns a structured envelope + SARIF file
// path instead of shipping N raw tool outputs through parent context.
//
// Threading model (INV-9): runAudit blocks its calling thread and hosts
// a local QEventLoop that multiplexes the per-tool QProcess signals, so
// it must never run on the GUI/MCP thread (ANTS-2103). Both MCP dispatch
// paths honour that with an ad-hoc QThread::create() — the sync verb
// joins it, the async verb (ANTS-3396) hands it to a job registry. There
// is no `m_auditPool` thread pool: that was an unbuilt v2 design, and
// ANTS-3612 replaced it with an engine-side aggregate concurrency cap
// (kMaxConcurrentRuns in the .cpp) that refuses with `server_busy`.
// ANTS-5067 — the in-process drift lanes run on a detached worker under the
// aggregate cap; ANTS-7314 starts it while the external tools run
// (internal::startInProcessLanes, collectInProcessLanes).
//
// See docs/specs/ANTS-1351-audit-run-mcp-verb-server.md.

#pragma once

#include "auditfpledger.h"

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QJsonArray>
#include <QJsonObject>
#include <QPair>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>
#include <memory>

namespace AuditRunner {

// Every tool audit_run can run, and the subset it runs when `tools` is empty
// (all but mypy, eslint, deptry, typos and pip-audit). The audit_run schema text is built from these.
const QStringList &kKnownTools();
const QStringList &kAutoDetectTools();

// ── ANTS-1351-INV-1 / ANTS-3585 — aggregate wall-clock ceiling for one
// runAudit() call. Raised from 240'000 so a per-tool cap up to
// kCapPerToolMax (300 s) is not immediately re-clamped by the aggregate
// ceiling; only binds on an opt-in high cap (the default 30 s run is
// nowhere near it) and is meant for the async path, which survives the
// MCP transport timeout.
//
// ANTS-3611 — PUBLIC (was an auditrunner.cpp-local constant) because the
// MCP layer's stale-slot reapers must track it: a legitimately-running
// audit may occupy its in-flight / job slot for up to this long, so any
// reap window keyed to a smaller hardcoded number would free the slot
// under a live worker and let a second run start concurrently. Derive,
// never re-hardcode (see ClaudeIntegration::kVerbInFlightReapMs).
inline constexpr int kAggregateCapMs = 900'000;

struct ToolSkip {
    QString tool;
    QString reason;
};

struct RunRequest {
    // Raw caller_cwd as passed by the MCP layer. runAudit canonicalises
    // it into a local (`canonProject`) and validates that — this field is
    // NOT rewritten. See docs/specs/ANTS-1351-audit-run-mcp-verb-server.md INV-2.
    QString     projectRoot;
    QStringList tools;                   // empty == auto-detect
    // "auto" (whole tree) | "full" (ANTS-2015, explicit whole tree) |
    // "files" | "branch-diff" | "since-tag:<t>" | "since-last-run"
    // (ANTS-1870). A narrowing scope with no resolvable changed-file
    // set demotes to a full scan (scopeDemoted/-Reason below).
    QString     scope;
    int         capPerToolSeconds = 30;  // range [5, 300]; out-of-range →
                                         // bad_args (never clamped)
    QString     suppressionsMode;        // "auto" | "none" | "path:<file>"
    QStringList formats;                 // {"sarif"} default; {"sarif","html"} for opt-in
    int         topFindingsCount = 0;    // [0, 100]; out-of-range → bad_args
    // ANTS-1512 — scoped-check mode. `paths` constrains the tool's
    // invocation to a list of project-relative paths (clang-tidy and
    // cppcheck both accept these as positional args). `checks`
    // constrains the tool's enabled check set — currently only
    // clang-tidy honours it (rendered as `--checks=-*,<joined>`);
    // other tools refuse with `bad_args` when `checks` is non-empty.
    // Each path/check is validated through `isAuditArgSafe` /
    // `isAuditCheckSafe` before reaching the child process.
    QStringList paths;
    QStringList checks;
    // ANTS-3710 — the negative counterpart to `paths`. Project-relative
    // prefixes for code that is present but not ours: a vendored dependency
    // tree, a staged cross-build SDK, a single-header library. Narrowing with
    // `paths` is NOT the same operation — it also drops the repo-global tools
    // and the project's own sibling lanes. Applied two ways: every positional
    // file list is prefix-filtered, and the whole-tree invocation of each tool
    // with a native exclusion flag gets the entries as flags
    // while shellcheck and both workflow tools omit them from file lists. Tools
    // with neither (gitleaks, clazy, clang-tidy, pip-audit) are named in the envelope's
    // `exclude_paths_ignored_by` —
    // a silent partial exclusion would be worse than the noise it removes.
    // Each entry is validated through `isAuditArgSafe`, like `paths`.
    QStringList excludePaths;
    // ANTS-1706 — pin this run's findings as the baseline later runs report
    // against (`.audit_cache/baseline-findings.json`). Whole-tree runs only:
    // a narrowing scope, `paths` or `checks` refuses bad_args.
    bool        saveBaseline = false;
    // ANTS-1706 — hide findings scored below this (0-100; 0 = off) from the
    // reply's counts, samples, top_findings and since_baseline.new. The
    // SARIF, the run's findings sidecar and a saved baseline keep them.
    // Out of range refuses bad_args.
    int         minConfidence = 0;
};

struct ToolResult {
    QString    tool;
    // "ok" | "timed_out" | "crashed" | "output_too_large" — the only four
    // states the runner ever sets. "crashed" covers a tool that ran to the end
    // and reported failure through its exit code. output_too_large (ANTS-5085): the tool
    // printed more than kMaxToolOutputBytes and was stopped. A tool that
    // could not be resolved on PATH never gets a ToolResult at all; it lands
    // in RunResult::missingTools and toolsSkipped.
    QString    status;
    qint64     elapsedMs = 0;
    int        rawCount = 0;
    int        afterFilterCount = 0;
    // ANTS-4371 — what this tool was actually HANDED. A zero-finding audit is
    // the most consequential result the verb returns (it is what lets a phase
    // close), and "ran across 2116 lines and found nothing" was byte-identical
    // to "ran against an empty file list". Confirming a sweep was real cost a
    // manual re-run of the tools the verb had just run.
    //
    // `pathsGiven` is the number of explicit positional paths. `wholeProject`
    // says the tool was pointed at the project root instead of a list — under
    // scope:"full" that is the NORMAL shape and pathsGiven is legitimately 0,
    // so the count alone would report "scanned nothing" for exactly the case
    // this exists to reassure about. Both fields together are the answer.
    int        pathsGiven = 0;
    bool       wholeProject = false;
    QJsonArray samples;           // each message ≤ 256 B
    // ANTS-3585 — source files this tool failed to PARSE (cppcheck syntaxError
    // / internalError / … on a TU its frontend can't handle, e.g. C++23). A
    // file here got ZERO coverage. An eslint parse error counts too
    // (ANTS-7860), and so does a file ESLint ignored (ANTS-8076). Empty for
    // clean runs. Vulture reports syntax errors separately on stderr.
    QStringList parseFailureFiles;
    // ANTS-3706 — file → "<checkId>: <first diagnostic>", the reason that file
    // failed to parse. Same key set as parseFailureFiles. Distinguishes a
    // fixable config problem (a missing include path) from a frontend
    // limitation the caller has to route around — two cases the bare path
    // cannot tell apart.
    QHash<QString, QString> parseFailureReasons;
};

// One per audit run: field order follows meaning, not size (ANTS-5454).
// NOLINTNEXTLINE(clang-analyzer-optin.performance.Padding)
struct RunResult {
    bool                       ok = true;
    QString                    error;       // non-empty when ok==false
    QString                    code;        // refusal code on failure
    QHash<QString, ToolResult> byTool;
    int                        totalRaw = 0;
    int                        totalActionable = 0;
    int                        noiseRatePct = 0;
    QString                    sarifPath;
    // ANTS-6981 — set only when both SARIF writes (cache and fallback)
    // failed: the paths tried and why. The run stays ok with its findings.
    QString                    sarifError;
    QString                    htmlPath;
    // ANTS-6984 — set only when an asked-for HTML write failed: the path tried.
    QString                    htmlError;
    QVector<ToolSkip>          toolsSkipped;
    QStringList                missingTools;        // binaries not on PATH
    QJsonArray                 packagesNotChecked;  // pip-audit name and skip_reason
    qint64                     elapsedTotalMs = 0;
    bool                       samplesTruncated = false;
    QJsonArray                 topFindings;  // present iff topFindingsCount > 0
    // ANTS-1555 — per-project `.audit_cache/` surface. cachePath is
    // the SARIF path under `<root>/.audit_cache/`; empty when the
    // cache write failed (callers should consult `sarifPath` for the
    // fallback file, in the user's cache folder or else /tmp). priorRun is the manifest's pre-existing
    // last_run snapshot before this run was recorded — empty on the
    // first sweep of a project. ANTS-1504 (`since-last-run`) reads
    // priorRun.commit as the diff anchor; the per-finding delta is
    // ANTS-1870's findings sidecar.
    QString                    cachePath;
    QString                    cacheError;   // ANTS-8093 — why the run was not recorded
    QJsonObject                priorRun;
    // ANTS-1504 — narrowing-scope surface. `scopeResolved` is the
    // effective scope ("auto" / the requested narrowing scope / "full"
    // when demoted). `scopeAnchorCommit` is the commit diffed against when
    // a narrowing scope ran. `changedFilesCount` is the resolved file-set
    // size. `scopeDemoted`/`scopeDemotedReason` are set only on a
    // stale-cache fallback to a full scan. `noChanges` marks the
    // empty-changeset short-circuit (no tools spawned, no run recorded).
    QString                    scopeResolved;
    QString                    scopeAnchorCommit;
    int                        changedFilesCount = 0;
    QString                    scopeDemoted;
    QString                    scopeDemotedReason;
    bool                       noChanges = false;
    // ANTS-3710 — echo of the applied `exclude_paths`, and the tools in THIS
    // run that could not honour them (no native exclusion flag, no positional
    // list to filter). Both empty when the caller passed no exclusions. The
    // echo is the point: an exclusion the caller believes is total but that
    // one tool ignored would misrepresent that tool's findings as filtered.
    QStringList                excludePathsApplied;
    QStringList                excludePathsIgnoredBy;
    // ANTS-8098 — the project's own files that can hide findings from a tool in
    // this run. They are still honoured; the reply names them.
    QStringList                projectIgnoreFiles;
    // Findings left out because .ants/project.json's audit_skip names their path.
    int                        projectSkippedCount = 0;
    // ANTS-2032 — explicit partiality signal. `partial` is true when a
    // spawned tool did NOT finish cleanly (status != "ok": timed_out /
    // crashed), e.g. one tool blew its per-tool cap or the aggregate cap
    // killed a straggler. `incompleteTools` lists those tool names
    // (sorted). The defensive guarantee the bug (ANTS-2032) asks for is
    // already structural — the runner records every tool's status and
    // returns whatever completed rather than aborting all-or-nothing, and
    // the SARIF artifact is written before the caller serialises the
    // reply — so this just makes the "this run is incomplete" signal a
    // first-class envelope field instead of forcing a by_tool[] scan.
    bool                       partial = false;
    QStringList                incompleteTools;
    // ANTS-3585 — richer partiality surface. `incompleteToolsDetail` is one
    // {tool, status, elapsed_ms, truncated} object per non-ok tool (truncated
    // for timed_out and output_too_large), so a caller can tell a cut-off from a crash
    // without scanning by_tool[] (which the async-poll envelope doesn't carry).
    // `parseFailures` is the deduped union of every tool's parseFailureFiles —
    // source files that got ZERO coverage because the tool couldn't parse them.
    QJsonArray                 incompleteToolsDetail;
    QStringList                parseFailures;
    // ANTS-3706 — one {file, tool, reason} object per parse failure. The
    // detail sibling of `parseFailures`, which keeps its bare-path shape so a
    // consumer parsing the ANTS-3585 envelope is unaffected (same pairing as
    // incompleteTools / incompleteToolsDetail above).
    QJsonArray                 parseFailuresDetail;
    // ANTS-1870 — since-last-run findings delta. `delta` carries
    // {added[], removed[], added_count, removed_count,
    // carried_forward_count, tools_not_in_baseline?, not_compared_count?} and is present only for an
    // actually-narrowed, non-empty `since-last-run` with a readable prior
    // baseline that says what a cap cut from it. `deltaUnavailableReason` (no_prior_findings /
    // prior_findings_unreadable / findings_truncated) is the mutually
    // exclusive fallback. `findingsTruncated`: a cap cut the recorded set.
    QJsonObject                delta;
    QString                    deltaUnavailableReason;
    bool                       findingsTruncated = false;
    // ANTS-1706 — present when a baseline file exists:
    // {new[], new_count, baseline_commit, baseline_saved_at,
    // tools_not_in_baseline[]?}, or {unavailable_reason} when it cannot be
    // compared. `baselineSaved` ({path, findings_count, tools[]}) is set when
    // saveBaseline wrote a new one, with findings_truncated and tools_left_out
    // when it is not whole. `baselineError` says why none was written.
    QJsonObject                sinceBaseline;
    QJsonObject                baselineSaved;
    QString                    baselineError;
    // ANTS-1706 — echo of the request's floor, and how many findings it hid.
    int                        minConfidence = 0;
    int                        belowConfidenceFloor = 0;
};

// Aggregate cap = min((tools + in-process lanes) * capPerToolSeconds * 1.5,
// kAggregateCapMs). SIGTERM at per-tool cap; SIGKILL 2 s later. On a
// crash, a stderr excerpt capped at 256 B is emitted in
// samples[0].message on a BEST-EFFORT basis (INV-4): a crash with no
// stderr, or stderr the parser can't shape into a sample, yields an
// empty samples[] — the "crashed" status is the reliable signal.
RunResult runAudit(const RunRequest &req);

// ANTS-6221 — the fields of a finished run's reply, without `ok`: the one
// builder both the synchronous audit_run reply and the async audit_poll `done`
// reply use. A refused run (`!r.ok`) has its own envelope and never comes
// here. Defined in auditrunenvelope.cpp.
QJsonObject doneEnvelope(const RunResult &r);

// Pure helpers exposed for the engine test fixtures + the
// envelope-cap cascade (INV-13). Internal use only.
namespace internal {

// The reply's `by_tool` object (auditrunenvelope.cpp). doneEnvelope and
// measureEnvelopeBytes both build it here, so the size the cap cascade
// measures is the size the reply carries.
QJsonObject byToolObject(const QHash<QString, ToolResult> &byTool);

// The Compact byte size of `by_tool` plus `samples` as top_findings. The
// envelope-cap cascade (INV-13) trims samples until it fits; public so the
// tests can replicate the cascade.
qint64 measureEnvelopeBytes(const QJsonArray &samples,
                            const QHash<QString, ToolResult> &byTool);

// ANTS-2032 — names of spawned tools whose status is not "ok"
// (timed_out / crashed / output_too_large), sorted ascending. The run is "partial" iff this
// is non-empty. Pure over the byTool map so the feature test can assert
// the derivation without spawning a real tool.
QStringList incompleteToolNames(const QHash<QString, ToolResult> &byTool);

// ANTS-6540 — the spawned tools whose status is "ok": the ones whose prior
// findings a since-last-run delta may count as removed. Pure over byTool.
QSet<QString> toolsRanOk(const QHash<QString, ToolResult> &byTool);

// ANTS-5067 — one in-process audit lane (a GUI-free FeatureCoverage runner),
// and what running it under a deadline produced.
// docs/specs/ANTS-5067-drift-lanes-off-thread.md § 2.3.
struct InProcessLane {
    QString id;
    std::function<QString(const QString & /*projectRoot*/)> fn;
};

struct InProcessLaneOutcome {
    QString id;
    QString status;        // "ok" or "timed_out"
    QString output;        // empty when "timed_out"
    qint64  elapsedMs = 0;
};

// Runs `lanes` in order on one worker thread and returns one outcome per
// lane, in input order, no later than `budgetMs` after the call. A lane
// unfinished at the deadline, and every lane after it, is "timed_out"; the
// worker is abandoned and starts no further lane.
QList<InProcessLaneOutcome> runInProcessLanes(const QList<InProcessLane> &lanes,
                                              const QString &projectRoot,
                                              qint64 budgetMs);

// ANTS-7314 — runAudit calls these two halves; runInProcessLanes is the
// one-call form the tests drive. They are split so runAudit can start the lanes
// before its tool loop and collect them after it. The deadline is fixed at the
// start: budgetMs from now. budgetMs <= 0 starts no worker. Collect each run
// once; it waits at most until the deadline, then abandons the worker.
struct InProcessLaneRun;
std::shared_ptr<InProcessLaneRun> startInProcessLanes(const QList<InProcessLane> &lanes,
                                                      const QString &projectRoot,
                                                      qint64 budgetMs);
QList<InProcessLaneOutcome> collectInProcessLanes(const std::shared_ptr<InProcessLaneRun> &run);

// ANTS-8094 — waits up to `ms` for every lane worker to end, an abandoned one
// included; false when one still runs. Quitting calls it: a lane running while
// the program exits uses what the exit is destroying.
bool waitForLaneWorkers(int ms);

// ANTS-3614 — deletes the week-old reports allocFallbackPath left in
// `dirPath`, known by its own name pattern.
void reapStaleFallbackArtifacts(const QString &dirPath);

// ANTS-3585 — per-tool incompleteness detail: one {tool, status, elapsed_ms,
// truncated} object for every tool whose status is not "ok", sorted by tool
// name (truncated == status is "timed_out" or "output_too_large"). Empty when
// the run is complete.
// Pure over byTool so the feature test can assert the derivation.
QJsonArray incompleteToolsDetail(const QHash<QString, ToolResult> &byTool);

// ANTS-5044 — a tool's status from how its process ended. `timedOut` is set
// when the per-tool cap signalled it; that SIGTERM surfaces as CrashExit.
inline QString toolExitStatus(bool timedOut, bool crashExit) {
    if (timedOut) return QStringLiteral("timed_out");
    return crashExit ? QStringLiteral("crashed") : QStringLiteral("ok");
}

// ANTS-7414 — how a tool ended, and the text parsed for its findings. Both
// process handlers end a tool through it, so a crash and a clean exit read
// the same output the same way. A capped tool's text is empty. A timed-out
// tool keeps the whole lines it printed when its findings are lines
// (`lineOutput`, ANTS-8024); a cut JSON document cannot be read, so it is empty.
struct ToolEnd {
    QString status;
    QString raw;
};
ToolEnd toolEnd(bool outputCapped, bool timedOut, bool crashExit,
                const QByteArray &out, const QByteArray &err, bool lineOutput);

// ANTS-3585 — deduped, ascending union of every tool's parseFailureFiles.
QStringList parseFailureFiles(const QHash<QString, ToolResult> &byTool);

// ANTS-3706 — the same set with the diagnostic attached: one
// {file, tool, reason?} object per (file, tool), sorted by file then tool.
// `reason` is "<checkId>: <first diagnostic>" and is omitted when the tool
// recorded a failure without a message. Pure over byTool, like the two above.
QJsonArray parseFailureDetails(const QHash<QString, ToolResult> &byTool);

// Apply the bottom-up sample trim cascade: 10 → 5 → 3. Trims byTool's
// samples in place and sets samplesTruncated when any trim fired.
void trimSamplesCascade(QHash<QString, ToolResult> &byTool,
                        bool &samplesTruncated);

// Cap message text to 256 B (UTF-8); appends "…" when truncated.
QString capMessage(const QString &msg);

// ANTS-1820 — test hook for the headless learned-FP suppression path.
// Parses raw tool output applying the fingerprint ledger and returns the
// resulting counts, so the feature test can assert suppression without
// spawning a real tool. rawCount is the tool's raw total (learned FPs
// included); afterFilterCount drops the suppressed total; sampleCount is the
// number of (non-suppressed) samples retained.
struct ParsedCounts {
    int rawCount = 0;
    int afterFilterCount = 0;
    int sampleCount = 0;
    // ANTS-1870 — the full per-finding set (uncapped), whether it hit the
    // kSarifFindingsMax ceiling, and whether every finding carries a
    // 16-hex-char fp. Lets the feature test assert INV-1 without exposing
    // the anonymous-namespace ParsedOutput.
    int  findingsCount = 0;
    bool findingsTruncated = false;
    bool allFindingsHaveHexFp = false;
    // ANTS-6540 — every finding's `tool` names the tool that parsed it.
    bool allFindingsNameTheirTool = false;
    QStringList fingerprints;   // each finding's fp, in order
    QStringList contexts;       // each finding's ctx, in order
    // ANTS-3395 — true when a JSON tool logged a fatal abort and produced no
    // parseable findings (the runner promotes this to a "crashed" status).
    bool aborted = false;
    // ANTS-3585 — source files whose parse failed (cppcheck syntaxError /
    // internalError / internalAstError / preprocessorErrorDirective /
    // cppcheckError). A TU here got zero real coverage. Empty for
    // tools other than cppcheck and eslint, and for clean runs.
    QStringList parseFailureFiles;
    // ANTS-3706 — file → "<checkId>: <first diagnostic>" for each of the above.
    QHash<QString, QString> parseFailureReasons;
    // ANTS-7414 — the retained samples, so a test can read each one's fields.
    QJsonArray samples;
};
// ANTS-3615 — `allowlistPath` is optional; when non-empty the file is
// loaded through AuditEngine::loadAllowlist and its entries suppress
// alongside the fingerprint ledger, so a test can assert the headless
// `.audit_allowlist.json` filter without spawning a tool.
ParsedCounts parseWithSuppression(const QString &tool, const QString &raw,
                                  int sampleCap,
                                  const ants::auditfp::Ledger &learnedFps,
                                  const QString &allowlistPath = {},
                                  // ANTS-7154 — parseToolOutput's
                                  // git-ignored folders and root.
                                  const QStringList &ignoredDirs = {},
                                  const QString &root = {});

// ANTS-1446 — compile_commands.json include-path validation.
//
// Walks the compile_commands.json AuditEngine::resolveCompileCommands finds
// (the same build-dir probe the tools' -p uses, ANTS-3624) for every entry's -I / -isystem /
// -iquote / -include argument; refuses the call if any include path
// escapes the project root AND isn't under a hardcoded system-include
// prefix (/usr/include, /usr/lib, /opt, …). Returns true when the
// file is absent, unreadable, or malformed — those cases let the
// downstream tool surface its own diagnostic.
//
// Helper boundaries:
//   - validateCompileCommands: end-to-end (reads the file).
//   - isIncludePathAllowed:    single-path policy decision.
//   - extractIncludeArgs:      args[] → include-style paths only.
//   - splitCommandString:      shell-style split of the `command`
//                              fallback field when arguments[] absent.
bool validateCompileCommands(const QString &canonProject,
                             QString *errReason);
bool isIncludePathAllowed(const QString &includePath,
                          const QString &entryDir,
                          const QString &projectRoot,
                          QString *reason);
QStringList extractIncludeArgs(const QStringList &args);
QStringList splitCommandString(const QString &cmd);

// ANTS-3629 — test hook for the DOCUMENT-wide SARIF ceiling. Writes a SARIF
// at `path` from `findingsByTool` and sets *docTruncated when the cross-tool
// kSarifFindingsMax ceiling shed any result. Exposed because the overflow it
// reports is otherwise only reachable by spawning enough real tools to sum
// past 10 000 findings — the per-tool caps never fire in that scenario,
// which is exactly why it went unreported.
bool writeSarifForTest(const QString &path,
                       const QHash<QString, ToolResult> &byTool,
                       const QHash<QString, QJsonArray> &findingsByTool,
                       bool *docTruncated);

// ANTS-2185 — scoped-positional argv-injection guard. Prefixes `./` to a
// dash-leading relative path so the child tool can't parse it as a flag;
// absolute and ordinary relative paths pass through unchanged.
QString flagSafeScopedPath(const QString &p);

// ANTS-3694 — recover a line-based tool's own severity from the leading
// `error:` / `style:` / … word of its message. cppcheck and friends emit the
// severity only as that prefix, so without this every line-based finding was
// recorded as "UNKNOWN" and reached SARIF with no `level`. Returns the
// lowercased severity word, or an empty string when the message has no
// recognised prefix. Exposed so the recovery can be asserted directly — the
// parser it lives in is not otherwise reachable from a test.
QString severityFromMessagePrefix(const QString &message);

// ANTS-3694 — map a tool-native severity onto a SARIF `level`. An
// unrecognised or absent severity maps to "warning", which is what SARIF
// itself defaults an absent level to, so the mapping never invents a
// confidence the tool did not express.
QString sarifLevelFor(const QString &severity);

// ANTS-1706 — the audit dialog's 0-100 confidence (AuditEngine::
// computeConfidence) for one headless finding ({file, line, severity, ...}).
// `corroborated`: another tool reported the same file:line.
int confidenceFor(const QString &tool, const QJsonObject &finding,
                  bool corroborated);

// ANTS-1706 — each tool's findings scored by confidenceFor (stamped as
// `confidence`), keeping those at or above `floor`. `dropped` gets the
// per-tool count removed.
QHash<QString, QJsonArray> applyConfidenceFloor(
    const QHash<QString, QJsonArray> &findingsByTool, int floor,
    QHash<QString, int> *dropped);

// ANTS-7860 — why eslint does not run in `projectRoot`, as a tools_skipped
// reason; empty when it runs, or when there is nothing to say. `named`: the
// caller asked for eslint. A named run is skipped unless a config sits in the
// root or above it, or in the folder of one of `scopedPaths` or above it. An
// unnamed one is reported only where the root has a config.
QString eslintSkipReason(const QString &projectRoot, bool named,
                         const QStringList &scopedPaths = {});

// ANTS-3394 — test hook exposing the per-tool argv builder so the default
// exclusion-set wiring can be asserted without spawning a real tool.
// `scopedPaths` empty == the whole-tree invocation (exclusions applied);
// non-empty == a scoped invocation (exclusions deliberately omitted).
// ANTS-3710 — `excludePaths` are the caller's extra exclusions, applied on
// the same whole-tree path as the hardcoded set.
// Sets the number of audit runs counted as active and returns the old
// count, so a test can fill the concurrency cap. Tests only.
int setActiveRunsForTest(int n);

QStringList toolArgv(const QString &tool, const QString &projectRoot,
                     const QStringList &scopedPaths = {},
                     const QStringList &excludePaths = {});

}  // namespace internal

}  // namespace AuditRunner
