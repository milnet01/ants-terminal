// ANTS-1727 — LlmClient static-kernel feature test. Most cases are
// static-helper / scrub only, no live network, no event loop. INV-17 and
// INV-18 are the exception: they drive LlmClient's real
// QNetworkAccessManager path against a fake HTTP server bound to
// 127.0.0.1 (loopback) — see the FakeHttpServer harness below. Loopback
// passes every LlmClient egress gate (isEndpointHostBlocked and
// isPlaintextRemote both exempt it), so this is not live network access:
// no packet ever leaves the host.
//
// INV-2  isEndpointAllowed scheme allowlist.
// INV-3  buildRequestBody scrubs secrets out of the serialised body.
// INV-4  accumulateCapped 10 MiB cap + truncated marker.
// INV-5  sseContentDelta SSE line parsing.
// INV-8  endpointEgressError shared 4-gate validator + auditdialog wiring.
// INV-16 the three LLM modules are widget-free (source-grep).
// INV-17 ~LlmClient neither crashes nor emits finished() mid-teardown.
// INV-18 a reply finishing mid-drain must not drop already-buffered lines.
// INV-19 a reply with no SSE data line is read as plain JSON, success or error.
// INV-20 reaching the size cap ends the download, not just the appending.
// INV-21 (ANTS-5010) plaintextPromptWarning — keyless plain-http-to-remote
//        warning text, empty for every exempt case.

#include "llmclient.h"

#include "../../_support/srcgrep.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QHostAddress>
#include <QLibraryInfo>
#include <QObject>
#include <QRegularExpression>
#include <QString>
#include <QTcpServer>
#include <QTcpSocket>

#include <cstdlib>
#include <functional>

namespace {

// ---------------------------------------------------------------------
// FakeHttpServer — a tiny loopback HTTP server for INV-17/INV-18, which
// need a real QNetworkReply in flight (the static-kernel tests above
// can't reach ~LlmClient's reply-teardown path or drain()'s per-tick
// re-arm). Listens on 127.0.0.1:0 (kernel-assigned port). Two modes:
//
//   Hold           — accepts the connection, reads the full request, and
//                     never answers (for the destructor/teardown test: the
//                     reply must still be in flight when the client is
//                     destroyed).
//   Respond        — once the full request (headers up to "\r\n\r\n" plus
//                     Content-Length body bytes) has arrived, writes
//                     `response` verbatim and disconnects.
//   RespondKeepOpen — same as Respond, but never disconnects: the
//                     connection is left open exactly as a real streaming
//                     server would if it never terminates the body (for
//                     INV-20/ANTS-5008: only the client itself, not the
//                     server closing the socket, may be what ends the
//                     transfer once the cap is hit).
//   RespondInPieces — same as Respond, but writes `response` in pieces of
//                     `pieceBytes`, one per service() call, and disconnects
//                     after the last (for ANTS-7006: bytes arrive while a
//                     parsed prefix is still buffered).
//
// The client (QNetworkAccessManager) shares this thread, so it only
// ever progresses while the Qt event loop runs — waitUntil() pumps
// QCoreApplication::processEvents() in a bounded loop and services the
// server socket on each iteration. Never QTcpServer::waitForNewConnection:
// that blocks the very event loop the client needs to connect.
class FakeHttpServer {
public:
    enum class Mode { Hold, Respond, RespondKeepOpen, RespondInPieces };

    explicit FakeHttpServer(Mode mode, QByteArray response = QByteArray(),
                            qsizetype pieceBytes = 0)
        : m_mode(mode), m_response(std::move(response)),
          m_pieceBytes(pieceBytes) {
        m_listening = m_server.listen(QHostAddress::LocalHost, 0);
    }

    bool isListening() const { return m_listening; }
    quint16 port() const { return m_server.serverPort(); }
    bool connectionAccepted() const { return m_socket != nullptr; }
    // True once the client has closed the accepted connection.
    bool peerClosed() const {
        return m_socket && m_socket->state() == QAbstractSocket::UnconnectedState;
    }

    // Service the server and pump the event loop until `pred()` is true
    // or `timeoutMs` elapses. Returns pred()'s final value.
    bool waitUntil(const std::function<bool()> &pred, int timeoutMs = 5000) {
        QElapsedTimer timer;
        timer.start();
        while (!pred()) {
            service();
            if (timer.hasExpired(timeoutMs)) return pred();
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        }
        return true;
    }

private:
    void service() {
        if (!m_socket && m_server.hasPendingConnections())
            m_socket = m_server.nextPendingConnection();
        if (m_socket && m_responded && m_mode == Mode::RespondInPieces) {
            writeNextPiece();
            return;
        }
        if (!m_socket || m_responded) return;

        m_buffer += m_socket->readAll();
        const int headerEnd = m_buffer.indexOf("\r\n\r\n");
        if (headerEnd < 0) return;  // headers not fully received yet

        qint64 contentLength = 0;
        const QList<QByteArray> headerLines = m_buffer.left(headerEnd).split('\n');
        for (const QByteArray &line : headerLines) {
            if (line.toLower().startsWith("content-length:")) {
                contentLength = line.mid(line.indexOf(':') + 1).trimmed().toLongLong();
                break;
            }
        }
        const qint64 bodyStart = headerEnd + 4;
        if (m_buffer.size() < bodyStart + contentLength)
            return;  // body not fully received yet

        if (m_mode == Mode::Respond) {
            m_socket->write(m_response);
            m_socket->disconnectFromHost();
            m_responded = true;
        } else if (m_mode == Mode::RespondKeepOpen) {
            m_socket->write(m_response);
            m_responded = true;
            // Deliberately no disconnectFromHost() — the whole point of
            // this mode is that the server never ends the connection.
        } else if (m_mode == Mode::RespondInPieces) {
            m_responded = true;
            writeNextPiece();
        }
        // Mode::Hold: the full request has arrived; deliberately never
        // answer it, so the reply stays in flight.
    }

