// ANTS-7900 — the project file map: every file git lists in a project with its
// size, line count and what it is for, as a folder tree with totals.
// FileMapDialog shows it.

#pragma once

#include <QString>
#include <QVector>
#include <QtGlobal>

#include <atomic>
#include <memory>
#include <vector>

class QFile;

namespace FileMap {

struct Entry {
    QString path;        // relative to the project folder
    qint64 bytes = -1;   // -1: not a regular file, or unreadable
    qint64 lines = -1;   // -1: no count (as above, binary, or too large)
    QString purpose;     // one line, from the file itself (filepurpose.h)
};

struct Listing {
    QVector<Entry> files;
    QString error;    // set: nothing could be listed, and why
    QString notice;   // set: the listing stopped early, and why
    int askedOfGit = 0;    // files whose lines git's copy was read for
    int filesOpened = 0;   // files read from the project folder itself
};

// Lists and measures the files under `root`, a git working tree: tracked and
// new ones, not ignored ones. An unchanged file's lines are counted from git's
// copy of it and remembered (ANTS-8102); the others are read. Slow, so call it
// on a worker; setting `stop` ends it early.
Listing read(const QString &root, const std::atomic_bool &stop);

// The lines in the open file `f`, an unterminated last one included. -1 for a
// binary file (a NUL in the first chunk) and one over the size limit.
qint64 countLines(QFile &f);

// A file or folder. A folder's numbers are the totals below it; `lines` and
// `bytes` are -1 only on a file that has none.
struct Node {
    QString name;
    bool folder = false;
    qint64 bytes = -1;
    qint64 lines = -1;
    QString purpose;     // a file's
    int files = 0;
    Node *parent = nullptr;
    int row = 0;         // its place among parent->children
    std::vector<std::unique_ptr<Node>> children;
};

// The folder tree of `files`; the returned node is the project folder.
std::unique_ptr<Node> tree(const QVector<Entry> &files);

enum class SortBy { Name, Lines, Bytes, Files, Purpose };

// Sorts every folder in the tree. Folders always come before files. By lines,
// files with no count come after those with one, by size among themselves. By
// purpose, files without one come last.
void sort(Node &root, SortBy by, bool descending);

}  // namespace FileMap
