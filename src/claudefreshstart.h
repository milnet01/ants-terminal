// ANTS-7883 — clear the Claude Code session in a tab and send it a prompt.
//
// Types /clear, waits until Claude Code records a new session that is idle,
// then hands over the prompt. It waits for that record, not for a fixed time:
// text sent while Claude Code still clears is lost or joins the old session.

#pragma once

#include <QByteArray>
#include <QString>

#include <functional>

class QObject;

namespace ClaudeFreshStart {

// The longest selection offered as a prompt, in characters.
constexpr int kMaxPromptChars = 20000;

struct Session {
    QString id;          // empty when Claude Code records none
    bool idle = false;
};

// What run() needs of the tab, so a test can stand in for it.
struct Port {
    std::function<void(const QByteArray &)> type;     // keys, as typed
    std::function<void(const QString &)> submit;      // pastes, then Enter
    std::function<Session()> session;                 // the session now
    std::function<void(const QString &)> failed;      // why nothing was sent
};

// The selection as a prompt: the margin every line shares and the blanks
// around it are dropped. Empty when nothing is left.
QString promptFrom(const QString &selection);

// Clears the session and submits `prompt` to the new one. When no new session
// appears within `timeoutMs`, sends nothing and calls port.failed. Deleting
// `owner` stops it.
void run(QObject *owner, Port port, const QString &prompt, int pollMs = 100,
         int timeoutMs = 10000);

}  // namespace ClaudeFreshStart
