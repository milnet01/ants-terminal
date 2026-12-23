// ANTS-4909 — a linked git worktree as `git worktree add` leaves one: the
// checkout's `.git` file and the main repository's `gitdir` name each other.
// No git runs, so there is no commit and no branch behind it.
#pragma once

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>

namespace ants_test {

// Writes `text` to `path`, creating its folders.
inline bool writeTextFile(const QString &path, const QString &text) {
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    const QByteArray bytes = text.toUtf8();
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
}

// Makes `path` a linked worktree of the checkout at `mainRoot`. Returns its
// canonical path, or an empty string when a file could not be written.
inline QString addLinkedWorktree(const QString &mainRoot, const QString &path) {
    const QString admin = mainRoot + QStringLiteral("/.git/worktrees/")
        + QFileInfo(path).fileName();
    if (!writeTextFile(path + QStringLiteral("/.git"), QStringLiteral("gitdir: %1\n").arg(admin))
        || !writeTextFile(admin + QStringLiteral("/gitdir"), path + QStringLiteral("/.git\n")))
        return {};
    return QFileInfo(path).canonicalFilePath();
}

}  // namespace ants_test
