// Copyright (c) 2026 Anthony Schemel
// SPDX-License-Identifier: GPL-3.0-or-later

// LlmClient — reusable OpenAI-compatible streaming chat client, extracted
// from AiDialog (ANTS-1727). Qt6::Core + Qt6::Network only; no Qt Widgets
// include (INV-16 source-grep guards this). The request build, SSE drain,
// kMaxBytes caps, scheme allowlist, transfer timeout, and OWASP LLM06 secret
// scrub all live here so non-widget callers (LlmDispatcher, the review
// dialogs) can reach them.

#pragma once

#include <QByteArray>
#include <QNetworkAccessManager>
#include <QTimer>
#include <QObject>
#include <QString>
#include <QUrl>

class QNetworkReply;

struct LlmRequest {
    QString endpoint;        // http/https only (validated)
    QString apiKey;          // Bearer; may be empty (local Ollama/LM Studio)
    QString model;
    QString systemPrompt;
    QString userPrompt;
    int     maxTokens = 1024;
    int     timeoutMs = 30000;
    // ANTS-5105 — wall clock for the whole reply. timeoutMs is Qt's transfer
    // (inactivity) timeout, so a stream of keep-alives never ended. 0 = none.
    int     deadlineMs = 10 * 60 * 1000;
    bool    scrubSecrets = true;   // OWASP LLM06 — scrub before send
};

struct LlmResult {
    bool    ok = false;
    QString text;            // accumulated assistant content
    QString error;           // human-readable; empty on ok
    int     redactedCount = 0;
    bool    truncated = false;   // hit the LlmClient::kMaxBytes cap
    int     httpStatus = 0;
};

class LlmClient : public QObject {
    Q_OBJECT
public:
    explicit LlmClient(QObject *parent = nullptr);
    ~LlmClient() override;            // aborts in-flight reply

    void send(const LlmRequest &req); // single in-flight; aborts prior
    void abort();
    bool busy() const;

    // ---- Widget-free helpers, testable without a network round-trip ----

    // Accumulated-content + SSE-line-buffer cap. Bounds m_sseLineBuffer
    // (QByteArray) in exact bytes; accumulateCapped() tracks the accumulated
    // text in exact UTF-8 bytes too (ANTS-1846), so the answer is bounded to
    // kMaxBytes of decoded content regardless of codepoint width. A
    // memory-DoS bound on streamed responses, not a per-tick limit.
    static constexpr qint64 kMaxBytes = 10 * 1024 * 1024;

    // True iff `endpoint` parses with an http/https scheme. *schemeOut (when
    // non-null) receives the lowercased scheme whenever endpoint is non-empty,
    // true or false (callers print it on rejection).
    static bool isEndpointAllowed(const QString &endpoint, QString *schemeOut = nullptr);

    // True iff endpoint is plaintext http to a non-local host (caller
    // surfaces the "Bearer travels in cleartext" warning).
    static bool isPlaintextRemote(const QString &endpoint);

    // ANTS-1746 — SSRF guard, IP-LITERAL SHAPES ONLY. True iff the
    // endpoint's host is an IP literal in a private (RFC-1918 / CGNAT),
    // link-local (169.254/16 + fe80::/10 — the cloud-metadata range
    // 169.254.169.254 lives here), unique-local (fc00::/7), or 0.0.0.0/8
    // block. Loopback (127/8, ::1, "localhost") is allowed so a local dev
    // LLM server still works.
    //
    // ANTS-2109 H2 — scope honesty: a DNS *hostname* is NOT resolved here
    // and passes through, so http://internal.example.tld pointing at
    // 169.254.169.254 is NOT caught. We do not resolve because a sync lookup
    // would block the UI thread and an async one still leaves a DNS-rebinding
    // window (the resolved IP can differ from the IP Qt connects to). The
    // residual exposure is bounded: redirects are hard-refused (send() sets
    // ManualRedirectPolicy) so there is a single connection, and ai_endpoint
    // is the user's own 0600 config. Treat this as IP-literal defence — not a
    // guarantee against a hostile hostname.
    static bool isEndpointHostBlocked(const QString &endpoint);

