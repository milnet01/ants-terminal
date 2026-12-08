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

// ANTS-7442 — an optional integer argument bounded to [lo, hi]. Absent sets
// *out to `def`; a non-integer or a value out of range refuses bad_args, as
// "<verb>: \"<key>\" must be <lo> to <hi>". Returns the refusal, else {}.
inline QJsonObject boundedInt(const QJsonObject &args, const QString &verb,
                              const QString &key, int def, int lo, int hi, int *out) {
    *out = def;
    if (!args.contains(key)) return {};
    *out = args.value(key).toInt(lo - 1);
    if (*out >= lo && *out <= hi) return {};
    return refusal(QStringLiteral("bad_args"),
                   QStringLiteral("%1: \"%2\" must be %3 to %4").arg(verb, key).arg(lo).arg(hi));
}

// ANTS-7415 — the refusal a roadmap writer-hold gives: code roadmap_busy and
// the retry hint every caller of it promises.
inline QJsonObject roadmapBusy(const QString &message) {
    QJsonObject e = refusal(QStringLiteral("roadmap_busy"), message);
    e[QStringLiteral("retry_after_ms")] = 250;
    return e;
}

}  // namespace mcp
