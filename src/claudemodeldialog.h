#pragma once

// Tools → Claude Code → Model and Effort: what new Claude Code sessions use, in
// one project and, for a while, in all of them. Contract:
// tests/features/claude_model_choice/spec.md. ANTS-6838.
//
// Object names the tests read: claudeModelProject, claudeEffortProject,
// claudeModelAll, claudeEffortAll, claudeModelAllOn, claudeModelAllFor,
// claudeModelStatus, claudeModelProjectBox.

#include "claudemodelchoice.h"

#include <QDialog>

class Config;
class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;

class ClaudeModelDialog : public QDialog {
    Q_OBJECT
public:
    // What Claude Code's settings in `projectDir` choose for it alone.
    static ClaudeChoice projectChoice(const QString &projectDir);
    // Writes that choice, keeping everything else in the file. What went wrong,
    // or empty.
    static QString setProjectChoice(const QString &projectDir, const ClaudeChoice &choice);

    // The folder whose settings Claude Code uses for a session started in
    // `folder`: the top of its git repository, a worktree's main checkout, or
    // `folder` itself outside git.
    static QString projectOf(const QString &folder);

    // `folder`: where the sessions start. `runningChat`: what the tab's own chat
    // uses, for show; empty for no chat.
    ClaudeModelDialog(const QString &folder, const QString &runningChat, Config *config, QWidget *parent = nullptr);

    void accept() override;

private:
    void refresh();
    ClaudeOverride chosenOverride() const;

    QString m_projectDir;
    Config *m_config;
    // Both choices as the window opened; OK writes only a changed one. The one
    // for every project is empty unless it was on.
    ClaudeChoice m_before;
    ClaudeOverride m_everyBefore;
    QComboBox *m_model;
    QComboBox *m_effort;
    QCheckBox *m_allOn;
    QComboBox *m_allModel;
    QComboBox *m_allEffort;
    QComboBox *m_allFor;
    QLabel *m_status;
    QPushButton *m_ok;
};
