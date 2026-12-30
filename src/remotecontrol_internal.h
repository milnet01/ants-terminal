// ANTS-3833 — the helpers more than one remotecontrol translation unit uses,
// in `namespace rcdetail`. The linker is the arbiter of the list (INV-7). How
// the split was derived: docs/specs/ANTS-3833-remotecontrol-decomposition.md.
//
// TWO RULES THIS HEADER EXISTS TO HOLD.
//
//  1. A definition stays in a .cpp. The exceptions are the structs (used by
//     value across TUs), the `kPlanApplyKey` constant and the inline helpers
//     `rlErr` and `rcPutScrubbed`. The test tree scrapes the
//     remotecontrol sources for helper text, and anything whose
//     text leaves those files disappears from every such assertion silently.
//
//  2. A constant is declared `extern const`, never bare `const`. A
//     namespace-scope const has INTERNAL linkage, so a bare declaration gives
//     every TU its own private copy and still links clean — INV-7's linker
//     check is blind to it. The definitions keep their `constexpr` spelling
//     in the .cpp: an extern declaration seen first gives them external
//     linkage without touching a byte of the definition, which is what keeps
//     the three tests that pin `constexpr int kWorkspaceSearch…` green.
//
// INV-5: included ONLY by the files listed in ANTS_RC_SOURCES.

#pragma once
#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <initializer_list>
#include <optional>

#include "coldeyesengine.h"
#include "indiereviewengine.h"
#include "mcprefusal.h"
#include "pathvalidation.h"
#include "roadmapparse.h"
#include "rootprovider.h"
#include "roadmapindex.h"
// ANTS-3833 commit 1b — the promoted roadmap helpers below take nested types
// (RoadmapWrite::Result, RoadmapRender::Outcome, RoadmapStore::ItemWrite,
// RoadmapParse::BulletRecord), and a nested type cannot be forward-declared
// without its enclosing definition. remotecontrol.cpp already included all
// four, so TU 1 pays nothing new; the other TUs pay for the shared header.
#include "roadmaprender.h"
#include "roadmapsource.h"
#include "roadmapstore.h"
#include "roadmapwrite.h"

