// ANTS-1397 — `test_audit_*` MCP trio engine (skill-displacement).
//
// Four-verb trio mirrors cold_eyes / indie_review / debt_sweep:
//   partition → brief → synthesis_prompt → fold_in
//
// Scope:
//   * Framework detection (pytest / vitest / jest / libcheck / ctest /
//     cargo / go).
//   * File-tree walk + glob match.
//   * Hardcoded pre-pass pattern set, mirrored by
//     docs/standards/test-audit-grep-patterns.json; the drift-guard test
//     tests/features/test_audit_pattern_drift/ asserts kDimensions() and
//     prePassPatterns() match it (ANTS-1450).
//   * Chunk packing depth-first, size [4, 30] (default 12), closed early
//     by a per-chunk byte budget (ANTS-4113, kChunkByteBudgetDefault).
//   * partition_token via qHash (NOT SHA-256 — staleness only, per
//     user decision 2026-05-17). Brief stamps a 5 s recheck
//     rate-limit per token (INV-15) but runs no recheck yet;
//     synthesis has none.
//   * Brief returns structured fields ONLY (no `brief` string;
//     caller composes from structured siblings).
//   * Synthesis reads `<project>/<reports_dir>/*.md`; each report
//     fenced via `<chunk_report file="…">…</chunk_report>` to defend
//     against prompt injection (INV-8).
//   * fold_in delegates to RoadmapFoldIn::* engine entries directly
//     (NOT MCP re-entry); single batched insertBlock per call (INV-3).
//   * pre_pass_findings carry {file, line, pattern_id, dimension}
//     ONLY — no matched text (INV-13).
//   * Pagination per ANTS-1436 on chunks[].
//
// Not built:
//   * (ANTS-1706) mtime-walk recursive scan + inotify (current
//     shallow recheck has documented limitation; INV-15), pre_pass token
//     recompute in brief/synth, and envelope byte-cap cascade for
//     pre_pass_findings on large suites.
//
// See docs/specs/ANTS-1397-test-audit-mcp-trio-skill.md.

#pragma once

#include <optional>
#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

