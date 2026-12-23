#include "mcpdforwarder.h"

#include "mcpdsocket.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QTimer>

#include <memory>
#include <unistd.h>

namespace mcpd {

namespace {
// The terminal's reply cap.
constexpr qsizetype kMaxReplyBytes = 10 * 1024 * 1024;
}  // namespace

QString Forwarder::noTerminalEnvelope(const QString &detail) {
    QJsonObject env;
    env[QStringLiteral("ok")]    = false;
    env[QStringLiteral("code")]  = QStringLiteral("no_terminal");
    env[QStringLiteral("error")] = detail.isEmpty()
        ? QStringLiteral("no Ants Terminal is running")
        : QStringLiteral("no Ants Terminal is running (%1)").arg(detail);
    env[QStringLiteral("hint")]  = QStringLiteral(
        "start Ants Terminal, or pass caller_cwd to a project-scoped verb");
    return QString::fromUtf8(QJsonDocument(env).toJson(QJsonDocument::Compact));
}

QString Forwarder::terminalTimeoutEnvelope(const QString &detail) {
    QJsonObject env;
    env[QStringLiteral("ok")]    = false;
    env[QStringLiteral("code")]  = QStringLiteral("terminal_timeout");
    env[QStringLiteral("error")] = QStringLiteral(
        "Ants Terminal took the request and did not answer in time (%1)").arg(detail);
    env[QStringLiteral("hint")]  = QStringLiteral(
        "the terminal may still finish the call: check its effect before "
        "retrying anything that writes; a read can be retried unchanged");
    return QString::fromUtf8(QJsonDocument(env).toJson(QJsonDocument::Compact));
}

QString Forwarder::replyLostEnvelope(const QString &detail, bool tooLarge) {
    QJsonObject env;
    env[QStringLiteral("ok")]    = false;
    env[QStringLiteral("code")]  = QStringLiteral("reply_lost");
    env[QStringLiteral("error")] = QStringLiteral(
        "Ants Terminal took the request and its reply was lost (%1)").arg(detail);
    env[QStringLiteral("hint")]  = tooLarge
        ? QStringLiteral(
            "the call may have run: check its effect before retrying anything "
            "that writes. The same call gives the same reply, so ask for less")
        : QStringLiteral(
            "the call may have run: check its effect before retrying anything "
            "that writes; a read can be retried unchanged");
    return QString::fromUtf8(QJsonDocument(env).toJson(QJsonDocument::Compact));
}

void Forwarder::forward(const QByteArray &requestLine, ReplyFn onReply,
                        FailFn onFail) {
    const uid_t me = ::getuid();
    QString why;
    const PickedSocket picked = pickTerminalSocketConnected(me, &why);
    const QString &path = picked.path;
    if (path.isEmpty()) {
        onFail(noTerminalEnvelope(why));
        return;
    }

    struct State {
        bool done = false;
        bool sent = false;   // the terminal has the request
        QByteArray buf;
        ReplyFn onReply;
        FailFn onFail;
    };
    auto st = std::make_shared<State>();
    st->onReply = std::move(onReply);
    st->onFail  = std::move(onFail);

    // ANTS-7347 — the picker's probe already connected: adopt that connection
    // rather than make the terminal accept a second one. The socket owns the
    // fd from here. A failed adopt leaves the socket unusable, and the fd is not
    // closed here: one of Qt's failure paths has already closed it.
    auto *sock = new QLocalSocket(this);
    bool adopted = false;
    if (picked.connectedFd >= 0) {
        adopted = sock->setSocketDescriptor(picked.connectedFd);
        if (!adopted) {
            delete sock;
            sock = new QLocalSocket(this);
        }
    }
    auto *timer = new QTimer(sock);
    timer->setSingleShot(true);

    // Every exit goes through here, so exactly one callback runs. A failure
    // passes its finished envelope; success passes an empty one.
    auto finish = [st, sock](bool ok, const QString &failEnvelope) {
        if (st->done) return;
        st->done = true;
        sock->disconnect();
        sock->abort();
        sock->deleteLater();
        if (ok) st->onReply(st->buf);
        else    st->onFail(failEnvelope);
    };

    // A failure other than the deadline: before the request is written nothing
    // ran; after it, the call may have.
    auto failed = [st, finish](const QString &detail) {
        finish(false, st->sent ? replyLostEnvelope(detail)
                               : noTerminalEnvelope(detail));
    };

    // ANTS-4845 — once the request is written the terminal is running, so a
    // missed deadline is a slow call, not a missing terminal.
    connect(timer, &QTimer::timeout, sock, [st, finish, path, ms = m_timeoutMs] {
        const QString detail = QStringLiteral("%1 did not answer within %2 s")
                                   .arg(path, QString::number(ms / 1000.0));
        finish(false, st->sent ? terminalTimeoutEnvelope(detail)
                               : noTerminalEnvelope(detail));
    });
    const auto onConnected = [sock, st, me, finish, path, requestLine] {
        // INV-11 — the second check, on the connected peer.
        if (!peerUidIs(static_cast<int>(sock->socketDescriptor()), me)) {
            finish(false, noTerminalEnvelope(
                QStringLiteral("the peer on %1 is not uid %2 (uid check)")
                    .arg(path).arg(me)));
            return;
        }
        QByteArray out = requestLine;
        if (!out.endsWith('\n')) out.append('\n');
        sock->write(out);
        sock->flush();
        st->sent = true;
    };
    connect(sock, &QLocalSocket::connected, sock, onConnected);
    connect(sock, &QLocalSocket::readyRead, sock, [sock, st, finish] {
        // ANTS-7347 — the first '\n' ends the call, so bytes already held have none.
        const qsizetype scanned = st->buf.size();
        st->buf += sock->readAll();
        if (st->buf.size() > kMaxReplyBytes) {
            // A reply means the request was sent.
            finish(false, replyLostEnvelope(
                QStringLiteral("reply exceeded %1 MiB")
                    .arg(kMaxReplyBytes / (1024 * 1024)), /*tooLarge=*/true));
            return;
        }
        // ANTS-1769 — '\n' ends a reply; compact JSON carries no raw newline.
        const qsizetype nl = st->buf.indexOf('\n', scanned);
        if (nl >= 0) {
            st->buf.truncate(nl + 1);
            finish(true, {});
        }
    });
    connect(sock, &QLocalSocket::disconnected, sock, [st, failed, path] {
        if (st->buf.isEmpty()) {
            failed(QStringLiteral("%1 closed without replying").arg(path));
            return;
        }
        // A reply cut off before its terminator is not a reply.
        failed(QStringLiteral("%1 closed mid-reply").arg(path));
    });
    connect(sock, &QLocalSocket::errorOccurred, sock,
            [sock, st, failed, path](QLocalSocket::LocalSocketError) {
        // PeerClosedError after a complete reply is handled by readyRead.
        if (st->done) return;
        failed(QStringLiteral("%1: %2").arg(path, sock->errorString()));
    });

    timer->start(m_timeoutMs);
    if (adopted) onConnected();  // Qt emits no connected for an adopted fd
    else sock->connectToServer(path);
}

}  // namespace mcpd
