#include "claudemodeldialog.h"

#include "claudesetup.h"
#include "config.h"
#include "dialogchrome.h"
#include "gitrepo.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

namespace {

// Claude Code's own keys in its settings files.
constexpr QLatin1String kModelKey("model");
constexpr QLatin1String kEffortKey("effortLevel");

// The "For" box's data for keeping the end that is set.
constexpr int kKeepEnd = -1;

QString settingsPath(const QString &projectDir) {
    return projectDir + QStringLiteral("/.claude/settings.local.json");
}

// Shows `value`, adding a row for one the box does not list.
void choose(QComboBox *box, const QString &value) {
    if (box->findData(value) < 0) box->addItem(value, value);
    box->setCurrentIndex(box->findData(value));
}

QComboBox *modelBox(const QString &none, const QString &value, const char *name, QWidget *parent) {
    auto *box = new QComboBox(parent);
    box->setObjectName(QLatin1String(name));
    box->addItem(none, QString());
    for (const char *model : {"fable", "opus", "sonnet", "haiku"})
        box->addItem(ClaudeChoice{.model = QLatin1String(model), .effort = {}}.text(), QLatin1String(model));
    choose(box, value);
    return box;
}

QComboBox *effortBox(const QString &none, const QString &value, const char *name, QWidget *parent) {
    auto *box = new QComboBox(parent);
    box->setObjectName(QLatin1String(name));
    box->addItem(none, QString());
    box->addItem(ClaudeModelDialog::tr("Low"), QStringLiteral("low"));
    box->addItem(ClaudeModelDialog::tr("Medium"), QStringLiteral("medium"));
    box->addItem(ClaudeModelDialog::tr("High"), QStringLiteral("high"));
    box->addItem(ClaudeModelDialog::tr("Extra high (xhigh)"), QStringLiteral("xhigh"));
    choose(box, value);
    return box;
}

}  // namespace

// Measured on Claude Code 2.1.358: settings.local.json at the top of the
// repository, or in the main checkout, beats one in the session's own folder.
QString ClaudeModelDialog::projectOf(const QString &folder) {
    const QString top = GitRepo::rootOf(folder);
    if (top.isEmpty()) return folder;
    // For a worktree of a bare repository that names the folder holding the
    // repository, which is no checkout.
    const QString main = GitRepo::linkedMainCheckout(top);
    return main.isEmpty() || !QFileInfo::exists(main + QStringLiteral("/.git")) ? top : main;
}

ClaudeChoice ClaudeModelDialog::projectChoice(const QString &projectDir) {
    QFile f(settingsPath(projectDir));
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QJsonObject settings = QJsonDocument::fromJson(f.readAll()).object();
    return {.model = settings.value(kModelKey).toString(), .effort = settings.value(kEffortKey).toString()};
}

QString ClaudeModelDialog::setProjectChoice(const QString &projectDir, const ClaudeChoice &choice) {
    const auto outcome = ants::claude_setup::editClaudeSettings(settingsPath(projectDir), [&](QJsonObject &settings) {
        for (const auto &[key, value] : {std::pair{kModelKey, choice.model}, {kEffortKey, choice.effort}}) {
            if (value.isEmpty()) settings.remove(key);
            else settings[key] = value;
        }
    });
    return outcome.ok ? QString() : outcome.message;
}

