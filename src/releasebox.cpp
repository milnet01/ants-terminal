// ANTS-1108 — see releasebox.h.

#include "releasebox.h"

#include "futurecallback.h"
#include "gitwrap.h"
#include "hostexec.h"
#include "processgroup.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QTimer>
#include <QVBoxLayout>

#include <csignal>
#include <optional>

namespace {

constexpr int kStopGraceMs = 2000;
constexpr int kOutputLines = 5000;
constexpr int kGitBudgetMs = 20'000;
constexpr int kMaxDiffBytes = 256 * 1024 * 1024;

// What git printed, or nothing when it failed or printed more than fits.
std::optional<QByteArray> git(const QString &root, const QStringList &args) {
    const GitWrap::Result r = GitWrap::runWithin(root, args, kMaxDiffBytes, kGitBudgetMs, false);
    if (r.exitCode != 0 || r.timedOut || r.stdoutTruncated) return std::nullopt;
    return r.stdoutBytes;
}

// The commit, the branch and every file that differs from the commit, untracked
// ones and submodules included. A release of anything but what was rehearsed
// has not been rehearsed. Blocking; nothing when git cannot tell.
std::optional<QString> projectState(const QString &root) {
    const auto head = git(root, {QStringLiteral("rev-parse"), QStringLiteral("HEAD"),
                                 QStringLiteral("--symbolic-full-name"), QStringLiteral("HEAD")});
    const auto status = git(root, {QStringLiteral("status"), QStringLiteral("--porcelain"), QStringLiteral("-z"),
                                   QStringLiteral("--untracked-files=all")});
    const auto diff = git(root, {QStringLiteral("diff"), QStringLiteral("--binary"), QStringLiteral("HEAD")});
    const auto index = git(root, {QStringLiteral("ls-files"), QStringLiteral("--stage"), QStringLiteral("-z")});
    if (!head || !status || !diff || !index) return std::nullopt;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(*head);
    hash.addData(*status);
    hash.addData(*diff);
    // git looks into neither a submodule nor a repository inside this one.
    QStringList inner;
    for (const QByteArray &entry : index->split('\0'))
        if (entry.startsWith("160000 ")) inner << QFile::decodeName(entry.mid(entry.indexOf('\t') + 1));
    for (const QByteArray &entry : status->split('\0')) {
        if (!entry.startsWith("?? ")) continue;
        if (entry.endsWith('/')) inner << QFile::decodeName(entry.mid(3).chopped(1));
        // git diff leaves an untracked file out. Its times tell of an edit
        // without reading it, however big it is.
        const QFileInfo file(root + QLatin1Char('/') + QFile::decodeName(entry.mid(3)));
        for (const qint64 part : {file.size(), file.lastModified().toMSecsSinceEpoch(),
                                  file.metadataChangeTime().toMSecsSinceEpoch()})
            hash.addData(QByteArray::number(part) + ' ');
    }
    for (const QString &path : std::as_const(inner)) {
        const QString folder = root + QLatin1Char('/') + path;
        // Without its own .git, git would read this repository again.
        if (!QFileInfo::exists(folder + QLatin1String("/.git"))) continue;
        const auto state = projectState(folder);
        if (!state) return std::nullopt;
        hash.addData(state->toLatin1());
    }
    return QString::fromLatin1(hash.result().toHex());
}

// Every address git would push this project to, a line each, without a name or
// token in it; nothing when git cannot tell.
std::optional<QString> pushAddresses(const QString &root) {
    static const QRegularExpression login(QStringLiteral("//[^/\\s]*@"));
    static const QRegularExpression pushLine(QStringLiteral("^(\\S+\\t.*) \\(push\\)"));
    const auto remotes = git(root, {QStringLiteral("remote"), QStringLiteral("-v")});
    if (!remotes) return std::nullopt;
    QStringList lines;
    for (const QString &line : QString::fromUtf8(*remotes).split(QLatin1Char('\n')))
        if (const auto m = pushLine.match(line); m.hasMatch())
            lines << m.captured(1).replace(login, QStringLiteral("//")).replace(QLatin1Char('\t'), QStringLiteral(": "));
    return lines.join(QLatin1Char('\n'));
}

QLabel *plainLabel(QWidget *parent, const char *objectName) {
    auto *label = new QLabel(parent);
    label->setObjectName(QLatin1String(objectName));
    label->setWordWrap(true);
    label->setTextFormat(Qt::PlainText);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return label;
}

QProcess *shell(QObject *parent, const QString &root, const QString &script) {
    auto *p = new QProcess(parent);
    ProcessGroup::startsOwnGroup(*p);
    p->setProcessChannelMode(QProcess::MergedChannels);
    p->setWorkingDirectory(root);
    p->setStandardInputFile(QProcess::nullDevice());
    const HostExec::Launch launch = HostExec::wrap(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), script},
                                                   root, {}, HostExec::inFlatpak());
    p->setProgram(launch.program);
    p->setArguments(launch.args);
    return p;
}

