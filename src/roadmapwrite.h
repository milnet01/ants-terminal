// ANTS-3809 — the write half: mutate the store, render, then commit.
// Spec: docs/specs/ANTS-3809-roadmap-write-half.md
//
// ANTS-3793 moved the consumers' READS onto the store; their writes stayed on
// the markdown splice, so on a migrated project the read served the store, the
// write edited the file, and the next read served a store that never saw the
// edit. This is the other half: on a migrated project every `roadmap_log` op
// becomes mutate-the-store, render, commit, and no op grows a markdown writer
// of its own (INV-2).
//
// Qt6::Core + Qt6::Sql only, in ants_roadmapstore_lib beside roadmaprender.cpp,
// whose render() this drives. The callers are in ants_core_lib, which already
// has a PRIVATE edge here (ANTS-3793 § 4).

#pragma once

#include "roadmaprender.h"
#include "roadmapstore.h"

#include <QString>
#include <QStringList>
#include <cstdint>      // ANTS-5256 — LaymanGate's explicit base type
#include <functional>
#include <optional>

namespace RoadmapWrite {

// ANTS-4462 — the READ side of the drift measurement the write side already
// performs. Same numbers, same code path, no mutation and no transaction.
//
// Why this and not the `store_synced_at` column the item's notes specced first:
// the column was specced before the write half existed, and the write half
// showed that currency can be derived by COMPARING rather than by remembering.
// Three things settled it once both were on the table.
//
// Measured 2026-12-16: one dry-run render of this project's store (5,584 items,
// about 10 MB) costs ~235 ms warm. That is far too much PER QUERY — roadmap_query is
// the most-called verb in a session and its bullet cache runs a 100 ms TTL — so
// the notes were right to reject an always-on check. They are the same ~235 ms
// for a check a caller ASKS for, which a session does once at orientation, and
// that is the shape this serves.
//
// A version bump is a one-way door: RoadmapStore::open() refuses a store whose
// user_version exceeds the build's, so the first binary to upgrade the
// MACHINE-GLOBAL store locks every older build out of every project on it.
// A read-only comparison costs nothing to withdraw.
//
// And the comparison is strictly MORE correct. A stored stamp records what the
// store BELIEVES it last published, so an edit made after that stamp is
// invisible to it and it goes stale silently on any path that writes the file
// without updating the column. Rendering and comparing cannot be wrong about
// the file it just read.
struct Drift {
    int         total    = 0;   // lines on exactly one side, both directions
    int         restyled = 0;   // file lines the render would rewrite in place
    // ANTS-4695 — file lines differing from the render ONLY in terminal
    // punctuation. The author's words survive; their punctuation does not.
    // Kept apart from `restyled` so `lost == 0` keeps meaning "your text is
    // untouched" rather than "your text is untouched apart from its endings".
    int         repunctuated = 0;
    // ANTS-4965 — file lines differing from the render ONLY in whitespace:
    // indentation or column alignment. The words survive and the structure
    // they carried (a nested list, an aligned table) does not.
    int         restructured = 0;
    int         lost     = 0;   // file lines whose TEXT the render would drop
    QStringList lostText;       // a capped sample of those lines
    // ANTS-5350 — non-blank render lines with no file twin: what a render
    // would ADD (a generated-file banner the file never carried). It can never
    // destroy anything. Without it such a line counted in `total` and in no
    // kind, so a caller could not tell whether the render was safe. `total`
    // counts both sides, so a restyled line is one file line plus one render
    // line there and one `restyled` here.
    int         gained   = 0;
    // ANTS-5382 — a capped sample of differing lines as {file, render} pairs:
    // a twin pair for a restyle, an empty render side for lost text, an empty
    // file side for a gained line. `headerOnly` is true when everything from
    // the first `## ` heading on matches, so only the title, preamble or
    // banner differ.
    QList<std::pair<QString, QString>> sample;
    bool        headerOnly = false;
    // ANTS-5381 — which side moved since the last publish stamp, set only when
    // total > 0: "file", "store", "file_and_store", "renderer" (neither moved,
    // so the render did), or "unknown" (no stamp). The stamp adds no currency
    // claim of its own: drift is still found by comparing, as above, and the
    // stamp only says which side to blame.
    QString     cause;
};

// nullopt means the measurement could not be taken — the render failed or came
// back empty — and is NOT a clean bill of health. Callers must report it the
// way the write side reports `externalEditsChecked:false`: nobody looked.
std::optional<Drift> measureDrift(RoadmapStore &store, qint64 projectId,
                                  const QString &projectRoot,
                                  const QString &liveRoadmapPath);

// Every FAILING value below reaches an MCP envelope, so each names a `code`
// (docs/standards/mcp-error-codes.md): render_gate_unmet, render_would_drop,
// render_failed, store_failed, and the taxonomy's existing write_failed. A
// caller must be able to branch on `code` alone, and all five have genuinely
// different remedies — fill in the missing Layman lines, import what the store
// is missing, fix the store's contents, fix the store file, re-run the render.
enum class Result {
    Ok,
    GateUnmet,     // the render's INV-5 gate  → `render_gate_unmet`
    WouldDrop,     // ANTS-4141's divergence guard
                   //                          → `render_would_drop`
    RenderFailed,  // the render could not express the mutated store
                   //                          → `render_failed`
    StoreFailed,   // begin/commit/rollback, or the mutation itself, failed
                   //                          → `store_failed`
    PublishFailed, // committed, but the file write did not land
                   //                          → `write_failed` (existing)
};

// ANTS-5256 — TEST ONLY. Forces commitAndRender() to abort in the window after
// mutate() has run and before the store commits, so a case can assert that a
// completed mutation is rolled back and leaves store and file inert.
//
// Declared here rather than left to a business rule because that is what broke:
// roadmap_convert's INV-2 and INV-4 forced their failure with the render's
// Layman gate, and exempting convert from that gate would have turned both
// green by removing their trigger. A seam named for the WINDOW survives a rule
// change; one borrowed from a rule does not.
//
// Idempotent, process-wide, and never set in production. Clear it in the same
// case that sets it — a leaked `true` refuses every subsequent write.
void setForcePostMutateFailForTest(bool on);

// ANTS-5286 — TEST ONLY. Drops every line containing `needle` from the
// AfterMutation image before it is measured, standing in for a convert that
// loses text: none of the fixtures tried makes the real one lose any. An empty
// needle clears it. Clear it in the same case that sets it.
void setDropFromPostImageForTest(const QString &needle);

// ANTS-6729 — TEST ONLY. Runs just before commitAndRender() opens its write
// transaction: the window in which another session's write can land between a
// verb's read of an item and its own write. An empty function clears it. Clear
// it in the same case that sets it.
void setBeforeBeginHookForTest(std::function<void()> hook);

// ANTS-6916 — TEST ONLY. Runs after commitAndRender() commits and before it
// publishes: the window in which another session's commit makes the dry
// render's text stale. An empty function clears it. Clear it in the same case
// that sets it.
void setBeforePublishHookForTest(std::function<void()> hook);

// ANTS-5256 — whether the render's INV-5 Layman gate REFUSES this write or
// merely reports on it. Named rather than a trailing bool, because the call
// site is where the exemption has to be legible: `LaymanGate::Exempt` at the
// one caller that passes it says what is happening, where `true` would not.
//
// Exempt is op:"convert"'s and nothing else's; RoadmapRender::Options
// ::laymanGateAdvisory carries the full reasoning. The offenders still come
// back, in Outcome::laymanMissing.
enum class LaymanGate : std::uint8_t {
    Enforce,   // the default — the write authors or edits, so INV-5 applies
    Exempt,    // a migration, which authors nothing and cannot satisfy INV-5
};

// ANTS-5286 — which render the file is compared against to count lost text.
// BeforeMutation is every ordinary write's: the store as it stood, so the
// count is what arrived from outside. AfterMutation is op:"convert"'s: a
// convert re-imports the file, so a hand-written line in it survives, and the
// honest question is whether the file's text is in the render that replaces
// it. Measuring that one before the re-import refuses on text that survives.
enum class DriftBasis : std::uint8_t {
    BeforeMutation,
    AfterMutation,
};

// begin → mutate → dry render → commit → publish.
//
// One function, because the ordering is INV-1 and each call site would
// get a chance to write it differently. And the ordering is not the obvious
// one: RoadmapRender::render() writes and commits its files itself, so a
// sequence that rendered before committing the store would leave the FILE ahead
// of the store when the store commit then failed — the wrong direction, because
// roadmap-data-model.md INV-3 makes the store primary. Options::dryRun is what
// makes the right sequence expressible: validate with a dry render, commit the
// store, publish. ANTS-6916 — the publish writes the dry render's text, and
// renders again only if something wrote to the store after it.
//
// ANTS-4141 adds one step between the dry render and the commit: the
// DIVERGENCE GUARD. The sequence above assumes the store is a superset of the
// file, and nothing checked it. When it is false the render is not reformatting
// the file, it is replacing it with a different document — a bullet the store
// has never imported is simply absent from the render's output, and the publish
// deletes it with no trace. Measured under ANTS-4065 D3: a hand-filed bullet
// was gone one `annotate` later. So the dry render's id set is compared against
// the ids the files it would rewrite hold TODAY, and a render that would drop
// any refuses instead of publishing. It fails safe, needs no new data, and sits
// at the one seam every op shares.
//
// Its two declared limits. Only files the render would REWRITE are read, ids
// compared as a union across them, so an item MOVED between the live file and
// an archive is not a drop. And a bullet carrying no id of its own cannot be
// compared — the guard's subject is the id-bearing hand edit, which is what the
// ~200-id divergence is made of.
//
// `mutate` performs the op's store writes and returns false on failure (setting
// *error). It is a callback rather than a shape this header enumerates because
// the ops have nothing in common but the transaction around them.
//
// Under `dryRun` the sequence stops after the dry render and rolls back — so a
// caller's `dry_run:true` commits nothing on EITHER path, which is what it
// already means on the markdown path (INV-7).
//
// `liveRoadmapPath` is resolved by the CALLER, from the same .ants/project.json
// `roadmap` override its markdown path already reads. RoadmapRender::Options
// requires it for the reason its own comment gives: this library does not link
// projectsettings.cpp and cannot read that file. Passed through; nothing is
// resolved here.
//
// `outcome` receives the render's own Outcome — the LAST render that ran, so
// the dry one under `dryRun` and the publishing one otherwise. It is the whole
// render result and not a bare gateFailures list because three separate
// obligations need the rest of it: GateUnmet's envelope needs `gateFailures`,
// `dry_run`'s preview envelope needs `filesWritten` / `itemsRendered` (the
// markdown path returns a would-be result today and this must not regress —
// INV-7), and PublishFailed's message needs `committed` + `filesWritten` to
// tell a total failure from ANTS-3758 § 2.7's partial commit. Left untouched
// when no render ran.
//
// The one window is PublishFailed: the store is committed and the file write
// did not land, so the store is ahead of the file. That is deliberate rather
// than a gap — the store is primary, a stale-behind file is what ANTS-3794's
// health check is for and what re-running the render fixes, whereas rolling the
// store back to match a file that may itself be half-written (ANTS-3758 § 2.7's
// partial commit) would discard the user's edit to match an artefact.
Result commitAndRender(RoadmapStore &store, qint64 projectId,
                       const QString &projectRoot,
                       const QString &liveRoadmapPath, bool dryRun,
                       const std::function<bool(QString *)> &mutate,
                       RoadmapRender::Outcome *outcome,
                       QString *error = nullptr,
                       LaymanGate gate = LaymanGate::Enforce,
                       DriftBasis basis = DriftBasis::BeforeMutation);

} // namespace RoadmapWrite