namespace TestAuditEngine {

// The dimensions — engine canonical (INV-6). Skill markdown
// (~/.claude/skills/test-audit/references/dimensions.md) is the
// human prose, kept in sync manually; the in-tree source of truth is
// docs/standards/test-audit-grep-patterns.json (ANTS-1450), against
// which a drift-guard test asserts this list.
const QStringList &kDimensions();

// ANTS-4111 — what dimensions:"auto" resolves to: kDimensions() minus
// kStyleDimensions() and kRetiredDimensions(). The style five stay ACCEPTED (an explicit
// dimensions:"csv:naming" still works) and are merely no longer default, which
// is what makes dimensions_active match /test-audit's own scope. Both mirrored
// by docs/standards/test-audit-grep-patterns.json; the drift-guard asserts it.
const QStringList &kDefaultDimensions();
const QStringList &kStyleDimensions();
// ANTS-7305 — dimensions review-tests retired; accepted by name, never default.
const QStringList &kRetiredDimensions();

// Pre-pass grep pattern set (INV-7). Each entry's `dimension` is one of
// kDimensions(). Mirrored by docs/standards/test-audit-grep-patterns.json
// (ANTS-1450) — a drift-guard test asserts this table and the JSON match
// (same ids, dimensions, regexes, in order). Exposed so that guard can
// run without reaching into engine internals.
struct PrePassPattern {
    QString id;
    QString dimension;
    QString regex;          // PCRE2
    // ANTS-4112 — comma-separated language keys this pattern applies to
    // ("cpp", "py"). EMPTY means every language, which is what almost every
    // entry wants. Added because two C-only patterns were firing everywhere:
    // `system_shell_out` matched the literal "system (" inside a quoted English
    // sentence in a .sh file, and `cpp_exit` — whose name already says C++ —
    // reported error_handling on Python's canonical `sys.exit(main())`. A file
    // whose language is not recognised matches no gated pattern at all: a gate
    // that admits the unknown case is not a gate.
    QString languages = {};
};
const QVector<PrePassPattern> &prePassPatterns();

struct Chunk {
    QString     id;            // "c-001", "c-002", ...
    QStringList paths;
    // ANTS-1487: renamed from dimensionHints — accurate, since this is
    // "dimensions the cheap pre-pass grep hit" not "the only dimensions
    // worth auditing". Callers should still seed the chunk subagent
    // with `dimensions_active` (the full lane list) and only use this
    // for prioritisation.
    QStringList prePassDimensions;
};

// INV-9 — chunk_size's default and clamp. test_audit_partition's schema
// is built from them.
inline constexpr int kChunkSizeDefault = 12;
inline constexpr int kChunkSizeMin = 4;
inline constexpr int kChunkSizeMax = 30;
// ANTS-7814 — the per-chunk byte budget's default and clamp. ANTS-7305 set the
// default: about 24k tokens for one reviewer. The ceiling stays under the
// 181 KB single chunk ANTS-4113 found no reviewer could read.
inline constexpr qint64 kChunkByteBudgetDefault = 96 * 1024;
inline constexpr qint64 kChunkByteBudgetMin = 16 * 1024;
inline constexpr qint64 kChunkByteBudgetMax = 160 * 1024;

struct PartitionRequest {
    QString callerCwd;
    QString scope;             // "auto" | "path:<sub>" | "files:<csv>"
    QString dimensions;        // "auto" | "csv:<d1,d2,...>"
    int     chunkSize = kChunkSizeDefault;  // clamped [kChunkSizeMin, kChunkSizeMax]
    // clamped [kChunkByteBudgetMin, kChunkByteBudgetMax]
    qint64  chunkByteBudget = kChunkByteBudgetDefault;
    // ANTS-3630 — no `quick` field: it was never read, so it promised a
    // fast path that did not exist. `--quick` is caller-side (skip the
    // subagent phase; the grep pre-pass is the audit).
    int     offset = 0;
    int     limit = -1;        // -1 → no caller limit
    // ANTS-5126 — run the grep pre-pass, and cache the result for
    // test_audit_brief. Both belong together: the brief serves each chunk's
    // findings out of the cached partition (ANTS-2096), so a result computed
    // without the pre-pass must not be cached in its place.
    //
    // The pre-pass reads and regex-scans every file in every chunk, and it
    // is what makes partition expensive — measured at ~430 ms on this
    // project against the ~50 ms ANTS-1397 § 6 allows for a GUI-thread call,
    // where the directory walk itself is a small part of that. A caller that
    // only needs the chunk set and the token — the dialog refreshing its
    // panel on open and on editingFinished — passes false and pays neither.
    bool    prePass = true;
};

struct PartitionResult {
    bool                              ok = true;
    QString                           error;
    QString                           code;
    QString                           framework;
    // ANTS-1623 — polyglot framework signals. Other frameworks whose
    // signal files were detected at the probed root (or, when scope
    // is "path:<sub>", at top-level subdirs of the project) but were
    // not picked as the primary `framework`. Each entry is a
    // {name, root_rel} pair. Callers can fan out a second partition
    // call with `scope: "path:<root_rel>"` to cover the extra tree
    // without re-walking from project root. Empty in single-framework
    // projects (the common case).
    QJsonArray                        additionalFrameworks;
    QStringList                       testGlobs;
    QVector<Chunk>                    chunks;
    int                               totalFiles = 0;
    int                               chunksCount = 0;
    QStringList                       dimensionsActive;
    QStringList                       dimensionsSkipped;
    // ANTS-4113 — the per-chunk byte budget the packer applied, so a caller can
    // see why a chunk holds fewer files than chunk_size asked for.
    qint64                            chunkByteBudget = 0;
    // ANTS-7814 — chunks the byte budget closed before chunk_size filled them.
    int                               chunksClosedByBytes = 0;
    QHash<QString, QString>           skipReasonPerDimension;
    QHash<QString, QJsonArray>        prePassFindingsByChunk;
    bool                              prePassCached = false;
    // ANTS-7367 — the pre-pass ran for this result, so a cached copy can
    // serve a later page; a lean (prePass:false) result cannot.
    bool                              prePassRan = false;
    QString                           partitionToken;   // INV-4
    int                               offset = 0;
    int                               limit = -1;
    int                               total = 0;
    bool                              truncated = false;
    int                               nextOffset = -1;
    int                               byteCount = 0;
    QDateTime                         mtimeWalkComputedAt;  // INV-15
};

struct BriefRequest {
    QString callerCwd;
    QString chunkId;
    QString partitionToken;
};

struct BriefResult {
    bool        ok = true;
    QString     error;
    QString     code;
    QString     chunkId;
    QStringList sourcePaths;
    QStringList dimensions;
    QJsonObject frameworkContext;
    QJsonArray  prePassFindings;
    QJsonArray  priorFalsePositives;  // ANTS-1457
    int         byteCount = 0;
};

struct SynthRequest {
    QString     callerCwd;
    QString     partitionToken;
    QString     reportsDir;              // project-relative OR absolute
    QJsonObject calibrationAnchor;       // optional {raw, actionable, noise_rate_pct}
    bool        allowOutsideProject = false;  // ANTS-1455 — opt-in escape hatch
    QString     mode;                    // ANTS-1455 — "summary" (default) | "full"
    int         offset = 0;              // ANTS-1455 — pagination cursor (full mode)
    // ANTS-1455 INV-13 / ANTS-5065 — page size. 0 (unset) = the mode's
    // default (5 in full mode); an explicit -1 = every chunk. The default
    // was -1, so a caller that omitted limit got every chunk.
    int         limit = 0;
};

struct SynthResult {
    bool        ok = true;
    QString     error;
    QString     code;
    QString     prompt;
    QJsonObject dimensionSummaries;
    // Reports the reply covers: the ones fenced into the prompt in full and
    // hybrid mode, every report found in summary mode.
    int         reportsCovered = 0;
    int         byteCount = 0;
    // ANTS-1455 — full-mode pagination fields.
    int         chunksTotal = 0;
    int         chunksReturned = 0;
    int         nextOffset = -1;
    bool        truncatedByLimit = false;
    // ANTS-1455 — summary-mode envelope fields.
    QString     mode;                    // echoed back: "summary" | "full" | "hybrid"
    QJsonArray  topDimensions;           // [{dimension, count}]
    QJsonArray  fileIndex;               // [{file, dimension_hits_total}]
    bool        truncated = false;       // either summary cap fired
    // ANTS-1488 — per-dimension severity histograms. Map of
    // dimension → {crit, high, med, low, info} so the orchestrator can
    // tell at a glance whether any chunk surfaced a CRITICAL without
    // re-reading every per-chunk markdown. Parsed from the standard
    // `- [SEV] file:line — …` finding shape under `## <emoji> <Dim> (N)`
    // section headers. Emitted in summary + hybrid modes.
    QJsonObject severityHistograms;
};

struct FoldInRequest {
    QString     callerCwd;
    QJsonArray  actionable;          // [{dimension, severity, file, line, summary, fix}, ...]
    QString     framework;
    int         filesScanned = 0;
    QStringList dimensions;
    int         rawFindings = 0;
    // ANTS-1635 — narrative-mode opt-in. When `narrativeMode==true`,
    // `actionable[]` is no longer required; `narrativeMd` is inserted
    // verbatim under the `### 🧪 Test Audit YYYY-MM-DD` heading instead
    // of the per-finding bullet rendering. ID allocation is skipped
    // entirely (no `.roadmap-counter` touch). The metadata line
    // (Framework / Files scanned / …) is omitted because the caller's
    // narrative carries its own structure. Closes the "I want a prose
    // ROADMAP subsection, not 30 bullets" friction class observed in
    // Music Production /test-audit 2026-05-18.
    bool        narrativeMode = false;
    QString     narrativeMd;
    // ANTS-3498 — optional id_prefix override (validated by the verb layer
    // against RoadmapFoldIn::isValidIdPrefix before this is populated). When
    // non-empty it wins over the ROADMAP-sniffed prefix; empty = sniff as
    // before. Parity with roadmap_log op:append's id_prefix.
    QString     idPrefix;
    // ANTS-2227 — dry_run preview: peek the would-be IDs (no
    // `.roadmap-counter` bump) and skip every ROADMAP.md insert (both
    // the narrative and structured paths). The block is still rendered
    // so the caller can preview it.
    bool        dryRun = false;
    // ANTS-5102 — set by a caller on the GUI thread: the counter lock is
    // waited on for about 1 s instead of 5 s (RoadmapFoldIn::LockWait).
    bool        interactive = false;
};

struct FoldInResult {
    bool        ok = true;
    QString     error;
    QString     code;
    QString     block;
    QStringList allocatedIds;
    QString     written;
    QString     releaseBlockHeading;
    int         bytesWritten = 0;
    int         writtenCount = 0;
    int         failedCount = 0;
    bool        partial = false;
    // ANTS-1527 — counter-file path populated on id_counter_failed so
    // the caller has a programmatic handle to the file (and the
    // implicit `<path>.lock` sibling) without parsing the prose error
    // message. Empty on success / other failure modes.
    QString     counterPath;
    // ANTS-5102 — the failure was another writer holding the counter lock
    // for the whole wait; a retry is the remedy.
    bool        busy = false;
};

PartitionResult partition(const PartitionRequest &req);
BriefResult     brief(const BriefRequest &req);
// The test_audit_brief reply for an ok result, without byte_count. The one
// field list: brief() measures byteCount over it and the verb handler adds
// byte_count to it, so the count cannot drift from what the reply carries.
QJsonObject     briefReply(const BriefResult &r);
SynthResult     synthesize(const SynthRequest &req);
FoldInResult    foldIn(const FoldInRequest &req);

// ANTS-5102 — report folders (<root>/.audit_cache/test_audit_<token>) are
// kept for the newest kKeepReportDirs rounds; older ones are deleted when a new
// round writes its folder. `currentDir` (that round's folder name) is always
// kept, whatever its age, since a resumed round reuses an old folder. Only
// real directories named test_audit_* are touched. Returns how many went.
constexpr int kKeepReportDirs = 5;
int pruneReportDirs(const QString &projectRoot, const QString &currentDir,
                    int keep = kKeepReportDirs);

// ANTS-4445 — parse collected chunk reports into FoldInRequest::actionable.
//
// Per-finding fold-in had no production writer for that array at all: its
// only setter's only caller was a test, so the mode shipped and refused
// every attempt. This reads the shape the dialog's OWN system prompt asks
// for — `- [SEV] file:line — description` grouped under `## <Dimension>`
// headers — and returns [{dimension, severity, file, line, summary}, ...],
// the keys foldIn() consumes.
//
// Deliberately separate from synthesize()'s histogram walk rather than an
// extension of it. That walk counts three finding shapes across a 64 KiB
// window per chunk and is pinned by several tests; this needs the field
// values, not the counts, and additive code cannot destabilise it.
[[nodiscard]] QJsonArray      parseActionableFindings(const QStringList &reports);

// ANTS-1451 — the one rule for which directories a walk for tests skips:
// build trees by name (build, build-*, cmake-build-*) and tooling output.
// `name` is a single directory name. ANTS-7284 — focused_test's pytest walk
// uses it too, so the two walks cannot drift apart.
bool isExcludedDir(const QString &name);

// Suffixes a test source can have, without the dot. Headers, documents and
// fixtures are not among them.
const QStringList &testSourceExtensions();

// In-process partition cache so brief / synth can recover the
// chunk layout for a given token without re-walking the tree.
// Bounded; LRU-evicted to kPartitionCacheCap entries.
namespace internal {
std::optional<PartitionResult> lookupPartition(const QString &token);
// ANTS-6526 — how many tokens the brief's recheck stamps are held for.
int recheckStampCount();

// Exposed for ANTS-1451 regression coverage. Walks the project tree
// honouring the test_globs, with build-tree + tooling exclusions
// baked in. `scope` accepts "auto", "path:<sub>", "files:<csv>".
QStringList walkTestFiles(const QString &projectRoot,
                          const QStringList &testGlobs,
                          const QString &scope);
}  // namespace internal

}  // namespace TestAuditEngine