// Colours and cursor moves a program prints for a terminal.
QString withoutEscapes(QString text) {
    static const QRegularExpression escape(QStringLiteral("\x1b(\\[[0-?]*[ -/]*[@-~]|\\][^\x07\x1b]*(\x07|\x1b\\\\)|.)"));
    return text.remove(escape).remove(QLatin1Char('\r'));
}

}  // namespace

ReleaseBox::ReleaseBox(const QString &root, const ProjectSettings::ReleaseCommands &commands, QWidget *parent)
    : QGroupBox(tr("Release"), parent), m_root(root), m_commands(commands) {
    auto *form = new QFormLayout(this);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    m_shown = plainLabel(this, "workflowReleaseCommand");
    form->addRow(tr("Runs"), m_shown);
    if ((commands.rehearse + commands.publish).contains(QLatin1String("{VERSION}"))) {
        m_version = new QLineEdit(this);
        m_version->setObjectName(QStringLiteral("workflowReleaseVersion"));
        m_version->setPlaceholderText(QStringLiteral("1.2.3"));
        // It goes into a shell command.
        m_version->setValidator(new QRegularExpressionValidator(
            QRegularExpression(QStringLiteral("[0-9][0-9A-Za-z.+~-]*")), m_version));
        form->addRow(tr("Version to release"), m_version);
        connect(m_version, &QLineEdit::textChanged, this, [this] {
            m_passed.clear();   // another version was not rehearsed
            refresh();
        });
    }
    m_rehearse = new QPushButton(tr("Re&hearse the Release"), this);
    m_rehearse->setObjectName(QStringLiteral("workflowRehearse"));
    m_stop = new QPushButton(tr("Stop"), this);
    m_stop->setObjectName(QStringLiteral("workflowRehearseStop"));
    m_release = new QPushButton(tr("Release..."), this);
    m_release->setObjectName(QStringLiteral("workflowRelease"));
    auto *row = new QHBoxLayout;
    row->addWidget(m_rehearse);
    row->addWidget(m_stop);
    row->addWidget(m_release);
    row->addStretch();
    form->addRow(QString(), row);
    m_said = plainLabel(this, "workflowReleaseSaid");
    m_said->setText(tr("These are the project's own commands. Read them first: Rehearse runs the first one at once. "
                       "It has to pass before a release."));
    form->addRow(QString(), m_said);
    m_output = new QPlainTextEdit(this);
    m_output->setObjectName(QStringLiteral("workflowReleaseOutput"));
    m_output->setReadOnly(true);
    m_output->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_output->setMaximumBlockCount(kOutputLines);
    m_output->setMinimumHeight(180);
    m_output->hide();
    form->addRow(m_output);
    connect(m_rehearse, &QPushButton::clicked, this, &ReleaseBox::rehearse);
    connect(m_stop, &QPushButton::clicked, this, &ReleaseBox::stopRehearsal);
    connect(m_release, &QPushButton::clicked, this, &ReleaseBox::askToRelease);
    refresh();
}

ReleaseBox::~ReleaseBox() {
    if (!m_running) return;
    // The window waits: when Ants itself is closing, no timer would fire.
    m_running->disconnect(this);
    ProcessGroup::signalGroup(m_group, SIGTERM);
    m_running->waitForFinished(kStopGraceMs);
    ProcessGroup::signalGroup(m_group, SIGKILL);
}

QString ReleaseBox::filled(const QString &command) const {
    return m_version ? QString(command).replace(QLatin1String("{VERSION}"), m_version->text()) : command;
}

void ReleaseBox::refresh() {
    m_shown->setText(tr("Rehearsal: %1\nRelease: %2").arg(filled(m_commands.rehearse), filled(m_commands.publish)));
    const bool idle = m_doing == Doing::Nothing;
    const bool ready = idle && (!m_version || m_version->hasAcceptableInput());
    m_rehearse->setEnabled(ready);
    m_stop->setEnabled(m_doing == Doing::Checking || m_doing == Doing::Rehearsing);
    m_release->setEnabled(ready && !m_passed.isEmpty());
    if (m_version) m_version->setEnabled(idle);
}

void ReleaseBox::rest(const QString &said) {
    m_doing = Doing::Nothing;
    m_said->setText(said);
    refresh();
}

void ReleaseBox::withState(const std::function<void(const QString &)> &done) {
    onFutureFinished(runOnGlobalPool([root = m_root] { return projectState(root); }), this,
                     [this, done, turn = m_turn](const QFuture<std::optional<QString>> &state) {
        if (turn != m_turn) return;
        if (state.result()) {
            done(*state.result());
            return;
        }
        m_passed.clear();
        rest(tr("✗ Git could not say what state this project is in, so it cannot be released from here."));
    });
}

