// ANTS-1057 — File → New Project…: a name, a folder and a template, and
// ProjectTemplate::create makes the project without Claude. Also opened by the
// Claude Projects window's New Project button.
//
// Object names the tests read: newProjectName, newProjectFolder,
// newProjectTemplate, newProjectPrefix, newProjectBlank_<NAME> for each blank
// the template asks for, newProjectStartClaude, newProjectStatus,
// newProjectCreate.
#pragma once

#include "projecttemplate.h"

#include <QDialog>
#include <QList>
#include <QString>
#include <QStringList>

class Config;
class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;

class NewProjectDialog : public QDialog {
    Q_OBJECT
public:
    struct Options {
        QStringList packDirs;   // where the workflow pack may be
        QString mcpd;           // the ants-mcpd that registers the project
    };
    // Reads the machine: the pack Ants ships and the ants-mcpd beside it.
    static Options detect();

    NewProjectDialog(Config *config, const Options &options, QWidget *parent = nullptr);

    // The folder new projects go in.
    void setParentFolder(const QString &dir);

    // Esc and the close button too: not while the project is being made.
    void reject() override;

signals:
    // Once at most, as the window closes: when the project is made, or on Open
    // It where there were notes to read first.
    void projectReady(const QString &path, bool startClaude);

private:
    void addTemplates();
    void chooseTemplateFolder();
    // Re-reads the chosen template and shows a field for each blank it asks for.
    void loadTemplate();
    QString targetDir() const;
    // What stops the project being made, or empty.
    QString problem() const;
    void refresh();
    void create();
    void finished(const ProjectTemplate::Result &result);

    Config *m_config;
    Options m_options;
    QLineEdit *m_name;
    QLineEdit *m_folder;
    QComboBox *m_template;
    QLineEdit *m_prefix;
    QFormLayout *m_form;
    QList<QLineEdit *> m_blanks;
    QCheckBox *m_startClaude;
    QLabel *m_status;
    QPushButton *m_cancel;
    QPushButton *m_create;
    QWidget *m_fields;
    int m_templateIndex = 0;      // the last usable choice, for a cancelled Browse
    bool m_working = false;       // create() has not reported back yet
    bool m_prefixTyped = false;   // the user's own prefix is never replaced
    QString m_templateProblem;
    QString m_readyPath;          // the project made, waiting for Open
};
