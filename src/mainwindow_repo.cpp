// ANTS-1677 mainwindow piece 9/9 — repository state and updates
#include "mainwindow.h"
#include "antsversion.h"
#include "gitorigin.h"          // ANTS-6720 — shared with session_message
#include "gitrepo.h"            // ANTS-6187 — shared with the branch chip
#include "repobadge.h"          // ANTS-6295 — the query, and the open-work text
#include "mainwindow_internal.h"
#include "terminalwidget.h"
#include "diffviewer.h"
#include "filemapdialog.h"
#include "claudesetup.h"
#include "workflowdialog.h"
#include "futurecallback.h"
#include "gitwrap.h"
#include "remotecontrol.h"
#include "roadmapdialog.h"
#include "themes.h"             // ANTS-1325: include directly where Themes:: is called
#include "shellutils.h"
#include "hostexec.h"          // ANTS-5598 — git and gh run on the host inside a Flatpak
#include "themedstylesheet.h"
#include "selfupdate.h"           // ANTS-5560 — the self-updater
#include <QJsonObject>
#include <QDateTime>
#include <QDesktopServices>
#include <QUrl>
#include <QPointer>
#include <QStandardPaths>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QFile>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QJsonDocument>
#include <QTimer>
#include <QJsonValue>

using namespace mainwindowdetail;

void MainWindow::hideRepoBadges() {
    if (m_repoVisibilityLabel) m_repoVisibilityLabel->hide();
    if (m_repoOpenWorkLabel) m_repoOpenWorkLabel->hide();
    if (m_repoChecksLabel) m_repoChecksLabel->hide();
}

void MainWindow::showRepoBadges(const RepoBadge::Stats &stats, const QString &slug) {
    if (stats.visibility.isEmpty()) { hideRepoBadges(); return; }
    const Theme &th = Themes::byName(m_currentTheme);
    // Cache hits come here every 2 s tick; an unchanged sheet is not set
    // again, as the branch chip does. No left margin: the chips sit flush
    // against the branch chip before them.
    const auto paint = [&th](QLabel *chip, const QColor &colour, const QString &text) {
        const QString qss =
            themedstylesheet::buildChipStylesheet(th, colour, /*leftMarginPx=*/0);
        if (chip->styleSheet() != qss) chip->setStyleSheet(qss);
        chip->setText(text);
        chip->show();
    };
    const bool isPublic =
        stats.visibility.compare(QStringLiteral("PUBLIC"), Qt::CaseInsensitive) == 0;
    paint(m_repoVisibilityLabel, isPublic ? th.ansi[2] : th.ansi[3],
          isPublic ? tr("Public") : tr("Private"));
    m_repoVisibilityLabel->setToolTip(tr("%1 on GitHub").arg(slug));

    // Plain text colour: open work is a fact, not a state, and the state
    // colours beside it already mean something.
    const QColor ink = Themes::readable(th.textPrimary, th.bgSecondary, 4.5);
    const QString open = RepoBadge::openWorkHtml(stats, slug, ink.name());
    m_repoOpenWorkLabel->setVisible(!open.isEmpty());
    if (!open.isEmpty()) {
        paint(m_repoOpenWorkLabel, ink, open);
        m_repoOpenWorkLabel->setToolTip(
            tr("Open on %1. Click a count to see the list on GitHub.\n"
               "Asked every 2 minutes.").arg(slug));
    }

    // Only a failure is coloured: it is the one that needs the user.
    const RepoBadge::Checks &checks = stats.checks;
    const QColor checksInk = checks.state == RepoBadge::Checks::State::Failed
        ? Themes::readable(th.ansi[1], th.bgSecondary, 4.5) : ink;
    const QString checksText = RepoBadge::checksHtml(checks, slug, checksInk.name());
    m_repoChecksLabel->setVisible(!checksText.isEmpty());
    if (checksText.isEmpty()) return;
    paint(m_repoChecksLabel, checksInk, checksText);
    QString tip = tr("The latest checks on GitHub for this branch, on commit %1.").arg(checks.commit.left(7));
    if (!checks.failed.isEmpty()) tip += QLatin1Char(' ') + tr("Failed: %1.").arg(checks.failed);
    // The check's name is GitHub's text, so it is escaped.
    m_repoChecksLabel->setToolTip(QStringLiteral("<qt>%1<br>%2</qt>")
        .arg(tip.toHtmlEscaped(), tr("Click to open them. Asked every 2 minutes.")));
}

