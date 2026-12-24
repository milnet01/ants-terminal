// ANTS-1436 — pagination + auto-truncate helper for the paged verbs
// (roadmap_query, changelog_query).
// Pure (Qt6::Core-only); lives in ants_core_lib. Stateless apart from the
// live offload threshold softCapBytes() reads (ANTS-5571) — args
// in, slice + envelope-augment hints out. See docs/specs/ANTS-1436-roadmap-query-pagination-auto-truncate.md.

#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

#include <functional>

namespace PaginationEngine {

// ANTS-3543 — optional row projector. Mutates a row array in place to its
// lean shape (same contract as rcProjectHeadlineOnly). Qt6::Core-only.
using RowProjector = std::function<void(QJsonArray &)>;

// Soft cap for the bullets[] subset emitted in one response. Set
// below the MCP client's 25k-token spill threshold so the wire
// envelope (bullets + wrapper fields + ANTS-1294 framing) fits
// comfortably under cap. Cold-eyes review 2026-05-16 H3 — measured
// against this repo's ROADMAP.md.
constexpr int kSoftCapBytes = 20480;

// Envelope wrapper overhead — ok/path/count/filter/section/format
// fields + the ANTS-1294 <ants_mcp_data> framing. bullets[] gets
// softCapBytes() minus this.
constexpr int kEnvelopeOverheadBytes = 512;

// ANTS-5571 — room left under the offload threshold for the envelope keys a
// verb adds around the page (etag, hints, pagination fields, the framing).
constexpr int kOffloadMarginBytes = 2048;

// The soft cap in force: kSoftCapBytes, lowered to the live offload
// threshold (mcp::offloadThresholdBytes) less kOffloadMarginBytes, so a page
// cut to this fits under the dispatch's offload gate with its envelope. A
// 16 KB threshold under a fixed 20 KB cap offloaded 16-20 KB pages. Reads the
// threshold on every call, so a Settings change applies to the next page.
int softCapBytes();

// ANTS-8011 — the page a caller gets that asked for `limit` rows and for no
// offload (offload:false): too big to stay inline by default, and still under
// the MCP client's 25k-token spill.
constexpr int kWidePageBytes = 65536;

// The page cap `args` asks for: kWidePageBytes with `limit` and offload:false,
// else softCapBytes().
int pageCapBytes(const QJsonObject &args);

// Hard clamps on caller-supplied args, per spec INV-8/INV-9.
constexpr int kMaxLimit = 500;
constexpr int kMinLimit = 1;

// Result of a pageBullets call.
struct PageResult {
    QJsonArray slice;        // bullets to emit in this response
    int        offset = 0;   // echoed-back offset (post-clamp)
    int        limit = 0;    // effective limit applied (post-clamp + auto-pick)
    int        total = 0;    // post-filter total before pagination
    bool       truncated = false;  // slice.size() < (total - offset)
    int        nextOffset = -1;    // valid iff truncated; else -1
    bool       downshifted = false;  // ANTS-3543 — rows projected to their
                                     // lean shape to fit more items in budget.
    int        capBytes = 0;         // the page cap in force
};

// Slice `filtered` per `offset` + `limit`. Either way the slice is cut to the
// byte budget, keeping at least one row: an explicit `limit` is a cap, not a
// promise (ANTS-5651); `limit <= 0` (sentinel meaning "caller omitted limit;
// auto-pick") takes the budget as the only cut. Returns a PageResult ready to
// fold into a roadmap_query or changelog_query envelope.
//
// Argument semantics:
// - `filtered`: post-status, post-rollup bullet array (caller has
//   already applied those passes).
// - `offset`: 0-based start index. Clamped to [0, filtered.size()].
//   Past-end is allowed; returns empty slice with offset == total.
// - `limit`: caller's explicit limit (clamped to [kMinLimit,
//   kMaxLimit]) when >= 1, as a cap: fewer rows come back when the byte
//   budget cuts first. Pass -1 to request auto-pick (caller omitted the
//   arg). 0 also takes the auto path, but callers should reject it
//   upstream with bad_args.
// - `downshift` (ANTS-3543): optional lean projector. When set AND the
//   auto path (limit <= 0) truncated the fat set, re-pages a lean copy of
//   the FULL `filtered` so a scanning caller keeps every row's identity
//   instead of losing the tail (PageResult.downshifted = true). Default {}
//   → byte-identical to pre-3543 behaviour. Never mutates `filtered`.
// - `capBytes`: the page cap, from pageCapBytes(). 0 means softCapBytes().
PageResult pageBullets(const QJsonArray &filtered,
                       int offset,
                       int limit,
                       const RowProjector &downshift = {},
                       int capBytes = 0);

// True when the caller-supplied (offset, limit) pair should produce
// pagination fields on the envelope. Reasoning: pre-1436 callers
// shouldn't see the new fields, so emission is opt-in. Pagination
// fields are emitted when:
//   - caller passed offset OR limit explicitly, OR
//   - server auto-truncated (filtered exceeded the soft cap).
// ANTS-7829 — why a page came back shorter than the caller's limit: the
// byte budget cut it. Empty when the limit (or the list's end) ended it.
QString shortPageReason(const PageResult &page);

bool shouldEmitPaginationFields(bool callerPassedOffset,
                                bool callerPassedLimit,
                                bool serverAutoTruncated);

}  // namespace PaginationEngine