    void writeNextPiece() {
        if (m_writePos >= m_response.size()) return;
        m_socket->write(m_response.mid(m_writePos, m_pieceBytes));
        m_socket->flush();
        m_writePos += m_pieceBytes;
        if (m_writePos >= m_response.size()) m_socket->disconnectFromHost();
    }

    Mode        m_mode;
    QByteArray  m_response;
    qsizetype   m_pieceBytes = 0;
    qsizetype   m_writePos = 0;
    bool        m_listening = false;
    QTcpServer  m_server;
    QTcpSocket *m_socket = nullptr;
    QByteArray  m_buffer;
    bool        m_responded = false;
};

}  // namespace

// INV-2 — scheme allowlist.
TEST(LlmClient, INV2_EndpointAllowlist) {
    QString scheme;
    EXPECT_TRUE(LlmClient::isEndpointAllowed(
        QStringLiteral("https://api.openai.com/v1/chat/completions"), &scheme));
    EXPECT_EQ(scheme, QStringLiteral("https"));
    EXPECT_TRUE(LlmClient::isEndpointAllowed(
        QStringLiteral("http://127.0.0.1:11434/v1/chat/completions")));
    EXPECT_FALSE(LlmClient::isEndpointAllowed(QStringLiteral("file:///etc/passwd")));
    EXPECT_FALSE(LlmClient::isEndpointAllowed(QStringLiteral("gopher://host/x")));
    EXPECT_FALSE(LlmClient::isEndpointAllowed(QStringLiteral("api.openai.com/v1")));
    EXPECT_FALSE(LlmClient::isEndpointAllowed(QString()));
}

// INV-2 — isPlaintextRemote: http+remote yes; https or loopback no.
TEST(LlmClient, INV2_PlaintextRemote) {
    EXPECT_TRUE(LlmClient::isPlaintextRemote(QStringLiteral("http://example.com/v1")));
    EXPECT_FALSE(LlmClient::isPlaintextRemote(QStringLiteral("https://example.com/v1")));
    EXPECT_FALSE(LlmClient::isPlaintextRemote(QStringLiteral("http://localhost:1234/v1")));
    EXPECT_FALSE(LlmClient::isPlaintextRemote(QStringLiteral("http://127.0.0.1/v1")));
    // ANTS-1846 — the whole 127.0.0.0/8 loopback range + ::1, matching
    // isEndpointHostBlocked. 127.0.0.2 was wrongly treated as remote pre-fix.
    EXPECT_FALSE(LlmClient::isPlaintextRemote(QStringLiteral("http://127.0.0.2/v1")));
    EXPECT_FALSE(LlmClient::isPlaintextRemote(QStringLiteral("http://[::1]:1234/v1")));
}

// ANTS-1746 — SSRF host guard: private / link-local / metadata IP
// literals blocked; loopback, hostnames, and public IPs allowed.
TEST(LlmClient, Ants1746_EndpointHostBlocked) {
    // Blocked: cloud metadata + RFC-1918 + CGNAT + 0.0.0.0/8.
    EXPECT_TRUE(LlmClient::isEndpointHostBlocked(
        QStringLiteral("http://169.254.169.254/latest/meta-data/")));
    EXPECT_TRUE(LlmClient::isEndpointHostBlocked(
        QStringLiteral("http://10.0.0.5:11434/v1")));
    EXPECT_TRUE(LlmClient::isEndpointHostBlocked(
        QStringLiteral("http://192.168.1.50:1234/v1")));
    EXPECT_TRUE(LlmClient::isEndpointHostBlocked(
        QStringLiteral("http://172.16.3.4/v1")));
    EXPECT_TRUE(LlmClient::isEndpointHostBlocked(
        QStringLiteral("http://100.100.0.1/v1")));
    EXPECT_TRUE(LlmClient::isEndpointHostBlocked(
        QStringLiteral("http://0.0.0.0/v1")));
    // Blocked: IPv6 link-local + unique-local.
    EXPECT_TRUE(LlmClient::isEndpointHostBlocked(
        QStringLiteral("http://[fe80::1]/v1")));
    EXPECT_TRUE(LlmClient::isEndpointHostBlocked(
        QStringLiteral("http://[fc00::1]/v1")));
    // Allowed: loopback (local dev LLM), hostnames, public IPs.
    EXPECT_FALSE(LlmClient::isEndpointHostBlocked(
        QStringLiteral("http://127.0.0.1:11434/v1")));
    EXPECT_FALSE(LlmClient::isEndpointHostBlocked(
        QStringLiteral("http://localhost:11434/v1")));
    EXPECT_FALSE(LlmClient::isEndpointHostBlocked(
        QStringLiteral("http://[::1]:11434/v1")));
    EXPECT_FALSE(LlmClient::isEndpointHostBlocked(
        QStringLiteral("https://api.openai.com/v1/chat/completions")));
    EXPECT_FALSE(LlmClient::isEndpointHostBlocked(
        QStringLiteral("https://8.8.8.8/v1")));
}

// ANTS-6644 — 6to4 (2002::/16) embeds an IPv4 address in bytes 2-5, so a
// blocked v4 behind it is blocked; a public v4 behind it is not.
TEST(LlmClient, Ants6644SixToFourEmbeddedV4Blocked) {
    EXPECT_TRUE(LlmClient::isEndpointHostBlocked(
        QStringLiteral("http://[2002:a9fe:a9fe::1]/latest/meta-data/")));   // 169.254.169.254
    EXPECT_TRUE(LlmClient::isEndpointHostBlocked(
        QStringLiteral("http://[2002:c0a8:0132::]/v1")));                   // 192.168.1.50
    EXPECT_FALSE(LlmClient::isEndpointHostBlocked(
        QStringLiteral("https://[2002:808:808::1]/v1")));                   // 8.8.8.8
}