class MainWindow;
namespace rcdetail {
// ---- types (definitions forced here: used by value across TUs) ----
// ANTS-1428 Tier 2 — GFM-format bullet walker for the flip locator.
// Single forward pass over the file, fence-tracked, recording each
// top-level `- [ ]` / `- [x]` bullet with the data the locator and
// the surgery step need:
//   - firstLine: 0-based index of the checkbox line (where the
//     status token lives).
//   - headlineLine: 0-based index of the last line of the bullet's
//     headline content (where an anchor would be appended). Equal to
//     firstLine for a single-line bullet; later for a multi-line
//     bullet whose headline spans continuation lines before any
//     metadata key (Lanes: / Kind: / Source: / Layman:) or blank.
//   - status / headline / boldId / anchor extracted per the same
//     rules as roadmapparse.cpp's GFM branch.
//   - insideFenced: true iff the checkbox line was reached while
//     inside an open ```...``` block — surfaces the
//     anchor_unsafe_context refusal.
//   - fenceOpenLine: 0-based index of the line that opened that fence,
//     -1 when not fenced. ANTS-3640 — the refusal reports it, because
//     the opener is the line the caller has to repair.
struct GfmBullet {
    int     firstLine     = -1;
    int     headlineLine  = -1;
    QString boldId;
    QString anchor;
    QString status;        // a glyph from RoadmapParse::kStatuses
    QString headline;      // first non-empty line text (post-strip)
    bool    insideFenced   = false;
    int     fenceOpenLine  = -1;
};

// ANTS-1441 — an ants-v1 native bullet for op:"flip". No anchor is injected
// and no counter is consumed. Accepted lines, <emoji> being a status glyph
// from RoadmapParse::kStatuses:
//   `- <emoji> [PREFIX-NNNN] <headline>`   (also a dash-less `[Cl9]`)
//   `- <emoji> **BOLD-ID** <headline>`
//   `- <emoji> <headline>`                 (no id; `id` stays empty)
struct AntsV1Bullet {
    int     firstLine    = -1;
    QString id;            // e.g. "ANTS-1394"
    QString status;        // a glyph from RoadmapParse::kStatuses
    QString headline;      // post-strip; "**" wrappers removed
    bool    insideFenced   = false;
    int     fenceOpenLine  = -1;   // ANTS-3640 — see GfmBullet
};

struct VerifyGitSnapshot {
    bool    valid = false;
    QString head;            // 40-hex commit SHA
    QString statusSha;       // SHA256-hex16 of `git status --porcelain=v1 -z`
    // ANTS-3373 — repo-relative source files newly added in the working
    // tree (index-add `A` or untracked `??`), parsed out of the same
    // porcelain output. Feeds VerifyEngine::findUnreferencedSources.
    QStringList addedSources;
};

// ---- constants (definitions stay in the .cpp; see rule 2 above) ----
extern const int kRoadmapQueryBodyCap;
extern const int kRoadmapQueryBodyStoreCap;
extern const int kRoadmapQueryBodyCacheCap;    // ANTS-4630 — cache keeps bodies whole
extern const int kRoadmapQueryBodySingleIdCap; // ANTS-4630 — single-id emission ceiling
const QRegularExpression &kIdPrefixShape();
// ANTS-6875 — the bad_args refusal for a prefix argument (`label`: id_prefix
// or prefix_hint) that fails kIdPrefixShape; nothing for an empty or valid one.
std::optional<QJsonDocument> rlValidateIdPrefix(const QString &arg,
                                                const QString &label);
extern const int kRcMaxNoteChars;
extern const int kRcMaxSetBodyChars;           // ANTS-4841 — set_body's new_text
extern const int kWorkspaceSearchHardKillMs;
extern const int kWorkspaceSearchMinBudgetMs;
extern const int kWorkspaceSearchMaxBudgetMs;
extern const int kWorkspaceSearchKillGraceMs;
extern const int kWorkspaceSearchMaxResultsCap;
// ANTS-7355 — Config().claudeMcpRedactSecrets(), re-read only when config.json
// changes.
bool rcRedactSecrets();
extern const int kCoChangeMaxMatchColumns;
extern const int kWorkspaceSearchThreads;
extern const int kWorkspaceSearchStderrCapBytes;
extern const int kWorkspaceSearchGlobBytesCap;
extern const int kDefaultMaxMatchBytes;
using PathValidation::kFeedbackSuffix;

// ---- file-scope statics promoted by the cut (ANTS-3833 § 2.5 commit 1b) ----
//
// A declaration is here because another TU uses it. A file-scope `static` has
// internal linkage: invisible while the implementation was one translation
// unit, an undefined reference once it is several. The definitions keep every
// byte except the `static` keyword, which becomes an `rcdetail::` qualification.
extern bool g_forceCounterCommitFail;

QString rlCanonicalToStatus(const QString &toStatus);
QJsonDocument cmdRoadmapLogPassAppend(const QJsonObject &req, const QString &roadmapPath, const QString &markdown);
QJsonDocument cmdRoadmapLogPassAppendBatch(const QJsonObject &req, const QString &roadmapPath, const QString &markdown);
QJsonDocument cmdRoadmapLogPassFlip(const QJsonObject &req, const QString &roadmapPath, const QString &markdown);
// ANTS-4470 — `annotateMode` omits the status flip, leaving the per-locator
// note as the whole operation (op:"annotate_batch").
QJsonDocument cmdRoadmapLogPassFlipBatch(const QJsonObject &req, const QString &roadmapPath, const QString &markdown, bool annotateMode = false);
// ANTS-5334 — the refusal for a write op with no store route on a
// store-served pass-headings project. op:flip and op:annotate have one; the
// pass file writers above must not run there, or they write behind the store.
QJsonDocument rcPassStoreWriteUnsupported(const QString &op);
// ANTS-5641 — op:append (batch=false) / op:append_batch (batch=true) through
// the store on a store-served pass-headings project.
QJsonDocument rlPassStoreAppend(const QJsonObject &req, bool batch,
                                RoadmapStore &store, qint64 projectId,
                                const QString &callerCanonical,
                                const QString &roadmapPath,
                                const QString &markdown);
bool rcRoadmapIdLess(const QString &a, const QString &b);
// The git directory a `.git` path names: the path itself for a directory; for
// a worktree's or submodule's `.git` FILE, its `gitdir:` line, resolved against
// the file's own directory. Empty when the file holds no gitdir.
QString rcGitDirOf(const QString &dotGit);
QString rcExtractGateNote(const QString &body);
bool rcRoadmapSourceRefused(QJsonObject &out, RoadmapSource::ReadError why, const QString &err);
// ANTS-4593 — `previewOwnIds` names the rows THIS call would create and then
// roll back (a dry run's candidate ids). On the GateUnmet arm they are split
// out of `gate_failures` into `request_gate_failures`, because the two need
// different actions: fix the call, versus go and repair the roadmap. Empty for
// every real write, where the row is real and belongs in gate_failures.
bool rcRoadmapWriteRefused(QJsonObject &out, RoadmapWrite::Result r, const QString &err, const RoadmapRender::Outcome &outcome, const QStringList &previewOwnIds = QStringList());
// ANTS-5566 — writes an all-refused batch's `skipped` and `skipped_count`.
// When every row is the same apart from the fields echoing the caller's input
// (index, id, heading), `skipped` keeps the first row only and
// `skipped_uniform` is true: one argument mistake echoed per entry measured
// 25 KB over 164 rows, and the copies say nothing the count does not. Rows
// that differ in anything else, an error naming its id included, are all kept.
void rcSetAllRefusedSkipped(QJsonObject &out, const QJsonArray &skipped);
// ANTS-5161 — the store-only ops' refusal when the shared prologue found no
// store-served project. It asks the store which case it is: a registered
// project in a dialect the store does not serve gets `unsupported_format`
// naming that dialect and the served ones; a missing row gets
// `project_not_registered` and `noRowAdvice`. `opLead` opens the message.
QJsonObject rlNotStoreServedRefusal(QJsonObject env, RoadmapStore *store,
                                    const QString &root, const QString &roadmapPath,
                                    const QString &opLead, const QString &noRowAdvice);
// ANTS-4463 — the dry-run field policy, in ONE place because nine sites emit
// these fields and nine copies of a rule is nine chances to miss one.
//
// A dry run writes nothing, and the envelope said `files_written:[...]` and
// `note_appended:true` anyway — field names whose tense IS the assertion. The
// only signal that nothing happened was the `dry_run` flag beside them, so a
// caller branching on `files_written` (the obvious field) read a preview as a
// completed write. Reported by LocalWebServerManager, who verified three ways
// that nothing was written.
//
// On a dry run the past-tense names are ABSENT — their reporter's argument,
// that an absent field cannot be misread while a renamed one still has to be
// noticed — and the same information is carried under `would_write`, matching
// what changelog_log's dry_run already documents for `bytes`. Callers get both
// properties: the misleading name is gone, and the useful value is kept.
// ANTS-5399 — `semanticWrite` false on op:"render" and op:"convert", which
// ARE the re-layout, so the hint pointing at render is not emitted there.
// Call it once per real write: it also records the text that write discarded,
// so a second call for the same write reports `discard_repeated` (ANTS-5369).
void rcRoadmapWriteFields(QJsonObject &out, const RoadmapRender::Outcome &outcome, bool dryRun,
                          bool semanticWrite = true);
// ANTS-4141 part 2 / ANTS-4635 — refresh the derived `.roadmap-counter` cache
// after a STORE allocation, and report the move.
//
// Shared because it was inline in op:append and absent from op:append_batch, so
// a batch left the cache stale until some later single append's scan repaired
// it. Games_Hub measured three batches allocating GHUB-0113..0118 with the
// counter still reading 110. Nothing was lost — the scan is a real safety net —
// but anything that READS the counter to predict the next id (a script, a hook,
// a fresh clone, an un-migrated sibling) got a wrong answer that looked right,
// and two concurrent sessions would both start from the stale value.
//
// BEST EFFORT, deliberately: the item is committed and the files rendered by
// the time this runs, so there is nothing to roll back, and failing a completed
// write because a CACHE could not be refreshed would turn a success into an
// error. The markdown path treats the same failure as fatal because there the
// counter IS the allocation source and the write can still be undone.
//
// Only when the file already exists — a project with no counter has nothing
// drifting, and creating one here would hand a stable-id or counter-less
// project a file it never had. Upward only, as raiseIdHighWater() is.
//
// The caller owns the !dryRun / !useStablePrefix guards: those are about the
// caller's mode, not about the cache.
void rcRoadmapReconcileCounterCache(QJsonObject &env, const QString &counterPath, qint64 allocated);
// ANTS-3822 § 2.3.1 — one operation's history state, created at the top of
// mutate() and threaded through everything that writes an item column.
//
// It exists because the six rows of § 2.1's worked example (a body plus five
// re-derived trailer columns) are written from TWO places: the handler sets
// status/body directly, and rlDeriveTrailerColumns() below sets the rest. That
// helper is shared by three call sites and had no way to receive the stamp, so
// without a carrier the trailer rows either go unwritten — one row for an
// amend_body, when § 2.1 requires six — or land under a SECOND stamp, splitting
// one write into two revisions and breaking the last-touch reader ANTS-3822
// exists to unblock.
//
// Rows are COLLECTED and flushed once, never written as they are recorded.
// § 2.3: the store's cap predicate is per row, so writing eagerly lets a long
// old_value be refused while a shorter later row for the same item still fits,
// leaving a revision holding some of its fields and claiming all of them.
struct HistoryContext {
    struct Row {
        qint64  itemPk = 0;
        QString field;
        // Null (not empty) where the column held or holds nothing: appendHistory()
        // binds a null QVariant on isNull(), and ANTS-3761's column diff reads
        // '' and NULL as different values.
        QString oldValue, newValue;
    };

    QString        changedAt;      // § 2.5 — one stamp for the whole op
    QVector<Row>   pending;
    int            skippedRows = 0;   // what history_note reports

