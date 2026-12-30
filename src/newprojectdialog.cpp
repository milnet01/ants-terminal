// ANTS-1057 — see newprojectdialog.h.

#include "newprojectdialog.h"

#include "claudesetup.h"
#include "config.h"
#include "dialogchrome.h"
#include "futurecallback.h"
#include "workflowpack.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace {

// The template box's data for the two rows that name no folder.
const QString kEmptyFolder = QStringLiteral("empty");
const QString kChooseFolder = QStringLiteral("choose");

// COPYRIGHT_HOLDER → "Copyright holder".
QString blankLabel(const QString &blank) {
    const QString words = blank.toLower().replace(QLatin1Char('_'), QLatin1Char(' '));
    return words.left(1).toUpper() + words.mid(1);
}

}  // namespace

NewProjectDialog::Options NewProjectDialog::detect() {
    Options o;
    o.packDirs = WorkflowPackSwitch::defaultPackDirs();
    // No AppImage path: this process already runs from its mount, where
    // ants-mcpd is a plain file beside it.
    const QStringList launch = ants::claude_setup::mcpLaunchCommand(
        QString(), QCoreApplication::applicationDirPath());
    if (!launch.isEmpty()) o.mcpd = launch.first();
    return o;
}

NewProjectDialog::NewProjectDialog(Config *config, const Options &options, QWidget *parent)
    : QDialog(parent), m_config(config), m_options(options) {
    setObjectName(QStringLiteral("NewProjectDialog"));
    setWindowTitle(tr("New Project"));
    auto chrome = DialogChrome::install(this, QString(), /*resizable=*/true,
                                        QStringLiteral("NewProjectDialog"));
    auto *outer = new QVBoxLayout(chrome.contentArea);

    auto *intro = new QLabel(tr("Ants copies the template, fills in the names, turns on its checks and "
                                "makes the first commit. Claude is not used, so it costs no tokens."), this);
    intro->setWordWrap(true);
    outer->addWidget(intro);

    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    m_fields = new QWidget(scroll);
    m_form = new QFormLayout(m_fields);
    m_form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    scroll->setWidget(m_fields);
    outer->addWidget(scroll, 1);

    m_name = new QLineEdit(m_fields);
    m_name->setObjectName(QStringLiteral("newProjectName"));
    m_form->addRow(tr("&Name"), m_name);

    auto *folderRow = new QHBoxLayout;
    m_folder = new QLineEdit(m_fields);
    m_folder->setObjectName(QStringLiteral("newProjectFolder"));
    auto *browse = new QPushButton(tr("&Browse..."), m_fields);
    folderRow->addWidget(m_folder, 1);
    folderRow->addWidget(browse);
    // A row that holds a layout does not link its label, and shows the "&".
    auto *folderLabel = new QLabel(tr("Create it &in"), m_fields);
    folderLabel->setBuddy(m_folder);
    m_form->addRow(folderLabel, folderRow);

    m_template = new QComboBox(m_fields);
    m_template->setObjectName(QStringLiteral("newProjectTemplate"));
    m_form->addRow(tr("&Template"), m_template);

    m_prefix = new QLineEdit(m_fields);
    m_prefix->setObjectName(QStringLiteral("newProjectPrefix"));
    m_prefix->setToolTip(tr("Every roadmap item's number starts with this, as in ABCD-0001. "
                            "It cannot be changed later."));
    m_form->addRow(tr("Roadmap &prefix"), m_prefix);

    m_startClaude = new QCheckBox(tr("&Start Claude Code in it"), this);
    m_startClaude->setObjectName(QStringLiteral("newProjectStartClaude"));
    m_startClaude->setChecked(true);
    outer->addWidget(m_startClaude);

    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("newProjectStatus"));
    m_status->setWordWrap(true);
    m_status->setTextFormat(Qt::PlainText);
    outer->addWidget(m_status);

    auto *buttons = new QHBoxLayout;
    buttons->addStretch();
    m_cancel = new QPushButton(tr("Cancel"), this);
    m_create = new QPushButton(tr("&Create"), this);
    m_create->setObjectName(QStringLiteral("newProjectCreate"));
    m_create->setDefault(true);
    buttons->addWidget(m_cancel);
    buttons->addWidget(m_create);
    outer->addLayout(buttons);

    const QStringList dirs = m_config->claudeProjectDirs();
    setParentFolder(dirs.isEmpty() ? QDir::homePath() : dirs.first());
    addTemplates();

    connect(browse, &QPushButton::clicked, this, [this] {
        const QString dir = QFileDialog::getExistingDirectory(this, tr("Where should the project go?"),
                                                              m_folder->text());
        if (!dir.isEmpty()) m_folder->setText(dir);
    });
    connect(m_name, &QLineEdit::textChanged, this, [this](const QString &name) {
        if (!m_prefixTyped) m_prefix->setText(ProjectTemplate::suggestedPrefix(name));
        refresh();
    });
    connect(m_prefix, &QLineEdit::textEdited, this, [this] { m_prefixTyped = true; });
    connect(m_prefix, &QLineEdit::textChanged, this, &NewProjectDialog::refresh);
    connect(m_folder, &QLineEdit::textChanged, this, &NewProjectDialog::refresh);
    connect(m_template, &QComboBox::currentIndexChanged, this, [this] {
        if (m_template->currentData() == kChooseFolder) chooseTemplateFolder();
        else loadTemplate();
    });
    connect(m_cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_create, &QPushButton::clicked, this, &NewProjectDialog::create);

    loadTemplate();
    m_name->setFocus();
    setMinimumSize(520, 380);
    resize(620, 460);
}

