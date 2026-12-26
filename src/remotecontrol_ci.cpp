// ANTS-6399 TU 29/31 — the `ci_report` handler, session_orient's `ci_report`
// block, and `github_file`'s handler (ANTS-5347), the other verb that runs gh. Contract: docs/specs/ANTS-6399-ci-report-verb.md.
//
// The work is in three seams: CiWorkflows reads the workflow files, CiHistory
// runs `gh`, CiReport analyses. What lives here is the verb's own: its
// arguments, the answers decided before any `gh` call, one live run per
// project, and the saved report session_orient reads without a process.
//
// Every argument this file reads MUST be declared in the verb's
// inputSchema.properties in claudeintegration.cpp.

#include "remotecontrol.h"
#include "remotecontrol_internal.h"

#include "cihistory.h"
#include "cireport.h"
#include "ciworkflows.h"
#include "fileturn.h"
#include "githubfile.h"
#include "gitorigin.h"
#include "gitrepo.h"
#include "mcprefusal.h"
#include "resolvedroot.h"
#include "secureio.h"
#include "sessionmemoryengine.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>
#include <cmath>
#include <memory>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

using namespace rcdetail;  // resolveRootCanonical, rcGitDirOf

namespace {

const int kDefaultDays = CiHistory::Options().days;
constexpr int kMaxDays = 90;
constexpr qint64 kMaxGateHistoryBytes = 4LL * 1024 * 1024;
const qint64 kLiveBudgetMs = CiHistory::Options().deadlineMs;

QJsonDocument refuse(const char *code, const QString &message, QJsonObject extra = {}) {
    const QJsonObject base =
        mcp::refusal(QString::fromLatin1(code), QStringLiteral("ci_report: ") + message);
    for (auto it = base.begin(); it != base.end(); ++it) extra.insert(it.key(), it.value());
    return QJsonDocument(extra);
}

QString savedReportPath(const QString &root) {
    return QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)
         + QStringLiteral("/ants-terminal/ci-report/")
         + SessionMemoryEngine::cwdHash(root) + QStringLiteral(".json");
}

// ANTS-7357 — the completed attempts' jobs file beside a saved report.
QString keptJobsPath(const QString &savedPath) {
    return savedPath.chopped(int(sizeof(".json")) - 1) + QStringLiteral(".jobs.json");
}

