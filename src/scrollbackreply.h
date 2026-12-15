#pragma once

// ANTS-7332 — get_scrollback's reply, built from text already read off the
// tab. It reads no tab state, so the provider may run it on the MCP dispatch
// worker. Contracts: tests/features/mcp_get_scrollback_cap/spec.md and
// tests/features/mcp_secret_redaction/spec.md.

#include "remotecontrol.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QtGlobal>

#include <exception>

namespace scrollbackreply {

struct Read {
    QString text;                          // the tab's last req.lines lines
    RemoteControl::ScrollbackRequest req;  // the lines read, and the lines cut
    int  requested = 0;                    // plain reply only: the caller's `lines`
    bool redact = true;                    // claude.mcp_redact_secrets
    bool envelope = false;                 // since_cursor mode (ANTS-1500)
    QJsonObject env;                       // envelope only: its fields read from the tab
};

inline QString build(const Read &r) {
    // ANTS-5169 — secrets are redacted before the trim, so the
    // byte cap bounds what is sent.
    const auto clean = RemoteControl::redactForClaude(r.text, r.redact);
    const auto trim = RemoteControl::trimScrollbackForGetText(
        clean.text, RemoteControl::kGetTextDefaultBytesCap);
    if (!r.envelope) {
        QString head;
        if (clean.redacted > 0)
            head = QStringLiteral("<redacted %1 secrets>\n").arg(clean.redacted);
        // ANTS-5184 — instruction-like text in what was read.
        if (!clean.injection.isEmpty())
            head += QStringLiteral("<possible prompt injection: %1>\n")
                        .arg(clean.injection.join(QStringLiteral(", ")));
        if (r.req.linesCapped > 0)
            head += QStringLiteral("<capped at %1 of %2 requested lines>\n")
                        .arg(r.req.lines).arg(r.requested);
        return head + trim.text;
    }
    // The since_cursor reply reports a cut through truncated /
    // lines_dropped / bytes_dropped, never with the cap line: its
    // requested count is one the caller never sent.
    QJsonObject env = r.env;
    env[QStringLiteral("content")] = trim.text;
    if (clean.redacted > 0)
        env[QStringLiteral("redacted")] = clean.redacted;
    RemoteControl::addInjectionWarning(env, clean.injection);
    const bool truncated = r.req.linesCapped > 0 || trim.truncated;
    env[QStringLiteral("truncated")] = truncated;
    if (truncated) {
        env[QStringLiteral("lines_dropped")] =
            static_cast<qint64>(r.req.linesCapped) + trim.linesDropped;
        env[QStringLiteral("bytes_dropped")] = trim.bytesDropped;
    }
    return QString::fromUtf8(QJsonDocument(env).toJson(QJsonDocument::Compact));
}

// build() for a worker job, which runs outside the registration's exception
// guard; a throw escaping a worker job ends the process (ANTS-6626). The
// refusal is the one that guard sends.
inline QString buildOnWorker(const Read &r) {
    QString what;
    try {
        return build(r);
    } catch (const std::exception &e) {
        what = QString::fromUtf8(e.what());
    } catch (...) {
        what = QStringLiteral("unknown exception");
    }
    qWarning("MCP verb get_scrollback threw: %s", qUtf8Printable(what));
    QJsonObject env;
    env[QStringLiteral("ok")]    = false;
    env[QStringLiteral("code")]  = QStringLiteral("handler_failed");
    env[QStringLiteral("error")] =
        QStringLiteral("get_scrollback: internal error (%1)").arg(what);
    return QString::fromUtf8(QJsonDocument(env).toJson(QJsonDocument::Compact));
}

}  // namespace scrollbackreply
