// ANTS-2021 — read_region MCP tool: pure region/symbol slicing helper.
// Qt6::Core-only, lives in ants_core_lib so it is unit-testable without
// RemoteControl / MainWindow (mirrors readlog.h / fileoutline.h). The thin
// cmdReadRegion wrapper (remotecontrol.cpp) handles path resolution +
// PathValidation + the caller_cwd contract, then calls ReadRegion::extract
// on the resolved path. See docs/specs/ANTS-2021-read-region-mcp-tool-read.md.

#pragma once

#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>

namespace ReadRegion {

// Read-tool family caps, duplicated as Core-only constants so this TU does
// not depend on remotecontrol.h (mirrors readlog.h).
constexpr int kDefaultBytesCap = 512 * 1024;       // 512 KiB
constexpr int kMaxBytesCeiling = 4 * 1024 * 1024;  // 4 MiB

// ANTS-4700 — the per-line clip's range, deliberately the same [50, 10000] as
// workspace_search's `max_match_bytes`, so a caller who has learned one number
// has learned both. Below 50 a clipped line is all marker and no content.
constexpr int kMinLineBytes = 50;
constexpr int kMaxLineBytes = 10000;

constexpr int kMaxBatchItems = 64;          // readRegions' `items` cap
constexpr int kMaxSectionCandidates = 10;   // rankSectionCandidates' cap

// ANTS-4700 — clip one string to at most `capBytes` UTF-8 bytes, the ellipsis
// counted INSIDE the budget, backing up across continuation bytes so a
// multi-byte character is never split. `capBytes <= 0` returns the string
// verbatim, as does one that already fits (no marker is added).
//
// Hoisted here from remotecontrol.cpp's `rcClipMatchBytes` (ANTS-1876) rather
// than copied: read_region's per-line clip and workspace_search's
// `max_match_bytes` must agree on the marker, because a caller strips or greps
// for it. Two implementations of one convention is two conventions.
QString clipToBytes(const QString &s, int capBytes);

struct Options {
    bool    hasLine   = false;  // line-range mode selected
    int     startLine = 0;      // 1-based inclusive
    int     endLine   = 0;      // 1-based inclusive
    QString symbol;             // non-empty → symbol-body mode
    QString section;            // ANTS-2221 — non-empty → markdown section-body mode
    int     maxBytes  = 0;      // <=0 → kDefaultBytesCap; clamped to ceiling
    // ANTS-4700 — <=0 → off. Clips each emitted LINE to this many UTF-8 bytes,
    // BEFORE `maxBytes` is charged, so it makes room for more lines rather
    // than competing with the cap. For a region whose weight sits in a few
    // very long lines — a review loop-log table, a hard-wrapped standard —
    // that is the difference between the rows you were reading toward and a
    // truncated head.
    int     maxLineBytes = 0;
    int     tailLines = 0;         // ANTS-5281 — <=0 → off; section mode only: its last N lines
    bool    callSequence = false;  // ANTS-2157 — also emit the ordered call list + accessors
    // ANTS-6642 — blank secrets as read_log does: each SecretRedact::scrub
    // match, and every line of a private-key block. The read_region and
    // read_regions handlers set it from claude.mcp_redact_secrets.
    bool    redactSecrets = false;
};

// Slice the already-resolved file at `absPath`. Returns the read_region
// response envelope:
//   {ok:true, path, start_line, end_line, lines[], returned, truncated,
//    bytes_cap_clamped?, line_cap_clamped?, max_line_bytes?, lines_clipped?,
//    symbol?, symbol_ambiguous?, symbol_match_count?, section?, section_slug?,
//    section_end_line?, call_sequence?, call_sequence_truncated?, accessors?,
//    redacted?}
// or a refusal {ok:false, code, error}. Refusal codes:
//   bad_args          — zero/multiple selectors, or start<1 / end<start.
//                       Also tail_lines without `section`.
//   not_found         — file does not exist.
//   read_failed       — file exists but cannot be opened.
//   symbol_not_found  — symbol mode and no outline symbol matches `symbol`.
//   section_not_found — section mode and no markdown heading slugifies to
//                       the requested `section` (ANTS-2221); carries
//                       `candidates` when it has any.
//   section_ambiguous — section mode and several headings match; carries
//                       `candidates`.
// Exactly one of {line range, symbol, section} must be selected.
// The dispatcher injects `etag` (ANTS-1499); the helper emits none.
QJsonObject extract(const QString &absPath, const Options &opts);

// ANTS-2219 — read_regions: batched multi-selector read. Resolves each
// `itemsValue[]` entry ({path, symbol|start_line/end_line|section,
// etag_match?}) under `rootCanonical` via PathValidation, runs extract(),
// reframes the path project-relative, and attaches a per-item etag (an item
// whose `etag_match` matches 304s to an {unchanged:true} stub). One shared
// `maxBytes` budget (<=0 → kDefaultBytesCap; clamped to ceiling) is consumed
// in item order. Returns {ok:true, results[], count, truncated?} or a refusal
// {ok:false, code, error}:
//   bad_args        — itemsValue is not an array, or is empty.
//   too_many_items  — more than kMaxBatchItems items.
// Per-item failures (bad/missing path, invalid selector) land in that item's
// result with ok:false; the batch envelope stays ok:true. Pure (Qt6::Core +
// PathValidation), so the handler in remotecontrol.cpp only resolves the root.
// ANTS-3589 — `defaultPath` is the top-level `path` fallback: any item that
// omits its own `path` reads from `defaultPath` instead (a per-item `path`
// still wins), so the common "N slices of ONE file" case can pass the filename
// once instead of repeating it on every item. Empty → items must each carry a
// `path` (prior behaviour). `redactSecrets` sets Options::redactSecrets on
// every item (ANTS-6642).
QJsonObject extractBatch(const QString &rootCanonical,
                         const QJsonValue &itemsValue, int maxBytes,
                         const QString &defaultPath = QString(),
                         bool redactSecrets = false);

// ANTS-4350 — rank a document's headings against a query slug that matched
// nothing, so a refusal carries near-misses instead of a dead end. Non-numeric
// word overlap is the primary key and a shared leading numeric token the
// tiebreak: a caller who half-remembers a title gets the WORDS right and the
// number wrong, while one working from a cross-reference ("commits.md § 1.1")
// gets the NUMBER right and the words wrong. A slug starting with the query
// ranks above both (ANTS-6211). Nothing scoring falls back to the supplied order. Capped at kMaxSectionCandidates so a large document does not pay a big refusal.
//
// ANTS-4556 — takes a plain slug list rather than parsed headings, because
// roadmap_log's `bad_section` ranks SECTION slugs it already holds and there
// is no document to re-scan. Second caller, so the shape is shared rather than
// copied.
QStringList rankSectionCandidates(const QString &wantSlug,
                                  const QStringList &slugs);

// ANTS-2222 — from a declaration on 1-based `startLine` of `lines` (a file's
// lines), the 1-based line of the brace that closes its body, or 0 when none
// balances. Skips braces in // and /* */ comments and "…"/'…' literals.
// ANTS-5787 — exported for function_sizes. When given, `maxDepth` receives
// the deepest nesting reached, the body's own braces counting 1, and
// `openLine` the line of the body's opening brace. ANTS-6783 — `Shell` reads
// `#` comments and shell quoting instead of C's.
enum class BraceLexis { CFamily, Shell };
int braceBalancedEndLine(const QStringList &lines, int startLine,
                         int *maxDepth = nullptr, int *openLine = nullptr,
                         BraceLexis lexis = BraceLexis::CFamily);

}  // namespace ReadRegion
