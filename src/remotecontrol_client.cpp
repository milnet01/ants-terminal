// ANTS-3833 TU 13/31 — the --remote command-line client: runClient connects to
// a running terminal's socket, checks the server's peer UID, sends one request
// and prints the reply. Cut from remotecontrol_state.cpp (ANTS-7431).
#include "remotecontrol.h"
#include "localsockethub.h"  // ANTS-7307 — socketPathTooLong
#include "mcpdsocket.h"  // ANTS-6222 — the server's peer-UID check
#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <cstdio>
#include <unistd.h>

// Client — runs in the --remote invocation of the binary. No Qt
// event loop; synchronous connect → write → readLine → exit.
int RemoteControl::runClient(const QString &command,
                             const QJsonObject &args,
                             const QString &socketPath) {
    QJsonObject env = args;
    env["cmd"] = command;
    const QByteArray payload = QJsonDocument(env).toJson(
        QJsonDocument::Compact) + '\n';

    if (const QString tooLong = ants::socketPathTooLong(socketPath);
        !tooLong.isEmpty()) {
        fprintf(stderr,
            "ants-terminal --remote: %s\n"
            "  Point ANTS_REMOTE_SOCKET=... at a shorter path\n",
            qUtf8Printable(tooLong));
        return 1;
    }
    QLocalSocket socket;
    socket.connectToServer(socketPath);
    if (!socket.waitForConnected(2000)) {
        fprintf(stderr,
            "ants-terminal --remote: cannot connect to %s (%s)\n"
            "  Is Ants Terminal running with remote-control enabled?\n"
            "  Override the path via ANTS_REMOTE_SOCKET=...\n",
            qUtf8Printable(socketPath),
            qUtf8Printable(socket.errorString()));
        return 1;
    }
    // ANTS-1995 — verify the SERVER's peer UID before any payload leaves
    // this process. The server already checks the client's UID via
    // SO_PEERCRED (RemoteControl::onNewConnection), but the client never checked the server's:
    // a process that wins the socket path ($ANTS_REMOTE_SOCKET override,
    // or a predictable default in a shared dir) could accept the
    // connection and harvest the request body (caller_cwd, file paths,
    // notes) we are about to write. Mirror the server's fail-closed check
    // and abort on any mismatch before write().
    if (!mcpd::peerUidIs(static_cast<int>(socket.socketDescriptor()), ::getuid())) {
        fprintf(stderr,
            "ants-terminal --remote: server peer-credential check "
            "failed — refusing to send request (suspect socket "
            "hijack via ANTS_REMOTE_SOCKET)\n");
        return 1;
    }
    socket.write(payload);
    if (!socket.waitForBytesWritten(2000)) {
        fprintf(stderr, "ants-terminal --remote: write timeout\n");
        return 1;
    }
    // Read until newline or disconnect. ANTS-1169: cap the receive
    // buffer. Without this
    // a same-UID malicious local process could answer the client
    // (set $ANTS_REMOTE_SOCKET to its own listener) and reply with a
    // multi-hundred-MB body that saturates this client process.
    // Well above a server's 1 MiB text cap, which JSON escaping and the
    // envelope take a capped reply past.
    constexpr qint64 kMaxResponseBytes = 8 * 1024 * 1024;
    // ANTS-1671 M5 — overall read deadline. The per-iteration 2 s timeout
    // resets every loop, so a hostile peer (one that won $ANTS_REMOTE_SOCKET
    // and answers in this client's place) could dribble one byte just under
    // every 2 s and tie this process up indefinitely while staying under the
    // byte cap. The byte cap bounds total data, not total time — so
    // bound the cumulative wait as well.
    constexpr qint64 kOverallTimeoutMs = 10 * 1000;
    qint64 deadline = QDateTime::currentMSecsSinceEpoch() + s_clientFirstByteWaitMs;
    QByteArray resp;
    // ANTS-5138 — the FIRST byte may take up to s_clientFirstByteWaitMs. A verb
    // that works before it answers (a search, a git fork, a call queued behind
    // the dispatch worker) outran the 2 s wait, and the loop exited with
    // nothing read, printing "no response" while the server was still
    // answering. Once bytes flow the chunk wait applies between chunks, so the
    // slow-drip bound above is unchanged.
    for (;;) {
        const qint64 remaining = deadline - QDateTime::currentMSecsSinceEpoch();
        if (remaining <= 0) {
            if (!resp.isEmpty()) {
                fprintf(stderr,
                        "ants-terminal --remote: response timed out after %lld ms; "
                        "aborting (suspect slow-drip peer)\n",
                        static_cast<long long>(kOverallTimeoutMs));
                return 1;
            }
            break;
        }
        const int waitMs = resp.isEmpty()
            ? static_cast<int>(remaining)
            : static_cast<int>(qMin<qint64>(s_clientChunkWaitMs, remaining));
        if (!socket.waitForReadyRead(waitMs)) {
            // Part of a reply, and the peer is still there: it stalled.
            if (!resp.isEmpty() && socket.state() == QLocalSocket::ConnectedState) {
                fprintf(stderr,
                        "ants-terminal --remote: the reply stopped part-way for %d ms; "
                        "aborting\n", waitMs);
                return 1;
            }
            break;
        }
        // ANTS-8092 — the reply has started: it gets the overall time from here.
        if (resp.isEmpty()) deadline = QDateTime::currentMSecsSinceEpoch() + kOverallTimeoutMs;
        resp += socket.readAll();
        if (resp.contains('\n')) break;
        if (resp.size() > kMaxResponseBytes) {
            fprintf(stderr,
                    "ants-terminal --remote: response exceeds %lld bytes; "
                    "aborting (suspect socket hijack)\n",
                    static_cast<long long>(kMaxResponseBytes));
            return 1;
        }
        if (QDateTime::currentMSecsSinceEpoch() > deadline) {
            fprintf(stderr,
                    "ants-terminal --remote: response timed out after %lld ms; "
                    "aborting (suspect slow-drip peer)\n",
                    static_cast<long long>(kOverallTimeoutMs));
            return 1;
        }
    }
    if (resp.isEmpty()) {
        fprintf(stderr, "ants-terminal --remote: no response\n");
        return 1;
    }
    // Strip trailing newline for tidier stdout.
    while (!resp.isEmpty() && (resp.endsWith('\n') || resp.endsWith('\r'))) {
        resp.chop(1);
    }
    fwrite(resp.constData(), 1, resp.size(), stdout);
    fputc('\n', stdout);

    // Exit-code shaping: parse the "ok" field so callers can
    // `if ants-terminal --remote ls; then ...` without piping
    // through jq.
    QJsonDocument doc = QJsonDocument::fromJson(resp);
    if (!doc.isObject()) {
        fprintf(stderr, "ants-terminal --remote: the reply is cut off or not JSON\n");
        return 1;
    }
    return doc.object().value("ok").toBool() ? 0 : 2;
}
