// RoadmapFoldIn — atomic ROADMAP.md fold-in helper for ANTS-1111 (and
// ANTS-1112 / 1113 reuse). Qt::Core only, no widgets.
//
// Three operations; the two writers are atomic and advisory-locked:
//
//   allocateIds(projectPath, n)
//       Grab N consecutive IDs from `<projectPath>/.roadmap-counter`
//       under ::flock(LOCK_EX|LOCK_NB) — adopts the same advisory-
//       lock pattern as ConfigWriteLock in configbackup.h.
//       Atomic via QSaveFile — even a kill-9 between read and write
//       leaves the counter file intact.
//
//   insertBlock(projectPath, releaseBlockHeading, block)
//       Insert `block` (a fully-formed `### …` fold-in subsection per
//       roadmap-format.md § 3.8) into the project's roadmap (its
//       .ants/project.json `roadmap` override, else ROADMAP.md) on the
//       line immediately following the line whose text exactly equals
//       `releaseBlockHeading`. Returns false if the heading isn't
//       found OR any IO fails. The file's existing permissions are
//       preserved (typically 0644 — it's a checked-in source file).
//
//   findActiveReleaseHeading(projectPath)
//       Locate roadmap-format.md § 3.5.4's active release block in
//       the project's roadmap, as above (ANTS-6353): the lowest version `##`
//       holding a workable 📋/🚧 item whose heading does not read
//       shipped, released or archived; else the lowest unfinished one;
//       then the same over `## P<NN>` blocks. Empty string if none
//       qualifies. Returns the FULL heading
//       line so the caller can pass it directly to insertBlock.

#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <QHash>
#include <QSet>

