// ANTS-7223 — see secretrequests.h.

#include "secretrequests.h"

#include "envsecret.h"
#include "mcprefusal.h"
#include "shellutils.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QStringList>
#include <QTimer>

#include <utility>

namespace {

constexpr int kMaxWindows = 3;
constexpr qsizetype kMaxReasonChars = 300;
constexpr qsizetype kMaxAnswerBytes = 16 * 1024;
constexpr int kLastSaveMs = 8000;   // within ants-mcpd's own deadline at exit

QJsonObject refusal(const char *code, const QString &message) {
    return mcp::refusal(QLatin1String(code), QStringLiteral("request_secret: ") + message);
}

QJsonObject noWindow(const QString &why) {
    QJsonObject r = refusal("prompt_unavailable", why);
    r.insert(QStringLiteral("hint"), QStringLiteral(
        "nothing was saved; ask the user to put the value in the file themselves, "
        "and not to paste it into the chat"));
    return r;
}

// The refusal for a request no window can be opened for, or {}.
QJsonObject badRequest(const QString &root, const QString &name, const QString &file,
                       const QString &reason, EnvSecret::Place *at) {
    if (!EnvSecret::nameOk(name))
        return refusal("bad_args", QStringLiteral(
            "\"name\" must be a variable name: letters, digits and _, not starting with a digit"));
    if (reason.isEmpty() || reason.size() > kMaxReasonChars)
        return refusal("bad_args", QStringLiteral(
            "\"reason\" must say in 1 to %1 characters what the value is for").arg(kMaxReasonChars));
    if (!EnvSecret::fileNameOk(file))
        return refusal("bad_args", QStringLiteral(
            "\"file\" must be named .env or .env.<name>, and be no example or template"));
    *at = EnvSecret::locate(root, file);
    if (!at->code.isEmpty()) return mcp::refusal(at->code, at->error);
    return {};
}

// What the program answered, as this verb's reply. Only the keys it may send
// are read, so nothing else it wrote can reach Claude.
QJsonObject replyFor(const QByteArray &line, const QJsonObject &about) {
    const QJsonObject said = QJsonDocument::fromJson(line).object();
    const QString status = said.value(QStringLiteral("status")).toString();
    QJsonObject r = about;
    r.insert(QStringLiteral("status"), status);
    if (status == QLatin1String("saved")) {
        for (const char *key : {"replaced", "gitignore_added"})
            r.insert(QLatin1String(key), said.value(QLatin1String(key)).toBool());
        r.insert(QStringLiteral("hint"), QStringLiteral(
            "load it in the command that needs it, from the project's folder: set -a; . %1; set +a. "
            "Do not print the file or the value")
            .arg(shellQuote(QStringLiteral("./") + about.value(QStringLiteral("file")).toString())));
        return r;
    }
    if (status == QLatin1String("declined")) {
        if (const QString code = said.value(QStringLiteral("last_error")).toString(); !code.isEmpty())
            r.insert(QStringLiteral("last_error"), code);
        if (said.value(QStringLiteral("gitignore_added")).toBool())
            r.insert(QStringLiteral("gitignore_added"), true);
        r.insert(QStringLiteral("hint"), QStringLiteral(
            "the user closed the window; talk to them before asking again"));
        return r;
    }
    static const QStringList codes{
        QStringLiteral("bad_args"),     QStringLiteral("bad_path"),   QStringLiteral("file_tracked"),
        QStringLiteral("file_unusable"), QStringLiteral("git_failed")};
    const QString code = said.value(QStringLiteral("code")).toString();
    if (codes.contains(code))
        return mcp::refusal(code, QStringLiteral("request_secret: ")
                                      + said.value(QStringLiteral("error")).toString());
    return noWindow(QStringLiteral("the window's program gave no answer"));
}

}  // namespace

QString SecretRequests::installedProgram() {
    return QCoreApplication::applicationDirPath() + QStringLiteral("/ants-secret-box");
}

SecretRequests::SecretRequests(QString program, QObject *parent)
    : QObject(parent), m_program(std::move(program)) {}

SecretRequests::~SecretRequests() {
    // ~QProcess kills, and a program killed in mid-save leaves the value in a
    // temporary file. The end of its input ends it, once that save is done.
    const QList<QProcess *> programs = findChildren<QProcess *>();
    for (QProcess *program : programs) {
        program->disconnect(this);
        program->closeWriteChannel();
    }
    QDeadlineTimer patience(kLastSaveMs);
    for (QProcess *program : programs) program->waitForFinished(int(patience.remainingTime()));
}

