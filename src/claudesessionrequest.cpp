#include "claudesessionrequest.h"

#include "claudesetup.h"  // claudeProgram
#include "config.h"
#include "debuglog.h"
#include "localsockethub.h"
#include "mcpdsocket.h"  // the client's server peer-UID check
#include "secureio.h"    // ensureSocketDir

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QTimer>

#include <cstdio>
#include <memory>

#include <unistd.h>

namespace {

// A request line holds at most 100 KiB of message, which JSON escaping can
// make six times longer (a control character), so 1 MiB, as remote control's.
constexpr qsizetype kMaxLineBytes = qsizetype{1} * 1024 * 1024;
// A marketplace add clones from GitHub, so a step may take a while.
constexpr int kStepTimeoutMs = 180 * 1000;

const QString kReloadNote = QStringLiteral(
    "Running Claude sessions change after /reload-plugins or a restart.");

struct Pending {
    QString path;
    pid_t shellPid = 0;
    qint64 acceptedAtMs = 0;
};

// Shared by every window's instance, so § 5's bounds hold for the process.
struct Shared {
    QList<Pending> pending;
    bool hasAccepted = false;
    qint64 lastAcceptMs = 0;
    std::function<qint64()> now;
    QPointer<QObject> host;
};

qint64 monotonicMs() {
    static QElapsedTimer clock;
    if (!clock.isValid()) clock.start();
    return clock.elapsed();
}

Shared &shared() {
    static Shared s;
    if (!s.now) s.now = monotonicMs;
    return s;
}

// The context of the expiry timers and the exit hook, made on first use.
QObject *host() {
    Shared &s = shared();
    auto *app = QCoreApplication::instance();
    if (!s.host && app) {
        s.host = new QObject(app);
        QObject::connect(app, &QCoreApplication::aboutToQuit, s.host,
                         [] { ClaudeSessionRequests::deleteAllPending(); });
    }
    return s.host;
}

void deletePendingIf(const std::function<bool(const Pending &)> &drop) {
    shared().pending.removeIf([&drop](const Pending &p) {
        if (!drop(p)) return false;
        QFile::remove(p.path);
        return true;
    });
}

QJsonObject refusal(const QString &code) {
    static const QHash<QString, QString> why{
        {QStringLiteral("bad_json"), QStringLiteral("the request is not one JSON object")},
        {QStringLiteral("unknown_cmd"), QStringLiteral("the only command is claude-session")},
        {QStringLiteral("bad_cwd"), QStringLiteral("cwd is not an absolute path to a folder")},
        {QStringLiteral("empty_message"), QStringLiteral("the message is empty")},
        {QStringLiteral("message_too_large"),
         QStringLiteral("the message is over %1 bytes").arg(ClaudeSessionRequests::kMaxMessageBytes)},
        {QStringLiteral("unsupported_shell"),
         QStringLiteral("the tab shell is not bash, zsh, sh, dash, ksh, mksh or fish")},
        {QStringLiteral("busy"), QStringLiteral("another request is starting; try again")},
        {QStringLiteral("write_failed"), QStringLiteral("the message file could not be written")},
        {QStringLiteral("shell_failed"), QStringLiteral("the new tab's shell did not start")},
    };
    return QJsonObject{{"ok", false}, {"code", code}, {"error", why.value(code)}};
}

}  // namespace

ClaudeSessionRequests::ClaudeSessionRequests(Window window, QObject *parent)
    : QObject(parent), m_window(std::move(window)) {}

ClaudeSessionRequests::~ClaudeSessionRequests() {
    if (!m_server) return;
    if (auto *hub = ants::LocalSocketHub::existing()) hub->release(m_path, this);
}

QString ClaudeSessionRequests::socketPath() {
    const QString xdg =
        QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (!xdg.isEmpty()) return xdg + QStringLiteral("/ants-terminal-session.sock");
    // ANTS-1365 — the /tmp fallback sits in a per-user 0700 folder.
    return QStringLiteral("/tmp/ants-%1/ants-terminal-session.sock").arg(::getuid());
}

