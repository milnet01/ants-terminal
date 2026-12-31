// Splits a change into blocks that Review Changes can keep or undo one by one,
// and writes them back with a copy saved first.

#pragma once

#include <QByteArray>
#include <QStringList>

namespace diffblocks {

struct Block {
    QString path;
    qsizetype line = 0;   // header line in the displayed diff, from zero
    QByteArray header;
    QByteArray text;
    QByteArray unstaged;   // this file's index-to-worktree diff at review time
    bool kept = false;
};

// Shared git options for the displayed diff and the fresh reads before a write.
QStringList diffArgs();

// Pair complete HEAD blocks with their working lines in the zero-context diff.
QList<Block> split(const QByteArray &head, const QByteArray &unstaged,
                   bool cut = false, bool unstagedCut = false);

enum class Action { Keep, Unkeep, Undo };

struct Copy {
    QString path;
    QString file;
    QByteArray patch;        // working file, also saved as .patch
    QByteArray indexPatch;   // empty when the block was not staged
};

struct Result {
    QList<Copy> copies;
    QString error;
    qsizetype undone = 0;
};

// Private directory for a repository's whole-file copies and patches.
QString copyFolder(const QString &root);

// These calls wait for git. Run them on a worker with the repository root.
Result change(const QString &root, const Block &block, Action action);
Result undoAll(const QString &root, const QList<Block> &blocks);
QString putBack(const QString &root, const QList<Copy> &copies);

}  // namespace diffblocks