    void record(qint64 itemPk, const QString &field,
                const QString &oldValue, const QString &newValue) {
        pending.push_back({itemPk, field, oldValue, newValue});
    }
    // ANTS-4503 — UTF-8 bytes, the unit historyBytes() and the cap both use.
    qint64 pendingBytes() const {
        qint64 n = 0;
        for (const Row &r : pending)
            n += r.field.toUtf8().size() + r.oldValue.toUtf8().size()
                 + r.newValue.toUtf8().size();
        return n;
    }
};

// ANTS-3822 § 2.5 — one operation's changed_at, in the shape the history DDL's
// CHECK ... GLOB pins (YYYY-MM-DDThh:mm:ssZ). Deliberately the SAME expression
// the migration's stamp uses (remotecontrol_roadmap_migrate.cpp), so the two
// producers of history rows cannot format one column two ways; verified against
// the GLOB rather than assumed.
QString rlHistoryStamp();

// ANTS-4620 § the TU-5 split — the three date stamps, promoted because the cut
// put their callers on both sides of the seam. Their reasoning, and why they
// live in the callers rather than in RoadmapStore::setItemField(), stays with
// the definitions in remotecontrol_roadmap_log.cpp. Spec:
// docs/specs/ANTS-4501-roadmap-report.md § 2.2.
QString rlStampToday();
bool rlStampModified(RoadmapStore &store, qint64 itemPk, QString *err);
// ANTS-5380 / ANTS-6828 — `before_id` files items directly before a named item.
// rlFindItemPlace() resolves it; nullopt with *err empty means no such item.
// rlOpenGapBefore() shifts the section's elements from that item onward by
// `count` and returns the freed position, or -1 with *err set.
struct ItemPlace { qint64 pk = 0; qint64 sectionId = 0; };
std::optional<ItemPlace> rlFindItemPlace(RoadmapStore &store, qint64 projectId,
                                         const QString &id, QString *err);
int rlOpenGapBefore(RoadmapStore &store, qint64 sectionId, qint64 itemPk,
                    int count, QString *err);
// ANTS-6828 — the refusal for `before_id` on a roadmap the store does not
// serve, or one of pass headings: neither files an item by position.
QJsonDocument rlBeforeIdNeedsStore();
// ANTS-6729 — called first inside a mutate step: true when the item's body,
// status and headline still match `before`, the read taken before the write
// transaction.
// Otherwise another session wrote it in between, and this sets *err and
// *code = "item_changed" so the caller refuses rather than overwrites.
bool rlItemUnchanged(RoadmapStore &store, qint64 itemPk,
                     const RoadmapStore::ItemWrite &before, QString *err,
                     QString *code);
bool rlStampShipped(RoadmapStore &store, qint64 itemPk, const QString &oldStatus,
                    const QString &newStatus, QString *err);

// ANTS-4079 § 2.3 — what an item's links say about flipping it to `toWord`.
// `openParts` ({id, status}) lists the splits-from parts not shipped or
// dropped, filled only for a flip to shipped: that refuses open_parts.
// `openBlockers` lists the blocked-by targets not shipped or dropped, filled
// for a flip to in-progress or shipped: that only warns. `pending` maps an item
// pk to the status this same op gives it, so a part shipping in the same batch
// counts as shipped. nullopt on a store error.
struct RlFlipLinks {
    QJsonArray openParts;
    QStringList openBlockers;
    QSet<qint64> pendingRead;   // far ends whose status came from `pending`
};
// ANTS-7351 — each live item's id and stored headline, for the duplicate
// checks; archive sections left out. nullopt on a store error.
std::optional<QVector<RoadmapParse::BulletRecord>>
rlStoreHeadlineRecords(const RoadmapStore &store, qint64 projectId);
std::optional<RlFlipLinks> rlFlipLinks(RoadmapStore &store, qint64 itemPk,
                                       const QString &toWord,
                                       const QHash<qint64, QString> &pending,
                                       QString *err);

// ANTS-3822 § 2.3 — write the op's collected rows, or none of them.
//
// Asks historyWouldExceedCap() ONCE for the whole batch. Over the cap: writes
// nothing, sets hist.skippedRows, and returns TRUE — the item write stands and
// the op reports success with a history_note, because an audit trail that takes
// the roadmap down with it is the opposite of an audit trail.
//
// Returns FALSE only on a failure that is NOT the cap (a constraint violation, a
// closed database), which aborts the op. Both branches are required: swallowing
// the second is the silently-dropped revision INV-14 forbids, and refusing on
// the first turns a full table into a broken roadmap.
bool rlFlushHistory(RoadmapStore &store, HistoryContext &hist, QString *error);

// ANTS-3822 § 2.3.1 — attach `history_note` when the flush skipped rows, and
// nothing at all otherwise (absent, never empty).
//
// A helper rather than three spellings of the key: the note is a response-
// envelope contract that the feature test and any MCP consumer bind to, and
// three sites each formatting their own string is how they stop agreeing. The
// count is of ROWS — § 2.3.1 pins the unit, because § 2.1 makes "revision" a
// group of rows and the same capped amend_body is 1 revision, 1 item or 6 rows.
void rlAttachHistoryNote(QJsonObject &env, const RoadmapStore &store,
                         const HistoryContext &hist);

// ANTS-4549 — caller prose is opaque: refuse text that declares a trailer key
// anywhere but the shape the render writes one. `argName` is the argument the
// text arrived in, and is named in the message: the same rule guards `note`
// (annotate / flip / flip_batch) and `new_text` (amend_body, ANTS-4576).
bool rlNoteDeclaresTrailer(const QString &note, QString *error,
                           const char *argName = "note");

// ANTS-4532 — hard-wrap a note that carries NO line structure of its own.
//
// `note` is written verbatim, because prose that brought its own line breaks
// must keep them. A note with no newline at all has none to keep, and left
// alone it lands as a single very long line in a corpus where every other body
// is wrapped — noisy in a diff and in the dialog's raw view. So this wraps that
// case and only that case; a multi-line note is returned untouched, and no new
// argument is needed to ask for either.
//
// MUST run AFTER rlNoteDeclaresTrailer(). Wrapping can move a word to the start
// of a line, and a trailer key at a line start is a DECLARATION — running this
// first could manufacture one the caller never wrote.
QString rlWrapNote(const QString &note);
// `kept` (ANTS-4576, optional) collects the NOT NULL columns whose declaration
// the new body dropped and whose value therefore survives — the one outcome a
// caller cannot see in their own diff.
//
// `code` (ANTS-4577, optional) carries the refusal code for the one failure
// here that is the CALLER's and not the engine's: a body declaring a `Kind:`
// no vocabulary recognises. Every mutate failure reaches the envelope through
// commitAndRender() and rcRoadmapWriteRefused(), which maps the whole class to
// `store_failed` — so without this the caller reads an engine fault for their
// own text, and retry is the wrong response to both readings. Set only on that
// refusal; left untouched otherwise, so an unset value still means store_failed.
bool rlDeriveTrailerColumns(RoadmapStore &store, qint64 itemPk, const RoadmapStore::ItemWrite &before, const QString &newBody, const QSet<QString> &supplied, HistoryContext *hist, QString *error, QStringList *kept = nullptr, QString *code = nullptr);
// ANTS-4507 — a body stored before ANTS-4506 still ENDS in the trailer run that
// RoadmapParse::stripTrailingTrailerLines() removes. Returns the stripped body
// when removing that run changes nothing the item says: for every key whose body
// value the strip changes, the stripped body declares no value of its own and
// the run's value equals the column in its stored form. Returns nullopt when
// there is no trailing run, and when there is one that is not redundant — which
// sets *conflict, because the render shows the run's value today.
std::optional<QString> rlRedundantTrailerRunStripped(const RoadmapStore::ItemWrite &w, bool *conflict);
// ANTS-4543 — a key declared at a line start more than once: removes each
// one-key declaration line whose value equals the column, under the same
// redundancy test. nullopt when no key repeats or nothing matches; *conflict
// when the removal would change a key's value.
std::optional<QString> rlRepeatedTrailerDeclarationsStripped(const RoadmapStore::ItemWrite &w, bool *conflict);
QString rlAppendBodyNote(const QString &body, const QString &note);
// ANTS-6641 — true when `note`'s lines stand in `body` as whole lines, in one
// run (each compared trimmed). The store path's "note already present" test.
bool rlBodyHoldsNote(const QString &body, const QString &note);
std::optional<qint64> rlStoreItemPk(RoadmapStore &store, qint64 projectId, const RoadmapParse::BulletRecord &rec, QString *code, QString *error);
// ANTS-4485 — resolve an `id` or `headline` locator against the STORE on a
// store-backed project (docs/specs/ANTS-4485-store-backed-locate.md § 4.3).
// An id never falls through to the headline: a miss goes to the file check
// and refuses. `fileIds` / `fileHeadlines` are ROADMAP.md's, consulted only on
// a miss, to tell "absent everywhere" from "in the file, not the store".
// Headlines compare as the file walk compares them (normalised FNV-1a), so a
// locator that matched a rendered bullet still matches its row.
struct LocateOutcome {
    qint64  itemPk = 0;     // 0 = not resolved
    QString id;             // the stored item's, when resolved
    QString headline;
    QString status;         // the stored status word
    QString code;           // refusal code when itemPk == 0
    QString error;
    bool    inFileOnly = false;
};
// ANTS-7349 — the headline hashes a batch resolves its locators against:
// every stored item's and every file bullet's. Pass one per batch and the
// first headline locator fills it; with none, each call builds its own.
struct HeadlineLocatorIndex {
    bool built = false;
    QHash<quint64, QVector<qint64>> storePks;   // headline hash → item pks
    bool fileHashed = false;   // ANTS-7351 — filled on the first miss only
    QSet<quint64> fileHashes;
};
LocateOutcome rlLocateTarget(RoadmapStore &store, qint64 projectId,
                             const QString &locId, const QString &locHeadline,
                             const QStringList &fileIds,
                             const QStringList &fileHeadlines,
                             HeadlineLocatorIndex *index = nullptr);
std::optional<qint64> rlStoreIdHighWater(RoadmapStore &store, qint64 projectId,
                                         const QString &prefix, QString *error);
// ANTS-6640 — how far above the high-water an id_hint may sit. A hint near
// INT64_MAX overflows the next allocation and raises the high-water for good,
// so append and append_batch refuse it bad_args with this message. Callers
// check `hint - highWater > kIdHintMaxJump` after refusing hint <= highWater.
extern const qint64 kIdHintMaxJump;
QString rlIdHintTooHighMessage(qint64 hint, qint64 highWater);
// ANTS-3863 § 2.4 — the one helper BELOW the seam this item touches. `text` is
// consulted only on the last fallback, after an explicit id_prefix and the
// store's own idPrefixFor() have both come up empty, so the common migrated
// op:append pays no body read while the rare prefix-sniff still gets the whole
// file.
QString rlStoreCounterPrefix(RoadmapStore &store, qint64 projectId, const QString &idPrefixArg, RoadmapSource::RoadmapText &text, const QString &callerCanonical, bool *guessed = nullptr);

// ANTS-3771 § 2.3 — refuse a caller-supplied WRITTEN id (`stable_id`) that
// breaches the project's own declaration. Returns "" to accept; otherwise fills
// *code with the refusal code and returns the message.
//
// Two tests, and which code fires matters to a caller because the fix for each
// is different (mcp-error-codes.md):
//   bad_id_format      — the id is not accepted by roadmap-format.md § 3.5.1's
//                        universal grammar NOR by the declared pattern. This is
//                        ANTS-3769's `[ANTS-119&]` class: the prefix is fine and
//                        the SUFFIX is not a number.
//   id_format_mismatch — the id is well-formed but the text before its final
//                        `-` is not the declared `prefix`. A token can satisfy
//                        the universal gate and still breach THIS project's
//                        declaration; folding the two into one code would make
//                        the refusals indistinguishable.
//
// It fires ONLY on a project that DECLARES an id_format, and that is a
// deliberate departure from § 2.3's table, which puts the first row at "always,
// declaration or not". Measured 2026-08-21: `Ts20-SP6` and `Demo-SP1` — the
// documented stable_id example and the value two shipped suites
// (mcp_roadmap_log_append_batch, roadmap_log_stable_prefix_hint) assert on —
// both FAIL the universal grammar, whose suffix must be `-\d+`. An
// unconditional row therefore makes id_strategy:"stable_prefix" unusable and
// reddens both suites. Gated on the declaration it keeps INV-1's promise —
// a project that declares nothing behaves exactly as today — and still catches
// ANTS-3769's class on every project that declares one.
//
// `pattern` takes no part in ROW 2, per § 2.3: matching it against a bracket id
// would reject a conforming `ANTS-0042` under § 3.1's own example. It takes
// part in row 1 only as an additional ACCEPTING arm (isGrammaticalId's second
// clause), never as a rejecter, so it can refuse nothing the universal grammar
// admits.
QString rlDeclaredIdRefusal(const QString &writtenId,
                            const RoadmapParse::IdFormat &fmt, QString *code);

// ANTS-3771 — the project's declared id format, and a markdown read under it.
// Shorthands over ProjectSettings::idFormatFor(): eleven sites in
// remotecontrol_roadmap_log.cpp need the same lookup, and that TU is under
// ANTS-3833 INV-6's 6000-line cap, so each spelt-out call wrapped onto a second
// line. Defined beside rlDeclaredIdRefusal() rather than there for that reason.
RoadmapParse::IdFormat rlDecl(const QString &root);
QVector<RoadmapParse::BulletRecord> rlParse(const QString &markdown,
                                            const QString &root);
// ANTS-4681 — rcBulletsArePassHeadings(rlParse(markdown, root)), parsing the
// whole file only when the bounded format scan says pass-headings.
bool rlIsPassHeadings(const QString &markdown, const QString &root);
// ANTS-4612 — the whole refusal envelope for "re-flowing this wrapped span
// would collapse a structured block". Both amend_body paths (store and
// markdown) refuse identically, and remotecontrol_roadmap_log.cpp sits AT
// ANTS-3833 INV-6's 6000-line cap, so the envelope is built here and each call
// site is one line.
QJsonDocument rlWrappedBlockErr();
// ANTS-4527 — is one `Evidence:` element shaped like a path? roadmap-format
// § 3.5 defines every element as one, and the parse splits the field on
// commas, so prose written here is not merely unresolvable: it is SHREDDED
// into fragments that each look plausible. Measured over the machine-global
// store, one sentence became "96", "000 mutants across all twelve parsers
// under ASan+UBSan" and "clean".
//
// True for an element carrying a path separator OR ending in a filename-style
// extension. The second half is why this is not ANTS-4502's separator
// predicate, which would drop `shot.png` at the repo root — a legitimate
// evidence path. Advisory only: the caller is TOLD, never refused, because
// this verb is called from every project on the machine and a new refusal on
// input accepted today would break them over a defect affecting three items.
bool rlEvidenceLooksLikePath(const QString &element);
// ANTS-4527 — APPEND one advisory to an envelope's `warnings` array. Every
// existing site assigned `QJsonArray{ warn }` outright, which was correct
// while there was one warning and silently drops the first the moment there
// are two. Adding a second advisory is what made this a bug, so it is fixed
// here rather than worked around.
void rlAddWarning(QJsonObject &env, const QJsonObject &warn);
// ANTS-4572 / ANTS-4938 — the `body_scrubbed_tool_xml` advisory, shared by
// append and append_batch. Fires when the scrub removed ANYTHING, named or
// not, and carries what went, so the caller never has to re-read the body.
// `batch` words it for many bodies.
void rlAddScrubWarning(QJsonObject &env, const QStringList &names, int unnamed,
                       const QStringList &fragments, bool batch);
// ANTS-4527 — the `evidence_not_path_shaped` advisory for a filled list, or a
// null object when the list is empty. Built once so all four write paths say
// the same thing.
QJsonObject rlEvidenceAdvisory(const QStringList &notPathShaped);
// ANTS-8038 — the advisory for a new item filed under `review-fix` or
// `audit-fix`, which roadmap-format.md § 3.5.3 no longer writes; an empty
// object for any other kind. Never a refusal: the kinds stay valid.
QJsonObject rlReviewKindAdvisory(const QString &kind);
// ANTS-8038 — what to tell the writer of `source`, before it is corrected:
// `source_normalized` for an old spelling a write corrects,
// `unknown_review_source` for a review-looking name it keeps, else empty.
QJsonObject rlSourceAdvisory(const QString &source);
// Corrects an old spelling in one new bullet's `source` and in its body's own
// `Source:` line; returns one rlSourceAdvisory() per value it has something to
// say about, the body's marked `in:"body"`.
QJsonArray rlCorrectBulletSource(QJsonObject &bullet);
// ANTS-8039 — reads `priority` and `priority_reason` into `out` (band 0 when
// neither is given), the reason on one line without its stop. Returns why a
// value is refused, else an empty string.
QString rlReadPriorityArgs(const QJsonObject &args, RoadmapParse::Priority *out, QString *code);
// The same check for one new bullet; `code` takes the refusal's code. A given
// priority also takes any `Priority:` line out of the bullet's body, so the
// line is written once.
QString rlTakeBulletPriority(QJsonObject &bullet, QString *code);
// What a `priority_line_runs_on` refusal says.
QString rlPriorityRunsOnMessage();
// `bullet` with the call's priority and reason, taken as a pair, where it names
// neither itself.
QJsonObject rlWithCallPriority(QJsonObject bullet, const QJsonObject &call);
// A pass block's body with its one `Priority:` line set, before a closing rule,
// or with none for band 0. Nothing where the old line cannot be taken out
// (RoadmapParse::withoutPriorityLines()).
std::optional<QString> rlPassBodyWithPriority(const QString &body,
                                              const RoadmapParse::Priority &priority);
// `2 — reason`, `2`, or nothing: a priority in the history.
QString rlPriorityText(const RoadmapParse::Priority &p);
// Stores an item's priority and records the change. `before` is the item as
// it was; `hist` may be null.
bool rlWritePriority(RoadmapStore &store, qint64 itemPk, const RoadmapStore::ItemWrite &before,
                     const RoadmapParse::Priority &priority, HistoryContext *hist,
                     QString *error);
// A batch's per-item warnings: each distinct one added once, with `bullets`
// naming the ids it applies to.
void rlAddWarningsById(QJsonObject &env, const QVector<QPair<QString, QJsonObject>> &byId);
// ANTS-4527 — the same advisory computed from a request's `evidence` array,
// for the MARKDOWN write paths. They render through formatRoadmapBullet
// rather than rlFillItemBody, and an advisory that fires only on migrated
// projects would be a worse defect than the one it reports.
QJsonObject rlEvidenceAdvisoryForReq(const QJsonObject &bulletReq);
// The elements of a `lanes` or `evidence` argument as a one-line trailer
// holds them: each sanitised, its newlines and commas made spaces, blanks
// dropped. The render, the store fill and the evidence advisory share it.
QStringList rlSanitisedListArg(const QJsonArray &elements);
// The most characters the store takes for a bullet's one-line field, or for
// one element of its `lanes` or `evidence`; 0 for any other field.
int rlFieldCap(const QString &field);
// ANTS-8135 — why `value` is over `field`'s cap, or empty. A field is refused
// `too_large`, never cut: the caller is not there to see what was lost.
QString rlFieldOverCap(const QString &field, const QString &value);
// The same for every capped field of one bullet; the first one over its cap.
QString rlBulletFieldOverCap(const QJsonObject &bullet);
bool rlFillItemBody(const QJsonObject &bulletReq, RoadmapStore::ItemWrite &w, QStringList &scrubbedNames, QString *error, int *unnamedRemovals = nullptr, QStringList *evidenceNotPathShaped = nullptr, QStringList *removedFragments = nullptr);  // ANTS-4938
QString changelogMalformedAdvisory(int line, bool plural, bool applied);
QStringList rcShortBareAltTerms(const QString &pattern);
bool rcLooksLikeRegexButLiteral(const QString &pattern);
bool rcContainsHtmlEntity(const QString &pattern);

// ---- functions (definitions stay in the .cpp) ----
QString resolveRootCanonical(const ants::RootProvider *roots);
// The two-arg overload. Declared separately and deliberately: the first
// promotion pass derived this header by SYMBOL NAME, so an overload set with
// one member already declared read as complete. 45 of the 85 residual errors
// from the first cut attempt were this one function.
QString resolveRootCanonical(const ants::RootProvider *roots, const QJsonObject &req);
// ANTS-6253, ANTS-6885 — the project root for a verb that may read the global
// config tree: ~/.claude when caller_cwd is the `~global` sentinel (ANTS-1390),
// else resolveRootCanonical(roots, req). Empty when neither resolves. The doc
// verbs and file_outline, read_log, read_region(s), apply_edits and
// codebase_index use it. mutation_probe and build_target_for do not: ~/.claude
// has nothing to build. workspace_search and cited_by use rcSearchRoot
// (remotecontrol_workspace.cpp), which takes caller_cwd as given and names the
// raw root in its refusal; co_change_family and find_sources canonicalise
// caller_cwd alone and take no sentinel.
QString resolveRootOrGlobal(const ants::RootProvider *roots, const QJsonObject &req);
// `ownerDir` (ANTS-4882, optional) receives the directory the roadmap was found
// under — the project root the store is keyed on. Cleared when nothing is found.
QString findRoadmapUnder(const QString &canonicalRoot, QString *ownerDir = nullptr);
// ANTS-6237 — roadmap_log's prologue: caller_cwd → its canonical folder → the
// roadmap file → its text. A refusal sets `code` (no_roadmap or
// roadmap_read_failed) and `error`; each verb wraps them in its own envelope.
struct RlRoadmapFile {
    QString callerCanonical;
    QString roadmapPath;
    QString projectRootDir;   // the root the store keys on (ANTS-4882)
    QString markdown;
    QString code;
    QString error;
    bool ok() const { return code.isEmpty(); }
};
RlRoadmapFile rlLocateRoadmap(const QString &callerRaw);
// ANTS-1878 § 2.3a — where a new release `want` goes among the level-2
// sections whose versions are `versions` (empty: not version-led). It goes
// after the highest one below it, else just before the lowest one at or above
// it. `after` is the index of the section it follows; `before` is 0 only when
// it goes first. The unused one is -1. With no version-led section both are
// -1, unless `fallbackToEnd` puts it after the last section: place_by_release
// passes true; create_section passes false and refuses missing_field.
struct RlReleasePlace { int after = -1; int before = -1; };
RlReleasePlace rlReleasePlacement(const QStringList &versions, const QString &want,
                                  bool fallbackToEnd);
// The {ok:false, code, error} refusal as a reply document.
inline QJsonDocument rlErr(const QString &code, const QString &message) {
    return QJsonDocument(mcp::refusal(code, message));
}
// ANTS-6816 — rlErr, plus a minimal op:"append" call under `example` when
// the refusal is missing_field or no_roadmap, so a caller self-corrects.
QJsonDocument rlAppendErr(const QString &code, const QString &message);
// rlErr, plus `matched` (locator hit count) and, where the locator can
// rank near misses, `suggestions` (ANTS-6641).
QJsonDocument rlMatchErr(const QString &code, const QString &message, int matched);
QJsonDocument rlMatchErr(const QString &code, const QString &message, int matched,
                         const QJsonArray &suggestions);
// ANTS-4574, ANTS-7272 — an ambiguous match's advice names only the locators
// that can still tell the matched bullets apart. The batch ops share it with
// the single-item ops (ANTS-7902).
struct RlMatched { QString id, anchor, headline; };
QString rlNarrowAdvice(const QVector<RlMatched> &matched, const QString &locId,
                       const QString &locAnchor, const QString &locHeadline);
QVector<RlMatched> rlMatchedOf(const QVector<GfmBullet> &bullets,
                               const QVector<int> &indices);
QVector<RlMatched> rlMatchedOf(const QVector<AntsV1Bullet> &bullets,
                               const QVector<int> &indices);
// ANTS-6641 — up to three of the matches, else the nearest ids for an id
// locator or the nearest headlines for a headline one.
QJsonArray rlFileSuggestions(const QStringList &ids, const QStringList &heads,
                             const QVector<int> &matches, const QString &locId,
                             const QString &locHeadline);
QJsonArray rlFileSuggestions(const QVector<GfmBullet> &bullets, const QVector<int> &matches,
                             const QString &locId, const QString &locHeadline);
QJsonArray rlFileSuggestions(const QVector<AntsV1Bullet> &bullets, const QVector<int> &matches,
                             const QString &locId, const QString &locHeadline);
// Write `text` over the roadmap at `path` in one QSaveFile commit. Empty on
// success; otherwise the roadmap_write_failed message.
QString rlAtomicWrite(const QString &path, const QString &text);
// ANTS-6391 — `names` (what the leaked-tool-XML scrub removed) under `key`;
// nothing when the scrub removed nothing.
inline void rcPutScrubbed(QJsonObject &o, const QString &key,
                          const QStringList &names) {
    if (!names.isEmpty()) o[key] = QJsonArray::fromStringList(names);
}
// ANTS-4884 — resolves a path to the project root the store keys on, so a
// caller in a subdirectory is not read as an unmigrated project of its own.
QString rcProjectRootFor(const QString &path);
// ANTS-4953 — the main checkout when `path` sits in a git worktree of a
// project with a roadmap; empty otherwise.
QString rcWorktreeMainCheckout(const QString &path);
// ANTS-7005 — the canonical main checkout when `dir`'s `.git` is a linked
// worktree's file that git's own back-reference confirms; empty otherwise.
QString rcLinkedMainCheckout(const QString &dir);
// ANTS-4907 — the `worktree_write` refusal's text, naming the checkout to use.
QString rcWorktreeWriteMessage(const QString &mainCheckout);
QString findChangelogUnder(const QString &canonicalRoot);
// ANTS-5315 step 4 — the mark cmdRoadmapLog() puts on a plan_id re-dispatch,
// so an op can tell an apply from a direct call. The wrapper strips it from
// every request a caller sends.
inline constexpr char kPlanApplyKey[] = "_plan_apply";
QString findYamlChangelogUnder(const QString &canonicalRoot);
const QString &kUnrecognisedFormatHint();
QJsonArray kUnrecognisedFormatExpected();
bool rcBulletsArePassHeadings(const QVector<RoadmapParse::BulletRecord> &parsed);
QJsonDocument rcPassHeadingsWriteRefusal(const QString &path, const QString &op);
void rcSetBodyFields(QJsonObject &o, const QString &body, int cap = kRoadmapQueryBodyCap);
// ANTS-4904 — `fromEnd` keeps the END of an over-cap body (marker at the
// front) instead of head + tail, for the append-only progress-log case where
// the wanted sentence is the last paragraph.
void rcCapBodyFields(QJsonArray &arr, int cap, bool fromEnd = false);
void rcStripBodyFields(QJsonArray &arr);
void rcClipMatchTextFields(QJsonArray &matches, int cap);
void rcApplyHeadlineOnly(QJsonArray &matches);
// ANTS-4849 — the shape of a stable-prefix ID, in ONE place. Three sites
// carried a private `^[A-Za-z][A-Za-z0-9_-]+$`: op:"append"'s validator,
// op:"append_batch"'s, and the sniffer below. All three demanded a leading
// LETTER while the same verb's `id` locator accepts "3D_E-0629" and
// `id_prefix` deliberately allows a leading digit provided a letter appears
// somewhere — its own refusal names "3D_E" as valid. So one argument was
// stricter than the two either side of it, and the sniffer withheld its
// missing-counter hint from exactly the projects that needed it.
//
// The guard's real purpose is kept: a value with NO letter is still refused,
// because no locator could tell a bare number from a counter ID. Shared
// rather than re-listed, per the Rule of Three that three copies triggered.
const QRegularExpression &rlStableIdShape();
// ANTS-3771 — each of these three reads BulletRecord::id out of a markdown
// sniff, so each takes the project's DECLARED id format. Defaulted for the
// caller that holds no project root; a caller that holds one and omits it would
// sniff ids the rest of the same verb does not agree with (INV-13).
QString rlDetectStablePrefixId(const QString &markdown, const RoadmapParse::IdFormat &fmt = {});
bool rlRoadmapHasAnyBulletId(const QString &markdown, const RoadmapParse::IdFormat &fmt = {});
QString rlDetectCounterPrefix(const QString &markdown, const RoadmapParse::IdFormat &fmt = {});
// ANTS-5353 — `*guessed` is set when the prefix fell to the folder name:
// nothing declared it, passed it, or sniffed it from an existing id.
QString rlResolveCounterPrefix(const QString &idPrefixArg, const QString &markdown, const QString &callerCanonical, bool *guessed = nullptr);
// ANTS-5353 — the advisory for a folder-derived prefix. Ids are permanent, so
// the first append is the only point at which a wrong guess is cheap.
QJsonObject rlGuessedPrefixAdvisory(const QString &prefix);
qint64 rlMaxExistingIdForPrefix(const QVector<RoadmapParse::BulletRecord> &bullets, const QString &pfx);
// ANTS-7400 — the most entries one roadmap_log batch call takes: locators,
// amendments, bullets, or bodies a replace_text edits.
constexpr qsizetype kRlBatchCap = 500;
int rlCounterIdWidth(const QVector<RoadmapParse::BulletRecord> &bullets, const QString &pfx);
// ANTS-5094 — the highest `^<prefix>-NNNN` caret anchor among `bullets`
// (prefix compared case-insensitively), 0 when none; floors the GFM flip's
// anchor counter so a missing or stale .roadmap-counter never re-issues one.
qint64 rlMaxGfmAnchorForPrefix(const QVector<GfmBullet> &bullets, const QString &prefix);
// ANTS-5094 — atomically write `value` to .roadmap-counter; false on failure.
// Honours g_forceCounterCommitFail (ANTS-1433). Callers write the counter
// BEFORE ROADMAP.md: every allocation floors from the file, so the counter is
// a cache, and a counter ahead of the file leaves only a harmless gap.
bool rlWriteCounter(const QString &counterPath, qint64 value);
// ANTS-6235 — the one read of .roadmap-counter. What an absent or empty file
// means is the caller's, and differs on purpose: append and append_batch hand
// out ids, which must never repeat, so rlIdCounter rebuilds an absent counter
// from the committed corpus (a fresh clone) and refuses an empty one
// (touched, never initialised); flip and flip_batch hand out only anchors,
// floored to the file's own, so both read as 0.
struct RlCounter {
    enum class State { Missing, Empty, Value, Unreadable, NotANumber };
    State  state = State::Missing;
    qint64 value = 0;   // Value only; 0 otherwise
    bool failed() const { return state == State::Unreadable || state == State::NotANumber; }
    // The counter_read_failed message, when failed().
    QString error(const QString &counterPath) const;
};
RlCounter rlReadCounter(const QString &counterPath);
// ANTS-6876 — append's and append_batch's policy over `read`: sets *counter to
// the high-water mark, or returns the refusal. An absent counter is rebuilt
// and, unless dryRun, written back.
std::optional<QJsonDocument> rlIdCounter(const RlCounter &read,
                                         const QString &counterPath,
                                         const QString &markdown,
                                         const RoadmapParse::IdFormat &fmt,
                                         bool dryRun, qint64 *counter);
QStringList rcSectionChildSlugs(const QVector<RoadmapIndex::Section> &index, const RoadmapIndex::Section &sec);
// ANTS-6951 — the store-order subtree walk over listSectionsOrdered() rows;
// a section stored in another file is skipped, not a stop.
int rcPastDeeper(const QVector<RoadmapStore::SectionRow> &rows, int from,
                 const std::optional<QString> &file, int level);
int rcSubtreeEnd(const QVector<RoadmapStore::SectionRow> &ordered, int at);
// ANTS-7964 — ordered[at] and the deeper sections after it in its file: the
// nesting the render shows. create_section stores no parent_id, so a walk over
// parent_id alone misses those. followLinks also takes any section whose
// parent_id points into the set, as one stored in another file can (ANTS-4070
// INV-5).
QSet<qint64> rcSubtreeIds(const QVector<RoadmapStore::SectionRow> &ordered, int at,
                          bool followLinks = false);
// The same for the row holding sectionId; empty when no row does.
QSet<qint64> rcSubtreeIdsOf(const QVector<RoadmapStore::SectionRow> &ordered,
                            qint64 sectionId, bool followLinks);

QJsonDocument rcSectionHasSubsectionsRefusal(const QString &slug, const QStringList &children);
void rcProjectHeadlineOnly(QJsonArray &arr);
// ANTS-5703 — headline_only's four keys plus any warning keys a row carries.
void rcProjectListDefault(QJsonArray &arr);
// ANTS-4837 — caller-chosen per-row projection; `available` reports the union
// of keys seen, so an unmatched name is distinguishable from an empty result.
void rcProjectBulletFields(QJsonArray &arr, const QStringList &keep,
                           QStringList *available = nullptr);
void rcProjectChangelogHeadlineOnly(QJsonArray &arr);
QString rcHeadlineOneline(const QString &headline);
void rcMaybeEmitHeadlineFull(QJsonObject &o, const RoadmapParse::BulletRecord &b);
void rcMaybeEmitEvidence(QJsonObject &o, const RoadmapParse::BulletRecord &b);
// ANTS-4813 — names the `body` trailer lines the render composed, so a caller
// can tell what amend_body can reach. Emitted only when non-empty.
void rcMaybeEmitComposedTrailers(QJsonObject &o,
                                 const RoadmapParse::BulletRecord &b);
bool rcReturnHeadlineOnly(const QJsonObject &req);
QJsonObject rcCompactBullet(const QString &id, const QString &statusWord, const QString &headline);
QString rcStatusWord(const QString &emoji);
QString rcStatusEmoji(const QString &word);
bool rcResolveStatus(const QString &s, QString *emoji, QString *word);
QStringList rcStatusWords();
QStringList rcStatusGlyphs();
QString rcSanitizeBulletField(const QString &in, int maxLen);
QString rcComputeSectionEtag(const QString &slice);
QJsonObject rcSectionShape(const QString &slice);
QJsonArray rcFilterDuplicateIdsForSection(const QJsonArray &dupes, const QString &sectionSlug);
QJsonArray rcComputeDuplicateIds(const QJsonArray &bullets);
QString rcFenceOpenerHint(int fenceOpenLine);
// ANTS-4572 — `unnamedRemovals`, when given, counts the leak fragments the
// scrub removed that carry NO parameter name: an orphan tag, a stray
// </invoke> or </body>, an edge tag, or ANTS-4609's `<tag>scalar` line.
// `scrubbedNames` only ever held matched <parameter name="X"> pairs, so
// every other removal was invisible and the caller read ok:true on a verb
// documented to scrub as "the body is clean". Cosmetic normalisation
// (blank-run collapse, trailing whitespace, the final newline chop) is NOT
// counted — it fires on almost every body and would make the signal noise.
// ANTS-4938 — `removedFragments`, when given, collects the TEXT of each
// unnamed removal (capped, each clipped) so the warning can say WHAT it took.
// A count alone told a caller only that something went, and the message's own
// remedy was to re-read the stored body; measured twice on one session, that
// re-read answered "nothing missing" both times, because what had been removed
// was inert. A warning that is usually a false positive trains a caller to skip
// the one re-read that would catch a true positive.
void rcScrubLeakedToolXml(QString &text, QStringList &scrubbedNames,
                          int *unnamedRemovals = nullptr,
                          QStringList *removedFragments = nullptr);
// ANTS-5412 — the same scrub for a writer that takes several free-text
// fields: scrub() cleans one in place, addTo() names on the reply what went.
struct RcScrubLog {
    QStringList names, removed;
    int unnamed = 0;
    void scrub(QString &text);
    void addTo(QJsonObject &out) const;
};
QString rcRightStrip(QString s);
void rcSetWriteBytes(QJsonObject &out, qint64 before, qint64 after);
// ANTS-6873 — the success reply of a file-path flip or annotate (ants-v1, GFM,
// pass-headings), shared by the dry run and the write. An empty id, from or
// to status is left out. A format's own keys (GFM's anchor and counter) and
// the write's byte counts are added by the caller.
struct RlFlipReplyArgs {
    bool    annotate = false;
    QString format{};
    QString file{};
    int     line = 0;                   // 0-based
    QString id{};
    QString fromStatus{};               // pass-headings has none
    QString toStatus{};
    bool    anchorInjected = false;
    bool    noteGiven = false;
    int     noteLine = 0;               // 0-based
    bool    noteAlreadyPresent = false;
    QStringList scrubbed{};
    bool    echoCompact = false;        // return:"headline_only" (ANTS-2089)
    QString headline{};                 // the compact echo's headline
    bool    dryRun = false;
    qint64  bytes = 0;                  // the would-be size, on a dry run
};
QJsonObject rlFlipReply(const RlFlipReplyArgs &a);
// ANTS-6874 — why a line_range locator is refused on a store-backed roadmap,
// which has no lines to range over (ANTS-4485 INV-6). Code: locator_unsupported.
QString rlStoreLineRangeMessage();
int appendBodyNote(QStringList &lines, int headlineLine, const QString &note, bool *alreadyPresent = nullptr);
// Returns hits, or -1 when the unique hit was DECLINED because a continuation
// line of its span carries structure a re-flow would destroy (ANTS-4612) —
// `lines` is untouched either way.
int amendBodyExact(QStringList &lines, int headlineLine, const QString &oldText, const QString &newText, int *matchedLine, bool *wrapped = nullptr);
QJsonObject buildHeaderInventoryEnvelope(const QVector<RoadmapIndex::Section> &index, const QString &path, qint64 bytes, bool syncRequested);
QString rcStructuralStem(const QString &headline);
bool rcIsNonconformingIdToken(const QString &tok);
double rcHeadlineJaccard(const QSet<QString> &tokA, const QSet<QString> &tokB, int minShared = 2);
// ANTS-7352 — existing headlines normalised, hashed and tokenised once, so a
// call testing many new headlines against them does that work once.
struct RcHeadlineIndex {
    struct Entry { QString id, headline; quint64 hash = 0; QSet<QString> tokens; };
    QVector<Entry> entries;                // records with a non-empty normal form
    QHash<quint64, int> firstByHash;       // normalised hash → first entry
    QHash<QString, int> firstByTokens;     // sorted token set → first entry
};
RcHeadlineIndex rcHeadlineIndex(const QVector<RoadmapParse::BulletRecord> &existing);
QJsonArray rcComputePossibleDuplicates(const QVector<RoadmapParse::BulletRecord> &existing, const QString &newHeadline);
QJsonArray rcComputePossibleDuplicates(const RcHeadlineIndex &ix, const QString &newHeadline);
// ANTS-4487 § 4.5 — the id of an existing item whose headline is an EXACT
// normalised match (the advisory's score 100), or empty. op:append and
// op:append_batch refuse such an append with `duplicate_item` unless forced.
QString rcExactDuplicateId(const QVector<RoadmapParse::BulletRecord> &existing, const QString &newHeadline);
QString rcExactDuplicateId(const RcHeadlineIndex &ix, const QString &newHeadline);
QString rcGfmCanonicalHeadline(const QString &rawHead);
QSet<quint64> rcGfmHeadlineMatchHashes(const QString &rawHead, const QString &boldId);
// ANTS-3771 — `fmt` is the project's DECLARED id format. The WRITE path has
// its own GFM walker (this one), separate from RoadmapParse's, and its
// `boldId` is what an `id` locator matches against — so without the
// declaration here a project could address `AX1` through roadmap_query and not
// through roadmap_log, which is precisely the two-answers-for-one-bullet
// failure INV-13 forbids. `boldId` is never used to REWRITE text, only to
// locate and to echo, so resolving it through the declaration cannot change
// what lands on disk.
QVector<GfmBullet> walkGfmBullets(const QStringList &lines,
                                  const RoadmapParse::IdFormat &fmt = {});
void applyGfmFlip(QStringList &lines, const GfmBullet &b, const QString &statusEmoji, const QString &anchorToInject);
QVector<AntsV1Bullet> walkAntsV1Bullets(const QStringList &lines);
void applyAntsV1Flip(QStringList &lines, const AntsV1Bullet &b, const QString &targetEmoji);
QJsonObject wsErr(const char *code, const QString &message);
bool isValidSpecId(const QString &id);
QString resolveSpecRelForId(const QString &rootCanonical, const QString &dirRel, const QString &id);
QString feedbackCallerLeaf(const QJsonObject &req);
QJsonObject fbNotFound(const QString &message, const QString &resolved, const QString &callerLeaf = QString());
// What resolveFeedbackPath decides about a feedback verb's `path` arg.
struct FeedbackPath {
    QString resolved;       // absolute path to read or write; may not exist yet
    bool exists = false;    // whether `resolved` exists now
    bool derived = false;   // ANTS-3376 — derived from caller_cwd, not passed
    // ANTS-5500 — how a derived path was chosen, where the rule is not the
    // plain leaf convention (a dot leaf matched by its git origin remote).
    // Empty otherwise.
    QString derivedReason;
    QJsonObject err;        // the refusal when resolveFeedbackPath returns false
};
bool resolveFeedbackPath(const QJsonObject &req, const QString &toolName, FeedbackPath &out);
QJsonObject gitErr(const char *code, const QString &message, const QByteArray &stderrTail = {});
bool isValidRange(const QString &range);
QString gitStateRoot(const ants::RootProvider *roots, const QJsonObject &req, QJsonObject &err);
QJsonObject gitRangeRefusal(const QString &range);
void parseStatusHeader(const QString &headerLine, QJsonObject &out);
QJsonObject runStatusOp(const ants::RootProvider *roots, const QJsonObject &req);
QJsonObject runLogOp(const ants::RootProvider *roots, const QJsonObject &req);
QJsonObject runDiffOp(const ants::RootProvider *roots, const QJsonObject &req);
QJsonObject runRenameSweepOp(const ants::RootProvider *roots,
                             const QJsonObject &req);   // ANTS-5508
QByteArray runGit(const QString &root, const QStringList &argv);
VerifyGitSnapshot collectGitSnapshot(const QString &root);
// Cut to `cap` characters and turn control characters into '?', for any
// caller value echoed back (ANTS-1319 INV-11, ANTS-6240).
QString sanitiseEcho(const QString &raw, int cap = 64);
// roadmap_log's refusal for a section slug `index` does not hold: bad_case
// with canonical_slug when only the case differs, else bad_section with
// ranked candidates. `what` names the argument ("section", "after_section").
QJsonObject rlSectionSlugRefusal(const QVector<RoadmapIndex::Section> &index,
                                 const QString &what, const QString &given);
QJsonArray ceLaneArrayToJson(const QList<ColdEyesEngine::Lane> &lanes);
// ANTS-4908 — who calls a Colony verb. A caller in a linked git worktree is a
// worker; any other caller is the orchestrator.
struct ColonyCaller {
    QString cwd;        // canonical caller_cwd
    QString root;       // the checkout holding it; empty outside a repository
    QString mainRoot;   // a worker's main checkout; empty for the orchestrator
    bool isWorker() const { return !mainRoot.isEmpty(); }
};
ColonyCaller colonyCaller(const QString &cwd);
// The store's project for `caller`: a worker's task belongs to its main
// checkout's. nullopt with `*refusal` filled when there is none.
std::optional<qint64> colonyProject(const RoadmapStore &store, const ColonyCaller &caller,
                                    const QString &verb, QJsonObject *refusal);
// ANTS-6360/6365 — bad_op_combo when two or more names for one argument
// arrive together; empty otherwise. Canonical name first in `names`.
QJsonObject aliasClash(const QJsonObject &req, const QString &verb,
                       std::initializer_list<const char *> names);
// The absolute path of a loop log a spec in `specDir` names as `target`:
// relative to the spec, or to the project root when only that file exists.
QString loopLogPath(const QString &rootCanonical, const QString &specDir,
                    const QString &target);

}  // namespace rcdetail
