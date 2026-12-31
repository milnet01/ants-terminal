// ANTS-1637 — codebase_index MCP tool: a pre-computed project structural map.
// Qt6::Core-only (only ranked mode runs Git, unless focus is supplied).
// Builds {symbols-per-file, lane→files} by walking
// the declared source_roots + test_roots (default src/ + tests/) and reusing FileOutline + SubsystemMap, caches the
// result to ~/.cache/ants-terminal/codebase-index/<hash>.json, and serves
// symbol / lane / file_path / topic / summary queries so a session stops re-deriving
// the project shape with grep / file_outline / CLAUDE.md reads.
//
// The thin cmdCodebaseIndex wrapper (remotecontrol.cpp) resolves the project
// root + the caller_cwd contract + PathValidation, then drives serve() here.
// See docs/specs/ANTS-1637-codebase-index-mcp-tool-pre.md.

#pragma once

#include <QFileInfo>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

namespace CodebaseIndex {

constexpr int    kIndexVersion    = 4;  // 4: each file's purpose
constexpr int    kMaxIndexFiles   = 5000;             // INV-11 file-count ceiling
constexpr qint64 kMaxCacheBytes   = 16 * 1024 * 1024; // INV-15 hard cache/heap ceiling
constexpr int    kMaxQuerySymbols = 2000;             // INV-14 lane= response cap
constexpr int    kMaxLaneDigestFiles = 400;           // ANTS-3468 lane-digest global cap
constexpr int    kMaxTopicFiles   = 60;               // topic= response cap

// A subset of FileOutline's symbol entry (signature dropped — INV/§2.1).
struct Symbol {
    QString name;   // qualified as FileOutline emits, e.g. "TestAuditEngine::foldIn"
    int     line = 0;
    QString kind;   // FileOutline's kind verbatim; FileOutline owns the vocabulary
};

struct FileEntry {
    QString         path;       // project-relative ("src/testauditengine.cpp")
    QString         language;   // FileOutline's `language` verbatim
    QString         role;       // "impl" | "header" | "test"
    QString         lane;       // "" when no lane resolves
    QString         purpose;    // the file's own line (filepurpose.h); "" when none
    int             lines = 0;
    qint64          mtimeMs = 0;
    QVector<Symbol> symbols;
};

struct Index {
    int                        version = kIndexVersion;
    QString                    rootCanonical;
    qint64                     generatedAtMs = 0;
    qint64                     mapSourceMtimeMs = 0;  // docs/subsystems.md|CLAUDE.md mtime
    QVector<FileEntry>         files;            // source roots, then test roots, each sorted
                                               // (.ants/project.json, else src/ and tests/)
    QMap<QString, QStringList> laneToFiles;      // lane → [relative paths], each list sorted
    bool                       filesTruncated = false;
};

struct Options {
    int    maxIndexFiles      = kMaxIndexFiles;
    qint64 maxCacheBytes      = kMaxCacheBytes;
    int    maxQuerySymbols    = kMaxQuerySymbols;
    int    maxLaneDigestFiles = kMaxLaneDigestFiles;  // ANTS-3468
    int    maxTopicFiles      = kMaxTopicFiles;
};

// At most one member non-empty: that one picks the filter; none → summary;
// query() rejects ≥2 non-empty with bad_args.
struct QueryParams {
    QString symbol;
    QString lane;
    QString filePath;   // project-relative (validated by the handler)
    QString topic;      // words to find in the files' purposes and paths (ANTS-4914)
    // ANTS-3468 — summary-only opt-in: emit a compact per-lane `source_files`
    // digest (non-test paths, sorted, globally capped) so the session_orient
    // bundle's first-call map is navigable. Ignored under a selector.
    bool    laneFiles = false;
};

struct StaleSet {
    QStringList changed, added, removed;
    bool        mapSourceChanged = false;
    bool        any() const {
        return mapSourceChanged || !changed.isEmpty() || !added.isEmpty()
            || !removed.isEmpty();
    }
};

// True iff a lowercased file suffix is one the index walk admits (the
// C/C++/brace/script family — ANTS-2148/2150). Exported (ANTS-2161) so the
// settings-suggestion detector counts source files by the SAME rule the
// index admits by; single-sourced here. walkSubtree and detect reach it
// through isIndexableFile below.
bool isIndexableSuffix(const QString &suffixLower);

// True iff the index walk admits this file: an indexable suffix, or an
// executable with no suffix whose shebang names Python or a shell
// (ANTS-4963). Reads the first line only in that second case. Callers:
// walkSubtree + detect, as for isIndexableSuffix.
bool isIndexableFile(const QFileInfo &fi);

// mtime (ms) of the canonical lane-map source (docs/subsystems.md when
// present, else CLAUDE.md) for `rootCanonical`; 0 if neither exists.
qint64 mapSourceMtimeMs(const QString &rootCanonical);

// Cold build over the declared source + test roots (indexed-suffix set), one
// FileOutline pass per file, lane assignment + laneToFiles inversion. Stops
// at maxIndexFiles or maxCacheBytes (filesTruncated). generatedAtMs injected.
Index build(const QString &rootCanonical, qint64 generatedAtMs,
            const Options &opts = {});

// changed/added/removed deltas vs `prev` plus a map-source-mtime change.
StaleSet staleFiles(const Index &prev, const QString &rootCanonical,
                    qint64 currentMapSourceMtimeMs);

// Re-outline only changed+added files, drop removed, reuse prev symbols for
// untouched files, re-derive laneToFiles. *refreshedOut = changed+added count.
Index refresh(const Index &prev, const QString &rootCanonical,
              qint64 generatedAtMs, qint64 currentMapSourceMtimeMs,
              const Options &opts, int *refreshedOut);

// Build the response envelope (without the dispatcher-injected etag) for one
// query against an in-memory index. refreshedFiles + cachePath ride the meta
// block. ≥2 selectors → bare {ok:false, code:bad_args}.
QJsonObject query(const Index &idx, const QueryParams &params,
                  int refreshedFiles, const QString &cachePath,
                  const Options &opts = {});

QJsonObject toJson(const Index &idx);
Index       fromJson(const QJsonObject &obj);

// ~/.cache/ants-terminal/codebase-index/<cwdHash(root)>.json.
QString cachePathFor(const QString &rootCanonical);

// Orchestrate load → refresh → write-back → query. Cold-builds when the cache
// is absent / unparseable / version- or root-mismatched. nowMs injected for
// testability; cachePathOverride empty → cachePathFor(root).
QJsonObject serve(const QString &rootCanonical, qint64 nowMs,
                  const QueryParams &params, const Options &opts = {},
                  const QString &cachePathOverride = {});

// Serve mode=ranked on the MCP worker, with its own identifier cache.
QJsonObject ranked(const QString &rootCanonical, const QJsonObject &args,
                   const QString &cachePathOverride = {});

}  // namespace CodebaseIndex
