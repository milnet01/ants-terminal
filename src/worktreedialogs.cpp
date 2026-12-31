#include "worktreedialogs.h"

#include "dialogchrome.h"
#include "futurecallback.h"

#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QTimer>
#include <QVBoxLayout>

namespace {

QVBoxLayout *body(QDialog *dialog, const QString &name, QHBoxLayout *buttons) {
    dialog->setObjectName(name);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    auto chrome = DialogChrome::install(dialog, {}, true, name);
    auto *outer = new QVBoxLayout(chrome.contentArea);
    auto *scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    auto *content = new QWidget;
    scroll->setWidget(content);
    outer->addWidget(scroll);
    outer->addLayout(buttons);
    auto *layout = new QVBoxLayout(content);
    layout->setAlignment(Qt::AlignTop);
    return layout;
}

QLabel *label(const QString &text = {}) {
    auto *view = new QLabel(text);
    view->setTextFormat(Qt::PlainText);
    view->setWordWrap(true);
    view->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return view;
}

}  // namespace

WorktreeSessionDialog::WorktreeSessionDialog(const WorktreeSession::Start &plan, QWidget *parent)
    : QDialog(parent), m_plan(plan) {
    setWindowTitle(tr("New Claude Session on Its Own Branch"));
    auto *buttons = new QHBoxLayout;
    auto *layout = body(this, "WorktreeSessionDialog", buttons);
    auto *form = new QFormLayout;
    m_name = new QLineEdit(plan.suggestion);
    m_folder = label();
    form->addRow(tr("&Branch name"), m_name);
    form->addRow(tr("Starts from"), label(plan.base));
    form->addRow(tr("Folder"), m_folder);
    layout->addLayout(form);
    if (plan.dirty) layout->addWidget(label(tr("Uncommitted changes stay in %1.").arg(plan.root)));
    m_status = label();
    layout->addWidget(m_status);

    m_cancel = new QPushButton(tr("Cancel"));
    m_create = new QPushButton(tr("&Create"));
    m_create->setDefault(true);
    buttons->addStretch();
    buttons->addWidget(m_cancel);
    buttons->addWidget(m_create);
    connect(m_cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_create, &QPushButton::clicked, this, &WorktreeSessionDialog::create);
    connect(m_name, &QLineEdit::textChanged, this, &WorktreeSessionDialog::validate);
    validate();
    m_name->selectAll();
    m_name->setFocus();
    setMinimumSize(420, 240);
    resize(540, 300);
}

void WorktreeSessionDialog::reject() {
    if (m_cancel->isEnabled()) QDialog::reject();
}

void WorktreeSessionDialog::validate() {
    const QString name = m_name->text();
    m_folder->setText(WorktreeSession::folderFor(m_plan, name));
    m_status->clear();
    m_create->setEnabled(false);
    QTimer::singleShot(150, this, [this, name] {
        if (name != m_name->text() || !m_name->isEnabled()) return;
        onFutureFinished(runOnGlobalPool([plan = m_plan, name] { return WorktreeSession::problem(plan, name); }),
                         this, [this, name](const QFuture<QString> &done) {
            if (name != m_name->text() || !m_name->isEnabled()) return;
            m_status->setText(done.result());
            m_create->setEnabled(done.result().isEmpty());
        });
    });
}

void WorktreeSessionDialog::create() {
    const QString name = m_name->text();
    m_name->setEnabled(false);
    m_create->setEnabled(false);
    m_cancel->setEnabled(false);
    m_status->setText(tr("Creating the branch…"));
    onFutureFinished(runOnGlobalPool([plan = m_plan, name] { return WorktreeSession::create(plan, name); }),
                     this, [this, name](const QFuture<QString> &done) {
        if (!done.result().isEmpty()) {
            m_status->setText(done.result());
            m_name->setEnabled(true);
            m_cancel->setEnabled(true);
            return;
        }
        emit sessionReady(WorktreeSession::folderFor(m_plan, name),
                          QFileInfo(m_plan.mainRoot).fileName() + ": " + name);
        accept();
    });
}

