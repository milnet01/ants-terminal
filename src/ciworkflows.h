#pragma once

// ci_report (ANTS-6399) — the workflow files' budgets and the keys its
// file-read checks need, read line by line from the working tree, or from a
// run's commit in the local clone (ANTS-6417). No YAML
// library: a value it cannot read is unknown and listed in `unread`, never a
// guess (spec § 4.4, INV-3). Contract: docs/specs/ANTS-6399-ci-report-verb.md.

#include <QHash>
#include <QJsonArray>
#include <QJsonValue>
#include <QList>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

namespace CiWorkflows {

struct Step {
    QString name;           // `name:`, empty when absent
    QString uses;
    QString run;            // single line, or a `|`/`>` block joined by \n
    QString ifExpr;
    QString cacheKey;       // `with: key:`
    QString cachePath;      // `with: path:` (ANTS-6739)
    QStringList envKeys;
    double budgetMin = -1;  // smaller of timeout-minutes and a leading shell guard; -1 unknown
    // ANTS-8000 — on a step of a local composite action (Job::actionSteps):
    // the job step that called it, by display name and `if:`.
    QString calledBy;
    QString callerIf;
    // GitHub's display name: `name:`, else "Run <uses>", else "Run <first run line>".
    QString displayName() const;
    // displayName() == apiName, without building the name.
    bool isNamed(QStringView apiName) const;
};

struct Job {
    QString id;
    QString name;           // `name:`, else the id
    QString runsOn;         // raw text, a list joined by ", "
    // The labels a `runs-on: ${{ matrix.<key> }}` expands to: <key>'s axis
    // values and its `include` entries' values (ANTS-6420). Empty otherwise.
    QStringList matrixRunsOn;
    // ANTS-6426 — the 1-based line of the job's `runs-on:` key, and of the
    // first line in the job naming each matrixRunsOn label; 0 or absent when
    // the text does not show it plainly.
    int runsOnLine = 0;
    QHash<QString, int> matrixLabelLines;
    // An anchored pattern for the API names a `name:` holding
    // `${{ matrix.<key> }}` expands to (ANTS-6700). Empty otherwise.
    // Compiled once per parse, not per match (ANTS-7357).
    QRegularExpression matrixNames;
    double budgetMin = -1;  // timeout-minutes; -1 absent or unreadable
    QStringList envKeys;
    QList<Step> steps;
    // ANTS-8000 — the steps of the local composite actions (`uses: ./…`)
    // the job's steps call, one level deep, inputs filled in from the
    // caller's `with:`. Only the cache checks read them.
    QList<Step> actionSteps;
};

struct Workflow {
    QString file;           // project-relative path
    QString name;           // top-level `name:`, else `file`
    QStringList envKeys;
    QList<Job> jobs;
    // ANTS-6704 — a comment line naming a `-latest` label with "declined",
    // "by measurement" or "not worth": this project tracks it on purpose.
    // The words are local-gate.md § 9's for a declined cache.
    bool latestDeclined = false;
};

struct Result {
    QList<Workflow> workflows;
    QJsonArray unread;      // [{file, job, field}]
};

// The workflow directory, relative to a project root.
inline const QString kDirRel = QStringLiteral(".github/workflows");

// Whether a project-relative path is a workflow file: a *.yml or *.yaml (any
// case) directly in kDirRel, not hidden. The rule for every reader, whether
// it lists the directory or walks git's tracked files.
inline bool isWorkflowFile(const QString &rel) {
    if (!rel.startsWith(kDirRel + QLatin1Char('/'))) return false;
    const QString name = rel.mid(kDirRel.size() + 1);
    return !name.contains(QLatin1Char('/')) && !name.startsWith(QLatin1Char('.'))
        && (name.endsWith(QLatin1String(".yml"), Qt::CaseInsensitive)
            || name.endsWith(QLatin1String(".yaml"), Qt::CaseInsensitive));
}

// The file names in <root>/kDirRel that isWorkflowFile admits, sorted.
QStringList files(const QString &root);
// Every file files() names, read.
Result read(const QString &root);
// The largest workflow file read (ANTS-6637), in bytes from disk and in
// characters for parseInto's text; a larger one is listed unread.
inline constexpr qint64 kMaxFileBytes = 1024 * 1024;
// A project-relative file's text, or nothing when it cannot be read.
using FileReader = std::function<std::optional<QString>(const QString &rel)>;
// One file's text; `rel` names it in `unread`. With `readFile`, a step
// calling a local composite action reads that action's steps through it.
void parseInto(Result &out, const QString &rel, const QString &text,
               const FileReader &readFile = {});

// The workflow files as given commits held them, by SHA (ANTS-6417).
using BySha = QHash<QString, Result>;
// Each of `shas`, with the files files(root) names as that commit held them,
// read from the local clone by one `git cat-file --batch`. A SHA the clone
// lacks, one holding none of those files, or one that is not hex, is absent.
BySha readAtCommits(const QString &root, const QStringList &shas);

// The file GitHub's `workflowName` came from: its `name:`, else its path.
const Workflow *matchWorkflow(const Result &r, const QString &workflowName);
// A job by API name: exact `name` (else id), else the names its matrix
// references expand to, else "<name> (" for a matrix leg.
const Job *matchJob(const Workflow &w, const QString &apiJobName);
const Step *matchStep(const Job &j, const QString &apiStepName);

// A step's leading `timeout <N><s|m|h> ` in minutes, or -1 (spec § 4.4).
double shellGuardMinutes(const QString &run);

// JSON null for an empty string, the string otherwise: the reply's shape for
// a field that may be absent. Shared by the three ci_report files.
inline QJsonValue orNull(const QString &s) { return s.isEmpty() ? QJsonValue() : QJsonValue(s); }

}  // namespace CiWorkflows
