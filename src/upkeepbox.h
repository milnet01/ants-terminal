// ANTS-1108 — the Leftovers part of Tools › Workflow: roadmap items that are
// still open though a commit names them, comments that name something that is
// gone, and a test file started from a spec's rules. It writes no file.
// Contract: tests/features/workflow_window/spec.md INV-10 and INV-11.
//
// Object names the tests read: workflowLook, workflowUpkeepSaid,
// workflowUpkeepOutput, workflowSpec, workflowTestLanguage, workflowTestStart.
#pragma once

#include <QGroupBox>
#include <QSet>
#include <QString>
#include <QStringList>

class McpdRunner;
class QComboBox;
class QJsonArray;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;

class UpkeepBox : public QGroupBox {
    Q_OBJECT
public:
    UpkeepBox(const QString &mcpd, const QString &root, QWidget *parent = nullptr);
    ~UpkeepBox() override;

    enum class Language { Cpp, Python };
    // A test file with one case for each of `invariants` (spec_query's list).
    // Each case is skipped until someone writes it, so none reads as passed.
    static QString testStarter(const QString &specPath, const QJsonArray &invariants, Language language);

private:
    void setBusy(bool busy, const QString &said);
    void show(const QString &text, const QString &said);
    // The three steps of one look, in turn.
    void look();
    void findOpenItems(const QSet<QString> &named, const QString &range, int offset);
    void findDeadComments();
    void browse();
    void startTest();

    QString m_root;
    McpdRunner *m_runner;
    bool m_busy = false;
    QStringList m_open;     // this look's open items
    QStringList m_found;    // the paragraphs it has found so far
    QStringList m_failed;   // the steps that could not be done
    QPushButton *m_look;
    QLineEdit *m_spec;
    QComboBox *m_language;
    QPushButton *m_start;
    QLabel *m_said;
    QPlainTextEdit *m_output;
};
