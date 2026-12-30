#include "claudeupdatewrapper.h"

#include "hostexec.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QStandardPaths>

namespace ClaudeUpdateWrapper {

namespace {

// Copies the built-in file to path, unless an identical copy with these
// permissions is there. Creates its folder. Replaced in one step.
bool copyOut(const QString &builtInPath, const QString &path, QFileDevice::Permissions mode) {
    QFile builtIn(builtInPath);
    if (!builtIn.open(QIODevice::ReadOnly)) return false;
    const QByteArray text = builtIn.readAll();
    QFile current(path);
    if (current.open(QIODevice::ReadOnly) && current.readAll() == text) {
        current.close();
        return current.permissions().testFlag(QFileDevice::ExeOwner)
                   == mode.testFlag(QFileDevice::ExeOwner) ||
               current.setPermissions(mode);
    }
    if (!QDir().mkpath(QFileInfo(path).path())) return false;
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly) || out.write(text) != text.size()) return false;
    return out.commit() && QFile::setPermissions(path, mode);
}

constexpr QFileDevice::Permissions kReadable = QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                               QFileDevice::ReadGroup | QFileDevice::ReadOther;
constexpr QFileDevice::Permissions kExecutable =
    kReadable | QFileDevice::ExeOwner | QFileDevice::ExeGroup | QFileDevice::ExeOther;

}  // namespace

QString defaultDir() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) +
           QStringLiteral("/ants-terminal/claude-wrapper");
}

bool install(const QString &dir) {
    return copyOut(QStringLiteral(":/claude-wrapper/claude"), dir + QStringLiteral("/claude"),
                   kExecutable);
}

bool installMod(const QString &dir) {
    const QString root = QStringLiteral(":/claude-mod/");
    const QString last = QStringLiteral("hooks/hooks.json");
    // Hidden: .claude-plugin.
    for (QDirIterator it(root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories); it.hasNext();) {
        const QString rel = it.next().mid(root.size());
        if (rel != last && !copyOut(root + rel, dir + QLatin1Char('/') + rel, kReadable)) return false;
    }
    return copyOut(root + last, dir + QLatin1Char('/') + last, kReadable);
}

void installForTabs() {
    // Unset first: a value inherited from an Ants this one was started in
    // must not reach the tabs when this one installs nothing.
    qunsetenv("ANTS_CLAUDE_WRAPPER_DIR");
    if (HostExec::inFlatpak()) return;
    const QString dir = defaultDir();
    // Without the add-on sessions still start; they just hide no secrets.
    if (!installMod(QFileInfo(dir).path() + QStringLiteral("/claude-mod")))
        qWarning("ClaudeUpdateWrapper: could not install the Claude Code add-on; "
                 "new sessions may not hide secrets from Claude");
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
