// Blocking Git operations for the two branch dialogs. See tests/features/worktree_session/spec.md.
#pragma once

#include <QStringList>

namespace WorktreeSession {

struct Start {
    QString root, mainRoot, base, suggestion, error;
    bool dirty = false;
};

Start prepare(const QString &folder);
QString folderFor(const Start &plan, QString branch);
QString problem(const Start &plan, const QString &branch);
QString create(const Start &plan, const QString &branch);

struct State {
    QString root, mainRoot, branch, base, error;
    QString baseRoot;
    bool locked = false;
    int ahead = 0;  // -1 when the starting branch no longer exists
    int changes = 0;
    QStringList ignored;
    QByteArray ignoredPaths;  // the full list behind the shortened warning
};

State inspect(const QString &folder);
bool inUse(const State &state, const QStringList &shells);
QString merge(const State &shown);

struct Removal {
    QString error;
    QString note = {};
    bool confirm = false;
    bool removed = false;
};

// Confirmation covers only the ignored paths in the warning the user saw.
Removal removeFolder(const State &shown, const QStringList &shells, bool confirmed = false);

}  // namespace WorktreeSession