bool ClaudeSessionRequests::setListening(bool on) {
    auto &hub = ants::LocalSocketHub::instance();
    if (!on) {
        if (m_server) hub.release(m_path, this);
        m_server = nullptr;
        return false;
    }
    if (m_server) return true;
    const QString path = socketPath();
    if (const QString tooLong = ants::socketPathTooLong(path); !tooLong.isEmpty()) {
        ANTS_LOG(DebugLog::Network, "claude-session: %s", qUtf8Printable(tooLong));
        return false;
    }
    if (!ensureSocketDir(QFileInfo(path).absolutePath())) {
        ANTS_LOG(DebugLog::Network, "claude-session: socket folder of %s unavailable",
                 qUtf8Printable(path));
        return false;
    }
    m_server = hub.acquire(path);
    if (!m_server) {
        ANTS_LOG(DebugLog::Network,
                 "claude-session: cannot listen on %s (another instance owns it)",
                 qUtf8Printable(path));
        return false;
    }
    m_path = path;
    hub.attach(path, this,
               [this] { return !m_window.visible || m_window.visible(); },
               [this] { onNewConnection(); });
    return true;
}

void ClaudeSessionRequests::onNewConnection() {
    QLocalServer *server = m_server.data();
    if (!server) return;
    while (server->hasPendingConnections()) {
        QLocalSocket *socket = server->nextPendingConnection();
        if (!socket) break;
        // ANTS-5144 § 2.5 — this window owns what it serves.
        socket->setParent(this);
        // ANTS-1132 — the peer runs as this user, or it is dropped.
        if (!ants::admitSameUserPeer(socket, "claude-session")) continue;
        if (!ants::admitLiveConnection(this, socket, m_liveConnections)) continue;
        // ANTS-1132 — a peer that sends no whole line in 5 s is dropped.
        auto *idleTimer = new QTimer(socket);
        idleTimer->setSingleShot(true);
        idleTimer->setInterval(5000);
        connect(idleTimer, &QTimer::timeout, socket, [socket] { socket->abort(); });
        idleTimer->start();
        auto buf = std::make_shared<QByteArray>();
        socket->setProperty("_handled", false);
        connect(socket, &QLocalSocket::readyRead, this,
                [this, socket, idleTimer, buf] { handleSocketLine(socket, idleTimer, *buf); });
        connect(socket, &QLocalSocket::disconnected, socket, &QLocalSocket::deleteLater);
    }
}

void ClaudeSessionRequests::handleSocketLine(QLocalSocket *socket, QTimer *idleTimer,
                                             QByteArray &buf) {
    if (socket->property("_handled").toBool()) return;
    buf += socket->readAll();
    if (buf.size() > kMaxLineBytes) {
        socket->disconnectFromServer();
        return;
    }
    const qsizetype nl = buf.indexOf('\n');
    if (nl < 0) return;
    socket->setProperty("_handled", true);
    const QByteArray line = buf.left(nl);
    buf.clear();
    idleTimer->stop();
    QPointer<QLocalSocket> guard(socket);
    const QJsonObject reply = handleRequest(line);
    if (!guard || guard->state() != QLocalSocket::ConnectedState) return;
    guard->write(QJsonDocument(reply).toJson(QJsonDocument::Compact) + '\n');
    guard->flush();
    guard->disconnectFromServer();
    // ANTS-5093 — a peer that never reads the reply is dropped too.
    idleTimer->start();
}

QString ClaudeSessionRequests::refusalCode(const QJsonObject &req, const QString &shell) {
    const QString cwd = req.value(QStringLiteral("cwd")).toString();
    if (!QDir::isAbsolutePath(cwd) || !QFileInfo(cwd).isDir())
        return QStringLiteral("bad_cwd");
    const QString message = req.value(QStringLiteral("message")).toString();
    if (message.isEmpty()) return QStringLiteral("empty_message");
    // Claude gets the message as one argument; Linux caps one at 128 KiB.
    if (message.toUtf8().size() > kMaxMessageBytes)
        return QStringLiteral("message_too_large");
    // The typed line relies on "$(...)", which these shells share.
    static const QStringList kShells{
        QStringLiteral("bash"), QStringLiteral("zsh"),  QStringLiteral("sh"),
        QStringLiteral("dash"), QStringLiteral("ksh"),  QStringLiteral("mksh"),
        QStringLiteral("fish")};
    const QString name = QFileInfo(shell).fileName();
    if (!kShells.contains(name)) return QStringLiteral("unsupported_shell");
    // fish reads \\ and \' as escapes even inside single quotes, so a
    // backslash in the message file's folder would change the typed path.
    if (name == QLatin1String("fish") && socketPath().contains(QLatin1Char('\\')))
        return QStringLiteral("unsupported_shell");
    return {};
}

QString ClaudeSessionRequests::commandLine(const QString &path) {
    QString quoted = path;
    quoted.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QStringLiteral("claude -- \"$(cat -- '") + quoted + QStringLiteral("')\"\n");
}

