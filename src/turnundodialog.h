// ANTS-5171 — Go Back to Before a Step: the tab's Claude steps on the left, the
// files that differ from before the chosen one on the right.
//
// Contract: docs/specs/ANTS-5171-undo-claude-step.md § 2.6.
#pragma once

#include "sessiondigest.h"
#include "turnsnapshot.h"

#include <QDialog>
#include <QSet>

#include <functional>

class QComboBox;
class QLabel;
class QListWidget;
class QPushButton;
class QTreeWidget;

class TurnUndoDialog : public QDialog {
    Q_OBJECT
public:
    // `folder` is any folder of the project, `transcript` the tab's chat, empty
    // where no Claude runs in the tab.
    TurnUndoDialog(const QString &folder, const QString &transcript, const QString &theme,
                   QWidget *parent);

    // The rows of `plan` that start ticked: those the steps account for, and
    // each file that is gone now. Looks at the files, so it runs on a worker.
    static QSet<QString> ticked(const turnsnapshot::Plan &plan, const QList<SessionDigest::Step> &steps);

    // Not while files are being written: the answer would be lost.
    void reject() override;

private:
    struct Chat {
        QString transcript;
        qint64 lastMs = 0;  // its newest copy; 0 for the tab's own
    };
    // One line of the list on the left.
    struct Entry {
        qint64 ms = 0;
        QString text;
        turnsnapshot::Snapshot copy;  // id empty: none was kept
        qsizetype step = -1;          // in m_steps; -1: before a restore
    };
    struct Loaded;
    struct Shown;
    struct Chosen {
        QStringList back, removed;
        bool isEmpty() const { return back.isEmpty() && removed.isEmpty(); }
    };

    // `wanted` is the chat to list; empty: the tab's own, or else the newest.
    static Loaded read(const QString &folder, const QString &own, const QString &wanted);
    void load();
    void showSteps(const Loaded &loaded);
    void showFiles();
    void fillFiles(const Shown &shown);
    void ask();
    void putBack();
    void restore(const Chosen &paths, const QString &done);
    void setBusy(bool busy);
    void updateButtons();
    Chosen chosen() const;

    const QString m_folder;
    const QString m_transcript;
    QList<Chat> m_chats;
    QList<SessionDigest::Step> m_steps;  // oldest first, as read
    QList<Entry> m_entries;              // newest first, one per row
    turnsnapshot::Plan m_plan;
    QString m_undone;           // the restore that Put It Back takes back
    bool m_loaded = false;      // the list was shown once
    bool m_busy = false;
    bool m_writing = false;
    bool m_comparing = false;   // one at a time: each holds the store, which the hook waits for
    bool m_compareAgain = false;
    bool m_askWhenShown = false;
    QLabel *m_about;
    QComboBox *m_chatBox;
    QListWidget *m_stepList;
    QTreeWidget *m_files;
    QLabel *m_filesNote;
    QLabel *m_notice;
    QPushButton *m_putBack;
    QPushButton *m_go;
};
