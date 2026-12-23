#pragma once

// ANTS-5570 — the Settings switch for the Claude Code workflow pack Ants
// carries: share/ants-terminal/claude-workflow/, a copy of claude-config's
// ants-workflow plugin that tools/sync-workflow-pack.sh refreshes.
//
// On: copy the pack to userCopyDir(), which outlives this Ants (an AppImage's
// own folder goes when it exits), add that copy as Claude Code's
// "ants-workflow" marketplace, and install the plugin for the user, updating it
// first when Claude Code already lists it. Off:
// uninstall the plugin at every scope Claude Code lists it. The marketplace
// is Ants' own when Claude Code lists its installLocation as userCopyDir():
// only then is it re-copied on and removed off, with its plugin cache and the
// copy. One the user added elsewhere is refreshed, never copied over or
// removed. Each step runs only after the one before it succeeded.

#include "claudeplugincli.h"

#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>

class Config;

class WorkflowPackSwitch : public QObject {
    Q_OBJECT

public:
    static constexpr const char *kMarketplace = "ants-workflow";
    static constexpr const char *kPlugin = "ants-workflow@ants-workflow";

    // Where Ants looks for the pack it carries: ../share beside the binary,
    // then /usr/local and /usr.
    static QStringList defaultPackDirs();
    // The first of `dirs` holding a pack, else empty.
    static QString findPack(const QStringList &dirs);
    // The copy the marketplace points at.
    static QString userCopyDir();

    WorkflowPackSwitch(Config *config, QStringList packDirs, QObject *parent);
    void turnOn();
    void turnOff();
    bool isRunning() const { return m_running; }

signals:
    void finished(bool on, const QString &status);

private:
    void install();
    // Uninstalls the plugin at each of `left` in turn, then runs `done`. The
    // first failure ends the switch, still on.
    void uninstallEach(QList<ants::claude_plugin::Install> left,
                       const std::function<void()> &done);
    void finish(bool on, const QString &status);

    Config *m_config;
    QStringList m_packDirs;
    bool m_running = false;
};
