// ANTS-3761 — the roadmap export: record emission, the id sort, and the write
// path. Spec: docs/specs/ANTS-3761-roadmap-export-format.md §§ 2.3–2.6.
//
// The export is the DURABLE RECORD (roadmap-data-model.md § 1): the store is
// untracked and the published render is lossy, so this file is the only
// complete copy that survives a lost disk. INV-1 therefore states the round
// trip — export, rebuild, re-export, byte-identical — which is why the reader
// lives here beside the writer rather than in the migration spec: they are two
// halves of one contract and neither is testable alone.
#pragma once

#include <QString>
#include <QStringList>

#include <functional>

class QIODevice;
class QTextStream;
class RoadmapStore;

namespace RoadmapExport {

// ANTS-3781 § 2.3 — the JSONL RECORD shape, which is not the store's table
// shape. Held apart from the store's own table-version constant (ANTS-3796
// § 2.4 handed the split here) so a store-side bump does not invalidate every
// export ever written — an export is the store's only rebuild path, and
// refusing one leaves no recovery route. Equal to 1 today because both started
// there; they move independently now.
//
// This comment names the store's constant DESCRIPTIVELY rather than by spelling
// it: ANTS-3781 INV-6 asserts zero occurrences of that token anywhere in either
// export translation unit, comments included, and a comment is exactly where a
// re-weld would hide.
//
// `inline` because a namespace-scope `constexpr` in a header has internal
// linkage, giving every TU its own object; `inline constexpr` is the C++17
// idiom for a header constant with one identity.
inline constexpr int kExportSchemaVersion = 1;

// ANTS-5622 — an export whose `meta` lists `history` months, each held in a
// file of its own (historyPath). A number of its own, so a build that would
// restore the main file and miss the history refuses it instead. The reader
// takes both.
inline constexpr int kSplitExportSchemaVersion = 2;

// The open stream for one month of history ("2026-12"), or null with *error
// set. The stream stays the callee's, and stays open until the call that was
// given this function returns.
using HistoryStreams = std::function<QIODevice *(const QString &month, QString *error)>;

// The file beside `exportPath` that holds one month of its history:
// alpha.jsonl -> alpha.history-2026-12.jsonl.
QString historyPath(const QString &exportPath, const QString &month);

// Stream one project's records into `out`, in the order § 2.4 pins. Streaming
// is INV-12: the peak RSS delta across this call stays under 4 MiB however
// large the export, so the two unbounded tables — `item.body` and `history` —
// are read one row at a time rather than collected.
//
// Reads inside one deferred transaction (§ 2.6): the export spans many
// statements, and a commit landing mid-run would tear the file into half
// pre-change and half post-change.
//
// The caller chooses the connection profile. ANTS-3756 § 2.5 assigns the
// export `Access::Bulk` — a 30 s deadline, because an export knows it may
// queue behind a long transaction — but that is fixed when the store is
// constructed, so this function documents the requirement rather than
// enforcing it.
//
// ANTS-5622 — with `history`, each history record goes to its month's stream
// and `meta` lists the months; without it, they follow the rest in `out`.
bool writeProject(RoadmapStore &store, const QString &exportSlug, QIODevice *out,
                  QString *error = nullptr, const HistoryStreams &history = {});

// The full write path (§ 2.6): acquire ConfigWriteLock, write a temp file,
// rename(2) into place, all inside the lock's scope. On a failed acquire this
// ABORTS and reports — the model's § 9 makes a silent backup failure worse
// than no backup, because it stops anyone checking (INV-9).
// `lockTimeoutMs` below 0 waits ConfigWriteLock's default; a test shortens it.
// ANTS-5622 — history goes to one file a month beside `destPath`, committed
// before it, so a listed month is always there. `files` gets every path written.
bool exportProject(RoadmapStore &store, const QString &exportSlug,
                   const QString &destPath, QString *error = nullptr,
                   int lockTimeoutMs = -1, QStringList *files = nullptr);

// The rebuild half of INV-1: read one project's export from `in` into `store`,
// which must be open and must not already hold that project. Single pass — the
// § 2.4 record order guarantees every reference is declared before it is used,
// which is the reason `section` precedes `element` and `item` precedes both.
// ANTS-5244 — `root`, when given, is bound in the project row's own insert, so
// a root the store already holds refuses the whole rebuild. Empty stores NULL,
// as an export carries no root.
// ANTS-5366 § 2.6 — `reviveProjectId`, when non-zero, names a DEREGISTERED row
// already holding this root and the export's slug. The rebuild writes into it
// (clearing deregistered_at, taking the export's name and legend) instead of
// inserting, so the project keeps its id and its mail.
// ANTS-5622 — `history` opens the months `in` lists; a month it cannot open, or
// a listed month with no `history` given, refuses the whole rebuild.
bool rebuildProject(RoadmapStore &store, QIODevice *in, QString *error = nullptr,
                    const QString &root = QString(), qint64 reviveProjectId = 0,
                    const HistoryStreams &history = {});

// ANTS-3794 § 2.2 — export every project in the store into `dir`, one
// `<export_slug>.jsonl` each with its history files. One project's failure does not stop the others.
// Orphan `*.jsonl` files are deleted only when nothing failed, and an empty
// project list is a fault rather than "every file is an orphan".
struct ExportAllResult {
    QStringList written;   // export_slugs whose file was committed
    QStringList failed;    // "slug: reason"
    QStringList removed;   // file names deleted as orphans
    QString     error;     // set when the run stopped before any export
};
ExportAllResult exportAllProjects(RoadmapStore &store, const QString &dir);

// ANTS-3794 § 2.1 — the `--export-roadmaps <dir>` command, in the library so
// the test bundles reach it without linking main.cpp. Returns the process exit
// code: 2 when there is no store at `storePath` (never creating one) or it will
// not open, 1 when any project failed, 0 otherwise.
int runExportCommand(const QString &storePath, const QString &dir, QTextStream &out);

// ANTS-5244 — the `--import-roadmap <file> <root>` command: restore one
// project from its export into the store at `storePath`, creating the store if
// it is missing, and tie it to `root`. Returns 2 when `file` cannot be read or
// `root` is not an existing directory (both checked before any store is
// created) or the store will not open; 1 when the rebuild fails, including on
// a project or root the store already holds; 0 otherwise.
int runImportCommand(const QString &storePath, const QString &file, const QString &root,
                     QTextStream &out);

}  // namespace RoadmapExport
