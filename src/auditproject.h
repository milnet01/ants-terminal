// ANTS-7974 — what a project is made of, so the audit window offers only the
// checks that fit it: its files less third-party and generated ones, its
// languages with their share of the bytes, and the manifests it holds. The
// tables are the ones Hearth's audit window uses, in its
// docs/audit-checks-by-language.md; change them there first. Qt6::Core only.

#pragma once

#include "projectsettings.h"  // QuietRule

#include <QList>
#include <QString>
#include <QStringList>

struct Finding;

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
    // ANTS-7977 — AuditEngine::skippedPathEre with the project's audit_skip,
    // the rules its owner does not want shown, and the languages the owner
    // adds or drops: .ants/project.json.
    QString skipEre;
    QList<ProjectSettings::QuietRule> quietRules;
    QStringList ownerAdds;
    QStringList ownerRemoves;

    bool has(const QString &language) const;
    // The files in any of `names`.
    int filesIn(const QStringList &names) const;
};

// Reads `projectPath`: git's file list in a repository (tracked, and new files
// not ignored), else every file below it. Links are left out. Bounded, but it
// waits on git and the disk, so a GUI caller runs it on a worker.
Detection detect(const QString &projectPath);

// ANTS-7977 — `d` with the owner's languages applied: what the checks go by.
// An added language with no file has none and 0 bytes; percents stay as found.
Detection withOwnerLanguages(Detection d);

// ANTS-8101 — whether one of `rules` names the finding's check, by its id or
// its tool, and the rule. A tool's rule is read where the tool prints it: the
// message's first word, or in brackets at its end.
bool isQuiet(const Finding &f, const QList<ProjectSettings::QuietRule> &rules);

// True for a name in detect()'s table.
bool isLanguage(const QString &name);

// The extensions of `names`, or of every language when empty. ".h" counts
// for both "c" and "c++".
QStringList extensions(const QStringList &names = {});

// A language's name as people write it: "TypeScript".
QString displayName(const QString &language);

}  // namespace AuditProject