QJsonObject readSaved(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

// The git remotes whose URL GitOrigin::githubSlugOf reads, from the config
// files with no process: the repository's own, and a worktree's common one.
// `resolved`
// is true when `gh repo set-default` marked one (`gh-resolved`).
// ANTS-6722 — `slugs` maps each such remote to its owner/name, and
// `branchRemote` names the remote the current branch tracks, if any.
struct GithubRemotes {
    int count = 0;
    bool resolved = false;
    QMap<QString, QString> slugs;
    QString branchRemote;
};

// The git dir of the checkout at or above `root`; empty outside a repository.
QString gitDirAbove(const QString &root) {
    const QString top = GitRepo::rootOf(root);
    if (top.isEmpty()) return {};
    return rcGitDirOf(top + QStringLiteral("/.git"));   // a worktree's .git is a file
}

// The repository's common git dir: `gitDir` itself, or what a linked
// worktree's `commondir` names.
QString commonGitDir(const QString &gitDir) {
    QFile f(gitDir + QStringLiteral("/commondir"));
    if (!f.open(QIODevice::ReadOnly)) return gitDir;
    return QDir::cleanPath(
        QDir(gitDir).absoluteFilePath(QString::fromUtf8(f.readAll()).trimmed()));
}

GithubRemotes githubRemotes(const QString &root) {
    GithubRemotes found;
    const QString gitDir = gitDirAbove(root);
    if (gitDir.isEmpty()) return found;
    QStringList configs{gitDir + QStringLiteral("/config")};
    if (const QString common = commonGitDir(gitDir); common != gitDir)
        configs << common + QStringLiteral("/config");
    // A worktree's HEAD is its own, in its own git dir.
    QString branch;
    QFile head(gitDir + QStringLiteral("/HEAD"));
    if (head.open(QIODevice::ReadOnly)) {
        const QString ref = QString::fromUtf8(head.readAll()).trimmed();
        if (ref.startsWith(QLatin1String("ref: refs/heads/"))) branch = ref.mid(16);
    }
    for (const QString &path : configs) {
        // Only a [remote "…"] section's url: a submodule's is another repository.
        // A remote section counts once, however many url lines it has.
        int counted = 0;   // the last section counted; sections number from 1
        for (const GitOrigin::ConfigEntry &e : GitOrigin::namedSectionEntries(path)) {
            if (e.kind == QLatin1String("branch")) {
                if (!branch.isEmpty() && e.name == branch && e.key == QLatin1String("remote"))
                    found.branchRemote = e.value;
            } else if (e.kind != QLatin1String("remote")) {
                continue;
            } else if (e.key == QLatin1String("url")) {
                const QString slug = GitOrigin::githubSlugOf(e.value);
                if (slug.isEmpty()) continue;
                if (counted != e.section) ++found.count;
                counted = e.section;
                if (!found.slugs.contains(e.name)) found.slugs.insert(e.name, slug);
            } else if (e.key == QLatin1String("gh-resolved")) {
                found.resolved = true;
            }
        }
    }
    return found;
}

QJsonDocument noCi(const char *reason) {
    return QJsonDocument(QJsonObject{{QStringLiteral("ok"), true},
                                     {QStringLiteral("ci"), QStringLiteral("none")},
                                     {QStringLiteral("ci_none_reason"), QString::fromLatin1(reason)},
                                     {QStringLiteral("findings"), QJsonArray()}});
}

// One live run per project (spec § 4.5): an flock on a file beside the saved
// report, holding the run's start time. Each Claude session has its own
// ants-mcpd, so the lock is between processes; the kernel drops it with the
// process, so a crashed run never leaves it held.
class LiveLock {
public:
    bool acquire(const QString &path, qint64 nowMs, qint64 *heldSinceMs) {
        if (!ensurePrivateDir(QFileInfo(path).absolutePath())) return true;  // best effort
        m_turn.reset(new FileTurn(FileTurn::AtPath{}, path, 0));
        if (!m_turn->held()) {
            QFile f(path);
            const QByteArray buf = f.open(QIODevice::ReadOnly) ? f.read(31) : QByteArray();
            *heldSinceMs = buf.trimmed().toLongLong();
            return false;
        }
        const int fd = m_turn->fd();
        if (fd < 0) return true;   // no lock file: no ordering
        const QByteArray stamp = QByteArray::number(nowMs);
        // Best effort: a missing stamp only reads as running_since_ms 0.
        if (::ftruncate(fd, 0) == 0
            && ::pwrite(fd, stamp.constData(), size_t(stamp.size()), 0) < 0)
            qWarning("ci_report: could not stamp the live-run lock");
        return true;
    }

private:
    std::unique_ptr<FileTurn> m_turn;
};

void writeSaved(const QString &path, const QJsonObject &reply) {
    if (!ensurePrivateDir(QFileInfo(path).absolutePath())) return;
    QSaveFile sf(path);
    const QByteArray body = QJsonDocument(reply).toJson(QJsonDocument::Compact);
    if (!sf.open(QIODevice::WriteOnly) || sf.write(body) != body.size() || !sf.commit()) {
        qWarning("ci_report: saved report write to %s failed: %s",
                 qUtf8Printable(path), qUtf8Printable(sf.errorString()));
        return;
    }
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
}

// ANTS-5706 — op:"checks": the check runs of one pull request or ref as
// counts and names, with the base branch's beside them. Saves nothing and
// takes no lock: it is three `gh` calls at most.
QJsonDocument checksReply(const QString &root, const QJsonObject &req) {
    // A ref goes into a `gh api` path, so it is a plain ref name and nothing else.
    static const QRegularExpression refRe(QStringLiteral("^[A-Za-z0-9_][A-Za-z0-9._/-]{0,199}$"));
    const auto validRef = [](const QString &r) {
        return refRe.match(r).hasMatch() && !r.contains(QLatin1String(".."));
    };
    const QJsonValue prV = req.value(QStringLiteral("pr"));
    const double prD = prV.isUndefined() ? 0 : prV.toDouble(-1);
    if (!prV.isUndefined() && (prD != std::floor(prD) || prD < 1 || prD > 1e9))
        return refuse("bad_args", QStringLiteral("pr must be a pull request number"));
    const QString ref = req.value(QStringLiteral("ref")).toString();
    const QString base = req.value(QStringLiteral("base")).toString();
    if ((prD >= 1) == !ref.isEmpty())
        return refuse("bad_args", QStringLiteral("op:\"checks\" takes exactly one of pr and ref"));
    if ((!ref.isEmpty() && !validRef(ref)) || (!base.isEmpty() && !validRef(base)))
        return refuse("bad_args", QStringLiteral("ref and base must each be a branch, tag or SHA"));

    const GithubRemotes remotes = githubRemotes(root);
    if (remotes.count == 0)
        return QJsonDocument(QJsonObject{{QStringLiteral("ok"), true},
                                         {QStringLiteral("op"), QStringLiteral("checks")},
                                         {QStringLiteral("ci"), QStringLiteral("none")},
                                         {QStringLiteral("ci_none_reason"), QStringLiteral("no_github_remote")}});
    CiHistory::ChecksQuery query;
    // ANTS-6722 — in a fork with no default, read the remote the branch tracks.
    if (remotes.count > 1 && !remotes.resolved) query.repo = remotes.slugs.value(remotes.branchRemote);
    query.pr = int(prD);
    query.ref = ref;
    query.base = base;
    const CiHistory::ChecksResult got = CiHistory::fetchChecks(root, query);
    if (got.refusal == QLatin1String("runner_missing"))
        return refuse("runner_missing", QStringLiteral("gh did not start; install the GitHub CLI"));
    if (got.refusal == QLatin1String("github_unavailable"))
        return refuse("github_unavailable",
                      QStringLiteral("a gh call failed; see stderr_tail (gh auth status)"),
                      {{QStringLiteral("stderr_tail"), got.stderrTail}});

    QJsonObject reply = CiReport::checkSummary(got.head);
    reply[QStringLiteral("ok")] = true;
    reply[QStringLiteral("op")] = QStringLiteral("checks");
    reply[QStringLiteral("ci")] = QStringLiteral("github");
    if (query.pr > 0) reply[QStringLiteral("pr")] = query.pr;
    reply[QStringLiteral("ref")] = got.ref;
    if (!got.baseRef.isEmpty()) {
        QJsonObject baseSummary = CiReport::checkSummary(got.base);
        baseSummary[QStringLiteral("ref")] = got.baseRef;
        QJsonArray fresh, shared;
        const QJsonArray baseFailing = baseSummary.value(QStringLiteral("failing")).toArray();
        for (const auto failing = reply.value(QStringLiteral("failing")).toArray();
             const QJsonValue &name : failing)
            (baseFailing.contains(name) ? shared : fresh).append(name);
        reply[QStringLiteral("base")] = baseSummary;
        reply[QStringLiteral("new_failures")] = fresh;
        reply[QStringLiteral("also_failing_on_base")] = shared;
    }
    // Step 5a: what this answer does not look at.
    reply[QStringLiteral("not_covered")] =
        QStringLiteral("commit statuses set outside check runs; check runs past the first 100");
    return QJsonDocument(reply);
}

// ANTS-6701 — op:"gate": the timing records the shared pre-push hook appends
// to <git-common-dir>/ci-gate/history.jsonl, one JSON object per line, oldest
// first. Returned newest first, at most as many as a live report lists runs.
// Starts no process.
QJsonDocument gateReply(const QString &root) {
    QJsonObject reply{{QStringLiteral("ok"), true}, {QStringLiteral("op"), QStringLiteral("gate")}};
    QJsonArray runs;
    int skipped = 0;
    bool truncated = false;
    QString note;
    const QString gitDir = gitDirAbove(root);
    if (gitDir.isEmpty()) {
        note = QStringLiteral("not a git repository, so it has no gate history");
    } else {
        QFile f(commonGitDir(gitDir) + QStringLiteral("/ci-gate/history.jsonl"));
        const QFileInfo info(f.fileName());
        if (!info.exists()) {
            note = QStringLiteral("no ci-gate/history.jsonl in the git dir: the shared "
                                  "pre-push hook writes it when it runs a gate");
        } else if (!info.isFile() || info.size() > kMaxGateHistoryBytes) {
            // The hook keeps 50 short records; a repository can hold anything.
            note = QStringLiteral("ci-gate/history.jsonl was not read: it is over 4 MiB "
                                  "or not a regular file");
        } else if (!f.open(QIODevice::ReadOnly)) {
            note = QStringLiteral("cannot read ci-gate/history.jsonl: ") + f.errorString();
        } else {
            const int limit = CiHistory::Options().runLimit;
            const QList<QByteArray> lines = f.readAll().split('\n');
            for (auto it = lines.crbegin(); it != lines.crend(); ++it) {
                if (it->trimmed().isEmpty()) continue;
                const QJsonDocument record = QJsonDocument::fromJson(*it);
                if (!record.isObject()) {
                    ++skipped;
                } else if (runs.size() < limit) {
                    runs.append(record.object());
                } else {
                    truncated = true;
                }
            }
        }
    }
    reply[QStringLiteral("runs")] = runs;
    reply[QStringLiteral("skipped_lines")] = skipped;
    reply[QStringLiteral("truncated")] = truncated;
    if (!note.isEmpty()) reply[QStringLiteral("note")] = note;
    return QJsonDocument(reply);
}

}  // namespace

