// ANTS-7215 — the window listing a chat's permission checks: what Claude wanted
// to do, whether it was allowed, what decided, and which agent asked.

#pragma once

#include <QDialog>

#include <atomic>
#include <memory>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSortFilterProxyModel;
class QStandardItemModel;

class ClaudePermissionsDialog : public QDialog {
    Q_OBJECT
public:
    // `transcript` is the chat's JSONL file.
    ClaudePermissionsDialog(const QString &transcript, const QString &themeName,
                            QWidget *parent = nullptr);
    ~ClaudePermissionsDialog() override;

private:
    void load();     // reads the transcripts on a worker, then fills the list
    void applyFilter();

    QString m_transcript;
    QStandardItemModel *m_model = nullptr;
    QSortFilterProxyModel *m_shown = nullptr;
    QComboBox *m_which = nullptr;
    QLineEdit *m_search = nullptr;
    QLabel *m_summary = nullptr;
    QPushButton *m_refresh = nullptr;
    // Shared with the worker, which can outlive the window.
    std::shared_ptr<std::atomic_bool> m_stop = std::make_shared<std::atomic_bool>(false);
};
