#include "sessionmemory.h"

#include "configpaths.h"
#include "futurecallback.h"
#include "procstat.h"
#include "secretredact.h"
#include "shellutils.h"

#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSemaphore>

#include <csignal>
#include <limits>
#include <poll.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace sessionmemory {
namespace {

QByteArray readProc(const QString &path, int limit = 65536) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    const auto bytes = file.read(limit + 1);
    return bytes.size() <= limit ? bytes : QByteArray();
}

qint64 kilobytes(const QString &path, const QByteArray &key) {
    for (const auto &line : readProc(path).split('\n')) {
        if (!line.startsWith(key)) continue;
        bool ok;
        const auto n = line.mid(key.size()).simplified().split(' ').first().toLongLong(&ok);
        if (ok && n >= 0) return n;
    }
    return -1;
}

bool validId(const QString &id) {
    static const QRegularExpression pattern(
        QStringLiteral("\\A[0-9a-f]{8}-(?:[0-9a-f]{4}-){3}[0-9a-f]{12}\\z"));
    return pattern.match(id).hasMatch();
}

QString displayText(QString text) {
    static const QRegularExpression controls(QStringLiteral("[\\p{Cc}\\p{Cf}\\p{Zl}\\p{Zp}]"));
    text.remove(controls);
    return SecretRedact::scrub(SecretRedact::stripUrlCredentials(text)).text;
}

}  // namespace

qint64 memAvailableKb(const QString &procRoot) {
    return kilobytes(procRoot + "/meminfo", "MemAvailable:");
}

QHash<pid_t, TreeSample> sampleTrees(const QList<pid_t> &roots, const QString &procRoot) {
    QHash<pid_t, TreeSample> trees;
    if (roots.isEmpty()) return trees;
    QHash<pid_t, QList<pid_t>> children;
    QHash<pid_t, qint64> ticks;
    const QDir proc(procRoot);
    for (const auto &name : proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Unsorted)) {
        const pid_t pid = name.toInt();
        if (pid <= 0) continue;
        const auto fields = procstat::fieldsAfterComm(QString::fromUtf8(readProc(proc.filePath(name + "/stat"))));
        if (fields.size() < 13) continue;
        children[fields[1].toInt()].append(pid);
        ticks[pid] = fields[11].toLongLong() + fields[12].toLongLong();
    }

    struct Memory { qint64 kb; bool approximate; };
    QHash<pid_t, Memory> memory;
    for (pid_t root : roots) {
        TreeSample tree;
        QList<pid_t> pending{root};
        while (!pending.isEmpty()) {
            const pid_t pid = pending.takeFirst();
            if (tree.counters.contains(pid) || !ticks.contains(pid)) continue;
            if (tree.counters.size() == kMaxTreePids) {
                tree.capped = true;
                break;
            }
            tree.counters[pid] = ticks.value(pid);
            pending.append(children.value(pid));
            if (!memory.contains(pid)) {
                const QString path = proc.filePath(QString::number(pid));
                const qint64 pss = kilobytes(path + "/smaps_rollup", "Pss:");
                memory[pid] = pss >= 0 ? Memory{pss, false} : Memory{kilobytes(path + "/status", "VmRSS:"), true};
            }
            const auto value = memory.value(pid);
            if (value.kb < 0) continue;
            tree.approximate |= value.approximate;
            tree.pssKb += value.kb;
            tree.cpuTicks += tree.counters.value(pid);
            ++tree.processes;
        }
        trees.insert(root, tree);
    }
    return trees;
}

ParkVerdict parkVerdict(const ParkInput &in, bool automatic, qint64 minIdleMs, int busyCpuMs) {
    using V = ParkVerdict;
    if (in.state == ClaudeState::NotRunning) return V::NotRunning;
    if (!in.resumableId) return V::NoSession;
    if (in.awaitingInput) return V::WaitingOnUser;
    if (in.state != ClaudeState::Idle) return V::Busy;
    if (!in.composerEmpty) return V::DraftInComposer;
    if (in.cpuMsLastMinute >= busyCpuMs) return V::ChildrenBusy;
    if (automatic && in.idleMs < minIdleMs) return V::TooRecent;
    if (automatic && in.focusedTab) return V::Focused;
    return V::Ok;
}

MemLevel nextLevel(MemLevel current, qint64 availKb, qint64 warnKb, qint64 criticalKb) {
    constexpr qint64 band = 512 * 1024;
    if (availKb < 0) return current;
    if (availKb < criticalKb || (current == MemLevel::Critical && availKb <= criticalKb + band))
        return MemLevel::Critical;
    if (availKb < warnKb || (current != MemLevel::Ok && availKb <= warnKb + band))
        return MemLevel::Low;
    return MemLevel::Ok;
}