// INV-3 — secrets scrubbed out of the serialised request body.
TEST(LlmClient, INV3_BuildRequestBodyScrubsSecrets) {
    // A GitHub classic PAT shape (ghp_ + 36 alphanumerics) — a known
    // SecretRedact rule.
    // ghp_ + exactly 36 alphanumerics — the SecretRedact classic-PAT rule.
    const QString secret = QStringLiteral("ghp_") + QString(36, QLatin1Char('a'));
    LlmRequest req;
    req.model = QStringLiteral("gpt-4");
    req.systemPrompt = QStringLiteral("context with token ") + secret;
    req.userPrompt = QStringLiteral("also ") + secret;
    req.scrubSecrets = true;

    int redacted = 0;
    const QByteArray body = LlmClient::buildRequestBody(req, &redacted);
    EXPECT_GT(redacted, 0);
    EXPECT_FALSE(body.contains(secret.toUtf8())) << body.toStdString();
    EXPECT_TRUE(body.contains("[REDACTED:"));
}

// INV-3 — scrubSecrets=false leaves the prompt intact (redacted == 0).
TEST(LlmClient, INV3_NoScrubWhenDisabled) {
    // ghp_ + exactly 36 alphanumerics — the SecretRedact classic-PAT rule.
    const QString secret = QStringLiteral("ghp_") + QString(36, QLatin1Char('a'));
    LlmRequest req;
    req.systemPrompt = secret;
    req.scrubSecrets = false;
    int redacted = -1;
    const QByteArray body = LlmClient::buildRequestBody(req, &redacted);
    EXPECT_EQ(redacted, 0);
    EXPECT_TRUE(body.contains(secret.toUtf8()));
}

// INV-4 — accumulation cap flips truncated once; no further append.
TEST(LlmClient, INV4_AccumulateCapped) {
    QString acc;
    qint64 accBytes = 0;
    bool truncated = false;
    // Below cap: normal append, byte total advances.
    EXPECT_TRUE(LlmClient::accumulateCapped(acc, accBytes, truncated, QStringLiteral("hello")));
    EXPECT_FALSE(truncated);
    EXPECT_EQ(accBytes, 5);
    // Empty delta: no append, byte total unchanged.
    EXPECT_FALSE(LlmClient::accumulateCapped(acc, accBytes, truncated, QString()));
    EXPECT_EQ(accBytes, 5);

    // At the byte cap, the next append is refused + marker added once.
    accBytes = LlmClient::kMaxBytes;
    EXPECT_FALSE(LlmClient::accumulateCapped(acc, accBytes, truncated, QStringLiteral("more")));
    EXPECT_TRUE(truncated);
    EXPECT_TRUE(acc.contains(QStringLiteral("[response truncated]")));
    const int sizeAfterFirst = acc.size();
    // A second overflow attempt does not append a second marker.
    EXPECT_FALSE(LlmClient::accumulateCapped(acc, accBytes, truncated, QStringLiteral("again")));
    EXPECT_EQ(acc.size(), sizeAfterFirst);
}

// ANTS-1846 — the cap is byte-accurate: a multi-byte codepoint advances the
// byte total by its UTF-8 length (3), not its QString::size() unit count (1).
TEST(LlmClient, Ants1846_AccumulateBytesAreUtf8) {
    QString acc;
    qint64 accBytes = 0;
    bool truncated = false;
    const QString euro = QString::fromUtf8("\xE2\x82\xAC");  // € — 1 unit, 3 bytes
    ASSERT_EQ(euro.size(), 1);
    EXPECT_TRUE(LlmClient::accumulateCapped(acc, accBytes, truncated, euro));
    EXPECT_EQ(accBytes, 3) << "byte total must count UTF-8 bytes, not UTF-16 units";
}

// INV-5 — SSE line parsing table.
TEST(LlmClient, INV5_SseContentDelta) {
    EXPECT_EQ(LlmClient::sseContentDelta(
        QStringLiteral("data: {\"choices\":[{\"delta\":{\"content\":\"hi\"}}]}")),
        QStringLiteral("hi"));
    // No space after "data:".
    EXPECT_EQ(LlmClient::sseContentDelta(
        QStringLiteral("data:{\"choices\":[{\"delta\":{\"content\":\"x\"}}]}")),
        QStringLiteral("x"));
    EXPECT_TRUE(LlmClient::sseContentDelta(QStringLiteral("data: [DONE]")).isEmpty());
    EXPECT_TRUE(LlmClient::sseContentDelta(QStringLiteral(": ping")).isEmpty());
    EXPECT_TRUE(LlmClient::sseContentDelta(
        QStringLiteral("data: {\"choices\":[]}")).isEmpty());
    EXPECT_TRUE(LlmClient::sseContentDelta(QStringLiteral("garbage")).isEmpty());
}

// ANTS-2019 — a rapid re-send cancels the prior deferred error. Two rejected
// endpoints back-to-back must emit finished() exactly once (the latest), not
// twice. Pre-fix both QTimer::singleShot(0) callbacks fired.
TEST(LlmClient, Ants2019_ReSendCancelsStaleDeferredError) {
    LlmClient client;
    int finishedCount = 0;
    QObject::connect(&client, &LlmClient::finished, &client,
                     [&](const LlmResult &) { ++finishedCount; });

    LlmRequest bad1;
    bad1.endpoint = QStringLiteral("file:///etc/passwd");   // scheme rejected
    LlmRequest bad2;
    bad2.endpoint = QStringLiteral("gopher://host/x");      // scheme rejected
    client.send(bad1);   // schedules deferred error #1
    client.send(bad2);   // must cancel #1, schedule #2

    // Drain the event loop so both singleShot(0) callbacks would run.
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();

    EXPECT_EQ(finishedCount, 1)
        << "only the latest rejected send must emit finished()";
}