void NewProjectDialog::setParentFolder(const QString &dir) {
    m_folder->setText(QDir::toNativeSeparators(dir));
}

void NewProjectDialog::addTemplates() {
    for (const ProjectTemplate::Template &t : ProjectTemplate::known(m_options.packDirs))
        m_template->addItem(t.label, t.dir);
    const QString own = m_config->newProjectTemplate();
    if (!own.isEmpty() && QFileInfo(own).isDir()) {
        m_template->insertItem(0, own, own);
        m_template->setCurrentIndex(0);
    }
    m_template->addItem(tr("No template: an empty folder"), kEmptyFolder);
    m_template->addItem(tr("Choose another folder..."), kChooseFolder);
}

void NewProjectDialog::chooseTemplateFolder() {
    const QString dir = QFileDialog::getExistingDirectory(this, tr("Choose a template folder"), QDir::homePath());
    const QSignalBlocker quiet(m_template);
    if (dir.isEmpty()) {
        m_template->setCurrentIndex(m_templateIndex);
        return;
    }
    int at = m_template->findData(dir);
    if (at < 0) {
        at = 0;
        m_template->insertItem(at, dir, dir);
    }
    m_template->setCurrentIndex(at);
    loadTemplate();
}

void NewProjectDialog::loadTemplate() {
    m_templateIndex = m_template->currentIndex();
    for (QLineEdit *blank : std::as_const(m_blanks)) m_form->removeRow(blank);
    m_blanks.clear();
    m_templateProblem.clear();
    const QString dir = m_template->currentData().toString();
    const bool empty = dir == kEmptyFolder;
    m_prefix->setVisible(!empty);
    m_form->labelForField(m_prefix)->setVisible(!empty);
    if (!empty) {
        const QStringList ask = ProjectTemplate::blanksToAsk(dir, &m_templateProblem);
        for (const QString &blank : ask) {
            auto *edit = new QLineEdit(m_fields);
            edit->setObjectName(QStringLiteral("newProjectBlank_") + blank);
            edit->setProperty("blank", blank);
            connect(edit, &QLineEdit::textChanged, this, &NewProjectDialog::refresh);
            m_form->addRow(blankLabel(blank), edit);
            m_blanks << edit;
        }
    }
    refresh();
}