WorktreeFinishDialog::WorktreeFinishDialog(const WorktreeSession::State &state,
                                           std::function<QStringList()> shellFolders, QWidget *parent)
    : QDialog(parent), m_state(state), m_shellFolders(std::move(shellFolders)) {
    setWindowTitle(tr("Finish This Branch"));
    auto *buttons = new QHBoxLayout;
    auto *layout = body(this, "WorktreeFinishDialog", buttons);
    m_summary = label();
    m_status = label();
    layout->addWidget(m_summary);
    layout->addWidget(m_status);
    m_merge = new QPushButton(tr("Merge into %1").arg(QString(state.base).replace('&', "&&")));
    m_remove = new QPushButton;
    m_keep = new QPushButton(tr("Keep It"));
    m_merge->setAutoDefault(false);
    m_remove->setAutoDefault(false);
    m_keep->setDefault(true);
    buttons->addStretch();
    buttons->addWidget(m_merge);
    buttons->addWidget(m_remove);
    buttons->addWidget(m_keep);
    connect(m_keep, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_merge, &QPushButton::clicked, this, [this] { finish(false); });
    connect(m_remove, &QPushButton::clicked, this, [this] { finish(true); });
    showState({});
    m_keep->setFocus();
    setMinimumSize(480, 260);
    resize(580, 360);
}

void WorktreeFinishDialog::reject() {
    if (m_keep->isEnabled()) QDialog::reject();
}

void WorktreeFinishDialog::showState(const QString &message) {
    QString summary = tr("Branch %1\n%2\n\n").arg(m_state.branch, m_state.root);
    summary += m_state.ahead < 0
        ? tr("Branch %1 no longer exists. Your branch will be kept.").arg(m_state.base)
        : tr("Commits not yet in %1: %2").arg(m_state.base, QString::number(m_state.ahead));
    summary += tr("\nNew or changed files not in a commit: %1").arg(m_state.changes);
    if (!m_state.ignored.isEmpty()) {
        summary += tr("\n\nRemoving the folder also deletes these ignored files or folders.\n");
        summary += m_state.ignored.mid(0, 5).join("\n");
        if (m_state.ignored.size() > 5) summary += tr("\nand %1 more").arg(m_state.ignored.size() - 5);
    }
    m_summary->setText(summary);
    m_status->setText(message);
    m_remove->setText(m_confirm ? tr("Remove, and Lose Those Files") : tr("Remove Folder"));
    m_remove->setEnabled(m_state.error.isEmpty());
    m_merge->setEnabled(m_state.error.isEmpty() && m_state.ahead > 0);
    m_keep->setEnabled(true);
}

void WorktreeFinishDialog::finish(bool remove) {
    m_keep->setEnabled(false);
    m_merge->setEnabled(false);
    m_remove->setEnabled(false);
    m_status->setText(remove ? tr("Checking the folder…") : tr("Merging…"));
    const auto shells = remove ? m_shellFolders() : QStringList();
    auto work = [shown = m_state, remove, shells, confirmed = m_confirm] {
        WorktreeSession::Removal result;
        if (remove) result = WorktreeSession::removeFolder(shown, shells, confirmed);
        else result.error = WorktreeSession::merge(shown);
        return std::make_pair(result, result.removed ? shown : WorktreeSession::inspect(shown.root));
    };
    onFutureFinished(runOnGlobalPool(work), this, [this, remove](const auto &done) {
        const auto [result, state] = done.result();
        if (result.removed) {
            emit folderRemoved(result.note);
            accept();
            return;
        }
        if (state.branch != m_state.branch || state.base != m_state.base || state.mainRoot != m_state.mainRoot) {
            m_state.error = tr("The branch changed. Open Finish This Branch again.");
        } else {
            m_state = state;
        }
        m_confirm = result.confirm && !m_state.ignored.isEmpty();
        QString message = result.error;
        if (message.isEmpty()) message = m_state.error;
        if (message.isEmpty() && !remove) message = tr("Merged. You can now remove the folder.");
        showState(message);
    });
}
