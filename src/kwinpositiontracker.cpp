// renamed from XcbPositionTracker (ANTS-1045) — KWin-D-Bus, not XCB.

#include "kwinpositiontracker.h"

#include <QApplication>
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryFile>

#include <atomic>
#include <type_traits>

KWinPositionTracker::KWinPositionTracker(QWidget *trackedWindow)
    : m_window(trackedWindow) {
}

namespace {
// The window lookup shared by both scripts: find this process's window, then
// run `assignGeometry` (JS that sets c.frameGeometry) on it. `assignGeometry`
// must hold only integers formatted by the caller or fixed text (ANTS-1768).
QString kwinOwnWindowScript(qint64 pid, const QString &assignGeometry) {
    return QString(
        "var clients = workspace.windowList();\n"
        "for (var i = 0; i < clients.length; i++) {\n"
        "    var c = clients[i];\n"
        "    if (c.pid === %1) {\n"
        "%2"
        "        break;\n"
        "    }\n"
        "}\n"
    ).arg(pid).arg(assignGeometry);
}
}  // namespace

QString kwinMoveScript(qint64 pid, int x, int y) {
    // ANTS-1768 — this script is built by interpolating values straight
    // into KWin JS with no escaping, so EVERY interpolated value MUST be
    // integral. A string field added here would be a compositor-script
    // injection (RCE-adjacent). Enforce integral-only at compile time so
    // a future maintainer can't quietly add a string arg.
    static_assert(std::is_integral_v<decltype(pid)> &&
                  std::is_integral_v<decltype(x)> &&
                  std::is_integral_v<decltype(y)>,
                  "KWin JS interpolation must stay integral-only (ANTS-1768)");
    return kwinOwnWindowScript(pid, QString(
        "        c.frameGeometry = {\n"
        "            x: %1,\n"
        "            y: %2,\n"
        "            width: c.frameGeometry.width,\n"
        "            height: c.frameGeometry.height\n"
        "        };\n"
    ).arg(x).arg(y));
}

QString kwinCenterScript(qint64 pid) {
    // ANTS-1768 — the same unescaped interpolation as kwinMoveScript.
    static_assert(std::is_integral_v<decltype(pid)>,
                  "KWin JS interpolation must stay integral-only (ANTS-1768)");
    return kwinOwnWindowScript(pid, QStringLiteral(
        "        var area = workspace.clientArea(workspace.PlacementArea, c);\n"
        "        c.frameGeometry = {\n"
        "            x: area.x + Math.round((area.width - c.frameGeometry.width) / 2),\n"
        "            y: area.y + Math.round((area.height - c.frameGeometry.height) / 2),\n"
        "            width: c.frameGeometry.width,\n"
        "            height: c.frameGeometry.height\n"
        "        };\n"));
}

QString kwinScriptName(const QString &tag) {
    static std::atomic<quint64> serial{0};
    return QStringLiteral("ants_terminal_%1_%2_%3")
        .arg(tag)
        .arg(QCoreApplication::applicationPid())
        .arg(++serial);
}

