// Every permission check a Claude Code session made, read from its transcript
// and its helper agents' (ANTS-7215). ClaudePermissionsDialog shows them.

#pragma once

#include <QList>
#include <QString>

#include <atomic>

struct ClaudePermission {
    enum class Outcome { Allowed, YouAllowed, YouRefused, Refused };

    qint64  atMs = 0;       // when Claude asked for the tool, 0 for unknown
    Outcome outcome = Outcome::Allowed;
    QString why;            // what decided it, in plain words
    QString tool;
    QString target;         // the command, file or address, else the whole input, on one line
    QString agent;          // the helper agent that asked, empty for the main chat

    // Whether Claude Code stopped to ask the user.
    bool asked() const { return outcome == Outcome::YouAllowed || outcome == Outcome::YouRefused; }
    bool refused() const { return outcome == Outcome::YouRefused || outcome == Outcome::Refused; }
};

namespace claudepermissions {

// Newest first. Reads whole files, so call it off the GUI thread; setting
// `stop` ends it early. The transcript records a check with the tool's result,
// so one whose tool has not finished is not listed.
QList<ClaudePermission> read(const QString &transcript, const std::atomic_bool &stop);

}  // namespace claudepermissions