// ANTS-2108 — send() is the single egress chokepoint, so the cleartext-remote
// Bearer guard lives here as a backstop: the auditdialog batch path and the v2
// review dialogs (coldeyesdialog → ReviewDialogBase → send) never pre-checked
// isPlaintextRemote, so a key could ship in cleartext. send() now refuses
// before touching the network (gated on a non-empty key, matching the
// aidialog/auditdialog single-path guards; localhost stays exempt).
TEST(LlmClient, Ants2108_SendRefusesCleartextRemoteBearer) {
    LlmClient client;
    LlmResult captured;
    int n = 0;
    QObject::connect(&client, &LlmClient::finished, &client,
                     [&](const LlmResult &r) { captured = r; ++n; });

    LlmRequest req;
    req.endpoint = QStringLiteral("http://example.com/v1/chat/completions");
    req.apiKey = QStringLiteral("sk-secret");
    client.send(req);

    QCoreApplication::processEvents();
    QCoreApplication::processEvents();

    EXPECT_EQ(n, 1);
    EXPECT_FALSE(captured.ok);
    EXPECT_TRUE(captured.error.contains(QStringLiteral("cleartext"), Qt::CaseInsensitive))
        << captured.error.toStdString();
    EXPECT_FALSE(client.busy()) << "refusal must not open a network reply";
}

// ANTS-2109 H1 — embedded URL userinfo (user:pass@host) would travel out as a
// Basic-auth header derived from the URL, unscrubbed and in addition to the
// Bearer key. send() refuses it before posting, scheme-agnostic (https leaks
// the creds too).
TEST(LlmClient, Ants2109_SendRefusesUrlUserinfo) {
    for (const QString &ep : {
             // TEST-NET-1: a regressed refusal reaches no host.
             QStringLiteral("https://user:secret@192.0.2.1/v1/chat/completions"),
             QStringLiteral("http://user:secret@example.com/v1"),
         }) {
        LlmClient client;
        LlmResult captured;
        int n = 0;
        QObject::connect(&client, &LlmClient::finished, &client,
                         [&](const LlmResult &r) { captured = r; ++n; });

        LlmRequest req;
        req.endpoint = ep;
        req.apiKey = QStringLiteral("sk-secret");
        client.send(req);

        QCoreApplication::processEvents();
        QCoreApplication::processEvents();

        EXPECT_EQ(n, 1) << ep.toStdString();
        EXPECT_FALSE(captured.ok) << ep.toStdString();
        EXPECT_TRUE(captured.error.contains(QStringLiteral("credential"), Qt::CaseInsensitive))
            << captured.error.toStdString();
        EXPECT_FALSE(client.busy()) << ep.toStdString();
    }
}

// ANTS-2121 INV-8 — endpointEgressError is the single shared egress validator.
// Both LlmClient::send and the AuditDialog AI-triage POSTs run every request
// through it, so the scheme allowlist, URL-userinfo refusal, SSRF host-block,
// and cleartext-remote Bearer refusal are enforced identically. Empty == pass;
// the returned reason carries no channel prefix (callers add their own).
TEST(LlmClient, Ants2121_EndpointEgressError) {
    const QString key = QStringLiteral("sk-secret");
    // Passes: https public endpoint with a key; loopback http keyed (exempt).
    EXPECT_TRUE(LlmClient::endpointEgressError(
        QStringLiteral("https://api.openai.com/v1/chat/completions"), key).isEmpty());
    EXPECT_TRUE(LlmClient::endpointEgressError(
        QStringLiteral("http://127.0.0.1:11434/v1/chat/completions"), key).isEmpty());
    // Bad scheme.
    EXPECT_TRUE(LlmClient::endpointEgressError(
        QStringLiteral("file:///etc/passwd"), key)
        .contains(QStringLiteral("http"), Qt::CaseInsensitive));
    // URL userinfo (ANTS-2109 H1).
    EXPECT_TRUE(LlmClient::endpointEgressError(
        QStringLiteral("https://user:pass@api.openai.com/v1"), key)
        .contains(QStringLiteral("credential"), Qt::CaseInsensitive));
    // SSRF metadata IP literal (ANTS-1746).
    EXPECT_TRUE(LlmClient::endpointEgressError(
        QStringLiteral("http://169.254.169.254/v1"), key)
        .contains(QStringLiteral("SSRF"), Qt::CaseInsensitive));
    // Cleartext-remote Bearer (ANTS-1826/2108).
    EXPECT_TRUE(LlmClient::endpointEgressError(
        QStringLiteral("http://example.com/v1"), key)
        .contains(QStringLiteral("cleartext"), Qt::CaseInsensitive));
    // No key → cleartext-remote is allowed (the key is what must not leak).
    EXPECT_TRUE(LlmClient::endpointEgressError(
        QStringLiteral("http://example.com/v1"), QString()).isEmpty());
    // Precedence: userinfo reported before the SSRF gate on the same URL.
    EXPECT_TRUE(LlmClient::endpointEgressError(
        QStringLiteral("http://user:pass@169.254.169.254/v1"), key)
        .contains(QStringLiteral("credential"), Qt::CaseInsensitive));
}

// ANTS-2121 INV-8 (wiring), ANTS-6174 — the AuditDialog AI-triage POSTs use a
// raw QNetworkAccessManager rather than LlmClient::send, so their one builder,
// AuditDialog::postTriageRequest, must call endpointEgressError AND set
// ManualRedirectPolicy. AuditDialogRenderHardening INV-3 checks that both
// triage paths post through it. Comments are stripped, so a comment naming
// either guard cannot stand in for it.
TEST(LlmClient, Ants2121_AuditTriageRoutesThroughEgressValidator) {
    const std::string src = ants_test::slurpAuditDialog();
    ASSERT_FALSE(src.empty()) << "could not read the AuditDialog sources";
    const std::string builder = ants_test::stripComments(ants_test::slurpFunctionBody(
        src, "QNetworkReply *AuditDialog::postTriageRequest("));
    ASSERT_FALSE(builder.empty()) << "the one AI-triage POST builder is missing";
    EXPECT_NE(builder.find("LlmClient::endpointEgressError("), std::string::npos)
        << "the triage builder must run the shared egress validator";
    // The guard endpointEgressError cannot carry: refuse redirects.
    EXPECT_NE(builder.find("ManualRedirectPolicy"), std::string::npos)
        << "the triage builder must set ManualRedirectPolicy";
}

