#include "claudeplugincli.h"

#include "claudesetup.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTimer>

namespace ants::claude_plugin {

namespace {
// A marketplace add clones from GitHub, so a step may take a while.
constexpr int kStepTimeoutMs = 180 * 1000;
}  // namespace

void run(QObject *owner, const QStringList &args, const Done &done,
         const QString &workingDir) {
    const QString claude = claude_setup::claudeProgram();
    if (claude.isEmpty()) {
        done(-1, {}, QByteArrayLiteral("Claude Code is not installed"));
        return;
    }
    auto *proc = new QProcess(owner);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    for (const char *name : {"ANTHROPIC_API_KEY", "ANTHROPIC_AUTH_TOKEN",
                             "CLAUDE_CODE_USE_BEDROCK", "CLAUDE_CODE_USE_VERTEX"})
        env.remove(QString::fromLatin1(name));
    proc->setProcessEnvironment(env);
    proc->setStandardInputFile(QProcess::nullDevice());
    proc->setWorkingDirectory(workingDir);
    auto *timer = new QTimer(proc);
    timer->setSingleShot(true);
    QObject::connect(timer, &QTimer::timeout, proc, [proc] {
        proc->setProperty("timedOut", true);
        proc->kill();
    });
    QObject::connect(proc, &QProcess::finished, owner,
                     [proc, done](int code, QProcess::ExitStatus status) {
                         const QByteArray out = proc->readAllStandardOutput();
                         const QByteArray err = proc->property("timedOut").toBool()
                             ? QByteArrayLiteral("timed out after 180 s")
                             : proc->readAllStandardError();
                         proc->deleteLater();
                         done(status == QProcess::NormalExit ? code : -1, out, err);
                     });
    QObject::connect(proc, &QProcess::errorOccurred, owner,
                     [proc, done](QProcess::ProcessError e) {
                         if (e != QProcess::FailedToStart) return;  // finished follows the rest
                         proc->deleteLater();
                         done(-1, {}, QByteArrayLiteral("claude could not be started"));
                     });
    proc->start(claude, args);
    timer->start(kStepTimeoutMs);
}

Listed pluginIn(const QByteArray &json, const QString &id, const QString &scope) {
    Listed out;
    for (const QJsonValue &v : QJsonDocument::fromJson(json).array()) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("id")).toString() != id) continue;
        if (!scope.isEmpty() &&
            o.value(QStringLiteral("scope")).toString(QStringLiteral("user")) != scope)
            continue;
        out.found = true;
        out.enabled = out.enabled || o.value(QStringLiteral("enabled")).toBool();
    }
    return out;
}

QList<Install> pluginInstalls(const QByteArray &json, const QString &id) {
    QList<Install> out;
    for (const QJsonValue &v : QJsonDocument::fromJson(json).array()) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("id")).toString() != id) continue;
        out.append({o.value(QStringLiteral("scope")).toString(QStringLiteral("user")),
                    o.value(QStringLiteral("projectPath")).toString()});
    }
    return out;
}

bool marketplaceIn(const QByteArray &json, const QString &name) {
    for (const QJsonValue &v : QJsonDocument::fromJson(json).array())
        if (v.toObject().value(QStringLiteral("name")).toString() == name) return true;
    return false;
}

QString marketplaceLocation(const QByteArray &json, const QString &name) {
    for (const QJsonValue &v : QJsonDocument::fromJson(json).array()) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("name")).toString() == name)
            return o.value(QStringLiteral("installLocation")).toString();
    }
    return {};
}

QString lastLine(const QByteArray &err, const QByteArray &out) {
    for (const QByteArray &text : {err, out}) {
        const QList<QByteArray> lines = text.trimmed().split('\n');
        if (!lines.isEmpty() && !lines.last().trimmed().isEmpty())
            return QString::fromUtf8(lines.last().trimmed());
    }
    return QStringLiteral("no output");
}

QString reloadNote() {
    return QStringLiteral("Running Claude sessions change after /reload-plugins or a restart.");
}

}  // namespace ants::claude_plugin
