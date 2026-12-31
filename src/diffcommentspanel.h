// The comment list and editor beside Review Changes' text.

#pragma once

#include "diffcomments.h"

#include <QWidget>

#include <functional>

class QLabel;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QTextBrowser;

class DiffCommentsPanel : public QWidget {
    Q_OBJECT

public:
    DiffCommentsPanel(QTextBrowser *viewer, QWidget *parent,
                      std::function<QString(const QList<diffcomments::Comment> &)> giveToClaude);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void showMenu(const QPoint &position, const QPoint &globalPosition, bool keyboard);
    void openEditor(const diffcomments::Line &line, int row = -1);
    void addComment();
    void closeEditor();
    void editSelected();
    void removeSelected();
    void updateControls();
    bool hasUnsent() const;
    void askToDiscard();

    QTextBrowser *m_viewer;
    bool m_canComment;
    QWidget *m_editorRow;
    QLabel *m_location;
    QPlainTextEdit *m_editor;
    QListWidget *m_list;
    QLabel *m_refusal;   // why the comments were not given, until the next step
    QPushButton *m_remove;
    QPushButton *m_give;
    QList<diffcomments::Comment> m_comments;
    diffcomments::Line m_line{};
    int m_editingRow = -1;
};
