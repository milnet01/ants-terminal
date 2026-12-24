#include "workflowpack.h"

#include "claudeplugincli.h"
#include "config.h"
#include "configpaths.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>

using ants::claude_plugin::lastLine;
using ants::claude_plugin::marketplaceIn;
using ants::claude_plugin::pluginIn;
using ants::claude_plugin::pluginInstalls;
using ants::claude_plugin::run;

namespace {

// A copy of `from` at `to`, hidden files and permissions kept.
bool copyTree(const QString &from, const QString &to) {
    if (!QDir().mkpath(to)) return false;
    QDirIterator it(from, QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QFileInfo src(it.next());
        const QString dest = to + QLatin1Char('/') + QDir(from).relativeFilePath(src.filePath());
        const bool ok = src.isDir() ? QDir().mkpath(dest) : QFile::copy(src.filePath(), dest);
        if (!ok) return false;
    }
    return true;
}

// Whether a `marketplace list --json` answer lists Ants' own copy.
bool isOurs(const QByteArray &json) {
    const QString at = ants::claude_plugin::marketplaceLocation(
        json, QString::fromLatin1(WorkflowPackSwitch::kMarketplace));
    return !at.isEmpty() && QDir::cleanPath(at) == QDir::cleanPath(WorkflowPackSwitch::userCopyDir());
}

QString pluginCacheDir() {
    return ConfigPaths::claudeHome() + QStringLiteral("/plugins/cache/") +
           QString::fromLatin1(WorkflowPackSwitch::kMarketplace);
}

}  // namespace

QStringList WorkflowPackSwitch::defaultPackDirs() {
    const QString rel = QStringLiteral("/share/ants-terminal/claude-workflow");
    return {QDir::cleanPath(QCoreApplication::applicationDirPath() +
                            QStringLiteral("/..") + rel),
            QStringLiteral("/usr/local") + rel, QStringLiteral("/usr") + rel};
}

QString WorkflowPackSwitch::findPack(const QStringList &dirs) {
    for (const QString &d : dirs)
        if (QFileInfo::exists(d + QStringLiteral("/.claude-plugin/marketplace.json"))) return d;
    return {};
}

QString WorkflowPackSwitch::userCopyDir() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) +
           QStringLiteral("/ants-terminal/claude-workflow");
}

WorkflowPackSwitch::WorkflowPackSwitch(Config *config, QStringList packDirs, QObject *parent)
    : QObject(parent), m_config(config), m_packDirs(std::move(packDirs)) {}

void WorkflowPackSwitch::finish(bool on, const QString &status) {
    m_running = false;
    emit finished(on, status + QLatin1Char(' ') + ants::claude_plugin::reloadNote());
}

void WorkflowPackSwitch::turnOn() {
    if (m_running) return;
    m_running = true;
    const QString pack = findPack(m_packDirs);
    if (pack.isEmpty())
        return finish(false, QStringLiteral("Off: this install of Ants does not carry "
                                            "the workflow pack."));
    const QString mkt = QString::fromLatin1(kMarketplace);
    run(this, {"plugin", "marketplace", "list", "--json"},
        [this, mkt, pack](int code, const QByteArray &out, const QByteArray &err) {
            if (code != 0)
                return finish(false, QStringLiteral("Off: could not list Claude Code's "
                                                    "marketplaces (%1).")
                                         .arg(lastLine(err, out)));
            const bool exists = marketplaceIn(out, mkt);
            // Ours is re-copied each time, so a newer Ants brings its newer pack.
            if (!exists || isOurs(out)) {
                const QString copy = userCopyDir();
                // Built beside the live copy, which stays until the new one
                // is whole.
                const QString fresh = copy + QStringLiteral(".new");
                QDir(fresh).removeRecursively();
                const bool made = copyTree(pack, fresh) &&
                                  (QDir(copy).removeRecursively() && QDir().rename(fresh, copy));
                if (!made) {
                    QDir(fresh).removeRecursively();
                    return finish(false, QStringLiteral("Off: could not copy the pack to %1.")
                                             .arg(copy));
                }
            }
            const QStringList args = exists
                ? QStringList{"plugin", "marketplace", "update", mkt}
                : QStringList{"plugin", "marketplace", "add", userCopyDir()};
            run(this, args, [this, exists](int c, const QByteArray &o, const QByteArray &e) {
                if (c != 0 && !exists) QDir(userCopyDir()).removeRecursively();
                if (c != 0)
                    return finish(false, QStringLiteral("Off: could not add the workflow "
                                                        "pack to Claude Code (%1).")
                                             .arg(lastLine(e, o)));
                install();
            });
        });
}

