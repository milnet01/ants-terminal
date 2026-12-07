#pragma once

// ANTS-2216 — the MCP refusal envelope, {ok:false, code, error}, in one
// place. The error codes themselves: docs/standards/mcp-error-codes.md.

#include <QJsonObject>
#include <QString>

namespace mcp {

inline QJsonObject refusal(const QString &code, const QString &message) {
    return QJsonObject{{QStringLiteral("ok"), false},
                       {QStringLiteral("code"), code},
                       {QStringLiteral("error"), message}};
}

// ANTS-7415 — the refusal a roadmap writer-hold gives: code roadmap_busy and
// the retry hint every caller of it promises.
inline QJsonObject roadmapBusy(const QString &message) {
    QJsonObject e = refusal(QStringLiteral("roadmap_busy"), message);
    e[QStringLiteral("retry_after_ms")] = 250;
    return e;
}

}  // namespace mcp
