// ANTS-7974 — what a project is made of, so the audit window offers only the
// checks that fit it: its files less third-party and generated ones, its
// languages with their share of the bytes, and the manifests it holds. The
// tables are the ones Hearth's audit window uses, in its
// docs/audit-checks-by-language.md; change them there first. Qt6::Core only.

#pragma once

#include <QList>
#include <QString>
#include <QStringList>

namespace AuditProject {

struct Language {
    QString name;       // GitHub Linguist's name in lower case: "typescript", "c++"
    int     files = 0;  // 0 when only a tsconfig.json says so
    qint64  bytes = 0;
    int     percent = 0;  // of every detected language's bytes, rounded
};

struct Detection {
    QList<Language> languages;  // largest first
    // "npm", "cargo", "go" (each manifest in the top folder, where its tool
    // runs), "cmake", "qmake", "docker", "terraform" (anywhere).
    QStringList facets;
    int  fileCount = 0;
    bool partial = false;  // the project holds more files than were read

    bool has(const QString &language) const;
    // The files in any of `names`.
    int filesIn(const QStringList &names) const;
};

// Reads `projectPath`: git's file list in a repository (tracked, and new files
// not ignored), else every file below it. Links are left out. Bounded, but it
// waits on git and the disk, so a GUI caller runs it on a worker.
Detection detect(const QString &projectPath);

// The extensions of `names`, or of every language when empty. ".h" counts
// for both "c" and "c++".
QStringList extensions(const QStringList &names = {});

// A language's name as people write it: "TypeScript".
QString displayName(const QString &language);

}  // namespace AuditProject