QString NewProjectDialog::targetDir() const {
    QString folder = m_folder->text().trimmed();
    if (folder == QLatin1String("~") || folder.startsWith(QLatin1String("~/")))
        folder.replace(0, 1, QDir::homePath());
    return QDir(folder).filePath(m_name->text().trimmed());
}

QString NewProjectDialog::problem() const {
    if (!m_templateProblem.isEmpty()) return m_templateProblem;
    const QString name = m_name->text().trimmed();
    if (name.isEmpty()) return tr("Type a name for the project.");
    if (const QString why = ProjectTemplate::nameProblem(name); !why.isEmpty()) return tr("Name: %1").arg(why);
    if (!QDir::isAbsolutePath(targetDir())) return tr("Choose the folder to create it in.");
    if (const QString why = ProjectTemplate::targetProblem(targetDir()); !why.isEmpty()) return why;
    if (m_template->currentData() == kEmptyFolder) return {};
    if (const QString why = ProjectTemplate::prefixProblem(m_prefix->text()); !why.isEmpty())
        return tr("Roadmap prefix: %1").arg(why);
    for (const QLineEdit *blank : m_blanks)
        if (blank->text().trimmed().isEmpty())
            return tr("Fill in: %1.").arg(blankLabel(blank->property("blank").toString()));
    return {};
}

void NewProjectDialog::refresh() {
    const QString why = problem();
    m_create->setEnabled(why.isEmpty());
    m_status->setText(why.isEmpty() ? tr("It will be created at %1").arg(targetDir()) : why);
}

void NewProjectDialog::create() {
    if (!m_readyPath.isEmpty()) {   // made, with notes the user has now read
        accept();
        emit projectReady(m_readyPath, m_startClaude->isChecked());
        return;
    }
    ProjectTemplate::Request request;
    const QString chosen = m_template->currentData().toString();
    if (chosen != kEmptyFolder) request.templateDir = chosen;
    request.targetDir = targetDir();
    request.name = m_name->text().trimmed();
    request.idPrefix = m_prefix->text();
    for (const QLineEdit *blank : std::as_const(m_blanks))
        request.blanks.insert(blank->property("blank").toString(), blank->text().trimmed());
    request.mcpd = m_options.mcpd;
    // A template the user chose is offered first next time; Ants' own rows
    // are always there.
    const auto known = ProjectTemplate::known(m_options.packDirs);
    const bool listed = std::any_of(known.cbegin(), known.cend(),
                                    [&](const ProjectTemplate::Template &t) { return t.dir == chosen; });
    m_config->setNewProjectTemplate(listed || chosen == kEmptyFolder ? QString() : chosen);

    m_working = true;
    m_fields->setEnabled(false);
    m_create->setEnabled(false);
    m_cancel->setEnabled(false);
    m_status->setText(tr("Creating the project..."));
    onFutureFinished(runOnGlobalPool([request] { return ProjectTemplate::create(request); }), this,
                     [this](const QFuture<ProjectTemplate::Result> &done) { finished(done.result()); });
}

void NewProjectDialog::reject() {
    if (!m_working) QDialog::reject();
}

void NewProjectDialog::finished(const ProjectTemplate::Result &result) {
    m_working = false;
    m_cancel->setEnabled(true);
    m_create->setEnabled(true);
    if (!result.error.isEmpty()) {
        m_fields->setEnabled(true);
        m_status->setText(result.error);
        return;
    }
    m_readyPath = targetDir();
    if (result.notes.isEmpty()) {
        create();
        return;
    }
    m_cancel->setText(tr("Close"));
    m_create->setText(tr("&Open It"));
    m_status->setText(tr("The project is ready at %1, but:").arg(m_readyPath) + QStringLiteral("\n• ")
                      + result.notes.join(QStringLiteral("\n• ")));
}
