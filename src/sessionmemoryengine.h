// ANTS-1283 — per-cwd MCP session-memory key-value store. Backed by
// ~/.cache/ants-terminal/mcp-state/<cwd-hash>.json. Lives in
// ants_core_lib (Qt6::Core only). See docs/specs/ANTS-1283-session-memory-mcp-key-value.md.

#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include <functional>

namespace SessionMemoryEngine {

constexpr qint64 kMaxStoreBytes = 100 * 1024;   // INV-2 — 100 KiB total cap
constexpr qint64 kMaxValueBytes =  16 * 1024;   // INV-8 — 16 KiB per value
constexpr int    kMaxKeyLength  = 64;           // INV-7 — key length
// Indie-review-2026-05-14 lane-5 HI-4: cap distinct-key count. Byte
// caps don't bound the QJsonObject member count, which dominates the
// List-op O(n log n) sort cost. 1024 is comfortably above realistic
// use yet well below worst-case pressure.
constexpr int    kMaxStoreKeys  = 1024;

enum class Op { Get, Set, Delete, List };

struct OpResult {
    bool        ok            = false;
    QString     code;          // empty on success; see spec § 2.3 otherwise
    QString     error;
    QString     op;            // echo of the op for the caller
    QString     key;
    bool        found         = false;
    QJsonValue  value;
    qint64      bytesWritten  = 0;
    qint64      totalBytes    = 0;
    QJsonArray  keys;          // [{key, bytes}, ...] for List
    QString     path;          // absolute path to the store file
};

QString cwdHash(const QString &absoluteCwd);
QString defaultBaseDir();
QString storePathFor(const QString &cwd, const QString &baseDirOverride = {});

bool        parseOp(const QString &raw, Op *out);
bool        isValidKey(const QString &key);
// `*unreadableOut` is true when the file is there but could not be read: the
// empty result then says nothing about what is stored (ANTS-8094).
QJsonObject loadStore(const QString &path, bool *corruptOut = nullptr,
                      bool *unreadableOut = nullptr);
// ANTS-1364 — accepts pre-serialized bytes so callers that already
// hold them (cap-check call sites) avoid a redundant
// QJsonDocument(store).toJson(Compact). Pre-fix signature took a
// QJsonObject and serialized internally, doubling the work.
QString     saveStore(const QString &path, const QByteArray &body);
qint64      serializedSize(const QJsonObject &store);
qint64      serializedSize(const QJsonValue &value);

// ANTS-1823 — locked read-modify-write. Loads the store at `path`, hands
// it to `mutator`, and (when the mutator returns true) writes it back
// once — all under an advisory cross-process lock so two concurrent
// same-cwd sessions can't last-writer-wins-drop each other's keys.
// `mutator` returns true to request a write, false for a read-only pass
// (no write, no lock contention beyond the load). The only place the
// store-level caps are enforced (kMaxStoreKeys / kMaxStoreBytes → code
// "cap_exceeded"); on save failure → code "io_error". The lock is
// best-effort: if it can't be taken within the timeout the cycle still
// runs (degrading to the pre-fix last-writer-wins), so the tool never
// wedges on a stuck holder. OpResult carries ok / code / error / path /
// totalBytes only.
OpResult    mutateLocked(const QString &path,
                         const std::function<bool(QJsonObject &)> &mutator);

OpResult    execute(const QString &cwd, Op op,
                    const QString &key, const QJsonValue &value,
                    const QString &baseDirOverride = {});

}  // namespace SessionMemoryEngine
