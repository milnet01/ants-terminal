// Tells the user when Claude in a tab they are not looking at needs them, and
// counts the tabs that wait (ANTS-5181).

#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QObject>
#include <QString>
#include <QTimer>

#include <functional>

class ClaudeWaitAlerts : public QObject {
    Q_OBJECT
public:
    enum class Mode { Off, Waiting, WaitingAndFinished };
    // Waiting: Claude shows a prompt it cannot pass. Finished: its turn is over.
    enum class State { None, Busy, Waiting, Finished };

    struct Tab {                     // one per pane that runs Claude
        const void *key = nullptr;   // the pane; to compare only
        const void *page = nullptr;  // the tab it is in; to compare only
        QString     name;
        State       state = State::None;
        bool        inView = false;  // the user is looking at it
    };
    struct Delays {
        int settleMs = 2000;    // a prompt answered sooner is not worth a notice
        int apartMs  = 15000;   // least time between two notices
    };

    // `mode` is asked for each notice, so a changed setting needs no call.
    ClaudeWaitAlerts(std::function<QList<Tab>()> tabs, std::function<Mode()> mode,
                     std::function<void(const QString &title, const QString &body)> show,
                     Delays delays, QObject *parent = nullptr);

    static Mode modeFromName(const QString &name);

    // Call whenever a Claude's state may have changed, or its tab closed. Many
    // calls at once cost one look.
    void noteChange();

signals:
    void waitingCountChanged(int count);

private:
    void look();   // reads the tabs, and starts the clock for what is new
    void tell();   // one notice for all that is still true

    struct Seen {
        State state = State::None;
        bool  owed = false;   // the user has yet to be told
    };

    std::function<QList<Tab>()> m_tabs;
    std::function<Mode()> m_mode;
    std::function<void(const QString &, const QString &)> m_show;
    Delays m_delays;
    QHash<const void *, Seen> m_seen;
    int m_waiting = 0;
    QTimer m_look;
    QTimer m_tell;
    QElapsedTimer m_sinceTold;
};
