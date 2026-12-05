#include "claudeupdatewrapper.h"

#include "hostexec.h"

#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QStandardPaths>

namespace ClaudeUpdateWrapper {

QString defaultDir() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) +
           QStringLiteral("/ants-terminal/claude-wrapper");
}

bool install(const QString &dir) {
    QFile builtIn(QStringLiteral(":/claude-wrapper/claude"));
    if (!builtIn.open(QIODevice::ReadOnly)) return false;
    const QByteArray script = builtIn.readAll();
    const QString path = dir + QStringLiteral("/claude");
    const auto mode0755 = QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                      QFileDevice::ExeOwner | QFileDevice::ReadGroup |
                      QFileDevice::ExeGroup | QFileDevice::ReadOther |
                      QFileDevice::ExeOther;
    QFile current(path);
    if (current.open(QIODevice::ReadOnly) && current.readAll() == script) {
        current.close();
        return current.permissions().testFlag(QFileDevice::ExeOwner) ||
               current.setPermissions(mode0755);
    }
    if (!QDir().mkpath(dir)) return false;
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly) || out.write(script) != script.size())
        return false;
    return out.commit() && QFile::setPermissions(path, mode0755);
}

void installForTabs() {
    // Unset first: a value inherited from an Ants this one was started in
    // must not reach the tabs when this one installs nothing.
    qunsetenv("ANTS_CLAUDE_WRAPPER_DIR");
    if (HostExec::inFlatpak()) return;
    const QString dir = defaultDir();
    if (install(dir)) qputenv("ANTS_CLAUDE_WRAPPER_DIR", QFile::encodeName(dir));
}

QList<QByteArray> tabEnv() {
    const QByteArray dir = qgetenv("ANTS_CLAUDE_WRAPPER_DIR");
    if (dir.isEmpty() || dir.contains(':')) return {};
    const QByteArray path = qgetenv("PATH");
    // The function falls back to the PATH claude if the wrapper is gone.
    return {
        "PATH=" + dir + (path.isEmpty() ? QByteArray() : ":" + path),
        QByteArrayLiteral(
            "BASH_FUNC_claude%%=() { if [ -x \"${ANTS_CLAUDE_WRAPPER_DIR:-}/claude\" ]; "
            "then \"$ANTS_CLAUDE_WRAPPER_DIR/claude\" \"$@\"; "
            "else command claude \"$@\"; fi\n}"),
    };
}

}  // namespace ClaudeUpdateWrapper