// ANTS-5347 — thin: GithubFile::run does everything below the root. The call
// names its repository, so the folder gh runs in decides nothing.
QJsonDocument RemoteControl::cmdGithubFile(const QJsonObject &req) {
    QJsonObject refusal;
    const QString root = ants::requiredCallerCwd(m_roots, req, QStringLiteral("github_file"), &refusal);
    if (root.isEmpty()) return QJsonDocument(refusal);
    return QJsonDocument(GithubFile::run(root, req, rcRedactSecrets()));
}

QJsonDocument RemoteControl::cmdCiReport(const QJsonObject &req) {
    QJsonObject refusal;
    if (ants::requiredCallerCwd(m_roots, req, QStringLiteral("ci_report"), &refusal).isEmpty())
        return QJsonDocument(refusal);
    const QString root = resolveRootCanonical(m_roots, req);

    const QJsonValue opV = req.value(QStringLiteral("op"));
    const QString op = opV.isUndefined() ? QStringLiteral("report") : opV.toString();
    if (op == QLatin1String("checks")) return checksReply(root, req);
    if (op == QLatin1String("gate")) return gateReply(root);
    if (op != QLatin1String("report"))
        return refuse("bad_mode", QStringLiteral("op must be \"report\", \"checks\" or \"gate\""));

    const QJsonValue sourceV = req.value(QStringLiteral("source"));
    const QString source = sourceV.isUndefined() ? QStringLiteral("live") : sourceV.toString();
    if (source != QLatin1String("live") && source != QLatin1String("saved"))
        return refuse("bad_args", QStringLiteral("source must be \"live\" or \"saved\""));
    const QJsonValue daysV = req.value(QStringLiteral("days"));
    const double daysD = daysV.isUndefined() ? kDefaultDays : daysV.toDouble(-1);
    if (daysD != std::floor(daysD) || daysD < 1 || daysD > kMaxDays)
        return refuse("bad_args", QStringLiteral("days must be a whole number from 1 to %1").arg(kMaxDays));
    const int days = int(daysD);
    const QJsonValue workflowV = req.value(QStringLiteral("workflow"));
    if (!workflowV.isUndefined() && !workflowV.isString())
        return refuse("bad_args", QStringLiteral("workflow must be a string"));
    const QString workflow = workflowV.toString();

    const QString savedPath = savedReportPath(root);
    if (source == QLatin1String("saved")) {
        const QJsonObject saved = readSaved(savedPath);
        if (saved.isEmpty())
            return refuse("not_cached", QStringLiteral("no saved report; run source:\"live\""));
        return QJsonDocument(saved);
    }

    // Both "none" answers come before any process (INV-10).
    if (CiWorkflows::files(root).isEmpty()) return noCi("no_workflows");
    const GithubRemotes remotes = githubRemotes(root);
    if (remotes.count == 0) return noCi("no_github_remote");

    const QDateTime now = QDateTime::currentDateTimeUtc();
    LiveLock lock;
    qint64 since = 0;
    if (!lock.acquire(savedPath + QStringLiteral(".lock"), now.toMSecsSinceEpoch(), &since))
        return refuse("already_running", QStringLiteral("a live run for this project is in progress"),
            {{QStringLiteral("running_since_ms"), double(since)},
             {QStringLiteral("retry_after_ms"),
              double(std::max<qint64>(0, since + kLiveBudgetMs - now.toMSecsSinceEpoch()))}});

    CiWorkflows::Result wf = CiWorkflows::read(root);
    // workflow= narrows the file-read checks to that workflow, as it narrows
    // the runs (spec § 4.2).
    if (!workflow.isEmpty())
        wf.workflows.removeIf([&](const CiWorkflows::Workflow &w) {
            return w.name != workflow && w.file != workflow;
        });
    CiHistory::Options opts;
    // ANTS-6722 — in a fork with no `gh repo set-default`, gh reads the
    // `upstream` remote. Read the remote the current branch tracks instead;
    // with none to go on, gh's pick stands and a finding says so.
    const bool ambiguous = remotes.count > 1 && !remotes.resolved;
    const QString branchSlug = remotes.slugs.value(remotes.branchRemote);
    if (ambiguous) opts.repo = branchSlug;
    opts.days = days;
    opts.workflow = workflow;
    opts.now = now;
    // ANTS-7357 — completed attempts' jobs, kept beside the saved report.
    const QString jobsPath = keptJobsPath(savedPath);
    opts.keptJobs = readSaved(jobsPath);
    // Each run's budgets come from its own commit's workflow files, read
    // once from the local clone (ANTS-6417).
    CiWorkflows::BySha atCommit;
    bool readCommits = false;
    auto commitsOf = [&](const QJsonObject &h) -> const CiWorkflows::BySha & {
        if (readCommits) return atCommit;
        readCommits = true;
        QStringList shas;
        for (const auto elems = h.value(QStringLiteral("runs")).toArray();
             const QJsonValue &v : elems)
            shas.append(v.toObject().value(QStringLiteral("headSha")).toString());
        atCommit = CiWorkflows::readAtCommits(root, shas);
        return atCommit;
    };
    // The analysis runs twice on purpose: once on the history before logs, to
    // pick the logs its findings read, and once on the whole history.
    const CiHistory::Result fetched = CiHistory::fetch(root, opts, [&](const QJsonObject &h) {
        return CiReport::analyse(h, wf, now, days, commitsOf(h)).logJobs;
    });
    if (fetched.refusal == QLatin1String("runner_missing"))
        return refuse("runner_missing", QStringLiteral("gh did not start; install the GitHub CLI"));
    if (fetched.refusal == QLatin1String("github_unavailable"))
        return refuse("github_unavailable",
                      QStringLiteral("gh could not reach GitHub; see stderr_tail (gh auth status)"),
                      {{QStringLiteral("stderr_tail"), fetched.stderrTail}});
    if (fetched.jobsToKeep != opts.keptJobs) writeSaved(jobsPath, fetched.jobsToKeep);

    QJsonObject history = fetched.history;
    if (ambiguous && branchSlug.isEmpty()) {
        QStringList others;
        for (const QString &slug : remotes.slugs)
            if (slug != fetched.repo && !others.contains(slug)) others << slug;
        history[QStringLiteral("repo_ambiguous")] =
            QJsonObject{{QStringLiteral("read"), fetched.repo},
                        {QStringLiteral("others"), QJsonArray::fromStringList(others)}};
    }
    const CiReport::Analysis a = CiReport::analyse(history, wf, now, days, commitsOf(history));
    QJsonArray unread = wf.unread;
    for (const QJsonValue &v : a.unread) unread.append(v);
    QJsonObject reply{
        {QStringLiteral("ok"), true},
        {QStringLiteral("ci"), QStringLiteral("github")},
        {QStringLiteral("repo"), fetched.repo},
        {QStringLiteral("generated_at"), now.toString(Qt::ISODate)},
        {QStringLiteral("window"), QJsonObject{{QStringLiteral("days"), days},
                                               {QStringLiteral("runs"), a.runs},
                                               {QStringLiteral("workflows"), a.workflows},
                                               {QStringLiteral("files"), a.files}}},
        {QStringLiteral("durations"), a.durations},
        {QStringLiteral("truncated"), !fetched.truncatedReason.isEmpty()},
        {QStringLiteral("truncated_reason"), CiWorkflows::orNull(fetched.truncatedReason)},
        {QStringLiteral("findings"), a.findings},
        {QStringLiteral("counts"), a.counts},
        {QStringLiteral("unread"), unread},
        {QStringLiteral("fetch_errors"), fetched.fetchErrors}};
    // Say which repository this is, why, and how to read another.
    if (ambiguous && !branchSlug.isEmpty())
        reply[QStringLiteral("repo_note")] = QStringLiteral(
            "This project has %1 GitHub remotes and gh has no default, so this read %2, "
            "the remote '%3' the current branch tracks. "
            "To read another, run: gh repo set-default <owner/name>")
            .arg(remotes.count).arg(fetched.repo, remotes.branchRemote);
    else if (ambiguous)
        reply[QStringLiteral("repo_note")] = QStringLiteral(
            "This project has %1 GitHub remotes and gh has no default, so gh chose %2. "
            "To read another, run: gh repo set-default <owner/name>").arg(remotes.count).arg(fetched.repo);
    // Only a whole, default-window report replaces the saved one, so a narrow
    // run, or one missing jobs, never clears a real warning from
    // session_orient. A failed log, annotation or cache call loses a detail
    // or an advice finding, never a problem, so it does not block the save.
    if (workflow.isEmpty() && days == kDefaultDays && fetched.jobsComplete)
        writeSaved(savedPath, reply);
    return QJsonDocument(reply);
}

