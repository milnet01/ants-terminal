// The non-modal list of Claude sessions in this window.
#pragma once

#include <QDialog>

class QLabel;
class QTreeWidget;
class SessionManagerController;

class SessionManagerDialog : public QDialog {
    Q_OBJECT
public:
    SessionManagerDialog(SessionManagerController *controller, const QString &theme, QWidget *parent);
    void refresh();

private:
    SessionManagerController *m_controller;
    QLabel *m_summary;
    QTreeWidget *m_tree;
};
