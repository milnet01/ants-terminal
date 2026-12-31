// ANTS-5172 — see sessionprocesses.h.

#include "sessionprocesses.h"

#include "claudeintegration.h"
#include "commandledger.h"
#include "mcprefusal.h"
#include "proctree.h"
#include "secretredact.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cmath>
#include <csignal>
#include <filesystem>
#include <poll.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <vector>

namespace sessionprocs {
namespace {

constexpr int kMaxRows = 100;            // processes in one reply
constexpr int kMaxFinishedJobs = 10;
constexpr int kMaxJobRecords = 300;      // cc-job keeps thousands; the newest are read
constexpr int kMaxCommandChars = 200;
constexpr int kMaxTailLineChars = 300;
constexpr int kTailBytes = 16 * 1024;
constexpr int kDefaultTailLines = 3;
constexpr int kDefaultGraceMs = 3000;
constexpr int kMaxGraceMs = 10000;
constexpr int kKillWaitMs = 1000;
constexpr int kKillRounds = 3;

using Processes = QMap<pid_t, proctree::Process>;

QJsonObject refusal(const char *code, const QString &message) {
    return mcp::refusal(QLatin1String(code), QStringLiteral("processes: ") + message);
}

// One picture of /proc, with what is read per process kept for the call.
class Snapshot {
public:
    explicit Snapshot(QString root) : m_root(std::move(root)), all(proctree::scan(m_root)) {
        for (auto it = all.cbegin(); it != all.cend(); ++it) children[it->ppid].append(it.key());
    }