QStringList allowedFlags(const QStringList &arguments) {
    QStringList flags;
    for (qsizetype i = 0; i < arguments.size(); ++i) {
        const QString &flag = arguments[i];
        if (flag == "--") break;
        if (flag == "--dangerously-skip-permissions") flags << flag;
        if (flag != "--model" && flag != "--permission-mode" && flag != "--add-dir") continue;
        if (i + 1 < arguments.size() && !arguments[i + 1].isEmpty() && !arguments[i + 1].startsWith('-'))
            flags << flag << arguments[++i];
    }
    return flags;
}

QString resumeCommand(const ParkedRecord &record) {
    if (!validId(record.sessionId) || !record.cwd.startsWith('/') || displayText(record.cwd) != record.cwd)
        return {};
    QString command = "cd " + shellQuote(record.cwd) + " && claude --resume " + shellQuote(record.sessionId);
    for (const QString &arg : allowedFlags(record.flags)) {
        if (displayText(arg) != arg) return {};
        command += ' ' + shellQuote(arg);
    }
    return command;
}

ParkResult terminateAndWait(pid_t pid, int timeoutMs, std::optional<qulonglong> expected) {
    if (pid <= 1) return ParkResult::NoSuchProcess;
    if (!expected) expected = ClaudeIntegration::processStartTicks(pid);
    // Open first, then verify. Even reuse between the check and TERM cannot
    // redirect the signal. A kernel without pidfds cannot safely park.
#if defined(SYS_pidfd_open) && defined(SYS_pidfd_send_signal)
    const int fd = int(::syscall(SYS_pidfd_open, pid, 0));
    if (fd < 0) return ParkResult::NoSuchProcess;
    const auto close = qScopeGuard([fd] { ::close(fd); });
    if (!expected || ClaudeIntegration::processStartTicks(pid) != expected) return ParkResult::NoSuchProcess;
    if (::syscall(SYS_pidfd_send_signal, fd, SIGTERM, nullptr, 0) < 0) return ParkResult::NoSuchProcess;
    pollfd process{fd, POLLIN, 0};
    QElapsedTimer elapsed;
    elapsed.start();
    for (;;) {
        const int remaining = std::max(0, timeoutMs - int(elapsed.elapsed()));
        const int result = ::poll(&process, 1, remaining);
        if (result > 0 && (process.revents & POLLIN)) return ParkResult::Exited;
        if (result >= 0 || errno != EINTR || !remaining) return ParkResult::StillRunning;
    }
#else
    Q_UNUSED(timeoutMs);
    return ParkResult::NoSuchProcess;
#endif
}

}  // namespace sessionmemory

using namespace sessionmemory;

namespace {

constexpr int kTickMs = 5000;
constexpr int kSamples = 60000 / kTickMs;
constexpr int kParkIntervalMs = 10000;
constexpr int kExitTimeoutMs = 10000;

QString workingDirectory(pid_t pid) {
    return QFile::symLinkTarget(QString("/proc/%1/cwd").arg(pid));
}

ParkedRecord preparePark(const SessionMonitor::Facts &facts) {
    const pid_t pid = facts.claudePid;
    if (pid <= 1 || pid == facts.shellPid || !facts.startTicks ||
        ClaudeIntegration::findClaudeChildPid(facts.shellPid) != pid ||
        ClaudeIntegration::processStartTicks(pid) != facts.startTicks ||
        !QFileInfo(facts.transcriptPath).isFile()) return {};

    // A /clear or a new turn can get ahead of the tracker's next poll.
    const auto live = ClaudeIntegration::recordedSession(pid, ConfigPaths::claudeSessionsDir());
    if (!live.id.isEmpty() && (live.id != facts.sessionId || !live.idle)) return {};
    const QString cwd = workingDirectory(pid);
    if (cwd.isEmpty() || !QFileInfo(cwd).isDir()) return {};
    const auto bytes = readProc(QString("/proc/%1/cmdline").arg(pid));
    if (bytes.isEmpty() || !bytes.endsWith('\0')) return {};
    const auto text = QString::fromUtf8(bytes.constData(), bytes.size());
    if (text.toUtf8() != bytes) return {};
    const QStringList args = text.split(QChar::Null);
    return {facts.sessionId, cwd, allowedFlags(args), pid};
}

qint64 deltaTicks(const TreeSample &before, const TreeSample &after) {
    if (before.counters.isEmpty()) return 0;
    qint64 delta = 0;
    for (auto it = after.counters.cbegin(); it != after.counters.cend(); ++it) {
        const qint64 old = before.counters.value(it.key());
        delta += it.value() < old ? it.value() : it.value() - old;
    }
    return delta;
}

}  // namespace

