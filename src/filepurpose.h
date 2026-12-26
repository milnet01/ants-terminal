// ANTS-4914 — one line saying what a source file is for, taken from the comment
// it opens with. codebase_index and the File Map window show it.

#pragma once

#include <QByteArray>
#include <QString>

#include <functional>

namespace FilePurpose {

// How much of the start of a file fromHead needs.
constexpr int kHeadBytes = 4096;
constexpr int kMaxChars = 200;

// The first sentence of the opening comment in `head`, the start of the file
// named `path`: without comment marks, the file's own name, a leading item id
// or a licence notice, and cut at kMaxChars. A Markdown or HTML file gives its
// title.
// Empty when the file opens with no comment, or its language is not known.
QString fromHead(const QString &path, const QByteArray &head);

// The purpose to show for `path`, whose own line is `own`. A C or C++ source
// that has none, or only says "implementation" or "see foo.h", takes the line
// of the header beside it; `purposeOf` gives another file's own line, or empty.
QString resolved(const QString &path, const QString &own,
                 const std::function<QString(const QString &path)> &purposeOf);

}  // namespace FilePurpose