// ANTS-5010 — INV-21: plaintextPromptWarning is a table over the endpoint /
// key cases the spec's § 2.1 and § 3 INV-1 name. Stub source-first: this
// test is expected to fail RED, since plaintextPromptWarning currently
// always returns an empty QString (src/llmclient.cpp).
TEST(LlmClient, INV21_PlaintextPromptWarning) {
    // Positive: keyless, plain http, remote host, endpointEgressError
    // passes (no userinfo, not SSRF-blocked). Text names the host verbatim,
    // per § 2.1's exact wording.
    const QString host = QStringLiteral("192.0.2.1");   // TEST-NET-1 (RFC 5737)
    const QString endpoint =
        QStringLiteral("http://%1/v1/chat/completions").arg(host);
    const QString expected = QStringLiteral(
        "Not encrypted: this request goes to %1 over plain http, so anyone "
        "on the network path can read it. Use https:// to protect it.")
        .arg(host);
    EXPECT_EQ(LlmClient::plaintextPromptWarning(endpoint, QString()), expected)
        << "INV-21: a keyless remote plain-http endpoint must warn, naming "
           "the host, in the spec's exact wording (ANTS-5010 § 2.1)";

    // Negative: non-empty key — endpointEgressError would refuse this
    // request outright (cleartext-remote Bearer), so nothing is sent.
    EXPECT_TRUE(LlmClient::plaintextPromptWarning(
        endpoint, QStringLiteral("sk-secret")).isEmpty())
        << "INV-21: a keyed endpoint must not warn — the request never goes "
           "out with the key in cleartext";

    // Negative: https — encrypted, nothing to warn about.
    EXPECT_TRUE(LlmClient::plaintextPromptWarning(
        QStringLiteral("https://%1/v1/chat/completions").arg(host),
        QString()).isEmpty())
        << "INV-21: https must not warn";

    // Negative: localhost / loopback literals — isPlaintextRemote exempts
    // them, matching ANTS-1846.
    for (const QString &ep : {
             QStringLiteral("http://localhost:11434/v1"),
             QStringLiteral("http://127.0.0.1:11434/v1"),
             QStringLiteral("http://127.0.0.2/v1"),
             QStringLiteral("http://[::1]:11434/v1"),
         }) {
        EXPECT_TRUE(LlmClient::plaintextPromptWarning(ep, QString()).isEmpty())
            << "INV-21: loopback/localhost must not warn: " << ep.toStdString();
    }

    // Negative: private / link-local IP literal — endpointEgressError
    // refuses via the SSRF gate before plaintextPromptWarning would
    // otherwise consider this endpoint, so the request never goes out.
    for (const QString &ep : {
             QStringLiteral("http://169.254.169.254/v1"),
             QStringLiteral("http://10.0.0.5/v1"),
             QStringLiteral("http://[fe80::1]/v1"),
         }) {
        EXPECT_TRUE(LlmClient::plaintextPromptWarning(ep, QString()).isEmpty())
            << "INV-21: an SSRF-blocked host must not warn (the request "
               "never goes out at all): " << ep.toStdString();
    }

    // Negative: URL userinfo — endpointEgressError refuses this
    // scheme-agnostically, whatever the key.
    EXPECT_TRUE(LlmClient::plaintextPromptWarning(
        QStringLiteral("http://user:pass@%1/v1").arg(host), QString())
        .isEmpty())
        << "INV-21: an endpoint carrying URL userinfo must not warn — "
           "endpointEgressError refuses it before this predicate applies";
}

// INV-16 — the three LLM modules include no Qt Widgets header.
// (llmdispatcher entries added with that module in ANTS-1727 step 3.)
TEST(LlmClient, INV16_WidgetFree) {
    const char *paths[] = {
        SRC_LLMCLIENT_H_PATH,     SRC_LLMCLIENT_CPP_PATH,
        SRC_LLMDISPATCHER_H_PATH, SRC_LLMDISPATCHER_CPP_PATH,
        SRC_BRIEFDISPATCH_H_PATH, SRC_BRIEFDISPATCH_CPP_PATH,
    };
    const QString widgets =
        QLibraryInfo::path(QLibraryInfo::HeadersPath) + QStringLiteral("/QtWidgets/");
    ASSERT_TRUE(QFile::exists(widgets + QStringLiteral("QMessageBox"))) << "no Qt headers";
    const QRegularExpression include(QStringLiteral("#\\s*include\\s*[<\"]([^>\"]+)[>\"]"));
    for (const char *p : paths) {
        const std::string src = ants_test::slurpFile(p);
        ASSERT_FALSE(src.empty()) << "could not read " << p;
        // Every include, looked up among the Qt Widgets module's own headers.
        const QString code = QString::fromStdString(src);
        for (auto it = include.globalMatch(code); it.hasNext();) {
            const QString header = it.next().captured(1);
            EXPECT_FALSE(header.startsWith(QStringLiteral("QtWidgets")) ||
                         QFile::exists(widgets + header.section(QLatin1Char('/'), -1)))
                << p << " includes " << header.toStdString();
        }
    }
}