void MainWindow::refreshRepoVisibility() {
    if (!m_repoVisibilityLabel || !m_repoOpenWorkLabel || !m_repoChecksLabel) return;

    // Probe `gh` once per session — caching the result avoids a
    // shell-out on every tab switch when the binary is missing.
    if (!m_ghAvailableProbed) {
        m_ghAvailable = !QStandardPaths::findExecutable(
            QStringLiteral("gh")).isEmpty();
        m_ghAvailableProbed = true;
    }
    if (!m_ghAvailable) { hideRepoBadges(); return; }

    QString cwd;
    if (auto *t = focusedTerminal()) cwd = t->shellCwd();
    if (cwd.isEmpty()) { hideRepoBadges(); return; }

    const QString repoRoot = GitRepo::rootOf(cwd);
    if (repoRoot.isEmpty()) { hideRepoBadges(); return; }

    const QString slug = GitOrigin::githubRepo(repoRoot);
    if (slug.isEmpty()) { hideRepoBadges(); return; }

    // The last answer for this repo stays up while a new one is fetched, so
    // the chips do not blink; only the checks are of one branch. Without an
    // answer they hide: they may still show the tab just left.
    const QString branch = GitRepo::branchOf(repoRoot);
    const auto it = m_repoVisibilityCache.constFind(repoRoot);
    const bool known = it != m_repoVisibilityCache.constEnd() && it->branch == branch;
    RepoBadge::Stats last = it != m_repoVisibilityCache.constEnd() ? it->stats : RepoBadge::Stats();
    if (!known) last.checks = {};
    showRepoBadges(last, slug);

    // Checks run for minutes, and each question is one cheap request.
    constexpr qint64 kCacheTtlMs = qint64(2 * 60 * 1000);
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (known && (nowMs - it->fetchedAt) < kCacheTtlMs) return;

    // ANTS-1137 — in-flight guard mirroring m_reviewProbeInFlight.
    // Without this, a fast tab-switch could race two `gh`
    // QProcesses against the same repoRoot, both writing into the
    // same cache slot — winner is order-dependent.
    if (m_repoVisibilityProbeInFlight.value(repoRoot, false)) return;

    // ANTS-6495 — both maps gain an entry per repo visited, and the TTL is
    // checked only on read: drop what has expired or finished before adding
    // another, and clear the cache at a named cap.
    constexpr qsizetype kRepoVisibilityCacheCap = 64;
    m_repoVisibilityCache.removeIf(
        [nowMs, &repoRoot](QHash<QString, RepoVisibilityCache>::iterator e) {
            return e.key() != repoRoot && nowMs - e.value().fetchedAt >= kCacheTtlMs;
        });
    if (m_repoVisibilityCache.size() >= kRepoVisibilityCacheCap)
        m_repoVisibilityCache.clear();
    m_repoVisibilityProbeInFlight.removeIf(
        [](QHash<QString, bool>::iterator e) { return !e.value(); });

    auto *proc = new QProcess(this);
    proc->setProgram(QStringLiteral("gh"));
    proc->setArguments(RepoBadge::queryArgs(slug, branch));
    QPointer<MainWindow> self(this);
    connect(proc,
            QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [self, proc, repoRoot, branch](
                int, QProcess::ExitStatus status) {
                proc->deleteLater();
                if (!self) return;
                // gh fails, yet prints the rest, when the login may not
                // read one of the answers, such as the checks.
                RepoBadge::Stats stats;
                if (status == QProcess::NormalExit)
                    stats = RepoBadge::parse(proc->readAllStandardOutput());
                // Cache both hits and negative results, so an
                // unauthenticated `gh` is not re-run on every tab
                // switch. Both share kCacheTtlMs; we encode "negative"
                // by storing an empty visibility with the same fetchedAt
                // so the hit-branch sees an empty string and hides.
                self->m_repoVisibilityCache.insert(repoRoot, {
                    stats, branch,
                    QDateTime::currentMSecsSinceEpoch()});
                // ANTS-1137 — clear in-flight on completion regardless
                // of success/failure path. ANTS-1554: tightly-scoped
                // pragma suppresses a GCC -Wnull-dereference false
                // positive — the warning fires inside QHash::isEmpty()
                // (qhash.h:966 `!d || d->size == 0`) when the
                // `QHash::remove` → `removeImpl` → `isEmpty` inline
                // chain is reached from this lambda-via-signal callsite;
                // the short-circuit is logically safe but the
                // template-instantiation context defeats GCC's value
                // tracking.
#if defined(__GNUC__) && !defined(__clang__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wnull-dereference"
#endif
                self->m_repoVisibilityProbeInFlight.remove(repoRoot);
#if defined(__GNUC__) && !defined(__clang__)
#  pragma GCC diagnostic pop
#endif
                // Re-resolve against the tab now focused: the user may have
                // switched to another repo's tab while gh ran, and this
                // result must not be painted onto it. The cache is filled,
                // so a still-matching tab renders from the hit branch.
                self->refreshRepoVisibility();
            });
    // ANTS-5080 — a gh that fails to start never emits finished, which left
    // the in-flight flag set for the session. Clear it here (assignment, not
    // remove(): the remove() above sits in ANTS-1554's pragma block) and
    // cache the negative result like any other failure.
    connect(proc, &QProcess::errorOccurred, this,
            [self, proc, repoRoot, branch](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;  // finished follows otherwise
        proc->deleteLater();
        if (!self) return;
        self->m_repoVisibilityCache.insert(repoRoot, {
            RepoBadge::Stats(), branch, QDateTime::currentMSecsSinceEpoch()});
        self->m_repoVisibilityProbeInFlight[repoRoot] = false;
    });
    // ANTS-1137 — mark in-flight before start so a re-entry within
    // this 2 s tick (or any fast tab-switch before the QProcess
    // completes) drops the redundant probe.
    m_repoVisibilityProbeInFlight[repoRoot] = true;
    HostExec::start(*proc);
    // ANTS-5080 — a gh that never exits (no network, a prompt) is killed;
    // kill() delivers finished, which caches the failure and clears the flag.
    QTimer::singleShot(15000, proc, [proc]() {
        if (proc->state() != QProcess::NotRunning) proc->kill();
    });
}

