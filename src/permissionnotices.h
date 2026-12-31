#pragma once

// ANTS-8109 — keeps the permission questions that wait, per tab, and lets the
// user answer one from its notice.
// Contract: tests/features/claude_permission_notice/spec.md.

#include "permissionask.h"

#include <QHash>
#include <QList>
#include <QObject>
#include <QString>

#include <functional>
#include <memory>

#include <sys/types.h>

class DesktopNotices;

class PermissionNotices : public QObject {
    Q_OBJECT
public:
    // `answer` sends a word to the question `token` names: "allow", "deny", or
    // "none" when nobody answers it here.
    // False: the word could not be sent.
    using Answer = std::function<bool(const QString &token, const QString &word)>;
    // The next question follows an answer after `followMs`: the second half of a
    // double click must not allow what the user has not read.
    PermissionNotices(std::unique_ptr<DesktopNotices> desktop, Answer answer, QObject *parent = nullptr,
                      int followMs = 1000);
    ~PermissionNotices() override;

    // `shell` names the tab, by the process id of its shell.
    void add(pid_t shell, const PermissionAsk &ask);
    // Shows the tab's oldest question. False where it has none or the desktop
    // shows no buttons.
    bool tell(pid_t shell, const QString &title);
    // The tab waits no longer, so its questions were answered elsewhere.
    void endWait(pid_t shell);
    // The one question was answered elsewhere.
    void withdraw(const QString &token);

signals:
    void allAnswered(pid_t shell);
    void tabWanted(pid_t shell);
    // Another question of the tab waits; tell() shows it.
    void nextWaits(pid_t shell, const QString &title);
    void notShown(const QString &title);

private:
    void follow(pid_t shell, const QString &title);
    void choose(pid_t shell, const QString &title, const QString &token, const QString &button);

    std::unique_ptr<DesktopNotices> m_desktop;
    Answer m_answer;
    int m_followMs;
    QHash<pid_t, QList<PermissionAsk>> m_asks;
};