// INV-17 (regression) — ~LlmClient with a request in flight must neither
// crash nor emit finished(). Pre-fix the destructor did
// `m_reply->abort(); m_reply->deleteLater(); m_reply = nullptr;` — if
// QNetworkReply::abort() emits finished() synchronously, the connected
// LlmClient::onFinished() runs first: it emits LlmClient::finished from
// the half-destructed object and nulls the m_reply MEMBER, so the
// destructor's own subsequent `m_reply->deleteLater()` then dereferences
// a null pointer. The fix routes the destructor through abort() (which
// nulls m_reply before aborting, so a re-entrant onFinished() no-ops).
// Wrapped in a death test so a pre-fix crash fails as a diagnosable
// assertion ("died due to signal") instead of aborting the whole shared
// gtest binary and every other test in it.
TEST(LlmClient, INV17_DtorInFlightNoCrashNoFinished) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_EXIT(
        {
            FakeHttpServer server(FakeHttpServer::Mode::Hold);
            if (!server.isListening()) std::_Exit(2);

            auto *client = new LlmClient;
            int finishedCount = 0;
            QObject::connect(client, &LlmClient::finished, client,
                             [&](const LlmResult &) { ++finishedCount; });

            LlmRequest req;
            req.endpoint = QString("http://127.0.0.1:%1/v1/chat/completions")
                               .arg(server.port());
            req.model = QStringLiteral("test-model");
            req.systemPrompt = QStringLiteral("sys");
            req.userPrompt = QStringLiteral("user");
            client->send(req);

            // Wait until the request has actually reached the server AND
            // the client still considers itself in flight, so the
            // destructor below races a live QNetworkReply rather than
            // one that never opened.
            if (!server.waitUntil(
                    [&]() { return server.connectionAccepted() && client->busy(); }))
                std::_Exit(3);   // no reply in flight: nothing to race

            delete client;  // DEFECT 1 site.
            std::_Exit(finishedCount == 0 ? 0 : 1);
        },
        ::testing::ExitedWithCode(0), "");
}

// INV-18 (regression — the drain-on-finish truncation) — a reply that
// finishes while more complete lines are still buffered must still
// deliver every line, in order. drain() parses at most kMaxLinesPerTick
// (256) lines per tick and re-arms the rest via QTimer::singleShot(0);
// when the underlying QNetworkReply's finished() is delivered before
// that re-armed drain() runs, onFinished() nulls m_reply and emits, so
// drain()'s early `if (!m_reply) return;` guard fires and the remaining
// buffered lines are never parsed. Measured pre-fix: a 600-line response
// (well over the 256-per-tick cap, so the re-arm boundary is exercised)
// came back as only the first 256 lines' content, with `ok` still true —
// a silent truncation, not a visible failure. This test also guards the
// offset-walk refactor of drain()'s per-tick loop (trimming
// m_sseLineBuffer via a single offset walk instead of a repeated
// QByteArray::mid() copy per line): that refactor must not change which
// lines get parsed before an early finish, so this test must stay green
// across it too.
TEST(LlmClient, INV18_DrainReassemblesMultiTickSse) {
    QString expected;
    QByteArray sseBody;
    for (int i = 0; i < 600; ++i) {
        const QString piece = QString::number(i) + QStringLiteral(",");
        expected += piece;
        sseBody += "data: {\"choices\":[{\"delta\":{\"content\":\"" +
                   piece.toUtf8() + "\"}}]}\n";
    }
    sseBody += "data: [DONE]\n";

    const QByteArray response =
        "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
        "Connection: close\r\n\r\n" +
        sseBody;

    FakeHttpServer server(FakeHttpServer::Mode::Respond, response);
    ASSERT_TRUE(server.isListening());

    LlmClient client;
    LlmResult captured;
    int finishedCount = 0;
    QObject::connect(&client, &LlmClient::finished, &client,
                     [&](const LlmResult &r) { captured = r; ++finishedCount; });

    LlmRequest req;
    req.endpoint =
        QString("http://127.0.0.1:%1/v1/chat/completions").arg(server.port());
    req.model = QStringLiteral("test-model");
    req.systemPrompt = QStringLiteral("sys");
    req.userPrompt = QStringLiteral("user");
    client.send(req);

    ASSERT_TRUE(server.waitUntil([&]() { return finishedCount == 1; }))
        << "client never reported finished()";

    EXPECT_TRUE(captured.ok) << captured.error.toStdString();
    EXPECT_FALSE(captured.truncated);
    EXPECT_EQ(captured.text.toStdString(), expected.toStdString());
}

// INV-22 (ANTS-7006) — consumeLines() keeps its read offset across ticks
// and drops the parsed prefix only once it is at least as long as the
// rest, instead of shifting the whole buffer down every 256-line tick. The
// server writes the reply in pieces of more than 256 lines, cut mid-line
// and mid-character, so bytes are appended while a parsed prefix is still
// buffered. Every line must still arrive once, in order, as one chunk().
TEST(LlmClient, Ants7006_OffsetAcrossTicksDeliversEveryLineOnce) {
    constexpr int kLines = 3000;
    QString expected;
    QByteArray sseBody;
    for (int i = 0; i < kLines; ++i) {
        // "é" is two UTF-8 bytes, so some piece cuts land inside it.
        const QString piece =
            QString::number(i) + QStringLiteral("\u00e9") + QStringLiteral(",");
        expected += piece;
        sseBody += "data: {\"choices\":[{\"delta\":{\"content\":\"" +
                   piece.toUtf8() + "\"}}]}\n";
    }
    sseBody += "data: [DONE]\n";

    const QByteArray response =
        "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
        "Connection: close\r\n\r\n" +
        sseBody;

    // ~50-byte lines: each piece holds well over 256 of them, and an odd
    // size so the cuts drift across line and character boundaries.
    constexpr qsizetype kPieceBytes = 40007;
    FakeHttpServer server(FakeHttpServer::Mode::RespondInPieces, response,
                          kPieceBytes);
    ASSERT_TRUE(server.isListening());

    LlmClient client;
    LlmResult captured;
    int finishedCount = 0;
    int chunkCount = 0;
    QString streamed;
    QObject::connect(&client, &LlmClient::chunk, &client,
                     [&](const QString &d) { streamed += d; ++chunkCount; });
    QObject::connect(&client, &LlmClient::finished, &client,
                     [&](const LlmResult &r) { captured = r; ++finishedCount; });

    LlmRequest req;
    req.endpoint =
        QString("http://127.0.0.1:%1/v1/chat/completions").arg(server.port());
    req.model = QStringLiteral("test-model");
    req.systemPrompt = QStringLiteral("sys");
    req.userPrompt = QStringLiteral("user");
    client.send(req);

    ASSERT_TRUE(server.waitUntil([&]() { return finishedCount == 1; }, 15000))
        << "client never reported finished()";

    EXPECT_TRUE(captured.ok) << captured.error.toStdString();
    EXPECT_FALSE(captured.truncated);
    EXPECT_EQ(chunkCount, kLines);
    EXPECT_EQ(streamed.toStdString(), expected.toStdString());
    EXPECT_EQ(captured.text.toStdString(), expected.toStdString());
}

