// ANTS-5185 — the Claude panel's Notes page: what the user wants Claude to keep
// to in the current tab's project. The add-on (hooks/notes.js) gives it to Claude.
// Contract: tests/features/claude_notes/spec.md.

#pragma once

#include <QByteArray>
#include <QTimer>

#include <functional>

#include "claudepanel.h"

class QLabel;
class QPlainTextEdit;

class ClaudeNotesPage : public ClaudePanelPage {
    Q_OBJECT
public:
    // `project`: the current tab's, as an absolute folder.
    explicit ClaudeNotesPage(std::function<QString()> project, QWidget *parent = nullptr);
    ~ClaudeNotesPage() override;

    void refresh() override;
    void setThemeColors(const QColor &background, const QColor &text) override;

    // Where a project's notes are. notes.js finds the same file.
    static QString fileOf(const QString &project);

private:
    bool save();   // false when the text could not be kept
    void showHint();

    std::function<QString()> m_projectNow;
    QString m_project;     // whose notes show
    QByteArray m_onDisk;   // its file, as last read or written
    bool m_failed = false;
    QLabel *m_heading = nullptr;
    QLabel *m_hint = nullptr;
    QPlainTextEdit *m_text = nullptr;
    QTimer m_saveSoon;
};