qint64 SessionMonitor::History::cpuMs(const TreeSample &fresh) const {
    const long hz = ::sysconf(_SC_CLK_TCK);
    if (hz <= 0 || fresh.capped || last.capped) return std::numeric_limits<qint64>::max();
    qint64 ticks = deltaTicks(last, fresh);
    for (const auto &sample : samples) ticks += sample.delta;
    return ticks * 1000 / hz;
}

SessionMonitor::SessionMonitor(Tabs tabs, Actions actions, QObject *parent)
    : QObject(parent), m_tabs(std::move(tabs)), m_actions(std::move(actions)) {
    connect(&m_timer, &QTimer::timeout, this, &SessionMonitor::sample);
    m_timer.setTimerType(Qt::PreciseTimer);
    m_timer.start(kTickMs);
}

void SessionMonitor::configure(const Config::SessionManagerSettings &settings) {
    m_settings = settings;
    emit sampled();
}

void SessionMonitor::sample() {
    if (m_sampling) return;
    m_sampling = true;
    // Count timer ticks so variation in worker completion times cannot skip a step.
    m_sampleTime += kTickMs;
    QHash<pid_t, pid_t> shells;
    for (const Tab &tab : m_tabs()) shells[tab.facts.shellPid] = tab.facts.claudePid;
    struct Sample {
        QHash<pid_t, TreeSample> trees;
        QHash<pid_t, QString> projects;
        qint64 available;
    };
    onFutureFinished(runOnGlobalPool([shells] {
        Sample s{sampleTrees(shells.keys()), {}, memAvailableKb()};
        for (auto it = shells.cbegin(); it != shells.cend(); ++it)
            if (it.value() > 0) s.projects[it.key()] = QFileInfo(workingDirectory(it.value())).fileName();
        return s;
    }), this, [this, shells](const QFuture<Sample> &result) {
        m_sampling = false;
        const auto s = result.result();
        for (const auto &tab : m_tabs()) {
            const pid_t shell = tab.facts.shellPid;
            if (!shells.contains(shell)) continue;
            auto &history = m_history[shell];
            const auto tree = s.trees.value(shell);
            history.samples.append({tree.pssKb, tree.cpuTicks, deltaTicks(history.last, tree)});
            if (history.samples.size() > kSamples) history.samples.removeFirst();
            history.last = tree;
            if (shells.value(shell) == tab.facts.claudePid) history.project = s.projects.value(shell);
        }
        observe(s.available, m_sampleTime, [this](const Facts &facts) { park(facts, true); });
        emit sampled();
    });
}

QList<SessionMonitor::Row> SessionMonitor::rows() const {
    QList<Row> list;
    const auto now = QDateTime::currentMSecsSinceEpoch();
    for (Tab tab : m_tabs()) {
        const auto &facts = tab.facts;
        const auto &state = tab.state;
        const auto *record = parkedRecord(facts.shellPid);
        const bool parked = record && state.state == ClaudeState::NotRunning && !facts.claudePid;
        if (!facts.claudePid && !parked) continue;
        const auto history = m_history.value(facts.shellPid);
        tab.title = displayText(tab.title);
        const auto project = parked ? QFileInfo(record->cwd).fileName() : history.project;
        const ParkInput input{facts.claudePid ? state.state : ClaudeState::NotRunning,
            state.awaitingInput, validId(facts.sessionId),
            state.idleSinceMs ? std::max<qint64>(0, now - state.idleSinceMs) : 0,
            !tab.mayHoldDraft && tab.lastKeystrokeMs < state.idleSinceMs, history.cpuMs(), tab.focused};
        list.append({tab, input, history.last, displayText(project), parked});
    }
    std::stable_sort(list.begin(), list.end(), [](const Row &a, const Row &b) {
        return a.memory.pssKb > b.memory.pssKb;
    });
    return list;
}

ParkVerdict SessionMonitor::verdict(const Row &row, bool automatic) const {
    return parkVerdict(row.input, automatic, m_settings.minIdleMinutes * 60000LL, m_settings.busyCpuMs);
}

void SessionMonitor::observe(qint64 available, qint64 nowMs, const std::function<void(const Facts &)> &parkOne) {
    m_available = available;
    if (available < 0) return;
    const auto previous = m_level;
    m_level = nextLevel(previous, available, m_settings.warnMb * 1024LL, m_settings.criticalMb * 1024LL);
    if (previous != m_level) {
        emit pressure(m_level != MemLevel::Ok);
        m_announced = false;
        if (m_level == MemLevel::Low) {
            QStringList names;
            for (const auto &row : rows()) {
                if (verdict(row, false) == ParkVerdict::Ok) names << row.tab.title;
                if (names.size() == 3) break;
            }
            emit message(names.isEmpty() ? tr("Memory is low. No session can be parked yet.")
                                         : tr("Memory is low. Consider parking %1.").arg(names.join(", ")));
        }
    }
    if (m_level != MemLevel::Critical || !m_settings.autoPark || parking() || nowMs < m_nextPark) return;
    m_nextPark = nowMs + kParkIntervalMs;
    const auto candidates = rows();
    const Row *best = nullptr;
    for (const auto &row : candidates) {
        if (verdict(row, true) == ParkVerdict::Ok && !parkedRecord(row.tab.facts.shellPid)
            && (!best || row.input.idleMs > best->input.idleMs)) best = &row;
    }
    if (best) {
        m_announced = false;
        parkOne(best->tab.facts);
    } else if (!m_announced) {
        m_announced = true;
        emit message(tr("Memory is critically low. No session can be parked safely."));
    }
}

