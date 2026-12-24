#pragma once

// ANTS-5144 — one QLocalServer per socket path for the whole process, shared
// by every window's ClaudeIntegration and RemoteControl. An owner attaches to
// a path; the hub picks which attached owner serves each connection, so no
// window holds the listener and closing one never takes it from the others.
// See docs/specs/ANTS-5144-shared-socket-listener.md.

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>

#include <functional>

class QThread;
class QTimer;

class QJsonObject;
class QLocalServer;
class QLocalSocket;

namespace ants {

// ANTS-5089 / ANTS-5093 — live connections each server owner admits. Each
// may buffer a request until its idle timer, so this bounds that memory.
inline constexpr int kMaxLiveConnections = 64;

// Count `socket` against `live` until it is destroyed, or disconnect and drop
// it when `live` is already at kMaxLiveConnections. `context` owns `live`.
bool admitLiveConnection(QObject *context, QLocalSocket *socket, int &live);

// ANTS-1132 / ANTS-7435 — the one wall-clock cap on a connection that has not
// finished its request: a single-shot timer, owned by `socket`, that aborts
// it after kIdleAbortMs. Returned so a handler can stop it once the request
// is complete. Never restart it on activity: the cap must stay absolute.
inline constexpr int kIdleAbortMs = 5000;
QTimer *armIdleAbortTimer(QLocalSocket *socket);

// Admit `socket` only when its peer runs as this user (SO_PEERCRED, through
// mcpd::peerUidIs); otherwise log why under `who`, disconnect and drop it.
// ANTS-1797 — fails closed: a peer whose uid cannot be read is refused. It
// compares uids only, so any process of this user is admitted (ADR-0004).
bool admitSameUserPeer(QLocalSocket *socket, const char *who);

// ANTS-7307 — "" when `path` fits a unix socket address, else a message
// naming its length and the limit. Qt reports an over-long path only as
// "Invalid name".
QString socketPathTooLong(const QString &path);

class LocalSocketHub : public QObject {
    Q_OBJECT
public:
    ~LocalSocketHub() override;
    // The process's hub, created on first use as a child of QCoreApplication.
    static LocalSocketHub &instance();
    // The hub if one exists, else nullptr — for teardown paths that must not
    // create one.
    static LocalSocketHub *existing();

    // The server listening on `path`, binding it on first use (§ 2.2).
    // nullptr when a server outside this process holds the path, or when
    // listen fails.
    QLocalServer *acquire(const QString &path);

    // Register `owner` as a target for connections on `path`. `serve` pulls
    // and serves the pending connections; `visible` says whether the owner's
    // window is on screen. On the hook path, `ownsSession` says whether the
    // owner's window tracks a session and `onHookEvent` processes an event
    // (§ 2.4); elsewhere both stay empty. Counts as an activation. Detaches
    // automatically when `owner` is destroyed.
    void attach(const QString &path, QObject *owner,
                std::function<bool()> visible, std::function<void()> serve,
                std::function<bool(const QString &)> ownsSession = {},
                std::function<void(const QJsonObject &)> onHookEvent = {});
    // Stop serving `owner` on `path`. The server stays: other owners may
    // still be attached.
    void detach(const QString &path, QObject *owner);
    // ANTS-7912 — detach, and when no owner is left on `path`, stop
    // listening and remove the socket file. For a listener its owners turn
    // off while the process runs; detach() keeps the server for the rest.
    void release(const QString &path, QObject *owner);

    // Run `onHookEvent` for exactly one owner on `path` (§ 2.4).
    void deliverHookEvent(const QString &path, const QJsonObject &event);
    // ANTS-7344 — decode `raw` off the GUI thread, then deliverHookEvent it
    // on the hub's thread. One decode thread for the process, so events on a
    // path are delivered in the order their connections closed, whichever
    // window served each one. Raw that is not a JSON object is dropped.
    void decodeAndDeliverHookEvent(const QString &path, QByteArray raw);
    // The thread the last hook event was decoded on; null after a reset.
    static QThread *lastHookDecodeThreadForTest();
    static void resetHookDecodeThreadForTest();

    // `owner`'s window became active (§ 2.3).
    void noteActivated(QObject *owner);

    // Every owner attached to `path`, in activation order, newest first.
    QList<QObject *> owners(const QString &path) const;

private:
    explicit LocalSocketHub(QObject *parent);

    struct Owner {
        QPointer<QObject> obj;
        std::function<bool()> visible;
        std::function<void()> serve;
        std::function<bool(const QString &)> ownsSession;
        std::function<void(const QJsonObject &)> onHookEvent;
        quint64 activatedAt = 0;
        QMetaObject::Connection onDestroyed;
    };
    struct Path {
        QLocalServer *server = nullptr;
        QList<Owner> owners;
    };

    void onNewConnection(const QString &path);
    // § 2.3 — the most recently activated visible owner, else the most
    // recently activated one; nullptr when none is attached.
    static const Owner *target(const Path &p);
    // § 2.5 — no owner: accept each pending connection and close it unanswered.
    static void closeUnowned(QLocalServer *server);

    QHash<QString, Path> m_paths;
    quint64 m_activations = 0;
    // ANTS-7344 — started on the first hook event, joined in the destructor.
    QThread *m_decodeThread = nullptr;
    QObject *m_decodeSink   = nullptr;
};

}  // namespace ants