void runKWinScript(QObject *owner, const QString &kwinJs, const QString &tag) {
    // ANTS-1045 INV-4: bail before any temp-file write when KWin
    // isn't the active compositor. The KWin-script + dbus-send chain
    // only works under KDE Plasma; on GNOME/Mutter, Sway, Hyprland,
    // etc. the dbus call goes nowhere and the temp file used to leak.
    if (!kwinPresent()) return;

    // ANTS-1045 INV-5 / INV-5b: scope-guarded temp-file cleanup,
    // declared BEFORE the QTemporaryFile open so a buried-guard
    // regression can't bypass it (line-ordering check). The guard
    // runs QFile::remove(scriptPath) on every exit path that
    // doesn't make it to the dismiss() below; the dbus-send chain
    // owns cleanup once async dispatch starts.
    QString scriptPath;
    auto cleanup = qScopeGuard([&]{
        if (!scriptPath.isEmpty()) QFile::remove(scriptPath);
    });

    // Unpredictable tempfile name via QTemporaryFile so two Ants
    // instances can't stomp each other's KWin-script load and a
    // same-UID attacker can't pre-create a symlink at the predictable
    // path. `setAutoRemove(false)` because the async dbus-send chain
    // reads the file after this function returns; the QScopeGuard
    // above handles the remove on synchronous-failure paths instead.
    // 0.7.12 /indie-review TOCTOU fix preserved (INV-6).
    {
        QTemporaryFile f(QDir::tempPath() +
                         QStringLiteral("/kwin_%1_ants_XXXXXX.js").arg(tag));
        f.setAutoRemove(false);
        if (!f.open()) return;
        f.write(kwinJs.toUtf8());
        scriptPath = f.fileName();
    }

    // RC-52 (audit 2026-09-26) — the KWin script name is per process and
    // per call, as the temp file is: under a shared name, another run's
    // unloadScript could drop this script mid-flight.
    const QString scriptNameArg = QStringLiteral("string:") + kwinScriptName(tag);
    const auto unload = [scriptPath, scriptNameArg]() {
        QProcess::startDetached("dbus-send", {
            "--session", "--dest=org.kde.KWin", "--print-reply",
            "/Scripting", "org.kde.kwin.Scripting.unloadScript",
            scriptNameArg
        });
        QFile::remove(scriptPath);
    };

    auto *proc = new QProcess(owner);
    proc->start("dbus-send", {
        "--session", "--dest=org.kde.KWin", "--print-reply",
        "/Scripting", "org.kde.kwin.Scripting.loadScript",
        QString("string:%1").arg(scriptPath),
        scriptNameArg
    });
    QObject::connect(proc, &QProcess::finished, owner,
                     [proc, scriptPath, unload](int exitCode,
                                                QProcess::ExitStatus status) {
        proc->deleteLater();
        if (status != QProcess::NormalExit || exitCode != 0) {
            // First dbus-send failed (KWin service not responding,
            // bus unreachable, etc.). Remove the temp file
            // explicitly — the success-chain below won't fire.
            QFile::remove(scriptPath);
            return;
        }
        auto *proc2 = new QProcess(proc->parent());
        // ANTS-5081 — a second stage that fails to start never emits
        // finished: unload the script and remove the file here instead.
        QObject::connect(proc2, &QProcess::errorOccurred, proc2,
                         [proc2, unload](QProcess::ProcessError error) {
            if (error != QProcess::FailedToStart) return;
            proc2->deleteLater();
            unload();
        });
        proc2->start("dbus-send", {
            "--session", "--dest=org.kde.KWin", "--print-reply",
            "/Scripting", "org.kde.kwin.Scripting.start"
        });
        QObject::connect(proc2, &QProcess::finished, proc2, [proc2, unload]() {
            proc2->deleteLater();
            unload();
        });
    });
    QObject::connect(proc, &QProcess::errorOccurred, owner,
                     [proc, scriptPath](QProcess::ProcessError error) {
        // dbus-send failed to even start (PATH empty, binary
        // missing, etc.) — the `finished` signal won't fire, so
        // remove explicitly here. ANTS-5081: and free the QProcess,
        // which nothing else would.
        if (error == QProcess::FailedToStart) proc->deleteLater();
        QFile::remove(scriptPath);
    });

    // The async chain owns cleanup from here. Dismiss the guard so
    // the synchronous fallthrough doesn't double-remove a file the
    // dbus-send chain might still legitimately be reading.
    cleanup.dismiss();
}

void KWinPositionTracker::setPosition(int x, int y) {
    m_pos = QPoint(x, y);
    runKWinScript(m_window,
                  kwinMoveScript(QApplication::applicationPid(), x, y),
                  QStringLiteral("pos"));
}
