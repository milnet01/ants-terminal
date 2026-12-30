// For a test that opens a real window: the process's own folders inside one
// temporary folder, and no way to the desktop or the network.
#pragma once

#include "xdg_guard.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>

#include <functional>
#include <utility>

namespace ants_test {

struct WindowSandbox {
    QTemporaryDir tmp;
    XdgGuard guard;

    // False when a folder could not be made; the caller must stop then.
    bool init() {
        for (const auto &[name, folder] : {std::pair{"HOME", "home"}, {"XDG_CONFIG_HOME", "config"},
                                           {"XDG_DATA_HOME", "data"}, {"XDG_STATE_HOME", "state"},
                                           {"XDG_CACHE_HOME", "cache"}, {"XDG_RUNTIME_DIR", "run"}}) {
            const QString path = tmp.filePath(QLatin1String(folder));
            if (!QDir().mkpath(path)
                || !QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner))
                return false;
            guard.setEnv(name, path.toUtf8());
        }
        // A shown window asks KWin to place it, and a notice goes to the desktop.
        guard.setEnv("DBUS_SESSION_BUS_ADDRESS", "unix:path=" + tmp.filePath(QStringLiteral("no-bus")).toUtf8());
        // A window checks GitHub for an update five seconds after it opens.
        const QString config = tmp.filePath(QStringLiteral("config/ants-terminal"));
        QFile f(config + QStringLiteral("/config.json"));
        return QDir().mkpath(config) && f.open(QIODevice::WriteOnly)
            && f.setPermissions(QFile::ReadOwner | QFile::WriteOwner)
            && f.write("{\"update.check_on_startup\": false}") > 0;
    }
};

// Runs the event loop until `done` holds; false after ten seconds.
inline bool waitUntil(const std::function<bool()> &done) {
    QElapsedTimer t;
    t.start();
    while (!done()) {
        if (t.elapsed() > 10000) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    return true;
}

}  // namespace ants_test
