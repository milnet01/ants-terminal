// ANTS-2119 — shared JSONL line-file primitives, extracted from the two
// model-switch ledgers (modelswitchledger / modelnearmissledger), which each
// carried a byte-identical private copy of readRawLines + writeLinesAtomic.
//
// The write path is security-critical (ANTS-1988 private 0700 dir + owner-only
// 0600 temp file, no world-readable create-then-chmod window). A single copy
// keeps that sequence from silently drifting between the two ledgers — a
// hardening fix to one can no longer miss the other.
//
// The Record-typed serialization stays per-ledger. So does the firing ledger's
// eviction, which pins in-flight "pending" lines and adds a hard ceiling. The
// plain drop-the-oldest eviction is shared (ANTS-4659): the near-miss ledger
// and the undeclared-argument ledger both use it.
#pragma once

#include <QByteArray>
#include <QList>
#include <QString>

#include <functional>

namespace JsonlFile {

// Read a JSONL file into its non-blank lines (the trailing '\n' is stripped and
// blank / whitespace-only lines are skipped). A missing or unreadable file
// yields an empty list rather than an error. `readOk`, when given, is set
// false only for a file that exists but cannot be read to its end, so a caller about to
// rewrite the file can tell "nothing yet" from "cannot see what is there".
QList<QByteArray> readLines(const QString &path, bool *readOk = nullptr);

// Atomically rewrite `path` with `lines` (one per line, each '\n'-terminated)
// via QSaveFile. Creates the parent directory private (0700, ANTS-1988) and
// tightens the temp file to owner-only (0600) before the rename, so the final
// file is never briefly group/world-readable. If that chmod fails it warns and
// writes anyway (ANTS-5151). Returns false on any other I/O failure (the
// on-disk file is left untouched).
bool writeLinesAtomic(const QString &path, const QList<QByteArray> &lines);

// Drop whole lines, oldest first, until the lines plus their '\n' fit in
// capBytes. The newest (last) line is always kept, even when it alone is over
// the cap. Pure.
QList<QByteArray> dropOldestToCap(QList<QByteArray> lines, qint64 capBytes);

// Append `line` to the ledger at `path`: lock, read, append, `evict`, rewrite.
// The lock (ANTS-1989) stops a second Ants instance's append from being lost
// to the last rename. Callers may run on the GUI thread, so the lock waits
// only ConfigWriteLock::kGuiTimeoutMs and then proceeds best-effort (ANTS-5105):
// a rare race beats losing the record. Returns false, writing nothing, when the
// file exists but cannot be read, so its lines are not replaced by this one
// (ANTS-6470, ANTS-6785).
using Evict = std::function<QList<QByteArray>(QList<QByteArray>)>;
bool appendLine(const QString &path, const QByteArray &line, const Evict &evict);

}  // namespace JsonlFile