void SecretRequests::ask(const QString &root, const QJsonObject &args, const Reply &reply) {
    const QString top = QFileInfo(root).canonicalFilePath();
    const QString name = args.value(QStringLiteral("name")).toString();
    const QString reason = EnvSecret::oneLine(args.value(QStringLiteral("reason")).toString());
    const QJsonValue given = args.value(QStringLiteral("file"));
    const QString file = given.isUndefined() ? QStringLiteral(".env") : given.toString();
    EnvSecret::Place at;
    if (const QJsonObject bad = badRequest(top, name, file, reason, &at); !bad.isEmpty()) {
        reply(bad);
        return;
    }
    const QString key = QStringList{top, at.rel, name}.join(QLatin1Char('\n'));
    const Kept kept = m_kept.take(key);
    if (kept.untilMs > QDateTime::currentMSecsSinceEpoch()) {
        reply(kept.answer);
        return;
    }
    if (!m_windows.contains(key)) {
        if (m_windows.size() >= kMaxWindows) {
            reply(refusal("too_many_open", QStringLiteral(
                "%1 windows already wait for the user").arg(kMaxWindows)));
            return;
        }
        open(key, top, reason, {{QStringLiteral("ok"), true}, {QStringLiteral("name"), name},
                                {QStringLiteral("file"), at.rel}});
    }
    wait(key, reply);
}

void SecretRequests::open(const QString &key, const QString &root, const QString &reason,
                          const QJsonObject &about) {
    auto *process = new QProcess(this);
    m_windows.insert(key, Window{about, process, {}, {}});
    connect(process, &QProcess::readyReadStandardOutput, this, [this, key] { read(key); });
    connect(process, &QProcess::finished, this, [this, key] {
        finish(key, noWindow(QStringLiteral("the window's program ended without an answer")));
    });
    connect(process, &QProcess::errorOccurred, this, [this, key](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            finish(key, noWindow(QStringLiteral("the window's program did not start")));
    });
    process->setStandardErrorFile(QProcess::nullDevice());
    // A missing program is reported from inside start(), before the call that
    // asked is waiting, so the start comes after it.
    QTimer::singleShot(0, process, [this, key, process, root, reason, about] {
        if (m_windows.value(key).process != process) return;   // closed meanwhile
        process->start(m_program, QStringList());
        const QJsonObject request{{QStringLiteral("root"), root},
                                  {QStringLiteral("name"), about.value(QStringLiteral("name"))},
                                  {QStringLiteral("file"), about.value(QStringLiteral("file"))},
                                  {QStringLiteral("reason"), reason}};
        process->write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    });
}

void SecretRequests::wait(const QString &key, const Reply &reply) {
    auto *patience = new QTimer(this);
    patience->setSingleShot(true);
    connect(patience, &QTimer::timeout, this, [this, key, patience] {
        patience->deleteLater();
        const auto w = m_windows.find(key);
        if (w == m_windows.end()) return;
        for (qsizetype i = 0; i < w->calls.size(); ++i) {
            if (w->calls.at(i).patience != patience) continue;
            const Reply waiting = w->calls.takeAt(i).reply;
            QJsonObject r = w->about;
            r.insert(QStringLiteral("status"), QStringLiteral("waiting"));
            r.insert(QStringLiteral("hint"), QStringLiteral(
                "the window is still open; go on with other work, or make the same call "
                "again to wait for the answer"));
            waiting(r);
            return;
        }
    });
    patience->start(m_waitMs);
    m_windows[key].calls.append({reply, patience});
}

void SecretRequests::read(const QString &key) {
    const auto w = m_windows.find(key);
    if (w == m_windows.end()) return;
    w->output += w->process->readAllStandardOutput();
    const qsizetype end = w->output.indexOf('\n');
    if (end >= 0) finish(key, replyFor(w->output.left(end), w->about));
    else if (w->output.size() > kMaxAnswerBytes) finish(key, replyFor({}, w->about));
}

void SecretRequests::finish(const QString &key, const QJsonObject &answer) {
    const auto it = m_windows.find(key);
    if (it == m_windows.end()) return;
    const Window w = *it;
    m_windows.erase(it);   // first: a reply can lead to the next call
    w.process->disconnect(this);
    // End of input closes a window that is still there.
    w.process->closeWriteChannel();
    if (w.process->state() == QProcess::NotRunning) w.process->deleteLater();
    else connect(w.process, &QProcess::finished, w.process, &QObject::deleteLater);
    bool delivered = false;
    const bool cancelled = !w.calls.isEmpty();   // while none of them takes it
    for (const Call &call : w.calls) {
        call.patience->stop();
        call.patience->deleteLater();
        if (call.reply(answer)) delivered = true;
    }
    // After a cancelled call only a saved value is news: the user who cancelled
    // and closed the window can still ask Claude to try again.
    if (delivered || (cancelled && answer.value(QStringLiteral("status")) != QLatin1String("saved")))
        return;
    QJsonObject late = answer;
    late.insert(QStringLiteral("note"), QStringLiteral(
        "the user answered this before the present call; to ask again, make the same call again"));
    m_kept.insert(key, {late, QDateTime::currentMSecsSinceEpoch() + m_keepMs});
}

void SecretRequests::closeAll() {
    const QStringList keys = m_windows.keys();
    for (const QString &key : keys)
        finish(key, noWindow(QStringLiteral("the session closed the window")));
}
