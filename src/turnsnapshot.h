// ANTS-5171 — remembers how a project's files looked before each Claude step,
// and puts them back: deleted, new and shell-changed files included.
//
// Everything here waits for git, so the terminal calls it from a worker. The
// copies live in a private store (turnstore.h), never in the project's .git.
//
// Contract: docs/specs/ANTS-5171-undo-claude-step.md.
#pragma once

#include <QByteArray>
#include <QList>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>

namespace turnsnapshot {

// The files as they were at one moment: before a step, or before a restore.
struct Snapshot {
    QString id;       // empty: none
    QString session;  // Claude's session id; before a restore, what that went back to
    qint64 ms = 0;    // when the prompt was sent, or the restore ran
    // These two are known once a plan is made from it.
    QString head;                    // the commit checked out then, or empty
    QMap<QString, QString> skipped;  // path, reason; a path ending in / covers what is under it
};

enum class Change { ComesBack, ChangesBack, IsRemoved };

struct Row {
    QString path;
    Change change = Change::ChangesBack;
    QString why;  // empty: can be restored; else a reason as in Snapshot::skipped
};

struct Plan {
    Snapshot from;
    QString root;  // the project's own folder, canonical; row paths start there
    QString head;  // the commit checked out now
    QString seen;  // the files as they were when the plan was made
    QList<Row> rows;
    // Where `from` was kept before a restore: the paths that restore changed and
    // that are still as it left them, or gone.
    QSet<QString> restored;
    QString error;
};

struct Outcome {
    QString undone;  // the Snapshot of before this restore; empty when no file was written
    QString error;   // empty: it worked
};

// The `session` of a Snapshot kept before a restore.
inline const QString kOfStep = QStringLiteral("step");        // it went back to before a step
inline const QString kOfRestore = QStringLiteral("restore");  // it put another restore back

// The hook's half. `cwd` is any folder of the project. The budget covers
// everything, the wait for another snapshot included.
enum class Taken { Yes, NotHere, Paused, TimeUp, Failed };
struct Taking {
    QString cwd;
    QString session;
    qint64 ms = 0;
    int budgetMs = 4000;
};
struct TakeResult {
    Taken taken = Taken::Failed;
    bool pruneDue = false;
};
TakeResult take(const Taking &what);

// Reads a UserPromptSubmit payload; nothing for a helper's prompt or one
// that names no session or folder.
Taking fromHookPayload(const QByteArray &json, qint64 nowMs);

// Drops what no snapshot needs any more. Run once a day, apart from the hook.
void prune(const QString &root, qint64 nowMs);

// The window's half. `root` is any folder of the project.
struct Kept {
    QList<Snapshot> steps, restores;  // newest first
    bool paused = false;              // this project took too long, so few copies are made
    QString error;
};
Kept kept(const QString &root, qint64 nowMs);
Plan plan(const QString &root, const Snapshot &from);
Outcome restore(const QString &root, const Plan &plan, const QStringList &paths);

// § 2.4: the snapshot taken before step `index` of one chat; its id is empty
// when there was none. Steps are oldest first.
struct StepTimes {
    qint64 startedMs = 0;
    qint64 firstCallMs = 0;  // 0: the step made no call
    qint64 lastCallMs = 0;
};
Snapshot before(const QList<Snapshot> &snapshots, const QString &session,
                const QList<StepTimes> &steps, qsizetype index);

// Called between a restore's checks and its first write. Tests only.
extern void (*g_beforeWriteForTest)();

}  // namespace turnsnapshot
