#include "ghcli.h"

#include "hostexec.h"

#include <QProcess>

namespace GhCli {

QProcessEnvironment environment() {
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("GH_PROMPT_DISABLED"), QStringLiteral("1"));
    env.insert(QStringLiteral("GH_NO_UPDATE_NOTIFIER"), QStringLiteral("1"));
    env.insert(QStringLiteral("NO_COLOR"), QStringLiteral("1"));
    return env;
}

QString errorTail(const Call &c) {
    constexpr int kTailChars = 2000;
    const QString s = QString::fromUtf8(c.err.isEmpty() ? c.out : c.err).trimmed();
    return s.right(kTailChars);
}

Call run(const QString &dir, const QStringList &args, int budgetMs) {
    Call c;
    QProcess p;
    p.setWorkingDirectory(dir);
    p.setProcessEnvironment(environment());
    HostExec::start(p, QStringLiteral("gh"), args);
    c.started = p.waitForStarted(kStartMs);
    if (!c.started) return c;
    if (!p.waitForFinished(budgetMs)) {
        c.timedOut = true;
        p.kill();
        p.waitForFinished(1000);
    }
    c.out = p.readAllStandardOutput();
    c.err = p.readAllStandardError();
    if (!c.timedOut && p.exitStatus() == QProcess::NormalExit) c.exitCode = p.exitCode();
    return c;
}

} // namespace GhCli
