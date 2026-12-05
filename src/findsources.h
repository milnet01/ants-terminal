// ANTS-1636 — find_sources: topic-to-files discovery for subsystems
// that may not be in the parsed Module map. Pure function unit; no
// QProcess, no Qt::Widgets. Caller passes a project root + a free-text
// topic; returns a ranked file list with role/evidence per entry.
//
// Design constraints:
//   - O(files) walk over the declared source_roots + test_roots
//     (default src/ + tests/) — find_sources is for source code, not
//     docs/, packaging/, etc.
//   - Per-file content scan capped to a small byte budget so the tool
//     stays cheap on large source files (the goal is "where might
//     this be", not "exhaustive grep").
//   - No external subprocess. ripgrep is fast but layering its
//     timeout / SIGKILL / stderr handling adds 200+ lines of QProcess
//     scaffolding for a tool that searches at most a few MB of text.

#ifndef ANTS_FINDSOURCES_H
#define ANTS_FINDSOURCES_H

#include <QString>
#include <QStringList>
#include <QVector>

namespace FindSources {

struct FileHit {
    QString     path;        // project-relative ("src/foo.cpp")
    int         score = 0;   // higher = more relevant
    QString     role;        // "impl" | "header" | "test"
    QStringList evidence;    // human-readable hit explanations (≤ 3)
};

struct Result {
    QVector<FileHit> files;
    QStringList      unmatchedTerms;  // input tokens with zero file hits
    int              filesScanned = 0;
    bool             truncated = false;
    // ANTS-5103 — the candidate walk stopped at Options::maxFiles.
    bool             walkCapped = false;
};

struct Options {
    int maxResults     = 20;          // INV-3 default cap
    int contentByteCap = 256 * 1024;  // INV-4 per-file scan budget
    int maxResultsHard = 100;         // INV-3 hard cap (server clamp)
    // ANTS-5103 — files scanned per call; the rest are left out and
    // Result::walkCapped says so. A cold scan of a large tree was ~52 s.
    int maxFiles       = 20000;
};

// ANTS-6824 — a file's role, the one rule find_sources and codebase_index
// share: "test" when CodeWalk::isTestPath says so (a declared test root, a
// tests/ test/ __tests__/ spec/ directory, or a test-shaped file name,
// ANTS-7285); else "header" for .h/.hpp/.hh/.hxx in any case; else "impl".
QString classifyRole(const QString &relPath, const QStringList &testRoots = {});

// Tokenise a free-text topic into search tokens. Splits on whitespace
// / punctuation; drops tokens shorter than 3 chars; drops `ANTS-NNNN`
// roadmap IDs (they shouldn't be searched literally). Exposed for the
// tests; findSources() calls it internally.
QStringList tokenise(const QString &topic);

// Expand a single token into all its likely casing/separator variants
// (lowercase, snake_case, camelCase, dropped-separator). De-duplicated;
// case-insensitive matching is the caller's job (the variants here are
// the filename needles and the content needles).
QStringList variantsForToken(const QString &token);

// Resolve a free-text topic to ranked source files under projectRoot.
// projectRoot must already be a canonical existing directory. Returns
// an empty Result on a bad root.
Result findSources(const QString &topic,
                   const QString &projectRoot,
                   const Options &opts = {});

// ANTS-3444a — pre-warm the OS page cache for the find_sources candidate
// set. Walks the SAME candidate set as findSources() and reads each
// candidate's first contentByteCap bytes into a throwaway buffer, pulling
// those pages into the OS cache so the session's first findSources() call
// reads warm instead of paying the ~50 s cold-disk cliff after a relaunch
// (52 s measured 2026-07-04). Reads only — no in-process cache, one reused
// buffer, so the page cache is the sole residency (OS-managed +
// self-evicting; zero process-heap budget). Returns the number of
// candidate files touched (findSources() scans at most maxFiles of
// them); 0 for a bad/rootless tree. Touches no shared state, so it is
// safe to run off the request thread.
int prewarm(const QString &projectRoot);

}  // namespace FindSources

#endif
