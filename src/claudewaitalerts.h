// Tells the user when Claude, or a program that says so (ANTS-8107), needs them
// in a tab they are not looking at, and counts the tabs that wait (ANTS-5181).

#pragma once

#include <QDeadlineTimer>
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
    // Waiting: it cannot go on without the user. Finished: Claude's turn or the
    // program's work is over. Failed: a program said so; Claude never does.
    enum class State { None, Busy, Waiting, Finished, Failed };

    struct Tab {                     // one per pane that runs one of them
        const void *key = nullptr;   // the pane; to compare only
        const void *page = nullptr;  // the tab it is in; to compare only
        QString     name;
        State       state = State::None;
        bool        inView = false;  // the user is looking at it
        QString     program = {};    // what to call it, where it is not Claude
    };
    struct Delays {
        int settleMs = 2000;    // a prompt answered sooner is not worth a notice
        int apartMs  = 15000;   // least time between two notices
    };

    // `pane`: the one Claude the notice says is waiting; null for any other notice.
    using Show = std::function<void(const QString &title, const QString &body, const void *pane)>;

    // `mode` is asked for each notice, so a changed setting needs no call.
    ClaudeWaitAlerts(std::function<QList<Tab>()> tabs, std::function<Mode()> mode, Show show,
                     Delays delays, QObject *parent = nullptr);

    static Mode modeFromName(const QString &name);

    // Call whenever the state of one of them may have changed, or its tab closed. Many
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
    Show m_show;
    Delays m_delays;
    QHash<const void *, Seen> m_seen;
    int m_waiting = 0;
    QTimer m_look;
    QTimer m_tell;
    QDeadlineTimer m_settledBy;   // new waits do not put a notice off past this
    QElapsedTimer m_sinceTold;
};
