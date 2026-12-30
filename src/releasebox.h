// ANTS-1108 — the Release part of Tools › Workflow. It runs the project's own
// release commands, which .ants/project.json names under "release"
// (docs/decisions/0006-workflow-window.md): a rehearsal here, then, after a
// question, the release itself in a terminal tab.
//
// Object names the tests read: workflowReleaseCommand, workflowReleaseVersion,
// workflowRehearse, workflowRehearseStop, workflowRelease, workflowReleaseSaid,
// workflowReleaseOutput, and workflowReleaseAsk for the question.
#pragma once

#include "projectsettings.h"

#include <QGroupBox>
#include <QString>

#include <functional>

class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProcess;
class QPushButton;

class ReleaseBox : public QGroupBox {
    Q_OBJECT
public:
    ReleaseBox(const QString &root, const ProjectSettings::ReleaseCommands &commands, QWidget *parent = nullptr);
    // Ends a rehearsal.
    ~ReleaseBox() override;

signals:
    // The user said yes: `command` is to run in a tab of its own, where it can
    // ask for a password and goes on when this window is closed.
    void releaseRequested(const QString &command);

private:
    // What the buttons may do turns on this.
    enum class Doing { Nothing, Checking, Rehearsing, Asking };

    // `command` with {VERSION} filled in.
    QString filled(const QString &command) const;
    void refresh();
    void rest(const QString &said);
    // Reads the project's state on a worker thread, then calls `done` with it.
    // Not called once Stop was pressed; when git fails, says so and rests.
    void withState(const std::function<void(const QString &)> &done);
    void rehearse();
    void startRehearsal(const QString &state);
    void rehearsed(int exitCode, const QString &state);
    void stopRehearsal();
    void askToRelease();
    void ask(const QString &command, const QString &where);

    QString m_root;
    ProjectSettings::ReleaseCommands m_commands;
    Doing m_doing = Doing::Nothing;
    int m_turn = 0;   // goes up on Stop, so that an answer still under way is dropped
    QProcess *m_running = nullptr;
    qint64 m_group = 0;   // the rehearsal's process group
    // The project's state that was rehearsed; empty when nothing passed.
    QString m_passed;
    QLabel *m_shown;
    QLineEdit *m_version = nullptr;   // only where a command holds {VERSION}
    QPushButton *m_rehearse;
    QPushButton *m_stop;
    QPushButton *m_release;
    QLabel *m_said;
    QPlainTextEdit *m_output;
};
