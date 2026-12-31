#include "permissionnotices.h"

#include "desktopnotices.h"

#include <QTimer>

#include <algorithm>
#include <utility>

namespace {

const QString kAllow = QStringLiteral("allow");
const QString kDeny = QStringLiteral("deny");
const QString kTab = QStringLiteral("tab");
const QString kNone = QStringLiteral("none");

constexpr qsizetype kMostAsks = 16;   // per tab

}  // namespace

PermissionNotices::PermissionNotices(std::unique_ptr<DesktopNotices> desktop, Answer answer, QObject *parent,
                                     int followMs)
    : QObject(parent), m_desktop(std::move(desktop)), m_answer(std::move(answer)), m_followMs(followMs) {}

PermissionNotices::~PermissionNotices() {
    const QList<pid_t> shells = m_asks.keys();
    for (pid_t shell : shells) endWait(shell);
}

void PermissionNotices::add(pid_t shell, const PermissionAsk &ask) {
    QList<PermissionAsk> &asks = m_asks[shell];
    if (asks.size() < kMostAsks) asks.append(ask);
    else m_answer(ask.token, kNone);
}

bool PermissionNotices::tell(pid_t shell, const QString &title) {
    const QList<PermissionAsk> asks = m_asks.value(shell);
    if (asks.isEmpty()) return false;
    const PermissionAsk &ask = asks.first();
    QList<DesktopNotices::Button> buttons;
    if (ask.mayAllow) buttons.append({kAllow, tr("Allow")});
    buttons.append({kDeny, tr("Deny")});
    buttons.append({kTab, tr("Open Tab")});
    return m_desktop->show(ask.token, title, ask.text, buttons,
                           [this, shell, title, token = ask.token](const QString &button) {
        choose(shell, title, token, button);
    }, [this, title] { emit notShown(title); });
}

void PermissionNotices::follow(pid_t shell, const QString &title) {
    QTimer::singleShot(m_followMs, this, [this, shell, title] {
        if (!m_asks.value(shell).isEmpty()) emit nextWaits(shell, title);
    });
}

void PermissionNotices::choose(pid_t shell, const QString &title, const QString &token, const QString &button) {
    const auto it = m_asks.find(shell);
    if (it == m_asks.end()) return;
    const auto ask = std::find_if(it->begin(), it->end(), [&](const PermissionAsk &a) { return a.token == token; });
    if (ask == it->end()) return;
    if (button == kTab) {
        emit tabWanted(shell);
        return;
    }
    if (button != kDeny && !(button == kAllow && ask->mayAllow)) return;
    if (!m_answer(token, button)) {
        emit tabWanted(shell);   // only the question on the screen can still be answered
        return;
    }
    it->erase(ask);
    if (it->isEmpty()) {
        m_asks.erase(it);
        emit allAnswered(shell);
    } else if (button == kAllow) {
        follow(shell, title);
    }
    // A refusal stops Claude, and the tab then waits no longer: endWait() ends the rest.
}

void PermissionNotices::withdraw(const QString &token) {
    for (auto it = m_asks.begin(); it != m_asks.end(); ++it) {
        if (it->removeIf([&](const PermissionAsk &a) { return a.token == token; }) == 0) continue;
        m_answer(token, kNone);
        m_desktop->close(token);
        if (it->isEmpty()) m_asks.erase(it);
        return;
    }
}

void PermissionNotices::endWait(pid_t shell) {
    const QList<PermissionAsk> asks = m_asks.take(shell);
    for (const PermissionAsk &ask : asks) {
        m_answer(ask.token, kNone);
        m_desktop->close(ask.token);
    }
}
