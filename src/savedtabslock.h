#pragma once

// SavedTabsLock — which running copy of Ants owns the saved tabs (ANTS-8089).
//
// The first copy holds the lock while it runs. A later copy is refused at once
// and leaves the saved tabs alone. A copy that is closing marks the lock file,
// and one started meanwhile waits for it: that is a relaunch, not a second
// copy, and it must reopen the tabs being saved. The kernel drops the lock when
// its holder dies, so a crash leaves nothing to clean up.

#include "fileturn.h"

#include <QByteArray>
#include <QDeadlineTimer>
#include <QFile>
#include <QString>
#include <QThread>

#include <memory>

#include <unistd.h>

class SavedTabsLock {
public:
    // A guess at more than the save at close takes with many full tabs.
    static constexpr int kClosingWaitMs = 20000;

    explicit SavedTabsLock(const QString &path, int closingWaitMs = kClosingWaitMs) {
        const QDeadlineTimer deadline(closingWaitMs);
        for (;;) {
            m_turn = std::make_unique<FileTurn>(FileTurn::AtPath{}, path, 0);
            if (m_turn->held() || deadline.hasExpired() || !holderIsClosing(path)) break;
            QThread::msleep(20);
        }
        // The last holder's mark; left in place, it would make a second copy wait.
        if (m_turn->fd() >= 0 && ::ftruncate(m_turn->fd(), 0) != 0)
            qWarning("SavedTabsLock: could not clear %s", qUtf8Printable(path));
    }

    // True also when no lock file could be made: tabs are then saved as if this
    // were the only copy.
    bool held() const { return m_turn->held(); }

    void markClosing() {
        if (m_turn->fd() >= 0 && ::pwrite(m_turn->fd(), kClosing, sizeof kClosing - 1, 0) < 0)
            qWarning("SavedTabsLock: could not mark the lock as closing");
    }

private:
    static constexpr char kClosing[] = "closing";

    static bool holderIsClosing(const QString &path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) && f.readAll() == kClosing;
    }

    std::unique_ptr<FileTurn> m_turn;
};
