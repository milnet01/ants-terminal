// Finding a checkout's git folder without running git: the repo root above a
// directory, the git directory a `.git` entry names, and the checked-out
// branch. Used by the status bar's branch chip (mainwindow.cpp), its
// repo-visibility badge (mainwindow_repo.cpp), rcGitDirOf (ANTS-6187) and the
// refusals that keep a worktree from writing the shared roadmap (ANTS-4907).
#pragma once

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QString>

namespace GitRepo {

// The nearest directory at or above `start` holding a `.git` entry, a
// directory or a worktree's file; empty when there is none.
inline QString rootOf(const QString &start) {
    if (start.isEmpty()) return {};
    QDir d(start);
    while (true) {
        if (QFileInfo::exists(d.filePath(QStringLiteral(".git"))))
            return d.absolutePath();
        if (!d.cdUp()) return {};
    }
}

// The git directory a `.git` path names: the path itself for a directory; for
// a worktree's or submodule's `.git` FILE, its `gitdir:` line, resolved against
// the file's own directory. Empty when the file holds no gitdir.
inline QString gitDirOf(const QString &dotGit) {
    const QFileInfo gi(dotGit);
    if (!gi.isFile()) return dotGit;
    QFile f(dotGit);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    const QString first = QString::fromUtf8(f.readLine(8192)).trimmed();
    static const QLatin1String kGitdir("gitdir:");
    if (!first.startsWith(kGitdir)) return QString();
    const QString gitDir = first.mid(kGitdir.size()).trimmed();
    if (gitDir.isEmpty()) return QString();
    // git may write it relative to the file's directory.
    return QDir(gi.absolutePath()).absoluteFilePath(gitDir);
}

// The canonical main checkout `dir` is a linked worktree of; empty when it is
// not one. A worktree's `.git` is a FILE naming <main>/.git/worktrees/<name>.
inline QString linkedMainCheckout(const QString &dir) {
    const QString dotGit = dir + QStringLiteral("/.git");
    if (!QFileInfo(dotGit).isFile()) return {};   // ordinary checkout, or no repo
    const QString gitDir = gitDirOf(dotGit);
    if (gitDir.isEmpty()) return {};
    QDir common = QFileInfo(gitDir).dir();
    if (common.dirName() != QStringLiteral("worktrees")) return {};
    // ANTS-6643 — git writes the worktree's own `.git` path back into
    // <gitDir>/gitdir. Without that match, a `.git` file unpacked from an
    // archive could claim any project and key this folder's writes to it.
    QFile back(gitDir + QStringLiteral("/gitdir"));
    if (!back.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
    const QString backRef = QFileInfo(QDir(gitDir).absoluteFilePath(
        QString::fromUtf8(back.readLine()).trimmed())).canonicalFilePath();
    if (backRef.isEmpty() || backRef != QFileInfo(dotGit).canonicalFilePath()) return {};
    if (!common.cdUp()) return {};                // <main>/.git
    return QFileInfo(QFileInfo(common.absolutePath()).absolutePath()).canonicalFilePath();
}

// The canonical root of the linked worktree of `mainRoot` that holds `folder`;
// empty when there is none. A repository inside the worktree, a submodule say,
// is walked out of.
inline QString worktreeHolding(const QString &folder, const QString &mainRoot) {
    if (mainRoot.isEmpty())
        return {};
    for (QString root = GitRepo::rootOf(folder); !root.isEmpty();) {
        if (GitRepo::linkedMainCheckout(root) == mainRoot)
            return QFileInfo(root).canonicalFilePath();
        QDir above(root);
        root = above.cdUp() ? GitRepo::rootOf(above.path()) : QString();
    }
    return {};
}

// The branch checked out at or above `start`, or the first seven characters
// of a detached HEAD's commit; empty outside a repository, and where HEAD
// holds neither. A reftable repository keeps no branch in this file: its HEAD
// always reads `ref: refs/heads/.invalid`.
inline QString branchOf(const QString &start) {
    const QString root = rootOf(start);
    if (root.isEmpty()) return {};
    const QString gitDir = gitDirOf(root + QStringLiteral("/.git"));
    if (gitDir.isEmpty()) return {};
    // The GUI thread reads this in any folder the user enters: a pipe would
    // block it, and a link to a device would never end.
    QFile head(gitDir + QStringLiteral("/HEAD"));
    if (!QFileInfo(head).isFile() || !head.open(QIODevice::ReadOnly)) return {};
    const QString ref = QString::fromUtf8(head.read(4096)).trimmed();
    if (ref.startsWith(QLatin1String("ref: refs/heads/"))) {
        const QString branch = ref.mid(16);
        return branch == QLatin1String(".invalid") ? QString() : branch;
    }
    // A detached HEAD is a whole commit id, SHA-1 or SHA-256.
    static const QRegularExpression kCommit(
        QStringLiteral("\\A(?:[0-9a-f]{40}|[0-9a-f]{64})\\z"));
    return kCommit.match(ref).hasMatch() ? ref.left(7) : QString();
}

}  // namespace GitRepo