void ReleaseBox::rehearse() {
    m_passed.clear();
    m_output->clear();
    m_output->show();
    m_said->setText(tr("Rehearsing. Closing this window stops it."));
    m_doing = Doing::Checking;
    refresh();
    // The state first: a change made while it runs was not rehearsed.
    withState([this](const QString &state) { startRehearsal(state); });
}

void ReleaseBox::startRehearsal(const QString &state) {
    m_doing = Doing::Rehearsing;
    m_running = shell(this, m_root, filled(m_commands.rehearse));
    // Whole lines, so that no letter or colour code is read in two halves.
    connect(m_running, &QProcess::readyRead, this, [this] {
        while (m_running->canReadLine())
            m_output->appendPlainText(withoutEscapes(QString::fromUtf8(m_running->readLine())).chopped(1));
    });
    connect(m_running, &QProcess::finished, this, [this, state](int code, QProcess::ExitStatus how) {
        rehearsed(how == QProcess::NormalExit ? code : -1, state);
    });
    connect(m_running, &QProcess::errorOccurred, this, [this, state](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) rehearsed(-1, state);   // finished follows otherwise
    });
    QProcess *p = m_running;
    p->start();
    if (m_running == p) m_group = p->processId();   // else it failed at once
    refresh();
}

void ReleaseBox::rehearsed(int exitCode, const QString &state) {
    // Helpers it left behind end with it.
    ProcessGroup::signalGroup(m_group, SIGKILL);
    m_group = 0;
    if (const QByteArray last = m_running->readAll(); !last.isEmpty())
        m_output->appendPlainText(withoutEscapes(QString::fromUtf8(last)));
    const bool stopped = m_running->property("stopped").toBool();
    m_running->deleteLater();
    m_running = nullptr;
    if (stopped) return rest(tr("Stopped."));
    if (exitCode != 0) return rest(tr("✗ The rehearsal failed, so there is nothing to release yet."));
    m_doing = Doing::Checking;
    refresh();
    withState([this, state](const QString &after) {
        if (after != state)
            return rest(tr("✗ The project's files changed during the rehearsal, so it does not count. If the "
                           "rehearsal itself writes files, git has to be told to ignore them."));
        m_passed = state;
        rest(tr("✓ The rehearsal passed."));
    });
}

void ReleaseBox::stopRehearsal() {
    if (!m_running) {   // git is being asked
        ++m_turn;
        return rest(tr("Stopped."));
    }
    m_stop->setEnabled(false);
    m_running->setProperty("stopped", true);
    ProcessGroup::signalGroup(m_group, SIGTERM);
    QTimer::singleShot(kStopGraceMs, m_running, [this] { ProcessGroup::signalGroup(m_group, SIGKILL); });
}

void ReleaseBox::askToRelease() {
    m_doing = Doing::Asking;
    m_said->setText(tr("Asking git where this project is sent..."));
    refresh();
    onFutureFinished(runOnGlobalPool([root = m_root] { return pushAddresses(root); }), this,
                     [this](const QFuture<std::optional<QString>> &found) {
        const auto addresses = found.result();
        ask(filled(m_commands.publish),
            !addresses ? tr("Git could not say where this project is sent.")
            : addresses->isEmpty() ? tr("Git knows no address for this project.")
                                   : tr("Addresses git knows for this project:\n%1").arg(*addresses));
    });
}

void ReleaseBox::ask(const QString &command, const QString &where) {
    m_said->setText(tr("Waiting for your answer."));
    const QString name = QDir(m_root).dirName();
    auto *box = new QMessageBox(QMessageBox::Question, tr("Release %1?").arg(name),
        tr("This runs the release of %1. What it publishes cannot be taken back.\n\nA new tab runs:\n%2\n\n%3")
            .arg(name, command, where),
        QMessageBox::Cancel, this);
    box->setObjectName(QStringLiteral("workflowReleaseAsk"));
    box->setTextFormat(Qt::PlainText);
    box->setAttribute(Qt::WA_DeleteOnClose);
    QPushButton *yes = box->addButton(tr("Publish the Release"), QMessageBox::AcceptRole);
    box->setDefaultButton(QMessageBox::Cancel);
    connect(box, &QMessageBox::finished, this, [this, box, yes, command] {
        if (box->clickedButton() != yes) return rest(tr("Not released. The rehearsal still counts."));
        // After the yes, since files can change while the question is open.
        m_doing = Doing::Checking;
        m_said->setText(tr("Checking that nothing changed since the rehearsal..."));
        refresh();
        withState([this, command](const QString &state) {
            const bool same = state == m_passed;
            m_passed.clear();   // one rehearsal, one release
            if (!same) return rest(tr("✗ Something changed since the rehearsal. Rehearse again first."));
            rest(tr("The release runs in a tab of its own, which shows how it goes."));
            emit releaseRequested(command);
        });
    });
    box->open();
}
