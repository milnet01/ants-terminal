// ANTS-5527 — run a tool on the host when ants-mcpd is inside a Flatpak.
//
// The KDE runtime carries no rg, git or ctest, so a verb that runs one
// inside the sandbox fails. flatpak-spawn --host runs it on the host
// instead, the same route ptyhandler.cpp takes for the user's shell.
// Outside a Flatpak the launch is unchanged.
//
// Contract: tests/features/flatpak_host_tools/spec.md.

#ifndef ANTS_HOSTEXEC_H
#define ANTS_HOSTEXEC_H

#include <QByteArray>
#include <QFile>
#include <QProcess>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

namespace HostExec {

struct Launch {
    QString     program;
    QStringList args;
};

// Pure: the launch for `program args` run in `dir` with `env`. `env` empty
// means the caller set no environment. `base` is the environment the
// variables are compared against (the process's own).
inline Launch wrap(const QString &program, const QStringList &args,
                   const QString &dir, const QProcessEnvironment &env,
                   bool sandboxed,
                   const QProcessEnvironment &base =
                       QProcessEnvironment::systemEnvironment()) {
    if (!sandboxed) return {program, args};
    // --watch-bus: the host process dies with us, even on SIGKILL, which
    // flatpak-spawn cannot forward.
    QStringList out{QStringLiteral("--host"), QStringLiteral("--watch-bus")};
    if (!dir.isEmpty()) out << QStringLiteral("--directory=") + dir;
    // flatpak-spawn --host does not pass our environment, so forward what
    // the caller changed (GIT_OPTIONAL_LOCKS, say). The rest is the host's.
    for (const QString &key : env.keys()) {
        const QString value = env.value(key);
        if (!base.contains(key) || base.value(key) != value)
            out << QStringLiteral("--env=%1=%2").arg(key, value);
    }
    out << QStringLiteral("--") << program << args;
    return {QStringLiteral("flatpak-spawn"), out};
}

// The same two signals Pty::start tests in ptyhandler.cpp, whose form
// flatpak_host_shell INV-1 pins. Keep the two in step.
inline bool inFlatpak() {
    static const bool sandboxed =
        qEnvironmentVariableIsSet("FLATPAK_ID") ||
        QFile::exists(QStringLiteral("/.flatpak-info"));
    return sandboxed;
}

// ANTS-7028 — true when flatpak-spawn ran but the host could not start the
// program, as on a host with no git. flatpak-spawn then exits 1 and prints
// "Portal call failed: " then the session helper's "Failed to start
// command: ...". Exit 127 cannot arise: the host execs the program directly.
inline bool hostStartFailed(bool sandboxed, int exitCode,
                            const QByteArray &stderrBytes) {
    return sandboxed && exitCode == 1
        && stderrBytes.startsWith("Portal call failed: ")
        && stderrBytes.contains("Failed to start command");
}

// QProcess::start(program, args), on the host when inside a Flatpak. Set
// the working directory and environment on `p` first.
inline void start(QProcess &p, const QString &program,
                  const QStringList &args) {
    const Launch l = wrap(program, args, p.workingDirectory(),
                          p.processEnvironment(), inFlatpak());
    p.start(l.program, l.args);
}

// The same for a process whose program and arguments are already set
// (setProgram / setArguments), started later than it was built.
inline void start(QProcess &p) {
    start(p, p.program(), p.arguments());
}

}  // namespace HostExec

#endif
