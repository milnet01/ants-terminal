// The window that shows Claude Code's background tasks and their live output.

#pragma once

#include <QHash>
#include <QDialog>
#include <QFileSystemWatcher>
#include <QPointer>
#include <QString>
#include <QTimer>

class QLabel;
class QTextEdit;
class QPushButton;
class ClaudeBgTaskTracker;

// Live-tail dialog for Claude Code background tasks. Mirrors the
// Review Changes dialog's update model:
//
//   • QFileSystemWatcher on each task's .output file plus the tracker's
//     transcript path (to pick up new starts / completions).
//   • Debounce watcher signals through a 200 ms QTimer so a noisy
//     stdout doesn't thrash the renderer.
//   • Skip-identical-HTML guard via a per-dialog hash of the last page.
//   • Capture vbar/hbar value before setHtml, restore after with a
//     qMin clamp — preserves scroll position across live refreshes.
class ClaudeBgTasksDialog : public QDialog {
    Q_OBJECT

public:
    explicit ClaudeBgTasksDialog(ClaudeBgTaskTracker *tracker,
                                 const QString &themeName,
                                 QWidget *parent = nullptr);

private slots:
    void scheduleRebuild();
    void rebuild();

private:
    void rewatch();

    // ANTS-5049 — the owning tab can close while this dialog is open, and
    // untrackBgShell deletes the tracker; a QPointer nulls itself then.
    QPointer<ClaudeBgTaskTracker> m_tracker;
    QString m_themeName;
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    QPointer<QTextEdit> m_viewer;
    QPointer<QLabel> m_liveStatus;
    size_t m_lastHtmlHash = 0;   // ANTS-5203 — hash of the last page shown
    bool m_rendered = false;
    // ANTS-7345 — a task's output tail, HTML-escaped, and the file size and
    // modification time it was read at (-1: never read, or no file). A file is
    // read again only when one of them changes. A finished task's tail is
    // checked once after it finishes, then kept (ANTS-5092).
    struct OutputTail {
        QString html;
        qint64 size = -1;
        qint64 mtimeMs = -1;
        bool settled = false;   // the finished task's last read is in
    };
    QHash<QString, OutputTail> m_outputTails;   // task id → its tail
};
