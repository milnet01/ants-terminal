// ANTS-1108 — Tools → Workflow: a project's mechanical steps from a window,
// with no Claude. Runs the checks (build, tests, lint, version numbers), adds
// to the roadmap and the changelog, and changes the version. Each of these is
// an Ants MCP verb run by McpdRunner (docs/decisions/0006-workflow-window.md).
// ReleaseBox adds the release, for a project that names its commands.
//
// Object names the tests read: workflowRun, workflowStop, workflowCheck_<key>
// (build, tests, lint, versions), workflowOutput, workflowItemTitle,
// workflowItemPlain, workflowItemKind, workflowItemSection, workflowItemAdd,
// workflowItemSaid, workflowOpenItems, workflowItemDone, workflowDoneSaid,
// workflowLineKind, workflowLineText, workflowLineAdd, workflowLineSaid,
// workflowVersion, workflowVersionSet, workflowVersionSaid.
#pragma once

#include <QDialog>
#include <QJsonObject>
#include <QMap>
#include <QString>

class McpdRunner;
class QComboBox;
class QGroupBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QVBoxLayout;

class WorkflowDialog : public QDialog {
    Q_OBJECT
public:
    // `mcpd` empty: nothing here can run, and the window says so.
    WorkflowDialog(const QString &root, const QString &mcpd, QWidget *parent = nullptr);
    // Ends the checks. An item or line being saved is saved.
    ~WorkflowDialog() override;

    QString root() const { return m_root; }

signals:
    void auditRequested();
    void reviewRequested();
    // `command` makes the release, and wants a terminal tab.
    void releaseRequested(const QString &command);

private:
    QGroupBox *checksBox();
    QGroupBox *roadmapBox();
    QGroupBox *changelogBox();
    QGroupBox *versionBox();

    // Runs the checks from `at` on; a build that fails ends them.
    void runCheck(int at);
    void checked(const QString &key, const QJsonObject &reply);
    void showOutput(const QString &title, const QString &text);
    void checksEnded();

    // Each button works only with its fields filled in and not locked.
    void refreshButtons();
    // Locks `fields` while what they hold is being saved, so that a second
    // click or new typing is not mixed up with it.
    void lock(const QList<QWidget *> &fields, bool locked);
    // Fill the section and open-item lists, a page at a time.
    void loadSections(int offset = 0);
    void loadOpenItems(int offset = 0);
    void addItem();
    void markDone();
    void addLine();
    void changeVersion();

    QString m_root;
    McpdRunner *m_checks;    // apart, so Stop ends the checks and nothing else
    McpdRunner *m_records;
    QMap<QString, QLabel *> m_states;   // by check key
    QPushButton *m_run = nullptr;
    QPushButton *m_stop = nullptr;
    QLabel *m_note = nullptr;
    QPlainTextEdit *m_output = nullptr;
    QGroupBox *m_roadmap = nullptr;
    QLineEdit *m_itemTitle = nullptr;
    QLineEdit *m_itemPlain = nullptr;
    QComboBox *m_itemKind = nullptr;
    QComboBox *m_itemSection = nullptr;
    QPushButton *m_itemAdd = nullptr;
    QLabel *m_itemSaid = nullptr;
    QComboBox *m_openItems = nullptr;
    int m_openItemsLoad = 0;   // counts loads, so a page of an older one is dropped
    QPushButton *m_itemDone = nullptr;
    QLabel *m_doneSaid = nullptr;
    QComboBox *m_lineKind = nullptr;
    QLineEdit *m_lineText = nullptr;
    QPushButton *m_lineAdd = nullptr;
    QLabel *m_lineSaid = nullptr;
    QLineEdit *m_version = nullptr;
    QPushButton *m_versionSet = nullptr;
    QLabel *m_versionSaid = nullptr;
};