    // ANTS-2121 — one egress-policy chokepoint shared by LlmClient::send and
    // the AuditDialog AI-triage POSTs (which build a raw QNetworkAccessManager
    // rather than routing through send). Returns an empty string when
    // `endpoint` passes every gate, else a human-readable rejection reason (the
    // caller prepends its own channel prefix). Runs, in order: the http/https
    // scheme allowlist, the URL-userinfo refusal (ANTS-2109 H1), the SSRF
    // host-block (ANTS-1746), and the cleartext-remote Bearer refusal
    // (ANTS-1826/2108, gated on a non-empty `apiKey`). Callers must ALSO set
    // QNetworkRequest::ManualRedirectPolicy on the reply (a request attribute,
    // not a validation) to close the redirect-into-metadata hole (ANTS-1798).
    static QString endpointEgressError(const QString &endpoint,
                                       const QString &apiKey);

    // `endpoint` with `/v1/chat/completions` appended when its path does not
    // already contain `chat/completions`, so a bare host works. Used by the
    // POSTs that build their own request: the AI triage and
    // indie_review_dispatch (ANTS-1352 INV-16). send() posts to `endpoint`
    // as given.
    static QUrl chatCompletionsUrl(const QString &endpoint);

    // ANTS-5010 — non-empty when a request to `endpoint` would carry its
    // prompt unencrypted: no API key, plain http, a non-loopback host, and
    // every endpointEgressError gate passed. The text names the host.
    // docs/specs/ANTS-5010-plaintext-prompt-warning.md § 2.1.
    static QString plaintextPromptWarning(const QString &endpoint,
                                          const QString &apiKey);

    // Parse one SSE "data:{…}" line → choices[0].delta.content. Empty for
    // "[DONE]", non-data lines, and non-content events.
    static QString sseContentDelta(const QString &dataLine);

    // Build the scrubbed OpenAI-compatible JSON request body. When
    // req.scrubSecrets, systemPrompt + userPrompt are run through
    // SecretRedact; *redactedCount (when non-null) receives the total.
    static QByteArray buildRequestBody(const LlmRequest &req,
                                       int *redactedCount = nullptr);

    // Append `delta` to `acc` (advancing the running UTF-8 byte total in
    // `accBytes`) unless the kMaxBytes byte cap is reached; on the first
    // overflow sets `truncated` and appends a one-time marker. Returns true
    // if `delta` was appended. ANTS-1846 — byte-accurate cap (each `delta` is
    // one SSE chunk, so the per-call toUtf8() is O(delta), not O(acc)).
    static bool accumulateCapped(QString &acc, qint64 &accBytes,
                                 bool &truncated, const QString &delta);

signals:
    void chunk(const QString &delta);        // streamed content
    void finished(const LlmResult &result);

private:
    void drain();
    bool consumeLines(int maxLines);  // true if a complete line remains buffered
    void onFinished();
    void emitDeferredError(const QString &error);

    QNetworkAccessManager m_net;
    QNetworkReply *m_reply = nullptr;
    // ANTS-2019 — bumped on every send(); a deferred-error callback captures
    // the value at schedule time and no-ops if a newer send() superseded it,
    // so a rapid re-send can't deliver a spurious finished(error) from the
    // previously rejected endpoint.
    quint64        m_sendGeneration = 0;
    QByteArray     m_sseLineBuffer;   // buffers incomplete SSE lines
    qsizetype      m_sseReadPos = 0;  // ANTS-7006 — first unparsed byte of m_sseLineBuffer
    QString        m_text;            // accumulated assistant content
    qint64         m_textBytes = 0;   // running UTF-8 byte total of m_text (ANTS-1846)
    bool           m_truncated = false;
    int            m_redactedCount = 0;
    // ANTS-5007 — the reply's raw bytes, kept until an SSE data line proves
    // it is a stream, so a plain-JSON answer or error body can still be read.
    QByteArray     m_rawBody;
    bool           m_sawSse = false;
    bool           m_stoppedAtCap = false;  // ANTS-5008 — drain() aborted at kMaxBytes
    // ANTS-5105 — the request's wall-clock deadline, and whether it fired.
    QTimer         m_deadline;
    int            m_deadlineMs = 0;
    bool           m_stoppedAtDeadline = false;
};