QJsonObject ClaudeSessionRequests::handleRequest(const QByteArray &line) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(line, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return refusal(QStringLiteral("bad_json"));
    const QJsonObject req = doc.object();
    if (req.value(QStringLiteral("cmd")).toString() != QLatin1String("claude-session"))
        return refusal(QStringLiteral("unknown_cmd"));
    const QString shell = m_window.tabShell ? m_window.tabShell() : QString();
    if (const QString code = refusalCode(req, shell); !code.isEmpty())
        return refusal(code);
    sweepExpired();
    Shared &s = shared();
    const qint64 now = s.now();
    if ((s.hasAccepted && now - s.lastAcceptMs < kBusyMs) ||
        s.pending.size() >= kMaxPending)
        return refusal(QStringLiteral("busy"));

    // The message goes in a private file; only the fixed line is typed.
    const QString dir = QFileInfo(m_path.isEmpty() ? socketPath() : m_path).absolutePath();
    QTemporaryFile file(dir + QStringLiteral("/ants-claude-message-XXXXXX"));
    file.setAutoRemove(false);
    const QByteArray bytes = req.value(QStringLiteral("message")).toString().toUtf8();
    if (!file.open() || file.write(bytes) != bytes.size() || !file.flush()) {
        file.remove();
        return refusal(QStringLiteral("write_failed"));
    }
    // QTemporaryFile makes it 0600; set it anyway, as INV-5 promises it.
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    const QString path = file.fileName();
    file.close();

    bool started = false;
    pid_t shellPid = 0;
    const QString cwd = req.value(QStringLiteral("cwd")).toString();
    const int tab = m_window.openTab ? m_window.openTab(cwd, commandLine(path), &started, &shellPid) : -1;
    if (!started) {
        QFile::remove(path);
        QJsonObject out = refusal(QStringLiteral("shell_failed"));
        out[QStringLiteral("tab")] = tab;
        return out;
    }
    s.hasAccepted = true;
    s.lastAcceptMs = now;
    s.pending.append({path, shellPid, now});
    if (QObject *h = host())
        QTimer::singleShot(int(kExpiryMs), Qt::PreciseTimer, h, [] { sweepExpired(); });
    return QJsonObject{{"ok", true}, {"tab", tab}};
}

void ClaudeSessionRequests::noteClaudeRunning(pid_t shellPid) {
    if (shellPid <= 0) return;
    deletePendingIf([shellPid](const Pending &p) { return p.shellPid == shellPid; });
}

void ClaudeSessionRequests::sweepExpired() {
    const qint64 now = shared().now();
    deletePendingIf([now](const Pending &p) { return now - p.acceptedAtMs >= kExpiryMs; });
}

void ClaudeSessionRequests::deleteAllPending() {
    deletePendingIf([](const Pending &) { return true; });
}

int ClaudeSessionRequests::pendingCount() {
    return int(shared().pending.size());
}

void ClaudeSessionRequests::setClockForTest(std::function<qint64()> nowMs) {
    shared().now = nowMs ? std::move(nowMs) : std::function<qint64()>(monotonicMs);
}

