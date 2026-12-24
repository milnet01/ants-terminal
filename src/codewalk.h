#pragma once

// The source files a code-reading verb looks at (ANTS-5785, 5786, 5787):
// `paths[]` under the project root resolved into files, with tests and
// generated files left out unless asked for. Shared so the readability
// verbs agree on what "the code" is. Its own translation unit, outside
// ANTS_RC_SOURCES_REL, so a test links it without RemoteControl.

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <functional>

namespace CodeWalk {

inline constexpr int kMaxFiles = 20000;
// ANTS-6501 — every caller reads a file whole, so a larger one is left out
// and counted in skippedTooLarge. A caller that reads re-checks the limit,
// since a file can grow after the walk.
inline constexpr qint64 kMaxFileBytes = qint64(2) * 1024 * 1024;

struct Options {
    bool includeTests = false;
    bool includeGenerated = false;
    bool includeStyles = false;   // a directory walk also reads isStyleSheet() files
    QStringList exclude;          // globs whose files are left out, named or walked
};

struct Result {
    QJsonObject refusal;      // non-empty: {ok:false, code, error}; nothing else is set
    QStringList files;        // canonical absolute paths, sorted
    int skippedTests = 0;
    int skippedGenerated = 0;
    int skippedTooLarge = 0;  // over kMaxFileBytes, named or walked
    int skippedExcluded = 0;  // matched Options::exclude
    bool truncated = false;   // stopped at kMaxFiles
};

// `paths` holds files or directories, project-relative or absolute, each
// checked by PathValidation (bad_path); a non-string entry refuses bad_args.
// Empty: the project's source_roots (.ants/project.json), else `src`, else the
// root. A directory is walked for files CodebaseIndex indexes, pruning
// isNoiseDir names and what git ignores. A file named directly is kept
// whatever its kind. `verb` names the caller in a refusal.
Result collect(const QString &rootCanonical, const QJsonArray &paths,
               const Options &opts, const QString &verb);

// ANTS-7443 — the one walk of a directory under a project root, shared by
// collect(), find_sources and codebase_index. Returns the root-relative paths
// of the files `keep` accepts, depth first in name order. It never follows a
// symlink or descends a directory ProjectSettings::isNoiseDir names, and no
// "./" leads a path, whatever `dir` is. With `limit` >= 0 it stops once that
// many files are kept.
using KeepFile = std::function<bool(const QFileInfo &fi, const QString &relPath)>;
QStringList walkTree(const QString &rootCanonical, const QString &dir, const KeepFile &keep,
                     int limit = -1);

// The walking verbs' shared arguments: `paths`, `exclude`, `include_tests` and
// `include_generated`, read from `args` and handed to collect(). An `exclude`
// that is not an array of strings refuses bad_args; its globs read as
// ProjectSettings::isGeneratedPath's do.
Result collectFromArgs(const QString &rootCanonical, const QJsonObject &args,
                       const QString &verb, bool includeStyles = false);

// ANTS-7869 — by suffix: a stylesheet, and a page or component whose markup can
// hold <script> and <style> blocks.
bool isStyleSheet(const QString &fileName);
bool isMarkupPage(const QString &fileName);

// ANTS-4120 — the generated-file predicate, by file name: Qt's moc_/ui_/qrc_
// outputs, shader byte arrays, protobuf, flex/bison, minified web files and
// `*_generated.<ext>`.
// The one copy of the list; every caller uses it.
bool isGeneratedSource(const QString &fileName);

// True for a test file: a path component named tests, test, __tests__ or
// spec, a path under the project's declared test_roots, or a name shaped
// test_*, *_test.*, *_tests.*, *.test.* or *.spec.*. `relPath` is
// root-relative with forward slashes.
bool isTestPath(const QString &relPath, const QStringList &testRoots);

// The envelope fields every readability verb reports beside its result, so
// an empty answer says what it looked at (mcp-tools.md step 5a).
QJsonObject scannedSummary(const Result &r);

} // namespace CodeWalk
