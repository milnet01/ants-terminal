// ci_report (ANTS-6399) — the analyser of spec § 4.3. Each check is one
// function below, in the spec table's order. No message advises a push, a
// re-run, a retry or a lower budget (INV-5).

#include "cireport.h"

#include "cihistory.h"   // jobsKey, runIdOf, attemptOf
#include "utf8cut.h"

#include <QHash>
#include <QMap>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <tuple>

namespace CiReport {

namespace {

constexpr double kNearBudget = 0.80;         // near_budget: share of the budget
constexpr double kTrendRise = 1.25;          // budget_trend: newest median vs earlier
constexpr int kTrendNewest = 5;              // budget_trend: newest successful runs
constexpr qint64 kQueueWaitSecs = 5 * 60;    // queue_wait: median wait
constexpr double kGiB = 1024.0 * 1024 * 1024;
constexpr double kCacheLimitBytes = 10 * kGiB;  // GitHub's per-repository cache limit
constexpr double kCacheFull = 0.80;          // cache_size: share of the limit
constexpr int kMaxEvidence = 10;             // runs/shas per finding
constexpr int kMaxTestNames = 10;            // failing ctest names quoted by flaky
constexpr int kAlternatingReturns = 3;       // alternating: red again after green, this often

const QString kTimeoutCite = QStringLiteral("local-gate.md § 9 (timeout-minutes row)");
const QString kCachesCite = QStringLiteral("local-gate.md § 9 (caches row)");

struct StepRec { QString name, conclusion; qint64 secs = -1; };
struct RunRec;

struct JobRec {
    qint64 id = 0;
    int attempt = 1;
    QString name, conclusion;
    QDateTime created, started, completed;
    QDateTime lastStepEnd;   // the latest step completed_at, if any step has one
    QList<StepRec> steps;
    const RunRec *run = nullptr;
    // From started_at to the end of its last step. GitHub's own completed_at
    // has been seen an hour past that (run 41285524795, 2026-11-01), so it
    // counts only when no step carries a time.
    qint64 span() const {
        const QDateTime end = lastStepEnd.isValid() ? lastStepEnd : completed;
        return started.isValid() && end.isValid() ? started.secsTo(end) : -1;
    }
};

struct RunRec {
    qint64 id = 0;
    QString sha, conclusion, status, event, workflow, branch;
    QDateTime created;
    int attempt = 1;
    QList<QList<JobRec>> attempts;  // [attempt-1]; empty where not fetched
};

// `attempt` is set only for a job from an attempt older than its run's latest,
// which `gh run view` does not show by default; 0 otherwise.
struct Evidence { QDateTime t; qint64 run; QString sha; int attempt = 0; };

enum class Severity { Problem, Advice };

struct Finding {
    QString check;
    Severity severity = Severity::Advice;
    QString workflow, job, step;
    QString message;
    QList<Evidence> evidence;
    bool timing = false;   // carries `cache`
    qint64 logJob = 0;     // the newest job behind it, whose log it reads
    QDateTime logT;
    QStringList cites;
    QJsonObject extra;     // check-specific reply keys
};

// A finding's fixed fields; each check fills in the rest.
Finding makeFinding(const char *check, Severity severity, QStringList cites = {}) {
    Finding f;
    f.check = QString::fromLatin1(check);
    f.severity = severity;
    f.cites = std::move(cites);
    return f;
}

QDateTime when(const QJsonValue &v) {
    return QDateTime::fromString(v.toString(), Qt::ISODate);
}

bool failedConclusion(const QString &c) {
    return c == QLatin1String("failure") || c == QLatin1String("timed_out")
        || c == QLatin1String("startup_failure");
}

QString minutes(qint64 secs) {
    const qint64 m = secs / 60, s = secs % 60;
    return s ? QStringLiteral("%1m%2s").arg(m).arg(s, 2, 10, QLatin1Char('0'))
             : QStringLiteral("%1m").arg(m);
}

double median(QList<double> v) {
    if (v.isEmpty()) return 0;
    std::sort(v.begin(), v.end());
    const qsizetype n = v.size();
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
}

Evidence evidenceOf(const JobRec &j) {
    return {j.started.isValid() ? j.started : j.run->created, j.run->id, j.run->sha,
            j.attempt < j.run->attempt ? j.attempt : 0};
}
Evidence evidenceOf(const RunRec &r) { return {r.created, r.id, r.sha}; }

// One grouping key from several fields. U+001F, the unit separator, cannot
// occur in a workflow, job, step, event or SHA, so two keys never collide.
QString groupKey(std::initializer_list<QString> parts) {
    return QStringList(parts).join(QChar(0x1f));
}

// ---- reading the history ----------------------------------------------

QList<RunRec> readRuns(const QJsonObject &history, const QDateTime &now, int days) {
    const QDateTime cutoff = now.addSecs(-qint64(days) * 86400);
    const QJsonObject jobs = history.value(QStringLiteral("jobs")).toObject();
    QList<RunRec> runs;
    for (const auto runArr = history.value(QStringLiteral("runs")).toArray();
         const QJsonValue &v : runArr) {
        const QJsonObject o = v.toObject();
        RunRec r;
        r.id = CiHistory::runIdOf(o);
        r.sha = o.value(QStringLiteral("headSha")).toString();
        r.conclusion = o.value(QStringLiteral("conclusion")).toString();
        r.status = o.value(QStringLiteral("status")).toString();
        r.event = o.value(QStringLiteral("event")).toString();
        r.workflow = o.value(QStringLiteral("workflowName")).toString();
        r.branch = o.value(QStringLiteral("headBranch")).toString();
        r.created = when(o.value(QStringLiteral("createdAt")));
        r.attempt = CiHistory::attemptOf(o);
        if (!r.created.isValid() || r.created < cutoff) continue;
        for (int a = 1; a <= r.attempt; ++a) {
            QList<JobRec> list;
            const QJsonObject reply = jobs.value(CiHistory::jobsKey(r.id, a)).toObject();
            for (const auto jobArr = reply.value(QStringLiteral("jobs")).toArray();
                 const QJsonValue &jv : jobArr) {
                const QJsonObject jo = jv.toObject();
                JobRec j;
                j.attempt = a;
                j.id = qint64(jo.value(QStringLiteral("id")).toDouble());
                j.name = jo.value(QStringLiteral("name")).toString();
                j.conclusion = jo.value(QStringLiteral("conclusion")).toString();
                j.created = when(jo.value(QStringLiteral("created_at")));
                j.started = when(jo.value(QStringLiteral("started_at")));
                j.completed = when(jo.value(QStringLiteral("completed_at")));
                for (const auto stepArr = jo.value(QStringLiteral("steps")).toArray();
                     const QJsonValue &sv : stepArr) {
                    const QJsonObject so = sv.toObject();
                    const QDateTime s0 = when(so.value(QStringLiteral("started_at")));
                    const QDateTime s1 = when(so.value(QStringLiteral("completed_at")));
                    if (s1.isValid() && (!j.lastStepEnd.isValid() || s1 > j.lastStepEnd)) j.lastStepEnd = s1;
                    j.steps.append({so.value(QStringLiteral("name")).toString(),
                                    so.value(QStringLiteral("conclusion")).toString(),
                                    s0.isValid() && s1.isValid() ? s0.secsTo(s1) : -1});
                }
                list.append(j);
            }
            r.attempts.append(list);
        }
        runs.append(r);
    }
    std::sort(runs.begin(), runs.end(),
              [](const RunRec &a, const RunRec &b) { return a.created > b.created; });
    return runs;
}

// Back-pointers, set by the list's final owner once it stops moving.
void link(QList<RunRec> &runs) {
    for (RunRec &r : runs)
        for (QList<JobRec> &list : r.attempts)
            for (JobRec &j : list) j.run = &r;
}

void noteLog(Finding &f, const JobRec &j) {
    const QDateTime t = evidenceOf(j).t;
    if (!f.logJob || t > f.logT) { f.logJob = j.id; f.logT = t; }
}

// Each job instance with its workflow file's job, where one matches. A miss
// is named in `unread` once and leaves the job's budget unknown (INV-3). The
// job comes from the file as the run's commit held it where `atCommit` has
// that file and job, so a budget is judged as it stood when the run ran
// (ANTS-6417); today's file otherwise.
struct Matched { const JobRec *job; const CiWorkflows::Job *wj; QString file; };

QList<Matched> matchJobs(const QList<RunRec> &runs, const CiWorkflows::Result &wf,
                         const CiWorkflows::BySha &atCommit, QJsonArray &unread) {
    QSet<QString> named;
    auto miss = [&](const QString &file, const QString &job, const QString &field,
                    const QString &workflow = QString()) {
        const QString key = groupKey({file, job, field, workflow});
        if (named.contains(key)) return;
        named.insert(key);
        QJsonObject u{{QStringLiteral("file"), CiWorkflows::orNull(file)},
                      {QStringLiteral("job"), CiWorkflows::orNull(job)},
                      {QStringLiteral("field"), field}};
        if (!workflow.isEmpty()) u[QStringLiteral("workflow")] = workflow;
        unread.append(u);
    };
    QList<Matched> out;
    for (const RunRec &r : runs) {
        const CiWorkflows::Workflow *w = CiWorkflows::matchWorkflow(wf, r.workflow);
        const auto then = atCommit.constFind(r.sha);
        const CiWorkflows::Workflow *wThen =
            then == atCommit.cend() ? nullptr : CiWorkflows::matchWorkflow(*then, r.workflow);
        for (const QList<JobRec> &list : r.attempts)
            for (const JobRec &j : list) {
                if (const CiWorkflows::Job *wjThen = wThen ? CiWorkflows::matchJob(*wThen, j.name) : nullptr) {
                    out.append({&j, wjThen, wThen->file});
                    continue;
                }
                // No file holds this workflow: `file` is null and `workflow`
                // names it. GitHub runs a "dynamic" workflow (Dependabot,
                // Pages) from no file in the repository, so none is missing.
                if (!w) {
                    if (r.event != QLatin1String("dynamic"))
                        miss(QString(), QString(), QStringLiteral("workflow"), r.workflow);
                    out.append({&j, nullptr, {}});
                    continue;
                }
                const CiWorkflows::Job *wj = CiWorkflows::matchJob(*w, j.name);
                if (!wj) miss(w->file, j.name, QStringLiteral("job"));
                out.append({&j, wj, w->file});
            }
    }
    return out;
}

// ---- the checks ---------------------------------------------------------

QStringList failingCtestNames(const QString &log) {
    QStringList names;
    const int at = log.indexOf(QLatin1String("The following tests FAILED:"));
    if (at < 0) return names;
    static const QRegularExpression row(QStringLiteral(R"(^(?:\S+Z )?\s*\d+ - (\S+) \()"));
    const QStringList lines = log.mid(at).split(QLatin1Char('\n'));
    for (int i = 1; i < lines.size() && names.size() < kMaxTestNames; ++i) {
        const auto m = row.match(lines[i]);
        if (!m.hasMatch()) break;
        names.append(m.captured(1));
    }
    return names;
}

// flaky: one job, in one workflow, event and SHA, failed and later passed.
// The event keeps a pull request's merge-ref run apart from a push run of the
// same head SHA, which tests different code; the job keeps a skipped job's
// green run from reading as a pass. Grouped by the job and step that failed,
// so one flaky test across many commits is one finding.
void checkFlaky(const QList<RunRec> &runs, const QJsonObject &logs, QList<Finding> &out) {
    struct Inst { const JobRec *job; int attempt; };
    QMap<QString, QList<Inst>> byJob;
    for (const RunRec &r : runs)
        for (int a = 1; a <= r.attempts.size(); ++a)
            for (const JobRec &j : r.attempts.at(a - 1))
                byJob[groupKey({r.workflow, r.event, r.sha, j.name})]
                    .append({&j, a});

    QMap<QString, Finding> merged;
    QMap<QString, QSet<QString>> shasOf;
    for (QList<Inst> &list : byJob) {
        std::sort(list.begin(), list.end(), [](const Inst &a, const Inst &b) {
            return a.job->run->created != b.job->run->created
                       ? a.job->run->created < b.job->run->created
                       : a.attempt < b.attempt;
        });
        int lastPass = -1;
        for (int i = 0; i < list.size(); ++i)
            if (list[i].job->conclusion == QLatin1String("success")) lastPass = i;
        for (int i = 0; i < lastPass; ++i) {
            const JobRec &fj = *list[i].job;
            if (!failedConclusion(fj.conclusion)) continue;
            QString step;
            for (const StepRec &st : fj.steps)
                if (failedConclusion(st.conclusion)) { step = st.name; break; }
            const QString key = groupKey({fj.run->workflow, fj.name, step});
            Finding &f = merged[key];
            if (f.check.isEmpty()) {   // the first failure of this group
                f = makeFinding("flaky", Severity::Problem,
                                {QStringLiteral("testing.md § 7"), QStringLiteral("local-gate.md § 9 rule 3")});
                f.workflow = fj.run->workflow;
                f.job = fj.name;
                f.step = step;
            }
            f.evidence.append(evidenceOf(fj));
            f.evidence.append(evidenceOf(*list[lastPass].job));
            shasOf[key].insert(fj.run->sha);
            noteLog(f, fj);  // the newest failed job names the tests, if its log is read
        }
    }
    for (auto it = merged.begin(); it != merged.end(); ++it) {
        Finding &f = it.value();
        const int commits = int(shasOf[it.key()].size());
        QString what = QStringLiteral("Job '%1'").arg(f.job);
        if (!f.step.isEmpty()) what += QStringLiteral(" (step '%1')").arg(f.step);
        f.message = QStringLiteral("%1 failed and then passed on the same commit, on %2 commit%3. "
                                   "The cause is in the test, the code it runs, or the runner "
                                   "it ran on.")
                        .arg(what).arg(commits).arg(commits == 1 ? QString() : QStringLiteral("s"));
        const QStringList tests =
            failingCtestNames(logs.value(QString::number(f.logJob)).toString());
        if (!tests.isEmpty())
            f.message += QStringLiteral(" Failing tests: %1.").arg(tests.join(QStringLiteral(", ")));
        out.append(f);
    }
}

// alternating: one job, in one workflow, event and branch, whose result per
// commit (the newest run's latest attempt) turned red again after green at
// least kAlternatingReturns times (ANTS-6415). A break and its fix return to
// red once. Advice, where flaky is a problem: no commit both failed and
// passed, so nothing proves the test rather than the code changed.
void checkAlternating(const QList<RunRec> &runs, QList<Finding> &out) {
    QMap<QString, QList<const JobRec *>> byJob;    // one job per commit, oldest first
    QMap<QString, QHash<QString, int>> slotOf;     // a commit's place in its list
    for (auto it = runs.crbegin(); it != runs.crend(); ++it) {  // oldest run first
        const RunRec &r = *it;
        if (r.branch.isEmpty() || r.attempts.isEmpty()) continue;
        for (const JobRec &j : r.attempts.last()) {
            if (j.conclusion != QLatin1String("success") && !failedConclusion(j.conclusion)) continue;
            const QString key = groupKey({r.workflow, r.event, r.branch, j.name});
            QList<const JobRec *> &list = byJob[key];
            QHash<QString, int> &slot = slotOf[key];
            if (const auto s = slot.constFind(r.sha); s != slot.cend()) list[*s] = &j;
            else { slot.insert(r.sha, int(list.size())); list.append(&j); }
        }
    }
    for (const QList<const JobRec *> &list : byJob) {
        Finding f = makeFinding("alternating", Severity::Advice, {QStringLiteral("testing.md § 7")});
        int returns = 0;
        const JobRec *newestRed = nullptr;
        for (int i = 1; i < list.size(); ++i) {
            if (!failedConclusion(list[i]->conclusion)
                || list[i - 1]->conclusion != QLatin1String("success"))
                continue;
            ++returns;
            newestRed = list[i];
            f.evidence.append(evidenceOf(*list[i]));
            f.evidence.append(evidenceOf(*list[i - 1]));
        }
        if (returns < kAlternatingReturns) continue;
        f.workflow = newestRed->run->workflow;
        f.job = newestRed->name;
        for (const StepRec &st : newestRed->steps)
            if (failedConclusion(st.conclusion)) { f.step = st.name; break; }
        QString what = QStringLiteral("Job '%1'").arg(f.job);
        if (!f.step.isEmpty()) what += QStringLiteral(" (step '%1')").arg(f.step);
        f.message = QStringLiteral("%1 failed on a commit after passing on the one before, %2 times "
                                   "across %3 commits on branch '%4'. No commit both failed and "
                                   "passed, so each may be a break and its fix; a result that flips "
                                   "this often usually comes from the test or the runner.")
                        .arg(what).arg(returns).arg(list.size()).arg(newestRed->run->branch);
        out.append(f);
    }
}

// near_budget: a job or a step at 80% of its budget or more, measured from
// its own start, never the run's creation (INV-2).
void checkNearBudget(const QList<Matched> &jobs, QList<Finding> &out) {
    struct Acc { Finding f; int measured = 0; double worst = 0; qint64 worstSecs = 0; double budget = 0; };
    QMap<QString, Acc> acc;
    auto measure = [&](const Matched &m, const QString &step, qint64 secs, double budgetMin) {
        if (secs < 0 || budgetMin <= 0) return;
        Acc &a = acc[groupKey({m.job->run->workflow, m.job->name, step})];
        ++a.measured;
        const double ratio = double(secs) / (budgetMin * 60.0);
        if (ratio < kNearBudget) return;
        a.f.workflow = m.job->run->workflow;
        a.f.job = m.job->name;
        a.f.step = step;
        a.f.evidence.append(evidenceOf(*m.job));
        noteLog(a.f, *m.job);
        if (ratio > a.worst) { a.worst = ratio; a.worstSecs = secs; a.budget = budgetMin; }
    };
    for (const Matched &m : jobs) {
        if (!m.wj) continue;
        measure(m, QString(), m.job->span(), m.wj->budgetMin);
        for (const StepRec &s : m.job->steps)
            if (const CiWorkflows::Step *ws = CiWorkflows::matchStep(*m.wj, s.name))
                measure(m, s.name, s.secs, ws->budgetMin);
    }
    for (Acc &a : acc) {
        if (a.f.evidence.isEmpty()) continue;
        a.f.check = QStringLiteral("near_budget");
        a.f.severity = Severity::Problem;
        a.f.timing = true;
        a.f.cites = {kTimeoutCite};
        a.f.message = QStringLiteral("%1 ran %2 against a %3 budget (%4%) in %5 of the last %6 runs.")
            .arg(a.f.step.isEmpty() ? QStringLiteral("Job") : QStringLiteral("Step"),
                 minutes(a.worstSecs), minutes(qint64(std::llround(a.budget * 60))))
            .arg(int(std::floor(a.worst * 100))).arg(a.f.evidence.size()).arg(a.measured);
        out.append(a.f);
    }
}

// How far `v` sits from a single step at `k`: each side's median.
double stepCost(const QList<double> &v, int k) {
    const double before = median(v.mid(0, k)), after = median(v.mid(k));
    double cost = 0;
    for (int i = 0; i < v.size(); ++i) cost += std::abs(v[i] - (i < k ? before : after));
    return cost;
}

// Where `v` splits into a slower after than before, best: the split whose
// halves sit closest to their own medians (least total absolute deviation),
// among those whose after-median is the higher. -1 when none is.
int riseStart(const QList<double> &v) {
    int best = -1;
    double bestCost = 0;
    for (int k = 1; k < v.size(); ++k) {
        if (median(v.mid(k)) <= median(v.mid(0, k))) continue;
        const double cost = stepCost(v, k);
        if (best < 0 || cost < bestCost) { best = k; bestCost = cost; }
    }
    return best;
}

// ANTS-6699 — a rise no single run accounts for: a straight line through the
// runs fits them at least as well as the best step does.
bool riseIsGradual(const QList<double> &v, int k) {
    const int n = int(v.size());
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (int i = 0; i < n; ++i) { sx += i; sy += v[i]; sxx += double(i) * i; sxy += i * v[i]; }
    const double denom = n * sxx - sx * sx;
    if (denom == 0) return false;
    const double b = (n * sxy - sx * sy) / denom, a = (sy - b * sx) / n;
    double lineCost = 0;
    for (int i = 0; i < n; ++i) lineCost += std::abs(v[i] - (a + b * i));
    return lineCost <= stepCost(v, k);
}

// budget_trend: a budgeted job's newest five successful runs against its
// earlier ones in the window, five at least. Names the step whose median rose
// most, the run where the rise starts, and the earlier runs (ANTS-6419).
void checkBudgetTrend(const QList<Matched> &jobs, QList<Finding> &out) {
    QMap<QString, QList<const Matched *>> byJob;
    for (const Matched &m : jobs)
        if (m.wj && m.wj->budgetMin > 0 && m.job->conclusion == QLatin1String("success")
            && m.job->span() >= 0)
            byJob[groupKey({m.job->run->workflow, m.job->name})].append(&m);
    for (QList<const Matched *> &list : byJob) {
        if (list.size() < 2 * kTrendNewest) continue;
        std::sort(list.begin(), list.end(), [](const Matched *a, const Matched *b) {
            return a->job->started < b->job->started;
        });
        const int newestFrom = int(list.size()) - kTrendNewest;
        QList<double> spans, earlier, newest;
        QMap<QString, std::pair<QList<double>, QList<double>>> stepSecs;  // earlier, newest
        for (int i = 0; i < list.size(); ++i) {
            spans.append(double(list[i]->job->span()));
            (i >= newestFrom ? newest : earlier).append(spans.last());
            for (const StepRec &st : list[i]->job->steps)
                if (st.secs >= 0)
                    (i >= newestFrom ? stepSecs[st.name].second : stepSecs[st.name].first)
                        .append(double(st.secs));
        }
        const double before = median(earlier), after = median(newest);
        if (before <= 0 || after < before * kTrendRise) continue;
        Finding f = makeFinding("budget_trend", Severity::Advice);
        f.workflow = list.last()->job->run->workflow;
        f.job = list.last()->job->name;
        f.timing = true;
        f.logJob = list.last()->job->id;
        f.cites = {kTimeoutCite};
        for (int i = newestFrom; i < list.size(); ++i)
            f.evidence.append(evidenceOf(*list[i]->job));
        f.message = QStringLiteral("Median job time rose from %1 to %2 (+%3%) over its newest %4 "
                                   "successful runs, against a %5 budget.")
            .arg(minutes(qint64(before)), minutes(qint64(after)))
            .arg(int(std::lround((after / before - 1) * 100))).arg(kTrendNewest)
            .arg(minutes(qint64(std::llround(list.last()->wj->budgetMin * 60))));
        double stepRise = 0, stepBefore = 0, stepAfter = 0;
        for (auto it = stepSecs.cbegin(); it != stepSecs.cend(); ++it) {
            if (it->first.isEmpty() || it->second.isEmpty()) continue;
            const double b = median(it->first), a = median(it->second);
            if (a - b > stepRise) { stepRise = a - b; stepBefore = b; stepAfter = a; f.step = it.key(); }
        }
        if (!f.step.isEmpty())
            f.message += QStringLiteral(" Step '%1' rose most, from %2 to %3.")
                .arg(f.step, minutes(qint64(stepBefore)), minutes(qint64(stepAfter)));
        if (const int k = riseStart(spans); k >= 0 && riseIsGradual(spans, k)) {
            f.extra[QStringLiteral("rise_gradual")] = true;
            f.message += QStringLiteral(" The rise is gradual: no single run accounts for it.");
        } else if (k >= 0) {
            const RunRec &r = *list[k]->job->run;
            f.extra[QStringLiteral("rise_from")] =
                QJsonObject{{QStringLiteral("run"), double(r.id)}, {QStringLiteral("sha"), r.sha}};
            f.message += QStringLiteral(" The rise starts at run %1 (%2).").arg(r.id).arg(r.sha.left(7));
        }
        QJsonArray baseline;
        for (int i = newestFrom - 1; i >= 0 && baseline.size() < kMaxEvidence; --i)
            if (const QJsonValue id(double(list[i]->job->run->id)); !baseline.contains(id))
                baseline.append(id);
        f.extra[QStringLiteral("baseline_runs")] = baseline;
        out.append(f);
    }
}

// scheduled_red: a workflow's newest scheduled run failed.
void checkScheduledRed(const QList<RunRec> &runs, QList<Finding> &out) {
    QMap<QString, QList<const RunRec *>> byWf;  // runs are newest first already
    for (const RunRec &r : runs)
        if (r.event == QLatin1String("schedule") && r.status == QLatin1String("completed"))
            byWf[r.workflow].append(&r);
    for (const QList<const RunRec *> &list : byWf) {
        if (!failedConclusion(list.first()->conclusion)) continue;
        Finding f = makeFinding("scheduled_red", Severity::Problem);
        f.workflow = list.first()->workflow;
        f.cites = {QStringLiteral("local-gate.md § 9 (slow-legs row)")};
        QString since = QStringLiteral("no green run in the window");
        for (const RunRec *r : list) {
            if (r->conclusion == QLatin1String("success")) {
                since = QStringLiteral("red since the green run of %1")
                            .arg(r->created.toUTC().date().toString(Qt::ISODate));
                break;
            }
            if (failedConclusion(r->conclusion)) f.evidence.append(evidenceOf(*r));
        }
        f.message = QStringLiteral("The newest scheduled run failed; %1.").arg(since);
        out.append(f);
    }
}

// queue_wait: a job's median wait from creation to start.
void checkQueueWait(const QList<Matched> &jobs, QList<Finding> &out) {
    struct Waited { const JobRec *job; qint64 secs; };
    QMap<QString, QList<Waited>> byJob;
    for (const Matched &m : jobs)
        if (m.job->created.isValid() && m.job->started.isValid())
            byJob[groupKey({m.job->run->workflow, m.job->name})]
                .append({m.job, m.job->created.secsTo(m.job->started)});
    for (const QList<Waited> &list : byJob) {
        QList<double> waits;
        for (const Waited &w : list) waits.append(double(w.secs));
        const double med = median(waits);
        if (med <= kQueueWaitSecs) continue;
        Finding f = makeFinding("queue_wait", Severity::Advice);
        f.workflow = list.first().job->run->workflow;
        f.job = list.first().job->name;
        for (const Waited &w : list)
            if (w.secs > kQueueWaitSecs) f.evidence.append(evidenceOf(*w.job));
        f.message = QStringLiteral("Jobs waited a median %1 between creation and start, over %2 runs.")
                        .arg(minutes(qint64(med))).arg(list.size());
        out.append(f);
    }
}

// ANTS-6637 — any run's own `::warning::` writes this text, so it is quoted
// as data: capped, and with its quotes escaped so it cannot close the quote
// and read as Ants's own words.
QString quotedAnnotation(const QString &text) {
    constexpr qsizetype kMaxChars = 300;
    QString q = text;
    if (q.size() > kMaxChars) {
        q = Utf16Cut::prefix(q, kMaxChars) + QChar(0x2026);
    }
    return q.replace(QLatin1Char('"'), QStringLiteral("\\\""));
}

// annotation: a warning on a workflow's newest run that names a deprecation
// or a retiring runner image. Quotes GitHub's text; keeps no list of its own.
void checkAnnotations(const QList<RunRec> &runs, const QJsonObject &annotations,
                      QList<Finding> &out) {
    static const QRegularExpression words(
        QStringLiteral("deprecat|retire|will be removed|brownout"),
        QRegularExpression::CaseInsensitiveOption);
    QSet<QString> seenWf;
    for (const RunRec &r : runs) {
        if (r.status != QLatin1String("completed") || seenWf.contains(r.workflow)) continue;
        seenWf.insert(r.workflow);
        QSet<QString> quoted;
        for (const JobRec &j : r.attempts.at(r.attempt - 1))
            for (const auto elems = annotations.value(QString::number(j.id)).toArray();
                 const QJsonValue &v : elems) {
                const QJsonObject a = v.toObject();
                if (a.value(QStringLiteral("annotation_level")).toString() != QLatin1String("warning"))
                    continue;
                const QString text = a.value(QStringLiteral("message")).toString().trimmed();
                if (!words.match(text + QLatin1Char(' ')
                                 + a.value(QStringLiteral("title")).toString()).hasMatch()
                    || quoted.contains(text))
                    continue;
                quoted.insert(text);
                Finding f = makeFinding("annotation", Severity::Advice);
                f.workflow = r.workflow;
                f.job = j.name;
                f.evidence.append(evidenceOf(r));
                f.message = QStringLiteral("GitHub warns: \"%1\"").arg(quotedAnnotation(text));
                out.append(f);
            }
    }
}

void checkRunnerLatest(const CiWorkflows::Result &wf, QList<Finding> &out) {
    static const QRegularExpression latest(QStringLiteral(R"((?:^|[\s,\[])[\w.]+-latest\b)"));
    const auto lineOrNull = [](int line) { return line > 0 ? QJsonValue(line) : QJsonValue(); };
    for (const CiWorkflows::Workflow &w : wf.workflows) {
        if (w.latestDeclined) continue;   // ANTS-6704
        for (const CiWorkflows::Job &j : w.jobs) {
            // A label in a matrix the runs-on expression reads counts too (ANTS-6420).
            QStringList viaMatrix;
            QJsonArray matrixEntries;   // ANTS-6426 — which entries, and where
            for (const QString &v : j.matrixRunsOn)
                if (latest.match(v).hasMatch()) {
                    viaMatrix.append(QLatin1Char('\'') + v + QLatin1Char('\''));
                    matrixEntries.append(QJsonObject{
                        {QStringLiteral("label"), v},
                        {QStringLiteral("line"), lineOrNull(j.matrixLabelLines.value(v))}});
                }
            if (!latest.match(j.runsOn).hasMatch() && viaMatrix.isEmpty()) continue;
            Finding f = makeFinding("runner_latest", Severity::Advice);
            f.workflow = w.name;
            f.job = j.name;
            f.cites = {QStringLiteral("local-gate.md § 9 (warm-containers row, condition 1)")};
            f.message = viaMatrix.isEmpty()
                ? QStringLiteral("runs-on '%1' moves to a new image when GitHub says so; "
                                 "a versioned label changes only with the workflow.").arg(j.runsOn)
                : QStringLiteral("runs-on '%1' takes %2 from its matrix, which move%3 to a new image "
                                 "when GitHub says so; a versioned label changes only with the workflow.")
                      .arg(j.runsOn, viaMatrix.join(QStringLiteral(" and ")),
                           viaMatrix.size() == 1 ? QStringLiteral("s") : QString());
            f.message += QStringLiteral(" To keep it, say so in a comment line of that file "
                                        "naming the label and the word declined.");
            f.extra = {{QStringLiteral("file"), w.file},
                       {QStringLiteral("line"), lineOrNull(j.runsOnLine)}};
            if (!matrixEntries.isEmpty()) f.extra[QStringLiteral("matrix")] = matrixEntries;
            out.append(f);
        }
    }
}

void checkCacheSize(const QJsonObject &usage, QList<Finding> &out) {
    const double bytes = usage.value(QStringLiteral("active_caches_size_in_bytes")).toDouble(-1);
    if (bytes < kCacheLimitBytes * kCacheFull) return;
    Finding f = makeFinding("cache_size", Severity::Advice);
    f.cites = {QStringLiteral("local-gate.md § 9 (caches row, prune)")};
    f.message = QStringLiteral("Actions caches hold %1 GB of GitHub's %2 GB (%3%); past the limit "
                               "GitHub evicts the least recently used.")
                    .arg(bytes / kGiB, 0, 'f', 1)
                    .arg(kCacheLimitBytes / kGiB, 0, 'f', 0)
                    .arg(int(std::floor(bytes / kCacheLimitBytes * 100)));
    out.append(f);
}

bool savesCache(const CiWorkflows::Step &s) {
    return s.uses.startsWith(QLatin1String("actions/cache@"))
        || s.uses.startsWith(QLatin1String("actions/cache/save@"));
}

void checkCacheKeys(const CiWorkflows::Result &wf, QList<Finding> &out) {
    QMap<QString, QStringList> jobsByPrefix;
    QMap<QString, QString> wfOf;
    QMap<QString, QJsonArray> filesOf;   // ANTS-6426
    // ANTS-6739 — each sharer's full key and path, joined. One shape across
    // every sharer, with a path that is not build output, is a cache shared
    // on purpose (the same download), not one job restoring another's build.
    QMap<QString, QSet<QString>> shapesByPrefix;
    QMap<QString, bool> sharedOnPurpose;
    static const QRegularExpression buildOutput(
        QStringLiteral("ccache|sccache|build"), QRegularExpression::CaseInsensitiveOption);
    for (const CiWorkflows::Workflow &w : wf.workflows)
        for (const CiWorkflows::Job &j : w.jobs)
            for (const CiWorkflows::Step &s : j.steps + j.actionSteps) {   // ANTS-8000
                if (!savesCache(s) || s.cacheKey.isEmpty()) continue;
                const int last = int(s.cacheKey.lastIndexOf(QLatin1String("${{")));
                const QString prefix = last >= 0 ? s.cacheKey.left(last) : s.cacheKey;
                if (prefix.trimmed().isEmpty()) continue;
                const QString who = w.name + QStringLiteral(" / ") + j.name;
                if (!jobsByPrefix[prefix].contains(who)) jobsByPrefix[prefix].append(who);
                if (!wfOf.contains(prefix)) wfOf[prefix] = w.name;
                if (!filesOf[prefix].contains(w.file)) filesOf[prefix].append(w.file);
                shapesByPrefix[prefix].insert(s.cacheKey + QLatin1Char('\n') + s.cachePath);
                const bool download = !s.cachePath.trimmed().isEmpty()
                    && !buildOutput.match(s.cachePath).hasMatch();
                sharedOnPurpose[prefix] = sharedOnPurpose.value(prefix, true) && download;
            }
    for (auto it = jobsByPrefix.cbegin(); it != jobsByPrefix.cend(); ++it) {
        if (it.value().size() < 2) continue;
        if (sharedOnPurpose.value(it.key()) && shapesByPrefix.value(it.key()).size() == 1)
            continue;
        Finding f = makeFinding("cache_key_shared", Severity::Advice);
        f.workflow = wfOf.value(it.key());
        f.job = it.value().join(QStringLiteral(", "));
        f.extra = {{QStringLiteral("files"), filesOf.value(it.key())}};
        f.cites = {kCachesCite};
        f.message = QStringLiteral("%1 save cache keys starting '%2', so each restores the other's "
                                   "compiled output.").arg(it.value().join(QStringLiteral(" and ")), it.key());
        out.append(f);
    }
}

// An `if:` that still runs after an earlier step failed.
bool runsAfterFailure(QString ifExpr) {
    static const QRegularExpression afterFailure(
        QStringLiteral(R"(always\(\)|!cancelled\(\)|(?<!!)failure\(\))"));
    ifExpr.remove(QLatin1Char(' '));
    return afterFailure.match(ifExpr).hasMatch();
}

// ANTS-8000 — a step of a local composite action runs after a failed job step
// when the step calling it does: its own status functions see only the
// action's steps (actions/runner ADR 1438).
void checkCacheSave(const CiWorkflows::Result &wf, QList<Finding> &out) {
    for (const CiWorkflows::Workflow &w : wf.workflows)
        for (const CiWorkflows::Job &j : w.jobs)
            for (const CiWorkflows::Step &s : j.steps + j.actionSteps) {
                const bool inAction = !s.calledBy.isEmpty();
                QString why;
                if (s.uses.startsWith(QLatin1String("actions/cache@")))
                    why = QStringLiteral("The combined actions/cache saves in a post step that does "
                                         "not run when the job fails, so the next run starts cold.");
                else if (s.uses.startsWith(QLatin1String("actions/cache/save@"))
                         && !runsAfterFailure(inAction ? s.callerIf : s.ifExpr))
                    why = QStringLiteral("This save step's if: does not run after a failure, so a "
                                         "failed step before it skips the save and the next run "
                                         "starts cold.");
                if (why.isEmpty()) continue;
                Finding f = makeFinding("cache_save_skipped", Severity::Advice);
                f.workflow = w.name;
                f.job = j.name;
                f.step = inAction ? s.calledBy : s.displayName();
                f.extra = {{QStringLiteral("file"), w.file}};
                f.cites = {kCachesCite};
                f.message = why;
                out.append(f);
            }
}

// The words that run another command after them: a shell keyword, or a
// wrapper whose own options come first.
bool isWrapper(const QString &w) {
    static const QStringList words{
        QStringLiteral("env"), QStringLiteral("time"), QStringLiteral("sudo"),
        QStringLiteral("nice"), QStringLiteral("exec"), QStringLiteral("command"),
        QStringLiteral("stdbuf"), QStringLiteral("xvfb-run"), QStringLiteral("then"),
        QStringLiteral("do"), QStringLiteral("else"), QStringLiteral("if"),
        QStringLiteral("elif"), QStringLiteral("while"), QStringLiteral("until"),
        QStringLiteral("!")};
    return words.contains(w);
}

// A wrapper's options that take the next word as their value, so
// `sudo -u builder ctest` reaches ctest rather than stopping at `builder`.
// timeout's own value options are handled where timeout is.
bool takesValue(const QString &wrapper, const QString &opt) {
    static const QHash<QString, QStringList> options{
        {QStringLiteral("sudo"), {QStringLiteral("-u"), QStringLiteral("-g"), QStringLiteral("-C"),
                                  QStringLiteral("-D"), QStringLiteral("-h"), QStringLiteral("-p"),
                                  QStringLiteral("-r"), QStringLiteral("-t"), QStringLiteral("-T"),
                                  QStringLiteral("-U"), QStringLiteral("--user"),
                                  QStringLiteral("--group"), QStringLiteral("--chdir")}},
        {QStringLiteral("nice"), {QStringLiteral("-n"), QStringLiteral("--adjustment")}},
        {QStringLiteral("env"), {QStringLiteral("-u"), QStringLiteral("-C"), QStringLiteral("-S"),
                                 QStringLiteral("--unset"), QStringLiteral("--chdir"),
                                 QStringLiteral("--split-string")}},
        {QStringLiteral("time"), {QStringLiteral("-f"), QStringLiteral("-o"),
                                  QStringLiteral("--format"), QStringLiteral("--output")}},
        {QStringLiteral("stdbuf"), {QStringLiteral("-i"), QStringLiteral("-o"), QStringLiteral("-e")}},
        {QStringLiteral("xvfb-run"), {QStringLiteral("-e"), QStringLiteral("-f"), QStringLiteral("-n"),
                                      QStringLiteral("-p"), QStringLiteral("-s"), QStringLiteral("-w"),
                                      QStringLiteral("--error-file"), QStringLiteral("--auth-file"),
                                      QStringLiteral("--server-num"), QStringLiteral("--xauth-protocol"),
                                      QStringLiteral("--server-args"), QStringLiteral("--wait")}}};
    return options.value(wrapper).contains(opt);
}

// Shell words, with a quoted span kept inside its word and its quotes
// dropped, so `-s "-screen 0 640x480x8"` is two words, not four.
QStringList shellWords(const QString &command) {
    QStringList words;
    QString word;
    bool inWord = false;
    QChar quote;
    for (const QChar c : command) {
        if (!quote.isNull()) {
            if (c == quote) quote = QChar();
            else word += c;
        } else if (c == QLatin1Char('\'') || c == QLatin1Char('"')) {
            quote = c;
            inWord = true;
        } else if (c.isSpace()) {
            if (inWord) words.append(word);
            word.clear();
            inWord = false;
        } else {
            word += c;
            inWord = true;
        }
    }
    if (inWord) words.append(word);
    return words;
}

// A ctest command in `run` that sets --timeout and runs serially. A `\`
// continuation is joined first; then each command between &&, ||, ;, | and
// newlines is read on its own, past VAR=value words, a `(`, wrappers and
// their options (with the value an option takes), and
// `timeout [options] <duration>`. Words follow shell quoting. So cmake's --parallel,
// or a script named run-ctest.sh, says nothing about ctest.
bool serialCtestWithTimeout(QString run) {
    static const QRegularExpression sep(QStringLiteral(R"(\n|&&|\|\||;|\|)"));
    run.replace(QStringLiteral("\\\n"), QStringLiteral(" "));
    for (const QString &command : run.split(sep)) {
        QStringList words = shellWords(command);
        auto dropOptions = [&words](const QString &wrapper) {
            while (!words.isEmpty() && words.first().startsWith(QLatin1Char('-'))) {
                const QString opt = words.takeFirst();
                // timeout's -k/-s take a value of their own.
                const bool timeoutValue = wrapper == QLatin1String("timeout")
                    && (opt == QLatin1String("-k") || opt == QLatin1String("-s")
                        || opt == QLatin1String("--kill-after") || opt == QLatin1String("--signal"));
                if (!words.isEmpty() && (timeoutValue || takesValue(wrapper, opt)))
                    words.removeFirst();
            }
        };
        while (!words.isEmpty()) {
            QString &w = words.first();
            while (w.startsWith(QLatin1Char('('))) w.remove(0, 1);
            if (w.isEmpty() || (w.contains(QLatin1Char('=')) && !w.startsWith(QLatin1Char('-')))) {
                words.removeFirst();
            } else if (isWrapper(w)) {
                dropOptions(words.takeFirst());
            } else if (w == QLatin1String("timeout")) {
                dropOptions(words.takeFirst());
                if (!words.isEmpty()) words.removeFirst();  // the duration
            } else {
                break;
            }
        }
        if (words.isEmpty() || (words.first() != QLatin1String("ctest")
                                && !words.first().endsWith(QLatin1String("/ctest"))))
            continue;
        bool timeout = false, parallel = false;
        for (const QString &w : words) {
            timeout |= w == QLatin1String("--timeout") || w.startsWith(QLatin1String("--timeout="));
            parallel |= w.startsWith(QLatin1String("-j")) || w == QLatin1String("--parallel")
                     || w.startsWith(QLatin1String("--parallel="));
        }
        if (timeout && !parallel) return true;
    }
    return false;
}

void checkTestParallelism(const CiWorkflows::Result &wf, QList<Finding> &out) {
    const QString level = QStringLiteral("CTEST_PARALLEL_LEVEL");
    for (const CiWorkflows::Workflow &w : wf.workflows)
        for (const CiWorkflows::Job &j : w.jobs)
            for (const CiWorkflows::Step &s : j.steps) {
                // The level set in any env, inline, or exported earlier in the step.
                if (!serialCtestWithTimeout(s.run) || s.run.contains(level)
                    || w.envKeys.contains(level) || j.envKeys.contains(level)
                    || s.envKeys.contains(level))
                    continue;
                Finding f = makeFinding("test_parallelism", Severity::Advice);
                f.workflow = w.name;
                f.job = j.name;
                f.step = s.displayName();
                f.extra = {{QStringLiteral("file"), w.file}};
                f.cites = {QStringLiteral("local-gate.md § 9 (test-parallelism row)")};
                f.message = QStringLiteral("ctest runs one test at a time here, and each test has "
                    "a --timeout. If the tests are isolated (no shared files, ports or global "
                    "state), ctest -j runs them side by side.");
                out.append(f);
            }
}

// ---- output -------------------------------------------------------------

QString cacheFromLog(const QString &log) {
    if (log.contains(QLatin1String("Cache restored from key"))) return QStringLiteral("hit");
    if (log.contains(QLatin1String("Cache not found for input keys"))) return QStringLiteral("miss");
    return QStringLiteral("unknown");
}

QJsonObject toJson(Finding f, const QJsonObject &logs) {
    std::stable_sort(f.evidence.begin(), f.evidence.end(),
                     [](const Evidence &a, const Evidence &b) { return a.t > b.t; });
    QJsonArray runs, shas, earlier;
    for (const Evidence &e : std::as_const(f.evidence)) {
        if (runs.size() < kMaxEvidence && !runs.contains(QJsonValue(double(e.run))))
            runs.append(double(e.run));
        if (shas.size() < kMaxEvidence && !shas.contains(QJsonValue(e.sha))) shas.append(e.sha);
        const QJsonObject at{{QStringLiteral("run"), double(e.run)}, {QStringLiteral("attempt"), e.attempt}};
        if (e.attempt > 0 && runs.contains(QJsonValue(double(e.run))) && !earlier.contains(at))
            earlier.append(at);
    }
    QJsonObject o{{QStringLiteral("check"), f.check},
                  {QStringLiteral("severity"), f.severity == Severity::Problem
                                                   ? QStringLiteral("problem") : QStringLiteral("advice")},
                  {QStringLiteral("workflow"), CiWorkflows::orNull(f.workflow)},
                  {QStringLiteral("job"), CiWorkflows::orNull(f.job)},
                  {QStringLiteral("step"), CiWorkflows::orNull(f.step)},
                  {QStringLiteral("message"), f.message},
                  {QStringLiteral("runs"), runs},
                  {QStringLiteral("shas"), shas},
                  {QStringLiteral("cites"), QJsonArray::fromStringList(f.cites)}};
    if (!earlier.isEmpty()) o[QStringLiteral("earlier_attempts")] = earlier;
    for (auto it = f.extra.constBegin(); it != f.extra.constEnd(); ++it) o[it.key()] = it.value();
    if (f.timing) {
        const QJsonValue log = logs.value(QString::number(f.logJob));
        o[QStringLiteral("cache")] = log.isString() ? cacheFromLog(log.toString())
                                                    : QStringLiteral("unknown");
    }
    return o;
}

// ANTS-6425 — how long each workflow's runs take: its successful runs in the
// window, each by its latest attempt, from the first job's start to the last
// one's end. The queue wait is from the first job's creation to that start.
QJsonArray durationsOf(const QList<RunRec> &runs) {
    struct Times { QList<double> took, waited; };
    QMap<QString, Times> byWorkflow;
    for (const RunRec &r : runs) {
        if (r.status != QLatin1String("completed") || r.conclusion != QLatin1String("success"))
            continue;
        QDateTime created, started, ended;
        for (const JobRec &j : r.attempts.at(r.attempt - 1)) {
            const qint64 span = j.span();
            if (j.conclusion == QLatin1String("skipped") || span < 0) continue;
            const QDateTime end = j.started.addSecs(span);
            if (!started.isValid() || j.started < started) started = j.started;
            if (!ended.isValid() || end > ended) ended = end;
            if (j.created.isValid() && (!created.isValid() || j.created < created))
                created = j.created;
        }
        if (!started.isValid()) continue;
        Times &t = byWorkflow[r.workflow];
        t.took.append(double(started.secsTo(ended)));
        if (created.isValid()) t.waited.append(double(std::max<qint64>(0, created.secsTo(started))));
    }
    QJsonArray out;
    for (auto it = byWorkflow.begin(); it != byWorkflow.end(); ++it) {
        QList<double> &took = it->took;
        std::sort(took.begin(), took.end());
        const qsizetype rank90 = qsizetype(std::ceil(double(took.size()) * 0.9)) - 1;
        out.append(QJsonObject{
            {QStringLiteral("workflow"), it.key()},
            {QStringLiteral("runs"), int(took.size())},
            {QStringLiteral("median_secs"), std::round(median(took))},
            {QStringLiteral("p90_secs"), took.at(rank90)},
            {QStringLiteral("max_secs"), took.last()},
            {QStringLiteral("queue_wait_median_secs"),
             it->waited.isEmpty() ? QJsonValue() : QJsonValue(std::round(median(it->waited)))}});
    }
    return out;
}

// ANTS-6722 — the caller marks a history read from a fork whose repository
// it could not choose: gh has no default and the current branch tracks no
// GitHub remote. A problem, because every other finding may be about the
// wrong repository.
void checkRepoAmbiguous(const QJsonObject &history, QList<Finding> &found) {
    const QJsonObject amb = history.value(QStringLiteral("repo_ambiguous")).toObject();
    if (amb.isEmpty()) return;
    QStringList others;
    for (const auto elems = amb.value(QStringLiteral("others")).toArray();
         const QJsonValue &v : elems)
        others << v.toString();
    Finding f = makeFinding("repo_ambiguous", Severity::Problem);
    f.message = QStringLiteral(
        "This report reads %1, gh's pick, not %2: gh has no default repository "
        "and the current branch tracks no GitHub remote. "
        "Run gh repo set-default <owner/name> to choose.")
        .arg(amb.value(QStringLiteral("read")).toString(),
             others.join(QStringLiteral(" or ")));
    found.append(f);
}

}  // namespace

Analysis analyse(const QJsonObject &history, const CiWorkflows::Result &workflows,
                 const QDateTime &now, int days, const CiWorkflows::BySha &atCommit) {
    Analysis a;
    QList<RunRec> owned = readRuns(history, now, days);
    link(owned);
    // Jobs point into `owned`; read it only through this const view, so
    // nothing detaches it and moves the jobs out from under them.
    const QList<RunRec> &runs = owned;
    const QList<Matched> jobs = matchJobs(runs, workflows, atCommit, a.unread);
    const QJsonObject logs = history.value(QStringLiteral("logs")).toObject();

    QList<Finding> found;
    checkFlaky(runs, logs, found);
    checkAlternating(runs, found);
    checkNearBudget(jobs, found);
    checkBudgetTrend(jobs, found);
    checkScheduledRed(runs, found);
    checkQueueWait(jobs, found);
    checkAnnotations(runs, history.value(QStringLiteral("annotations")).toObject(), found);
    checkRunnerLatest(workflows, found);
    checkCacheSize(history.value(QStringLiteral("cache_usage")).toObject(), found);
    checkCacheKeys(workflows, found);
    checkCacheSave(workflows, found);
    checkTestParallelism(workflows, found);
    checkRepoAmbiguous(history, found);

    // Logs the findings read, problems first: flaky, then near_budget, then trend.
    for (const char *check : {"flaky", "near_budget", "budget_trend"})
        for (const Finding &f : found)
            if (f.check == QLatin1String(check) && f.logJob && !a.logJobs.contains(f.logJob))
                a.logJobs.append(f.logJob);

    std::stable_sort(found.begin(), found.end(), [](const Finding &x, const Finding &y) {
        const auto key = [](const Finding &f) {
            return std::make_tuple(f.severity != Severity::Problem, f.check, f.workflow,
                                   f.job, f.step);
        };
        return key(x) < key(y);
    });
    int problems = 0;
    for (const Finding &f : found) {
        a.findings.append(toJson(f, logs));
        problems += f.severity == Severity::Problem;
    }
    a.counts = {{QStringLiteral("problem"), problems},
                {QStringLiteral("advice"), int(found.size()) - problems}};
    a.runs = int(runs.size());
    a.durations = durationsOf(runs);
    QStringList names;
    for (const RunRec &r : runs)
        if (!names.contains(r.workflow)) names.append(r.workflow);
    names.sort();
    a.workflows = QJsonArray::fromStringList(names);
    for (const CiWorkflows::Workflow &w : workflows.workflows)
        a.files.append(QJsonObject{{QStringLiteral("file"), w.file}, {QStringLiteral("workflow"), w.name}});
    return a;
}

QJsonObject checkSummary(const QJsonObject &checkRunsReply) {
    const QJsonArray runs = checkRunsReply.value(QStringLiteral("check_runs")).toArray();
    int pass = 0, fail = 0, pending = 0, skipped = 0;
    QStringList failing, waiting;
    for (const QJsonValue &v : runs) {
        const QJsonObject r = v.toObject();
        const QString name = r.value(QStringLiteral("name")).toString();
        const QString conclusion = r.value(QStringLiteral("conclusion")).toString();
        if (r.value(QStringLiteral("status")).toString() != QLatin1String("completed")) {
            ++pending;
            waiting << name;
        } else if (conclusion == QLatin1String("success")) {
            ++pass;
        } else if (conclusion == QLatin1String("neutral") || conclusion == QLatin1String("skipped")) {
            ++skipped;
        } else {
            ++fail;
            failing << name;
        }
    }
    for (QStringList *names : {&failing, &waiting}) {
        names->sort();
        names->removeDuplicates();
    }
    const int total = int(runs.size());
    return {{QStringLiteral("total"), total},
            {QStringLiteral("counts"), QJsonObject{{QStringLiteral("pass"), pass},
                                                   {QStringLiteral("fail"), fail},
                                                   {QStringLiteral("pending"), pending},
                                                   {QStringLiteral("skipped"), skipped}}},
            {QStringLiteral("failing"), QJsonArray::fromStringList(failing)},
            {QStringLiteral("pending"), QJsonArray::fromStringList(waiting)},
            {QStringLiteral("truncated"),
             checkRunsReply.value(QStringLiteral("total_count")).toInt(total) > total}};
}

}  // namespace CiReport