int ClaudeSessionRequests::runClient(const QString &messageFile, const QString &cwd,
                                     const QString &socketPath) {
    const auto print = [](const QJsonObject &reply) {
        const QByteArray out = QJsonDocument(reply).toJson(QJsonDocument::Compact) + '\n';
        std::fwrite(out.constData(), 1, size_t(out.size()), stdout);
    };
    // The cap before any connection (INV-6): a refusal the client makes
    // itself has the reply's shape.
    QFile file(messageFile);
    if (!QFileInfo(messageFile).isFile() || !file.open(QIODevice::ReadOnly)) {
        print(QJsonObject{{"ok", false}, {"code", "bad_file"},
                          {"error", QStringLiteral("cannot read %1").arg(messageFile)}});
        return 2;
    }
    const QByteArray bytes = file.read(kMaxMessageBytes + 1);
    if (bytes.size() > kMaxMessageBytes) {
        print(refusal(QStringLiteral("message_too_large")));
        return 2;
    }
    const QJsonObject req{{"cmd", "claude-session"},
                          {"cwd", QFileInfo(cwd.isEmpty() ? QDir::currentPath() : cwd).absoluteFilePath()},
                          {"message", QString::fromUtf8(bytes)}};

    if (const QString tooLong = ants::socketPathTooLong(socketPath); !tooLong.isEmpty()) {
        std::fprintf(stderr, "ants-terminal --claude-session: %s\n", qUtf8Printable(tooLong));
        return 3;
    }
    QLocalSocket socket;
    socket.connectToServer(socketPath);
    if (!socket.waitForConnected(2000)) {
        std::fprintf(stderr,
            "ants-terminal --claude-session: nothing listens on %s\n"
            "  Turn on \"Draw Claude's answers as pages\" in Ants Settings.\n",
            qUtf8Printable(socketPath));
        return 3;
    }
    // ANTS-1995 — the server must run as this user before the message leaves.
    if (!mcpd::peerUidIs(static_cast<int>(socket.socketDescriptor()), ::getuid())) {
        std::fprintf(stderr, "ants-terminal --claude-session: the server's peer "
                             "check failed; nothing sent\n");
        return 1;
    }
    socket.write(QJsonDocument(req).toJson(QJsonDocument::Compact) + '\n');
    if (!socket.waitForBytesWritten(2000)) {
        std::fprintf(stderr, "ants-terminal --claude-session: write timed out\n");
        return 1;
    }
    // ANTS-1169 / ANTS-1671 — a byte cap and an overall deadline on the reply.
    const qint64 deadline = QDateTime::currentMSecsSinceEpoch() + 10 * 1000;
    QByteArray resp;
    while (!resp.contains('\n') && resp.size() <= kMaxLineBytes) {
        const qint64 left = deadline - QDateTime::currentMSecsSinceEpoch();
        if (left <= 0 || !socket.waitForReadyRead(int(left))) break;
        resp += socket.readAll();
    }
    const QJsonDocument reply = QJsonDocument::fromJson(resp.left(resp.indexOf('\n')));
    if (!reply.isObject()) {
        std::fprintf(stderr, "ants-terminal --claude-session: no reply\n");
        return 1;
    }
    print(reply.object());
    return reply.object().value(QStringLiteral("ok")).toBool() ? 0 : 2;
}

// --- the Settings switch (§ 3.5) -------------------------------------------

namespace {

struct Listed {
    bool found = false;
    bool enabled = false;
};

// An id in claude plugin list --json (one entry per scope).
Listed pluginIn(const QByteArray &json, const QString &id) {
    Listed out;
    for (const QJsonValue &v : QJsonDocument::fromJson(json).array()) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("id")).toString() != id) continue;
        out.found = true;
        out.enabled = out.enabled || o.value(QStringLiteral("enabled")).toBool();
    }
    return out;
}

bool marketplaceIn(const QByteArray &json, const QString &name) {
    for (const QJsonValue &v : QJsonDocument::fromJson(json).array())
        if (v.toObject().value(QStringLiteral("name")).toString() == name) return true;
    return false;
}

// The last line a command printed, for the status line.
QString lastLine(const QByteArray &err, const QByteArray &out) {
    for (const QByteArray &text : {err, out}) {
        const QList<QByteArray> lines = text.trimmed().split('\n');
        if (!lines.isEmpty() && !lines.last().trimmed().isEmpty())
            return QString::fromUtf8(lines.last().trimmed());
    }
    return QStringLiteral("no output");
}

}  // namespace

ReplyPagesSwitch::ReplyPagesSwitch(Config *config, QObject *parent)
    : QObject(parent), m_config(config) {}

void ReplyPagesSwitch::run(const QStringList &args, Next next) {
    const QString claude = ants::claude_setup::claudeProgram();
    if (claude.isEmpty()) {
        next(-1, {}, QByteArrayLiteral("Claude Code is not installed"));
        return;
    }
    auto *proc = new QProcess(this);
    auto *timer = new QTimer(proc);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, proc, [proc] { proc->kill(); });
    connect(proc, &QProcess::finished, this,
            [proc, next](int code, QProcess::ExitStatus status) {
                const QByteArray out = proc->readAllStandardOutput();
                const QByteArray err = proc->readAllStandardError();
                proc->deleteLater();
                next(status == QProcess::NormalExit ? code : -1, out, err);
            });
    connect(proc, &QProcess::errorOccurred, this, [proc, next](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;  // finished follows the rest
        proc->deleteLater();
        next(-1, {}, QByteArrayLiteral("claude could not be started"));
    });
    proc->start(claude, args);
    timer->start(kStepTimeoutMs);
}

void ReplyPagesSwitch::finish(bool on, const QString &status) {
    m_running = false;
    emit finished(on, status + QLatin1Char(' ') + kReloadNote);
}

