// ANTS-1057 — starts a project from a template folder: copies it, fills in its
// {{NAME}} blanks, makes the git repository, turns on the template's hooks,
// registers the project with the Ants MCP tools and makes the first commit.
// The start-project skill does the same steps through Claude; here no model
// runs. Contract: tests/features/new_project/spec.md.
//
// Blocking: create() runs git, the template's hook script and ants-mcpd, so
// the dialog calls it on a worker thread.
#pragma once

#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

namespace ProjectTemplate {

struct Template {
    QString label;
    QString dir;
};

// The templates this computer has: the user's own (~/.claude/skeleton/files),
// then the starter project Ants ships in the workflow pack.
QList<Template> known(const QStringList &packDirs);

// A template with more files and folders, or more bytes, than this is refused:
// the folder picked was probably not a template, and the window reads it whole.
inline constexpr int kMaxFiles = 2000;
inline constexpr qint64 kMaxBytes = 32 * 1024 * 1024;

// The blanks `templateDir` asks for that Ants cannot fill itself, sorted.
// `error` is set when the folder cannot be used as a template.
QStringList blanksToAsk(const QString &templateDir, QString *error);

// Why `name` cannot name a project, or `prefix` its roadmap ids; empty when
// it can. The name is also the folder's name.
QString nameProblem(const QString &name);
QString prefixProblem(const QString &prefix);
// Why no project can be made at `targetDir`: something is there already.
QString targetProblem(const QString &targetDir);
// LocalWebServer → LWS, finbreak → FINB. May be empty.
QString suggestedPrefix(const QString &name);

struct Request {
    QString templateDir;            // empty: make an empty folder and stop
    QString targetDir;              // must not exist, or be an empty folder
    QString name;
    QString idPrefix;
    QMap<QString, QString> blanks;  // blanksToAsk's names → the user's answers
    QString mcpd;                   // the ants-mcpd to run; empty: skip that step
    int stepTimeoutMs = 120'000;    // each program run; a hook may run a whole check
};

struct Result {
    QString error;       // why there is no project; empty on success
    QStringList notes;   // steps that did not work, in plain words
};

Result create(const Request &request);

}  // namespace ProjectTemplate
