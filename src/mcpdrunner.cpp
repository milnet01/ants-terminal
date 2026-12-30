// ANTS-1108 — see mcpdrunner.h.

#include "mcpdrunner.h"

#include "processgroup.h"

#include <QJsonDocument>
#include <QProcess>
#include <QTimer>

#include <csignal>
#include <utility>

namespace {

constexpr int kStopGraceMs = 5000;   // ants-mcpd stops the check it is running first

QJsonObject failure(const QString &why) {
    return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), why}};
}

}  // namespace

McpdRunner::McpdRunner(const QString &mcpd, const QString &root, QObject *parent)
    : QObject(parent), m_mcpd(mcpd), m_root(root) {}

McpdRunner::~McpdRunner() {
    for (QProcess *p : findChildren<QProcess *>()) {
        p->disconnect(this);
        p->setParent(nullptr);
        connect(p, &QProcess::finished, p, &QObject::deleteLater);
    }
}

void McpdRunner::call(const QString &verb, QJsonObject args, Done done) {
    args.insert(QStringLiteral("caller_cwd"), m_root);
    auto *p = new QProcess(this);
    ProcessGroup::startsOwnGroup(*p);
    p->setWorkingDirectory(m_root);
    connect(p, &QProcess::finished, this, [p, done] {
        p->deleteLater();
        if (p->property("stopped").toBool()) {
            QJsonObject reply = failure(tr("Stopped."));
            reply.insert(QStringLiteral("stopped"), true);
            done(reply);
            return;
        }
        const QJsonObject reply = QJsonDocument::fromJson(p->readAllStandardOutput()).object();
        if (!reply.isEmpty()) {
            done(reply);
            return;
        }
        const QString said = QString::fromUtf8(p->readAllStandardError()).trimmed();
        done(failure(said.isEmpty() ? tr("The Ants MCP tools gave no answer.") : said));
    });
    connect(p, &QProcess::errorOccurred, this, [p, done](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;   // finished follows otherwise
        p->deleteLater();
        done(failure(tr("The Ants MCP tools did not start: %1").arg(p->errorString())));
    });
    // On stdin: other users can read a program's arguments.
    p->start(m_mcpd, {QStringLiteral("--call"), verb, QStringLiteral("-")});
    p->write(QJsonDocument(args).toJson(QJsonDocument::Compact));
    p->closeWriteChannel();
}

void McpdRunner::stop() {
    for (QProcess *p : findChildren<QProcess *>()) {
        if (p->state() == QProcess::NotRunning) continue;
        p->setProperty("stopped", true);
        ProcessGroup::signalGroup(*p, SIGTERM);
        QTimer::singleShot(kStopGraceMs, p, [p] { ProcessGroup::signalGroup(*p, SIGKILL); });
    }
}

QString McpdRunner::problem(const QJsonObject &reply) {
    if (reply.value(QStringLiteral("ok")).toBool()) return {};
    const QString why = reply.value(QStringLiteral("error")).toString();
    return why.isEmpty() ? tr("It did not work, and no reason was given.") : why;
}
