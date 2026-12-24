#pragma once
// ANTS-5096 — `mutation_probe`'s crash-recovery journal.
//
// While a mutant is on disk, the only copy of the original file is in the
// probing process's memory. ants-mcpd runs one process per session, so a
// session that ends or reconnects mid-probe kills it between the write and the
// restore, and the mutant stays in the source tree. The journal is that
// original, written outside the project before the first mutant and removed
// after a clean restore. The next probe, in any session, puts back a file
// still holding the mutant it recorded.
//
// One journal per source file, named by the SHA-256 of its path, holding the
// path, the original bytes, the SHA-256 of the mutant last written and the
// writer's pid. Kept apart from mutationprobe.cpp, which is pure by design.

#include <QByteArray>
#include <QList>
#include <QString>

#include <memory>

class QLockFile;

namespace MutationJournal {

// GenericDataLocation/ants-terminal/mutation-journal — outside every project,
// so a journal never shows in `git status`.
QString defaultDir();

// Claim `path` for one probe or one recovery, across processes and within this
// one, until the returned lock is destroyed. Null with `held` set when another
// holds it; null with `held` clear when the lock file cannot be made at all.
std::shared_ptr<QLockFile> claim(const QString &dir, const QString &path, bool *held);

// Whether a journal for `path` is on disk.
bool exists(const QString &dir, const QString &path);

// Delete the cached Python bytecode of `path`, if it is a .py file. Python
// matches a cache on size and whole-second mtime, so two same-length writes in
// one second would otherwise leave the earlier one running.
void dropBytecode(const QString &path);

// Record `original` for `path` and the mutant about to be written. Rewritten
// before each mutant, so it always names the bytes on disk. False when it
// could not be written; the caller must not write the mutant then.
bool write(const QString &dir, const QString &path, const QByteArray &original,
           const QByteArray &mutant);

// Drop `path`'s journal after its file is back to the original, or after a
// concurrent edit made the journal meaningless.
void clear(const QString &dir, const QString &path);

struct Recovered {
    QString path;
    // "restored": the file held the recorded mutant and now holds the original.
    // "left_edited": the file changed since, so it is someone's edit; untouched.
    // "left_missing": the file is gone; nothing to restore.
    // "restore_failed": the file exists but would not open, or the write back
    // failed; the journal is kept.
    QString outcome;
};

// Settle every journal no probe is working on. A journal that is claimed, or
// written by another process still running, is skipped, since restoring its
// file would revert a mutant its tests are running against. This process's own
// unclaimed journal is a failed restore, and is settled. Also deletes a
// temp file a crash left mid-write(): one whose name write() could have made,
// directly in `dir`, untouched for a minute.
QList<Recovered> recover(const QString &dir);

}  // namespace MutationJournal