namespace RoadmapFoldIn {

// Allocate `n` consecutive IDs from <projectPath>/.roadmap-counter.
// Returns the list of allocated integers (e.g. {1257, 1258, 1259})
// on success; empty list on flock failure (5 s budget) or any IO
// error. ANTS-1490: if flock returns ENOLCK / EBADF / EINVAL (typical
// on networked or some FUSE filesystems), falls back to O_CREAT|O_EXCL
// rename-based locking on a `.roadmap-counter.lock` sibling.
// ANTS-5102 — how long to wait for the counter lock. Standard is 5 s.
// Interactive is about 1 s, for a caller on the GUI thread; `busy` (when
// given) then says the lock was held by another writer, so the caller can
// say "roadmap busy, try again" rather than freeze or blame the counter.
enum class LockWait { Standard, Interactive };

QList<int> allocateIds(const QString &projectPath, int n,
                       LockWait wait = LockWait::Standard,
                       bool *busy = nullptr);

// ANTS-2227 — non-mutating peek of the next N ids allocateIds WOULD return,
// WITHOUT bumping .roadmap-counter. For fold-in dry_run previews: same id math
// as allocateIds (current+1 … current+N) via inspectCounter, and an empty list
// on any counter error — so a caller reuses its allocateIds "counter_failed"
// refusal path verbatim (`dryRun ? peekIds : allocateIds`).
QList<int> peekIds(const QString &projectPath, int n);

// ANTS-1490 — counter-file path resolver, exposed so callers can
// include it in their error envelopes when allocateIds returns empty.
// Returns the absolute path (canonicalised projectPath +
// "/.roadmap-counter"); empty when projectPath fails to canonicalise.
QString counterFilePath(const QString &projectPath);

// ANTS-7400 — `dir`/.roadmap-counter, unresolved: the one place the file's
// name is joined to a directory. counterFilePath() is the canonical form.
QString counterPathIn(const QString &dir);

// ANTS-4631 — the highest `prefix`-NNNN id that `text` DECLARES: the max
// over top-level list items outside a fenced block; a fence opened in an
// item's body ends with that item (ANTS-7265). Ids elsewhere are mentions,
// not allocations.
//
// The distinction is not pedantry. A roadmap that documents its own id
// format writes id-shaped sample text — in prose, in an indented example,
// in a fence — and a raw `\bPFX-NNNN\b` scan of the bytes cannot tell that
// from a live bullet. Measured here 2026-08-24: one deliberately-absurd
// `ANTS-9999` in a body pinned `file_ahead_of_store` true for a store that
// was exactly in sync — disabling the one indicator that would reveal a
// REAL divergence — and then the allocator, which floors to this value,
// issued 10000 for the next item and burned ~5,370 ids.
//
// Shared rather than inlined at each scan site: corpusHighWater() feeds
// allocation and roadmap_query's backend witness reports the same number,
// and a rule stated twice is two rules that will disagree.
qint64 maxDeclaredId(const QString &text, const QString &prefix);

// ANTS-3450 — the project's true ID high-water mark, derived from the
// committed roadmap corpus rather than the `.roadmap-counter` cache.
// Scans, for `prefix`-NNNN ids, the three committed files that between
// them retain every allocated id even after bullets migrate out of
// ROADMAP.md:
//   • ROADMAP.md          — live bullets (or the `roadmap` override)
//   • CHANGELOG.md        — shipped items folded out of the roadmap
//   • docs/roadmap/*.md   — whole minors rotated out (roadmap_log rotate_minor)
// This lets `.roadmap-counter` be a pure, untracked local cache:
// allocation floors to this value, so a stale/absent/wiped counter can
// never reissue a live id. When `prefix` is empty the project's dominant
// counter-style prefix is sniffed from the project's roadmap; returns 0 when nothing
// matches (a truly greenfield roadmap). projectPath is canonicalised;
// missing corpus files are skipped. Read-only.
//
// ANTS-5087 — `usedPrefix`, when given, receives the prefix this scan actually
// keyed on, sniffed or passed. allocateIds needs the SAME prefix for its second
// floor (the store's), and without this it would re-read and re-sniff a file
// this call has already read.
qint64 corpusHighWater(const QString &projectPath,
                       const QString &prefix = {},
                       QString *usedPrefix = nullptr);

// ANTS-4387 — which of `wanted` appear in a ROTATED archive under
// <projectPath>/docs/roadmap/, mapped id → the archive's project-relative
// path. Reading only the current ROADMAP.md is by design (roadmap-format.md
// § 3.9, "Archives are dialog-only"); the defect was the ENVELOPE, not the
// scope — an archived id came back beside a genuinely unknown one with
// nothing to tell them apart, and the caller most likely to hit it is the one
// checking ids that are by definition OLD (a release check, a changelog
// audit). "Missing" then reads as "stop", and the fix a session reaches for
// under release pressure is to weaken the check, which discards the true
// findings with it.
//
// Only the § 3.9 name shapes are enumerated (<MAJOR>.<MINOR>.md and
// P<N>[.<sub>].md), so an
// unrelated .md dropped in that directory cannot resolve an id. Returns empty
// when `wanted` is empty or the directory is absent — callers gate on the
// missing set, so an absent archive costs nothing.
QHash<QString, QString> archivedIds(const QString &projectPath,
                                    const QSet<QString> &wanted);

// ANTS-3473 — the project's dominant counter-style ID prefix, sniffed
// from the project's roadmap, as insertBlock resolves it (the most frequent `[PREFIX-NNNN]`
// bracketed token, e.g. "FIBR" for a finbreak roadmap; dominance-by-count
// shrugs off strays like "[UTF-8]"). The fold-in ID renderers use this so
// a fold-in into a non-Ants project stamps that project's prefix instead
// of a hardcoded "ANTS". Returns `fallback` when the roadmap is
// absent/unreadable or carries no counter-style id. Read-only.
QString sniffIdPrefix(const QString &projectPath,
                      const QString &fallback = QStringLiteral("ANTS"));

// ANTS-3480 — canonical fold-in ID renderer. Zero-pads the numeric suffix
// to a minimum of 4 digits, exactly matching roadmap_log op:append's render
// (remotecontrol_roadmap_log.cpp cmdRoadmapLogAppend: `.arg(n, 4, 10, QLatin1Char('0'))`),
// so a fold-in bullet's `[PREFIX-NNNN]` token is byte-identical in width to
// every hand- and append-written bullet and therefore sorts / regex-matches
// (`/PREFIX-\d{4}/`) the same. Used by all three fold-in block renderers AND
// their `allocated_ids` echo, so the id a caller reads back equals the id
// written into the block. A suffix already ≥4 digits is emitted verbatim.
QString renderId(const QString &prefix, int n);

// ANTS-6822 — the skeleton every fold-in bullet shares, so a format change
// is made once: `- 📋 [ID] <headline>`, the tool's own body lines (each
// indented two spaces), then `Kind:`, `Source:` and, when set, `Lanes:`.
struct FoldInBullet {
    QString     headline{};  // after "[ID] ", markdown already applied
    QStringList body{};
    QString     kind{};
    QString     source{};
    QString     lanes{};     // empty omits the line
};
QString renderFoldInBullet(const QString &idPrefix, int id,
                           const FoldInBullet &bullet);

// ANTS-2003 / ANTS-6982 — finding text interpolated into roadmap markdown:
// backslash-escape the inline actives so it cannot break the bold or the
// [ID] link, and turn a line break into a space so it cannot start a line.
QString escapeMdInline(const QString &s);
// ANTS-7414 — text for inside a `code span`: a backtick cannot be escaped
// there, so it becomes an apostrophe; a line break becomes a space.
QString mdCodeSpanText(QString s);

// A bullet's `Lanes:` owner read off this repository's layout: src/<dir>,
// or a top-level src/ file's stem, then tests, docs, packaging; anything
// else is `misc`. Another project's paths mostly land in `misc`.
QString laneFromPath(const QString &path);

// ANTS-3498 — validate a caller-supplied `id_prefix` override against the
// canonical prefix grammar (ANTS-3492): 1-16 chars of [A-Za-z0-9_-] that
// contain at least one ASCII letter (so `3D_E` is accepted but a letter-free
// `2026` is rejected). Single sources the shape shared by roadmap_log
// op:append and the three fold-in verbs (test_audit / cold_eyes /
// indie_review), so the digit-led-prefix rule can never drift between them.
// An empty string is NOT valid here — callers treat empty as "no override,
// fall back to sniffIdPrefix" and never pass it in for validation.
bool isValidIdPrefix(const QString &prefix);

// ANTS-1618 — post-failure inspection helper. allocateIds returns an
// empty QList on every failure mode (flock contention, corrupt int,
// permission, symlink-escape, ids past INT_MAX); callers want a
// state-specific message.
// Call this AFTER a failed allocate (the lock is already released).
// Read-only; opens the counter file unlocked for inspection.
enum class CounterState {
    Ok,                // file contains a valid integer
    EmptyOrAbsent,     // file doesn't exist OR is empty/whitespace
                       // (NOTE: allocateIds now auto-inits this case)
    Corrupt,           // non-integer content
    PermissionDenied,  // cannot open for read
    PathRefused,       // counterStaysInProject() guard failed
    IdsExhausted,      // ANTS-7026: `n` more ids would pass INT_MAX
    StoreUnreadable,   // ANTS-5868: the roadmap store's id floor cannot be read
};

struct CounterInspection {
    CounterState state = CounterState::Ok;
    QString      preview;  // first ~80 bytes when state==Corrupt
    int          value = 0; // parsed integer when state==Ok
};

// `n` > 0 also checks allocateIds' INT_MAX refusal for `n` ids, against the
// same floor, and reports IdsExhausted when it would trip.
CounterInspection inspectCounter(const QString &projectPath, int n = 0);

// Atomic insert per the doc-comment above. Returns true on success,
// false on heading-not-found or IO error. `wait` and `busy` as allocateIds.
// ANTS-5229 — on a project the store serves, the block goes in as store rows and
// the file is re-rendered: tests/features/roadmap_fold_in_store/spec.md.
bool insertBlock(const QString &projectPath,
                 const QString &releaseBlockHeading,
                 const QString &block,
                 LockWait wait = LockWait::Standard,
                 bool *busy = nullptr);

// Active-release heading lookup per the doc-comment above. Empty
// string when no recognisable release block exists.
QString findActiveReleaseHeading(const QString &projectPath);

// ANTS-6482 — test seams for the stale rename-lock steal.
namespace testing {
// Called between the lock's age check and its rename; null in production.
extern void (*beforeStaleLockRename)(const QString &lockPath);
// True when the lock at `lockPath` was abandoned and has been removed.
bool stealStaleRenameLock(const QString &lockPath);
// ANTS-7025 — true makes a store fold-in's allocation-floor read report a
// failure; false in production.
extern bool forceStoreFloorFail;
}  // namespace testing

} // namespace RoadmapFoldIn