// INV-19 (ANTS-5007, regression) — a provider that ignores
// "stream": true and returns a single plain-JSON 200 must still surface its
// answer. Pre-fix: onFinished()'s non-streaming fallback (the
// choices[0].message.content parse) sits entirely inside `if (hadError)`,
// and a 200 OK reply has hadError == false, so that branch never runs at
// all. drain() had already tried to parse the raw JSON body as SSE lines
// on readyRead and found none (no "data:" prefix), so m_text stays empty.
// Pre-fix result: ok == true with text empty.
TEST(LlmClient, ANTS5007_NonStreamingJsonReplySurfacesText) {
    const QByteArray jsonBody =
        "{\"choices\":[{\"message\":{\"content\":\"plain hello\"}}]}";
    const QByteArray response =
        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
        "Connection: close\r\n\r\n" + jsonBody;

    FakeHttpServer server(FakeHttpServer::Mode::Respond, response);
    ASSERT_TRUE(server.isListening());

    LlmClient client;
    LlmResult captured;
    int finishedCount = 0;
    QObject::connect(&client, &LlmClient::finished, &client,
                     [&](const LlmResult &r) { captured = r; ++finishedCount; });

    LlmRequest req;
    req.endpoint =
        QString("http://127.0.0.1:%1/v1/chat/completions").arg(server.port());
    req.model = QStringLiteral("test-model");
    req.systemPrompt = QStringLiteral("sys");
    req.userPrompt = QStringLiteral("user");
    client.send(req);

    ASSERT_TRUE(server.waitUntil([&]() { return finishedCount == 1; }))
        << "client never reported finished()";

    EXPECT_TRUE(captured.ok) << captured.error.toStdString();
    EXPECT_EQ(captured.text.toStdString(), std::string("plain hello"))
        << "expected the non-streaming JSON body's message content; got '"
        << captured.text.toStdString()
        << "' — the non-streaming fallback in onFinished() only runs "
           "inside `if (hadError)`, so a 200 OK plain-JSON reply never "
           "reaches it (ANTS-5007)";
}

// INV-19 (ANTS-5007, regression) — an error body must surface the server's
// own message, with ok false, whatever the HTTP status. Pre-fix, drain() had
// consumed the body before onFinished()'s fallback read it, so a 4xx
// reported Qt's generic errorString(); and the fallback ran only on an HTTP
// error, so a 200 carrying an error body reported ok with nothing.
TEST(LlmClient, ANTS5007_ErrorBodyMessageSurfaced) {
    const QByteArray jsonBody =
        "{\"error\":{\"message\":\"quota exceeded for this API key\"}}";
    for (const QByteArray &status : {QByteArrayLiteral("404 Not Found"),
                                     QByteArrayLiteral("200 OK")}) {
        const QByteArray response =
            "HTTP/1.1 " + status + "\r\nContent-Type: application/json\r\n"
            "Connection: close\r\n\r\n" + jsonBody;

        FakeHttpServer server(FakeHttpServer::Mode::Respond, response);
        ASSERT_TRUE(server.isListening());

        LlmClient client;
        LlmResult captured;
        int finishedCount = 0;
        QObject::connect(&client, &LlmClient::finished, &client,
                         [&](const LlmResult &r) { captured = r; ++finishedCount; });

        LlmRequest req;
        req.endpoint =
            QString("http://127.0.0.1:%1/v1/chat/completions").arg(server.port());
        req.model = QStringLiteral("test-model");
        req.systemPrompt = QStringLiteral("sys");
        req.userPrompt = QStringLiteral("user");
        client.send(req);

        ASSERT_TRUE(server.waitUntil([&]() { return finishedCount == 1; }))
            << status.toStdString() << ": client never reported finished()";

        EXPECT_FALSE(captured.ok) << status.toStdString();
        EXPECT_TRUE(captured.error.contains(
            QStringLiteral("quota exceeded for this API key")))
            << status.toStdString()
            << ": expected the server's error message in `error`; got '"
            << captured.error.toStdString() << "' (ANTS-5007)";
    }
}

// INV-4 — the SSE line buffer is capped at the same bound: one line past it,
// with no newline and a server that never closes, ends truncated.
TEST(LlmClient, INV4_SseLineBufferCapped) {
    const QByteArray response =
        "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
        "Connection: close\r\n\r\n"
        "data: " + QByteArray(LlmClient::kMaxBytes + 4096, 'x');
    FakeHttpServer server(FakeHttpServer::Mode::RespondKeepOpen, response);
    ASSERT_TRUE(server.isListening());

    LlmClient client;
    LlmResult captured;
    int finishedCount = 0;
    QObject::connect(&client, &LlmClient::finished, &client,
                     [&](const LlmResult &r) { captured = r; ++finishedCount; });

    LlmRequest req;
    req.endpoint =
        QString("http://127.0.0.1:%1/v1/chat/completions").arg(server.port());
    req.model = QStringLiteral("test-model");
    req.systemPrompt = QStringLiteral("sys");
    req.userPrompt = QStringLiteral("user");
    client.send(req);

    ASSERT_TRUE(server.waitUntil([&]() { return finishedCount == 1; }, 15000))
        << "a line past the cap did not end the request";
    EXPECT_TRUE(captured.truncated);
}