bool SessionMonitor::eligible(const Facts &facts, bool automatic, const TreeSample &fresh) const {
    if (automatic && (!m_settings.autoPark || m_level != MemLevel::Critical || m_available < 0 ||
        nextLevel(m_level, m_available, m_settings.warnMb * 1024LL, m_settings.criticalMb * 1024LL)
            != MemLevel::Critical)) return false;
    if (parkedRecord(facts.shellPid)) return false;
    for (Row row : rows()) {
        if (row.tab.facts != facts) continue;
        row.input.cpuMsLastMinute = m_history.value(facts.shellPid).cpuMs(fresh);
        return verdict(row, automatic) == ParkVerdict::Ok;
    }
    return false;
}

void SessionMonitor::park(const Facts &facts, bool automatic) {
    if (parking() || !eligible(facts, automatic, {})) return;
    const pid_t shell = facts.shellPid;
    m_parking = shell;
    m_cancelled = false;
    QString title;
    for (const auto &tab : m_tabs())
        if (tab.facts == facts) title = displayText(tab.title);

    // Keep the worker at the point of signalling while the GUI rechecks
    // the tab. A second queued job could run long after that decision.
    struct Request {
        QPromise<ParkedRecord> prepared;
        TreeSample tree;
        QSemaphore decision;
        bool approved = false;
    };
    const auto request = std::make_shared<Request>();
    request->prepared.start();
    onFutureFinished(request->prepared.future(), this, [this, request, facts, automatic](const auto &ready) {
        const auto record = ready.result();
        if (!m_cancelled && record.claudePid == facts.claudePid && record.sessionId == facts.sessionId
            && !resumeCommand(record).isEmpty() && eligible(facts, automatic, request->tree)) {
            m_parked.insert(facts.shellPid, record);
            request->approved = true;
        }
        request->decision.release();
    });
    onFutureFinished(runOnGlobalPool([facts, request, actions = m_actions] {
        ParkedRecord record;
        if (actions.prepare) {
            record = actions.prepare(facts);
        } else {
            request->tree = sampleTrees({facts.shellPid}).value(facts.shellPid);
            if (request->tree.counters.contains(facts.claudePid)) record = preparePark(facts);
        }
        request->prepared.addResult(record);
        request->prepared.finish();
        // The window may have closed. Never wait past the next sampling interval.
        if (!request->decision.tryAcquire(1, kTickMs) || !request->approved) return ParkResult::NoSuchProcess;
        if (actions.terminate) return actions.terminate(facts.claudePid, kExitTimeoutMs, facts.startTicks);
        return terminateAndWait(facts.claudePid, kExitTimeoutMs, facts.startTicks);
    }), this, [this, shell, title](const QFuture<ParkResult> &done) {
        finish(shell, title, done.result());
    });
}

void SessionMonitor::finish(pid_t shell, const QString &title, ParkResult result) {
    m_parking = 0;
    if (result != ParkResult::Exited) m_parked.remove(shell);
    emit parkFinished(shell, result);
    emit recordsChanged();
    if (result == ParkResult::Exited) emit message(tr("Parked %1.").arg(title));
    else if (result == ParkResult::StillRunning)
        emit message(tr("Could not park %1. Claude is still running. Check the tab.").arg(title));
    else emit message(tr("Could not safely park this session. Check the tab and try again."));
}

const ParkedRecord *SessionMonitor::parkedRecord(pid_t shell) const {
    auto it = m_parked.constFind(shell);
    return it == m_parked.cend() ? nullptr : &it.value();
}

void SessionMonitor::forget(pid_t shell) {
    if (m_parking == shell) m_cancelled = true;
    m_history.remove(shell);
    resumed(shell);
}

void SessionMonitor::reconcile(pid_t shell) {
    const auto *record = parkedRecord(shell);
    if (!record) return;
    for (const auto &tab : m_tabs()) {
        const auto &facts = tab.facts;
        if (facts.shellPid != shell) continue;
        if (!facts.claudePid) {
            emit recordsChanged();
            return;
        }
        if (facts.claudePid == record->claudePid) return;
    }
    resumed(shell);
}

void SessionMonitor::resumed(pid_t shell) {
    if (m_parked.remove(shell)) emit recordsChanged();
}
