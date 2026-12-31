// The windows that start a Claude session on its own branch, and that end one.

#pragma once

#include "worktreesession.h"

#include <QDialog>
#include <functional>

class QLabel;
class QLineEdit;
class QPushButton;

class WorktreeSessionDialog : public QDialog {
    Q_OBJECT
public:
    WorktreeSessionDialog(const WorktreeSession::Start &plan, QWidget *parent);
    // Esc and the close button too: not while git makes the folder, which
    // would then have no tab.
    void reject() override;

signals:
    void sessionReady(const QString &folder, const QString &title);

private:
    void validate();
    void create();

    WorktreeSession::Start m_plan;
    QLineEdit *m_name;
    QLabel *m_folder;
    QLabel *m_status;
    QPushButton *m_create;
    QPushButton *m_cancel;
};

class WorktreeFinishDialog : public QDialog {
    Q_OBJECT
public:
    WorktreeFinishDialog(const WorktreeSession::State &state,
                         std::function<QStringList()> shellFolders, QWidget *parent);
    QString folder() const { return m_state.root; }
    // Not while git works, or its answer would be lost.
    void reject() override;

signals:
    void folderRemoved(const QString &message);

private:
    void showState(const QString &message);
    void finish(bool remove);

    WorktreeSession::State m_state;
    std::function<QStringList()> m_shellFolders;
    QLabel *m_summary;
    QLabel *m_status;
    QPushButton *m_merge;
    QPushButton *m_remove;
    QPushButton *m_keep;
    bool m_confirm = false;
};
