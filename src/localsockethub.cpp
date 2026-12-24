#include "localsockethub.h"

#include "debuglog.h"
#include "mcpdsocket.h"
#include "secureio.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <atomic>

#include <sys/un.h>
#include <unistd.h>

namespace ants {

namespace {

QPointer<LocalSocketHub> &hubSlot() {
    static QPointer<LocalSocketHub> hub;
    return hub;
}

}  // namespace

bool admitSameUserPeer(QLocalSocket *socket, const char *who) {
    QString whyNot;
    if (mcpd::peerUidIs(static_cast<int>(socket->socketDescriptor()),
                        ::getuid(), &whyNot))
        return true;
    ANTS_LOG(DebugLog::Network, "%s: %s — disconnecting", who,
             qUtf8Printable(whyNot));
    socket->disconnectFromServer();
    socket->deleteLater();
    return false;
}

QString socketPathTooLong(const QString &path) {
    // sun_path holds the path and its terminating NUL.
    constexpr int kMaxBytes = int(sizeof(sockaddr_un::sun_path)) - 1;
    const int bytes = int(QFile::encodeName(path).size());
    if (bytes <= kMaxBytes) return {};
    return QStringLiteral("socket path %1 is %2 bytes; a unix socket path "
                          "holds at most %3 bytes")
        .arg(path).arg(bytes).arg(kMaxBytes);
}

bool admitLiveConnection(QObject *context, QLocalSocket *socket, int &live) {
    if (live >= kMaxLiveConnections) {
        ANTS_LOG(DebugLog::Network, "local socket: connection refused, %d already live",
                 live);
        socket->disconnectFromServer();
        socket->deleteLater();
        return false;
    }
    ++live;
    // Context `context`: ~QObject disconnects before deleting the sockets it
    // owns, so this never runs against a destroyed counter.
    QObject::connect(socket, &QObject::destroyed, context, [&live]() { --live; });
    return true;
}

QTimer *armIdleAbortTimer(QLocalSocket *socket) {
    auto *timer = new QTimer(socket);
    timer->setSingleShot(true);
    timer->setInterval(kIdleAbortMs);
    QObject::connect(timer, &QTimer::timeout, socket, [socket]() { socket->abort(); });
    timer->start();
    return timer;
}

LocalSocketHub::LocalSocketHub(QObject *parent) : QObject(parent) {}

// Joined before ~QObject, which then drops any delivery the thread posted.
LocalSocketHub::~LocalSocketHub() {
    if (!m_decodeThread) return;
    m_decodeThread->quit();
    m_decodeThread->wait();
    delete m_decodeSink;
}

namespace {
std::atomic<QThread *> s_lastHookDecodeThread{nullptr};
}  // namespace

QThread *LocalSocketHub::lastHookDecodeThreadForTest() {
    return s_lastHookDecodeThread.load();
}

void LocalSocketHub::resetHookDecodeThreadForTest() {
    s_lastHookDecodeThread.store(nullptr);
}

// A hook event can be 256 KiB (a PostToolUse carries the whole
// tool_response), and decoding 200 KB took 1.6 ms (measured 2026-12-16), so
// the GUI thread does not decode it.
void LocalSocketHub::decodeAndDeliverHookEvent(const QString &path, QByteArray raw) {
    if (!m_decodeThread) {
        m_decodeThread = new QThread(this);
        m_decodeThread->setObjectName(QStringLiteral("ants-hook-decode"));
        // No parent: a QObject cannot be parented across threads.
        m_decodeSink = new QObject();
        m_decodeSink->moveToThread(m_decodeThread);
        m_decodeThread->start();
    }
    QMetaObject::invokeMethod(m_decodeSink, [this, path, raw = std::move(raw)]() {
        s_lastHookDecodeThread.store(QThread::currentThread());
        const QJsonDocument doc = QJsonDocument::fromJson(raw);
        if (!doc.isObject()) {
            // Empty means a connection that sent nothing, or one the reader
            // dropped over its cap and logged. The bytes stay out of the log:
            // they can hold a command or a file's text.
            if (!raw.isEmpty())
                ANTS_LOG(DebugLog::Claude, "hook-drop (not a JSON object): %lld bytes",
                         static_cast<long long>(raw.size()));
            return;
        }
        QMetaObject::invokeMethod(this, [this, path, event = doc.object()]() {
            deliverHookEvent(path, event);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

LocalSocketHub &LocalSocketHub::instance() {
    QPointer<LocalSocketHub> &hub = hubSlot();
    if (!hub) hub = new LocalSocketHub(QCoreApplication::instance());
    return *hub;
}

LocalSocketHub *LocalSocketHub::existing() {
    return hubSlot().data();
}

QLocalServer *LocalSocketHub::acquire(const QString &path) {
    const auto held = m_paths.constFind(path);
    if (held != m_paths.cend() && held->server) return held->server;

    // Held from the probe to the listen, or two processes starting together
    // both find the path free and the second replaces the first's socket.
    QLockFile lock(path + QStringLiteral(".lock"));
    if (!lock.tryLock(2000) && lock.error() == QLockFile::LockFailedError)
        return nullptr;

    // § 2.2 — settle what holds the path BEFORE listen. With a socket option
    // set, QLocalServer::listen binds in a private directory and renames the
    // socket over `path`, replacing whatever is there, a live server's socket
    // included; so listen never fails on a held path.
    struct stat st{};
    if (::lstat(QFile::encodeName(path).constData(), &st) == 0) {
        // ANTS-1132 — never unlink anything but a socket owned by this user.
        if (!safeToUnlinkLocalSocket(path)) return nullptr;
        // A socket that accepts a connection belongs to a live server, so
        // leave it alone. 200 ms is the author's setting, not measured: a
        // listening local socket accepts at once.
        QLocalSocket probe;
        probe.connectToServer(path);
        if (probe.waitForConnected(200)) {
            probe.disconnectFromServer();
            return nullptr;
        }
        // Only a refused connection says nobody listens. A live server that is
        // too busy to accept in time gives another error.
        if (probe.error() != QLocalSocket::ConnectionRefusedError
            && probe.error() != QLocalSocket::ServerNotFoundError)
            return nullptr;
        QLocalServer::removeServer(path);
    }

    auto *server = new QLocalServer(this);
    // ANTS-1132 — UserAccessOption applies owner-only perms at the socket
    // layer before bind, closing the window before setOwnerOnlyPerms below.
    server->setSocketOptions(QLocalServer::UserAccessOption);
    if (!server->listen(path)) {
        delete server;
        return nullptr;
    }
    if (!setOwnerOnlyPerms(path))
        warnNotOwnerOnly(path, "local socket");

    connect(server, &QLocalServer::newConnection, this,
            [this, path] { onNewConnection(path); });
    m_paths[path].server = server;
    return server;
}

void LocalSocketHub::attach(const QString &path, QObject *owner,
                            std::function<bool()> visible,
                            std::function<void()> serve,
                            std::function<bool(const QString &)> ownsSession,
                            std::function<void(const QJsonObject &)> onHookEvent) {
    if (!owner) return;
    detach(path, owner);
    Owner o;
    o.obj = owner;
    o.visible = std::move(visible);
    o.serve = std::move(serve);
    o.ownsSession = std::move(ownsSession);
    o.onHookEvent = std::move(onHookEvent);
    o.activatedAt = ++m_activations;
    o.onDestroyed = connect(owner, &QObject::destroyed, this,
                            [this, path, owner] { detach(path, owner); });
    m_paths[path].owners.append(std::move(o));
}

void LocalSocketHub::detach(const QString &path, QObject *owner) {
    const auto it = m_paths.find(path);
    if (it == m_paths.end()) return;
    // A destroyed owner's pointer already reads null, so drop those too.
    it->owners.removeIf([owner](const Owner &o) {
        const bool drop = o.obj.isNull() || o.obj == owner;
        if (drop) QObject::disconnect(o.onDestroyed);
        return drop;
    });
}

void LocalSocketHub::release(const QString &path, QObject *owner) {
    detach(path, owner);
    const auto it = m_paths.find(path);
    if (it == m_paths.end()) return;
    const bool owned = std::any_of(it->owners.cbegin(), it->owners.cend(),
                                   [](const Owner &o) { return !o.obj.isNull(); });
    if (owned) return;
    QLocalServer *server = it->server;
    m_paths.erase(it);
    if (!server) return;
    // close() stops listening and unlinks the socket file.
    server->close();
    server->deleteLater();
}

void LocalSocketHub::deliverHookEvent(const QString &path,
                                      const QJsonObject &event) {
    const auto it = m_paths.constFind(path);
    if (it == m_paths.cend()) return;
    const QString sessionId =
        event.value(QStringLiteral("session_id")).toString();
    const Owner *chosen = nullptr;
    if (!sessionId.isEmpty()) {
        for (const Owner &o : it->owners) {
            if (o.obj.isNull() || !o.ownsSession || !o.ownsSession(sessionId))
                continue;
            if (!chosen || o.activatedAt > chosen->activatedAt) chosen = &o;
        }
    }
    if (!chosen) chosen = target(*it);
    if (!chosen || !chosen->onHookEvent) return;
    // Copied: processing the event may re-enter the hub.
    const auto onHookEvent = chosen->onHookEvent;
    onHookEvent(event);
}

void LocalSocketHub::noteActivated(QObject *owner) {
    if (!owner) return;
    const quint64 now = ++m_activations;
    for (Path &p : m_paths)
        for (Owner &o : p.owners)
            if (o.obj == owner) o.activatedAt = now;
}

QList<QObject *> LocalSocketHub::owners(const QString &path) const {
    QList<const Owner *> attached;
    const auto it = m_paths.constFind(path);
    if (it != m_paths.cend())
        for (const Owner &o : it->owners)
            if (!o.obj.isNull()) attached.append(&o);
    std::sort(attached.begin(), attached.end(),
              [](const Owner *a, const Owner *b) {
                  return a->activatedAt > b->activatedAt;
              });
    QList<QObject *> out;
    for (const Owner *o : attached) out.append(o->obj.data());
    return out;
}

void LocalSocketHub::onNewConnection(const QString &path) {
    const auto it = m_paths.constFind(path);
    if (it == m_paths.cend()) return;
    const Owner *owner = target(*it);
    if (!owner) {
        closeUnowned(it->server);
        return;
    }
    // Copied: serving may re-enter the hub.
    const auto serve = owner->serve;
    serve();
}

const LocalSocketHub::Owner *LocalSocketHub::target(const Path &p) {
    const Owner *newest = nullptr;
    const Owner *newestVisible = nullptr;
    for (const Owner &o : p.owners) {
        if (o.obj.isNull()) continue;
        if (!newest || o.activatedAt > newest->activatedAt) newest = &o;
        const bool visible = !o.visible || o.visible();
        if (visible && (!newestVisible || o.activatedAt > newestVisible->activatedAt))
            newestVisible = &o;
    }
    return newestVisible ? newestVisible : newest;
}

void LocalSocketHub::closeUnowned(QLocalServer *server) {
    while (server->hasPendingConnections()) {
        QLocalSocket *socket = server->nextPendingConnection();
        socket->disconnectFromServer();
        socket->deleteLater();
    }
}

}  // namespace ants