    QString path(pid_t pid, const char *file) const {
        return QStringLiteral("%1/%2/%3").arg(m_root).arg(pid).arg(QLatin1String(file));
    }
    const QByteArray &cmdline(pid_t pid) const {
        auto it = m_cmdlines.find(pid);
        // A longer command line than read() allows still names its program.
        if (it == m_cmdlines.end()) it = m_cmdlines.insert(pid, proctree::read(path(pid, "cmdline"), 1 << 21));
        return *it;
    }
    bool isClaude(pid_t pid) const { return ClaudeIntegration::isClaudeCommandLine(cmdline(pid)); }
    bool isTerminal(pid_t pid) const {
        std::error_code failed;
        const auto exe = std::filesystem::read_symlink(path(pid, "exe").toStdString(), failed);
        // A rebuild leaves "ants-terminal (deleted)" behind a running one.
        return !failed && QString::fromStdString(exe.filename().string()).section(' ', 0, 0)
                              == QLatin1String("ants-terminal");
    }
    QString cwd(pid_t pid) const {
        std::error_code failed;
        const auto dir = std::filesystem::read_symlink(path(pid, "cwd").toStdString(), failed);
        return failed ? QString() : QString::fromStdString(dir.string());
    }
    QList<pid_t> ancestors(pid_t pid) const {
        QList<pid_t> chain;
        for (pid_t p = all.value(pid).ppid; p > 0 && !chain.contains(p); p = all.value(p).ppid)
            chain.append(p);
        return chain;
    }
    // `pid` and everything below it, parents first.
    QList<pid_t> tree(pid_t pid) const {
        QList<pid_t> found{pid};
        for (qsizetype i = 0; i < found.size(); ++i)
            for (const pid_t child : children.value(found[i]))
                if (!found.contains(child)) found.append(child);
        return found;
    }
    // What the process was started with that says where it came from.
    struct Marks {
        pid_t claude = 0;   // CLAUDE_PID, which Claude Code gives each command.
        QByteArray tab;     // ANTS_OSC133_TAB, which a terminal gives each shell.
    };
    const Marks &marks(pid_t pid) const {
        auto it = m_marks.find(pid);
        if (it != m_marks.end()) return *it;
        Marks found;
        const auto entries = proctree::read(path(pid, "environ"), 1 << 21).split('\0');
        for (const QByteArray &entry : entries) {
            if (entry.startsWith("CLAUDE_PID=")) found.claude = entry.mid(11).toInt();
            else if (entry.startsWith("ANTS_OSC133_TAB=")) found.tab = entry.mid(16);
        }
        return *m_marks.insert(pid, found);
    }
    // The Claude that started `pid`: 0 for none, -1 for one that has ended.
    // With no Claude above it, the nearest mark decides, so a worker that
    // cleared its environment still belongs to the Claude its server names.
    pid_t startedBy(pid_t pid) const {
        QList<pid_t> line = ancestors(pid);
        // Before any mark: what a Claude starts other than a command inherits
        // the mark of the Claude that started that Claude. And what a terminal
        // runs is the user's, whatever mark the terminal itself was given.
        for (const pid_t p : std::as_const(line)) {
            if (isClaude(p)) return p;
            if (isTerminal(p)) return 0;
        }
        line.prepend(pid);
        for (const pid_t p : std::as_const(line)) {
            if (const pid_t claude = marks(p).claude; claude > 0) {
                // A pid taken again after that Claude ended is a later start.
                // One that lives but does not look like a Claude is still
                // named, so that nobody else may claim its processes.
                const bool ended = !all.contains(claude) || all.value(claude).start > all.value(p).start;
                return ended ? -1 : claude;
            }
            if (!marks(p).tab.isEmpty()) return 0;   // a tab's, by the user
        }
        return 0;
    }
    // The nearest tab mark at or above `pid`.
    QByteArray tabOf(pid_t pid) const {
        QList<pid_t> line = ancestors(pid);
        line.prepend(pid);
        for (const pid_t p : line)
            if (!marks(p).tab.isEmpty()) return marks(p).tab;
        return {};
    }
    // The sockets a process holds, by inode. Empty for another user's.
    QSet<QByteArray> sockets(pid_t pid) const {
        QSet<QByteArray> inodes;
        std::error_code failed;
        std::filesystem::directory_iterator it(path(pid, "fd").toStdString(), failed), end;
        for (; !failed && it != end; it.increment(failed)) {
            std::error_code gone;
            const QByteArray target = QByteArray::fromStdString(
                std::filesystem::read_symlink(it->path(), gone).string());
            if (!gone && target.startsWith("socket:[")) inodes.insert(target.mid(8).chopped(1));
        }
        return inodes;
    }
    // TCP ports something listens on, by socket inode.
    const QHash<QByteArray, int> &listeners() const {
        if (m_listenersRead) return m_listeners;
        m_listenersRead = true;
        for (const char *table : {"/net/tcp", "/net/tcp6"}) {
            QFile file(m_root + QLatin1String(table));
            if (!file.open(QIODevice::ReadOnly)) continue;
            for (const QByteArray &line : file.readAll().split('\n')) {
                const auto fields = line.simplified().split(' ');
                if (fields.size() < 10 || fields[3] != "0A") continue;   // 0A: LISTEN
                bool ok = false;
                const int port = fields[1].mid(fields[1].lastIndexOf(':') + 1).toInt(&ok, 16);
                if (ok) m_listeners.insert(fields[9], port);
            }
        }
        return m_listeners;
    }
    QList<int> ports(pid_t pid) const {
        QSet<int> found;
        if (!listeners().isEmpty())
            for (const QByteArray &inode : sockets(pid))
                if (const auto at = listeners().constFind(inode); at != listeners().cend()) found.insert(*at);
        QList<int> sorted(found.cbegin(), found.cend());
        std::sort(sorted.begin(), sorted.end());
        return sorted;
    }
    double uptime() const {
        return proctree::read(m_root + QStringLiteral("/uptime")).split(' ').value(0).toDouble();
    }

private:
    QString m_root;
    mutable QHash<pid_t, QByteArray> m_cmdlines;
    mutable QHash<pid_t, Marks> m_marks;
    mutable QHash<QByteArray, int> m_listeners;
    mutable bool m_listenersRead = false;

public:
    const Processes all;
    QHash<pid_t, QList<pid_t>> children;
};

// One tab, or one Claude outside any Ants tab.
struct Group {
    pid_t root = 0;
    bool shell = false;              // `root` is a tab's shell, not a Claude.
    bool mine = false;
    QSet<pid_t> members;
};

// Puts into each group what is below its root now, and what let go of its
// parent but still carries the mark of the tab or of a Claude in it.
void fill(const Snapshot &now, QList<Group> &groups) {
    QSet<pid_t> placed;
    QHash<QByteArray, int> byTab;
    QHash<pid_t, int> byClaude;
    for (int i = 0; i < groups.size(); ++i) {
        Group &g = groups[i];
        if (g.shell)
            if (const auto tab = now.marks(g.root).tab; !tab.isEmpty()) byTab.insert(tab, i);
        for (const pid_t pid : now.tree(g.root)) {
            placed.insert(pid);
            if (pid != g.root) g.members.insert(pid);
            if (now.isClaude(pid)) byClaude.insert(pid, i);
        }
    }
    for (auto it = now.all.cbegin(); it != now.all.cend(); ++it) {
        if (placed.contains(it.key())) continue;
        const pid_t claude = now.startedBy(it.key());
        // What a live Claude started is never the tab's of another one.
        const int home = claude > 0 ? byClaude.value(claude, -1) : byTab.value(now.tabOf(it.key()), -1);
        if (home >= 0) groups[home].members.insert(it.key());
    }
}

// The caller's own group, or one with no root when nothing says which it is.
Group ownGroup(const Snapshot &now, pid_t self) {
    Group g;
    g.mine = true;
    const QList<pid_t> above = now.ancestors(self);
    for (qsizetype i = 0; i + 1 < above.size(); ++i)
        if (now.isTerminal(above[i + 1])) {
            g.root = above[i];
            g.shell = true;
            return g;
        }
    for (const pid_t pid : above)
        if (now.isClaude(pid)) {
            g.root = pid;
            return g;
        }
    return g;
}

// Every shell an Ants terminal of this user runs in a tab.
QList<pid_t> tabShells(const Snapshot &now) {
    QList<pid_t> shells;
    for (auto it = now.all.cbegin(); it != now.all.cend(); ++it)
        if (it->tty != 0 && it->session == it.key() && now.isTerminal(it->ppid)) shells.append(it.key());
    return shells;
}

// Who asks, and what they may stop.
class Caller {
public:
    Caller(const Snapshot &now, pid_t self) : m_now(now), m_self(now.ancestors(self)) {
        for (const pid_t pid : std::as_const(m_self))
            if (now.isClaude(pid)) {
                m_claude = pid;
                break;
            }
        m_self.prepend(self);
        m_tty = now.all.value(m_claude ? m_claude : self).tty;
    }
    // Why `pid` and what is below it are not the caller's to stop, or empty.
    // `own` is the caller's group.
    QString refuses(const Group &own, pid_t pid) const {
        const pid_t by = m_now.startedBy(pid);
        // A leftover of a Claude that ended is fair game in the same tab. What
        // the user started, or another live Claude, is not.
        if (!own.members.contains(pid) || by == 0 || (by > 0 && by != m_claude))
            return QStringLiteral("pid %1 was not started by this Claude session").arg(pid);
        return holds(m_now.tree(pid));
    }
    // Why one of `tree` must not be signalled, or empty.
    QString holds(const QList<pid_t> &tree) const {
        for (const pid_t p : tree) {
            const char *what = m_self.contains(p) ? "this session"
                               : m_now.isClaude(p) ? "a Claude session"
                               : m_now.isTerminal(p) ? "an Ants terminal" : nullptr;
            // Claude's commands have no terminal. A pane or window one of them
            // opened does, and the user may be working in it.
            if (const int tty = m_now.all.value(p).tty; !what && tty != 0 && tty != m_tty)
                what = "in a terminal window of its own";
            if (what) return QStringLiteral("pid %1 in that tree is %2").arg(p).arg(QLatin1String(what));
        }
        return {};
    }

private:
    const Snapshot &m_now;
    QList<pid_t> m_self;     // The server and everything above it.
    pid_t m_claude = 0;
    int m_tty = 0;           // The terminal the caller's Claude runs in.
};

QJsonObject row(const Snapshot &now, pid_t pid, const Caller &caller, const Group &own) {
    static const double hertz = double(::sysconf(_SC_CLK_TCK));
    const proctree::Process p = now.all.value(pid);
    QJsonObject r{{"pid", pid}, {"ppid", p.ppid}, {"start", qint64(p.start)},
                  {"age_s", qint64(std::max(0.0, now.uptime() - double(p.start) / hertz))},
                  {"command", shownCommand(now.cmdline(pid))}};
    QJsonArray ports;
    for (const int port : now.ports(pid)) ports.append(port);
    if (!ports.isEmpty()) r["ports"] = ports;
    if (!caller.refuses(own, pid).isEmpty()) r["protected"] = true;
    // Claude marks each command it runs, but not its own MCP and language servers.
    if (now.isClaude(p.ppid) && now.marks(pid).claude != p.ppid) r["helper"] = true;
    return r;
}

// --- cc-job -----------------------------------------------------------

QString jobFolder(const Env &env) {
    if (!env.jobDir.isEmpty()) return env.jobDir;
    if (const QString set = qEnvironmentVariable("CC_JOB_DIR"); !set.isEmpty()) return set;
    QString state = qEnvironmentVariable("XDG_STATE_HOME");
    if (state.isEmpty()) state = QDir::homePath() + QStringLiteral("/.local/state");
    return state + QStringLiteral("/cc-job");
}

// The jobs whose systemd unit holds a process now. Read from /proc, so a busy
// systemd cannot make a running job look finished.
QSet<QString> runningJobs(const Snapshot &now) {
    static const QRegularExpression unit(QStringLiteral("/cc-job-([A-Za-z0-9_.-]+)\\.service(?:/|$)"),
                                         QRegularExpression::MultilineOption);
    QSet<QString> names;
    for (auto it = now.all.cbegin(); it != now.all.cend(); ++it) {
        const auto m = unit.match(QString::fromUtf8(proctree::read(now.path(it.key(), "cgroup"))));
        if (m.hasMatch()) names.insert(m.captured(1));
    }
    return names;
}

QJsonArray logTail(const QString &path, int lines) {
    QFile log(path);
    if (lines <= 0 || !log.open(QIODevice::ReadOnly)) return {};
    const bool cut = log.size() > kTailBytes;
    if (cut) log.seek(log.size() - kTailBytes);
    QString text = QString::fromUtf8(log.readAll());
    if (cut) {
        SecretRedact::scrubCutPemHead(text);
        // The first line may have lost the word that names its secret.
        text = text.section('\n', 1);
    }
    // Scrubbed whole: a key block spans lines.
    QStringList all = CommandLedger::redacted(text).split('\n');
    while (!all.isEmpty() && all.last().trimmed().isEmpty()) all.removeLast();
    QJsonArray tail;
    for (const QString &line : all.mid(std::max<qsizetype>(0, all.size() - lines)))
        tail.append(line.left(kMaxTailLineChars));
    return tail;
}

QJsonArray jobs(const Snapshot &now, const QString &root, const Env &env, bool every, int tailLines,
                bool *truncated) {
    const QDir dir(jobFolder(env));
    const QSet<QString> running = runningJobs(now);
    // Running first, then newest.
    QStringList names(running.cbegin(), running.cend());
    names.sort();
    const QStringList records = dir.entryList({QStringLiteral("*.info")}, QDir::Files, QDir::Time);
    for (const QString &file : records)
        if (const QString name = file.chopped(5); !running.contains(name)) names.append(name);

    QJsonArray rows;
    int read = 0, finished = 0;
    for (const QString &name : std::as_const(names)) {
        const bool runs = running.contains(name);
        if (!runs && ++read > kMaxJobRecords) {
            *truncated = true;
            break;
        }
        const QString base = dir.filePath(name);
        // cc-job's own log viewer runs in such a unit too, with no record.
        if (!QFile::exists(base + QStringLiteral(".info"))) continue;
        QHash<QByteArray, QString> info;
        // The record holds the whole command line, so it can be long.
        const auto lines = proctree::read(base + QStringLiteral(".info"), 1 << 21).split('\n');
        for (const QByteArray &line : lines)
            if (const auto eq = line.indexOf('='); eq > 0)
                info.insert(line.left(eq), QString::fromUtf8(line.mid(eq + 1)));
        const QString cwd = info.value("cwd");
        if (!every && cwd != root && !cwd.startsWith(root + '/')) continue;
        if (!runs && ++finished > kMaxFinishedJobs) {
            *truncated = true;
            break;
        }
        const QString code = QString::fromUtf8(proctree::read(base + QStringLiteral(".exit"))).trimmed();
        // Neither running nor with a result: ended before it could record one.
        QJsonObject r{{"name", CommandLedger::redacted(name)},
                      {"log", CommandLedger::redacted(base + QStringLiteral(".log"))},
                      {"state", runs ? "running" : code.isEmpty() ? "stopped" : "finished"},
                      {"started", info.value("started")}};
        if (!runs && !code.isEmpty()) r["exit_code"] = code.toInt();
        if (every) r["cwd"] = CommandLedger::redacted(cwd);
        if (!env.sessionId.isEmpty() && info.value("owner") == env.sessionId) r["mine"] = true;
        if (const QJsonArray tail = logTail(base + QStringLiteral(".log"), tailLines); !tail.isEmpty()) r["log_tail"] = tail;
        rows.append(r);
    }
    return rows;
}

// --- the two operations -----------------------------------------------

QJsonObject list(const QJsonObject &args, const QString &root, const Env &env, const Snapshot &now) {
    int port = 0, tailLines = 0;
    const QString verb = QStringLiteral("processes");
    if (const auto bad = mcp::boundedInt(args, verb, QStringLiteral("port"), 0, 1, 65535, &port); !bad.isEmpty()) return bad;
    if (const auto bad = mcp::boundedInt(args, verb, QStringLiteral("tail_lines"), kDefaultTailLines, 0, 50, &tailLines); !bad.isEmpty()) return bad;
    const bool every = args.value(QStringLiteral("all_tabs")).toBool();

    const Caller caller(now, env.self);
    QList<Group> groups;
    if (const Group g = ownGroup(now, env.self); g.root) groups.append(g);
    const pid_t ownRoot = groups.isEmpty() ? 0 : groups.first().root;
    if (every || port) {
        const QList<pid_t> shells = tabShells(now);
        for (const pid_t shell : shells)
            if (shell != ownRoot) groups.append(Group{shell, true, false, {}});
    }
    fill(now, groups);
    const Group own = ownRoot ? groups.first() : Group{};

    QJsonObject reply{{"ok", true}, {"op", "list"}};
    if (port) {
        // Whoever holds the port, wherever it runs: "address already in use".
        QJsonArray holders;
        for (auto it = now.all.cbegin(); it != now.all.cend(); ++it) {
            if (!now.ports(it.key()).contains(port)) continue;
            QJsonObject r = row(now, it.key(), caller, own);
            for (const Group &g : std::as_const(groups))
                if (g.members.contains(it.key())) {
                    r["tab_cwd"] = CommandLedger::redacted(now.cwd(g.root));
                    if (g.mine) r["mine"] = true;
                }
            holders.append(r);
        }
        const auto &open = now.listeners();
        const bool taken = std::find(open.cbegin(), open.cend(), port) != open.cend();
        reply["port"] = port;
        reply["in_use"] = taken;
        reply["holders"] = holders;
        if (taken && holders.isEmpty())
            reply["hint"] = "the process holding this port cannot be read; it may be another user's";
        return reply;
    }

    QJsonArray tabs;
    int total = 0, shown = 0;
    for (const Group &g : std::as_const(groups)) {
        QJsonArray rows;
        QList<pid_t> members(g.members.cbegin(), g.members.cend());
        std::sort(members.begin(), members.end());
        for (const pid_t pid : std::as_const(members)) {
            // The server answering this call is no leftover.
            if (pid == env.self || now.all.value(pid).zombie) continue;
            ++total;
            if (shown == kMaxRows) continue;
            ++shown;
            QJsonObject r = row(now, pid, caller, own);
            if (const pid_t parent = now.all.value(pid).ppid; parent != g.root && !g.members.contains(parent))
                r["detached"] = true;
            rows.append(r);
        }
        QJsonObject tab{{"root_pid", g.root}, {"root", g.shell ? "shell" : "claude"},
                        {"cwd", CommandLedger::redacted(now.cwd(g.root))}, {"processes", rows}};
        if (g.mine) tab["mine"] = true;
        tabs.append(tab);
    }
    reply["tabs"] = tabs;
    reply["process_count"] = total;
    if (total > shown) reply["truncated"] = true;
    bool jobsTruncated = false;
    reply["jobs"] = jobs(now, root, env, every, tailLines, &jobsTruncated);
    if (jobsTruncated) reply["jobs_truncated"] = true;
    return reply;
}

// A process that can be signalled without the risk that its pid now names
// another one.
struct Target {
    pid_t pid = 0;
    qulonglong start = 0;
    int fd = -1;
    bool sent = false;       // A signal reached it.
    bool denied = false;     // Not ours to signal.
    bool ended = false;
    bool killed = false;
};

int openProcess(pid_t pid) {
#ifdef SYS_pidfd_open
    return int(::syscall(SYS_pidfd_open, pid, 0));
#else
    Q_UNUSED(pid);
    return -1;
#endif
}

void signalProcess(Target &t, int signal) {
#ifdef SYS_pidfd_send_signal
    if (::syscall(SYS_pidfd_send_signal, t.fd, signal, nullptr, 0) == 0) t.sent = true;
    else if (errno == ESRCH) t.ended = true;
    else t.denied = true;
#else
    Q_UNUSED(t);
    Q_UNUSED(signal);
#endif
}

void waitForEnd(std::vector<Target> &targets, int timeoutMs) {
    QElapsedTimer clock;
    clock.start();
    for (;;) {
        std::vector<pollfd> open;
        std::vector<Target *> whose;
        for (Target &t : targets)
            if (!t.ended && !t.denied) {
                open.push_back({t.fd, POLLIN, 0});
                whose.push_back(&t);
            }
        if (open.empty()) return;
        const int left = std::max(0, timeoutMs - int(clock.elapsed()));
        if (::poll(open.data(), nfds_t(open.size()), left) < 0 && errno != EINTR) return;
        for (std::size_t i = 0; i < open.size(); ++i)
            if (open[i].revents & POLLIN) whose[i]->ended = true;
        if (left == 0) return;
    }
}

QJsonObject stop(const QJsonObject &args, const Env &env) {
    int pid = 0, grace = 0;
    const QString verb = QStringLiteral("processes");
    if (!args.contains(QStringLiteral("pid")) || !args.contains(QStringLiteral("start")))
        return refusal("bad_args", QStringLiteral("op \"stop\" needs \"pid\" and \"start\", as op \"list\" gave them"));
    if (const auto bad = mcp::boundedInt(args, verb, QStringLiteral("pid"), 0, 2, INT_MAX, &pid); !bad.isEmpty()) return bad;
    if (const auto bad = mcp::boundedInt(args, verb, QStringLiteral("grace_ms"), kDefaultGraceMs, 0, kMaxGraceMs, &grace); !bad.isEmpty()) return bad;
    const double start = args.value(QStringLiteral("start")).toDouble(-1);
    if (start < 0 || start != std::floor(start))
        return refusal("bad_args", QStringLiteral("\"start\" must be the whole number op \"list\" gave for this pid"));

    std::vector<Target> targets;
    const auto closeAll = qScopeGuard([&targets] { for (const Target &t : targets) ::close(t.fd); });
    QSet<pid_t> unreachable;   // There, but this process could not open it.
    // Opens what `wanted` lists and is not open yet.
    const auto hold = [&](const Snapshot &now, const QList<pid_t> &wanted) {
        for (const pid_t p : wanted) {
            if (!now.all.contains(p) || now.all.value(p).zombie) continue;
            if (std::any_of(targets.cbegin(), targets.cend(), [p](const Target &t) { return t.pid == p && !t.ended; })) continue;
            Target t;
            t.pid = p;
            t.start = now.all.value(p).start;
            t.fd = openProcess(p);
            if (t.fd < 0) {
                if (errno != ESRCH) unreachable.insert(p);
                continue;
            }
            const auto started = ClaudeIntegration::processStartTicks(p);
            // Opened first, then checked: from here the pid cannot change hands.
            if (started != t.start) {
                ::close(t.fd);
                if (!started) unreachable.insert(p);   // ended, or no file could be opened
                continue;
            }
            unreachable.remove(p);
            targets.push_back(t);
        }
    };

    {
        const Snapshot now(env.procRoot);
        if (!now.all.contains(pid) || double(now.all.value(pid).start) != start)
            return refusal("not_found", QStringLiteral("pid %1 has ended, or its number now names another process; list again").arg(pid));
        QList<Group> own{ownGroup(now, env.self)};
        if (own.first().root) fill(now, own);
        if (const QString why = Caller(now, env.self).refuses(own.first(), pid); !why.isEmpty())
            return refusal("process_protected", why);
        hold(now, now.tree(pid));
    }
    if (targets.empty())
        return refusal("not_found", QStringLiteral("pid %1 ended, or it could not be opened to signal it safely").arg(pid));
    for (Target &t : targets) signalProcess(t, SIGTERM);
    waitForEnd(targets, grace);

    // What ignored the request is ended, with anything it started meanwhile.
    QString reason;
    for (int round = 0; round < kKillRounds; ++round) {
        const Snapshot now(env.procRoot);
        QList<pid_t> left;
        for (const Target &t : targets)
            // Still the same process, so what is below it is its own.
            if (!t.ended && !t.denied && now.all.value(t.pid).start == t.start) left.append(now.tree(t.pid));
        if (left.isEmpty()) break;
        if (reason = Caller(now, env.self).holds(left); !reason.isEmpty()) break;
        hold(now, left);
        for (Target &t : targets) {
            if (t.ended || t.denied) continue;
            signalProcess(t, SIGKILL);
            t.killed = !t.ended && !t.denied;
        }
        waitForEnd(targets, kKillWaitMs);
    }
    waitForEnd(targets, 0);   // One may have ended since the last look.

    QJsonArray ended, killed, running, denied;
    for (const pid_t p : std::as_const(unreachable))
        if (QFile::exists(QStringLiteral("/proc/%1").arg(p))) running.append(p);
    for (const Target &t : targets) {
        if (t.denied) denied.append(t.pid);
        else if (!t.ended) running.append(t.pid);
        else (t.killed ? killed : ended).append(t.pid);
    }
    QJsonObject reply{{"ok", true}, {"op", "stop"}, {"pid", pid},
                      {"stopped", running.isEmpty() && denied.isEmpty()}, {"ended", ended}};
    if (!killed.isEmpty()) reply["killed"] = killed;
    if (!running.isEmpty()) reply["still_running"] = running;
    if (!denied.isEmpty()) reply["not_permitted"] = denied;
    if (!reason.isEmpty()) reply["hint"] = reason;
    return reply;
}

}  // namespace

QString shownCommand(const QByteArray &cmdline) {
    // Any option named for a secret, such as --db-password; redacted() knows
    // the plain names, and the forms inside a shell script.
    static const QRegularExpression secretOption(
        QStringLiteral("^--?[a-z0-9_-]*(?:pass|passwd|pwd|password|passphrase|token|secret|api[_-]?key)$"),
        QRegularExpression::CaseInsensitiveOption);
    QStringList shown;
    bool mask = false;
    for (const QByteArray &raw : cmdline.split('\0')) {
        QString arg = QString::fromUtf8(raw);
        if (mask && !arg.isEmpty()) arg = QStringLiteral("[REDACTED]");
        // The value can hold spaces, whose ends are lost once joined.
        else if (const auto eq = arg.indexOf('='); eq > 0 && secretOption.match(arg.left(eq)).hasMatch())
            arg = arg.left(eq + 1) + QStringLiteral("[REDACTED]");
        shown.append(arg);
        mask = secretOption.match(arg).hasMatch();
    }
    const QString text = CommandLedger::redacted(shown.join(' ').trimmed());
    return text.size() <= kMaxCommandChars ? text : text.left(kMaxCommandChars) + QStringLiteral("…");
}

QJsonObject serve(const QJsonObject &args, const QString &root, const Env &given) {
    Env env = given;
    if (!env.self) env.self = ::getpid();
    const QString op = args.value(QStringLiteral("op")).toString(QStringLiteral("list"));
    if (op == QLatin1String("list")) return list(args, root, env, Snapshot(env.procRoot));
    if (op == QLatin1String("stop")) return stop(args, env);
    return refusal("bad_mode", QStringLiteral("\"op\" must be list or stop"));
}

}  // namespace sessionprocs