void MainWindow::refreshFileMapButton() {
    if (!m_fileMapBtn) return;
    const TerminalWidget *t = focusedTerminal();
    m_fileMapBtn->setVisible(t && !GitRepo::rootOf(t->shellCwd()).isEmpty());
}

void MainWindow::showFileMap() {
    const TerminalWidget *t = focusedTerminal();
    const QString root = t ? GitRepo::rootOf(t->shellCwd()) : QString();
    if (root.isEmpty()) {
        showStatusMessage(QStringLiteral("The file map needs a folder in a git repository"), 4000);
        return;
    }
    auto *dlg = new FileMapDialog(root, m_currentTheme, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
}

void MainWindow::showWorkflow(const OpenFor &openAudit, const OpenFor &openReview) {
    const TerminalWidget *t = focusedTerminal();
    const QString root = t ? GitRepo::rootOf(t->shellCwd()) : QString();
    if (root.isEmpty()) {
        showStatusMessage(QStringLiteral("The workflow needs a folder in a git repository"), 4000);
        return;
    }
    // One window a project: a second would run the same checks beside the first.
    WorkflowDialog *dlg = nullptr;
    for (WorkflowDialog *open : findChildren<WorkflowDialog *>())
        if (open->root() == root) dlg = open;
    if (!dlg) {
        dlg = new WorkflowDialog(root, ants::claude_setup::ownMcpd(), this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        connect(dlg, &WorkflowDialog::auditRequested, this, [openAudit, root] { openAudit(root); });
        connect(dlg, &WorkflowDialog::reviewRequested, this, [openReview, root] { openReview(root); });
        connect(dlg, &WorkflowDialog::releaseRequested, this, [this, root](const QString &command) {
            // Through sh, as it was rehearsed: the tab's own shell may read it otherwise.
            bool started = false;
            // The cd: a shell's start-up file may have moved it.
            newTabForRemote(root, QStringLiteral("cd ") + shellQuote(root) + QStringLiteral(" && /bin/sh -c ")
                                      + shellQuote(command) + QLatin1Char('\n'), &started);
            if (!started) showStatusMessage(QStringLiteral("The release did not run: the new tab has no shell"), 8000);
        });
    }
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
}

void MainWindow::openReference(TerminalWidget *terminal,
                               const terminalref::Reference &reference) {
    const QString cwd = terminal->shellCwd();
    if (cwd.isEmpty()) {
        showStatusMessage(QStringLiteral("Could not tell which folder %1 belongs to")
                              .arg(reference.text), 4000);
        return;
    }
    switch (reference.kind) {
        case terminalref::Reference::Kind::Commit:
            openCommit(cwd, reference.text);
            break;
        case terminalref::Reference::Kind::RoadmapItem:
            openRoadmapItem(cwd, reference.text);
            break;
    }
}

void MainWindow::openCommit(const QString &cwd, const QString &hash) {
    const QString none = QStringLiteral("No commit %1 in this repository").arg(hash);
    auto *proc = new QProcess(this);
    proc->setWorkingDirectory(cwd);
    proc->setProcessEnvironment(GitWrap::readOnlyEnvironment());
    proc->setProgram(QStringLiteral("git"));
    proc->setArguments({QStringLiteral("rev-parse"), QStringLiteral("--verify"),
                        QStringLiteral("--quiet"), hash + QStringLiteral("^{commit}")});
    connect(proc, &QProcess::finished, this,
            [this, proc, cwd, none](int code, QProcess::ExitStatus status) {
        const QString full = QString::fromLatin1(proc->readAllStandardOutput()).trimmed();
        proc->deleteLater();
        if (status != QProcess::NormalExit || code != 0 || full.isEmpty())
            showStatusMessage(none, 4000);
        else
            diffviewer::showCommit(this, cwd, full, m_currentTheme);
    });
    connect(proc, &QProcess::errorOccurred, this, [this, proc](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;   // finished follows otherwise
        proc->deleteLater();
        showStatusMessage(QStringLiteral("Could not run git"), 4000);
    });
    HostExec::start(*proc);
    QTimer::singleShot(10000, proc, [proc]() {
        if (proc->state() != QProcess::NotRunning) proc->kill();
    });
}

void MainWindow::openRoadmapItem(const QString &cwd, const QString &id) {
    const QString canonical = QFileInfo(cwd).canonicalFilePath();
    const QString path = canonical.isEmpty() ? QString() : RemoteControl::roadmapFileFor(canonical);
    if (path.isEmpty()) {
        showStatusMessage(QStringLiteral("This project has no roadmap"), 4000);
        return;
    }
    const auto found = runOnGlobalPool([path, id]() {
        return RoadmapDialog::hasItem(path, id);
    });
    onFutureFinished(found, this, [this, path, id](const QFuture<bool> &done) {
        if (!done.result()) {
            showStatusMessage(QStringLiteral("No item %1 in this project's roadmap").arg(id), 4000);
            return;
        }
        auto *dlg = new RoadmapDialog(path, m_currentTheme, this, &m_config);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->showItem(id);
        dlg->show();
        dlg->raise();
        dlg->activateWindow();
    });
}

void MainWindow::checkForUpdates(bool userInitiated) {
    if (!m_updateAvailableAction) return;
    if (!m_updateNam) m_updateNam = new QNetworkAccessManager(this);

    QNetworkRequest req(QUrl(QStringLiteral(
        "https://api.github.com/repos/milnet01/ants-terminal/releases/latest")));
    req.setRawHeader("Accept", "application/vnd.github+json");
    req.setRawHeader("User-Agent", "Ants-Terminal-Updater");

    QNetworkReply *reply = m_updateNam->get(req);
    QPointer<MainWindow> self(this);
    connect(reply, &QNetworkReply::finished, this,
            [self, reply, userInitiated]() {
        reply->deleteLater();
        MainWindow *win = self.data();
        if (!win) return;
        if (!win->m_updateAvailableAction) return;
        if (reply->error() != QNetworkReply::NoError) {
            if (userInitiated) {
                win->showStatusMessage(
                    win->tr("Update check failed: %1")
                        .arg(reply->errorString()),
                    5000);
            }
            return;
        }
        const QByteArray body = reply->readAll();
        const QJsonDocument doc = QJsonDocument::fromJson(body);
        if (!doc.isObject()) return;
        const QJsonObject rel = doc.object();
        const QString rawTag = rel.value("tag_name").toString();
        QString tag = rawTag;
        if (tag.startsWith('v')) tag.remove(0, 1);
        if (tag.isEmpty()) return;
        win->m_latestRemoteVersion = tag;
        const QString current = QString::fromUtf8(ANTS_VERSION);
        // ANTS-5560 — while a swapped-in update waits for a restart, no check
        // replaces the "Restart to finish" indicator.
        if (!win->m_updateInstalledVersion.isEmpty()) {
            if (userInitiated)
                win->showStatusMessage(
                    win->tr("v%1 is installed — restart to finish updating")
                        .arg(win->m_updateInstalledVersion), 4000);
            return;
        }
        const auto trigger = userInitiated ? SelfUpdate::CheckTrigger::Manual
                                           : SelfUpdate::CheckTrigger::Startup;
        if (!SelfUpdate::shouldReport(trigger, tag, current,
                                      win->m_config.updateSkippedVersion(),
                                      win->m_config.updateCheckOnStartup())) {
            // Up to date, a newer dev build, or the skipped version on startup.
            win->m_updateAvailableAction->setVisible(false);
            if (userInitiated) {
                win->showStatusMessage(
                    win->tr("Up to date — running v%1 (latest)")
                        .arg(current),
                    4000);
            }
            return;
        }
        const QString url = QStringLiteral(
            "https://github.com/milnet01/ants-terminal/releases/tag/v%1").arg(tag);
        UpdateDialog::Release release;
        release.tag = rawTag;
        release.notes = rel.value("body").toString();
        release.pageUrl = QUrl(url);
        for (const auto elems = rel.value("assets").toArray(); const auto &a : elems) {
            const QJsonObject o = a.toObject();
            release.assets.insert(o.value("name").toString(),
                                  QUrl(o.value("browser_download_url").toString()));
        }
        win->m_latestRelease = std::move(release);
        // Plain QAction text (no rich-text — menu bars render the
        // string verbatim). The leading ↗ keeps the call-to-action
        // glyph the user is used to from the status-bar variant.
        win->m_updateAvailableAction->setText(
            win->tr("↗ Update v%1 available").arg(tag));
        win->m_updateAvailableAction->setToolTip(
            win->tr("Click to update to v%1. Currently running v%2.").arg(tag, current));
        win->m_updateAvailableAction->setData(url);
        win->m_updateAvailableAction->setVisible(true);
    });
}

void MainWindow::handleUpdateClicked(const QString &url) {
    // ANTS-5560 § 2.4 — an update already swapped in: offer the restart again.
    if (m_updateDialog) {
        m_updateDialog->raise();
        m_updateDialog->activateWindow();
        return;
    }
    UpdateDialog *dlg = nullptr;
    if (!m_updateInstalledVersion.isEmpty()) {
        dlg = new UpdateDialog(m_currentTheme, m_updateInstalledVersion, this);
    } else {
        // Only an AppImage updates itself ($APPIMAGE names it); any other
        // install is updated by its package manager, so open the release page.
        const SelfUpdate::InstallKind kind = SelfUpdate::installKind();
        if (kind == SelfUpdate::InstallKind::NotAppImage || m_latestRelease.tag.isEmpty()) {
            QDesktopServices::openUrl(QUrl(url));
            return;
        }
        dlg = new UpdateDialog(m_currentTheme, m_latestRelease, kind, this);
    }
    m_updateDialog = dlg;
    connect(dlg, &UpdateDialog::skipRequested, this, [this](const QString &version) {
        m_config.setUpdateSkippedVersion(version);
        m_updateAvailableAction->setVisible(false);
    });
    connect(dlg, &UpdateDialog::updateInstalled, this, [this](const QString &version) {
        m_updateInstalledVersion = version;
        m_updateAvailableAction->setText(tr("↻ Restart to finish updating to v%1").arg(version));
        m_updateAvailableAction->setToolTip(
            tr("v%1 is installed. It starts the next time Ants Terminal opens, "
               "or click to restart now.").arg(version));
        m_updateAvailableAction->setVisible(true);
    });
    connect(dlg, &UpdateDialog::restartNowRequested, this, &MainWindow::restartForUpdate);
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
}
