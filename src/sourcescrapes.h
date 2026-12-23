#pragma once

// source_scrapes (ANTS-5602) — the tests that read a given source file as
// text, and the strings each looks for in it, so a refactor knows which
// tests it breaks without running the suite. Contract:
// tests/features/mcp_source_scrapes/spec.md. Its own translation unit so a
// test links it without RemoteControl (docs/standards/mcp-tools.md § Tests).

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

#include <functional>

namespace SourceScrapes {

// What a test file can read: tokens naming files, tokens naming directories
// (a source-shaped literal beside one names a file under it), and helper
// functions whose return reads files. Paths are root-relative.
struct Readers {
    QHash<QString, QStringList> fileTokens;
    QHash<QString, QString> dirTokens;
    QHash<QString, QSet<QString>> helpers;
};

struct Anchor {
    QString test;      // "Suite.Name" in C++, the test function in Python, the
                       // describe/it/test titles joined by " > " in JavaScript;
                       // empty outside a test
    int line = 0;
    QString anchor;    // the literal's text as written between its quotes
    bool regex = false;
    QSet<QString> paths;
};

struct Read {
    QString test;
    int line = 0;
    QString via;       // the token, helper or literal that reads
    QSet<QString> paths;
    bool walk = false; // ANTS-6782 — a glob or os.walk listing, which pins no text
};

// ANTS-6777 — a read whose file the scanner could not tell: a literal naming
// several files, or a directory token joined to a variable.
struct UnresolvedRead {
    int line = 0;
    QString via;
    QSet<QString> paths;   // the files it may read, or the one directory
};

struct FileResult {
    QList<Anchor> anchors;
    QList<Read> reads;
    QList<UnresolvedRead> unresolvedReads;
    QList<QSet<QString>> unresolved;   // the paths of each anchor that is a variable
    bool cutShort = false;   // ANTS-6628 — an unclosed raw string ended the read early
};

// Functions in `text` whose return reads a path, added to `r->helpers`. Run
// over the shared headers before analysing any test file.
void collectHelpers(const QString &text, Readers *r);

// Every anchor and direct read in one test file. `existing(rel)` says
// whether a root-relative file exists, for the directory-token rule.
// `fileDirs` are directories this file's own literals resolve under, as a
// directory token's do (ANTS-6292: fileRelativeDirs).
// `listFiles` lists what a directory iterator over a directory token reads.
// ANTS-6374 — `byName` gives the project files a literal such as "/r_mesh.c"
// or "m_menu.c" could name (paths equal to it or ending in "/" + it); a
// literal glued to an ALL-CAPS macro, or passed alone to a function this file
// defines, is a read of the one file it names.
using ByName = std::function<QStringList(const QString &literal)>;
// Files under a root-relative directory matching a glob, as root-relative paths.
using ListFiles = std::function<QStringList(const QString &dir, const QString &glob, bool recurse)>;
FileResult analyse(const QString &text, const Readers &r,
                   const std::function<bool(const QString &)> &existing,
                   const QStringList &fileDirs = {}, const ByName &byName = {},
                   const ListFiles &listFiles = {});

// The whole call below the resolved project root: the envelope, or a
// refusal {ok:false, code, error}.
QJsonObject run(const QString &rootCanonical, const QJsonObject &args);

} // namespace SourceScrapes
