// The window that lists Claude Code projects and resumes their sessions.

#pragma once

#include <QDialog>
#include <QTreeWidget>
#include <QTextEdit>
#include <QSplitter>
#include <QPushButton>
#include <QLabel>
#include <QComboBox>
#include <QSet>

class ClaudeIntegration;
class Config;
class TerminalWidget;
struct ClaudeProject;
struct ClaudeSession;

// Dialog for browsing Claude Code projects and resuming sessions
class ClaudeProjectsDialog : public QDialog {
    Q_OBJECT

public:
    explicit ClaudeProjectsDialog(ClaudeIntegration *integration,
                                   Config *config,
                                   QWidget *parent = nullptr);

    void refresh();

signals:
    // Emitted when user wants to resume a session in the terminal
    void resumeSession(const QString &projectPath, const QString &sessionId, bool fork);
    // Emitted when user wants to continue the latest session in a project
    void continueProject(const QString &projectPath);
    // Emitted when user wants to start a new session in a project/directory
    void newSession(const QString &projectPath);
    // ANTS-1057 — New Project was clicked; `parentDir` is the folder shown,
    // or empty.
    void newProject(const QString &parentDir);

private slots:
    void onProjectSelected();
    void onSessionSelected();
    void onSessionDoubleClicked(QTreeWidgetItem *item, int column);
    void onResume();
    void onContinue();
    void onForkResume();
    void onNewSession();
    void onNewProjectInDir();
    void onAddProjectDir();
    void onRemoveProjectDir();

private:
    // Fills the project list in the chosen order, keeping the selection.
    void populateProjects();
    // Indexes into m_projects in the order the list shows them (ANTS-7884).
    QList<int> projectOrder() const;
    void populateSessions(int projectIndex);
    // ANTS-7343 — reads the project's unread summaries on a worker and shows
    // them when they land.
    void loadSummaries(int projectIndex);
    // Column 0 of a session row: its first message, or what stands in for it.
    void showSummary(QTreeWidgetItem *item, const ClaudeSession &session);
    void showSessionPreview(const ClaudeSession &session);
    // What the two trees have selected; -1 / nullptr when nothing valid is.
    int selectedProjectIndex() const;
    const ClaudeProject *selectedProject() const;
    const ClaudeSession *selectedSession() const;
    void refreshProjectDirCombo();
    QString formatSize(qint64 bytes) const;
    QString formatTimeAgo(const QDateTime &dt) const;

    ClaudeIntegration *m_integration;
    Config *m_config;
    QList<ClaudeProject> m_projects;
    // ANTS-7343 — refresh() bumps it, so a worker's result from an earlier
    // load is dropped when it lands.
    int m_loadGeneration = 0;
    // Projects whose summary load is in flight, so a second select waits for it.
    QSet<int> m_summaryLoads;

    // UI
    QComboBox *m_projectSortCombo = nullptr;
    QTreeWidget *m_projectTree = nullptr;
    QTreeWidget *m_sessionTree = nullptr;
    QTextEdit *m_previewPane = nullptr;
    QLabel *m_memoryLabel = nullptr;
    QPushButton *m_resumeBtn = nullptr;
    QPushButton *m_continueBtn = nullptr;
    QPushButton *m_forkBtn = nullptr;
    QPushButton *m_newBtn = nullptr;
    QComboBox *m_projectDirCombo = nullptr;
};