// INV-20 (ANTS-5008, regression) — hitting kMaxBytes must
// end the request, not merely stop appending to the accumulated answer.
// The server here sends well over kMaxBytes of SSE content and then holds
// the connection open forever (RespondKeepOpen — no disconnect), so
// nothing but the client itself can end the transfer. Pre-fix, neither
// accumulateCapped nor drain()'s raw-buffer-overflow guard calls abort()
// on cap overflow, so the reply just keeps streaming; finished() only
// arrives if the server disconnects (it never does here) or the transfer
// timeout fires. req.timeoutMs is set far above the wait bound below so a
// pass cannot be the timeout quietly doing the job the cap should do.
TEST(LlmClient, ANTS5008_CapHitEndsRequestPromptly) {
    // 64 KiB of content per SSE line keeps the line count (and JSON-parse
    // cost) low while the aggregate comfortably exceeds kMaxBytes.
    constexpr int kChunkBytes = 64 * 1024;
    constexpr int kLineCount = 200;  // 200 * 64 KiB ~= 12.5 MiB > kMaxBytes (10 MiB)
    static_assert(qint64(kLineCount) * kChunkBytes > LlmClient::kMaxBytes,
                  "the SSE payload must exceed kMaxBytes for this test to "
                  "exercise the cap");
    const QByteArray chunk(kChunkBytes, 'x');

    QByteArray sseBody;
    sseBody.reserve(qsizetype(kLineCount) * (kChunkBytes + 64));
    for (int i = 0; i < kLineCount; ++i) {
        sseBody += "data: {\"choices\":[{\"delta\":{\"content\":\"" + chunk +
                   "\"}}]}\n";
    }

    const QByteArray response =
        "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n\r\n" + sseBody;

    FakeHttpServer server(FakeHttpServer::Mode::RespondKeepOpen, response);
    ASSERT_TRUE(server.isListening());

    LlmClient client;
    LlmResult captured;
    int finishedCount = 0;
    QObject::connect(&client, &LlmClient::finished, &client,
                     [&](const LlmResult &r) { captured = r; ++finishedCount; });

    LlmRequest req;
    req.endpoint =
        QString("http://127.0.0.1:%1/v1/chat/completions").arg(server.port());
    req.model = QStringLiteral("test-model");
    req.systemPrompt = QStringLiteral("sys");
    req.userPrompt = QStringLiteral("user");
    // Far above the wait bound below, so the transfer timeout cannot be
    // what ends the request in a passing run.
    req.timeoutMs = 120000;
    client.send(req);

    // Generous for a sanitizer build, and two orders of magnitude under
    // the transfer timeout above.
    ASSERT_TRUE(server.waitUntil([&]() { return finishedCount == 1; }, 15000))
        << "finished() never arrived after the accumulation cap was hit; "
           "the fake server is still holding the connection open (it never "
           "disconnects in RespondKeepOpen mode) — hitting kMaxBytes must "
           "end the request itself rather than rely on the server closing "
           "the connection or the transfer timeout firing (ANTS-5008)";

    EXPECT_TRUE(captured.ok) << captured.error.toStdString();
    EXPECT_TRUE(captured.truncated);
    // The download itself must stop, not just the reporting: the client
    // closes the connection the server is still holding open.
    EXPECT_TRUE(server.waitUntil([&]() { return server.peerClosed(); }))
        << "finished() arrived but the client left the connection open, so "
           "the download is still running (ANTS-5008)";
}

// ANTS-5105 — a 2xx reply that is neither SSE nor a known JSON shape fails
// with an unrecognised-response error instead of reporting ok with no text.
TEST(LlmClient, Ants5105UnrecognisedSuccessBodyFails) {
    const QByteArray response =
        "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n"
        "Connection: close\r\n\r\n<html>proxy login page</html>";
    FakeHttpServer server(FakeHttpServer::Mode::Respond, response);
    ASSERT_TRUE(server.isListening());

    LlmClient client;
    LlmResult captured;
    int finishedCount = 0;
    QObject::connect(&client, &LlmClient::finished, &client,
                     [&](const LlmResult &r) { captured = r; ++finishedCount; });

    LlmRequest req;
    req.endpoint =
        QString("http://127.0.0.1:%1/v1/chat/completions").arg(server.port());
    req.model = QStringLiteral("test-model");
    req.systemPrompt = QStringLiteral("sys");
    req.userPrompt = QStringLiteral("user");
    client.send(req);

    ASSERT_TRUE(server.waitUntil([&]() { return finishedCount == 1; }))
        << "client never reported finished()";
    EXPECT_FALSE(captured.ok)
        << "an unrecognised 200 body was reported as a successful empty answer";
    EXPECT_TRUE(captured.error.contains(QStringLiteral("unrecognised response")))
        << captured.error.toStdString();
}

// ANTS-5105 — a wall-clock deadline ends a reply that never finishes. The
// only bound was Qt's transfer timeout, which counts INACTIVITY, so a stream
// that keeps the connection alive never ended. Here the server sends one
// keep-alive and holds the connection; the inactivity timeout is 120 s, so
// only the 500 ms deadline can end it inside the wait.
TEST(LlmClient, Ants5105WallClockDeadlineEndsAStalledReply) {
    const QByteArray response =
        "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n\r\n: keep-alive\n\n";
    FakeHttpServer server(FakeHttpServer::Mode::RespondKeepOpen, response);
    ASSERT_TRUE(server.isListening());

    LlmClient client;
    LlmResult captured;
    int finishedCount = 0;
    QObject::connect(&client, &LlmClient::finished, &client,
                     [&](const LlmResult &r) { captured = r; ++finishedCount; });
    LlmRequest req;
    req.endpoint =
        QString("http://127.0.0.1:%1/v1/chat/completions").arg(server.port());
    req.model = QStringLiteral("test-model");
    req.userPrompt = QStringLiteral("user");
    req.timeoutMs  = 120000;
    req.deadlineMs = 500;
    client.send(req);

    ASSERT_TRUE(server.waitUntil([&]() { return finishedCount == 1; }, 5000))
        << "the deadline did not end a reply the server holds open";
    EXPECT_FALSE(captured.ok);
    EXPECT_TRUE(captured.error.contains(QStringLiteral("within")))
        << captured.error.toStdString();
}