void WorkflowPackSwitch::install() {
    const QString plugin = QString::fromLatin1(kPlugin);
    run(this, {"plugin", "list", "--json"},
        [this, plugin](int code, const QByteArray &out, const QByteArray &err) {
            if (code != 0)
                return finish(false, QStringLiteral("Off: could not list the plugins (%1).")
                                         .arg(lastLine(err, out)));
            // A project's own install leaves the pack off everywhere else.
            const auto listed = pluginIn(out, plugin, QStringLiteral("user"));
            const auto done = [this](const QString &note) {
                m_config->setClaudeWorkflowPackEnabled(true);
                finish(true, QStringLiteral("On: new Claude Code sessions have the "
                                            "workflow pack's skills.") + note);
            };
            const auto switchOn = [this, plugin, listed, done](const QString &note) {
                if (listed.found && listed.enabled) return done(note);
                const QStringList args = listed.found
                    ? QStringList{"plugin", "enable", plugin, "--scope", "user"}
                    : QStringList{"plugin", "install", plugin, "--scope", "user"};
                run(this, args, [this, done, note](int c, const QByteArray &o,
                                                   const QByteArray &e) {
                    if (c != 0)
                        return finish(false, QStringLiteral("Off: could not install the "
                                                            "workflow pack (%1).")
                                                 .arg(lastLine(e, o)));
                    done(note);
                });
            };
            if (!listed.found) return switchOn(QString());
            // An installed plugin stays at its version until it is updated.
            run(this, {"plugin", "update", plugin, "--scope", "user"},
                [switchOn](int c, const QByteArray &o, const QByteArray &e) {
                    switchOn(c == 0 ? QString()
                                    : QStringLiteral(" It could not be updated (%1).")
                                          .arg(lastLine(e, o)));
                });
        });
}

void WorkflowPackSwitch::uninstallEach(QList<ants::claude_plugin::Install> left,
                                       const std::function<void()> &done) {
    if (left.isEmpty()) return done();
    const ants::claude_plugin::Install at = left.takeFirst();
    // A deleted project folder: there is nowhere to uninstall it from.
    if (!at.projectPath.isEmpty() && !QFileInfo(at.projectPath).isDir())
        return uninstallEach(left, done);
    run(this, {"plugin", "uninstall", QString::fromLatin1(kPlugin), "--scope", at.scope},
        [this, left, done](int c, const QByteArray &o, const QByteArray &e) {
            if (c != 0)
                return finish(true, QStringLiteral("Still on: could not uninstall "
                                                   "the workflow pack (%1).")
                                        .arg(lastLine(e, o)));
            uninstallEach(left, done);
        },
        at.projectPath);
}

void WorkflowPackSwitch::turnOff() {
    if (m_running) return;
    m_running = true;
    const QString plugin = QString::fromLatin1(kPlugin);
    const QString mkt = QString::fromLatin1(kMarketplace);
    const auto done = [this](const QString &note) {
        m_config->setClaudeWorkflowPackEnabled(false);
        finish(false, QStringLiteral("Off: the workflow pack is uninstalled.") + note);
    };
    // Only Ants' own marketplace goes. `marketplace remove` leaves the
    // plugin cache behind (checked 2026-12-18), so it goes by hand.
    const auto removeOurs = [this, mkt, done] {
        run(this, {"plugin", "marketplace", "list", "--json"},
            [this, mkt, done](int code, const QByteArray &out, const QByteArray &err) {
                if (code != 0)
                    return done(QStringLiteral(" Its marketplace was left: could not list "
                                               "them (%1).").arg(lastLine(err, out)));
                if (!isOurs(out)) return done(QString());
                run(this, {"plugin", "marketplace", "remove", mkt},
                    [done](int c, const QByteArray &o, const QByteArray &e) {
                        if (c != 0)
                            return done(QStringLiteral(" Its marketplace could not be "
                                                       "removed (%1).").arg(lastLine(e, o)));
                        QDir(pluginCacheDir()).removeRecursively();
                        QDir(userCopyDir()).removeRecursively();
                        done(QString());
                    });
            });
    };
    run(this, {"plugin", "list", "--json"},
        [this, plugin, removeOurs](int code, const QByteArray &out, const QByteArray &err) {
            if (code != 0)
                return finish(true, QStringLiteral("Still on: could not list the plugins (%1).")
                                        .arg(lastLine(err, out)));
            uninstallEach(pluginInstalls(out, plugin), removeOurs);
        });
}