ClaudeModelDialog::ClaudeModelDialog(const QString &folder, const QString &runningChat, Config *config, QWidget *parent)
    : QDialog(parent), m_projectDir(projectOf(folder)), m_config(config), m_before(projectChoice(m_projectDir)) {
    setObjectName(QStringLiteral("ClaudeModelDialog"));
    setWindowTitle(tr("Claude Model and Effort"));
    auto chrome = DialogChrome::install(this, QString(), /*resizable=*/true, QStringLiteral("ClaudeModelDialog"));
    auto *outer = new QVBoxLayout(chrome.contentArea);

    QString about = tr("For Claude chats you start from now on. A chat that is already running keeps its "
                       "model: type /model or /effort there.");
    if (!runningChat.isEmpty()) about += QStringLiteral("\n\n") + tr("This tab's chat uses: %1").arg(runningChat);
    auto *intro = new QLabel(about, this);
    intro->setTextFormat(Qt::PlainText);
    intro->setWordWrap(true);
    outer->addWidget(intro);

    auto *project = new QGroupBox(tr("This project: %1").arg(QDir(m_projectDir).dirName()), this);
    project->setObjectName(QStringLiteral("claudeModelProjectBox"));
    project->setToolTip(m_projectDir);
    auto *projectForm = new QFormLayout(project);
    m_model = modelBox(tr("Not set here"), m_before.model, "claudeModelProject", project);
    m_effort = effortBox(tr("Not set here"), m_before.effort, "claudeEffortProject", project);
    projectForm->addRow(tr("&Model"), m_model);
    projectForm->addRow(tr("&Effort"), m_effort);
    outer->addWidget(project);

    // The `claude` wrapper applies it, so it needs one (claudeupdatewrapper.h).
    const bool canStart = !qEnvironmentVariableIsEmpty("ANTS_CLAUDE_WRAPPER_DIR");
    if (const ClaudeOverride now = m_config->claudeOverride(); canStart && now.isOn(QDateTime::currentSecsSinceEpoch()))
        m_everyBefore = now;
    const bool on = !m_everyBefore.choice.isEmpty();
    m_allOn = new QCheckBox(tr("Use one choice in e&very project, for a while"), this);
    m_allOn->setObjectName(QStringLiteral("claudeModelAllOn"));
    m_allOn->setChecked(on);
    m_allOn->setEnabled(canStart);
    outer->addWidget(m_allOn);
    if (!canStart) {
        auto *why = new QLabel(tr("Not available here: Ants could not add its own starter for Claude to the tabs. "
                                  "The Flatpak version of Ants never can."), this);
        why->setWordWrap(true);
        outer->addWidget(why);
    }
    auto *all = new QGroupBox(tr("Every project"), this);
    auto *allForm = new QFormLayout(all);
    m_allModel = modelBox(tr("As each project has it"), m_everyBefore.choice.model, "claudeModelAll", all);
    m_allEffort = effortBox(tr("As each project has it"), m_everyBefore.choice.effort, "claudeEffortAll", all);
    m_allFor = new QComboBox(all);
    m_allFor->setObjectName(QStringLiteral("claudeModelAllFor"));
    if (on) m_allFor->addItem(tr("As set: %1").arg(m_everyBefore.endText()), kKeepEnd);
    m_allFor->addItem(tr("30 minutes"), 30);
    m_allFor->addItem(tr("1 hour"), 60);
    m_allFor->addItem(tr("2 hours"), 120);
    m_allFor->addItem(tr("4 hours"), 240);
    m_allFor->addItem(tr("8 hours"), 480);
    m_allFor->addItem(tr("Until I turn it off"), 0);
    if (!on) m_allFor->setCurrentIndex(m_allFor->findData(120));
    allForm->addRow(tr("M&odel"), m_allModel);
    allForm->addRow(tr("E&ffort"), m_allEffort);
    allForm->addRow(tr("Fo&r"), m_allFor);
    outer->addWidget(all);

    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("claudeModelStatus"));
    m_status->setWordWrap(true);
    m_status->setTextFormat(Qt::PlainText);
    outer->addWidget(m_status);
    outer->addStretch();

    auto *buttons = new QHBoxLayout;
    buttons->addStretch();
    auto *cancel = new QPushButton(tr("Cancel"), this);
    m_ok = new QPushButton(tr("OK"), this);
    m_ok->setDefault(true);
    buttons->addWidget(cancel);
    buttons->addWidget(m_ok);
    outer->addLayout(buttons);

    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_ok, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_allOn, &QCheckBox::toggled, all, &QWidget::setEnabled);
    connect(m_allOn, &QCheckBox::toggled, this, &ClaudeModelDialog::refresh);
    connect(m_allModel, &QComboBox::currentIndexChanged, this, &ClaudeModelDialog::refresh);
    connect(m_allEffort, &QComboBox::currentIndexChanged, this, &ClaudeModelDialog::refresh);
    all->setEnabled(on);
    refresh();
    setMinimumWidth(480);
}

ClaudeOverride ClaudeModelDialog::chosenOverride() const {
    if (!m_allOn->isChecked()) return {};
    const int minutes = m_allFor->currentData().toInt();
    return {.choice = {.model = m_allModel->currentData().toString(), .effort = m_allEffort->currentData().toString()},
            .untilSecs = minutes == kKeepEnd ? m_everyBefore.untilSecs
                         : minutes == 0     ? 0
                                            : QDateTime::currentSecsSinceEpoch() + qint64(minutes) * 60};
}

void ClaudeModelDialog::refresh() {
    const bool empty = m_allOn->isChecked() && chosenOverride().choice.isEmpty();
    m_status->setText(empty ? tr("Choose a model or an effort for every project, or clear the box above.") : QString());
    m_ok->setEnabled(!empty);
}

void ClaudeModelDialog::accept() {
    const ClaudeChoice project{.model = m_model->currentData().toString(), .effort = m_effort->currentData().toString()};
    const ClaudeOverride every = chosenOverride();
    const bool everyChanged = every != m_everyBefore;
    if (everyChanged && m_allOn->isChecked() && !every.isOn(QDateTime::currentSecsSinceEpoch())) {
        m_status->setText(tr("The time set for every project has passed. Choose how long the new choice lasts."));
        return;
    }
    if (everyChanged && m_config->loadFailed()) {
        m_status->setText(tr("Ants cannot keep the choice for every project: it could not read its own settings file, "
                             "%1.").arg(Config::configPath()));
        return;
    }
    if (project != m_before) {
        if (const QString problem = setProjectChoice(m_projectDir, project); !problem.isEmpty()) {
            m_status->setText(problem);
            return;
        }
    }
    if (everyChanged) m_config->setClaudeOverride(every);
    QDialog::accept();
}
