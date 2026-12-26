// The window that shows the active tab's Claude Code task list.

#pragma once

#include <QDialog>
#include <QPointer>
#include <QString>

class QLabel;
class QListWidget;
class ClaudeTaskListTracker;

// Read-only view of the focused tab's Claude Code task list.
//
// Mirrors ClaudeBgTasksDialog's lifetime model:
//   * Stores theme name + a QPointer to the tracker: the controller
//     that owns the tracker and this dialog are both MainWindow's
//     children, so neither is guaranteed to outlive the other.
//   * Connects tracker->tasksChanged → rebuild() for live updates.
//   * Non-modal, no QDialogButtonBox (Wayland QTBUG-79126
//     mitigation; see debug_wayland_modal_dialog memory).
class ClaudeTaskListDialog : public QDialog {
    Q_OBJECT

public:
    explicit ClaudeTaskListDialog(ClaudeTaskListTracker *tracker,
                                  QString themeName,
                                  QWidget *parent = nullptr);

private slots:
    void rebuild();
    // ANTS-1638 — right-click context menu on a list row. Slot
    // builds a QMenu with "Copy task text" / "Copy task ID" / "Copy
    // as markdown" and copies the selected variant into
    // QGuiApplication::clipboard(). Connected via
    // customContextMenuRequested on m_list. No-op when the cursor
    // isn't over a row.
    void showRowContextMenu(const QPoint &pos);

private:
    QPointer<ClaudeTaskListTracker> m_tracker;
    QString m_themeName;
    QPointer<QLabel> m_header;
    QPointer<QListWidget> m_list;
};