void ReplyPagesSwitch::turnOn() {
    if (m_running) return;
    m_running = true;
    const QString mkt = QString::fromLatin1(kMarketplace);
    const QString ours = QString::fromLatin1(kOurs);
    const QString upstream = QString::fromLatin1(kUpstream);
    // Step 3, then 4: the original goes off only once the copy is in.
    const auto disableUpstream = [this, upstream](bool upstreamOn) {
        const auto done = [this](const QString &note) {
            m_config->setClaudeReplyPagesEnabled(true);
            finish(true, QStringLiteral("On: Ants' copy of Intelligent UI draws the answers.") + note);
        };
        if (!upstreamOn) return done(QString());
        run({"plugin", "disable", upstream},
            [this, done](int code, const QByteArray &out, const QByteArray &err) {
                if (code != 0)
                    return done(QStringLiteral(" The original Intelligent UI could not be "
                                               "turned off (%1), so both may draw each "
                                               "answer.").arg(lastLine(err, out)));
                m_config->setClaudeReplyPagesDisabledUpstream(true);
                done(QStringLiteral(" The original Intelligent UI is turned off."));
            });
    };
    // Step 2: install the copy, or enable it.
    const auto install = [this, ours, upstream, disableUpstream]() {
        run({"plugin", "list", "--json"},
            [this, ours, upstream, disableUpstream](int code, const QByteArray &out, const QByteArray &err) {
                if (code != 0)
                    return finish(false, QStringLiteral("Off: could not list the plugins (%1).")
                                             .arg(lastLine(err, out)));
                const Listed mine = pluginIn(out, ours);
                const bool upstreamOn = pluginIn(out, upstream).enabled;
                if (mine.found && mine.enabled) return disableUpstream(upstreamOn);
                const QStringList args = mine.found
                    ? QStringList{"plugin", "enable", ours}
                    : QStringList{"plugin", "install", ours, "--scope", "user"};
                run(args, [this, upstreamOn, disableUpstream](int c, const QByteArray &o, const QByteArray &e) {
                    if (c != 0)
                        return finish(false, QStringLiteral("Off: could not install Ants' copy (%1).")
                                                 .arg(lastLine(e, o)));
                    disableUpstream(upstreamOn);
                });
            });
    };
    // Step 1: the marketplace, added or refreshed.
    run({"plugin", "marketplace", "list", "--json"},
        [this, mkt, install](int code, const QByteArray &out, const QByteArray &) {
            const QStringList args = (code == 0 && marketplaceIn(out, mkt))
                ? QStringList{"plugin", "marketplace", "update", mkt}
                : QStringList{"plugin", "marketplace", "add", "milnet01/ants-terminal",
                              "--sparse", ".claude-plugin", "claude-plugins"};
            run(args, [this, install](int c, const QByteArray &o, const QByteArray &e) {
                if (c != 0)
                    return finish(false, QStringLiteral("Off: could not add the ants-terminal "
                                                        "marketplace (%1).").arg(lastLine(e, o)));
                install();
            });
        });
}

void ReplyPagesSwitch::turnOff() {
    if (m_running) return;
    m_running = true;
    const QString upstream = QString::fromLatin1(kUpstream);
    run({"plugin", "disable", QString::fromLatin1(kOurs)},
        [this, upstream](int code, const QByteArray &out, const QByteArray &err) {
            // Ants' copy still draws: turning the original back on would
            // make both draw, so nothing else changes.
            if (code != 0)
                return finish(true, QStringLiteral("Still on: Ants' copy could not be turned "
                                                   "off (%1).").arg(lastLine(err, out)));
            const QString first = QStringLiteral("Off: Ants' copy of Intelligent UI is turned off.");
            const auto done = [this, first](const QString &note) {
                m_config->setClaudeReplyPagesEnabled(false);
                finish(false, first + note);
            };
            // Only an add-on the switch turned off is turned back on.
            if (!m_config->claudeReplyPagesDisabledUpstream()) return done(QString());
            run({"plugin", "enable", upstream},
                [this, done](int c, const QByteArray &o, const QByteArray &e) {
                    if (c != 0)
                        return done(QStringLiteral(" The original Intelligent UI could not be "
                                                   "turned back on (%1).").arg(lastLine(e, o)));
                    m_config->setClaudeReplyPagesDisabledUpstream(false);
                    done(QStringLiteral(" The original Intelligent UI is back on."));
                });
        });
}
