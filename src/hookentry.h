// One Claude Code hook entry: the {"type":"command", "command":..., "timeout":N}
// object that sits inside a settings.json hooks[] array. Header-only so the
// installers in claudesetup.cpp and mcporientation.cpp, which link separately,
// share one builder.
#pragma once

#include <QJsonObject>
#include <QString>

namespace ants {

// A timeout of 0 or less leaves the key out, so Claude Code applies its own
// default (60 s).
inline QJsonObject commandHook(const QString &command, int timeoutSec) {
    QJsonObject hook{{QStringLiteral("type"), QStringLiteral("command")},
                     {QStringLiteral("command"), command}};
    if (timeoutSec > 0) hook[QStringLiteral("timeout")] = timeoutSec;
    return hook;
}

}  // namespace ants