QJsonObject RemoteControl::buildCiReportBlock(const QString &rootCanonical, const QDateTime &nowUtc) {
    const QJsonObject saved = readSaved(savedReportPath(rootCanonical));
    const int problems = saved.value(QStringLiteral("counts")).toObject()
                             .value(QStringLiteral("problem")).toInt();
    const QJsonObject first = saved.value(QStringLiteral("findings")).toArray().at(0).toObject();
    if (problems < 1 || first.isEmpty()) return {};
    QString where = first.value(QStringLiteral("workflow")).toString();
    if (const QString job = first.value(QStringLiteral("job")).toString(); !job.isEmpty())
        where += QStringLiteral(" / ") + job;
    const int runs = int(first.value(QStringLiteral("runs")).toArray().size());
    const QString generated = saved.value(QStringLiteral("generated_at")).toString();
    const QDate made = QDateTime::fromString(generated, Qt::ISODate).toUTC().date();
    QJsonObject block{
        {QStringLiteral("problems"), problems},
        {QStringLiteral("first"), QStringLiteral("%1: %2, %3 run%4")
             .arg(first.value(QStringLiteral("check")).toString(), where)
             .arg(runs).arg(runs == 1 ? QString() : QStringLiteral("s"))},
        {QStringLiteral("generated_at"), generated},
        {QStringLiteral("hint"), QStringLiteral("ci_report {source:\"saved\"} for the list")}};
    if (made.isValid()) block[QStringLiteral("age_days")] = int(made.daysTo(nowUtc.toUTC().date()));
    return block;
}
